/*
Copyright (C) 1996-1997 Id Software, Inc.

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.

See the GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program; if not, write to the Free Software
Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA  02111-1307, USA.

*/
/* xgl_texture.c: bounded CPU indexed materials, never XGL texture objects. */
#include "quakedef.h"
#include "xgl_render.h"
#include "xgl_audio.h"
#include <stdlib.h>
#include <string.h>

#define XGL_MAX_MATERIALS 2048
#define XGL_MATERIAL_NAME (MAX_QPATH + 32)
#define XGL_MATERIAL_BYTES (8UL * 1024UL * 1024UL)
#define XGL_MAX_IMAGE_PIXELS (1024UL * 1024UL)
#define XGL_FILTER_LEVELS 12

typedef struct {
    char name[XGL_MATERIAL_NAME];
    int width, height;
    /* map_owned: loaded for the map, not for a model that outlives it.
     * map_stale: of a map that is going, and not asked for again yet. */
    qboolean alpha, has_alpha, map_owned, map_stale;
    byte *pixels, *filtered;
    size_t filter_bytes, filter_offset[XGL_FILTER_LEVELS];
    int filter_levels, filter_attempted;
    /* The mean color of the whole image, once it has been asked for. */
    int averaged;
    byte average[3];
    unsigned int revision;
} xgl_material_t;

static xgl_material_t xgl_materials[XGL_MAX_MATERIALS];
static size_t xgl_material_bytes;
static unsigned int xgl_material_revision;

/* Called by the model loader; alias/cache and startup materials remain live. */
void XGL_TextureMarkMap (int id);
void XGL_TextureClearMap (void);
void XGL_TextureSweepMap (void);

void XGL_TextureInit (void)
{
    /* Static storage starts empty. Repeated renderer setup must not invalidate
     * material IDs retained by the engine alias cache. Shutdown owns freeing. */
}

void XGL_TextureShutdown (void)
{
    int i;
    XGL_WorldBuildsStop();
    for (i = 0; i < XGL_MAX_MATERIALS; ++i) {
        free (xgl_materials[i].pixels);
        free (xgl_materials[i].filtered);
    }
    memset (xgl_materials, 0, sizeof(xgl_materials));
    xgl_material_bytes = 0;
}

void XGL_TextureMarkMap (int id)
{
    if (id > 0 && id <= XGL_MAX_MATERIALS && xgl_materials[id-1].pixels) {
        xgl_materials[id-1].map_owned = true;
        xgl_materials[id-1].map_stale = false;
    }
}

/* A map is going. Its materials are kept while the next one loads: one
 * that is asked for again, the same texels under the same name, stays as
 * it is, with its reduced images and its revision, so that whatever was
 * worked out from it still holds. Most of a map's textures are the last
 * map's too, and all of them when it is the same map again. */
void XGL_TextureClearMap (void)
{
    int i;
    for (i = 0; i < XGL_MAX_MATERIALS; ++i)
        if (xgl_materials[i].pixels && xgl_materials[i].map_owned)
            xgl_materials[i].map_stale = true;
}

/* Release the going map's materials that were not asked for again, all but
 * `keep`: when the new map has loaded, or sooner if their room or their
 * places are wanted. Returns how many went. */
static int XGL_ReleaseStaleMaterials (const xgl_material_t *keep)
{
    xgl_material_t *material;
    int i, released;
    released = 0;
    for (i = 0; i < XGL_MAX_MATERIALS; ++i)
    {
        material = &xgl_materials[i];
        if (!material->pixels || !material->map_owned || !material->map_stale || material == keep)
            continue;
        /* The worker may be building a mesh from it. */
        if (!released) XGL_WorldBuildsStop();
        xgl_material_bytes -= (size_t)material->width * material->height + material->filter_bytes;
        free (material->pixels);
        free (material->filtered);
        memset (material, 0, sizeof(*material));
        ++released;
    }
    return released;
}

