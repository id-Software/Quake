/* Host contracts of the texture shape analysis and of cutting a face along
 * a texture's shapes. Nothing here draws or measures time. */
#include <assert.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../xgl_shapes.c"

byte xgl_palette[768];

#define IMAGES 8
static struct {
    int width, height;
    unsigned int revision;
    byte texels[256 * 256];
} images[IMAGES];
static texture_t textures[IMAGES];
static unsigned int next_revision;
static int texel_calls, audio_calls;

unsigned int XGL_TextureRevision(int id)
{
    return id >= 1 && id <= IMAGES ? images[id - 1].revision : 0;
}
const byte *XGL_TextureTexels(int id, int *width, int *height)
{
    assert(id >= 1 && id <= IMAGES && images[id - 1].revision);
    ++texel_calls;
    *width = images[id - 1].width; *height = images[id - 1].height;
    return images[id - 1].texels;
}
/* Sound is the main thread's; the examination calls this from whichever
 * thread it runs on, and the real one does nothing on the other. */
static pthread_t main_thread;
void XGL_AudioUpdate(void) { if (pthread_equal(pthread_self(), main_thread)) ++audio_calls; }

/* The worker's wall meshes are cut along the divisions: whatever is to free
 * one has them stopped first. */
static int builds_stopped;
static const xgl_shape_tree_t *stop_watched;
static int stop_watched_count;
void XGL_WorldBuildsStop(void)
{
    ++builds_stopped;
    /* The division the test is watching is whole when they are stopped. */
    if (stop_watched) {
        assert(stop_watched->count == stop_watched_count && stop_watched->nodes && stop_watched->colors);
        assert(stop_watched->width == 64 && stop_watched->height == 64);
    }
}

/* Shared work, on one thread here: which calls are made as the worker's,
 * with its copy of the examination, is for the test to say. 0: none; 1:
 * every other one; 2: all; 3: every other one, last index first. */
static int share_mode, share_calls, share_seconds;
void XGL_SMPShare(void (*function)(void *context, int index, int second), void *context, int count)
{
    int i, index, second;
    for (i = 0; i < count; ++i) {
        index = share_mode == 3 ? count - 1 - i : i;
        second = share_mode == 2 || (share_mode && (index & 1));
        ++share_calls;
        share_seconds += second;
        function(context, index, second);
    }
}

/* The pictures. Every palette entry is the gray of its own index, so a
 * texel's value is its color. */
static int flat(int x, int y) { (void)x; (void)y; return 200; }
static int noise(int x, int y)
{
    unsigned int n = (unsigned int)x * 73856093u ^ (unsigned int)y * 19349663u;
    n = (n ^ (n >> 13)) * 1274126177u;
    return 60 + (int)((n >> 8) % 120);
}
static int ramp(int x, int y)
{
    return 128 + (int)(60 * sin(x * (2 * 3.14159265 / 64)) * cos(y * (2 * 3.14159265 / 64)));
}
/* A light ground with a dark panel on it and a thin bright strip across. */
static int panel(int x, int y)
{
    if (y >= 52 && y < 56) return 250;
    if (x >= 16 && x < 40 && y >= 12 && y < 44) return 40;
    return 200;
}
/* The same shapes in other colors: another frame of an animation. */
static int panel_lit(int x, int y)
{
    if (y >= 52 && y < 56) return 120;
    if (x >= 16 && x < 40 && y >= 12 && y < 44) return 90;
    return 30;
}
/* The panel alone, hardly darker than its ground: by six levels, and by
 * three. */
static int panel_faint(int x, int y) { return x >= 16 && x < 40 && y >= 12 && y < 44 ? 94 : 100; }
static int panel_fainter(int x, int y) { return x >= 16 && x < 40 && y >= 12 && y < 44 ? 97 : 100; }
/* The panel and strip with a block beside the panel, a little darker than
 * the ground: by fourteen levels, and by eight. */
static int panel_block(int x, int y)
{
    return x >= 44 && x < 60 && y >= 16 && y < 32 ? 186 : panel(x, y);
}
static int panel_block_faint(int x, int y)
{
    return x >= 44 && x < 60 && y >= 16 && y < 32 ? 192 : panel(x, y);
}
/* A dark band 32 texels wide, upright: its sides are the only edges. */
static int stripe(int x, int y) { (void)y; return x >= 20 && x < 52 ? 40 : 200; }
/* Dark below a line that climbs one texel in two, light above. */
static int slope(int x, int y) { return 2 * y - x > 40 ? 40 : 200; }

static texture_t *make(int index, int width, int height, int (*picture)(int, int))
{
    int x, y;
    assert(index >= 0 && index < IMAGES && width <= 256 && height <= 256);
    images[index].width = width; images[index].height = height;
    images[index].revision = ++next_revision;
    for (y = 0; y < height; ++y)
        for (x = 0; x < width; ++x) images[index].texels[y * width + x] = (byte)picture(x, y);
    memset(&textures[index], 0, sizeof(textures[index]));
    textures[index].gl_texturenum = index + 1;
    textures[index].width = (unsigned)width; textures[index].height = (unsigned)height;
    return &textures[index];
}

/* The node whose piece holds a texel when every cut is made. */
static int node_at(const xgl_shape_tree_t *tree, int x, int y)
{
    const xgl_shape_node_t *node;
    float s, t;
    int index;
    s = (float)((x - tree->origin[0] + tree->width) % tree->width) + .5f;
    t = (float)((y - tree->origin[1] + tree->height) % tree->height) + .5f;
    for (index = 0;;) {
        node = &tree->nodes[index];
        if (node->child[0] < 0) return index;
        index = node->child[node->a * s + node->b * t >= node->d];
    }
}

static int near_value(int value, int wanted) { return abs(value - wanted) <= 3; }

static void check_tree(const xgl_shape_tree_t *tree)
{
    const xgl_shape_node_t *node;
    int i, leaves, pairs;
    assert(tree->count >= 3 && (tree->count & 1) && tree->count <= 2 * XGL_SHAPE_PIECES - 1);
    assert(tree->origin[0] >= 0 && tree->origin[0] < tree->width);
    assert(tree->origin[1] >= 0 && tree->origin[1] < tree->height);
    assert(tree->colors && !tree->steps_key[0] && !tree->steps_key[1]);
    leaves = pairs = 0;
    for (i = 0; i < tree->count; ++i) {
        node = &tree->nodes[i];
        if (node->child[0] < 0) { ++leaves; assert(node->child[1] < 0); continue; }
        /* Cuts are in the order they were found: a node's children come
         * after it, side by side. */
        assert(node->child[0] > i && node->child[1] == node->child[0] + 1 && node->child[1] < tree->count);
        assert(node->gain > 0 && node->width > 0);
        assert((node->flags & XGL_SHAPE_AXIS) <= 2);
        if ((node->flags & XGL_SHAPE_AXIS) == 0) assert(node->a == 1 && node->b == 0);
        if ((node->flags & XGL_SHAPE_AXIS) == 1) assert(node->a == 0 && node->b == 1);
        if (node->flags & XGL_SHAPE_PAIRED) {
            /* The band's other side is cut from the far part at once. */
            ++pairs;
            assert(tree->nodes[node->child[1]].flags & XGL_SHAPE_SECOND);
            assert(tree->nodes[node->child[1]].child[0] == node->child[1] + 1);
            assert(tree->nodes[node->child[1]].gain == node->gain);
        }
    }
    assert(leaves == (tree->count + 1) / 2);
    (void)pairs;
}

static void test_what_has_shapes(void)
{
    xgl_shape_tree_t *tree, *kept;
    int examined, shaped, calls, stops, first_stops;
    XGL_ShapesClear();
    first_stops = builds_stopped;
    /* Nothing to follow: one color, grain, and a smooth swell, which a
     * smooth mesh shows better than any pieces would. */
    assert(!XGL_TextureShapes(make(0, 64, 64, flat)));
    assert(!XGL_TextureShapes(make(1, 64, 64, noise)));
    assert(!XGL_TextureShapes(make(2, 64, 64, ramp)));
    XGL_ShapesCount(&examined, &shaped);
    assert(examined == 3 && shaped == 0);
    /* Too small or too large to look at, or no texture at all. */
    assert(!XGL_TextureShapes(make(3, 4, 64, panel)));
    assert(!XGL_TextureShapes(NULL));
    textures[3].gl_texturenum = 0;
    assert(!XGL_TextureShapes(&textures[3]));
    textures[3].gl_texturenum = IMAGES + 1;
    assert(!XGL_TextureShapes(&textures[3]));
    XGL_ShapesCount(&examined, &shaped);
    assert(examined == 3 && shaped == 0);
    /* A panel and a strip. */
    tree = XGL_TextureShapes(make(4, 64, 64, panel));
    assert(tree && tree->width == 64 && tree->height == 64);
    check_tree(tree);
    XGL_ShapesCount(&examined, &shaped);
    assert(examined == 4 && shaped == 1);
    assert(audio_calls > 0); /* Sound is kept fed while a texture is examined. */
    /* Each piece has the color of what fills it. */
    assert(near_value(tree->colors[3 * node_at(tree, 28, 28)], 40));
    assert(near_value(tree->colors[3 * node_at(tree, 17, 13)], 40));
    assert(near_value(tree->colors[3 * node_at(tree, 38, 42)], 40));
    assert(near_value(tree->colors[3 * node_at(tree, 4, 4)], 200));
    assert(near_value(tree->colors[3 * node_at(tree, 50, 30)], 200));
    assert(near_value(tree->colors[3 * node_at(tree, 28, 48)], 200));
    assert(near_value(tree->colors[3 * node_at(tree, 3, 54)], 250));
    assert(near_value(tree->colors[3 * node_at(tree, 60, 53)], 250));
    /* Asked again, it is not examined again. */
    calls = texel_calls;
    stops = builds_stopped;
    assert(XGL_TextureShapes(&textures[4]) == tree && texel_calls == calls);
    /* Nothing so far has had the worker's wall meshes stopped: no division
     * has gone. */
    assert(builds_stopped == stops && stops == first_stops);
    /* Loaded again with other texels, it is. The worker may be cutting a
     * wall along the division it had: its meshes are stopped, and then the
     * division goes. */
    make(4, 64, 64, flat);
    stop_watched = tree; stop_watched_count = tree->count;
    assert(!XGL_TextureShapes(&textures[4]) && texel_calls == calls + 1);
    stop_watched = NULL;
    assert(builds_stopped == stops + 1);
    XGL_ShapesCount(&examined, &shaped);
    assert(examined == 5 && shaped == 1);
    /* Loaded again once more, it had no division to go. */
    make(4, 64, 64, flat);
    assert(!XGL_TextureShapes(&textures[4]) && builds_stopped == stops + 1);
    /* One that is gone when a map has loaded is forgotten the same way, and
     * one that stays keeps its division. */
    tree = XGL_TextureShapes(make(4, 64, 64, panel));
    kept = XGL_TextureShapes(make(7, 64, 64, panel));
    assert(tree && kept && builds_stopped == stops + 1);
    XGL_ShapesSweep();
    assert(builds_stopped == stops + 1);
    images[4].revision = 0;
    stop_watched = tree; stop_watched_count = tree->count;
    XGL_ShapesSweep();
    stop_watched = NULL;
    assert(builds_stopped == stops + 2);
    calls = texel_calls;
    assert(XGL_TextureShapes(&textures[7]) == kept && texel_calls == calls);
    assert(!XGL_TextureShapes(&textures[4]));
    make(7, 64, 64, flat);
    assert(!XGL_TextureShapes(&textures[7]) && builds_stopped == stops + 3);
    XGL_ShapesCount(&examined, &shaped);
    stops = builds_stopped;
    /* How faint a thing is still cut out: a panel six levels darker than
     * its ground is, where its first cut gains a quarter of what was once
     * asked; one of three levels is not. */
    tree = XGL_TextureShapes(make(5, 64, 64, panel_faint));
    assert(tree && tree->count == 5);
    assert(near_value(tree->colors[3 * node_at(tree, 28, 28)], 94));
    assert(!XGL_TextureShapes(make(6, 64, 64, panel_fainter)));
    /* Once a texture is known to have shapes it is divided on, down to
     * cuts that gain a quarter of what once ended the division: the block
     * beside the panel is a piece of its own, apart from the ground above
     * it, below it and to either side. A fainter one is left in the
     * ground. */
    tree = XGL_TextureShapes(make(5, 64, 64, panel_block));
    assert(tree);
    check_tree(tree);
    assert(near_value(tree->colors[3 * node_at(tree, 50, 20)], 186));
    assert(node_at(tree, 50, 20) == node_at(tree, 45, 17) && node_at(tree, 50, 20) == node_at(tree, 58, 30));
    assert(node_at(tree, 50, 20) != node_at(tree, 50, 40) && node_at(tree, 50, 20) != node_at(tree, 50, 4));
    assert(node_at(tree, 50, 20) != node_at(tree, 42, 20) && node_at(tree, 50, 20) != node_at(tree, 62, 20));
    tree = XGL_TextureShapes(make(6, 64, 64, panel_block_faint));
    assert(tree);
    assert(node_at(tree, 50, 20) == node_at(tree, 50, 40) || node_at(tree, 50, 20) == node_at(tree, 62, 20) ||
           node_at(tree, 50, 20) == node_at(tree, 42, 20));
    /* All of them going, with whatever is known of them. */
    stop_watched = tree; stop_watched_count = tree->count;
    stops = builds_stopped;
    XGL_ShapesClear();
    stop_watched = NULL;
    assert(builds_stopped == stops + 1);
    XGL_ShapesCount(&examined, &shaped);
    assert(examined == 0 && shaped == 0);
}

