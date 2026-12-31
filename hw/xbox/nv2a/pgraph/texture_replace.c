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

#include "hw/xbox/nv2a/nv2a_int.h"
#include "s3tc.h"
#include "swizzle.h"
#include "texture_replace.h"
#include "ui/xemu-settings.h"
#include "ui/xemu-texture-pack.h"

/* Must fit the Vulkan renderer staging buffer */
#define MAX_REPLACEMENT_SIZE (4096 * 4096 * 4)
#define MAX_REPLACEMENT_DIM 8192

uint32_t pgraph_texture_replace_generation(void)
{
    return xemu_texture_pack_get_generation();
}

static bool is_supported(const TextureShape *s)
{
    if (s->dimensionality != 2 || s->cubemap || s->border || !s->width ||
        !s->height) {
        return false;
    }

    switch (s->color_format) {
    case NV097_SET_TEXTURE_FORMAT_COLOR_SZ_Y8:
    case NV097_SET_TEXTURE_FORMAT_COLOR_SZ_AY8:
    case NV097_SET_TEXTURE_FORMAT_COLOR_SZ_A1R5G5B5:
    case NV097_SET_TEXTURE_FORMAT_COLOR_SZ_X1R5G5B5:
    case NV097_SET_TEXTURE_FORMAT_COLOR_SZ_A4R4G4B4:
    case NV097_SET_TEXTURE_FORMAT_COLOR_SZ_R5G6B5:
    case NV097_SET_TEXTURE_FORMAT_COLOR_SZ_A8R8G8B8:
    case NV097_SET_TEXTURE_FORMAT_COLOR_SZ_X8R8G8B8:
    case NV097_SET_TEXTURE_FORMAT_COLOR_SZ_I8_A8R8G8B8:
    case NV097_SET_TEXTURE_FORMAT_COLOR_L_DXT1_A1R5G5B5:
    case NV097_SET_TEXTURE_FORMAT_COLOR_L_DXT23_A8R8G8B8:
    case NV097_SET_TEXTURE_FORMAT_COLOR_L_DXT45_A8R8G8B8:
    case NV097_SET_TEXTURE_FORMAT_COLOR_LU_IMAGE_A1R5G5B5:
    case NV097_SET_TEXTURE_FORMAT_COLOR_LU_IMAGE_R5G6B5:
    case NV097_SET_TEXTURE_FORMAT_COLOR_LU_IMAGE_A8R8G8B8:
    case NV097_SET_TEXTURE_FORMAT_COLOR_LU_IMAGE_Y8:
    case NV097_SET_TEXTURE_FORMAT_COLOR_SZ_A8:
    case NV097_SET_TEXTURE_FORMAT_COLOR_SZ_A8Y8:
    case NV097_SET_TEXTURE_FORMAT_COLOR_LU_IMAGE_AY8:
    case NV097_SET_TEXTURE_FORMAT_COLOR_LU_IMAGE_X1R5G5B5:
    case NV097_SET_TEXTURE_FORMAT_COLOR_LU_IMAGE_A4R4G4B4:
    case NV097_SET_TEXTURE_FORMAT_COLOR_LU_IMAGE_X8R8G8B8:
    case NV097_SET_TEXTURE_FORMAT_COLOR_LU_IMAGE_A8:
    case NV097_SET_TEXTURE_FORMAT_COLOR_LU_IMAGE_A8Y8:
    case NV097_SET_TEXTURE_FORMAT_COLOR_SZ_A8B8G8R8:
    case NV097_SET_TEXTURE_FORMAT_COLOR_SZ_B8G8R8A8:
    case NV097_SET_TEXTURE_FORMAT_COLOR_SZ_R8G8B8A8:
    case NV097_SET_TEXTURE_FORMAT_COLOR_LU_IMAGE_A8B8G8R8:
    case NV097_SET_TEXTURE_FORMAT_COLOR_LU_IMAGE_B8G8R8A8:
    case NV097_SET_TEXTURE_FORMAT_COLOR_LU_IMAGE_R8G8B8A8:
        return true;
    default:
        /* Video (YUV), depth, 16-bit and bump map formats are left alone */
        return false;
    }
}