void XGL_TextureSweepMap (void)
{
    XGL_ReleaseStaleMaterials (NULL);
}

/* Filtering is an optional cache. Indexed assets always have priority within
 * the same 8 MiB heap budget, and live material IDs are never evicted. */
static void XGL_ClearTextureFilters(void)
{
    int i;
    xgl_material_t *material;
    /* The worker may be building a mesh from them, and makes none itself. */
    XGL_WorldBuildsStop();
    for (i = 0; i < XGL_MAX_MATERIALS; ++i) {
        material = &xgl_materials[i];
        xgl_material_bytes -= material->filter_bytes;
        free(material->filtered);
        material->filtered = NULL;
        material->filter_bytes = 0;
        material->filter_levels = material->filter_attempted = 0;
    }
}

int XGL_LoadTexture (char *identifier, int width, int height, byte *data,
                    qboolean mipmap, qboolean alpha)
{
    int i, slot;
    size_t pixels, previous;
    xgl_material_t *material;
    (void)mipmap; /* Original texels are sampled; no GPU texture or mip upload. */
    if (!identifier || strlen(identifier) >= XGL_MATERIAL_NAME || !data ||
        width <= 0 || width > 2048 || height <= 0 || height > 2048 ||
        (size_t)width > XGL_MAX_IMAGE_PIXELS / (size_t)height)
    {
        Sys_Error ("XGL_LoadTexture: invalid name or dimensions (%dx%d)", width, height);
        return 0;
    }
    pixels = (size_t)width * height;
    slot = -1;
    for (i = 0; i < XGL_MAX_MATERIALS; ++i)
    {
        material = &xgl_materials[i];
        if (!material->pixels)
        {
            if (slot < 0) slot = i;
            continue;
        }
        /* Empty identifiers request independent materials, like GL_LoadTexture. */
        if (*identifier && !strcmp(material->name, identifier))
        {
            slot = i;
            break;
        }
    }
    if (slot < 0 && XGL_ReleaseStaleMaterials (NULL))
    {
        /* The going map's leftovers held every place. */
        for (i = 0; i < XGL_MAX_MATERIALS && slot < 0; ++i)
            if (!xgl_materials[i].pixels) slot = i;
    }
    if (slot < 0)
    {
        Sys_Error ("XGL_LoadTexture: %d CPU material slots exhausted", XGL_MAX_MATERIALS);
        return 0;
    }
    material = &xgl_materials[slot];
    /* Whoever asks for a material has it: the map's loader says so again
     * for its own, and nobody else's is released with a map. */
    material->map_owned = material->map_stale = false;
    previous = material->pixels ? (size_t)material->width * material->height : 0;
    if (previous == pixels && material->width == width && material->height == height &&
        material->alpha == alpha && !memcmp(material->pixels, data, pixels))
        return slot + 1;
    if (xgl_material_bytes - previous - material->filter_bytes > XGL_MATERIAL_BYTES - pixels)
        XGL_ReleaseStaleMaterials (material);
    if (xgl_material_bytes - previous - material->filter_bytes > XGL_MATERIAL_BYTES - pixels)
        XGL_ClearTextureFilters();
    if (xgl_material_bytes - previous - material->filter_bytes > XGL_MATERIAL_BYTES - pixels)
    {
        Sys_Error ("XGL_LoadTexture: 8 MiB CPU material budget exhausted loading %s", identifier);
        return 0;
    }
    /* Stable slots preserve aliases whose cached model still references an ID.
     * Release a replacement first so registry allocations stay within budget.
     * The worker may be building a mesh from what is replaced. */
    if (material->pixels) XGL_WorldBuildsStop();
    free (material->pixels);
    free (material->filtered);
    xgl_material_bytes -= material->filter_bytes;
    material->filtered = NULL;
    material->filter_bytes = 0;
    material->filter_levels = material->filter_attempted = 0;
    material->averaged = 0;
    material->pixels = (byte *)malloc (pixels);
    if (!material->pixels)
    {
        Sys_Error ("XGL_LoadTexture: unable to allocate %lu indexed bytes", (unsigned long)pixels);
        return 0;
    }
    memcpy (material->pixels, data, pixels);
    strcpy (material->name, identifier);
    material->width = width;
    material->height = height;
    material->alpha = alpha;
    material->has_alpha = alpha && memchr(data, 255, pixels) != NULL;
    if (++xgl_material_revision == 0) ++xgl_material_revision;
    material->revision = xgl_material_revision;
    xgl_material_bytes = xgl_material_bytes - previous + pixels;
    return slot + 1;
}

