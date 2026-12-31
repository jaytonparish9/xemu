/*
 * xemu texture packs: file handling for texture dumping and replacement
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

#include <glib.h>
#include <glib/gstdio.h>

#include <atomic>
#include <cinttypes>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <fpng.h>
#include <stb_image.h>

#include "xemu-settings.h"
#include "xemu-texture-pack.h"

/* Dumped images are named <hash>_<width>x<height>.png. For replacements, only
 * the leading 16 hex digits matter; the rest of the name can be anything. */

static const size_t hash_digits = 16;
static const unsigned int max_pending_dumps = 512;

static std::atomic<uint32_t> g_generation{ 1 };

/* The folder settings are changed by the UI and read by the renderer thread */
static std::mutex g_dir_mutex;

struct DumpJob {
    std::string path;
    unsigned int width, height;
    uint8_t *rgba;
};

uint32_t xemu_texture_pack_get_generation(void)
{
    return g_generation.load();
}

void xemu_texture_pack_reload(void)
{
    g_generation++;
}

static char *get_dir(const char **setting, const char *name, bool create)
{
    char *path;
    {
        std::lock_guard<std::mutex> lock(g_dir_mutex);
        if (*setting && **setting) {
            path = g_strdup(*setting);
        } else {
            path = g_build_filename(xemu_settings_get_base_path(), "textures",
                                    name, NULL);
        }
    }
    if (create && g_mkdir_with_parents(path, 0755)) {
        fprintf(stderr, "texture pack: failed to create %s\n", path);
    }
    return path;
}

static void set_dir(const char **setting, const char *path)
{
    {
        std::lock_guard<std::mutex> lock(g_dir_mutex);
        xemu_settings_set_string(setting, path);
    }
    xemu_texture_pack_reload();
}

char *xemu_texture_pack_get_dump_dir(bool create)
{
    return get_dir(&g_config.display.textures.dump_dir, "dump", create);
}

char *xemu_texture_pack_get_replace_dir(bool create)
{
    return get_dir(&g_config.display.textures.replace_dir, "replace", create);
}

void xemu_texture_pack_set_dump_dir(const char *path)
{
    set_dir(&g_config.display.textures.dump_dir, path);
}

void xemu_texture_pack_set_replace_dir(const char *path)
{
    set_dir(&g_config.display.textures.replace_dir, path);
}

static void dump_worker(gpointer data, gpointer user_data)
{
    DumpJob *job = static_cast<DumpJob *>(data);
    std::vector<uint8_t> png;

    if (!fpng::fpng_encode_image_to_memory(job->rgba, job->width, job->height,
                                           4, png) ||
        !g_file_set_contents(job->path.c_str(),
                             reinterpret_cast<const char *>(png.data()),
                             png.size(), NULL)) {
        fprintf(stderr, "texture pack: failed to write %s\n",
                job->path.c_str());
    }

    g_free(job->rgba);
    delete job;
}

static GThreadPool *get_dump_pool(void)
{
    static GThreadPool *pool =
        g_thread_pool_new(dump_worker, NULL, 1, FALSE, NULL);
    return pool;
}

static std::string get_dump_path(uint64_t hash, unsigned int width,
                                 unsigned int height)
{
    char *dir = xemu_texture_pack_get_dump_dir(true);
    char *name =
        g_strdup_printf("%016" PRIx64 "_%ux%u.png", hash, width, height);
    char *path = g_build_filename(dir, name, NULL);
    std::string result(path);
    g_free(path);
    g_free(name);
    g_free(dir);
    return result;
}

bool xemu_texture_pack_should_dump(uint64_t hash, unsigned int width,
                                   unsigned int height)
{
    static std::unordered_set<uint64_t> seen;
    static uint32_t seen_generation;

    /* Start over after a reload, so that deleted dumps are written again */
    uint32_t generation = g_generation.load();
    if (seen_generation != generation) {
        seen.clear();
        seen_generation = generation;
    }

    if (seen.count(hash)) {
        return false;
    }
    if (g_thread_pool_unprocessed(get_dump_pool()) >= max_pending_dumps) {
        return false; /* Falling behind. Try again next time it is used. */
    }
    seen.insert(hash);

    return !g_file_test(get_dump_path(hash, width, height).c_str(),
                        G_FILE_TEST_EXISTS);
}

