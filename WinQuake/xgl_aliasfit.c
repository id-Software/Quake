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
/* xgl_aliasfit.c: the colors at the corners of a model's triangles that
 * bring the picture nearest its skin.
 *
 * A model is drawn as colored triangles. Its skin is read only at their
 * corners and the colors run evenly between, so what a triangle shows of
 * the skin inside it is decided by three colors. The texel a corner lands
 * on is a poor choice for one of them: a skin is full of grain, and a
 * corner that lands on a dark speck darkens everything around it. The mean
 * of the skin around the corner is steadier but flat: the run of colors
 * between corners is a blur already, and blurring the corners as well
 * takes the highlights off.
 *
 * Here the corner colors are found all together, as those whose run across
 * the triangles differs least from the skin, summed in squares over every
 * texel under the model. Where the skin is lighter between corners than at
 * them, the corners come out lighter than the skin is there, and the run
 * between is nearer right.
 *
 * Corners at one place on the skin have one color, whichever triangles they
 * belong to and whichever vertices of the model they are; a vertex on a
 * seam of the skin, which has two places on it, has two. The colors are
 * the solution of a set of equations with one unknown for each such place:
 * for every triangle, how much the three corners count toward one another
 * (an exact figure, from its area on the skin) and what each should come
 * to (the mean of the skin under the triangle, weighted toward the corner,
 * from its texels). The equations are well behaved whatever the triangles,
 * and a few sweeps from the plain means settle them.
 *
 * Each color is kept as the nearest of the skin's own colors, a palette
 * index like any texel: what is drawn stays among the colors the skin was
 * painted in, and nothing downstream knows the difference. */
#include "quakedef.h"
#include "xgl_render.h"
#include "xgl_audio.h"

/* A triangle with less of the skin than this, in texels, says nothing. */
#define XGL_FIT_LEAST_AREA .001f
/* A corner must have this share of a triangle's texels' weight for the
 * mean toward it to be told from the mean of them all. */
#define XGL_FIT_LEAST_WEIGHT .001
/* Skin coordinates, as shares of the skin, beyond which a model is taken
 * to be malformed; and the most texels looked at, as multiples of the
 * skin's, before it is. */
#define XGL_FIT_FARTHEST 8.0f
#define XGL_FIT_MOST_LOOKS 64
/* Sweeps of the equations, each bringing the colors at least two fifths
 * nearer their solution, and how far a sweep steps. */
#define XGL_FIT_SWEEPS 6
#define XGL_FIT_STEP .8f

typedef struct {
    const byte *texels;
    int width, height;
    /* What a texel of each index is drawn as: after translation, its palette
     * index and that index's color. */
    byte drawn[256];
    float color[256][3];
    /* The triangles the commands come to: three places for each. */
    int triangles, leaves, *corner;
    /* The places: where on the skin, as shares of it, two numbers each. */
    int places, *table;
    unsigned int mask;
    float *place;
    int failed;
} xgl_fit_t;

/* The number of the place at (s, t), new or met before. Places are the
 * same when their coordinates are, bit for bit: the middles of an edge
 * come to the same figures from either triangle that has it. */
static int XGL_FitPlace (xgl_fit_t *fit, float s, float t)
{
    unsigned int key[2], slot;
    float both[2];
    int number;
    both[0] = s; both[1] = t;
    memcpy(key, both, sizeof(key));
    slot = (key[0] * 2654435761U) ^ (key[1] * 2246822519U);
    slot = (slot ^ (slot >> 15)) & fit->mask;
    while ((number = fit->table[slot]) != 0) {
        if (!memcmp(fit->place + 2 * (number - 1), both, sizeof(both))) return number - 1;
        slot = (slot + 1) & fit->mask;
    }
    number = fit->places++;
    fit->place[2 * number] = s;
    fit->place[2 * number + 1] = t;
    fit->table[slot] = number + 1;
    return number;
}

/* Divided as the renderer divides a triangle, in its order, with its
 * arithmetic: see XGL_EntityTriangleCached and XGL_EntityMidpoint. */
static void XGL_FitTriangle (xgl_fit_t *fit, const float *a, const float *b, const float *c, int depth)
{
    float ab[2], bc[2], ca[2];
    int i, *corner;
    if (depth > 0) {
        for (i = 0; i < 2; ++i) {
            ab[i] = (a[i] + b[i]) * .5f;
            bc[i] = (b[i] + c[i]) * .5f;
            ca[i] = (c[i] + a[i]) * .5f;
        }
        XGL_FitTriangle(fit, a, ab, ca, depth - 1);
        XGL_FitTriangle(fit, ab, b, bc, depth - 1);
        XGL_FitTriangle(fit, ca, bc, c, depth - 1);
        XGL_FitTriangle(fit, ab, bc, ca, depth - 1);
        return;
    }
    if (fit->leaves >= fit->triangles) { fit->failed = 1; return; }
    corner = fit->corner + 3 * fit->leaves++;
    corner[0] = XGL_FitPlace(fit, a[0], a[1]);
    corner[1] = XGL_FitPlace(fit, b[0], b[1]);
    corner[2] = XGL_FitPlace(fit, c[0], c[1]);
}