/* The animated world path uses the palette index directly for gamma-ready
 * colors. Keep wrapping and cutout coverage identical to ordinary samples. */
qboolean XGL_SampleTextureIndex (int id, float s, float t, int *result)
{
    xgl_material_t *material;
    int x, y, index;
    if (!result || id <= 0 || id > XGL_MAX_MATERIALS ||
        !(s > -1000000000.0f && s < 1000000000.0f &&
          t > -1000000000.0f && t < 1000000000.0f))
        return false;
    material = &xgl_materials[id-1];
    if (!material->pixels)
        return false;
    /* Repeat normalized coordinates, including negative world/water UVs.
     * The bounded conversion avoids per-sample floor/fmod library calls. */
    s -= (float)(int)s;
    t -= (float)(int)t;
    if (s < 0) s += 1;
    if (t < 0) t += 1;
    x = (int)(s * material->width);
    y = (int)(t * material->height);
    if (x >= material->width) x = material->width - 1;
    if (y >= material->height) y = material->height - 1;
    index = material->pixels[y * material->width + x];
    if (material->alpha && index == 255)
        return false;
    *result = index;
    return true;
}

qboolean XGL_SampleTexture (int id, float s, float t, float rgb[3],
                           const byte *translation)
{
    int index;
    if (!rgb || !XGL_SampleTextureIndex(id, s, t, &index))
        return false;
    if (translation)
        index = translation[index];
    rgb[0] = xgl_palette[index*3] * (1.0f/255.0f);
    rgb[1] = xgl_palette[index*3+1] * (1.0f/255.0f);
    rgb[2] = xgl_palette[index*3+2] * (1.0f/255.0f);
    return true;
}


unsigned int XGL_TextureRevision(int id)
{
    if (id <= 0 || id > XGL_MAX_MATERIALS || !xgl_materials[id-1].pixels) return 0;
    return xgl_materials[id-1].revision;
}

qboolean XGL_TextureHasAlpha(int id)
{
    if (id <= 0 || id > XGL_MAX_MATERIALS || !xgl_materials[id-1].pixels) return false;
    return xgl_materials[id-1].has_alpha;
}

/* The palette indices of a material's texels, top row first, with its size;
 * NULL when there is no such material or it has transparent texels. For
 * work that reads every texel. They stay valid until the material is next
 * loaded or released. */
const byte *XGL_TextureTexels(int id, int *width, int *height)
{
    xgl_material_t *material;
    if (id <= 0 || id > XGL_MAX_MATERIALS) return NULL;
    material = &xgl_materials[id-1];
    if (!material->pixels || material->has_alpha) return NULL;
    if (width) *width = material->width;
    if (height) *height = material->height;
    return material->pixels;
}

static void XGL_BuildTextureFilter(xgl_material_t *material);

/* The mean color of a whole texture image, every texel counted once. It is
 * worked out when first asked for and kept until the image is replaced. The
 * main thread and the worker may both ask: each would store the same bytes,
 * and the mark that they are there is set after them. */