static void test_bands_origin_and_slopes(void)
{
    xgl_shape_tree_t *tree;
    const xgl_shape_node_t *node;
    int i, bands, tilted, strip;
    float x, y;
    XGL_ShapesClear();
    /* The thin strip is taken out as a band: two cuts that go together,
     * and the node knows how thin the thinner part is. */
    tree = XGL_TextureShapes(make(0, 64, 64, panel));
    assert(tree);
    bands = 0; strip = -1;
    for (i = 0; i < tree->count; ++i) {
        node = &tree->nodes[i];
        if (node->child[0] < 0 || !(node->flags & XGL_SHAPE_PAIRED)) continue;
        ++bands;
        if ((node->flags & XGL_SHAPE_AXIS) == 1 && fabs(tree->nodes[node->child[1]].width - 4) < .01f) strip = i;
    }
    assert(bands >= 1 && strip >= 0);
    /* The repeat is taken to begin where the picture has an edge, so that
     * the border between repeats is not one more line across a shape. */
    tree = XGL_TextureShapes(make(1, 64, 64, stripe));
    assert(tree);
    check_tree(tree);
    assert(tree->origin[0] == 20 || tree->origin[0] == 52);
    assert(near_value(tree->colors[3 * node_at(tree, 30, 5)], 40));
    assert(near_value(tree->colors[3 * node_at(tree, 5, 60)], 200));
    /* An edge that slopes is followed by a tilted cut. */
    tree = XGL_TextureShapes(make(2, 64, 64, slope));
    assert(tree);
    check_tree(tree);
    tilted = 0;
    for (i = 0; i < tree->count; ++i) {
        node = &tree->nodes[i];
        if (node->child[0] < 0 || (node->flags & XGL_SHAPE_AXIS) != 2) continue;
        ++tilted;
        assert(node->a != 0 && node->b != 0);
    }
    assert(tilted >= 1);
    /* Either side of the edge, well clear of it, has its own color. */
    for (i = 0; i < 40; ++i) {
        x = (float)(i * 37 % 64); y = (float)(i * 23 % 64);
        if (fabs(2 * y - x - 40) < 6 || x < 2 || x > 61 || y < 2 || y > 61) continue;
        assert(near_value(tree->colors[3 * node_at(tree, (int)x, (int)y)], 2 * y - x > 40 ? 40 : 200));
    }
    XGL_ShapesClear();
}

static void test_animated_frames(void)
{
    xgl_shape_tree_t *tree;
    texture_t *plain, *first, *second, *small;
    const byte *colors;
    int i;
    XGL_ShapesClear();
    /* Three frames in a ring: one with nothing to show and two with the
     * same shapes in other colors. All are cut along one division. */
    plain = make(0, 64, 64, flat);
    first = make(1, 64, 64, panel);
    second = make(2, 64, 64, panel_lit);
    plain->anim_total = first->anim_total = second->anim_total = 3;
    plain->anim_next = first; first->anim_next = second; second->anim_next = plain;
    tree = XGL_TextureShapes(plain);
    assert(tree && XGL_TextureShapes(first) == tree && XGL_TextureShapes(second) == tree);
    /* It is the division of the first of the frames that have the most
     * pieces, and that frame's colors are the division's own. */
    assert(XGL_ShapeColors(tree, first) == tree->colors);
    assert(near_value(tree->colors[3 * node_at(tree, 28, 28)], 40));
    /* Another frame laid over it has its own color in every piece. */
    colors = XGL_ShapeColors(tree, second);
    assert(colors && colors != tree->colors);
    assert(near_value(colors[3 * node_at(tree, 28, 28)], 90));
    assert(near_value(colors[3 * node_at(tree, 4, 4)], 30));
    assert(near_value(colors[3 * node_at(tree, 3, 54)], 120));
    assert(XGL_ShapeColors(tree, second) == colors); /* Worked out once. */
    colors = XGL_ShapeColors(tree, plain);
    assert(colors);
    for (i = 0; i < tree->count; ++i) assert(colors[3 * i] == 200 && colors[3 * i + 2] == 200);
    /* A frame of another size cannot share the division or be laid over it. */
    small = make(3, 32, 32, flat);
    small->anim_total = 3;
    second->anim_next = small; small->anim_next = plain;
    make(1, 64, 64, panel); /* Loading one forgets what was settled. */
    first->anim_total = 3; first->anim_next = second;
    assert(XGL_TextureShapes(small) == NULL);
    tree = XGL_TextureShapes(plain);
    assert(tree && XGL_TextureShapes(second) == tree);
    assert(!XGL_ShapeColors(tree, small));
    /* The other sequence of an animated texture is of the same family. */
    plain->anim_next = plain; plain->anim_total = 1;
    first->anim_next = first; first->anim_total = 1;
    plain->alternate_anims = first; first->alternate_anims = plain;
    make(0, 64, 64, flat);
    plain->anim_next = plain; plain->anim_total = 1; plain->alternate_anims = first;
    tree = XGL_TextureShapes(plain);
    assert(tree && XGL_TextureShapes(first) == tree && XGL_ShapeColors(tree, first) == tree->colors);
    /* When the frame the division came from is loaded again and asked
     * about, nothing keeps pointing at the old division. */
    make(1, 64, 64, flat);
    first->anim_next = first; first->anim_total = 1; first->alternate_anims = plain;
    assert(!XGL_TextureShapes(first) && !XGL_TextureShapes(plain));
    assert(!XGL_ShapeColors(NULL, plain));
    XGL_ShapesClear();
}

/* How a part's color runs across it. The panel's tone climbs two levels a
 * texel from left to right, on a flat ground, and the strip's climbs
 * faintly along its length. Then the same shapes with the tone falling
 * down the panel instead: another frame. */
static int panel_ramp(int x, int y)
{
    if (y >= 52 && y < 56) return 150 + x * 12 / 64;
    if (x >= 16 && x < 40 && y >= 12 && y < 44) return 40 + 2 * (x - 16);
    return 200;
}
static int panel_ramp_down(int x, int y)
{
    if (y >= 52 && y < 56) return 150;
    if (x >= 16 && x < 40 && y >= 12 && y < 44) return 104 - 2 * (y - 12);
    return 200;
}
/* A small block on a flat ground, its tone climbing across it: of nine
 * texels, and of twelve. */
static int block_nine(int x, int y) { return x >= 5 && x < 8 && y >= 5 && y < 8 ? 180 + 30 * (x - 5) : 40; }
static int block_twelve(int x, int y) { return x >= 5 && x < 8 && y >= 5 && y < 9 ? 180 + 10 * (x - 5) : 40; }

/* Every node's run worked out afresh from the picture, the plain way: the
 * plane nearest the texels the node holds, each texel spread a quarter of
 * a square texel wider than a point, or no run for fewer than twelve; and
 * the columns and rows the node lies between. Each of red, green and blue
 * has its own. */
static void check_shades(const xgl_shape_tree_t *tree, const xgl_shape_shade_t *shades,
                         int (*picture)(int, int))
{
    static double sums[2 * XGL_SHAPE_PIECES][15];
    static int box[2 * XGL_SHAPE_PIECES][4];
    const xgl_shape_node_t *node;
    const byte *rgb;
    double *m, s, t, mean_s, mean_t, ss, st, tt, sc, tc, det, along, down;
    int x, y, index, i, k;
    memset(sums, 0, sizeof(sums));
    for (i = 0; i < 2 * XGL_SHAPE_PIECES; ++i) {
        box[i][0] = box[i][2] = 1 << 20; box[i][1] = box[i][3] = -1;
    }
    for (y = 0; y < tree->height; ++y)
        for (x = 0; x < tree->width; ++x) {
            /* The texel at x, y of the division is that many from its
             * origin in the picture. */
            rgb = xgl_palette + 3 * picture((x + tree->origin[0]) % tree->width,
                                            (y + tree->origin[1]) % tree->height);
            s = x + .5; t = y + .5;
            for (index = 0;;) {
                m = sums[index];
                m[0] += 1; m[1] += s; m[2] += t; m[3] += s * s; m[4] += s * t; m[5] += t * t;
                for (k = 0; k < 3; ++k) {
                    m[6 + 3 * k] += rgb[k]; m[7 + 3 * k] += rgb[k] * s; m[8 + 3 * k] += rgb[k] * t;
                }
                if (x < box[index][0]) box[index][0] = x;
                if (x > box[index][1]) box[index][1] = x;
                if (y < box[index][2]) box[index][2] = y;
                if (y > box[index][3]) box[index][3] = y;
                node = &tree->nodes[index];
                if (node->child[0] < 0) break;
                index = node->child[XGL_ShapeTexelSide(node, x, y)];
            }
        }
    for (i = 0; i < tree->count; ++i) {
        m = sums[i];
        mean_s = mean_t = ss = st = tt = det = 0;
        if (m[0] >= 12) {
            mean_s = m[1] / m[0]; mean_t = m[2] / m[0];
            ss = m[3] - m[1] * mean_s + .25 * m[0];
            st = m[4] - m[1] * mean_t;
            tt = m[5] - m[2] * mean_t + .25 * m[0];
            det = ss * tt - st * st;
            assert(det > 0);
            /* The run goes as far as the node's first and last column and row. */
            assert(shades[i].low[0] == box[i][0] && shades[i].high[0] == box[i][1] + 1);
            assert(shades[i].low[1] == box[i][2] && shades[i].high[1] == box[i][3] + 1);
        }
        assert(fabs(shades[i].center[0] - mean_s) < .001 && fabs(shades[i].center[1] - mean_t) < .001);
        for (k = 0; k < 3; ++k) {
            along = down = 0;
            if (m[0] >= 12) {
                sc = m[7 + 3 * k] - m[6 + 3 * k] * mean_s; tc = m[8 + 3 * k] - m[6 + 3 * k] * mean_t;
                along = (sc * tt - tc * st) / det;
                down = (tc * ss - sc * st) / det;
            }
            assert(fabs(shades[i].along[k] - along) < .001 + .001 * fabs(along));
            assert(fabs(shades[i].down[k] - down) < .001 + .001 * fabs(down));
        }
    }
}

