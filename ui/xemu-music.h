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

#ifndef XEMU_MUSIC_H
#define XEMU_MUSIC_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

void xemu_music_init(void);
void xemu_music_shutdown(void);
void xemu_music_next(void);
void xemu_music_prev(void);

/* Returned strings must be released with g_free */
char *xemu_music_get_folder(bool create);
char *xemu_music_get_status(void);

/* An empty path selects the default folder */
void xemu_music_set_folder(const char *path);

#ifdef __cplusplus
}
#endif

#endif