qboolean XGL_TextureAverage(int id, byte rgb[3])
{
    xgl_material_t *material;
    unsigned long count[256], sum[3], total;
    const byte *pixel, *end;
    int i, c;
    if (!rgb || id <= 0 || id > XGL_MAX_MATERIALS) return false;
    material = &xgl_materials[id-1];
    if (!material->pixels || material->width <= 0 || material->height <= 0) return false;
    if (!material->averaged) {
        /* How often each palette entry occurs, then one sum over the
         * palette: a pass of byte reads over the image. */
        memset(count, 0, sizeof(count));
        pixel = material->pixels;
        end = pixel + (size_t)material->width * material->height;
        while (pixel < end) ++count[*pixel++];
        total = (unsigned long)material->width * material->height;
        sum[0] = sum[1] = sum[2] = 0;
        for (i = 0; i < 256; ++i) {
            if (!count[i]) continue;
            /* At most 1024x1024 texels of 255: within 32 bits. */
            for (c = 0; c < 3; ++c) sum[c] += count[i] * xgl_palette[i * 3 + c];
        }
        for (c = 0; c < 3; ++c) material->average[c] = (byte)((sum[c] + total / 2) / total);
        material->averaged = 1;
    }
    rgb[0] = material->average[0]; rgb[1] = material->average[1]; rgb[2] = material->average[2];
    return true;
}

void XGL_TexturePrepare(int id)
{
    xgl_material_t *material;
    if (id <= 0 || id > XGL_MAX_MATERIALS) return;
    material = &xgl_materials[id-1];
    /* As the box sampler does, the first time it has a wide box to fill. */
    if (material->pixels && !material->has_alpha) XGL_BuildTextureFilter(material);
}

/* RGB averages never interpolate palette indices. Every level covers the
 * complete repeating image; odd final rows/columns are included. */
static void XGL_BuildTextureFilter(xgl_material_t *material)
{
    size_t bytes, offset;
    int width, height, next_width, next_height, level, x, y, c;
    int sx, sy, x0, x1, y0, y1, count, index, block, weight, wx, wy;
    unsigned int sum;
    const byte *source, *first, *second;
    byte *target, *out;
    if (material->filter_attempted) return;
    material->filter_attempted = 1;
    width = material->width; height = material->height;
    bytes = 0; level = 0;
    while ((width > 1 || height > 1) && level < XGL_FILTER_LEVELS) {
        width = (width + 1) / 2; height = (height + 1) / 2;
        material->filter_offset[level++] = bytes;
        bytes += (size_t)width * height * 3;
    }
    if (!bytes || bytes > XGL_MATERIAL_BYTES - xgl_material_bytes) return;
    material->filtered = (byte *)malloc(bytes);
    if (!material->filtered) return;
    material->filter_bytes = bytes; material->filter_levels = level;
    xgl_material_bytes += bytes;
    source = material->pixels;
    width = material->width; height = material->height;
    for (level = 0; level < material->filter_levels; ++level) {
        next_width = (width + 1) / 2; next_height = (height + 1) / 2;
        block = 1 << level;
        offset = material->filter_offset[level];
        target = material->filtered + offset;
        if (!(width & 1) && !(height & 1) &&
            width * block == material->width && height * block == material->height) {
            /* Every cell here stands for as many texels as every other, and
             * each new cell takes four whole ones: their plain mean is the
             * weighted one, rounded the same way. All but the last levels
             * of an ordinary texture are made here. */
            first = source; out = target;
            for (y = 0; y < next_height; ++y) {
                if ((y & 31) == 0) XGL_AudioUpdate();
                if (level) {
                    second = first + (size_t)width * 3;
                    for (x = 0; x < next_width; ++x, first += 6, second += 6, out += 3) {
                        out[0] = (byte)((first[0] + first[3] + second[0] + second[3] + 2) >> 2);
                        out[1] = (byte)((first[1] + first[4] + second[1] + second[4] + 2) >> 2);
                        out[2] = (byte)((first[2] + first[5] + second[2] + second[5] + 2) >> 2);
                    }
                    first = second;
                } else {
                    second = first + width;
                    for (x = 0; x < next_width; ++x, first += 2, second += 2, out += 3) {
                        const byte *a = xgl_palette + first[0] * 3, *b = xgl_palette + first[1] * 3;
                        const byte *c2 = xgl_palette + second[0] * 3, *d = xgl_palette + second[1] * 3;
                        out[0] = (byte)((a[0] + b[0] + c2[0] + d[0] + 2) >> 2);
                        out[1] = (byte)((a[1] + b[1] + c2[1] + d[1] + 2) >> 2);
                        out[2] = (byte)((a[2] + b[2] + c2[2] + d[2] + 2) >> 2);
                    }
                    first = second;
                }
            }
            source = target; width = next_width; height = next_height;
            continue;
        }
        for (y = 0; y < next_height; ++y) {
            if ((y & 31) == 0) XGL_AudioUpdate();
            y0 = y * 2; y1 = y0 + 2; if (y1 > height) y1 = height;
            for (x = 0; x < next_width; ++x) {
                x0 = x * 2; x1 = x0 + 2; if (x1 > width) x1 = width;
                wx = x1 * block; if (wx > material->width) wx = material->width;
                wy = y1 * block; if (wy > material->height) wy = material->height;
                count = (wx - x0 * block) * (wy - y0 * block);
                for (c = 0; c < 3; ++c) {
                    sum = 0;
                    for (sy = y0; sy < y1; ++sy)
                        for (sx = x0; sx < x1; ++sx) {
                            index = sy * width + sx;
                            wx = material->width - sx * block; if (wx > block) wx = block;
                            wy = material->height - sy * block; if (wy > block) wy = block;
                            weight = wx * wy;
                            sum += weight * (level ? source[index * 3 + c] :
                                xgl_palette[source[index] * 3 + c]);
                        }
                    target[(y * next_width + x) * 3 + c] = (byte)((sum + count / 2) / count);
                }
            }
        }
        source = target; width = next_width; height = next_height;
    }
}

