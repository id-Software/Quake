/* Host contracts of fitting a model's corner colors to its skin. Nothing
 * here draws or measures time. */
#include <assert.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static void *fit_test_malloc(size_t bytes);
#define malloc fit_test_malloc
#include "../xgl_aliasfit.c"
#undef malloc

/* What is counted here is counted of the main thread's calls: one test has
 * a second thread fitting at the same time. */
static pthread_t main_thread;
static int allocation_fail_after = -1, allocations, audio_updates;
static void *fit_test_malloc(size_t bytes)
{
    if (!pthread_equal(pthread_self(), main_thread)) return malloc(bytes);
    ++allocations;
    if (allocation_fail_after == 0) return NULL;
    if (allocation_fail_after > 0) --allocation_fail_after;
    return malloc(bytes);
}
void XGL_AudioUpdate(void) { if (pthread_equal(pthread_self(), main_thread)) ++audio_updates; }

#define SKIN 64
/* How near the least misfit there could be a fit must come. */
#define XGL_TEST_NEAR_LEAST 1.02
#define MOST_FACES 1024
static byte skin[SKIN * SKIN], palette[768], fitted[MOST_FACES * 3];
static int commands[256], command_words, command_vertices, command_faces;

/* Index i is the gray i: a fitted index can be read as a level. */
static void gray_palette(void)
{
    int i;
    for (i = 0; i < 256; ++i) palette[i * 3] = palette[i * 3 + 1] = palette[i * 3 + 2] = (byte)i;
}

static void begin_commands(void)
{
    command_words = command_vertices = command_faces = 0;
}

/* A strip, or with fan a fan, of `count` vertices at these places on the
 * skin, in texels of a skin SKIN square. */
static void add_command(int fan, int count, const float *places)
{
    float uv[2];
    int i;
    commands[command_words++] = fan ? -count : count;
    for (i = 0; i < count; ++i) {
        uv[0] = places[2 * i] / SKIN;
        uv[1] = places[2 * i + 1] / SKIN;
        memcpy(commands + command_words, uv, sizeof(uv));
        command_words += 2;
    }
    command_vertices += count;
    command_faces += count - 2;
    commands[command_words] = 0;
    assert(command_words < 250);
}

static int fit(int depth)
{
    assert((command_faces << (2 * depth)) <= MOST_FACES);
    memset(fitted, 0xEE, sizeof(fitted));
    return XGL_AliasFit(commands, command_vertices, depth, skin, SKIN, SKIN, NULL, palette,
                        fitted, command_faces << (2 * depth));
}

/* The triangles the commands come to, as the renderer draws them, written
 * out independently of the code under test: three places each, in shares
 * of the skin. */
static float leaves[MOST_FACES][3][2];
static int leaf_count;
static void leaf(const float *a, const float *b, const float *c, int depth)
{
    float ab[2], bc[2], ca[2];
    int i;
    if (depth) {
        for (i = 0; i < 2; ++i) {
            ab[i] = (a[i] + b[i]) * .5f;
            bc[i] = (b[i] + c[i]) * .5f;
            ca[i] = (c[i] + a[i]) * .5f;
        }
        leaf(a, ab, ca, depth - 1);
        leaf(ab, b, bc, depth - 1);
        leaf(ca, bc, c, depth - 1);
        leaf(ab, bc, ca, depth - 1);
        return;
    }
    assert(leaf_count < MOST_FACES);
    memcpy(leaves[leaf_count][0], a, 2 * sizeof(float));
    memcpy(leaves[leaf_count][1], b, 2 * sizeof(float));
    memcpy(leaves[leaf_count][2], c, 2 * sizeof(float));
    ++leaf_count;
}
static void walk(int depth)
{
    const int *order;
    float v[16][2];
    int count, fan, i;
    leaf_count = 0;
    order = commands;
    while ((count = *order++) != 0) {
        fan = count < 0;
        if (fan) count = -count;
        assert(count <= 16);
        for (i = 0; i < count; ++i) {
            memcpy(v[i], order, sizeof(v[i]));
            order += 2;
        }
        for (i = 2; i < count; ++i) {
            /* A fan turns about its first vertex; a strip's triangles turn
             * alternate ways, and every other one names its first two
             * vertices the other way round to turn as the rest do. */
            if (fan) leaf(v[0], v[i - 1], v[i], depth);
            else if (i & 1) leaf(v[i - 1], v[i - 2], v[i], depth);
            else leaf(v[i - 2], v[i - 1], v[i], depth);
        }
    }
}

