/*
 * xemu music player: plays songs from a folder on the host
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */

#include <SDL3/SDL.h>
#include <glib.h>
#include <glib/gstdio.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include <dr_flac.h>
#include <dr_mp3.h>
#include <dr_wav.h>
#define STB_VORBIS_HEADER_ONLY
#include <stb_vorbis.h>

#include "xemu-music.h"
#include "xemu-settings.h"

extern "C" bool runstate_is_running(void);

static std::atomic<bool> g_quit;
static std::atomic<int> g_skip; /* Songs to skip, negative for going back */
static std::atomic<bool> g_restart;
static std::mutex g_mutex; /* Protects the folder setting and status */
static std::string g_status;
static SDL_Thread *g_thread;

class Song
{
public:
    virtual ~Song() { g_free(m_data); }
    virtual bool Open() = 0;
    virtual size_t Read(float *samples, size_t frames) = 0;

    int m_channels = 0;
    int m_rate = 0;
    gchar *m_data = nullptr;
    gsize m_size = 0;
};

class Mp3Song : public Song
{
    drmp3 m_mp3;
    bool m_open = false;

public:
    ~Mp3Song() { if (m_open) drmp3_uninit(&m_mp3); }
    bool Open()
    {
        m_open = drmp3_init_memory(&m_mp3, m_data, m_size, nullptr);
        if (m_open) {
            m_channels = m_mp3.channels;
            m_rate = m_mp3.sampleRate;
        }
        return m_open;
    }
    size_t Read(float *samples, size_t frames)
    {
        return drmp3_read_pcm_frames_f32(&m_mp3, frames, samples);
    }
};

class WavSong : public Song
{
    drwav m_wav;
    bool m_open = false;

public:
    ~WavSong() { if (m_open) drwav_uninit(&m_wav); }
    bool Open()
    {
        m_open = drwav_init_memory(&m_wav, m_data, m_size, nullptr);
        if (m_open) {
            m_channels = m_wav.channels;
            m_rate = m_wav.sampleRate;
        }
        return m_open;
    }
    size_t Read(float *samples, size_t frames)
    {
        return drwav_read_pcm_frames_f32(&m_wav, frames, samples);
    }
};

class FlacSong : public Song
{
    drflac *m_flac = nullptr;

public:
    ~FlacSong() { drflac_close(m_flac); }
    bool Open()
    {
        m_flac = drflac_open_memory(m_data, m_size, nullptr);
        if (m_flac) {
            m_channels = m_flac->channels;
            m_rate = m_flac->sampleRate;
        }
        return m_flac;
    }
    size_t Read(float *samples, size_t frames)
    {
        return drflac_read_pcm_frames_f32(m_flac, frames, samples);
    }
};

class OggSong : public Song
{
    stb_vorbis *m_ogg = nullptr;

public:
    ~OggSong() { if (m_ogg) stb_vorbis_close(m_ogg); }
    bool Open()
    {
        int error;
        m_ogg = stb_vorbis_open_memory((const unsigned char *)m_data,
                                       (int)m_size, &error, nullptr);
        if (m_ogg) {
            stb_vorbis_info info = stb_vorbis_get_info(m_ogg);
            m_channels = info.channels;
            m_rate = info.sample_rate;
        }
        return m_ogg;
    }
    size_t Read(float *samples, size_t frames)
    {
        return stb_vorbis_get_samples_float_interleaved(
            m_ogg, m_channels, samples, (int)(frames * m_channels));
    }
};

static Song *CreateSong(const std::string &path)
{
    std::unique_ptr<char, decltype(&g_free)> lower(
        g_ascii_strdown(path.c_str(), -1), g_free);
    if (g_str_has_suffix(lower.get(), ".mp3")) return new Mp3Song;
    if (g_str_has_suffix(lower.get(), ".wav")) return new WavSong;
    if (g_str_has_suffix(lower.get(), ".flac")) return new FlacSong;
    if (g_str_has_suffix(lower.get(), ".ogg")) return new OggSong;
    return nullptr;
}

static std::unique_ptr<Song> OpenSong(const std::string &path)
{
    const int max_channels = 8;
    std::unique_ptr<Song> song(CreateSong(path));

    /* Read through GLib to handle non-ASCII paths on Windows */
    if (!song ||
        !g_file_get_contents(path.c_str(), &song->m_data, &song->m_size,
                             nullptr) ||
        !song->Open() || song->m_channels < 1 ||
        song->m_channels > max_channels || song->m_rate < 1) {
        fprintf(stderr, "music: failed to open %s\n", path.c_str());
        return nullptr;
    }
    return song;
}

static void Scan(const std::string &folder, int depth,
                 std::vector<std::string> &songs)
{
    GDir *dir = g_dir_open(folder.c_str(), 0, nullptr);
    if (!dir) {
        return;
    }
    const char *name;
    while ((name = g_dir_read_name(dir))) {
        char *path = g_build_filename(folder.c_str(), name, nullptr);
        if (g_file_test(path, G_FILE_TEST_IS_DIR)) {
            if (depth < 8) {
                Scan(path, depth + 1, songs);
            }
        } else {
            std::unique_ptr<Song> song(CreateSong(path));
            /* Names that start with a dot are metadata from other systems */
            if (song && name[0] != '.') {
                songs.push_back(path);
            }
        }
        g_free(path);
    }
    g_dir_close(dir);
}

class Playlist
{
    std::vector<std::string> m_history;
    size_t m_position = 0; /* In history, one past the current song */
    std::set<std::string> m_played;

public:
    void Reset()
    {
        m_history.clear();
        m_position = 0;
        m_played.clear();
    }