/* The commands' strips and fans, as the renderer reads them. */
static void XGL_FitCommands (xgl_fit_t *fit, const int *commands, int vertices, int depth)
{
    float a[2], b[2], v[2];
    int count, consumed, fan, i;
    consumed = 0;
    a[0] = a[1] = b[0] = b[1] = 0;
    while ((count = *commands++) != 0 && !fit->failed) {
        if (count > vertices - consumed || count < -(vertices - consumed)) { fit->failed = 1; return; }
        fan = count < 0;
        if (fan) count = -count;
        for (i = 0; i < count; ++i) {
            /* Floats in an int list: read without assuming how they are
             * aligned or aliased. */
            memcpy(v, commands, sizeof(v));
            commands += 2;
            if (!(v[0] > -XGL_FIT_FARTHEST && v[0] < XGL_FIT_FARTHEST &&
                  v[1] > -XGL_FIT_FARTHEST && v[1] < XGL_FIT_FARTHEST)) { fit->failed = 1; return; }
            if (i == 0) { a[0] = v[0]; a[1] = v[1]; }
            else if (i == 1) { b[0] = v[0]; b[1] = v[1]; }
            else {
                if (!fan && (i & 1)) XGL_FitTriangle(fit, b, a, v, depth);
                else XGL_FitTriangle(fit, a, b, v, depth);
                if (!fan) { a[0] = b[0]; a[1] = b[1]; }
                b[0] = v[0]; b[1] = v[1];
            }
        }
        consumed += count;
    }
}

/* The texel the renderer reads for a corner at this place: the same
 * arithmetic as XGL_SampleTextureIndex. */
static int XGL_FitTexel (const xgl_fit_t *fit, float s, float t)
{
    int x, y;
    s -= (float)(int)s;
    t -= (float)(int)t;
    if (s < 0) s += 1;
    if (t < 0) t += 1;
    x = (int)(s * fit->width);
    y = (int)(t * fit->height);
    if (x >= fit->width) x = fit->width - 1;
    if (y >= fit->height) y = fit->height - 1;
    return fit->texels[y * fit->width + x];
}

static int XGL_FitWrap (int value, int size)
{
    value %= size;
    return value < 0 ? value + size : value;
}

/* Three palette indices for each triangle that a model's commands come to
 * at this depth of subdivision, in the order the renderer draws them and
 * keeps their colors: the best fit of the colors run between its corners
 * to its skin. A corner that no texel speaks for has the texel it lands
 * on, as it would without any of this.
 *
 * commands is the model's list of strips and fans, with skin coordinates
 * as shares of the skin, for no more than `vertices` vertices; it must not
 * be in memory that servicing sound can move, since sound is serviced here.
 * texels are the skin's palette indices, top row first; translation, if
 * any, is what each index is drawn as instead; palette has three bytes for
 * each index. faces is how many triangles the commands are known to come to.
 *
 * Returns 0, having written nothing, where there is nothing to fit or no
 * memory to do it in, or the commands are not what they were said to be. */