/* The texel the renderer reads at a place: the skin repeats, and a place
 * on its far edge is on its near one. */
static int texel_at(const float *place)
{
    float s, t;
    int x, y;
    s = place[0] - (float)floor(place[0]);
    t = place[1] - (float)floor(place[1]);
    x = (int)(s * SKIN); y = (int)(t * SKIN);
    assert(x >= 0 && y >= 0 && x < SKIN && y < SKIN);
    return skin[y * SKIN + x];
}

/* How far the colors run between the corners of every triangle are from
 * the skin under it, summed in squares over its texels, with each corner
 * the level `level` gives it. */
typedef float (*level_t)(int leaf, int corner);
static double misfit(level_t level)
{
    double sum, value;
    float x[3], y[3], denominator, w0, w1, w2;
    int i, k, px, py, x0, x1, y0, y1;
    sum = 0;
    for (i = 0; i < leaf_count; ++i) {
        for (k = 0; k < 3; ++k) {
            x[k] = leaves[i][k][0] * SKIN;
            y[k] = leaves[i][k][1] * SKIN;
        }
        denominator = (y[1] - y[2]) * (x[0] - x[2]) + (x[2] - x[1]) * (y[0] - y[2]);
        if (fabs(denominator) < .001f) continue;
        x0 = y0 = SKIN; x1 = y1 = 0;
        for (k = 0; k < 3; ++k) {
            if (x[k] < x0) x0 = (int)floor(x[k]);
            if (y[k] < y0) y0 = (int)floor(y[k]);
            if (x[k] > x1) x1 = (int)ceil(x[k]);
            if (y[k] > y1) y1 = (int)ceil(y[k]);
        }
        for (py = y0; py < y1; ++py)
            for (px = x0; px < x1; ++px) {
                w0 = ((y[1] - y[2]) * (px + .5f - x[2]) + (x[2] - x[1]) * (py + .5f - y[2])) / denominator;
                w1 = ((y[2] - y[0]) * (px + .5f - x[2]) + (x[0] - x[2]) * (py + .5f - y[2])) / denominator;
                w2 = 1 - w0 - w1;
                if (w0 < 0 || w1 < 0 || w2 < 0) continue;
                value = w0 * level(i, 0) + w1 * level(i, 1) + w2 * level(i, 2) -
                        palette[skin[py * SKIN + px] * 3];
                sum += value * value;
            }
    }
    return sum;
}
static float fitted_level(int i, int corner) { return palette[fitted[i * 3 + corner] * 3]; }
static float texel_level(int i, int corner) { return palette[texel_at(leaves[i][corner]) * 3]; }

/* The mean of the skin around each place, every texel of every triangle at
 * it weighted by how near the place it is: the steadier and flatter choice
 * that the fit is to better. Places are told apart by their coordinates. */