    std::string Previous()
    {
        if (m_position > 1) {
            m_position--;
        }
        return m_position ? m_history[m_position - 1] : Next();
    }

    std::string Next()
    {
        if (m_position < m_history.size()) {
            return m_history[m_position++];
        }

        /* Look at the folder each time, to notice added and removed songs */
        char *folder = xemu_music_get_folder(true);
        std::vector<std::string> songs;
        Scan(folder, 0, songs);
        g_free(folder);
        if (songs.empty()) {
            return "";
        }
        std::sort(songs.begin(), songs.end());

        std::string current = m_history.empty() ? "" : m_history.back();
        std::string next;
        if (g_config.audio.music.shuffle) {
            std::vector<std::string> left;
            for (int pass = 0; pass < 2 && left.empty(); pass++) {
                for (auto &song : songs) {
                    if (!m_played.count(song) &&
                        (song != current || songs.size() == 1)) {
                        left.push_back(song);
                    }
                }
                if (left.empty()) {
                    m_played.clear();
                }
            }
            next = left[g_random_int_range(0, (gint32)left.size())];
        } else {
            auto it = std::upper_bound(songs.begin(), songs.end(), current);
            next = it == songs.end() ? songs.front() : *it;
        }

        m_played.insert(next);
        m_history.push_back(next);
        m_position = m_history.size();
        return next;
    }
};

static void SetStatus(const std::string &status)
{
    std::lock_guard<std::mutex> lock(g_mutex);
    g_status = status;
}

static int MusicThread(void *opaque)
{
    const size_t chunk_frames = 4096;
    std::vector<float> buffer;
    Playlist playlist;
    std::unique_ptr<Song> song;
    SDL_AudioStream *stream = nullptr;
    int failures = 0;

    while (!g_quit) {
        if (!g_config.audio.music.enable) {
            if (stream) {
                SDL_DestroyAudioStream(stream);
                stream = nullptr;
                song.reset();
                SetStatus("");
            }
            SDL_Delay(100);
            continue;
        }

        if (!stream) {
            SDL_AudioSpec spec = { SDL_AUDIO_F32, 2, 48000 };
            if (SDL_InitSubSystem(SDL_INIT_AUDIO)) {
                stream = SDL_OpenAudioDeviceStream(
                    SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr, nullptr);
            }
            if (!stream) {
                SetStatus("Failed to open audio device");
                SDL_Delay(2000);
                continue;
            }
        }

        SDL_SetAudioStreamGain(stream, g_config.audio.music.volume);

        if (runstate_is_running()) {
            SDL_ResumeAudioStreamDevice(stream);
        } else {
            SDL_PauseAudioStreamDevice(stream);
        }

        if (g_restart.exchange(false)) {
            playlist.Reset();
            song.reset();
            g_skip = 0;
            failures = 0;
            SDL_ClearAudioStream(stream);
        }

        int skip = g_skip.exchange(0);
        if (skip) {
            song.reset();
            SDL_ClearAudioStream(stream);
        }

        if (!song) {
            std::string path = skip < 0 ? playlist.Previous() : playlist.Next();
            if (path.empty()) {
                SetStatus("No songs found in the music folder");
                SDL_Delay(1000);
                continue;
            }
            song = OpenSong(path);
            if (!song) {
                /* Don't spin when there are only bad files */
                SDL_Delay(++failures > 10 ? 1000 : 10);
                continue;
            }
            failures = 0;
            SDL_AudioSpec spec = { SDL_AUDIO_F32, song->m_channels,
                                   song->m_rate };
            SDL_SetAudioStreamFormat(stream, &spec, nullptr);
            buffer.resize(chunk_frames * song->m_channels);

            char *name = g_path_get_basename(path.c_str());
            char *dot = strrchr(name, '.');
            if (dot) {
                *dot = 0;
            }
            SetStatus(name);
            g_free(name);
        }

        /* Keep about half a second ready */
        int target = song->m_rate / 2 * song->m_channels * (int)sizeof(float);
        if (SDL_GetAudioStreamQueued(stream) >= target) {
            SDL_Delay(20);
            continue;
        }

        size_t frames = song->Read(buffer.data(), chunk_frames);
        if (frames) {
            SDL_PutAudioStreamData(
                stream, buffer.data(),
                (int)(frames * song->m_channels * sizeof(float)));
        } else {
            song.reset();
        }
    }

    if (stream) {
        SDL_DestroyAudioStream(stream);
    }
    return 0;
}

void xemu_music_init(void)
{
    g_thread = SDL_CreateThread(MusicThread, "music", nullptr);
}

void xemu_music_shutdown(void)
{
    g_quit = true;
    SDL_WaitThread(g_thread, nullptr);
    g_thread = nullptr;
}

void xemu_music_next(void)
{
    g_skip = 1;
}

void xemu_music_prev(void)
{
    g_skip = -1;
}

char *xemu_music_get_folder(bool create)
{
    char *path;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        const char *setting = g_config.audio.music.folder;
        path = setting && *setting ?
                   g_strdup(setting) :
                   g_build_filename(xemu_settings_get_base_path(), "music",
                                    nullptr);
    }
    if (create) {
        g_mkdir_with_parents(path, 0755);
    }
    return path;
}

char *xemu_music_get_status(void)
{
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_strdup(g_status.c_str());
}

void xemu_music_set_folder(const char *path)
{
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        xemu_settings_set_string(&g_config.audio.music.folder, path);
    }
    g_restart = true;
}