static inline uint8_t expand(unsigned int value, unsigned int bits)
{
    unsigned int max = (1 << bits) - 1;
    return ((value & max) * 255 + max / 2) / max;
}

static void decode_pixel(unsigned int color_format, const uint8_t *p,
                         uint8_t *out)
{
    uint8_t r, g, b, a;

    switch (color_format) {
    case NV097_SET_TEXTURE_FORMAT_COLOR_SZ_Y8:
    case NV097_SET_TEXTURE_FORMAT_COLOR_LU_IMAGE_Y8:
        r = g = b = p[0];
        a = 255;
        break;
    case NV097_SET_TEXTURE_FORMAT_COLOR_SZ_AY8:
    case NV097_SET_TEXTURE_FORMAT_COLOR_LU_IMAGE_AY8:
        r = g = b = a = p[0];
        break;
    case NV097_SET_TEXTURE_FORMAT_COLOR_SZ_A8:
    case NV097_SET_TEXTURE_FORMAT_COLOR_LU_IMAGE_A8:
        r = g = b = 255;
        a = p[0];
        break;
    case NV097_SET_TEXTURE_FORMAT_COLOR_SZ_A8Y8:
    case NV097_SET_TEXTURE_FORMAT_COLOR_LU_IMAGE_A8Y8:
        r = g = b = p[0];
        a = p[1];
        break;
    case NV097_SET_TEXTURE_FORMAT_COLOR_SZ_A1R5G5B5:
    case NV097_SET_TEXTURE_FORMAT_COLOR_SZ_X1R5G5B5:
    case NV097_SET_TEXTURE_FORMAT_COLOR_LU_IMAGE_A1R5G5B5:
    case NV097_SET_TEXTURE_FORMAT_COLOR_LU_IMAGE_X1R5G5B5: {
        unsigned int v = lduw_le_p(p);
        bool x = color_format == NV097_SET_TEXTURE_FORMAT_COLOR_SZ_X1R5G5B5 ||
                 color_format ==
                     NV097_SET_TEXTURE_FORMAT_COLOR_LU_IMAGE_X1R5G5B5;
        r = expand(v >> 10, 5);
        g = expand(v >> 5, 5);
        b = expand(v, 5);
        a = (x || (v & 0x8000)) ? 255 : 0;
        break;
    }
    case NV097_SET_TEXTURE_FORMAT_COLOR_SZ_A4R4G4B4:
    case NV097_SET_TEXTURE_FORMAT_COLOR_LU_IMAGE_A4R4G4B4: {
        unsigned int v = lduw_le_p(p);
        r = expand(v >> 8, 4);
        g = expand(v >> 4, 4);
        b = expand(v, 4);
        a = expand(v >> 12, 4);
        break;
    }
    case NV097_SET_TEXTURE_FORMAT_COLOR_SZ_R5G6B5:
    case NV097_SET_TEXTURE_FORMAT_COLOR_LU_IMAGE_R5G6B5: {
        unsigned int v = lduw_le_p(p);
        r = expand(v >> 11, 5);
        g = expand(v >> 5, 6);
        b = expand(v, 5);
        a = 255;
        break;
    }
    case NV097_SET_TEXTURE_FORMAT_COLOR_SZ_A8R8G8B8:
    case NV097_SET_TEXTURE_FORMAT_COLOR_LU_IMAGE_A8R8G8B8:
    case NV097_SET_TEXTURE_FORMAT_COLOR_SZ_I8_A8R8G8B8: /* Palette entry */
        b = p[0], g = p[1], r = p[2], a = p[3];
        break;
    case NV097_SET_TEXTURE_FORMAT_COLOR_SZ_X8R8G8B8:
    case NV097_SET_TEXTURE_FORMAT_COLOR_LU_IMAGE_X8R8G8B8:
        b = p[0], g = p[1], r = p[2], a = 255;
        break;
    case NV097_SET_TEXTURE_FORMAT_COLOR_SZ_A8B8G8R8:
    case NV097_SET_TEXTURE_FORMAT_COLOR_LU_IMAGE_A8B8G8R8:
        r = p[0], g = p[1], b = p[2], a = p[3];
        break;
    case NV097_SET_TEXTURE_FORMAT_COLOR_SZ_B8G8R8A8:
    case NV097_SET_TEXTURE_FORMAT_COLOR_LU_IMAGE_B8G8R8A8:
        a = p[0], r = p[1], g = p[2], b = p[3];
        break;
    case NV097_SET_TEXTURE_FORMAT_COLOR_SZ_R8G8B8A8:
    case NV097_SET_TEXTURE_FORMAT_COLOR_LU_IMAGE_R8G8B8A8:
        a = p[0], b = p[1], g = p[2], r = p[3];
        break;
    default:
        g_assert_not_reached();
    }

    out[0] = r;
    out[1] = g;
    out[2] = b;
    out[3] = a;
}