#define MOST_PLACES (MOST_FACES * 3)
static float place_of[MOST_PLACES][2];
static double place_sum[MOST_PLACES], place_weight[MOST_PLACES];
static int place_count;
static int place_number(const float *place)
{
    int i;
    for (i = 0; i < place_count; ++i)
        if (place_of[i][0] == place[0] && place_of[i][1] == place[1]) return i;
    assert(place_count < MOST_PLACES);
    place_of[place_count][0] = place[0];
    place_of[place_count][1] = place[1];
    place_sum[place_count] = place_weight[place_count] = 0;
    return place_count++;
}
static void means(void)
{
    float x[3], y[3], denominator, w[3];
    int i, k, px, py;
    place_count = 0;
    for (i = 0; i < leaf_count; ++i) {
        for (k = 0; k < 3; ++k) {
            x[k] = leaves[i][k][0] * SKIN;
            y[k] = leaves[i][k][1] * SKIN;
            place_number(leaves[i][k]);
        }
        denominator = (y[1] - y[2]) * (x[0] - x[2]) + (x[2] - x[1]) * (y[0] - y[2]);
        if (fabs(denominator) < .001f) continue;
        for (py = 0; py < SKIN; ++py)
            for (px = 0; px < SKIN; ++px) {
                w[0] = ((y[1] - y[2]) * (px + .5f - x[2]) + (x[2] - x[1]) * (py + .5f - y[2])) / denominator;
                w[1] = ((y[2] - y[0]) * (px + .5f - x[2]) + (x[0] - x[2]) * (py + .5f - y[2])) / denominator;
                w[2] = 1 - w[0] - w[1];
                if (w[0] < 0 || w[1] < 0 || w[2] < 0) continue;
                for (k = 0; k < 3; ++k) {
                    place_sum[place_number(leaves[i][k])] += w[k] * palette[skin[py * SKIN + px] * 3];
                    place_weight[place_number(leaves[i][k])] += w[k];
                }
            }
    }
}
static float mean_level(int i, int corner)
{
    int place;
    place = place_number(leaves[i][corner]);
    return place_weight[place] > 0 ? (float)(place_sum[place] / place_weight[place]) :
        texel_level(i, corner);
}

/* The levels that leave the least misfit of all, found the long way: one
 * equation for each place, every pair of places weighed texel by texel,
 * and the whole set solved outright. Nothing here is shared with the code
 * under test but the definition of the misfit. */
static double least[MOST_PLACES];
static void solve_least(void)
{
    static double matrix[400][401];
    float x[3], y[3], denominator, w[3];
    double pivot, factor, level;
    int i, j, k, m, px, py, n, place[3], row;
    place_count = 0;
    for (i = 0; i < leaf_count; ++i)
        for (k = 0; k < 3; ++k) place_number(leaves[i][k]);
    n = place_count;
    assert(n <= 400);
    memset(matrix, 0, sizeof(matrix));
    for (i = 0; i < leaf_count; ++i) {
        for (k = 0; k < 3; ++k) {
            x[k] = leaves[i][k][0] * SKIN;
            y[k] = leaves[i][k][1] * SKIN;
            place[k] = place_number(leaves[i][k]);
        }
        denominator = (y[1] - y[2]) * (x[0] - x[2]) + (x[2] - x[1]) * (y[0] - y[2]);
        if (fabs(denominator) < .001f) continue;
        for (py = 0; py < SKIN; ++py)
            for (px = 0; px < SKIN; ++px) {
                w[0] = ((y[1] - y[2]) * (px + .5f - x[2]) + (x[2] - x[1]) * (py + .5f - y[2])) / denominator;
                w[1] = ((y[2] - y[0]) * (px + .5f - x[2]) + (x[0] - x[2]) * (py + .5f - y[2])) / denominator;
                w[2] = 1 - w[0] - w[1];
                if (w[0] < 0 || w[1] < 0 || w[2] < 0) continue;
                level = palette[skin[py * SKIN + px] * 3];
                for (k = 0; k < 3; ++k) {
                    for (m = 0; m < 3; ++m) matrix[place[k]][place[m]] += w[k] * w[m];
                    matrix[place[k]][n] += w[k] * level;
                }
            }
    }
    for (i = 0; i < n; ++i) {
        row = i;
        for (j = i + 1; j < n; ++j)
            if (fabs(matrix[j][i]) > fabs(matrix[row][i])) row = j;
        assert(fabs(matrix[row][i]) > 1e-9);
        for (k = i; k <= n; ++k) {
            pivot = matrix[i][k]; matrix[i][k] = matrix[row][k]; matrix[row][k] = pivot;
        }
        for (j = 0; j < n; ++j) {
            if (j == i) continue;
            factor = matrix[j][i] / matrix[i][i];
            for (k = i; k <= n; ++k) matrix[j][k] -= factor * matrix[i][k];
        }
    }
    for (i = 0; i < n; ++i) least[i] = matrix[i][n] / matrix[i][i];
}
static float least_level(int i, int corner) { return (float)least[place_number(leaves[i][corner])]; }

/* Corners at one place on the skin have one color, whichever triangles
 * they belong to. */