int XGL_AliasFit (const int *commands, int vertices, int depth,
                  const byte *texels, int width, int height,
                  const byte *translation, const byte *palette,
                  byte *indices, int faces)
{
    xgl_fit_t fit;
    float *area, *diagonal, *wanted, *value, *rest, *x, *r;
    float corner[3][2], minimum[2], maximum[2], denominator, step[2], start[2], w0, w1, w2;
    float share, sum[3], candidate[256][3], best, distance, difference;
    double weight[3], color[3][3], total[3], mean[3], looks, most;
    byte used[256], candidates[256], *chosen;
    const float *rgb;
    const byte *row;
    int *ids, leaf, i, k, c, x0, x1, y0, y1, px, py, texel, count, wrap, sweep, number, result;
    unsigned int capacity;
    if (!commands || !texels || !palette || !indices || depth < 0 || depth > 2 ||
        width < 1 || height < 1 || vertices < 3 || faces < 1 || faces > 65536) return 0;
    memset(&fit, 0, sizeof(fit));
    fit.texels = texels; fit.width = width; fit.height = height;
    fit.triangles = faces;
    for (i = 0; i < 256; ++i) {
        fit.drawn[i] = translation ? translation[i] : (byte)i;
        for (c = 0; c < 3; ++c) fit.color[i][c] = palette[fit.drawn[i] * 3 + c];
    }
    area = diagonal = NULL; chosen = NULL;
    result = 0;
    /* Fewer than half the slots are ever taken. */
    for (capacity = 16; capacity < 6U * (unsigned int)faces; capacity *= 2) {}
    fit.mask = capacity - 1;
    fit.corner = (int *)malloc((size_t)faces * 3 * sizeof(int));
    fit.place = (float *)malloc((size_t)faces * 6 * sizeof(float));
    fit.table = (int *)malloc((size_t)capacity * sizeof(int));
    if (!fit.corner || !fit.place || !fit.table) goto done;
    memset(fit.table, 0, (size_t)capacity * sizeof(int));
    XGL_FitCommands(&fit, commands, vertices, depth);
    /* The commands are not looked at again, and sound may be serviced. */
    if (fit.failed || fit.leaves != faces) goto done;
    area = (float *)malloc((size_t)faces * sizeof(float));
    diagonal = (float *)malloc((size_t)fit.places * 10 * sizeof(float));
    chosen = (byte *)malloc((size_t)fit.places * 2);
    if (!area || !diagonal || !chosen) goto done;
    wanted = diagonal + fit.places;
    value = wanted + 3 * fit.places;
    rest = value + 3 * fit.places;
    memset(diagonal, 0, (size_t)fit.places * 4 * sizeof(float));
    memset(used, 0, sizeof(used));
    looks = 0;
    most = (double)XGL_FIT_MOST_LOOKS * width * height + 4096.0 * faces;
    for (leaf = 0, ids = fit.corner; leaf < faces; ++leaf, ids += 3) {
        if ((leaf & 63) == 63) XGL_AudioUpdate();
        area[leaf] = 0;
        for (k = 0; k < 3; ++k) {
            corner[k][0] = fit.place[2 * ids[k]] * width;
            corner[k][1] = fit.place[2 * ids[k] + 1] * height;
        }
        denominator = (corner[1][1] - corner[2][1]) * (corner[0][0] - corner[2][0]) +
                      (corner[2][0] - corner[1][0]) * (corner[0][1] - corner[2][1]);
        if (!((float)fabs(denominator) * .5f > XGL_FIT_LEAST_AREA)) continue;
        for (i = 0; i < 2; ++i) {
            minimum[i] = maximum[i] = corner[0][i];
            for (k = 1; k < 3; ++k) {
                if (corner[k][i] < minimum[i]) minimum[i] = corner[k][i];
                if (corner[k][i] > maximum[i]) maximum[i] = corner[k][i];
            }
        }
        x0 = (int)floor(minimum[0]); x1 = (int)floor(maximum[0]);
        y0 = (int)floor(minimum[1]); y1 = (int)floor(maximum[1]);
        looks += (double)(x1 - x0 + 1) * (y1 - y0 + 1);
        if (looks > most) goto done;
        wrap = x0 < 0 || y0 < 0 || x1 >= width || y1 >= height;
        /* Each corner's share of a texel, by where the texel's middle is:
         * the first two run evenly along a row, and the third is the rest. */
        step[0] = (corner[1][1] - corner[2][1]) / denominator;
        step[1] = (corner[2][1] - corner[0][1]) / denominator;
        count = 0;
        for (k = 0; k < 3; ++k) {
            weight[k] = 0;
            for (c = 0; c < 3; ++c) color[k][c] = 0;
        }
        for (py = y0; py <= y1; ++py) {
            start[0] = ((corner[1][1] - corner[2][1]) * (x0 + .5f - corner[2][0]) +
                        (corner[2][0] - corner[1][0]) * (py + .5f - corner[2][1])) / denominator;
            start[1] = ((corner[2][1] - corner[0][1]) * (x0 + .5f - corner[2][0]) +
                        (corner[0][0] - corner[2][0]) * (py + .5f - corner[2][1])) / denominator;
            row = texels + (size_t)(wrap ? XGL_FitWrap(py, height) : py) * width;
            for (px = x0; px <= x1; ++px) {
                w0 = start[0] + step[0] * (px - x0);
                w1 = start[1] + step[1] * (px - x0);
                w2 = 1 - w0 - w1;
                if (w0 < 0 || w1 < 0 || w2 < 0) continue;
                texel = row[wrap ? XGL_FitWrap(px, width) : px];
                rgb = fit.color[texel];
                used[fit.drawn[texel]] = 1;
                ++count;
                weight[0] += w0; weight[1] += w1;
                for (c = 0; c < 3; ++c) {
                    color[0][c] += w0 * rgb[c];
                    color[1][c] += w1 * rgb[c];
                    color[2][c] += rgb[c];
                }
            }
        }
        /* color[2] has every texel whole so far. */
        for (c = 0; c < 3; ++c) total[c] = color[2][c];
        weight[2] = count - weight[0] - weight[1];
        for (c = 0; c < 3; ++c) color[2][c] = total[c] - color[0][c] - color[1][c];
        if (!count) {
            /* Too thin to hold the middle of any texel: the one under its
             * own middle speaks for it. */
            texel = XGL_FitTexel(&fit,
                (fit.place[2 * ids[0]] + fit.place[2 * ids[1]] + fit.place[2 * ids[2]]) * (1.0f / 3),
                (fit.place[2 * ids[0] + 1] + fit.place[2 * ids[1] + 1] + fit.place[2 * ids[2] + 1]) * (1.0f / 3));
            used[fit.drawn[texel]] = 1;
            for (c = 0; c < 3; ++c) total[c] = fit.color[texel][c];
        }
        area[leaf] = (float)fabs(denominator) * .5f;
        for (k = 0; k < 3; ++k) {
            if (count && weight[k] > XGL_FIT_LEAST_WEIGHT * count)
                for (c = 0; c < 3; ++c) mean[c] = color[k][c] / weight[k];
            else for (c = 0; c < 3; ++c) mean[c] = count ? total[c] / count : total[c];
            diagonal[ids[k]] += area[leaf] * (1.0f / 6);
            for (c = 0; c < 3; ++c) wanted[3 * ids[k] + c] += area[leaf] * (1.0f / 3) * (float)mean[c];
        }
    }
    /* The skin's own colors are what the corners may have. */
    count = 0;
    for (i = 0; i < 256; ++i)
        if (used[i]) {
            candidates[count] = (byte)i;
            for (c = 0; c < 3; ++c) candidate[count][c] = palette[i * 3 + c];
            ++count;
        }
    if (!count) goto done;
    /* Begin from the plain mean of the skin around each place: a place
     * counts twice toward itself what it counts toward its neighbors. */
    for (i = 0; i < fit.places; ++i)
        for (c = 0; c < 3; ++c)
            value[3 * i + c] = diagonal[i] > 0 ? wanted[3 * i + c] / (2 * diagonal[i]) : 0;
    for (sweep = 0; sweep < XGL_FIT_SWEEPS; ++sweep) {
        XGL_AudioUpdate();
        memcpy(rest, wanted, (size_t)fit.places * 3 * sizeof(float));
        for (leaf = 0, ids = fit.corner; leaf < faces; ++leaf, ids += 3) {
            if (!(area[leaf] > 0)) continue;
            share = area[leaf] * (1.0f / 12);
            for (c = 0; c < 3; ++c)
                sum[c] = value[3 * ids[0] + c] + value[3 * ids[1] + c] + value[3 * ids[2] + c];
            for (k = 0; k < 3; ++k) {
                x = value + 3 * ids[k]; r = rest + 3 * ids[k];
                for (c = 0; c < 3; ++c) r[c] -= share * (x[c] + sum[c]);
            }
        }
        for (i = 0; i < fit.places; ++i)
            if (diagonal[i] > 0)
                for (c = 0; c < 3; ++c)
                    value[3 * i + c] += XGL_FIT_STEP * rest[3 * i + c] / diagonal[i];
    }
    /* chosen: for each place its index, and whether it has one. */
    for (i = 0; i < fit.places; ++i) {
        if ((i & 255) == 255) XGL_AudioUpdate();
        chosen[2 * i + 1] = diagonal[i] > 0;
        if (!chosen[2 * i + 1]) continue;
        x = value + 3 * i;
        for (c = 0; c < 3; ++c) {
            if (!(x[c] > 0)) x[c] = 0;
            if (x[c] > 255) x[c] = 255;
        }
        best = 0; number = 0;
        for (k = 0; k < count; ++k) {
            distance = 0;
            for (c = 0; c < 3; ++c) {
                difference = candidate[k][c] - x[c];
                distance += difference * difference;
            }
            if (!k || distance < best) { best = distance; number = k; }
        }
        chosen[2 * i] = candidates[number];
    }
    for (leaf = 0, ids = fit.corner; leaf < faces; ++leaf, ids += 3)
        for (k = 0; k < 3; ++k)
            indices[3 * leaf + k] = chosen[2 * ids[k] + 1] ? chosen[2 * ids[k]] :
                fit.drawn[XGL_FitTexel(&fit, fit.place[2 * ids[k]], fit.place[2 * ids[k] + 1])];
    result = 1;
done:
    free(chosen);
    free(diagonal);
    free(area);
    free(fit.table);
    free(fit.place);
    free(fit.corner);
    return result;
}