uint8_t *pgraph_texture_decode_rgba(const TextureShape *s,
                                    const uint8_t *texture_data,
                                    const uint8_t *palette_data)
{
    if (!is_supported(s)) {
        return NULL;
    }

    switch (s->color_format) {
    case NV097_SET_TEXTURE_FORMAT_COLOR_L_DXT1_A1R5G5B5:
        return s3tc_decompress_2d(S3TC_DECOMPRESS_FORMAT_DXT1, texture_data,
                                  s->width, s->height);
    case NV097_SET_TEXTURE_FORMAT_COLOR_L_DXT23_A8R8G8B8:
        return s3tc_decompress_2d(S3TC_DECOMPRESS_FORMAT_DXT3, texture_data,
                                  s->width, s->height);
    case NV097_SET_TEXTURE_FORMAT_COLOR_L_DXT45_A8R8G8B8:
        return s3tc_decompress_2d(S3TC_DECOMPRESS_FORMAT_DXT5, texture_data,
                                  s->width, s->height);
    default:
        break;
    }

    BasicColorFormatInfo f = kelvin_color_format_info_map[s->color_format];
    unsigned int bpp = f.bytes_per_pixel;
    bool is_indexed =
        s->color_format == NV097_SET_TEXTURE_FORMAT_COLOR_SZ_I8_A8R8G8B8;

    const uint8_t *pixels = texture_data;
    unsigned int pitch = s->pitch;
    g_autofree uint8_t *unswizzled = NULL;
    if (!f.linear) {
        pitch = s->width * bpp;
        unswizzled = g_malloc((size_t)pitch * s->height);
        unswizzle_rect(texture_data, s->width, s->height, unswizzled, pitch,
                       bpp);
        pixels = unswizzled;
    }

    uint8_t *rgba = g_malloc((size_t)s->width * s->height * 4);
    uint8_t *out = rgba;
    for (unsigned int y = 0; y < s->height; y++) {
        const uint8_t *in = pixels + (size_t)y * pitch;
        for (unsigned int x = 0; x < s->width; x++, in += bpp, out += 4) {
            decode_pixel(s->color_format,
                         is_indexed ? &palette_data[in[0] * 4] : in, out);
        }
    }

    return rgba;
}

static void downsample(const uint8_t *src, unsigned int sw, unsigned int sh,
                       uint8_t *dst, unsigned int dw, unsigned int dh)
{
    for (unsigned int y = 0; y < dh; y++) {
        const uint8_t *row0 = src + (size_t)MIN(y * 2, sh - 1) * sw * 4;
        const uint8_t *row1 = src + (size_t)MIN(y * 2 + 1, sh - 1) * sw * 4;
        for (unsigned int x = 0; x < dw; x++) {
            unsigned int x0 = MIN(x * 2, sw - 1) * 4;
            unsigned int x1 = MIN(x * 2 + 1, sw - 1) * 4;
            for (int c = 0; c < 4; c++) {
                *dst++ = (row0[x0 + c] + row0[x1 + c] + row1[x0 + c] +
                          row1[x1 + c] + 2) / 4;
            }
        }
    }
}