static void assert_places_agree(void)
{
    int i, j, k, m;
    for (i = 0; i < leaf_count; ++i)
        for (k = 0; k < 3; ++k)
            for (j = i; j < leaf_count; ++j)
                for (m = 0; m < 3; ++m)
                    if (leaves[i][k][0] == leaves[j][m][0] && leaves[i][k][1] == leaves[j][m][1])
                        assert(fitted[i * 3 + k] == fitted[j * 3 + m]);
}

/* A row of four quads across the top of the skin, sixteen texels each way,
 * as one strip; and apart from it a triangle over a block that has every
 * gray, so that a corner of the row may come out at any level. */
static void row_of_quads(void)
{
    static const float strip[20] = {
        0, 0, 0, 16, 16, 0, 16, 16, 32, 0, 32, 16, 48, 0, 48, 16, 64, 0, 64, 16
    };
    static const float apart[6] = { 0, 32, 32, 32, 0, 64 };
    int x, y;
    gray_palette();
    for (y = 0; y < SKIN; ++y)
        for (x = 0; x < SKIN; ++x) skin[y * SKIN + x] = 100;
    for (y = 0; y < 16; ++y)
        for (x = 0; x < 16; ++x) skin[(32 + y) * SKIN + x] = (byte)(y * 16 + x);
    begin_commands();
    add_command(0, 10, strip);
    add_command(0, 3, apart);
}

/* The row's corner at this column of texels, top row. */
static int row_level(int column)
{
    int i, k;
    for (i = 0; i < leaf_count; ++i)
        for (k = 0; k < 3; ++k)
            if (leaves[i][k][0] * SKIN == column && leaves[i][k][1] == 0) return fitted[i * 3 + k];
    assert(0);
    return 0;
}

static void test_plain_skin(void)
{
    int depth, i;
    row_of_quads();
    for (i = 0; i < 16 * SKIN; ++i) skin[i] = 77;
    for (depth = 0; depth <= 2; ++depth) {
        assert(fit(depth));
        walk(depth);
        assert(leaf_count == 9 << (2 * depth));
        /* Every corner of the row is the skin's one color there. */
        for (i = 0; i < (8 << (2 * depth)) * 3; ++i) assert(fitted[i] == 77);
        assert(fitted[leaf_count * 3] == 0xEE);
    }
}

/* What the fit is for. One texel, under a corner, is unlike all the skin
 * around it: the corner is not that color. */
static void test_speck(void)
{
    int i;
    row_of_quads();
    skin[0 * SKIN + 32] = 250;
    assert(fit(0));
    walk(0);
    assert(texel_level(2, 2) == 250 || texel_level(1, 2) == 250);
    for (i = 0; i < 8 * 3; ++i) assert(fitted[i] > 95 && fitted[i] < 110);
}

/* And a band of light across the row, at one of its columns: the corners
 * there come out lighter than the mean of the skin around them, and their
 * neighbors darker than the skin is there, so that what is run between
 * them is nearer the skin than either the texels under the corners or
 * those means make it: as near as any levels could, to within what
 * keeping whole levels costs. Dividing the triangles brings it nearer
 * still. */
static void test_band_of_light(void)
{
    double fit_error, texel_error, mean_error, least_error, last;
    int x, y, depth;
    row_of_quads();
    for (y = 0; y < 16; ++y)
        for (x = 28; x < 36; ++x) skin[y * SKIN + x] = 200;
    last = 0;
    for (depth = 0; depth <= 2; ++depth) {
        audio_updates = 0;
        assert(fit(depth));
        assert(audio_updates > 0);
        walk(depth);
        assert_places_agree();
        fit_error = misfit(fitted_level);
        texel_error = misfit(texel_level);
        means();
        mean_error = misfit(mean_level);
        solve_least();
        least_error = misfit(least_level);
        assert(least_error <= fit_error && fit_error < XGL_TEST_NEAR_LEAST * least_error);
        assert(fit_error < .9 * mean_error && fit_error < .9 * texel_error);
        if (depth) assert(fit_error < .9 * last);
        last = fit_error;
        if (depth) continue;
        /* The mean about the band's column is 144; the skin on either side
         * of the band is 100. */
        assert(row_level(32) > 160 && row_level(32) <= 200);
        assert(row_level(16) < 96 && row_level(48) < 96);
    }
}