static void test_shades(void)
{
    xgl_shape_tree_t *tree;
    const xgl_shape_shade_t *shades, *other;
    texture_t *first, *second, *small;
    float value, worst;
    int x, y, node, steep, i, runs;
    XGL_ShapesClear();
    first = make(0, 64, 64, panel_ramp);
    tree = XGL_TextureShapes(first);
    assert(tree);
    check_tree(tree);
    shades = XGL_ShapeShades(tree, first);
    assert(shades && shades == tree->shades);
    check_shades(tree, shades, panel_ramp);
    /* The ground is flat: no run. */
    node = node_at(tree, 4, 4);
    assert(shades[node].along[0] == 0 && shades[node].down[0] == 0);
    /* The panel is in bands, each climbing nearly two levels a texel
     * across and none down: with the color at its middle, a band's run
     * gives every texel of it to within two levels, where the color alone
     * is five or six out at its sides. */
    worst = 0; steep = 0;
    for (y = 12; y < 44; ++y)
        for (x = 16; x < 40; ++x) {
            node = node_at(tree, x, y);
            assert(shades[node].along[0] > 1.7f && shades[node].along[0] < 2 && shades[node].down[0] == 0);
            assert(shades[node].along[1] == shades[node].along[0] && shades[node].along[2] == shades[node].along[0]);
            value = tree->colors[3 * node] +
                    shades[node].along[0] * (((x - tree->origin[0]) & 63) + .5f - shades[node].center[0]);
            assert(fabs(value - panel_ramp(x, y)) <= 2);
            if (abs(tree->colors[3 * node] - panel_ramp(x, y)) > worst)
                worst = (float)abs(tree->colors[3 * node] - panel_ramp(x, y));
            ++steep;
        }
    assert(steep == 24 * 32 && worst >= 5);
    /* Another frame laid over the division has runs of its own: down the
     * panel, not across. Worked out once. */
    second = make(1, 64, 64, panel_ramp_down);
    first->anim_total = second->anim_total = 2;
    first->anim_next = second; second->anim_next = first;
    tree = XGL_TextureShapes(first);
    assert(tree && XGL_TextureShapes(second) == tree);
    assert(XGL_ShapeShades(tree, first) == tree->shades);
    other = XGL_ShapeShades(tree, second);
    assert(other && other != tree->shades && XGL_ShapeShades(tree, second) == other);
    check_shades(tree, other, panel_ramp_down);
    check_shades(tree, tree->shades, panel_ramp);
    node = node_at(tree, 20, 20);
    assert(other[node].down[0] < -1.9f && other[node].down[0] > -2.01f && fabs(other[node].along[0]) < .001f);
    /* A frame of another size cannot be laid over it; nor anything over
     * no division. */
    small = make(2, 32, 32, flat);
    assert(!XGL_ShapeShades(tree, small) && !XGL_ShapeShades(NULL, first));
    /* A part of fewer than twelve texels has no run, however its tone
     * climbs: there is too little to tell by. One of twelve has. */
    XGL_ShapesClear();
    tree = XGL_TextureShapes(make(3, 16, 16, block_nine));
    assert(tree);
    shades = XGL_ShapeShades(tree, &textures[3]);
    check_shades(tree, shades, block_nine);
    node = node_at(tree, 6, 6);
    assert(node_at(tree, 5, 5) == node && node_at(tree, 7, 7) == node && node_at(tree, 8, 6) != node);
    assert(shades[node].along[0] == 0 && shades[node].down[0] == 0 && shades[node].center[0] == 0);
    tree = XGL_TextureShapes(make(4, 16, 16, block_twelve));
    assert(tree);
    shades = XGL_ShapeShades(tree, &textures[4]);
    check_shades(tree, shades, block_twelve);
    node = node_at(tree, 6, 6);
    assert(node_at(tree, 5, 5) == node && node_at(tree, 7, 8) == node && node_at(tree, 8, 6) != node);
    assert(shades[node].along[0] > 6.5f && shades[node].along[0] < 8 && shades[node].down[0] == 0);
    /* The pictures of the other tests: whatever the division, its runs
     * are those of its texels. */
    XGL_ShapesClear();
    runs = 0;
    for (i = 0; i < 4; ++i) {
        static int (*const pictures[4])(int, int) = {panel, slope, ramp, stripe};
        tree = XGL_TextureShapes(make(i, 64, 64, pictures[i]));
        if (!tree) continue;
        ++runs;
        check_shades(tree, XGL_ShapeShades(tree, &textures[i]), pictures[i]);
    }
    assert(runs >= 3);
    /* Tilted cuts that pass through the middles of texels, where a hair
     * decides the side a texel is on: every texel is still counted on the
     * side it is judged to be, in every row. One cut each, the picture's
     * grain on either side. */
    {
        static xgl_shape_tree_t one;
        static xgl_shape_node_t cut[3];
        static xgl_shape_shade_t runs_of[3];
        static const float slopes[6][2] = {{1, 1}, {1, -1}, {-1, 1}, {-1, -1}, {.6f, .8f}, {-.28f, .96f}};
        int j, m;
        memset(&one, 0, sizeof(one));
        memset(cut, 0, sizeof(cut));
        one.width = one.height = 64; one.area = 4096; one.count = 3; one.nodes = cut;
        cut[0].child[0] = 1; cut[0].child[1] = 2;
        cut[1].child[0] = cut[1].child[1] = cut[2].child[0] = cut[2].child[1] = -1;
        make(0, 64, 64, noise);
        for (j = 0; j < 6; ++j)
            for (m = -40; m <= 100; m += 3) {
                cut[0].a = slopes[j][0] * (j < 4 ? (float)sqrt(.5) : 1);
                cut[0].b = slopes[j][1] * (j < 4 ? (float)sqrt(.5) : 1);
                /* Through the middle of the texel at column m of the top row. */
                cut[0].d = cut[0].a * (m + .5f) + cut[0].b * .5f;
                assert(XGL_ShapeColorNodes(&one, images[0].texels, NULL, runs_of));
                check_shades(&one, runs_of, noise);
            }
    }
    /* In colors: as the panel's index climbs its red climbs, its green
     * falls half as fast and its blue stays. Each has its own run. */
    XGL_ShapesClear();
    for (i = 0; i < 256; ++i) {
        xgl_palette[3 * i] = (byte)i; xgl_palette[3 * i + 1] = (byte)(200 - i / 2); xgl_palette[3 * i + 2] = 90;
    }
    tree = XGL_TextureShapes(make(0, 64, 64, panel_ramp));
    assert(tree);
    shades = XGL_ShapeShades(tree, &textures[0]);
    check_shades(tree, shades, panel_ramp);
    node = node_at(tree, 20, 20);
    assert(shades[node].along[0] > 1.5f && shades[node].along[1] < -.7f && shades[node].along[1] > -1.1f);
    assert(shades[node].along[2] == 0);
    for (i = 0; i < 256; ++i)
        xgl_palette[3 * i] = xgl_palette[3 * i + 1] = xgl_palette[3 * i + 2] = (byte)i;
    XGL_ShapesClear();
}

/* Textures with grain. Slabs of two tones, 32 texels by 16, each course set
 * half a slab along from the one above, under grain that swamps them: of 24
 * levels between the tones, and up to 40 either way of grain. Then the same
 * with less grain and each slab lighter toward its middle, which no piece
 * of one color or one slope follows. */
static int grain(int x, int y, int most)
{
    unsigned int n = (unsigned int)x * 73856093u ^ (unsigned int)y * 19349663u;
    n = (n ^ (n >> 13)) * 1274126177u;
    return (int)((n >> 8) % 1000) * (2 * most + 1) / 1000 - most;
}
static int slabs(int x, int y)
{
    int course = y / 16, slab = (x + (course & 1) * 16) / 32;
    return ((course + slab) & 1 ? 162 : 138) + grain(x, y, 40);
}
static int slabs_blotched(int x, int y)
{
    int course = y / 16, slab = (x + (course & 1) * 16) / 32;
    int lx = (x + (course & 1) * 16) % 32 - 16, ly = y % 16 - 8;
    return ((course + slab) & 1 ? 162 : 138) + 28 - 28 * (lx * lx + 4 * ly * ly) / 256 + grain(x, y, 30);
}

/* Four stripes of two tones, 22 levels apart, under grain of 20 levels
 * either way, texel by texel like a chessboard. No cut tells anything of
 * such grain, so the division ends at the stripes, before it has as many
 * pieces as the verdict otherwise waits for. */
static int stripes_checked(int x, int y)
{
    return 128 + ((x / 16) & 1 ? 11 : -11) + ((x + y) & 1 ? 20 : -20);
}
/* The same under heavier grain, with a small plate in each stripe, 40
 * levels off it: more pieces than the verdict looks at. */
static int plates_checked(int x, int y)
{
    int stripe = x / 16, lx = x % 16, ly = (y + 16 * stripe) % 64;
    int tone = 128 + (stripe & 1 ? 11 : -11);
    if (lx >= 6 && lx < 10 && ly >= 8 && ly < 16) tone += stripe & 1 ? -40 : 40;
    return tone + ((x + y) & 1 ? 26 : -26);
}

/* How a texture with grain is judged. As things stand a texture has shapes
 * if its pieces leave under 85% of the error a smooth mesh leaves; grain
 * counts against both alike, and under enough of it nothing passes. Asked
 * to, the examination takes the grain out of both and passes a texture
 * whose pieces then leave under the share asked. */
/* The grain of the texture in hand, reckoned plainly: every texel against
 * the mean of the nine about it, wrapped, in each color. */
static double grain_plainly(void)
{
    double total = 0, mean, difference;
    int x, y, dx, dy, c, w = xgl_shape.width, h = xgl_shape.height;
    for (y = 0; y < h; ++y)
        for (x = 0; x < w; ++x)
            for (c = 0; c < 3; ++c) {
                mean = 0;
                for (dy = -1; dy <= 1; ++dy)
                    for (dx = -1; dx <= 1; ++dx)
                        mean += xgl_shape.texel[((y + dy + h) % h) * w + (x + dx + w) % w][c];
                difference = xgl_shape.texel[y * w + x][c] - mean / 9;
                total += difference * difference;
            }
    return total / (3.0 * w * h) * (9.0 / 8.0);
}