/* Takes ownership of rgba */
void xemu_texture_pack_dump(uint64_t hash, unsigned int width,
                            unsigned int height, uint8_t *rgba)
{
    if (!rgba) {
        return;
    }
    DumpJob *job =
        new DumpJob{ get_dump_path(hash, width, height), width, height, rgba };
    g_thread_pool_push(get_dump_pool(), job, NULL);
}

static bool parse_hash(const char *name, uint64_t *hash)
{
    for (size_t i = 0; i < hash_digits; i++) {
        if (!g_ascii_isxdigit(name[i])) {
            return false;
        }
    }
    if (g_ascii_isxdigit(name[hash_digits])) {
        return false;
    }
    std::string digits(name, hash_digits);
    *hash = g_ascii_strtoull(digits.c_str(), NULL, 16);
    return true;
}

static bool is_image(const char *name)
{
    char *lower = g_ascii_strdown(name, -1);
    bool result = g_str_has_suffix(lower, ".png") ||
                  g_str_has_suffix(lower, ".tga") ||
                  g_str_has_suffix(lower, ".bmp") ||
                  g_str_has_suffix(lower, ".jpg") ||
                  g_str_has_suffix(lower, ".jpeg");
    g_free(lower);
    return result;
}

static void scan(const char *dir_path, int depth,
                 std::unordered_map<uint64_t, std::string> &index)
{
    GDir *dir = g_dir_open(dir_path, 0, NULL);
    if (!dir) {
        return;
    }

    const char *name;
    while ((name = g_dir_read_name(dir))) {
        char *path = g_build_filename(dir_path, name, NULL);
        uint64_t hash;
        if (g_file_test(path, G_FILE_TEST_IS_DIR)) {
            if (depth < 8) {
                scan(path, depth + 1, index);
            }
        } else if (is_image(name)) {
            if (!parse_hash(name, &hash)) {
                fprintf(stderr,
                        "texture pack: ignoring %s: name must start with the "
                        "%zu character texture ID\n",
                        path, hash_digits);
            } else if (!index.emplace(hash, path).second) {
                fprintf(stderr,
                        "texture pack: ignoring %s: already replaced by %s\n",
                        path, index[hash].c_str());
            }
        }
        g_free(path);
    }
    g_dir_close(dir);
}

uint8_t *xemu_texture_pack_load(uint64_t hash, unsigned int *width,
                                unsigned int *height)
{
    static std::unordered_map<uint64_t, std::string> index;
    static uint32_t index_generation;

    uint32_t generation = g_generation.load();
    if (index_generation != generation) {
        index.clear();
        char *dir = xemu_texture_pack_get_replace_dir(true);
        scan(dir, 0, index);
        fprintf(stderr, "texture pack: %zu replacement(s) found in %s\n",
                index.size(), dir);
        g_free(dir);
        index_generation = generation;
    }

    auto it = index.find(hash);
    if (it == index.end()) {
        return NULL;
    }

    /* Read through GLib to handle non-ASCII paths on Windows */
    gchar *contents;
    gsize length;
    stbi_uc *pixels = NULL;
    int w = 0, h = 0, channels;
    if (g_file_get_contents(it->second.c_str(), &contents, &length, NULL)) {
        stbi_set_flip_vertically_on_load_thread(0);
        pixels = stbi_load_from_memory(
            reinterpret_cast<const stbi_uc *>(contents), (int)length, &w, &h,
            &channels, 4);
        g_free(contents);
    }
    if (!pixels) {
        fprintf(stderr, "texture pack: failed to load %s\n",
                it->second.c_str());
        index.erase(it); /* Don't try again until reloaded */
        return NULL;
    }

    /* Hand out glib memory */
    size_t size = (size_t)w * h * 4;
    uint8_t *rgba = static_cast<uint8_t *>(g_malloc(size));
    memcpy(rgba, pixels, size);
    stbi_image_free(pixels);

    *width = w;
    *height = h;
    return rgba;
}