/* The order of the triangles and of their corners is the renderer's. A
 * triangle with no area on the skin tells nothing, and a corner that has
 * only such triangles has the texel it lands on: so a model of them shows
 * exactly which corner the fit took for which. */
static void test_order(void)
{
    static const float strip[10] = { 2, 2, 6, 6, 10, 10, 14, 14, 18, 18 };
    static const float fan[8] = { 40, 2, 44, 2, 48, 2, 52, 2 };
    /* Not quite in line: a two-thousandth of a texel of the skin. */
    static const float nearly[6] = { 2, 24, 3, 24.0005f, 4, 24 };
    static const float apart[6] = { 0, 32, 32, 32, 0, 64 };
    int depth, i, k, x, y;
    gray_palette();
    for (y = 0; y < SKIN; ++y)
        for (x = 0; x < SKIN; ++x) skin[y * SKIN + x] = (byte)((x * 7 + y * 13) & 255);
    begin_commands();
    add_command(0, 5, strip);
    add_command(1, 4, fan);
    add_command(0, 3, nearly);
    add_command(0, 3, apart);
    for (depth = 0; depth <= 2; ++depth) {
        assert(fit(depth));
        walk(depth);
        assert(leaf_count == 7 << (2 * depth));
        for (i = 0; i < (6 << (2 * depth)); ++i)
            for (k = 0; k < 3; ++k) assert(fitted[i * 3 + k] == texel_at(leaves[i][k]));
    }
}

/* A corner may have only the skin's own colors, though another in the
 * palette lies nearer what was worked out for it. */
static void test_skins_own_colors(void)
{
    int i, x, y, reds, blues;
    row_of_quads();
    memset(palette, 0, sizeof(palette));
    palette[1 * 3] = 255;                         /* 1: red */
    palette[2 * 3 + 2] = 255;                     /* 2: blue */
    palette[3 * 3] = palette[3 * 3 + 2] = 128;    /* 3: the purple between */
    memset(skin, 3, sizeof(skin));
    for (y = 0; y < 16; ++y)
        for (x = 0; x < SKIN; ++x) skin[y * SKIN + x] = (byte)(x < 24 ? 1 : 2);
    assert(fit(0));
    reds = blues = 0;
    for (i = 0; i < 8 * 3; ++i) {
        assert(fitted[i] == 1 || fitted[i] == 2);
        if (fitted[i] == 1) ++reds; else ++blues;
    }
    assert(reds && blues);
    /* The triangle apart is on purple and has it. */
    for (i = 8 * 3; i < 9 * 3; ++i) assert(fitted[i] == 3);
}

/* A translation of the skin's colors is what is fitted: every color is the
 * translated one, and in the place where the plain one was. */
static void test_translation(void)
{
    byte translation[256], plain[MOST_FACES * 3];
    int i, x, y;
    row_of_quads();
    for (y = 0; y < SKIN; ++y)
        for (x = 0; x < SKIN; ++x) skin[y * SKIN + x] = (byte)(x >= 28 && x < 36 ? 20 : 10);
    palette[10 * 3] = palette[10 * 3 + 1] = palette[10 * 3 + 2] = 50;
    palette[20 * 3] = palette[20 * 3 + 1] = palette[20 * 3 + 2] = 200;
    palette[110 * 3] = palette[110 * 3 + 1] = palette[110 * 3 + 2] = 60;
    palette[120 * 3] = palette[120 * 3 + 1] = palette[120 * 3 + 2] = 220;
    for (i = 0; i < 256; ++i) translation[i] = (byte)i;
    translation[10] = 110;
    translation[20] = 120;
    assert(fit(1));
    memcpy(plain, fitted, sizeof(plain));
    memset(fitted, 0xEE, sizeof(fitted));
    assert(XGL_AliasFit(commands, command_vertices, 1, skin, SKIN, SKIN, translation, palette,
                        fitted, command_faces * 4));
    for (i = 0; i < command_faces * 4 * 3; ++i) {
        assert(plain[i] == 10 || plain[i] == 20);
        assert(fitted[i] == translation[plain[i]]);
    }
    assert(fitted[command_faces * 4 * 3] == 0xEE);
}