static void test_grain(void)
{
    static unsigned int flat_texels[16 * 12][4];
    xgl_shape_tree_t *tree;
    xgl_shape_node_t *before;
    texture_t *grainy, *blotched, *plain, *noisy;
    int i, x, y, count, calls, examined, shaped, light, dark;
    XGL_ShapesClear();
    XGL_ShapesJudge(0);
    grainy = make(0, 64, 64, slabs);
    blotched = make(1, 64, 64, slabs_blotched);
    plain = make(2, 64, 64, panel);
    noisy = make(3, 64, 64, noise);
    /* As things stand: only the panel. Its division is kept for later. */
    assert(!XGL_TextureShapes(grainy) && !XGL_TextureShapes(blotched) && !XGL_TextureShapes(noisy));
    tree = XGL_TextureShapes(plain);
    assert(tree);
    count = tree->count;
    before = (xgl_shape_node_t *)malloc((size_t)count * sizeof(*before));
    assert(before);
    memcpy(before, tree->nodes, (size_t)count * sizeof(*before));
    /* Judged with the grain out, at six tenths: what was known is forgotten,
     * and the slabs have shapes. Nine texels in ten are in a piece of their
     * slab's tone, to within ten levels; under the grain the pieces do not
     * all follow the slabs exactly. */
    XGL_ShapesJudge(.6f);
    XGL_ShapesCount(&examined, &shaped);
    assert(examined == 0 && shaped == 0);
    tree = XGL_TextureShapes(grainy);
    assert(tree);
    check_tree(tree);
    light = dark = 0;
    for (y = 0; y < 64; ++y)
        for (x = 0; x < 64; ++x) {
            i = tree->colors[3 * node_at(tree, x, y)];
            if (slabs(x, y) - grain(x, y, 40) == 162) light += abs(i - 162) <= 10;
            else dark += abs(i - 138) <= 10;
        }
    assert(light > 2048 * 8 / 10 && dark > 2048 * 8 / 10 && light + dark > 4096 * 85 / 100);
    /* The blotched slabs' pieces leave more than that share, and grain
     * alone has nothing but grain. */
    assert(!XGL_TextureShapes(blotched) && !XGL_TextureShapes(noisy));
    /* A texture that had shapes has them still, and the same ones. */
    tree = XGL_TextureShapes(plain);
    assert(tree && tree->count == count);
    for (i = 0; i < count; ++i) {
        assert(tree->nodes[i].a == before[i].a && tree->nodes[i].b == before[i].b && tree->nodes[i].d == before[i].d);
        assert(tree->nodes[i].child[0] == before[i].child[0] && tree->nodes[i].gain == before[i].gain);
    }
    /* Asked the same again, nothing is forgotten. */
    calls = texel_calls;
    XGL_ShapesJudge(.6f);
    assert(XGL_TextureShapes(plain) == tree && texel_calls == calls);
    /* At more, the blotched slabs pass as well. */
    XGL_ShapesJudge(.85f);
    assert(XGL_TextureShapes(grainy) && XGL_TextureShapes(blotched) && !XGL_TextureShapes(noisy));
    /* The most that can be asked is .95: asked more, it is that, and grain
     * alone still has no shapes. */
    XGL_ShapesJudge(7);
    assert(xgl_shape_grain == .95f);
    assert(!XGL_TextureShapes(noisy));
    tree = XGL_TextureShapes(grainy);
    calls = texel_calls;
    XGL_ShapesJudge(.95f);
    assert(XGL_TextureShapes(grainy) == tree && texel_calls == calls);
    /* Less than nothing is nothing: back to how things stand. */
    XGL_ShapesJudge(-3);
    assert(!XGL_TextureShapes(grainy) && !XGL_TextureShapes(blotched) && XGL_TextureShapes(plain));
    calls = texel_calls;
    XGL_ShapesJudge(0);
    assert(XGL_TextureShapes(plain) && texel_calls == calls);
    free(before);
    XGL_ShapesClear();

    /* A division that ends before the verdict is looked for has it at its
     * end, and by the same judgement: the stripes are four pieces, each of
     * its stripe's tone, and with the piece the border of the repeat makes
     * nine nodes. As things stand their pieces leave 88% of what a smooth
     * mesh does. */
    XGL_ShapesJudge(0);
    assert(!XGL_TextureShapes(make(0, 64, 64, stripes_checked)));
    assert(!XGL_TextureShapes(make(1, 64, 64, plates_checked)));
    XGL_ShapesJudge(.6f);
    tree = XGL_TextureShapes(make(0, 64, 64, stripes_checked));
    assert(tree && tree->count == 9);
    check_tree(tree);
    for (x = 0; x < 64; ++x)
        assert(near_value(tree->colors[3 * node_at(tree, x, 20)], 128 + ((x / 16) & 1 ? 11 : -11)));
    /* The plated stripes do not pass at that, and do at three quarters.
     * Their pieces leave 93% as things stand, which is more than the 90%
     * that tilted cuts are tried on and the division taken to its end: that
     * too goes by the judgement asked for. Taken to its end, every plate is
     * a piece of its own, in its own tone: 20 pieces, where the verdict
     * looked at ten. */
    assert(!XGL_TextureShapes(make(1, 64, 64, plates_checked)));
    XGL_ShapesJudge(.75f);
    tree = XGL_TextureShapes(make(1, 64, 64, plates_checked));
    assert(tree && tree->count == 39);
    check_tree(tree);
    for (i = 0; i < 4; ++i) {
        /* A texel of the plate: it lies from 6 to 9 across its stripe and
         * for eight texels down. */
        x = 16 * i + 8; y = (12 + 48 * i) % 64;
        assert(plates_checked(x, y) - ((x + y) & 1 ? 26 : -26) == 128 + (i & 1 ? 11 - 40 : 40 - 11));
        assert(near_value(tree->colors[3 * node_at(tree, x, y)], 128 + (i & 1 ? 11 - 40 : 40 - 11)));
        assert(near_value(tree->colors[3 * node_at(tree, x, (y + 32) % 64)], 128 + (i & 1 ? 11 : -11)));
        assert(node_at(tree, x - 2, y - 4) == node_at(tree, x, y) && node_at(tree, x + 1, y + 3) == node_at(tree, x, y));
        assert(node_at(tree, x - 3, y) != node_at(tree, x, y) && node_at(tree, x + 2, y) != node_at(tree, x, y));
        assert(node_at(tree, x, y - 5) != node_at(tree, x, y) && node_at(tree, x, y + 4) != node_at(tree, x, y));
    }
    XGL_ShapesJudge(0);
    XGL_ShapesClear();

    /* The grain itself, on texels set down by hand: 16 by 12. A flat
     * texture has none. */
    xgl_shape.texel = flat_texels; xgl_shape.width = 16; xgl_shape.height = 12;
    for (i = 0; i < 16 * 12; ++i) flat_texels[i][0] = flat_texels[i][1] = flat_texels[i][2] = 100;
    assert(XGL_ShapeGrain() == 0);
    /* One texel 90 levels up, in red: it is that far from the mean of its
     * nine less a ninth, and each of the eight about it a ninth of it the
     * other way; scaled up by nine eighths that is the texel's own square,
     * over all the texels and the three colors. Wherever it lies: the
     * texture repeats, and the nine about a corner are across the edges. */
    for (i = 0; i < 4; ++i) {
        static const int at[4] = {5 * 16 + 7, 0, 15, 11 * 16 + 15};
        flat_texels[at[i]][0] = 190;
        assert(fabs(XGL_ShapeGrain() - 90.0 * 90.0 / (16 * 12 * 3)) < 1e-9);
        flat_texels[at[i]][0] = 100;
    }
    /* Texels 30 up and 30 down by turns, like a chessboard, in all three
     * colors: each has four of its own kind about it and four of the other,
     * and is eight ninths of 30 from the mean of the nine. */
    for (y = 0; y < 12; ++y)
        for (x = 0; x < 16; ++x)
            flat_texels[y * 16 + x][0] = flat_texels[y * 16 + x][1] = flat_texels[y * 16 + x][2] =
                (unsigned int)((x + y) & 1 ? 130 : 70);
    assert(fabs(XGL_ShapeGrain() - 30.0 * 30.0 * 8 / 9) < 1e-9);
    /* And against the plain reckoning, texel by texel, on texels at random:
     * sizes down to a single texel, where the nine about a texel are that
     * one texel over again, and up to the largest examined, with the
     * extremes of color in it. */
    {
        static unsigned int random_texels[XGL_SHAPE_SIDE * XGL_SHAPE_SIDE][4];
        static const int sizes[][2] = {{1, 1}, {1, 7}, {7, 1}, {2, 2}, {2, 5}, {3, 3}, {5, 2}, {16, 12},
                                       {64, 1}, {33, 47}, {XGL_SHAPE_SIDE, 3}, {XGL_SHAPE_SIDE, XGL_SHAPE_SIDE}};
        unsigned int seed = 12345u;
        double plain_grain;
        int size, kind;
        xgl_shape.texel = random_texels;
        for (size = 0; size < (int)(sizeof(sizes) / sizeof(sizes[0])); ++size)
            for (kind = 0; kind < 3; ++kind) {
                xgl_shape.width = sizes[size][0]; xgl_shape.height = sizes[size][1];
                for (i = 0; i < xgl_shape.width * xgl_shape.height; ++i)
                    for (x = 0; x < 3; ++x) {
                        seed = seed * 1664525u + 1013904223u;
                        /* Any color; black and white only; nearly flat. */
                        random_texels[i][x] = kind == 0 ? seed >> 24 : kind == 1 ? (seed >> 31) * 255 : 200 + (seed >> 30);
                    }
                plain_grain = grain_plainly();
                assert(fabs(XGL_ShapeGrain() - plain_grain) <= 1e-9 * (1 + plain_grain));
                if (xgl_shape.width == 1 && xgl_shape.height == 1) assert(plain_grain == 0);
                else if (kind == 1 && xgl_shape.width * xgl_shape.height > 16) assert(plain_grain > 1000);
            }
    }
    xgl_shape.texel = NULL;

    /* The judgement, with a grain of ten levels: a hundred, squared. */
    xgl_shape_grain = .6f; xgl_shape.grain = 100;
    /* Under 85% as things stand: passed whatever the grain. */
    assert(XGL_ShapeBetter(8, 10, XGL_SHAPE_BETTER));
    /* A smooth mesh at 12 leaves 44 besides the grain; six tenths of that
     * error is 15.84 of it squared. Pieces at 10.5 leave 10.25 and pass; at
     * 10.9 they leave 18.81 and do not. */
    assert(!(10.5 < 12 * XGL_SHAPE_BETTER));
    assert(XGL_ShapeBetter(10.5, 12, XGL_SHAPE_BETTER));
    assert(!XGL_ShapeBetter(10.9, 12, XGL_SHAPE_BETTER));
    /* Tilted cuts are tried on as much more hope as before: five hundredths
     * of the share. Pieces at 10.85 leave 17.72, under .65 squared of 44. */
    assert(!XGL_ShapeBetter(10.85, 12, XGL_SHAPE_BETTER) && XGL_ShapeBetter(10.85, 12, XGL_SHAPE_HOPE));
    assert(!XGL_ShapeBetter(10.9, 12, XGL_SHAPE_HOPE));
    /* Pieces that leave less than the grain leave nothing besides it. */
    assert(XGL_ShapeBetter(9.9, 11, XGL_SHAPE_BETTER));
    /* A smooth mesh that leaves under two levels besides the grain: there is
     * nothing to tell by, however little the pieces leave. */
    assert(!XGL_ShapeBetter(9.99, 10.19, XGL_SHAPE_BETTER));
    assert(XGL_ShapeBetter(9.99, 10.2, XGL_SHAPE_BETTER));
    /* Not asked, only as things stand. */
    xgl_shape_grain = 0;
    assert(!XGL_ShapeBetter(10.5, 12, XGL_SHAPE_BETTER) && XGL_ShapeBetter(8, 10, XGL_SHAPE_BETTER));
    xgl_shape.grain = 0;
}

/* A sign 32 texels square: two bright bars on a dark ground, a faint block
 * between them and a thin strip under them. Then the same picture drawn
 * twice the size. */
static int sign(int x, int y)
{
    if (y >= 26 && y < 28) return 250;
    if (y >= 6 && y < 22 && ((x >= 6 && x < 10) || (x >= 20 && x < 24))) return 220;
    if (x >= 12 && x < 18 && y >= 9 && y < 15) return 74;
    return 50;
}
static int sign_doubled(int x, int y) { return sign(x / 2, y / 2); }
/* The same sign with grain over it: each texel a little off its color. */
static int sign_grainy(int x, int y)
{
    int value = sign(x, y) + (noise(x, y) - 120) / 6;
    return value > 255 ? 255 : value;
}
/* A smooth swell that repeats every 32 texels, or every 16. */
static int swell(int x, int y)
{
    return 128 + (int)(60 * sin(x * (2 * 3.14159265 / 32)) * cos(y * (2 * 3.14159265 / 32)));
}
static int swell_fine(int x, int y) { return swell(2 * x, 2 * y); }
/* Four lamps, one in each quarter of 32 texels square: no single cut sets
 * any of them apart. */
static int lamps(int x, int y)
{
    return ((x >= 4 && x < 12) || (x >= 20 && x < 28)) && ((y >= 4 && y < 12) || (y >= 20 && y < 28)) ? 220 : 50;
}
/* A glow with no edge to it. */
static int glow(int x, int y)
{
    double dx = x - 15.5, dy = y - 15.5;
    return 60 + (int)(160 * exp(-(dx * dx + dy * dy) / 60.0));
}
/* A strip light 16 texels wide: a bright bar along it between dark edges. */
static int strip_light(int x, int y) { (void)y; return x >= 5 && x < 11 ? 240 : 40; }

/* A small texture is examined at its own scale: as the same picture drawn
 * XGL_SHAPE_FULL texels to a side would be. */
static void test_small_textures(void)
{
    xgl_shape_tree_t *small, *large, *tree;
    const xgl_shape_node_t *a, *b;
    int i, x, y, examined, shaped;
    XGL_ShapesClear();
    small = XGL_TextureShapes(make(0, 32, 32, sign));
    large = XGL_TextureShapes(make(1, 64, 64, sign_doubled));
    assert(small && large);
    check_tree(small); check_tree(large);
    /* It has every part of the sign, the faint block too: a cut is asked
     * for as much less as the texture has fewer texels than at full size. */
    assert(small->count >= 2 * 8 - 1);
    assert(near_value(small->colors[3 * node_at(small, 8, 12)], 220));
    assert(near_value(small->colors[3 * node_at(small, 22, 12)], 220));
    assert(near_value(small->colors[3 * node_at(small, 15, 12)], 74));
    assert(near_value(small->colors[3 * node_at(small, 15, 18)], 50));
    assert(near_value(small->colors[3 * node_at(small, 15, 27)], 250));
    assert(near_value(small->colors[3 * node_at(small, 15, 2)], 50));
    /* It is divided as the doubled picture is, cut for cut: each at twice
     * the place, for four times the gain. */
    assert(small->count == large->count);
    assert(large->origin[0] == 2 * small->origin[0] && large->origin[1] == 2 * small->origin[1]);
    for (i = 0; i < small->count; ++i) {
        a = &small->nodes[i]; b = &large->nodes[i];
        assert(a->child[0] == b->child[0] && a->child[1] == b->child[1] && a->flags == b->flags);
        assert(!memcmp(small->colors + 3 * i, large->colors + 3 * i, 3));
        if (a->child[0] < 0) continue;
        assert(a->a == b->a && a->b == b->b && b->d == 2 * a->d);
        assert(fabs(b->gain - 4 * a->gain) <= 1e-4 * b->gain);
    }
    for (y = 0; y < 32; ++y)
        for (x = 0; x < 32; ++x) {
            assert(near_value(small->colors[3 * node_at(small, x, y)], sign(x, y)));
            assert(near_value(large->colors[3 * node_at(large, 2 * x + 1, 2 * y)], sign(x, y)));
        }
    /* Both count as the same number of texels when a wall's detail is
     * budgeted. A larger texture counts as what it has; so does a strip
     * that has as many texels, and one that has fewer counts as the
     * square does. */
    assert(small->area == XGL_SHAPE_FULL * XGL_SHAPE_FULL && large->area == small->area);
    tree = XGL_TextureShapes(make(2, 128, 128, panel));
    assert(tree && tree->area == 128 * 128);
    tree = XGL_TextureShapes(make(2, 32, 160, strip_light));
    assert(tree && tree->area == 32 * 160);
    tree = XGL_TextureShapes(make(3, 16, 128, strip_light));
    assert(tree && tree->area == XGL_SHAPE_FULL * XGL_SHAPE_FULL);
    check_tree(tree);
    assert(near_value(tree->colors[3 * node_at(tree, 8, 70)], 240));
    assert(near_value(tree->colors[3 * node_at(tree, 2, 70)], 40));
    /* Judged on the two pieces that a mesh with a vertex every 16 texels
     * pays for, four lamps could not pass: one cut sets none of them
     * apart. Judged on what the same picture has at full size, they do. */
    tree = XGL_TextureShapes(make(4, 32, 32, lamps));
    assert(tree);
    check_tree(tree);
    for (y = 0; y < 32; ++y)
        for (x = 0; x < 32; ++x) assert(near_value(tree->colors[3 * node_at(tree, x, y)], lamps(x, y)));
    /* Grain over the sign does not hide it. */
    tree = XGL_TextureShapes(make(4, 32, 32, sign_grainy));
    assert(tree);
    assert(abs(tree->colors[3 * node_at(tree, 8, 12)] - 220) <= 12);
    assert(abs(tree->colors[3 * node_at(tree, 15, 18)] - 50) <= 12);
    assert(abs(tree->colors[3 * node_at(tree, 15, 27)] - 250) <= 12);
    /* And being small makes nothing of what has no shapes: one color,
     * grain alone, a smooth swell. */
    assert(!XGL_TextureShapes(make(5, 32, 32, flat)));
    assert(!XGL_TextureShapes(make(6, 32, 32, noise)));
    assert(!XGL_TextureShapes(make(7, 32, 32, swell)));
    assert(!XGL_TextureShapes(make(5, 16, 16, noise)));
    assert(!XGL_TextureShapes(make(6, 48, 48, noise)));
    assert(!XGL_TextureShapes(make(7, 16, 64, noise)));
    assert(!XGL_TextureShapes(make(5, 16, 16, swell_fine)));
    /* Nor of a glow, which the finer mesh a small texture is compared
     * with shows as well as pieces could. */
    assert(!XGL_TextureShapes(make(6, 32, 32, glow)));
    XGL_ShapesCount(&examined, &shaped);
    assert(examined == 15 && shaped == 7);
    XGL_ShapesClear();
}