qboolean XGL_SampleTextureFiltered(int id, float s, float t,
                                  float footprint_s, float footprint_t,
                                  float rgb[3], const byte *translation)
{
    xgl_material_t *material;
    float extent, fs, ft, xfrac, yfrac, samples[3], sum[3];
    const byte *pixels;
    int level, width, height, x0, x1, y0, y1, x, y, c, count;
    if (!XGL_SampleTexture(id, s, t, rgb, translation)) return false;
    if (!(footprint_s >= 0 && footprint_s < 1000000000.0f &&
          footprint_t >= 0 && footprint_t < 1000000000.0f)) return true;
    material = &xgl_materials[id-1];
    fs = footprint_s * material->width; ft = footprint_t * material->height;
    extent = fs > ft ? fs : ft;
    if (extent < 2) return true;
    if (!translation && !material->has_alpha) {
        XGL_BuildTextureFilter(material);
        if (material->filtered) {
            level = 0; width = (material->width + 1) / 2;
            height = (material->height + 1) / 2;
            while (extent >= 4 && level + 1 < material->filter_levels) {
                extent *= .5f; ++level;
                width = (width + 1) / 2; height = (height + 1) / 2;
            }
            s -= (float)(int)s; t -= (float)(int)t;
            if (s < 0) s += 1;
            if (t < 0) t += 1;
            fs = s * width - .5f; ft = t * height - .5f;
            x0 = (int)fs; y0 = (int)ft;
            if (fs < 0) --x0;
            if (ft < 0) --y0;
            xfrac = fs - x0; yfrac = ft - y0;
            if (x0 < 0) x0 += width;
            if (y0 < 0) y0 += height;
            x1 = x0 + 1; if (x1 == width) x1 = 0;
            y1 = y0 + 1; if (y1 == height) y1 = 0;
            pixels = material->filtered + material->filter_offset[level];
            for (c = 0; c < 3; ++c) {
                fs = pixels[(y0 * width + x0) * 3 + c] * (1 - xfrac) +
                     pixels[(y0 * width + x1) * 3 + c] * xfrac;
                ft = pixels[(y1 * width + x0) * 3 + c] * (1 - xfrac) +
                     pixels[(y1 * width + x1) * 3 + c] * xfrac;
                rgb[c] = (fs * (1 - yfrac) + ft * yfrac) / 255.0f;
            }
            return true;
        }
    }
    /* Optional-cache exhaustion and translated/cutout materials use a fixed
     * 4x4 footprint average. Coverage remains the original center sample. */
    if (footprint_s > 1) footprint_s = 1;
    if (footprint_t > 1) footprint_t = 1;
    sum[0] = sum[1] = sum[2] = 0; count = 0;
    for (y = 0; y < 4; ++y)
        for (x = 0; x < 4; ++x)
            if (XGL_SampleTexture(id, s + ((x + .5f) / 4 - .5f) * footprint_s,
                                 t + ((y + .5f) / 4 - .5f) * footprint_t, samples, translation)) {
                for (c = 0; c < 3; ++c) sum[c] += samples[c];
                ++count;
            }
    if (count) for (c = 0; c < 3; ++c) rgb[c] = sum[c] / count;
    return true;
}