/* Skin coordinates may run off the skin, which repeats. */
static void test_repeat(void)
{
    static const float left[8] = { -24, 4, -24, 20, -8, 4, -8, 20 };
    static const float below[8] = { 4, 72, 4, 88, 20, 72, 20, 88 };
    /* In line, and so with only the texels its corners land on: they too
     * are found where the skin repeats. */
    static const float line[6] = { -20, 50, -12, 50, -4, 50 };
    int i, x, y;
    gray_palette();
    for (y = 0; y < SKIN; ++y)
        for (x = 0; x < SKIN; ++x) skin[y * SKIN + x] = (byte)(x >= 32 ? 150 : y >= 32 ? 90 : 30);
    begin_commands();
    add_command(0, 4, left);   /* over the right of the skin, 40 to 56 */
    add_command(0, 4, below);  /* over the top left of it, rows 8 to 24 */
    add_command(0, 3, line);   /* on the right of it, 44 to 60 */
    assert(fit(0));
    for (i = 0; i < 2 * 3; ++i) assert(fitted[i] == 150);
    for (i = 2 * 3; i < 4 * 3; ++i) assert(fitted[i] == 30);
    for (i = 4 * 3; i < 5 * 3; ++i) assert(fitted[i] == 150);
}

/* A triangle too thin to hold the middle of any texel takes the one under
 * its own middle. */
static void test_thin(void)
{
    static const float sliver[6] = { 10.1f, 10.1f, 10.4f, 10.1f, 10.1f, 10.4f };
    int i;
    gray_palette();
    memset(skin, 60, sizeof(skin));
    skin[10 * SKIN + 10] = 180;
    begin_commands();
    add_command(0, 3, sliver);
    assert(fit(0));
    for (i = 0; i < 3; ++i) assert(fitted[i] == 180);
}

/* Where there is nothing to fit, or the model is not as it was said to
 * be, nothing is written. */
static void assert_refused(int result)
{
    int i;
    assert(!result);
    for (i = 0; i < MOST_FACES * 3; ++i) assert(fitted[i] == 0xEE);
}
static void test_refusals(void)
{
    static const float far_off[6] = { 2, 2, 20, 2, 9 * SKIN, 20 };
    static const float huge[6] = { -7.9f * SKIN, -7.9f * SKIN, 7.9f * SKIN, -7.9f * SKIN, 0, 7.9f * SKIN };
    static const float nothing[6] = { 5, 5, 9, 9, 13, 13 };
    int i, needed;
    row_of_quads();
    assert(fit(0));
    memset(fitted, 0xEE, sizeof(fitted));
    /* Fewer vertices than the commands name, and not the triangles said. */
    assert_refused(XGL_AliasFit(commands, command_vertices - 1, 0, skin, SKIN, SKIN, NULL, palette, fitted, command_faces));
    assert_refused(XGL_AliasFit(commands, command_vertices, 0, skin, SKIN, SKIN, NULL, palette, fitted, command_faces - 1));
    assert_refused(XGL_AliasFit(commands, command_vertices, 0, skin, SKIN, SKIN, NULL, palette, fitted, command_faces + 1));
    assert_refused(XGL_AliasFit(commands, command_vertices, 1, skin, SKIN, SKIN, NULL, palette, fitted, command_faces));
    /* Arguments that make no sense. */
    assert_refused(XGL_AliasFit(commands, command_vertices, 3, skin, SKIN, SKIN, NULL, palette, fitted, command_faces * 64));
    assert_refused(XGL_AliasFit(commands, command_vertices, -1, skin, SKIN, SKIN, NULL, palette, fitted, command_faces));
    assert_refused(XGL_AliasFit(commands, command_vertices, 0, skin, 0, SKIN, NULL, palette, fitted, command_faces));
    assert_refused(XGL_AliasFit(commands, command_vertices, 0, skin, SKIN, 0, NULL, palette, fitted, command_faces));
    assert_refused(XGL_AliasFit(NULL, command_vertices, 0, skin, SKIN, SKIN, NULL, palette, fitted, command_faces));
    assert_refused(XGL_AliasFit(commands, command_vertices, 0, NULL, SKIN, SKIN, NULL, palette, fitted, command_faces));
    assert_refused(XGL_AliasFit(commands, command_vertices, 0, skin, SKIN, SKIN, NULL, NULL, fitted, command_faces));
    assert_refused(XGL_AliasFit(commands, command_vertices, 0, skin, SKIN, SKIN, NULL, palette, fitted, 0));
    /* No memory, at whichever request it runs out. */
    allocations = 0;
    assert(fit(1));
    needed = allocations;
    assert(needed >= 4);
    for (i = 0; i < needed; ++i) {
        memset(fitted, 0xEE, sizeof(fitted));
        allocation_fail_after = i;
        assert_refused(XGL_AliasFit(commands, command_vertices, 1, skin, SKIN, SKIN, NULL, palette, fitted, command_faces * 4));
    }
    allocation_fail_after = -1;
    /* A vertex far off the skin; triangles that would have the skin read
     * hundreds of times over; and a model with no area on its skin. */
    begin_commands();
    add_command(0, 3, far_off);
    assert_refused(fit(0));
    begin_commands();
    add_command(0, 3, huge);
    assert_refused(fit(0));
    begin_commands();
    add_command(0, 3, nothing);
    assert_refused(fit(0));
}