/* A light of five like bars on a dark ground, and a strip of another tone
 * below them. */
static int bars(int x, int y)
{
    if (y >= 50 && y < 54) return 120;
    if (y >= 8 && y < 40 && x >= 4 && x < 56 && (x - 4) % 12 < 4) return 220;
    return 40;
}

/* The node whose piece holds a texel when the cuts made are the first so
 * many: those whose children are nodes up to `most`. */
static int node_under(const xgl_shape_tree_t *tree, int most, int x, int y)
{
    const xgl_shape_node_t *node;
    float s, t;
    int index;
    s = (float)((x - tree->origin[0] + tree->width) % tree->width) + .5f;
    t = (float)((y - tree->origin[1] + tree->height) % tree->height) + .5f;
    for (index = 0;;) {
        node = &tree->nodes[index];
        if (node->child[0] < 0 || node->child[1] > most) return index;
        if ((node->flags & XGL_SHAPE_PAIRED) && tree->nodes[node->child[1]].child[1] > most) return index;
        index = node->child[node->a * s + node->b * t >= node->d];
    }
}

/* The same light with its bars hardly lighter than the ground: they do not
 * stand out. */
static int bars_faint(int x, int y)
{
    if (y >= 50 && y < 54) return 200;
    if (y >= 8 && y < 40 && x >= 4 && x < 56 && (x - 4) % 12 < 4) return 58;
    return 40;
}
/* Bars, and the gaps between them, each of a width of its own. */
static int bars_unlike(int x, int y)
{
    if (y >= 50 && y < 54) return 120;
    if (y >= 8 && y < 40 && ((x >= 3 && x < 5) || (x >= 11 && x < 15) ||
                              (x >= 25 && x < 32) || x >= 50)) return 220;
    return 40;
}
/* Three bars of one tone and, between them, two of another. */
static int bars_two_tones(int x, int y)
{
    if (y >= 50 && y < 54) return 120;
    if (y >= 8 && y < 40 && x >= 4 && x < 56 && (x - 4) % 12 < 4)
        return ((x - 4) / 12) & 1 ? 160 : 220;
    return 40;
}
/* Five dots of nine texels. */
static int dots(int x, int y)
{
    if (y >= 50 && y < 54) return 120;
    if (y >= 20 && y < 23 && x >= 4 && x < 56 && (x - 4) % 12 < 3) return 220;
    return 40;
}
/* On a texture 128 square, five squares of 25 texels: enough texels, but
 * each a seven-hundredth part of the repeat. */
static int specks(int x, int y)
{
    if (y >= 100 && y < 108) return 120;
    if (y >= 40 && y < 45 && x >= 8 && x < 112 && (x - 8) % 24 < 5) return 220;
    return 40;
}
/* Two panels alike, each over a third of the repeat, with dark borders
 * each of a width of its own. */
static int halves(int x, int y)
{
    if (y >= 57 && y < 61) return 120;
    if (y >= 2 && y < 54 && ((x >= 2 && x < 29) || (x >= 35 && x < 62))) return 220;
    return 40;
}

/* How many of the texels at `x`, in row `y`, are in pieces of about the
 * level `level` when a step that pays for so many pieces has made its
 * cuts: each such piece is a detail the step shows on its own. */
static int details_shown(const xgl_shape_tree_t *tree, int pieces, const int *x, int count, int y, int level)
{
    int i, shown;
    shown = 0;
    for (i = 0; i < count; ++i)
        if (abs(tree->colors[3 * node_under(tree, 2 * tree->cuts[pieces], x[i], y)] - level) <= 3) ++shown;
    return shown;
}

/* A picture with no matched pieces: every step makes just the cuts its
 * pieces pay for, and so shows the `count` details at `x` one after
 * another. */
static void assert_steps_plain(int size, int (*picture)(int, int), const int *x, int count, int y, int level)
{
    xgl_shape_tree_t *tree;
    int pieces, total, shown, between;
    XGL_ShapesClear();
    tree = XGL_TextureShapes(make(0, size, size, picture));
    assert(tree);
    check_tree(tree);
    total = (tree->count - 1) / 2;
    between = 0;
    for (pieces = 1; pieces <= XGL_SHAPE_PIECES; ++pieces) {
        assert(tree->cuts[pieces] == (pieces - 1 < total ? pieces - 1 : total));
        shown = details_shown(tree, pieces, x, count, y, level);
        if (shown > 0 && shown < count) ++between;
    }
    assert(between >= 2);
}

/* A step of detail shows matched pieces all or none: so many of one thing,
 * of one size and color, that stand out from what is around them. It ends
 * before the cuts that take them out or after, never among them. Nothing
 * else holds a step back: pieces that only cost about the same to cut out
 * come one after another. */
static void test_steps_keep_matched_pieces(void)
{
    static const int five[5] = {6, 18, 30, 42, 54}, light[3] = {6, 30, 54}, dim[2] = {18, 42};
    static const int unlike[4] = {3, 12, 28, 56}, dot[5] = {5, 17, 29, 41, 53};
    static const int speck[5] = {10, 34, 58, 82, 106}, half[2] = {16, 48};
    xgl_shape_tree_t *tree;
    int i, pieces, cuts, shown, total, all_shown, none_shown, between, first, second, apart;
    XGL_ShapesClear();
    tree = XGL_TextureShapes(make(0, 64, 64, bars));
    assert(tree);
    check_tree(tree);
    total = (tree->count - 1) / 2;
    /* Every cut made, each bar is a piece of its own. */
    for (i = 0; i < 5; ++i) assert(near_value(tree->colors[3 * node_at(tree, 6 + 12 * i, 20)], 220));
    assert(near_value(tree->colors[3 * node_at(tree, 12, 20)], 40));
    assert(tree->cuts[0] == 0 && tree->cuts[1] == 0 && tree->cuts[XGL_SHAPE_PIECES] == total);
    all_shown = none_shown = between = 0;
    for (pieces = 1; pieces <= XGL_SHAPE_PIECES; ++pieces) {
        cuts = tree->cuts[pieces];
        /* More pieces paid for, no fewer cuts; never more than twice the
         * pieces. */
        assert(cuts >= tree->cuts[pieces - 1] && cuts <= total && cuts + 1 <= 2 * pieces);
        /* The bars: all of them pieces of their own, or none. */
        shown = details_shown(tree, pieces, five, 5, 20, 220);
        assert(shown == 0 || shown == 5);
        if (shown) ++all_shown; else ++none_shown;
        /* A count of pieces that would have stopped among the bars. */
        shown = 0;
        for (i = 0; i < 5; ++i)
            if (pieces - 1 <= total && abs(tree->colors[3 * node_under(tree, 2 * (pieces - 1), 6 + 12 * i, 20)] - 220) <= 3) ++shown;
        if (shown > 0 && shown < 5) ++between;
    }
    /* Both happen, and stopping by the count alone would have parted them. */
    assert(all_shown > 0 && none_shown > 0 && between >= 2);
    /* The strip below the bars is no part of the set and does not wait for
     * them: the step that pays for two pieces cuts it off. */
    assert(tree->cuts[2] == 1);

    /* Two sets in one picture are each kept whole, and neither waits for
     * the other. */
    XGL_ShapesClear();
    tree = XGL_TextureShapes(make(0, 64, 64, bars_two_tones));
    assert(tree);
    apart = 0;
    for (pieces = 1; pieces <= XGL_SHAPE_PIECES; ++pieces) {
        first = details_shown(tree, pieces, light, 3, 20, 220);
        second = details_shown(tree, pieces, dim, 2, 20, 160);
        assert((first == 0 || first == 3) && (second == 0 || second == 2));
        if ((first != 0) != (second != 0)) ++apart;
    }
    assert(apart > 0);

    /* Not matched, and so cut out one after another: bars that do not
     * stand out; bars and gaps of different widths; dots of too few
     * texels; squares too small a part of their texture; and panels so
     * large that they are the picture and not details of it. */
    assert_steps_plain(64, bars_faint, five, 5, 20, 58);
    assert_steps_plain(64, bars_unlike, unlike, 4, 20, 220);
    assert_steps_plain(64, dots, dot, 5, 21, 220);
    assert_steps_plain(128, specks, speck, 5, 42, 220);
    XGL_ShapesClear();
    tree = XGL_TextureShapes(make(0, 64, 64, halves));
    assert(tree);
    total = (tree->count - 1) / 2;
    for (pieces = 1; pieces <= XGL_SHAPE_PIECES; ++pieces)
        assert(tree->cuts[pieces] == (pieces - 1 < total ? pieces - 1 : total));
    (void)half;
    XGL_ShapesClear();
}

/* The rule itself, on parts set down by hand as the examination leaves
 * them: which are matched, and which numbers of cuts would part a set. A
 * part is given by the columns and rows that bound it, its texels, its
 * level of gray, and the first of the two parts it is cut into, or -1. */
static void set_part(int index, int x0, int y0, int x1, int y1, int n, int level, int child, int paired)
{
    xgl_shape_part_t *part = &xgl_shape.part[index];
    memset(part, 0, sizeof(*part));
    part->x0 = x0; part->x1 = x1; part->y0 = y0; part->y1 = y1; part->n = n;
    part->color[0] = part->color[1] = part->color[2] = (byte)level;
    part->child[0] = (short)child; part->child[1] = (short)(child < 0 ? -1 : child + 1);
    part->paired = (byte)paired;
}

/* A ground of level 40 on a repeat `size` square, with three bars cut off
 * it one after another, each from what the cut before left: parts 1, 3 and
 * 5 are the bars, 2, 4 and 6 what is left, and a last cut divides that. */
static void set_bars(int size)
{
    int i;
    xgl_shape.width = xgl_shape.height = size;
    xgl_shape.count = 9;
    set_part(0, 0, 0, size, size, size * size, 40, 1, 0);
    for (i = 0; i < 4; ++i) {
        set_part(1 + 2 * i, 4 + 12 * i, 8, 8 + 12 * i, 24, 64, 220, -1, 0);
        set_part(2 + 2 * i, 8 + 12 * i, 0, size, size, size * (size - 8 - 12 * i), 40, i < 3 ? 3 + 2 * i : -1, 0);
    }
    /* The last cut makes no bar: two parts of the ground. */
    xgl_shape.part[7].color[0] = xgl_shape.part[7].color[1] = xgl_shape.part[7].color[2] = 40;
}