/* The mean color of a box of texels about `footprint` wide, centered on a
 * point: four cells of the reduced image whose cells are half that width,
 * averaged with integers only. The world mesh builder takes a great many
 * samples, and this costs a fraction of the interpolating sampler above.
 * Coordinates are in texels and repeat. Cutout materials, and any material
 * whose reduced images did not fit the budget, give their nearest texel. */
qboolean XGL_SampleTextureBox(int id, float s, float t, float footprint, byte rgb[3])
{
    xgl_material_t *material;
    const byte *cells, *row0, *row1;
    int x, y, level, cell, width, height, x0, x1, y0, y1, c, index;
    if (!rgb || id <= 0 || id > XGL_MAX_MATERIALS ||
        !(s > -1000000000.0f && s < 1000000000.0f &&
          t > -1000000000.0f && t < 1000000000.0f)) return false;
    material = &xgl_materials[id-1];
    if (!material->pixels) return false;
    /* The texel the point lies in: the conversion rounds toward zero, which
     * below zero is the texel after. */
    x = (int)s; y = (int)t;
    if (s < x) --x;
    if (t < y) --y;
    if (!(material->width & (material->width - 1))) x &= material->width - 1;
    else { x %= material->width; if (x < 0) x += material->width; }
    if (!(material->height & (material->height - 1))) y &= material->height - 1;
    else { y %= material->height; if (y < 0) y += material->height; }
    if (footprint >= 4 && !material->has_alpha) {
        XGL_BuildTextureFilter(material);
        if (material->filtered) {
            level = 0; cell = 2;
            width = (material->width + 1) / 2; height = (material->height + 1) / 2;
            while (cell * 4 <= footprint && level + 1 < material->filter_levels) {
                cell *= 2; ++level;
                width = (width + 1) / 2; height = (height + 1) / 2;
            }
            /* The cell boundary nearest the point has two cells either side. */
            x1 = (x + cell / 2) >> (level + 1); y1 = (y + cell / 2) >> (level + 1);
            x0 = x1 - 1; y0 = y1 - 1;
            if (x0 < 0) x0 = width - 1;
            if (y0 < 0) y0 = height - 1;
            if (x1 >= width) x1 = 0;
            if (y1 >= height) y1 = 0;
            cells = material->filtered + material->filter_offset[level];
            row0 = cells + (size_t)y0 * width * 3; row1 = cells + (size_t)y1 * width * 3;
            for (c = 0; c < 3; ++c)
                rgb[c] = (byte)((row0[x0 * 3 + c] + row0[x1 * 3 + c] +
                                 row1[x0 * 3 + c] + row1[x1 * 3 + c] + 2) >> 2);
            return true;
        }
    }
    index = material->pixels[y * material->width + x];
    rgb[0] = xgl_palette[index * 3];
    rgb[1] = xgl_palette[index * 3 + 1];
    rgb[2] = xgl_palette[index * 3 + 2];
    return true;
}