/* The same model fitted twice comes out the same. */
static void test_repeatable(void)
{
    byte first[MOST_FACES * 3];
    int x, y;
    row_of_quads();
    for (y = 0; y < 16; ++y)
        for (x = 0; x < SKIN; ++x) skin[y * SKIN + x] = (byte)(40 + ((x * 29 + y * 53) % 97));
    assert(fit(2));
    memcpy(first, fitted, sizeof(first));
    assert(fit(2));
    assert(!memcmp(first, fitted, sizeof(first)));
}

/* A fit keeps nothing between calls and nothing of its own outside them:
 * two threads may each make one at the same time, as the main thread and
 * the worker do when a map loads, and each comes out as it does alone. */
static byte both_wanted[3][MOST_FACES * 3], both_made[2][3][MOST_FACES * 3];
static void *fit_each_depth(void *argument)
{
    int second = argument != NULL, round, depth, i;
    for (round = 0; round < 20; ++round)
        for (i = 0; i < 3; ++i) {
            /* The two go through the depths in opposite orders. */
            depth = second ? 2 - i : i;
            assert(XGL_AliasFit(commands, command_vertices, depth, skin, SKIN, SKIN, NULL, palette,
                                both_made[second][depth], command_faces << (2 * depth)));
        }
    return NULL;
}

static void test_two_at_once(void)
{
    pthread_t thread;
    int x, y, depth, worker = 1;
    row_of_quads();
    for (y = 0; y < 16; ++y)
        for (x = 0; x < SKIN; ++x) skin[y * SKIN + x] = (byte)(40 + ((x * 29 + y * 53) % 97));
    for (depth = 0; depth < 3; ++depth) {
        assert(fit(depth));
        memcpy(both_wanted[depth], fitted, sizeof(both_wanted[depth]));
    }
    assert(memcmp(both_wanted[0], both_wanted[1], (size_t)command_faces * 3));
    assert(!pthread_create(&thread, NULL, fit_each_depth, &worker));
    fit_each_depth(NULL);
    assert(!pthread_join(thread, NULL));
    for (depth = 0; depth < 3; ++depth) {
        assert(!memcmp(both_made[0][depth], both_wanted[depth], (size_t)(command_faces << (2 * depth)) * 3));
        assert(!memcmp(both_made[1][depth], both_wanted[depth], (size_t)(command_faces << (2 * depth)) * 3));
    }
}

int main(void)
{
    main_thread = pthread_self();
    test_plain_skin();
    test_speck();
    test_band_of_light();
    test_order();
    test_skins_own_colors();
    test_translation();
    test_repeat();
    test_thin();
    test_refusals();
    test_repeatable();
    test_two_at_once();
    puts("XGL model color fit: least misfit to the skin, order, own colors, translation, repeats, refusals and two at once passed");
    return 0;
}