/* What XGL_ShapeMatched says of the parts as they stand, as a number: bit
 * k set when k cuts would part a set. */
static int parted_by(void)
{
    byte parted[XGL_SHAPE_PIECES];
    int k, bits;
    memset(parted, 7, sizeof(parted));
    XGL_ShapeMatched(parted);
    bits = 0;
    for (k = 0; k < XGL_SHAPE_PIECES; ++k) {
        assert(parted[k] <= 1);
        if (parted[k]) { assert(k < 30); bits |= 1 << k; }
    }
    return bits;
}

static void test_matched_parts(void)
{
    static xgl_shape_tree_t tree;
    static byte parted[XGL_SHAPE_PIECES];
    xgl_shape_part_t *bar;
    int i, k;
    /* Three bars alike: one cut shows one of them and two cuts two, and
     * either would part them. Three cuts show all three. */
    set_bars(64);
    assert(parted_by() == ((1 << 1) | (1 << 2)));
    bar = &xgl_shape.part[5];
    /* The third bar is no match for the others, and a step may end before
     * it, when: it has too few texels to be a thing of its own: */
    set_bars(32);
    assert(parted_by() == ((1 << 1) | (1 << 2)));
    bar->n = 12;
    assert(parted_by() == ((1 << 1) | (1 << 2)));
    bar->n = 11;
    assert(parted_by() == 1 << 1);
    /* it is too small a part of the repeat, one part in 250 of it: */
    set_bars(64);
    bar->n = 17;
    assert(parted_by() == ((1 << 1) | (1 << 2)));
    bar->n = 16;
    assert(parted_by() == 1 << 1);
    /* it is a third of the repeat or more, a part of the picture and no
     * detail of it: */
    set_bars(64);
    bar->n = 1365;
    assert(parted_by() == ((1 << 1) | (1 << 2)));
    bar->n = 1366;
    assert(parted_by() == 1 << 1);
    /* it is wider or taller than they are, by more than an eighth or a
     * texel: */
    set_bars(64);
    bar->x1 = bar->x0 + 5;
    assert(parted_by() == ((1 << 1) | (1 << 2)));
    bar->x1 = bar->x0 + 6;
    assert(parted_by() == 1 << 1);
    set_bars(64);
    bar->y1 = bar->y0 + 18;
    assert(parted_by() == ((1 << 1) | (1 << 2)));
    bar->y1 = bar->y0 + 19;
    assert(parted_by() == 1 << 1);
    /* or it is of another color, by more than twenty levels in any of
     * red, green and blue. */
    set_bars(64);
    bar->color[0] = bar->color[1] = bar->color[2] = 240;
    assert(parted_by() == ((1 << 1) | (1 << 2)));
    bar->color[2] = 241;
    assert(parted_by() == 1 << 1);
    /* None of the bars is matched when they do not stand out from what
     * they were cut from: by 24 levels in some one of the three. */
    set_bars(64);
    for (i = 1; i <= 5; i += 2)
        xgl_shape.part[i].color[0] = xgl_shape.part[i].color[1] = xgl_shape.part[i].color[2] = 63;
    assert(parted_by() == 0);
    for (i = 1; i <= 5; i += 2) xgl_shape.part[i].color[1] = 64;
    assert(parted_by() == ((1 << 1) | (1 << 2)));
    /* A part inside another like it is that one seen again, not a second
     * of the kind: the second bar is cut in two, and the part of it that
     * is like the first bar does not have to be shown with it. */
    set_bars(64);
    xgl_shape.count = 7;
    set_part(3, 16, 8, 20, 24, 64, 200, 5, 0);
    set_part(4, 20, 0, 64, 64, 2816, 40, -1, 0);
    set_part(5, 16, 8, 20, 24, 56, 240, -1, 0);
    set_part(6, 16, 8, 20, 24, 8, 60, -1, 0);
    assert(parted_by() == 1 << 1);
    /* A band's two cuts are made together or not at all: with the first
     * of them paid for and not the second, neither is made, and the part
     * the first would cut off is not shown. */
    set_bars(64);
    xgl_shape.count = 7;
    set_part(2, 8, 0, 64, 64, 3584, 40, 3, 1);
    set_part(4, 20, 0, 64, 64, 2816, 40, 5, 0);
    set_part(5, 20, 0, 24, 64, 256, 40, -1, 0);
    set_part(6, 24, 0, 64, 64, 2560, 40, -1, 0);
    assert(parted_by() == ((1 << 1) | (1 << 2)));
    xgl_shape.part[2].paired = 0;
    assert(parted_by() == 1 << 1);

    /* Where a step ends, given what would part a set: at the number of
     * cuts, among those that part none, nearest what its pieces pay for
     * as a proportion, and never at more than twice the pieces. Here are
     * ten cuts, and a set that three to seven of them would part. */
    memset(&tree, 0, sizeof(tree));
    tree.count = 21;
    memset(parted, 0, sizeof(parted));
    for (k = 3; k <= 7; ++k) parted[k] = 1;
    XGL_ShapeRuns(&tree, parted);
    assert(tree.cuts[0] == 0 && tree.cuts[1] == 0 && tree.cuts[2] == 1 && tree.cuts[3] == 2);
    /* Four and five pieces are nearer three than nine. Six are nearer
     * nine: the step makes eight cuts and shows the set whole. */
    assert(tree.cuts[4] == 2 && tree.cuts[5] == 2 && tree.cuts[6] == 8 && tree.cuts[8] == 8);
    assert(tree.cuts[9] == 8 && tree.cuts[10] == 9 && tree.cuts[11] == 10 && tree.cuts[XGL_SHAPE_PIECES] == 10);
    /* With one to six parting it, three pieces would be nearer eight than
     * one, but eight is more than twice three: the step makes no cut. */
    memset(parted, 0, sizeof(parted));
    for (k = 1; k <= 6; ++k) parted[k] = 1;
    XGL_ShapeRuns(&tree, parted);
    assert(tree.cuts[2] == 0 && tree.cuts[3] == 0 && tree.cuts[4] == 7 && tree.cuts[8] == 7);
    /* The last number of cuts is every cut there is, and a step may always
     * end there. */
    memset(parted, 1, sizeof(parted));
    XGL_ShapeRuns(&tree, parted);
    assert(tree.cuts[5] == 0 && tree.cuts[6] == 10 && tree.cuts[XGL_SHAPE_PIECES] == 10);
    /* A division of more cuts than a repeat may have pieces for. */
    tree.count = 2 * XGL_SHAPE_PIECES + 21;
    memset(parted, 0, sizeof(parted));
    XGL_ShapeRuns(&tree, parted);
    assert(tree.cuts[XGL_SHAPE_PIECES] == XGL_SHAPE_PIECES - 1 && tree.cuts[7] == 6);
}

/* A round lamp with a hard edge, on a dark ground with a strip below it. */
static int lamp(int x, int y)
{
    int dx = 2 * x - 47, dy = 2 * y - 47; /* About (23.5, 23.5), radius 14. */
    if (y >= 54 && y < 58) return 130;
    return dx * dx + dy * dy < 28 * 28 ? 230 : 40;
}
/* The same, so dim that its edge is no clearer than grain is. */
static int lamp_dim(int x, int y) { return lamp(x, y) == 230 ? 56 : lamp(x, y); }
/* A square lamp in a corner of the repeat. */
static int lamp_square(int x, int y) { return x >= 32 ? 120 : (x < 12 && y < 12 ? 230 : 40); }
/* Coarse grain, in blocks, with a brighter vein across its corner at 45
 * degrees, beside two plain panels. */
static int vein(int x, int y)
{
    if (x >= 32) return 20;
    if (y >= 32) return 235;
    if (x + y >= 13 && x + y < 16) return 200;
    return (((x >> 1) ^ (y >> 2)) & 1 ? 215 : 40);
}

static int corner_cuts(const xgl_shape_tree_t *tree)
{
    const xgl_shape_node_t *node;
    int i, corners = 0;
    for (i = 0; i < tree->count; ++i) {
        node = &tree->nodes[i];
        if (node->child[0] >= 0 && (node->flags & XGL_SHAPE_AXIS) == 2 && fabs(node->a) == 1 && fabs(node->b) == 1) ++corners;
    }
    return corners;
}

/* Those of them that run as the line x + y does. */
static int corner_cuts_falling(const xgl_shape_tree_t *tree)
{
    const xgl_shape_node_t *node;
    int i, corners = 0;
    for (i = 0; i < tree->count; ++i) {
        node = &tree->nodes[i];
        if (node->child[0] >= 0 && (node->flags & XGL_SHAPE_AXIS) == 2 && fabs(node->a) == 1 && node->b == node->a) ++corners;
    }
    return corners;
}

/* A round or chamfered shape has its corners cut off at 45 degrees, not
 * stepped; a cut that does not lie along a clear edge all its length, or
 * that cuts off no corner of one color, is not made. */
static void test_corner_cuts(void)
{
    xgl_shape_tree_t *tree;
    int i, tilted;
    XGL_ShapesClear();
    tree = XGL_TextureShapes(make(0, 64, 64, lamp));
    assert(tree);
    check_tree(tree);
    /* Boxed in by upright and level cuts, then all four corners. */
    assert(corner_cuts(tree) == 4);
    for (i = tilted = 0; i < tree->count; ++i)
        if (tree->nodes[i].child[0] >= 0 && (tree->nodes[i].flags & XGL_SHAPE_AXIS) == 2) ++tilted;
    assert(tilted == 4);
    /* The lamp, its middle and well into each side, is one bright piece; a
     * texel in each corner of its box is of the ground. */
    assert(near_value(tree->colors[3 * node_at(tree, 23, 23)], 230));
    assert(node_at(tree, 23, 12) == node_at(tree, 23, 23) && node_at(tree, 23, 35) == node_at(tree, 23, 23));
    assert(node_at(tree, 12, 23) == node_at(tree, 23, 23) && node_at(tree, 35, 23) == node_at(tree, 23, 23));
    assert(near_value(tree->colors[3 * node_at(tree, 11, 11)], 40));
    assert(near_value(tree->colors[3 * node_at(tree, 36, 11)], 40));
    assert(near_value(tree->colors[3 * node_at(tree, 11, 36)], 40));
    assert(near_value(tree->colors[3 * node_at(tree, 36, 36)], 40));
    /* A cut across the corner of a square lamp would tell bright from dark
     * better than any upright one, but only part of it lies along an edge. */
    tree = XGL_TextureShapes(make(1, 64, 64, lamp_square));
    assert(tree);
    check_tree(tree);
    assert(!corner_cuts(tree) && tree->count == 7);
    assert(near_value(tree->colors[3 * node_at(tree, 0, 0)], 230) && near_value(tree->colors[3 * node_at(tree, 11, 11)], 230));
    assert(near_value(tree->colors[3 * node_at(tree, 12, 5)], 40) && near_value(tree->colors[3 * node_at(tree, 5, 12)], 40));
    /* The vein is a clear edge all along, but what lies beyond it is grain
     * like the rest: no corner of one color, and no cut along the vein.
     * (Among the blocks of the grain itself, divided as far as it goes, a
     * corner of half a dozen texels may be cut off the other way.) */
    tree = XGL_TextureShapes(make(2, 64, 64, vein));
    assert(tree);
    check_tree(tree);
    assert(!corner_cuts_falling(tree) && corner_cuts(tree) <= 1);
    /* The blocks are more than a repeat may have pieces: it has the 96 it
     * may. */
    assert(tree->count == 2 * 96 - 1);
    /* Too faint an edge to be sure of. */
    tree = XGL_TextureShapes(make(3, 64, 64, lamp_dim));
    assert(tree);
    check_tree(tree);
    assert(!corner_cuts(tree));
    XGL_ShapesClear();
}

static float piece_area(const xgl_shape_piece_t *piece)
{
    float sum = 0;
    int i, j;
    for (i = 0; i < piece->count; ++i) {
        j = (i + 1) % piece->count;
        sum += piece->corner[i][0] * piece->corner[j][1] - piece->corner[j][0] * piece->corner[i][1];
    }
    return (float)fabs(sum) * .5f;
}

static float triangle_area(const float *a, const float *b, const float *c)
{
    return (float)fabs((b[0] - a[0]) * (c[1] - a[1]) - (c[0] - a[0]) * (b[1] - a[1])) * .5f;
}

/* How much of a piece lies past a line across one axis: above `at` when
 * `above` is set, below it otherwise. */
