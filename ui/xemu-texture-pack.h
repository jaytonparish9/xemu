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

#ifndef XEMU_TEXTURE_PACK_H
#define XEMU_TEXTURE_PACK_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* May be called from any thread */
uint32_t xemu_texture_pack_get_generation(void);
void xemu_texture_pack_reload(void);

/* Get the folder in use, optionally making sure that it exists. Caller must
 * g_free the result. */
char *xemu_texture_pack_get_dump_dir(bool create);
char *xemu_texture_pack_get_replace_dir(bool create);

/* Choose a folder. An empty path selects the default folder. */
void xemu_texture_pack_set_dump_dir(const char *path);
void xemu_texture_pack_set_replace_dir(const char *path);

/* To be called from the renderer thread only */
bool xemu_texture_pack_should_dump(uint64_t hash, unsigned int width,
                                   unsigned int height);
void xemu_texture_pack_dump(uint64_t hash, unsigned int width,
                            unsigned int height, uint8_t *rgba);
uint8_t *xemu_texture_pack_load(uint64_t hash, unsigned int *width,
                                unsigned int *height);

#ifdef __cplusplus
}
#endif

#endif
