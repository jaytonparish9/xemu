/*
 * NV2A texture dumping and replacement
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, see <http://www.gnu.org/licenses/>.
 */

#ifndef HW_XBOX_NV2A_PGRAPH_TEXTURE_REPLACE_H
#define HW_XBOX_NV2A_PGRAPH_TEXTURE_REPLACE_H

#include "texture.h"

#define TEXTURE_REPLACEMENT_MAX_LEVELS 16

/* Replacement texels are always tightly packed R8G8B8A8, already in the
 * channel order that the shaders expect (i.e. no swizzle must be applied). */
typedef struct TextureReplacement {
    unsigned int levels;
    struct {
        unsigned int width, height;
        size_t offset, size;
    } level[TEXTURE_REPLACEMENT_MAX_LEVELS];
    float scale; /* Size relative to the original texture (linear formats) */
    uint8_t *data;
    size_t size;
} TextureReplacement;

/* Changes whenever previously uploaded textures should be looked at again */
uint32_t pgraph_texture_replace_generation(void);

/* Dump the texture (if enabled), and return its replacement (if enabled and
 * one exists) or NULL. To be called when a texture is about to be uploaded. */
TextureReplacement *pgraph_texture_replace(const TextureShape *s, uint64_t hash,
                                           const uint8_t *texture_data,
                                           const uint8_t *palette_data);

void pgraph_texture_replacement_free(TextureReplacement *rep);

/* Exposed for testing */
uint8_t *pgraph_texture_decode_rgba(const TextureShape *s,
                                    const uint8_t *texture_data,
                                    const uint8_t *palette_data);
TextureReplacement *pgraph_texture_replacement_create(const TextureShape *s,
                                                      uint8_t *rgba,
                                                      unsigned int width,
                                                      unsigned int height);

#endif