static float area_beyond(const xgl_shape_piece_t *piece, int axis, float at, int above)
{
    float out[2 * XGL_SHAPE_CORNERS][2], da, db, f, sum;
    const float *a, *b;
    int i, n;
    n = 0;
    for (i = 0; i < piece->count; ++i) {
        a = piece->corner[i]; b = piece->corner[(i + 1) % piece->count];
        da = above ? a[axis] - at : at - a[axis];
        db = above ? b[axis] - at : at - b[axis];
        if (da >= 0) { out[n][0] = a[0]; out[n][1] = a[1]; ++n; }
        if ((da > 0 && db < 0) || (da < 0 && db > 0)) {
            f = da / (da - db);
            out[n][0] = a[0] + f * (b[0] - a[0]); out[n][1] = a[1] + f * (b[1] - a[1]);
            ++n;
        }
    }
    sum = 0;
    for (i = 0; i < n; ++i)
        sum += out[i][0] * out[(i + 1) % n][1] - out[(i + 1) % n][0] * out[i][1];
    return (float)fabs(sum) * .5f;
}

/* Cut a face and check what every cut face must satisfy; with a picture,
 * also that each piece has the picture's color at its middle, which holds
 * when every cut is made. Returns the number of pieces, or what the cutter
 * said when there are none. */
static xgl_shape_piece_t cut_pieces[XGL_SHAPE_TRIANGLES];
static int check_cut(const xgl_shape_tree_t *tree, const xgl_shape_terms_t *terms,
                     float (*st)[2], int count, float longest, int (*picture)(int, int))
{
    const xgl_shape_piece_t *piece, *other;
    const xgl_shape_node_t *node;
    float area, face_area, low[2], high[2], dx, dy, length, along, across, fan, size, whole;
    const float *a, *b, *q;
    int pieces, p, o, i, j, k, triangles, x, y, index, made;
    pieces = XGL_ShapeCutFace(tree, terms, st, count, longest);
    if (pieces <= 0) {
        assert(!XGL_ShapePiece(0, &cut_pieces[0]));
        return pieces;
    }
    assert(pieces >= 2 && pieces <= XGL_SHAPE_TRIANGLES);
    assert(!XGL_ShapePiece(-1, &cut_pieces[0]) && !XGL_ShapePiece(pieces, &cut_pieces[0]));
    face_area = 0;
    for (i = 1; i + 1 < count; ++i) face_area += triangle_area(st[0], st[i], st[i + 1]);
    low[0] = high[0] = st[0][0]; low[1] = high[1] = st[0][1];
    for (i = 1; i < count; ++i)
        for (k = 0; k < 2; ++k) {
            if (st[i][k] < low[k]) low[k] = st[i][k];
            if (st[i][k] > high[k]) high[k] = st[i][k];
        }
    area = 0; triangles = 0;
    for (p = 0; p < pieces; ++p) {
        piece = &cut_pieces[p];
        assert(XGL_ShapePiece(p, &cut_pieces[p]));
        assert(piece->count >= 3 && piece->count <= XGL_SHAPE_CORNERS);
        assert(piece->node > 0 && piece->node < tree->count && piece->width >= 1);
        area += piece_area(piece);
        triangles += piece->center ? piece->count : piece->count - 2;
        for (i = 0; i < piece->count; ++i)
            for (k = 0; k < 2; ++k)
                assert(piece->corner[i][k] >= low[k] - .01f && piece->corner[i][k] <= high[k] + .01f);
        /* Drawn as a fan from its first corner, it has no empty triangle
         * and the fan covers it exactly. */
        if (!piece->center) {
            fan = 0;
            for (i = 1; i + 1 < piece->count; ++i) {
                assert(triangle_area(piece->corner[0], piece->corner[i], piece->corner[i + 1]) >= .001f);
                fan += triangle_area(piece->corner[0], piece->corner[i], piece->corner[i + 1]);
            }
            assert(fabs(fan - piece_area(piece)) < .01f * (1 + fan));
        }
        /* No longer than asked, for the light's sake. */
        for (k = 0; k < 2; ++k) {
            dx = piece->corner[0][k]; dy = dx;
            for (i = 1; i < piece->count; ++i) {
                if (piece->corner[i][k] < dx) dx = piece->corner[i][k];
                if (piece->corner[i][k] > dy) dy = piece->corner[i][k];
            }
            assert(dy - dx <= longest + .01f);
        }
        /* Where the repeat it lies in begins: a whole number of repeats
         * from the division's origin, and the piece within one repeat
         * from there, but for a sliver of the next too small to be a
         * piece of its own: under six square texels. Along an axis on
         * which it runs across every repeat instead, the origin itself. */
        assert(!(piece->across & ~3));
        for (k = 0; k < 2; ++k) {
            size = (float)(k ? tree->height : tree->width);
            whole = (piece->begin[k] - tree->origin[k]) / size;
            assert(whole == (float)floor(whole));
            if (piece->across & (1 << k)) { assert(piece->begin[k] == tree->origin[k]); continue; }
            assert(area_beyond(piece, k, piece->begin[k], 0) < 6.01f);
            assert(area_beyond(piece, k, piece->begin[k] + size, 1) < 6.01f);
            assert(piece->middle[k] > piece->begin[k] && piece->middle[k] < piece->begin[k] + size);
        }
        /* Counted from there, its middle is in the part of the division
         * it is said to be; and it runs across the repeats along just the
         * axes that no cut above that part is made on. (A part too thin
         * to see is not cut off, so then the cuts above tell nothing.) */
        if (!(terms->thin > 0)) {
            made = 0;
            for (index = 0; index != piece->node;) {
                node = &tree->nodes[index];
                assert(node->child[0] >= 0);
                made |= (node->flags & XGL_SHAPE_AXIS) == 2 ? 3 : 1 << (node->flags & XGL_SHAPE_AXIS);
                index = node->child[node->a * (piece->middle[0] - piece->begin[0]) +
                                    node->b * (piece->middle[1] - piece->begin[1]) >= node->d];
            }
            assert(piece->across == (~made & 3));
        }
        /* Its color is that of the texture where it lies. */
        if (picture) {
            x = (int)floor(piece->middle[0]); y = (int)floor(piece->middle[1]);
            x = ((x % tree->width) + tree->width) % tree->width;
            y = ((y % tree->height) + tree->height) % tree->height;
            assert(near_value(tree->colors[3 * piece->node], picture(x, y)));
        }
    }
    /* The pieces cover the face, no more and no less. */
    assert(fabs(area - face_area) < .001f * face_area + .5f);
    assert(triangles <= XGL_SHAPE_TRIANGLES);
    /* No corner of one piece lies part way along a side of another: where
     * it would, the other has taken it as a corner of its own. */
    for (p = 0; p < pieces; ++p) {
        piece = &cut_pieces[p];
        for (i = 0; i < piece->count; ++i) {
            a = piece->corner[i]; b = piece->corner[(i + 1) % piece->count];
            dx = b[0] - a[0]; dy = b[1] - a[1];
            length = (float)sqrt(dx * dx + dy * dy);
            if (length < .01f) continue;
            for (o = 0; o < pieces; ++o) {
                if (o == p) continue;
                other = &cut_pieces[o];
                for (j = 0; j < other->count; ++j) {
                    q = other->corner[j];
                    along = ((q[0] - a[0]) * dx + (q[1] - a[1]) * dy) / length;
                    across = ((q[0] - a[0]) * dy - (q[1] - a[1]) * dx) / length;
                    assert(!(fabs(across) < .002f && along > .01f && along < length - .01f));
                }
            }
        }
    }
    return pieces;
}

static void set_square(float (*st)[2], float s, float t, float size)
{
    st[0][0] = s; st[0][1] = t;
    st[1][0] = s + size; st[1][1] = t;
    st[2][0] = s + size; st[2][1] = t + size;
    st[3][0] = s; st[3][1] = t + size;
}

static void test_cut_faces(void)
{
    xgl_shape_tree_t *tree;
    xgl_shape_terms_t all, terms;
    float st[8][2], low, high;
    int pieces, cuts, fewer, i, j, k, wide, elsewhere;
    XGL_ShapesClear();
    tree = XGL_TextureShapes(make(0, 64, 64, panel));
    assert(tree);
    all.most = 2 * (XGL_SHAPE_PIECES - 1); all.worth = 0; all.thin = 0;
    /* Every cut of the division, and the pieces they make of one repeat:
     * the repeat that begins at the division's origin. */
    cuts = XGL_ShapeCuts(tree, &all);
    assert(cuts == (tree->count - 1) / 2);
    set_square(st, (float)tree->origin[0], (float)tree->origin[1], 64);
    assert(check_cut(tree, &all, st, 4, 128, panel) == cuts + 1);
    for (i = 0; i <= cuts; ++i)
        assert(cut_pieces[i].begin[0] == tree->origin[0] && cut_pieces[i].begin[1] == tree->origin[1]);
    /* Four repeats and a bit, set anywhere and across the texture's own
     * borders: the same shapes, each in its place, and most of them in
     * other repeats than that one. */
    set_square(st, -37, 9, 150);
    pieces = check_cut(tree, &all, st, 4, 128, panel);
    assert(pieces > 2 * (cuts + 1));
    elsewhere = 0;
    for (i = 0; i < pieces; ++i)
        elsewhere += cut_pieces[i].begin[0] != tree->origin[0] || cut_pieces[i].begin[1] != tree->origin[1];
    assert(elsewhere > pieces / 2);
    /* Along an axis on which it has not been cut, a piece runs across the
     * repeats: the strip is one piece the width of the face. Halved where
     * it is longer than asked. */
    terms = all;
    for (terms.most = 2; terms.most <= all.most && XGL_ShapeCuts(tree, &terms) < 2; terms.most += 2) {}
    set_square(st, 0, 0, 256);
    fewer = check_cut(tree, &terms, st, 4, 256, NULL);
    assert(fewer > 0 && fewer < 4 * 4 * 3);
    wide = 0;
    for (i = 0; i < fewer; ++i)
        for (k = 0; k < 2; ++k) {
            low = high = cut_pieces[i].corner[0][k];
            for (j = 1; j < cut_pieces[i].count; ++j) {
                if (cut_pieces[i].corner[j][k] < low) low = cut_pieces[i].corner[j][k];
                if (cut_pieces[i].corner[j][k] > high) high = cut_pieces[i].corner[j][k];
            }
            if (cut_pieces[i].across & (1 << k)) wide += high - low > 255;
            else assert(high - low <= 64.01f);
        }
    assert(wide > 0);
    assert(check_cut(tree, &terms, st, 4, 64, NULL) > fewer);
    /* A face with a corner along one of its sides, as maps have them, and
     * one that is no rectangle. */
    st[0][0] = 0; st[0][1] = 0; st[1][0] = 50; st[1][1] = 0; st[2][0] = 100; st[2][1] = 0;
    st[3][0] = 100; st[3][1] = 90; st[4][0] = 0; st[4][1] = 90;
    assert(check_cut(tree, &all, st, 5, 128, panel) > 2);
    st[0][0] = 10; st[0][1] = 5; st[1][0] = 120; st[1][1] = 30; st[2][0] = 70; st[2][1] = 110;
    assert(check_cut(tree, &all, st, 3, 128, panel) > 2);
    /* Terms that ask more make fewer cuts, never others. */
    terms = all;
    fewer = cuts;
    for (i = 0; i < 6; ++i) {
        terms.worth = (float)(1000 << (2 * i));
        assert(XGL_ShapeCuts(tree, &terms) <= fewer);
        fewer = XGL_ShapeCuts(tree, &terms);
    }
    assert(fewer < cuts);
    terms = all; terms.most = 0;
    assert(!XGL_ShapeCuts(tree, &terms));
    set_square(st, 0, 0, 128);
    assert(check_cut(tree, &terms, st, 4, 128, panel) == 0);
    /* A part too narrow to see is not cut off: the strip, four texels
     * across, goes when five are asked. What is left is still whole. */
    terms = all; terms.thin = 5;
    assert(XGL_ShapeCuts(tree, &terms) < cuts);
    pieces = check_cut(tree, &all, st, 4, 128, panel);
    assert(check_cut(tree, &terms, st, 4, 128, NULL) < pieces);
    /* A face that shows nothing the division cuts is left alone. */
    make(1, 64, 64, stripe);
    tree = XGL_TextureShapes(&textures[1]);
    assert(tree);
    set_square(st, (float)tree->origin[0] + 4, 3, 20);
    assert(check_cut(tree, &all, st, 4, 128, stripe) == 0);
    /* Too many pieces for one face, or no face at all. */
    tree = XGL_TextureShapes(&textures[0]);
    set_square(st, 0, 0, 4096);
    assert(check_cut(tree, &all, st, 4, 128, panel) == -1);
    set_square(st, 0, 0, 128);
    assert(XGL_ShapeCutFace(tree, &all, st, 2, 128) == -1);
    /* Slopes: pieces with tilted sides share their corners as well. (A
     * slope is followed in many pieces: a face much larger than this
     * would have too many for one mesh.) */
    tree = XGL_TextureShapes(make(2, 64, 64, slope));
    assert(tree);
    set_square(st, -20, -30, 140);
    assert(check_cut(tree, &all, st, 4, 128, NULL) > 4);
    st[0][0] = 3; st[0][1] = 7; st[1][0] = 190; st[1][1] = 40; st[2][0] = 150; st[2][1] = 170;
    st[3][0] = 20; st[3][1] = 120;
    assert(check_cut(tree, &all, st, 4, 128, NULL) > 4);
    XGL_ShapesClear();
}