/* Takes ownership of rgba (allocated with g_malloc) */
TextureReplacement *pgraph_texture_replacement_create(const TextureShape *s,
                                                      uint8_t *rgba,
                                                      unsigned int width,
                                                      unsigned int height)
{
    bool linear = kelvin_color_format_info_map[s->color_format].linear;
    bool mipmapped = !linear && s->levels > 1;

    if (!width || !height || width > MAX_REPLACEMENT_DIM ||
        height > MAX_REPLACEMENT_DIM) {
        g_free(rgba);
        return NULL;
    }

    if (linear) {
        /* Linear textures are addressed by pixel, with one scale factor for
         * both axes, so the shape must be kept. */
        if ((uint64_t)width * s->height != (uint64_t)height * s->width ||
            width % s->width || (size_t)width * height * 4 >
            MAX_REPLACEMENT_SIZE) {
            g_free(rgba);
            return NULL;
        }
    }

    TextureReplacement *rep = g_new0(TextureReplacement, 1);
    rep->scale = linear ? (float)width / s->width : 1.0f;

    for (;;) {
        size_t size = 0;
        unsigned int w = width, h = height;
        rep->levels = 0;
        do {
            size_t level_size = (size_t)w * h * 4;
            rep->level[rep->levels].width = w;
            rep->level[rep->levels].height = h;
            rep->level[rep->levels].offset = size;
            rep->level[rep->levels].size = level_size;
            rep->levels++;
            size += level_size;
            if (w == 1 && h == 1) {
                break;
            }
            w = MAX(w / 2, 1);
            h = MAX(h / 2, 1);
        } while (mipmapped);
        rep->size = size;

        if (size <= MAX_REPLACEMENT_SIZE) {
            break;
        }

        /* Too large to upload: halve it and try again */
        w = MAX(width / 2, 1);
        h = MAX(height / 2, 1);
        uint8_t *half = g_malloc((size_t)w * h * 4);
        downsample(rgba, width, height, half, w, h);
        g_free(rgba);
        rgba = half;
        width = w;
        height = h;
    }

    rep->data = g_realloc(rgba, rep->size);
    for (unsigned int i = 1; i < rep->levels; i++) {
        downsample(rep->data + rep->level[i - 1].offset,
                   rep->level[i - 1].width, rep->level[i - 1].height,
                   rep->data + rep->level[i].offset, rep->level[i].width,
                   rep->level[i].height);
    }

    return rep;
}

void pgraph_texture_replacement_free(TextureReplacement *rep)
{
    if (rep) {
        g_free(rep->data);
        g_free(rep);
    }
}

TextureReplacement *pgraph_texture_replace(const TextureShape *s, uint64_t hash,
                                           const uint8_t *texture_data,
                                           const uint8_t *palette_data)
{
    bool dump = g_config.display.textures.dump;
    bool replace = g_config.display.textures.replace;

    if ((!dump && !replace) || !is_supported(s)) {
        return NULL;
    }

    if (dump && xemu_texture_pack_should_dump(hash, s->width, s->height)) {
        xemu_texture_pack_dump(
            hash, s->width, s->height,
            pgraph_texture_decode_rgba(s, texture_data, palette_data));
    }

    if (!replace) {
        return NULL;
    }

    unsigned int width, height;
    uint8_t *rgba = xemu_texture_pack_load(hash, &width, &height);
    if (!rgba) {
        return NULL;
    }

    TextureReplacement *rep =
        pgraph_texture_replacement_create(s, rgba, width, height);
    if (!rep) {
        fprintf(stderr,
                "texture pack: %016" PRIx64 ": can't use a %ux%u image for a "
                "%ux%u texture\n",
                hash, width, height, s->width, s->height);
    }
    return rep;
}