/* Everything a division says. */
static void same_tree(const xgl_shape_tree_t *a, const xgl_shape_tree_t *b)
{
    int i;
    assert(a && b && a != b);
    assert(a->width == b->width && a->height == b->height && a->area == b->area && a->count == b->count);
    assert(a->origin[0] == b->origin[0] && a->origin[1] == b->origin[1]);
    assert(!memcmp(a->cuts, b->cuts, sizeof(a->cuts)));
    assert(!memcmp(a->colors, b->colors, (size_t)a->count * 3));
    assert(a->shades && b->shades);
    assert(!memcmp(a->shades, b->shades, (size_t)a->count * sizeof(*a->shades)));
    for (i = 0; i < a->count; ++i) {
        assert(a->nodes[i].a == b->nodes[i].a && a->nodes[i].b == b->nodes[i].b && a->nodes[i].d == b->nodes[i].d);
        assert(a->nodes[i].gain == b->nodes[i].gain && a->nodes[i].width == b->nodes[i].width);
        assert(a->nodes[i].child[0] == b->nodes[i].child[0] && a->nodes[i].child[1] == b->nodes[i].child[1]);
        assert(a->nodes[i].flags == b->nodes[i].flags);
    }
}

static xgl_shape_tree_t *copy_tree(const xgl_shape_tree_t *tree)
{
    xgl_shape_tree_t *copy;
    if (!tree) return NULL;
    copy = (xgl_shape_tree_t *)malloc(sizeof(*copy));
    assert(copy);
    *copy = *tree;
    copy->nodes = (xgl_shape_node_t *)malloc((size_t)tree->count * sizeof(*copy->nodes));
    copy->colors = (byte *)malloc((size_t)tree->count * 3);
    copy->shades = (xgl_shape_shade_t *)malloc((size_t)tree->count * sizeof(*copy->shades));
    assert(copy->nodes && copy->colors && copy->shades && tree->shades);
    memcpy(copy->nodes, tree->nodes, (size_t)tree->count * sizeof(*copy->nodes));
    memcpy(copy->colors, tree->colors, (size_t)tree->count * 3);
    memcpy(copy->shades, tree->shades, (size_t)tree->count * sizeof(*copy->shades));
    return copy;
}

static void free_tree(xgl_shape_tree_t *tree)
{
    if (!tree) return;
    free(tree->nodes); free(tree->colors); free(tree->shades); free(tree);
}

/* The examination is compiled twice, so that two threads can each examine
 * a texture at once. The pictures both copies are tried on. */
static const struct { int (*picture)(int, int); int width, height; } both_pictures[] = {
    {flat, 64, 64}, {noise, 64, 64}, {ramp, 64, 64}, {panel, 64, 64}, {panel_lit, 64, 64},
    {panel_faint, 64, 64}, {panel_block, 64, 64}, {stripe, 64, 64}, {slope, 64, 64},
    {panel_ramp, 64, 64}, {slabs, 64, 64}, {slabs_blotched, 64, 64}, {stripes_checked, 64, 64},
    {plates_checked, 64, 64}, {sign, 32, 32}, {sign_doubled, 64, 64}, {swell, 32, 32},
    {lamps, 32, 32}, {strip_light, 16, 16}, {bars, 64, 64}, {dots, 64, 64}, {halves, 64, 64},
    {lamp, 64, 64}, {lamp_square, 64, 64}, {vein, 64, 64}, {panel, 128, 32}, {lamp, 48, 96}
};
#define BOTH_PICTURES ((int)(sizeof(both_pictures) / sizeof(both_pictures[0])))
static byte both_texels[BOTH_PICTURES][128 * 128];
static xgl_shape_tree_t *both_wanted[BOTH_PICTURES], *both_made[2][BOTH_PICTURES];

/* One thread's share: every picture, with one copy of the examination. */
static void *examine_all(void *argument)
{
    int second = argument != NULL, i, index;
    for (i = 0; i < BOTH_PICTURES; ++i) {
        /* The two go through them in opposite orders. */
        index = second ? BOTH_PICTURES - 1 - i : i;
        both_made[second][index] = second ?
            XGL_ShapeMakeTreeSecond(both_texels[index], both_pictures[index].width, both_pictures[index].height) :
            XGL_ShapeMakeTree(both_texels[index], both_pictures[index].width, both_pictures[index].height);
    }
    return NULL;
}

static void test_two_examinations(void)
{
    static const float judged[3] = {0, .6f, .85f};
    xgl_shape_tree_t *first, *second;
    pthread_t thread;
    int i, x, y, round, with_shapes, most, worker = 1;
    for (i = 0; i < BOTH_PICTURES; ++i)
        for (y = 0; y < both_pictures[i].height; ++y)
            for (x = 0; x < both_pictures[i].width; ++x)
                both_texels[i][y * both_pictures[i].width + x] = (byte)both_pictures[i].picture(x, y);
    for (round = 0; round < 3; ++round) {
        /* Both read the one setting for grain. */
        XGL_ShapesJudge(judged[round]);
        with_shapes = most = 0;
        for (i = 0; i < BOTH_PICTURES; ++i) {
            /* The same division from either, one after the other. */
            first = XGL_ShapeMakeTree(both_texels[i], both_pictures[i].width, both_pictures[i].height);
            second = XGL_ShapeMakeTreeSecond(both_texels[i], both_pictures[i].width, both_pictures[i].height);
            assert(!first == !second);
            if (first) {
                same_tree(first, second);
                check_tree(first);
                ++with_shapes;
                if (first->count > most) most = first->count;
            }
            free_tree(second);
            both_wanted[i] = first;
        }
        /* Pictures with shapes and without, with grain and without, small
         * ones, and one with as many pieces as a repeat may have. */
        assert(with_shapes >= 14 + 2 * round && with_shapes < BOTH_PICTURES && most == 2 * XGL_SHAPE_PIECES - 1);
        /* And the same again from each while the other is at work on
         * another picture: neither has anything of the other's. */
        assert(!pthread_create(&thread, NULL, examine_all, &worker));
        examine_all(NULL);
        assert(!pthread_join(thread, NULL));
        for (i = 0; i < BOTH_PICTURES; ++i) {
            assert(!both_wanted[i] == !both_made[0][i] && !both_wanted[i] == !both_made[1][i]);
            if (both_wanted[i]) {
                same_tree(both_wanted[i], both_made[0][i]);
                same_tree(both_wanted[i], both_made[1][i]);
            }
            free_tree(both_made[0][i]); free_tree(both_made[1][i]); free_tree(both_wanted[i]);
            both_made[0][i] = both_made[1][i] = both_wanted[i] = NULL;
        }
    }
    XGL_ShapesJudge(0);
}

/* A map's textures are examined together as it loads, and shared out with
 * the worker where there is one. However they are shared, what comes of it
 * is what examining them one after another gives. */
static void test_examined_together(void)
{
    static int (*const pictures[IMAGES])(int, int) =
        {flat, panel, panel_lit, lamp, vein, noise, sign, stripes_checked};
    xgl_shape_tree_t *wanted[IMAGES], *tree;
    texture_t *list[IMAGES];
    int i, mode, examined, shaped, wanted_examined, wanted_shaped, calls;
    XGL_ShapesClear();
    XGL_ShapesJudge(.6f);
    for (i = 0; i < IMAGES; ++i) list[i] = make(i, i == 6 ? 32 : 64, i == 6 ? 32 : 64, pictures[i]);
    /* The first three are the frames of one animation. */
    list[0]->anim_total = list[1]->anim_total = list[2]->anim_total = 3;
    list[0]->anim_next = list[1]; list[1]->anim_next = list[2]; list[2]->anim_next = list[0];
    /* One after another, as they are asked for. */
    for (i = 0; i < IMAGES; ++i) wanted[i] = copy_tree(XGL_TextureShapes(list[i]));
    XGL_ShapesCount(&wanted_examined, &wanted_shaped);
    assert(wanted_examined == IMAGES && wanted_shaped == 6);
    assert(wanted[0] && wanted[3] && wanted[4] && !wanted[5] && wanted[6] && wanted[7]);
    for (mode = 0; mode < 4; ++mode) {
        XGL_ShapesClear();
        share_mode = mode; share_calls = share_seconds = 0;
        calls = texel_calls;
        /* Put down in any order, some twice, and what is no texture; the
         * frames of the animation come with the one of them that is. */
        XGL_ShapesSchedule(NULL);
        for (i = IMAGES - 1; i >= 3; --i) XGL_ShapesSchedule(list[i]);
        XGL_ShapesSchedule(list[4]);
        XGL_ShapesSchedule(list[1]);
        XGL_ShapesSchedule(list[1]);
        /* Nothing is examined until all are. */
        XGL_ShapesCount(&examined, &shaped);
        assert(examined == IMAGES && !shaped && !share_calls && texel_calls == calls + IMAGES);
        XGL_ShapesExamineScheduled();
        assert(share_calls == IMAGES);
        assert(share_seconds == (mode == 2 ? IMAGES : mode ? IMAGES / 2 : 0));
        XGL_ShapesCount(&examined, &shaped);
        assert(examined == wanted_examined && shaped == wanted_shaped);
        /* Asked for now, each is there, the same, and nothing is examined. */
        calls = texel_calls;
        for (i = 0; i < IMAGES; ++i) {
            tree = XGL_TextureShapes(list[i]);
            assert(!tree == !wanted[i]);
            if (tree) same_tree(tree, wanted[i]);
        }
        assert(XGL_TextureShapes(list[1]) == XGL_TextureShapes(list[0]) &&
               XGL_TextureShapes(list[2]) == XGL_TextureShapes(list[0]));
        assert(texel_calls == calls && share_calls == IMAGES);
        /* Put down again, they are known; and there is nothing to share. */
        for (i = 0; i < IMAGES; ++i) XGL_ShapesSchedule(list[i]);
        XGL_ShapesExamineScheduled();
        XGL_ShapesExamineScheduled();
        assert(texel_calls == calls && share_calls == IMAGES);
        /* One loaded again is examined again, and that one only. */
        make(3, 64, 64, lamp_square);
        XGL_ShapesSchedule(list[3]);
        XGL_ShapesSchedule(list[4]);
        XGL_ShapesExamineScheduled();
        assert(share_calls == IMAGES + 1 && texel_calls == calls + 1);
        tree = XGL_TextureShapes(list[3]);
        assert(tree && tree->count == 7 && XGL_TextureShapes(list[4]));
        make(3, 64, 64, lamp);
    }
    /* What was put down is forgotten with everything else. */
    XGL_ShapesClear();
    share_calls = 0;
    XGL_ShapesSchedule(list[3]);
    XGL_ShapesSchedule(list[4]);
    XGL_ShapesClear();
    XGL_ShapesExamineScheduled();
    assert(!share_calls);
    XGL_ShapesCount(&examined, &shaped);
    assert(!examined && !shaped);
    tree = XGL_TextureShapes(list[4]);
    assert(tree);
    same_tree(tree, wanted[4]);
    share_mode = 0;
    for (i = 0; i < IMAGES; ++i) free_tree(wanted[i]);
    XGL_ShapesJudge(0);
    XGL_ShapesClear();
}

int main(void)
{
    int i;
    main_thread = pthread_self();
    for (i = 0; i < 256; ++i)
        xgl_palette[i * 3] = xgl_palette[i * 3 + 1] = xgl_palette[i * 3 + 2] = (byte)i;
    test_what_has_shapes();
    test_bands_origin_and_slopes();
    test_animated_frames();
    test_shades();
    test_grain();
    test_small_textures();
    test_steps_keep_matched_pieces();
    test_matched_parts();
    test_corner_cuts();
    test_cut_faces();
    test_two_examinations();
    test_examined_together();
    puts("XGL texture shape contracts passed");
    return 0;
}
