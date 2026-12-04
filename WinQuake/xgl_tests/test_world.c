/* Host renderer contracts; these tests do not simulate XGL or GPU timing. */
#include <assert.h>
#include <float.h>
#include <stdarg.h>
#include <stdlib.h>
/* The renderer's memory: how many blocks it holds, and a failure to order. */
static int fail_alloc_after = -1, live_blocks;
static void *test_malloc(size_t bytes)
{
    void *block;
    if (fail_alloc_after == 0) return NULL;
    if (fail_alloc_after > 0) --fail_alloc_after;
    block = malloc(bytes);
    if (block) ++live_blocks;
    return block;
}
static void *test_calloc(size_t count, size_t bytes)
{
    void *block = calloc(count, bytes);
    if (block) ++live_blocks;
    return block;
}
static void test_free(void *block)
{
    if (block) --live_blocks;
    free(block);
}
/* Count frustum tests without changing their result. The macro also
 * renames mathlib.h's prototype, which then declares the wrapper. */
static int box_tests, angle_calls;
#define malloc test_malloc
#define calloc test_calloc
#define free test_free
#define BoxOnPlaneSide test_box_side
#define AngleVectors test_angle_vectors
#include "../xgl_world.c"
#undef AngleVectors
#undef BoxOnPlaneSide
#undef malloc
#undef calloc
#undef free
int BoxOnPlaneSide(vec3_t emins, vec3_t emaxs, struct mplane_s *plane);
int test_box_side(vec3_t emins, vec3_t emaxs, struct mplane_s *plane)
{
    ++box_tests;
    return BoxOnPlaneSide(emins, emaxs, plane);
}
void AngleVectors(vec3_t angles, vec3_t forward, vec3_t right, vec3_t up);
void test_angle_vectors(vec3_t angles, vec3_t forward, vec3_t right, vec3_t up)
{
    ++angle_calls;
    AngleVectors(angles, forward, right, up);
}

client_state_t cl;
lightstyle_t cl_lightstyle[MAX_LIGHTSTYLES];
entity_t r_worldentity, *currententity;
vec3_t r_origin, vpn;
mleaf_t *r_viewleaf;
int r_framecount, r_visframecount, c_brush_polys;
cvar_t r_fullbright, r_wateralpha, r_novis, r_drawentities;
entity_t *cl_visedicts[MAX_VISEDICTS];
int cl_numvisedicts;
mplane_t frustum[4];
double realtime;
byte xgl_palette[768];

static model_t test_model;
static msurface_t test_surface;
static mplane_t test_plane;
static mtexinfo_t test_texinfo;
static texture_t test_texture;
static mvertex_t test_vertices[4];
static medge_t test_edges[4];
static int test_surfedges[4];
static mnode_t test_node;
static mleaf_t test_leaves[3];
static msurface_t *test_marks[1];
static byte test_samples[81];
static efrag_t test_efrag;
static byte test_vis;
static int pvs_calls, sample_calls, efrag_calls, reject_box;
static int smp_active, alias_prepasses, gamma_copies;
static xgl_point_light_t test_lights[XGL_MAX_POINT_LIGHTS];
static int test_light_count, used_lights, use_calls;
static float test_ambient;
/* Everything submitted, as records with normals. One that was submitted
 * without a normal has a zero normal here and is flagged in captured_plain.
 * A caller fills reserved records only after the mock has returned, so
 * those without normals are copied in when the capture is next looked at. */
static xgl_native_vertex_t captured_store[4096];
static xgl_color_vertex_t reserved_plain[12];
static byte captured_plain[4096];
static int pending_first, pending_count;
static xgl_native_vertex_t *settle_captured(void);
#define captured (settle_captured())
static const void *queued[4096];
static size_t queued_size[4096];
static xgl_native_vertex_t queued_copy[4096];
static int queued_count, flush_calls, palette_calls, failed_sample;
static int captured_count, captured_lit, captured_zwrite;
static int captured_calls, varying_material, prepare_calls, filter_calls;
/* 1: a dark disc in the middle of every texture repeat. 2: a dark left half.
 * 3: sixteen-texel blocks of unrelated shades. 4: one small dark square,
 * away from every corner, edge middle and center of the test face. */
static int pattern_material, box_calls;
static unsigned int color_revision, texture_revision;
static float gamma_scale;
static float captured_opacity;
static unsigned long profile_counts[XGL_PROFILE_COUNTER_COUNT];
static int profile_sections[XGL_PROFILE_SECTION_COUNT];
/* The texels the shape analysis is given for each texture, as palette
 * indices, with their size; none unless a test supplies them. */
static const byte *shape_texels[2];
static int shape_width, shape_height, texel_calls;
static double test_clock;

double XGL_ProfileDetailNow(void) { return 1; }
void XGL_ProfileAdd(xgl_profile_section_t section, double start)
{
    assert(section >= XGL_PROFILE_WORLD_VISIBILITY && section < XGL_PROFILE_SECTION_COUNT);
    assert(start == 1);
    ++profile_sections[section];
}
void XGL_ProfileCount(xgl_profile_counter_t counter, unsigned long count)
{
    assert((unsigned int)counter < XGL_PROFILE_COUNTER_COUNT);
    profile_counts[counter] += count;
}

static char printed[1024];
void Con_Printf(char *format, ...)
{
    va_list arguments;
    size_t used = strlen(printed);
    va_start(arguments, format);
    vsnprintf(printed + used, sizeof(printed) - used, format, arguments);
    va_end(arguments);
}
double Sys_FloatTime(void) { return test_clock += .5; }
const byte *XGL_TextureTexels(int id, int *width, int *height)
{
    assert(id == 1 || id == 2);
    ++texel_calls;
    if (!shape_texels[id - 1]) return NULL;
    *width = shape_width; *height = shape_height;
    return shape_texels[id - 1];
}
int XGL_SMPActive(void) { return smp_active; }
/* The worker has a processor to itself unless the test gives the machine
 * only the one. */
static int smp_single;
int XGL_SMPParallel(void) { return smp_active && !smp_single; }

/* The lock on the builder's scratch. Whoever takes it may find anything in
 * the scratch, and whoever gives it up must expect it written over at once
 * by the other thread: which is played here by the lock itself. */
static int scratch_held, scratch_locks;
void XGL_SMPLock(void)
{
    assert(!scratch_held);
    scratch_held = 1;
    ++scratch_locks;
    memset(&xgl_build, 0xa5, sizeof(xgl_build));
}
void XGL_SMPUnlock(void)
{
    assert(scratch_held);
    scratch_held = 0;
    memset(&xgl_build, 0xa5, sizeof(xgl_build));
}

/* The worker's background jobs, here: what is submitted waits until the
 * test has the worker run it, on this same thread, and what has run waits
 * to be collected, as with the real worker. */
#define BACKGROUND_JOBS 40
static struct {
    void (*function)(void *);
    void *argument;
} background_waiting[BACKGROUND_JOBS];
static void *background_finished[BACKGROUND_JOBS];
static int background_waiting_count, background_finished_count, background_refuse, background_stops;
static int texture_prepares, texture_prepared;
/* So many of the jobs the worker runs while a frame's walls are drawn:
 * after they were ranked and asked for, and before the last are drawn.
 * midframe_nothing: and it finds nothing to build in the first of them. */
static int midframe_jobs, midframe_nothing;

int XGL_SMPBackgroundSubmit(void (*function)(void *), void *argument)
{
    assert(function && argument);
    if (!smp_active || background_refuse ||
        background_waiting_count + background_finished_count == BACKGROUND_JOBS) return 0;
    background_waiting[background_waiting_count].function = function;
    background_waiting[background_waiting_count++].argument = argument;
    return 1;
}

/* The worker runs so many of the jobs it has, oldest first. Returns how
 * many it ran. */
static int run_background(int most)
{
    int ran, i, locks;
    for (ran = 0; ran < most && background_waiting_count; ++ran) {
        /* A job has the scratch once, for its building, and has let go of
         * it when it is done. */
        locks = scratch_locks;
        assert(!scratch_held);
        background_waiting[0].function(background_waiting[0].argument);
        assert(!scratch_held && scratch_locks == locks + 1);
        background_finished[background_finished_count++] = background_waiting[0].argument;
        --background_waiting_count;
        for (i = 0; i < background_waiting_count; ++i) background_waiting[i] = background_waiting[i + 1];
    }
    return ran;
}

void *XGL_SMPBackgroundFinished(void)
{
    void *argument;
    int i;
    if (!background_finished_count) return NULL;
    argument = background_finished[0];
    --background_finished_count;
    for (i = 0; i < background_finished_count; ++i) background_finished[i] = background_finished[i + 1];
    return argument;
}

void XGL_SMPBackgroundStop(void)
{
    /* It waits for the job in progress, which may be waiting for the
     * scratch: never to be called by whoever holds that. */
    assert(!scratch_held);
    ++background_stops;
    background_waiting_count = background_finished_count = 0;
}

void XGL_TexturePrepare(int id)
{
    assert(id == 1 || id == 2);
    ++texture_prepares;
    texture_prepared = id;
}
/* Shared work is all done here, in turn, as the main thread's or, in the
 * test of that, as the worker's. */
static int share_seconds, share_calls;
void XGL_SMPShare(void (*function)(void *context, int index, int second), void *context, int count)
{
    int i;
    for (i = 0; i < count; ++i) {
        ++share_calls;
        function(context, i, share_seconds);
    }
}
static int efrag_before;
void XGL_AliasPrepareFrame(void)
{
    assert(efrag_calls == efrag_before + 1); /* All visible entities are known. */
    assert(!captured_calls);  /* World surface drawing can overlap the worker. */
    ++alias_prepasses;
}
void XGL_AudioUpdate(void) {}
unsigned int XGL_TextureRevision(int id) { assert(id == 1 || id == 2); return texture_revision; }
static int texture_sweeps;
void XGL_TextureSweepMap(void) { ++texture_sweeps; }
unsigned int XGL_ColorRevision(void) { return color_revision; }
int XGL_PointLights(const xgl_point_light_t **lights)
{
    if (lights) *lights = test_lights;
    return test_light_count;
}
void XGL_UsePointLights(int mask)
{
    used_lights = mask; ++use_calls;
    /* The walls have been ranked, and none drawn yet. */
    if (midframe_jobs) {
        if (midframe_nothing && background_waiting_count)
            ((xgl_build_job_t *)background_waiting[0].argument)->request.plan_count = 0;
        run_background(midframe_jobs);
    }
}
float XGL_AmbientLight(void) { return test_ambient; }
/* The backend's 256-entry gamma output table. World colors index it with an
 * integer level; the volatile store keeps fast math from reassociating. */
void XGL_CopyGammaOutput(float output[256])
{
    volatile float level;
    int i;
    ++gamma_copies;
    for (i = 0; i < 256; ++i) {
        level = (float)i / 255.0f;
        output[i] = level * gamma_scale;
    }
}
void XGL_PrepareColor(float rgb[3])
{
    int i;
    ++prepare_calls;
    for (i = 0; i < 3; ++i) rgb[i] *= gamma_scale;
}
void XGL_PreparePaletteColor(int index, float rgb[3])
{
    int i;
    assert(index >= 0 && index <= 255);
    ++palette_calls;
    for (i = 0; i < 3; ++i) rgb[i] = xgl_palette[index * 3 + i] / 255.0f * gamma_scale;
}
void XGL_Flush(void)
{
    int i;
    ++flush_calls;
    for (i = 0; i < queued_count; ++i)
        assert(!memcmp(queued[i], &queued_copy[i], queued_size[i]));
    queued_count = 0;
}
void Sys_Error(char *format, ...)
{
    va_list args;
    va_start(args, format); vfprintf(stderr, format, args); va_end(args);
    abort();
}
void Host_Error(char *format, ...)
{
    va_list args;
    va_start(args, format); vfprintf(stderr, format, args); va_end(args);
    abort();
}
qboolean R_CullBox(vec3_t mins, vec3_t maxs)
{
    (void)mins; (void)maxs;
    return reject_box;
}
byte *Mod_LeafPVS(mleaf_t *leaf, model_t *model)
{
    (void)leaf; (void)model;
    ++pvs_calls;
    return &test_vis;
}
void R_StoreEfrags(efrag_t **efrags)
{
    assert(*efrags == &test_efrag);
    ++efrag_calls;
}
qboolean XGL_SampleTextureIndex(int texture, float s, float t, int *index)
{
    assert(texture == 1 || texture == 2);
    ++sample_calls;
    if (failed_sample) return false;
    s -= (float)floor(s); t -= (float)floor(t);
    *index = ((int)(s * 255) + (int)(t * 127)) & 255;
    return true;
}
qboolean XGL_SampleTexture(int texture, float s, float t, float rgb[3], const byte *translation)
{
    int i, index;
    assert(texture == 1 || texture == 2);
    assert(translation == NULL);
    if (varying_material) {
        if (!XGL_SampleTextureIndex(texture, s, t, &index)) return false;
        for (i = 0; i < 3; ++i) rgb[i] = xgl_palette[index * 3 + i] / 255.0f;
    } else {
        ++sample_calls;
        rgb[0] = .8f; rgb[1] = .4f; rgb[2] = .2f;
    }
    return true;
}

/* The water tones still use the interpolating sampler. */
qboolean XGL_SampleTextureFiltered(int texture, float s, float t, float fs, float ft,
                                  float rgb[3], const byte *translation)
{
    assert(fs >= 0 && ft >= 0);
    ++filter_calls;
    return XGL_SampleTexture(texture, s, t, rgb, translation);
}

/* xgl_flatwall asks for the mean color of the whole texture. */
static int average_calls;
qboolean XGL_TextureAverage(int texture, byte rgb[3])
{
    assert(texture > 0 && rgb);
    ++average_calls;
    rgb[0] = 60; rgb[1] = 120; rgb[2] = 180;
    return true;
}

/* Wall meshes use the box sampler, in texels of the 128-texel test texture. */
qboolean XGL_SampleTextureBox(int texture, float s, float t, float footprint, byte rgb[3])
{
    float color[3], x, y, value;
    int i;
    assert(footprint >= 0);
    ++box_calls;
    if (!pattern_material) {
        if (!XGL_SampleTexture(texture, s / 128, t / 128, color, NULL)) return false;
        for (i = 0; i < 3; ++i) rgb[i] = (byte)(color[i] * 255 + .5f);
        return true;
    }
    ++sample_calls;
    x = s / 128 - (float)floor(s / 128) - .5f; y = t / 128 - (float)floor(t / 128) - .5f;
    if (pattern_material == 1) value = x * x + y * y < .1f ? .2f : .8f;
    else if (pattern_material == 2) value = x < 0 ? .2f : .8f;
    else if (pattern_material == 4)
        value = x >= -.375f && x < -.25f && y >= -.375f && y < -.25f ? .2f : .8f;
    else {
        i = ((int)floor(s / 16) * 73856093) ^ ((int)floor(t / 16) * 19349663);
        value = (float)((i >> 3) & 255) / 255;
    }
    rgb[0] = rgb[1] = rgb[2] = (byte)(value * 255 + .5f);
    return true;
}

static xgl_native_vertex_t *settle_captured(void)
{
    xgl_native_vertex_t *out;
    int i;
    for (i = 0; i < pending_count; ++i) {
        out = &captured_store[pending_first + i];
        memset(out, 0, sizeof(*out));
        VectorCopy(reserved_plain[i].position, out->position);
        VectorCopy(reserved_plain[i].color.rgb, out->color.rgb);
    }
    pending_count = 0;
    return captured_store;
}

/* How many of the captured vertices were submitted without a normal. */
static int plain_count(void)
{
    int i, count;
    for (i = count = 0; i < captured_count; ++i) count += captured_plain[i];
    return count;
}

void XGL_DrawNativeTriangles(const xgl_native_vertex_t *vertices, int count,
                             int lit, float opacity, int zwrite)
{
    xgl_native_vertex_t *out;
    int i;
    out = settle_captured();
    assert(count > 0 && count % 3 == 0 && captured_count + count <= 4096);
    assert(queued_count + count <= 4096);
    for (i = 0; i < count; ++i) {
        assert(fabs(DotProduct(vertices[i].normal, vertices[i].normal) - 1) < .0001);
        captured_plain[captured_count] = 0;
        out[captured_count++] = vertices[i];
        queued[queued_count] = vertices + i;
        queued_size[queued_count] = sizeof(vertices[i]);
        memcpy(&queued_copy[queued_count++], vertices + i, sizeof(vertices[i]));
    }
    captured_lit = lit; captured_opacity = opacity; captured_zwrite = zwrite;
    ++captured_calls;
}

void XGL_DrawColorTriangles(const xgl_color_vertex_t *vertices, int count,
                            float opacity, int zwrite)
{
    xgl_native_vertex_t *out;
    int i;
    out = settle_captured();
    assert(count > 0 && count % 3 == 0 && captured_count + count <= 4096);
    assert(queued_count + count <= 4096);
    for (i = 0; i < count; ++i) {
        memset(&out[captured_count], 0, sizeof(out[0]));
        VectorCopy(vertices[i].position, out[captured_count].position);
        VectorCopy(vertices[i].color.rgb, out[captured_count].color.rgb);
        captured_plain[captured_count++] = 1;
        queued[queued_count] = vertices + i;
        queued_size[queued_count] = sizeof(vertices[i]);
        memcpy(&queued_copy[queued_count++], vertices + i, sizeof(vertices[i]));
    }
    captured_lit = 0; captured_opacity = opacity; captured_zwrite = zwrite;
    ++captured_calls;
}

xgl_native_vertex_t *XGL_ReserveTriangles(int *count, int lit, float opacity, int zwrite)
{
    xgl_native_vertex_t *vertices;
    vertices = settle_captured() + captured_count;
    assert(*count > 0 && *count % 3 == 0);
    if (*count > 12) *count = 12; /* Exercise callers handling partial space. */
    assert(captured_count + *count <= 4096);
    memset(captured_plain + captured_count, 0, (size_t)*count);
    captured_count += *count;
    captured_lit = lit; captured_opacity = opacity; captured_zwrite = zwrite;
    ++captured_calls;
    return vertices;
}

xgl_color_vertex_t *XGL_ReserveColorTriangles(int *count, float opacity, int zwrite)
{
    settle_captured();
    assert(*count > 0 && *count % 3 == 0);
    if (*count > 12) *count = 12;
    assert(captured_count + *count <= 4096);
    memset(captured_plain + captured_count, 1, (size_t)*count);
    pending_first = captured_count; pending_count = *count;
    captured_count += *count;
    captured_lit = 0; captured_opacity = opacity; captured_zwrite = zwrite;
    ++captured_calls;
    return reserved_plain;
}

/* Four planes that either contain every box or exclude every box. */
static void set_frustum(int reject)
{
    int i;
    memset(frustum, 0, sizeof(frustum));
    for (i = 0; i < 4; ++i) {
        frustum[i].normal[0] = 1;
        frustum[i].dist = reject ? 1000000.0f : -1000000.0f;
        frustum[i].type = PLANE_ANYZ;
    }
}

/* The four planes of a real view, 90 degrees wide and high, as the
 * renderer makes them: from r_origin along `forward`. */
static int view_planes;
static void set_view(float fx, float fy, float fz, float rx, float ry, float rz,
                     float ux, float uy, float uz)
{
    float forward[3], right[3], up[3];
    int i, j;
    forward[0] = fx; forward[1] = fy; forward[2] = fz;
    right[0] = rx; right[1] = ry; right[2] = rz;
    up[0] = ux; up[1] = uy; up[2] = uz;
    VectorCopy(forward, vpn);
    memset(frustum, 0, sizeof(frustum));
    for (j = 0; j < 3; ++j) {
        frustum[0].normal[j] = (forward[j] + right[j]) * .70710678f;
        frustum[1].normal[j] = (forward[j] - right[j]) * .70710678f;
        frustum[2].normal[j] = (forward[j] + up[j]) * .70710678f;
        frustum[3].normal[j] = (forward[j] - up[j]) * .70710678f;
    }
    for (i = 0; i < 4; ++i) {
        frustum[i].type = PLANE_ANYZ;
        frustum[i].dist = DotProduct(r_origin, frustum[i].normal);
        for (j = 0; j < 3; ++j)
            if (frustum[i].normal[j] < 0) frustum[i].signbits |= 1 << j;
    }
    view_planes = 1;
}

static void begin_frame(void)
{
    XGL_Flush(); /* The preceding frame has completed. */
    efrag_before = efrag_calls;
    ++r_framecount;
    captured_count = captured_calls = 0;
    memset(profile_counts, 0, sizeof(profile_counts));
    memset(profile_sections, 0, sizeof(profile_sections));
    if (!view_planes) set_frustum(reject_box);
    XGL_DrawWorld();
    XGL_DrawWorldUnlit();
    XGL_DrawWorldSpecial(); /* Sky and water follow the walls in a frame. */
}

static float captured_area(void)
{
    int i;
    float area;
    vec3_t a, b, cross;
    area = 0;
    for (i = 0; i < captured_count; i += 3) {
        VectorSubtract(captured[i+1].position, captured[i].position, a);
        VectorSubtract(captured[i+2].position, captured[i].position, b);
        CrossProduct(a, b, cross);
        area += Length(cross) * .5f;
    }
    return area;
}

static void setup_world(void)
{
    int i;
    XGL_WorldShutdown();
    fail_alloc_after = -1;
    memset(&test_model, 0, sizeof(test_model));
    memset(&test_surface, 0, sizeof(test_surface));
    memset(&test_texinfo, 0, sizeof(test_texinfo));
    memset(&test_texture, 0, sizeof(test_texture));
    memset(test_vertices, 0, sizeof(test_vertices));
    memset(test_edges, 0, sizeof(test_edges));
    memset(&test_plane, 0, sizeof(test_plane));
    memset(&test_node, 0, sizeof(test_node));
    memset(test_leaves, 0, sizeof(test_leaves));
    memset(&r_worldentity, 0, sizeof(r_worldentity));
    memset(&cl, 0, sizeof(cl));
    test_vertices[1].position[0] = 128;
    test_vertices[2].position[0] = test_vertices[2].position[1] = 128;
    test_vertices[3].position[1] = 128;
    for (i = 0; i < 4; ++i) {
        test_edges[i].v[0] = i; test_edges[i].v[1] = (i + 1) % 4;
        test_surfedges[i] = i;
    }
    test_plane.normal[2] = 1;
    test_plane.type = PLANE_Z;
    test_texinfo.vecs[0][0] = test_texinfo.vecs[1][1] = 1;
    test_texture.width = test_texture.height = 128;
    test_texture.gl_texturenum = 1;
    test_texinfo.texture = &test_texture;
    test_surface.plane = &test_plane;
    test_surface.texinfo = &test_texinfo;
    test_surface.numedges = 4;
    test_surface.extents[0] = test_surface.extents[1] = 128;
    memset(test_samples, 64, sizeof(test_samples));
    test_surface.samples = test_samples;
    memset(test_surface.styles, 255, sizeof(test_surface.styles));
    test_surface.styles[0] = 0;
    test_node.plane = &test_plane;
    test_node.numsurfaces = 1;
    test_node.children[0] = (mnode_t *)&test_leaves[1];
    test_node.children[1] = (mnode_t *)&test_leaves[2];
    test_leaves[0].contents = CONTENTS_SOLID;
    for (i = 1; i < 3; ++i) {
        test_leaves[i].contents = CONTENTS_EMPTY;
        test_leaves[i].parent = &test_node;
    }
    test_marks[0] = &test_surface;
    test_leaves[1].firstmarksurface = test_marks;
    test_leaves[1].nummarksurfaces = 1;
    test_leaves[1].efrags = &test_efrag;
    test_model.numleafs = 2;
    test_model.leafs = test_leaves;
    test_model.nodes = &test_node;
    test_model.surfaces = &test_surface;
    test_model.numsurfaces = test_model.nummodelsurfaces = 1;
    test_model.vertexes = test_vertices;
    test_model.edges = test_edges;
    test_model.surfedges = test_surfedges;
    test_model.lightdata = test_samples;
    cl.worldmodel = r_worldentity.model = &test_model;
    r_origin[0] = r_origin[1] = 64; r_origin[2] = 32;
    vpn[0] = 1; vpn[1] = vpn[2] = 0;
    r_viewleaf = &test_leaves[1];
    r_fullbright.value = r_novis.value = 0;
    r_wateralpha.value = 1;
    xgl_subdivide.value = 32;
    xgl_detailtris.value = 4096;
    xgl_detaildistance.value = 768;
    xgl_detailerror.value = 16;
    xgl_detailface.value = 192;
    xgl_detailedge.value = 16;
    /* Most contracts give every face the same limit; sharing by apparent
     * size has a test of its own. */
    xgl_detaildensity.value = 0;
    /* Walls are cut along texture shapes only in the tests of that. */
    xgl_shapes.value = 0;
    /* Walls cut along shapes as they were before these five settings,
     * but in the tests of them. */
    xgl_shapeworth.value = 1; xgl_shapedensity.value = 1; xgl_shapereach.value = 1;
    xgl_shapeshade.value = 0; xgl_shapegrain.value = 0;
    xgl_flatwall.value = 0; average_calls = 0;
    shape_texels[0] = shape_texels[1] = NULL; texel_calls = 0; printed[0] = 0;
    share_seconds = share_calls = 0;
    assert(!background_waiting_count && !background_finished_count && !scratch_held);
    smp_active = background_refuse = background_stops = texture_prepares = 0;
    smp_single = midframe_jobs = midframe_nothing = scratch_locks = 0;
    pattern_material = box_calls = 0;
    /* Most contracts exercise on-demand building without a per-frame limit;
     * map-load building and the limit have tests of their own. */
    xgl_world_prebuild = 0;
    xgl_detailbuild.value = 0;
    /* One dynamic light above the test face, well within its range. */
    memset(test_lights, 0, sizeof(test_lights));
    test_lights[0].origin[0] = test_lights[0].origin[1] = 64;
    test_lights[0].origin[2] = 32;
    test_lights[0].radius = 100; test_lights[0].range = 200;
    test_light_count = 1; test_ambient = 1;
    used_lights = use_calls = 0;
    cl_numvisedicts = 0; r_drawentities.value = 1;
    xgl_gamma_revision = 0;
    for (i = 0; i < 256; ++i) d_lightstylevalue[i] = 256;
    pvs_calls = sample_calls = efrag_calls = reject_box = captured_count = 0;
    captured_calls = varying_material = prepare_calls = filter_calls = 0;
    gamma_copies = box_tests = angle_calls = 0;
    color_revision = texture_revision = 1; gamma_scale = 1;
    palette_calls = failed_sample = flush_calls = 0;
    for (i = 0; i < 256; ++i)
        xgl_palette[i * 3] = xgl_palette[i * 3 + 1] = xgl_palette[i * 3 + 2] = (byte)i;
    realtime = 0;
    test_vis = 1;
    view_planes = 0;
    XGL_WorldNewMap();
}

/* A sky texture whose layers are each one palette index; 0 is a clear cloud
 * layer. Texels can then be changed to make patterns. */
static texture_t *make_sky(int front, int back)
{
    texture_t *sky;
    byte *pixels;
    int x, y;
    sky = (texture_t *)calloc(1, sizeof(texture_t) + 256 * 128);
    assert(sky != NULL);
    sky->width = 256; sky->height = 128;
    sky->offsets[0] = sizeof(texture_t);
    sky->gl_texturenum = 1;
    pixels = (byte *)sky + sky->offsets[0];
    for (y = 0; y < 128; ++y)
        for (x = 0; x < 128; ++x) {
            pixels[y * 256 + x] = (byte)front;
            pixels[y * 256 + 128 + x] = (byte)back;
        }
    test_texinfo.texture = sky;
    return sky;
}

static void test_animated_water_and_sky(void)
{
    texture_t *sky;
    byte *pixels;
    float first_color, moving;
    vec3_t first_position;
    int i, x, y, samples;
    setup_world();
    xgl_detaildistance.value = 0; /* The coarser grid: the face itself. */
    test_surface.flags = SURF_DRAWTURB;
    begin_frame();
    assert(captured_count == 6 && captured_calls == 1 && captured_lit == 0);
    /* One flat tone at the wave's zero crossing: the texture's average,
     * not whichever single texel a warped coordinate happened to land on. */
    first_color = captured[0].color.rgb[0];
    assert(fabs(first_color - .8f) < .0001);
    VectorCopy(captured[0].position, first_position);
    samples = sample_calls;
    realtime = XGL_WAVE_LONG_PERIOD / 4;
    begin_frame();
    /* The texture is not sampled again; only the wave has moved: here to
     * its crest, a 6% swell of the tone. */
    assert(captured_count == 6 && captured_calls == 1 && sample_calls == samples);
    assert(fabs(captured[0].color.rgb[0] - 216.0f / 255) < .0001);
    assert(VectorCompare(captured[0].position, first_position));
    /* Dynamic lighting never changes the water or sky's unlit material path. */
    assert(captured_lit == 0 && captured_zwrite == 1);
    reject_box = 1;
    realtime = .5;
    begin_frame();
    assert(captured_count == 0 && sample_calls == samples);

    setup_world();
    test_surface.flags = SURF_DRAWSKY;
    for (i = 0; i < 256; ++i)
        xgl_palette[i * 3] = xgl_palette[i * 3 + 1] = xgl_palette[i * 3 + 2] = i;
    sky = make_sky(0, 100);
    pixels = (byte *)sky + sky->offsets[0];
    r_origin[0] = r_origin[1] = 0;
    begin_frame();
    /* The sky has one grid at every distance, and reads its own layers. */
    assert(captured_count == 6 && captured_calls == 1 && captured_lit == 0);
    assert(sample_calls == 0 && !xgl_surfaces[0].detail.vertices);
    for (i = 0; i < 6; ++i) assert(fabs(captured[i].color.rgb[0] - 100.0f / 255) < .0001);
    /* Opaque cloud covers the back layer completely. */
    for (y = 0; y < 128; ++y) for (x = 0; x < 128; ++x) pixels[y * 256 + x] = 200;
    ++texture_revision;
    begin_frame();
    for (i = 0; i < 6; ++i) assert(fabs(captured[i].color.rgb[0] - 200.0f / 255) < .0001);
    /* Cloud over half of every cell: its color is weighted by its coverage
     * and the back layer shows through the rest. No black from the holes. */
    for (y = 0; y < 128; ++y) for (x = 0; x < 128; ++x) pixels[y * 256 + x] = (x & 1) ? 200 : 0;
    ++texture_revision;
    begin_frame();
    for (i = 0; i < 6; ++i) assert(fabs(captured[i].color.rgb[0] - 150.0f / 255) < .004);
    /* A back layer that varies across the texture scrolls with time. */
    for (y = 0; y < 128; ++y) for (x = 0; x < 128; ++x) {
        pixels[y * 256 + x] = 0;
        pixels[y * 256 + 128 + x] = (byte)(x < 64 ? 40 : 220);
    }
    ++texture_revision;
    realtime = 0;
    begin_frame();
    moving = captured[0].color.rgb[0];
    assert(moving >= 40.0f / 255 - .0001 && moving <= 220.0f / 255 + .0001);
    realtime = 3;
    begin_frame();
    assert(captured_calls == 1 && fabs(captured[0].color.rgb[0] - moving) > .01);
    /* So does moving the viewer under it. */
    moving = captured[0].color.rgb[0];
    r_origin[0] = 16;
    begin_frame();
    assert(captured_calls == 1 && captured_lit == 0);
    assert(fabs(captured[0].color.rgb[0] - moving) > .01);
    XGL_WorldShutdown();
    free(sky);

    /* A sky too small to reduce to cells falls back to one plain sample. */
    setup_world();
    test_surface.flags = SURF_DRAWSKY;
    test_texture.width = test_texture.height = 16;
    begin_frame();
    assert(captured_count == 6 && sample_calls == 4);
    assert(fabs(captured[0].color.rgb[0] - .8f) < .0001);
}

static void test_cache_and_styles(void)
{
    float original;
    int count, samples, prepares, unique;
    setup_world();
    begin_frame();
    /* Edges longer than xgl_subdivide are always split: 64 triangles here. */
    assert(captured_count == 192 && captured_lit == 1);
    assert(captured_zwrite == 1 && captured_opacity == 1);
    assert(fabs(captured_area() - 128 * 128) < .01);
    assert(xgl_cache_bytes <= XGL_WORLD_CACHE_BYTES);
    unique = xgl_surfaces[0].detail.unique;
    assert(unique == 41 && xgl_surfaces[0].detail.count == 192);
    original = captured[0].color.rgb[0];
    /* Material .8 is byte 204; a lightmap sample of 64 is half brightness:
     * level 102 of 255, taken through the gamma table. */
    assert(fabs(original - 102.0f / 255) < .0001);
    samples = sample_calls; count = captured_count; prepares = gamma_copies;
    assert(prepares == 1 && !prepare_calls);
    begin_frame();
    assert(captured_count == count && sample_calls == samples && pvs_calls == 1);
    assert(efrag_calls == 2 && gamma_copies == prepares);
    gamma_scale = .5f; ++color_revision;
    begin_frame();
    /* A gamma change refetches the table once; textures are not resampled. */
    assert(sample_calls == samples && gamma_copies == prepares + 1);
    assert(fabs(captured[0].color.rgb[0] - original * .5f) < .0001);
    gamma_scale = 1; ++color_revision;
    begin_frame();
    assert(sample_calls == samples);
    assert(fabs(captured[0].color.rgb[0] - original) < .0001);
    d_lightstylevalue[0] = 128;
    begin_frame();
    assert(sample_calls == samples);
    assert(fabs(captured[0].color.rgb[0] - original * .5f) < .0001);
    r_fullbright.value = 1;
    begin_frame();
    assert(captured_lit == 0 && sample_calls == samples);
    assert(fabs(captured[0].color.rgb[0] - .8f) < .0001);
    /* A changed texture is sampled again once for each distinct vertex,
     * not once for each of the 192 triangle corners. */
    ++texture_revision;
    begin_frame();
    assert(sample_calls == samples + unique);
    test_texture.gl_texturenum = 2;
    begin_frame();
    assert(sample_calls == samples + unique * 2);
}

static void test_pvs_and_fallback(void)
{
    setup_world();
    xgl_detailtris.value = 0;
    begin_frame();
    assert(captured_count == 6 && pvs_calls == 1);
    assert(alias_prepasses == 0);
    efrag_calls = 0;
    smp_active = 1;
    begin_frame();
    assert(alias_prepasses == 1 && captured_count == 6);
    smp_active = 0;
    test_vis = 2;
    r_viewleaf = &test_leaves[2];
    begin_frame();
    assert(captured_count == 0 && pvs_calls == 2);
    r_novis.value = 1;
    begin_frame();
    assert(captured_count == 6 && pvs_calls == 2);
    r_novis.value = 0;
    begin_frame();
    assert(captured_count == 0 && pvs_calls == 3);
    setup_world();
    xgl_cache_bytes = XGL_WORLD_CACHE_BYTES;
    begin_frame();
    assert(captured_count == 6 && xgl_surfaces[0].coarse.vertices == NULL);
    assert(fabs(captured_area() - 128 * 128) < .01);
    reject_box = 1;
    begin_frame();
    assert(captured_count == 0);
}

static void test_profile_cache_events(void)
{
    setup_world();
    begin_frame();
    assert(profile_counts[XGL_PROFILE_WORLD_MESH_BUILDS] == 2);
    /* Vertices are counted once each, however many triangles share them. */
    assert(profile_counts[XGL_PROFILE_WORLD_BUILD_VERTICES] == 4 + 41);
    assert(profile_counts[XGL_PROFILE_WORLD_MESH_FAILURES] == 0);
    assert(profile_counts[XGL_PROFILE_WORLD_CACHED_SURFACES] == 1);
    assert(profile_counts[XGL_PROFILE_WORLD_COLOR_UPDATES] == 1);
    assert(profile_counts[XGL_PROFILE_WORLD_COLOR_VERTICES] == 41);
    assert(profile_counts[XGL_PROFILE_WORLD_DETAIL_SURFACES] == 1);
    assert(profile_counts[XGL_PROFILE_WORLD_DETAIL_TRIANGLES] == 64);
    assert(profile_counts[XGL_PROFILE_WORLD_COLOR_HITS] == 0);
    assert(profile_sections[XGL_PROFILE_WORLD_VISIBILITY] == 1);
    assert(profile_sections[XGL_PROFILE_WORLD_DETAIL_SELECT] == 1);
    assert(profile_sections[XGL_PROFILE_WORLD_BUILD] == 2);
    assert(profile_sections[XGL_PROFILE_WORLD_COLORS] == 1);

    begin_frame();
    assert(profile_counts[XGL_PROFILE_WORLD_MESH_BUILDS] == 0);
    assert(profile_counts[XGL_PROFILE_WORLD_CACHED_SURFACES] == 1);
    assert(profile_counts[XGL_PROFILE_WORLD_COLOR_HITS] == 1);
    assert(profile_counts[XGL_PROFILE_WORLD_COLOR_UPDATES] == 0);
    assert(profile_counts[XGL_PROFILE_WORLD_COLOR_VERTICES] == 0);
    assert(profile_sections[XGL_PROFILE_WORLD_BUILD] == 0);

    ++color_revision;
    begin_frame();
    assert(profile_counts[XGL_PROFILE_WORLD_COLOR_UPDATES] == 1);
    assert(profile_counts[XGL_PROFILE_WORLD_COLOR_VERTICES] == 41);
    assert(profile_counts[XGL_PROFILE_WORLD_COLOR_HITS] == 0);
    test_surface.flags = SURF_DRAWTURB;
    XGL_WorldNewMap();
    begin_frame();
    /* Water in range: the finer grid's 8 triangles and 9 distinct vertices. */
    assert(profile_counts[XGL_PROFILE_WORLD_ANIMATED_VERTICES] == 24);
    assert(profile_counts[XGL_PROFILE_WORLD_ANIMATED_SAMPLES] == 9);
    assert(profile_counts[XGL_PROFILE_WORLD_COLOR_UPDATES] == 0);
    assert(profile_sections[XGL_PROFILE_WORLD_ANIMATED] == 1);
    assert(profile_sections[XGL_PROFILE_WORLD_COLORS] == 0);

    setup_world();
    xgl_cache_bytes = XGL_WORLD_CACHE_BYTES;
    begin_frame();
    assert(profile_counts[XGL_PROFILE_WORLD_MESH_BUILDS] == 0);
    assert(profile_counts[XGL_PROFILE_WORLD_MESH_FAILURES] == 2);
    assert(profile_counts[XGL_PROFILE_WORLD_CACHED_SURFACES] == 0);
    assert(profile_counts[XGL_PROFILE_WORLD_FALLBACK_SURFACES] == 1);
    assert(profile_counts[XGL_PROFILE_WORLD_COLOR_UPDATES] == 2);
    assert(profile_counts[XGL_PROFILE_WORLD_COLOR_VERTICES] == 6);
    assert(captured_count == 6);
    begin_frame();
    /* A failed persistent allocation is not retried every frame. The
     * complete streamed fallback remains visible and counted each time. */
    assert(profile_counts[XGL_PROFILE_WORLD_MESH_FAILURES] == 0);
    assert(profile_counts[XGL_PROFILE_WORLD_FALLBACK_SURFACES] == 1);
    assert(captured_count == 6);
}

static void test_brush_water_and_point_light(void)
{
    entity_t entity;
    byte special_samples[MAXLIGHTMAPS];
    setup_world();
    assert(R_LightPoint(r_origin) == 64);
    xgl_detailtris.value = 0;
    begin_frame();
    memset(&entity, 0, sizeof(entity));
    entity.model = &test_model;
    entity.origin[0] = 10;
    entity.angles[1] = 90;
    captured_count = 0;
    XGL_DrawBrushModel(&entity);
    assert(captured_count == 6);
    assert(fabs(captured[0].position[0] - 10) < .001);
    assert(fabs(captured[1].position[0] - 10) < .001);
    assert(fabs(captured[1].position[1] - 128) < .001);
    assert(fabs(captured_area() - 128 * 128) < .01);
    test_surface.flags = SURF_DRAWTURB;
    /* The loader expands water extents beyond its on-disk lightmap. Special
     * surfaces must never index the tiny original sample block with them. */
    test_surface.extents[0] = test_surface.extents[1] = 16384;
    XGL_SurfaceLightSamples(&test_surface, test_vertices[2].position, special_samples);
    assert(special_samples[0] == 0);
    r_wateralpha.value = .5f;
    XGL_WorldNewMap();
    begin_frame();
    assert(captured_count == 0 && xgl_water_count == 1);
    XGL_DrawWater();
    assert(captured_count == 24 && captured_lit == 0);
    assert(captured_opacity == .5f && captured_zwrite == 0);
    assert(xgl_water_count == 0);
}

static void test_projected_detail_priority(void)
{
    msurface_t surfaces[2], *marks[2];
    mvertex_t vertices[8];
    medge_t edges[8];
    int surfedges[8], i, j;
    float minimum, maximum;
    setup_world();
    surfaces[0] = surfaces[1] = test_surface;
    memset(vertices, 0, sizeof(vertices));
    memset(edges, 0, sizeof(edges));
    for (i = 0; i < 2; ++i) {
        minimum = i ? 0 : 32; maximum = i ? 128 : 96;
        vertices[i * 4].position[0] = vertices[i * 4].position[1] = minimum;
        vertices[i * 4 + 1].position[0] = maximum;
        vertices[i * 4 + 1].position[1] = minimum;
        vertices[i * 4 + 2].position[0] = vertices[i * 4 + 2].position[1] = maximum;
        vertices[i * 4 + 3].position[0] = minimum;
        vertices[i * 4 + 3].position[1] = maximum;
        for (j = 0; j < 4; ++j) {
            edges[i * 4 + j].v[0] = i * 4 + j;
            edges[i * 4 + j].v[1] = i * 4 + (j + 1) % 4;
            surfedges[i * 4 + j] = i * 4 + j;
        }
        surfaces[i].firstedge = i * 4;
        marks[i] = &surfaces[i];
    }
    test_model.surfaces = surfaces;
    test_model.numsurfaces = test_model.nummodelsurfaces = 2;
    test_model.vertexes = vertices; test_model.edges = edges; test_model.surfedges = surfedges;
    test_node.numsurfaces = 2;
    test_leaves[1].firstmarksurface = marks; test_leaves[1].nummarksurfaces = 2;
    xgl_detailtris.value = 64;
    XGL_WorldNewMap();
    begin_frame();
    /* BSP order reaches the smaller face first, but the larger screen-area
     * estimate receives the detail budget. Both faces still draw, in order. */
    assert(xgl_detail_used == 64 && captured_count == 6 + 192);
    assert(xgl_surfaces[0].detail_frame != r_framecount);
    assert(xgl_surfaces[1].detail_frame == r_framecount);
    for (i = 0; i < 6; ++i) assert(captured[i].position[0] >= 32 && captured[i].position[0] <= 96);
    for (j = 0, i = 6; i < captured_count; ++i) if (captured[i].position[0] == 0) ++j;
    assert(j > 0);
    assert(fabs(captured_area() - (64 * 64 + 128 * 128)) < .01);
    assert(xgl_cache_bytes <= XGL_WORLD_CACHE_BYTES);
    xgl_detailtris.value = 0;
    begin_frame();
    assert(captured_count == 12 && xgl_detail_used == 0);
    assert(fabs(captured_area() - (64 * 64 + 128 * 128)) < .01);
    xgl_detailtris.value = 64;
    surfaces[1].flags = SURF_DRAWTURB; r_wateralpha.value = 0;
    begin_frame();
    assert(captured_count == 48 && xgl_detail_used == 16 && !xgl_water_count);
    assert(xgl_surfaces[0].detail_frame == r_framecount);
    assert(xgl_surfaces[1].detail_frame != r_framecount);
    XGL_WorldShutdown();
}

/* Two faces side by side; defined with the tests that first used them. */
static msurface_t pair_surfaces[2];
static void setup_pair(float x0, float size0, float x1, float size1);

/* Every edge inside a mesh must be used by exactly two triangles, in
 * opposite directions, and every other edge must lie on the face's own
 * boundary: then no vertex sits in the middle of a neighbor's edge and no
 * seam can open. Corners at one position must be one distinct vertex. */
static void check_mesh(const xgl_surface_mesh_t *mesh, float low, float high, float wide)
{
    static unsigned char used[XGL_MESH_VERTICES][XGL_MESH_VERTICES];
    const float *pa, *pb;
    int i, j, a, b, boundary;
    assert(mesh->vertices && mesh->count % 3 == 0 && mesh->unique <= XGL_MESH_VERTICES);
    memset(used, 0, sizeof(used));
    for (i = 0; i < mesh->count; ++i) {
        assert(mesh->corner[i] < mesh->unique);
        for (j = 0; j < i; ++j)
            assert((mesh->corner[i] == mesh->corner[j]) ==
                   (VectorCompare(mesh->vertices[i].position, mesh->vertices[j].position) != 0));
    }
    for (i = 0; i < mesh->count; i += 3)
        for (j = 0; j < 3; ++j) {
            a = mesh->corner[i + j]; b = mesh->corner[i + (j + 1) % 3];
            assert(a != b && !used[a][b]);
            used[a][b] = 1;
        }
    for (i = 0; i < mesh->count; i += 3)
        for (j = 0; j < 3; ++j) {
            a = mesh->corner[i + j]; b = mesh->corner[i + (j + 1) % 3];
            if (used[b][a]) continue;
            pa = mesh->vertices[i + j].position; pb = mesh->vertices[i + (j + 1) % 3].position;
            boundary = 0;
            /* The face spans low..high in x and 0..wide in y. */
            if (pa[0] == pb[0] && (pa[0] == low || pa[0] == high)) boundary = 1;
            if (pa[1] == pb[1] && (pa[1] == 0 || pa[1] == wide)) boundary = 1;
            assert(boundary);
        }
}

static float mesh_area(const xgl_surface_mesh_t *mesh)
{
    vec3_t a, b, cross;
    float area;
    int i;
    area = 0;
    for (i = 0; i < mesh->count; i += 3) {
        VectorSubtract(mesh->vertices[i+1].position, mesh->vertices[i].position, a);
        VectorSubtract(mesh->vertices[i+2].position, mesh->vertices[i].position, b);
        CrossProduct(a, b, cross);
        /* Every triangle keeps the polygon's own winding. */
        assert(cross[2] > 0);
        area += cross[2] * .5f;
    }
    return area;
}

/* Triangles go where the filtered texture or the baked light differs from
 * what the mesh already interpolates, and nowhere else. */
static void test_adaptive_detail(void)
{
    xgl_surface_mesh_t *mesh;
    int i, inside, outside, plain, fine, x, y;
    float dx, dy;
    setup_world();
    xgl_subdivide.value = 256; /* Nothing is split for its size alone. */
    begin_frame();
    /* One flat color under even light: the coarse mesh already shows all
     * there is. The face is examined once and keeps no second mesh. */
    assert(captured_count == 6 && !xgl_surfaces[0].detail.vertices);
    assert(xgl_surfaces[0].detail_attempted && !xgl_detail_used);
    assert(profile_counts[XGL_PROFILE_WORLD_MESH_BUILDS] == 1);
    assert(profile_counts[XGL_PROFILE_WORLD_MESH_FAILURES] == 0);
    i = box_calls;
    begin_frame();
    assert(box_calls == i && captured_count == 6);

    /* A dark disc in the middle of the texture. */
    setup_world();
    xgl_subdivide.value = 256;
    pattern_material = 1;
    begin_frame();
    mesh = &xgl_surfaces[0].detail;
    assert(mesh->vertices && captured_count == mesh->count);
    assert(mesh->count / 3 > 40 && mesh->count / 3 <= 192);
    check_mesh(mesh, 0, 128, 128);
    assert(fabs(mesh_area(mesh) - 128 * 128) < .01);
    /* Small triangles crowd the disc's rim; the plain corners stay large. */
    inside = outside = 0;
    for (i = 0; i < mesh->count; i += 3) {
        dx = (mesh->vertices[i].position[0] + mesh->vertices[i+1].position[0] +
              mesh->vertices[i+2].position[0]) / 3 - 64;
        dy = (mesh->vertices[i].position[1] + mesh->vertices[i+1].position[1] +
              mesh->vertices[i+2].position[1]) / 3 - 64;
        if (dx * dx + dy * dy < 52 * 52) ++inside; else ++outside;
    }
    assert(inside > outside);
    /* The vertices carry the texture: dark within the disc, light outside. */
    for (i = 0; i < mesh->count; ++i) {
        dx = mesh->vertices[i].position[0] - 64; dy = mesh->vertices[i].position[1] - 64;
        if (dx * dx + dy * dy < 40 * 40) assert(mesh->vertices[i].color.rgb[0] < .2f);
        if (dx * dx + dy * dy > 41 * 41) assert(mesh->vertices[i].color.rgb[0] > .35f);
    }
    fine = mesh->count / 3;
    /* A larger tolerated error means fewer triangles; the cache is rebuilt. */
    xgl_detailerror.value = 100;
    begin_frame();
    mesh = &xgl_surfaces[0].detail;
    assert(mesh->vertices && mesh->count / 3 < fine);
    check_mesh(mesh, 0, 128, 128);
    /* The limit for one face is honored, largest errors first, and the mesh
     * stays whole. */
    xgl_detailerror.value = 16; xgl_detailface.value = 24;
    begin_frame();
    mesh = &xgl_surfaces[0].detail;
    assert(mesh->vertices && mesh->count / 3 <= 24 && mesh->count / 3 > 12);
    check_mesh(mesh, 0, 128, 128);
    assert(fabs(mesh_area(mesh) - 128 * 128) < .01);
    xgl_detailface.value = 100000; /* Clamped to the mesh's own capacity. */
    begin_frame();
    mesh = &xgl_surfaces[0].detail;
    assert(mesh->count / 3 >= fine && mesh->count / 3 <= XGL_MESH_TRIANGLES);
    check_mesh(mesh, 0, 128, 128);
    /* Edges no longer than xgl_detailedge texels are never split, so a
     * larger value gives a coarser mesh and a smaller one a finer. */
    xgl_detailface.value = 1024; xgl_detailedge.value = 40;
    begin_frame();
    mesh = &xgl_surfaces[0].detail;
    plain = mesh->count / 3;
    assert(mesh->vertices && plain < fine);
    check_mesh(mesh, 0, 128, 128);
    xgl_detailedge.value = 8;
    begin_frame();
    mesh = &xgl_surfaces[0].detail;
    assert(mesh->count / 3 > fine);
    check_mesh(mesh, 0, 128, 128);
    assert(fabs(mesh_area(mesh) - 128 * 128) < .01);

    /* A shadow edge in the lightmap does the same with a plain texture.
     * The 9x9 lightmap covers the face at sixteen units a sample. */
    setup_world();
    xgl_subdivide.value = 256;
    for (y = 0; y < 9; ++y) for (x = 0; x < 9; ++x) test_samples[y * 9 + x] = x < 4 ? 16 : 120;
    begin_frame();
    mesh = &xgl_surfaces[0].detail;
    assert(mesh->vertices);
    check_mesh(mesh, 0, 128, 128);
    plain = 0;
    for (i = 0; i < mesh->count; i += 3) {
        dx = (mesh->vertices[i].position[0] + mesh->vertices[i+1].position[0] +
              mesh->vertices[i+2].position[0]) / 3;
        if (dx > 96) ++plain;
    }
    /* Few triangles in the evenly lit quarter, many along the edge. */
    assert(plain * 4 < mesh->count / 3);
    /* Light styles flicker; the mesh is shaped by their nominal levels and
     * is neither rebuilt nor resampled when they change. */
    i = box_calls; fine = mesh->count;
    d_lightstylevalue[0] = 40;
    begin_frame();
    assert(box_calls == i && xgl_surfaces[0].detail.count == fine);
    assert(profile_counts[XGL_PROFILE_WORLD_MESH_BUILDS] == 0);
    memset(test_samples, 64, sizeof(test_samples));
    XGL_WorldShutdown();
}

/* The same texture must be found on every wall, bright or dim, wherever its
 * features fall between the wall's corners. */
static void test_uniform_detail(void)
{
    xgl_surface_mesh_t *mesh;
    int i, bright, dark, x, y;
    float dx, dy;
    /* A dark disc under even light, bright and then dim. Measured in final
     * color the dim wall's contrast is a quarter of the bright one's; judged
     * against its own light it is the same, and so is the mesh. */
    setup_world();
    xgl_subdivide.value = 256;
    pattern_material = 1;
    memset(test_samples, 128, sizeof(test_samples));
    begin_frame();
    mesh = &xgl_surfaces[0].detail;
    assert(mesh->vertices);
    bright = mesh->count;
    setup_world();
    xgl_subdivide.value = 256;
    pattern_material = 1;
    memset(test_samples, 32, sizeof(test_samples));
    begin_frame();
    mesh = &xgl_surfaces[0].detail;
    assert(mesh->vertices && mesh->count == bright);
    check_mesh(mesh, 0, 128, 128);
    /* Even near black it is still found: differences are never judged
     * against less than a quarter of full light. */
    setup_world();
    xgl_subdivide.value = 256;
    pattern_material = 1;
    memset(test_samples, 6, sizeof(test_samples));
    begin_frame();
    assert(xgl_surfaces[0].detail.vertices);
    /* Under a hard shadow, both the lit and the shadowed half show it. */
    setup_world();
    xgl_subdivide.value = 256;
    pattern_material = 1;
    for (y = 0; y < 9; ++y) for (x = 0; x < 9; ++x) test_samples[y * 9 + x] = y < 4 ? 20 : 128;
    begin_frame();
    mesh = &xgl_surfaces[0].detail;
    assert(mesh->vertices);
    check_mesh(mesh, 0, 128, 128);
    bright = dark = 0;
    for (i = 0; i < mesh->count; i += 3) {
        dx = (mesh->vertices[i].position[0] + mesh->vertices[i+1].position[0] +
              mesh->vertices[i+2].position[0]) / 3 - 64;
        dy = (mesh->vertices[i].position[1] + mesh->vertices[i+1].position[1] +
              mesh->vertices[i+2].position[1]) / 3 - 64;
        if (dx * dx + dy * dy > 30 * 30 && dx * dx + dy * dy < 52 * 52) {
            if (dy < -10) ++dark;
            if (dy > 10) ++bright;
        }
    }
    assert(dark >= 6 && bright >= 6 && dark * 2 > bright && bright * 2 > dark);
    memset(test_samples, 64, sizeof(test_samples));

    /* One small dark square that lies on no corner, edge middle, quarter
     * point or center of the face. Walking the edges and the insides of the
     * large triangles finds it, and further splits close in on it. */
    setup_world();
    xgl_subdivide.value = 256;
    pattern_material = 4;
    begin_frame();
    mesh = &xgl_surfaces[0].detail;
    assert(mesh->vertices);
    check_mesh(mesh, 0, 128, 128);
    assert(fabs(mesh_area(mesh) - 128 * 128) < .01);
    dark = bright = 0;
    for (i = 0; i < mesh->count; ++i) {
        dx = mesh->vertices[i].position[0]; dy = mesh->vertices[i].position[1];
        /* The square covers 16..32 in both directions. */
        if (dx > 16 && dx < 32 && dy > 16 && dy < 32) {
            assert(mesh->vertices[i].color.rgb[0] < .2f);
            ++dark;
        }
        if (dx > 64 || dy > 64) {
            assert(mesh->vertices[i].color.rgb[0] > .35f);
            ++bright;
        }
    }
    assert(dark > 0 && bright > 0);
    /* The far half of the face has nothing to show and stays coarse. */
    dark = bright = 0;
    for (i = 0; i < mesh->count; i += 3) {
        dx = (mesh->vertices[i].position[0] + mesh->vertices[i+1].position[0] +
              mesh->vertices[i+2].position[0]) / 3;
        dy = (mesh->vertices[i].position[1] + mesh->vertices[i+1].position[1] +
              mesh->vertices[i+2].position[1]) / 3;
        if (dx < 56 && dy < 56) ++dark; else ++bright;
    }
    assert(dark > bright);
    XGL_WorldShutdown();
}

/* With a density, a face may have triangles in proportion to its apparent
 * size, so that the frame's allowance reaches every wall in range. */
static void test_detail_by_apparent_size(void)
{
    const xgl_color_vertex_t *first;
    int count, builds;
    setup_world();
    xgl_subdivide.value = 256;
    xgl_detaildistance.value = 2000;
    xgl_detaildensity.value = 160;
    pattern_material = 3; /* Busy enough to use any number of triangles. */
    XGL_WorldNewMap();
    /* 400 units above the middle of the 128-unit face: 16 triangles' worth,
     * built with half as many again in hand. */
    r_origin[2] = 400;
    begin_frame();
    assert(XGL_DetailWant(xgl_surfaces[0].area, 400.0f * 400) == 16);
    assert(xgl_surfaces[0].detail.vertices && xgl_surfaces[0].detail_limit == 24);
    count = xgl_surfaces[0].detail.count / 3;
    assert(count > 16 && count <= 24 && captured_count == count * 3);
    check_mesh(&xgl_surfaces[0].detail, 0, 128, 128);
    first = xgl_surfaces[0].detail.vertices;
    /* A little closer: the mesh it has will do. */
    r_origin[2] = 300;
    begin_frame();
    assert(xgl_surfaces[0].detail.vertices == first);
    assert(profile_counts[XGL_PROFILE_WORLD_MESH_BUILDS] == 0);
    /* Close enough to double it: built again, larger, in one go. */
    r_origin[2] = 200;
    begin_frame();
    assert(XGL_DetailWant(xgl_surfaces[0].area, 200.0f * 200) == 65);
    assert(profile_counts[XGL_PROFILE_WORLD_MESH_BUILDS] == 1);
    assert(xgl_surfaces[0].detail_limit == 97);
    assert(xgl_surfaces[0].detail.count / 3 > count * 2 && xgl_surfaces[0].detail.count / 3 <= 97);
    assert(captured_count == xgl_surfaces[0].detail.count);
    check_mesh(&xgl_surfaces[0].detail, 0, 128, 128);
    /* Next to it: the most one face may have. */
    r_origin[2] = 40;
    begin_frame();
    assert(XGL_DetailWant(xgl_surfaces[0].area, 40.0f * 40) == 192);
    assert(xgl_surfaces[0].detail.count / 3 > 97 && xgl_surfaces[0].detail.count / 3 <= 192);
    builds = xgl_surfaces[0].detail.count;
    first = xgl_surfaces[0].detail.vertices;
    /* Walking away again keeps the finer mesh; nothing is rebuilt. */
    r_origin[2] = 400;
    begin_frame();
    assert(xgl_surfaces[0].detail.vertices == first && captured_count == builds);
    assert(profile_counts[XGL_PROFILE_WORLD_MESH_BUILDS] == 0);
    /* Too small on screen to be worth any detail: the coarse mesh, and no
     * build is attempted. */
    setup_world();
    xgl_subdivide.value = 256;
    xgl_detaildistance.value = 2000;
    xgl_detaildensity.value = 160;
    pattern_material = 3;
    XGL_WorldNewMap();
    r_origin[2] = 700;
    begin_frame();
    assert(XGL_DetailWant(xgl_surfaces[0].area, 700.0f * 700) < XGL_DETAIL_WANT_MIN);
    assert(captured_count == 6 && !xgl_surfaces[0].detail_attempted);
    /* A face that shows all it has within its limit is complete and is not
     * built again however close the viewer comes. */
    setup_world();
    xgl_subdivide.value = 256;
    xgl_detaildistance.value = 2000;
    xgl_detaildensity.value = 160;
    pattern_material = 4; /* One small square. */
    XGL_WorldNewMap();
    r_origin[2] = 110;
    begin_frame();
    assert(xgl_surfaces[0].detail.vertices && !xgl_surfaces[0].detail_limit);
    first = xgl_surfaces[0].detail.vertices;
    r_origin[2] = 30;
    begin_frame();
    assert(xgl_surfaces[0].detail.vertices == first);
    assert(profile_counts[XGL_PROFILE_WORLD_MESH_BUILDS] == 0);
    /* No density: every face may have the per-face limit at any distance. */
    xgl_detaildensity.value = 0;
    assert(XGL_DetailWant(100, 1e9f) == 192);
    XGL_WorldShutdown();
}

/* Many convex faces of arbitrary shape under a busy texture: whatever the
 * refinement does, the mesh must cover the face exactly and stay whole. */
static void test_refinement_stress(void)
{
    static mvertex_t vertices[12];
    static medge_t edges[12];
    static int surfedges[12];
    const xgl_surface_mesh_t *mesh;
    static unsigned char used[XGL_MESH_VERTICES][XGL_MESH_VERTICES];
    unsigned int seed;
    float angle, radius, area, expected, cross, dx, dy, ex, ey;
    const float *pa, *pb;
    int round, i, j, k, count, a, b, on_side, detailed, valid;
    seed = 12345; detailed = valid = 0;
    for (round = 0; round < 60; ++round) {
        setup_world();
        pattern_material = 3;
        xgl_subdivide.value = 64 + (float)(round % 3) * 64;
        xgl_detailface.value = 40 + (float)(round % 7) * 60;
        xgl_detailedge.value = 8 + (float)(round % 4) * 8;
        xgl_detailerror.value = 6 + (float)(round % 5) * 8;
        count = 3 + round % 9;
        expected = 0;
        for (i = 0; i < count; ++i) {
            seed = seed * 1103515245U + 12345U;
            angle = (i + (float)((seed >> 16) & 255) / 512) * (float)(2 * M_PI) / count;
            seed = seed * 1103515245U + 12345U;
            radius = 60 + (float)((seed >> 16) & 127);
            /* Whole-unit corners, as in a map, keep every midpoint exact. */
            vertices[i].position[0] = (float)floor(200 + radius * cos(angle));
            vertices[i].position[1] = (float)floor(200 + radius * sin(angle));
            vertices[i].position[2] = 0;
            edges[i].v[0] = i; edges[i].v[1] = (i + 1) % count;
            surfedges[i] = i;
        }
        /* Keep only convex polygons: every turn must be to the left. */
        for (i = 0; i < count; ++i) {
            pa = vertices[i].position; pb = vertices[(i + 1) % count].position;
            dx = pb[0] - pa[0]; dy = pb[1] - pa[1];
            ex = vertices[(i + 2) % count].position[0] - pb[0];
            ey = vertices[(i + 2) % count].position[1] - pb[1];
            if (dx * ey - dy * ex <= 0) break;
            expected += (pa[0] * pb[1] - pb[0] * pa[1]) * .5f;
        }
        if (i < count) continue;
        ++valid;
        test_model.vertexes = vertices; test_model.edges = edges; test_model.surfedges = surfedges;
        test_surface.numedges = count;
        test_surface.extents[0] = test_surface.extents[1] = 512;
        /* An unlit map: materials at full brightness, for strong contrast. */
        test_surface.samples = NULL; test_model.lightdata = NULL;
        r_origin[0] = r_origin[1] = 200;
        XGL_WorldNewMap();
        begin_frame();
        mesh = xgl_surfaces[0].detail.vertices ? &xgl_surfaces[0].detail : &xgl_surfaces[0].coarse;
        if (mesh == &xgl_surfaces[0].detail) ++detailed;
        assert(mesh->count / 3 <= (int)xgl_detailface.value || mesh == &xgl_surfaces[0].coarse);
        assert(captured_count == mesh->count);
        area = 0;
        memset(used, 0, sizeof(used));
        for (i = 0; i < mesh->count; i += 3) {
            pa = mesh->vertices[i].position;
            dx = mesh->vertices[i+1].position[0] - pa[0]; dy = mesh->vertices[i+1].position[1] - pa[1];
            ex = mesh->vertices[i+2].position[0] - pa[0]; ey = mesh->vertices[i+2].position[1] - pa[1];
            cross = dx * ey - dy * ex;
            assert(cross > 0);
            area += cross * .5f;
            for (j = 0; j < 3; ++j) {
                a = mesh->corner[i + j]; b = mesh->corner[i + (j + 1) % 3];
                assert(a != b && a < mesh->unique && b < mesh->unique && !used[a][b]);
                used[a][b] = 1;
            }
        }
        assert(fabs(area - expected) < expected * .0001f);
        for (i = 0; i < mesh->count; i += 3)
            for (j = 0; j < 3; ++j) {
                a = mesh->corner[i + j]; b = mesh->corner[i + (j + 1) % 3];
                if (used[b][a]) continue;
                /* An edge with one triangle must lie along a side of the face. */
                pa = mesh->vertices[i + j].position; pb = mesh->vertices[i + (j + 1) % 3].position;
                on_side = 0;
                for (k = 0; k < count; ++k) {
                    dx = vertices[(k + 1) % count].position[0] - vertices[k].position[0];
                    dy = vertices[(k + 1) % count].position[1] - vertices[k].position[1];
                    if (fabs(dx * (pa[1] - vertices[k].position[1]) - dy * (pa[0] - vertices[k].position[0])) < .01 &&
                        fabs(dx * (pb[1] - vertices[k].position[1]) - dy * (pb[0] - vertices[k].position[0])) < .01)
                        on_side = 1;
                }
                assert(on_side);
            }
    }
    /* Most of the shapes drawn were convex, and all but the smallest of
     * those found something in the texture worth more triangles. */
    assert(valid >= 20 && detailed >= valid * 3 / 4);
    XGL_WorldShutdown();
    test_surface.numedges = 4;
    test_surface.extents[0] = test_surface.extents[1] = 128;
    test_surface.samples = test_samples;
}

/* A face with many corners is cut into a zig-zag of triangles rather than a
 * fan of slivers from its first corner. */
static void test_zigzag_base(void)
{
    static mvertex_t vertices[8];
    static medge_t edges[8];
    static int surfedges[8];
    const xgl_surface_mesh_t *mesh;
    int i, first;
    setup_world();
    for (i = 0; i < 8; ++i) {
        vertices[i].position[0] = 64 + 60 * (float)cos(i * M_PI / 4);
        vertices[i].position[1] = 64 + 60 * (float)sin(i * M_PI / 4);
        vertices[i].position[2] = 0;
        edges[i].v[0] = i; edges[i].v[1] = (i + 1) % 8;
        surfedges[i] = i;
    }
    test_model.vertexes = vertices; test_model.edges = edges; test_model.surfedges = surfedges;
    test_surface.numedges = 8;
    xgl_detailtris.value = 0;
    XGL_WorldNewMap();
    begin_frame();
    mesh = &xgl_surfaces[0].coarse;
    assert(mesh->count == 18 && mesh->unique == 8 && captured_count == 18);
    first = 0;
    for (i = 0; i < mesh->count; ++i) if (mesh->corner[i] == 0) ++first;
    assert(first == 1); /* A fan would use corner 0 in all six triangles. */
    assert(fabs(mesh_area(mesh) - 2 * 60 * 60 * sqrt(2.0)) < .1);
    /* Each corner's texture filter is as wide as the edges around it. */
    for (i = 0; i < mesh->unique; ++i) assert(mesh->data[i].spacing > 40 && mesh->data[i].spacing < 125);
    XGL_WorldShutdown();
    test_surface.numedges = 4;
}

/* Sky and water are cut on world grids, so that neighboring faces meet at
 * the same vertices, and each distinct vertex is colored once per frame. */
static void test_grid_meshes_and_ripples(void)
{
    xgl_surface_mesh_t *mesh, *other;
    float colors[24][3], phase;
    int i, j, on_edge, matched, differ;
    /* Two water faces side by side, 128 units square. */
    setup_pair(0, 128, 128, 128);
    pair_surfaces[0].flags = pair_surfaces[1].flags = SURF_DRAWTURB;
    varying_material = 1; /* A texture with darker and lighter parts. */
    r_origin[0] = 128;
    XGL_WorldNewMap();
    begin_frame();
    mesh = &xgl_surfaces[0].detail; other = &xgl_surfaces[1].detail;
    /* In range, each uses the 64-unit grid: 8 triangles, 9 vertices. */
    assert(captured_count == 48 && mesh->count == 24 && mesh->unique == 9);
    assert(xgl_surfaces[0].coarse.count == 6 && xgl_surfaces[0].coarse.unique == 4);
    assert(profile_counts[XGL_PROFILE_WORLD_ANIMATED_VERTICES] == 48);
    assert(profile_counts[XGL_PROFILE_WORLD_ANIMATED_SAMPLES] == 18);
    assert(!xgl_detail_used); /* Not charged to the walls' allowance. */
    check_mesh(mesh, 0, 128, 128);
    for (i = 0; i < mesh->count; ++i)
        for (j = 0; j < 2; ++j)
            assert(fmod(mesh->vertices[i].position[j], 64) == 0);
    /* Along the shared edge both faces have the same three vertices, and
     * give them the same colors: no seam between them. */
    on_edge = matched = 0;
    for (i = 0; i < mesh->count; ++i) {
        if (mesh->vertices[i].position[0] != 128) continue;
        ++on_edge;
        for (j = 0; j < other->count; ++j)
            if (VectorCompare(mesh->vertices[i].position, other->vertices[j].position)) {
                assert(VectorCompare(mesh->vertices[i].color.rgb, other->vertices[j].color.rgb));
                ++matched;
                break;
            }
    }
    assert(on_edge >= 3 && matched == on_edge);
    /* The texture was sampled once to find its two tones, not per vertex. */
    assert(sample_calls == 64 && filter_calls == 64);
    realtime = 1.25;
    begin_frame();
    assert(sample_calls == 64);
    /* The short ripple belongs to the finer grid alone and fades out with
     * distance, so a far face on the coarse grid joins it without a step. */
    for (i = 0; i < 24; ++i) VectorCopy(mesh->vertices[i].color.rgb, colors[i]);
    XGL_UpdateSurfaceMesh(mesh, &pair_surfaces[0], &test_texture, &r_worldentity, 0);
    differ = 0;
    for (i = 0; i < 24; ++i)
        if (!VectorCompare(mesh->vertices[i].color.rgb, colors[i])) ++differ;
    assert(differ > 0);
    for (i = 0; i < 24; ++i) VectorCopy(mesh->vertices[i].color.rgb, colors[i]);
    r_origin[0] = 5000; /* Every vertex is beyond the detail distance. */
    XGL_UpdateSurfaceMesh(mesh, &pair_surfaces[0], &test_texture, &r_worldentity, 1);
    for (i = 0; i < 24; ++i) assert(VectorCompare(mesh->vertices[i].color.rgb, colors[i]));
    /* Out of range the face is drawn on the coarse grid. */
    begin_frame();
    assert(captured_count == 12);
    /* Colors stay between the texture's two tones (and the swell), and the
     * wave repeats exactly after its period, however long the session. */
    r_origin[0] = 128;
    for (phase = 0; phase < 3; phase += .37f) {
        realtime = phase;
        XGL_UpdateSurfaceMesh(mesh, &pair_surfaces[0], &test_texture, &r_worldentity, 1);
        for (i = 0; i < 24; ++i) {
            VectorCopy(mesh->vertices[i].color.rgb, colors[i]);
            assert(colors[i][0] > 0 && colors[i][0] < 1);
        }
        realtime = phase + 21.0 * 1000000; /* A multiple of both periods. */
        XGL_UpdateSurfaceMesh(mesh, &pair_surfaces[0], &test_texture, &r_worldentity, 1);
        for (i = 0; i < 24; ++i)
            assert(fabs(mesh->vertices[i].color.rgb[0] - colors[i][0]) < .02);
    }
    /* A failed texture sample leaves a neutral tone, never garbage. */
    failed_sample = 1; ++texture_revision;
    XGL_UpdateSurfaceMesh(mesh, &pair_surfaces[0], &test_texture, &r_worldentity, 0);
    for (i = 0; i < 24; ++i)
        assert(mesh->vertices[i].color.rgb[0] > .45f && mesh->vertices[i].color.rgb[0] < .56f);
    failed_sample = 0;

    /* A face that does not start on a grid line is still cut on the world's
     * lines, and pieces narrower than eight units are not cut off. */
    setup_pair(-70, 260, 2000, 16);
    pair_surfaces[0].flags = SURF_DRAWSKY;
    xgl_detailtris.value = 0;
    XGL_WorldNewMap();
    begin_frame();
    mesh = &xgl_surfaces[0].coarse;
    check_mesh(mesh, -70, 190, 260);
    for (i = 0; i < mesh->count; ++i) {
        assert(mesh->vertices[i].position[0] == -70 || mesh->vertices[i].position[0] == 190 ||
               fmod(mesh->vertices[i].position[0], 128) == 0);
        assert(mesh->vertices[i].position[1] == 260 || fmod(mesh->vertices[i].position[1], 128) == 0);
    }
    /* x: -70, 0, 128, 190; y: 0, 128, 256 with the last four units left on. */
    assert(mesh->unique == 4 * 3 && mesh->count == 3 * 2 * 6);
    XGL_WorldShutdown();
}

static void test_borrowed_mesh_lifetime(void)
{
    int before;
    float old_color;
    setup_world();
    xgl_detailtris.value = 0;
    begin_frame();
    assert(queued_count == 6);
    before = flush_calls;
    XGL_DrawSurface(&test_model, &test_surface, &r_worldentity, 1);
    assert(flush_calls == before && queued_count == 12); /* Unchanged cache batches. */
    old_color = captured[0].color.rgb[0];
    gamma_scale = .5f; ++color_revision;
    XGL_DrawSurface(&test_model, &test_surface, &r_worldentity, 1);
    assert(flush_calls == before + 1 && queued_count == 6);
    assert(captured[12].color.rgb[0] == old_color * .5f);
    XGL_WorldShutdown(); /* The mock checks pointers before the arrays are freed. */
    assert(!queued_count);

    setup_world();
    test_surface.flags = SURF_DRAWTURB; xgl_detaildistance.value = 0;
    begin_frame();
    before = flush_calls; old_color = captured[0].color.rgb[0];
    realtime = .25;
    XGL_DrawSurface(&test_model, &test_surface, &r_worldentity, 1);
    assert(flush_calls == before + 1 && queued_count == 6);
    assert(captured[6].color.rgb[0] != old_color);
    XGL_WorldShutdown();
}

/* Two square faces on the z=0 plane, in BSP order, spanning the given x
 * ranges and 0..size in y. Storage is static: the world keeps pointers. */
static msurface_t pair_surfaces[2], *pair_marks[2];
static mvertex_t pair_vertices[8];
static medge_t pair_edges[8];
static int pair_surfedges[8];

static void setup_pair(float x0, float size0, float x1, float size1)
{
    float minimum, size;
    int i, j;
    setup_world();
    pair_surfaces[0] = pair_surfaces[1] = test_surface;
    memset(pair_vertices, 0, sizeof(pair_vertices));
    memset(pair_edges, 0, sizeof(pair_edges));
    for (i = 0; i < 2; ++i) {
        minimum = i ? x1 : x0; size = i ? size1 : size0;
        pair_vertices[i * 4].position[0] = minimum;
        pair_vertices[i * 4 + 1].position[0] = minimum + size;
        pair_vertices[i * 4 + 2].position[0] = minimum + size;
        pair_vertices[i * 4 + 2].position[1] = size;
        pair_vertices[i * 4 + 3].position[0] = minimum;
        pair_vertices[i * 4 + 3].position[1] = size;
        for (j = 0; j < 4; ++j) {
            pair_edges[i * 4 + j].v[0] = i * 4 + j;
            pair_edges[i * 4 + j].v[1] = i * 4 + (j + 1) % 4;
            pair_surfedges[i * 4 + j] = i * 4 + j;
        }
        pair_surfaces[i].firstedge = i * 4;
        pair_marks[i] = &pair_surfaces[i];
    }
    test_model.surfaces = pair_surfaces;
    test_model.numsurfaces = test_model.nummodelsurfaces = 2;
    test_model.vertexes = pair_vertices; test_model.edges = pair_edges;
    test_model.surfedges = pair_surfedges;
    test_node.numsurfaces = 2;
    test_leaves[1].firstmarksurface = pair_marks; test_leaves[1].nummarksurfaces = 2;
    XGL_WorldNewMap();
}

static void test_unlit_without_dynamic_light(void)
{
    entity_t entity;
    float lit_color;
    setup_world();
    xgl_detailtris.value = 0;
    begin_frame();
    assert(captured_count == 6 && captured_lit == 1);
    lit_color = captured[0].color.rgb[0];
    /* Baked light is in the vertex colors. With no dynamic light and full
     * ambient, illumination would return those colors unchanged, so walls
     * and brush entities are submitted unlit, with exactly the same colors. */
    test_light_count = 0;
    begin_frame();
    assert(captured_count == 6 && captured_lit == 0 && captured_zwrite == 1);
    assert(captured[0].color.rgb[0] == lit_color);
    assert(profile_counts[XGL_PROFILE_WORLD_COLOR_HITS] == 1);
    assert(!used_lights && !profile_counts[XGL_PROFILE_WORLD_LIT_SURFACES]);
    memset(&entity, 0, sizeof(entity));
    entity.model = &test_model;
    captured_count = 0;
    XGL_DrawBrushModel(&entity);
    /* Unlit geometry carries no normals, whichever way it is submitted. */
    assert(captured_count == 6 && captured_lit == 0 && plain_count() == 6);
    test_light_count = 1;
    begin_frame();
    captured_count = 0;
    XGL_DrawBrushModel(&entity);
    assert(captured_count == 6 && captured_lit == 1 && plain_count() == 0);
    assert(captured[0].normal[2] == 1);
    /* The streamed fallback follows the same rule. */
    setup_world();
    xgl_cache_bytes = XGL_WORLD_CACHE_BYTES;
    test_light_count = 0;
    begin_frame();
    assert(captured_count == 6 && captured_lit == 0 && plain_count() == 6);
    assert(profile_counts[XGL_PROFILE_WORLD_FALLBACK_SURFACES] == 1);
    test_light_count = 1;
    begin_frame();
    assert(captured_count == 6 && captured_lit == 1 && plain_count() == 0);
    assert(captured[0].normal[2] == 1);
}

/* Walls and brush entities are illuminated only where a dynamic light can
 * reach them; everything else stays on the cheaper unlit path. */
static void test_dynamic_light_range(void)
{
    static model_t box;
    entity_t entity;
    int frame;
    /* Two walls 1024 units apart, with the light above the first. */
    setup_pair(0, 128, 1024, 128);
    xgl_detailtris.value = 0;
    for (frame = 0; frame < 2; ++frame) {
        XGL_Flush(); ++r_framecount; captured_count = captured_calls = 0;
        memset(profile_counts, 0, sizeof(profile_counts));
        set_frustum(0);
        XGL_DrawWorld();
        /* The wall in reach is drawn first, illuminated... */
        assert(captured_count == 6 && captured_lit == 1 && captured[0].position[0] == 0);
        assert(used_lights == 1 && xgl_light_split);
        assert(profile_counts[XGL_PROFILE_WORLD_LIT_SURFACES] == 1);
        assert(profile_counts[XGL_PROFILE_POINT_LIGHTS] == 1);
        /* ...and the other one afterwards, unlit: one state change. */
        XGL_DrawWorldUnlit();
        assert(captured_count == 12 && captured_lit == 0 && captured[6].position[0] == 1024);
        /* A second light that reaches nothing visible is switched off. */
        test_light_count = 2;
        test_lights[1] = test_lights[0];
        test_lights[1].origin[1] = 5000;
    }
    /* Carry the first light to the far wall: the walls swap passes. */
    test_lights[0].origin[0] = 1088;
    begin_frame();
    assert(captured_count == 12 && captured[0].position[0] == 1024 && captured[6].position[0] == 0);
    assert(used_lights == 1);
    /* Between the walls it reaches both: one illuminated pass. */
    test_lights[0].origin[0] = 576; test_lights[0].range = 520;
    XGL_Flush(); ++r_framecount; captured_count = 0; set_frustum(0);
    XGL_DrawWorld();
    assert(captured_count == 12 && captured_lit == 1 && !xgl_light_split);
    XGL_DrawWorldUnlit();
    assert(captured_count == 12);
    /* A light behind a wall's plane adds nothing to it. */
    test_lights[0].origin[2] = -32;
    XGL_Flush(); ++r_framecount; captured_count = 0;
    memset(profile_counts, 0, sizeof(profile_counts));
    XGL_DrawWorld();
    assert(captured_count == 12 && captured_lit == 0 && !used_lights && !xgl_light_split);
    assert(!profile_counts[XGL_PROFILE_WORLD_LIT_SURFACES]);
    /* Nor does one whose range ends above the plane. */
    test_lights[0].origin[2] = 521;
    begin_frame();
    assert(captured_count == 12 && captured_lit == 0 && !used_lights);
    test_lights[0].origin[2] = 519; test_lights[0].origin[0] = 64;
    begin_frame();
    assert(captured_count == 12 && used_lights == 1 && captured[0].position[0] == 0);
    assert(xgl_light_split);
    /* A range of zero is no limit: every wall facing a light is lit. */
    test_lights[0].range = 0; test_lights[0].origin[2] = 4000;
    begin_frame();
    assert(captured_count == 12 && captured_lit == 1 && !xgl_light_split && used_lights == 1);
    /* Reduced ambient light illuminates every wall, with or without lights. */
    test_light_count = 0; test_ambient = .5f;
    memset(profile_counts, 0, sizeof(profile_counts));
    begin_frame();
    assert(captured_count == 12 && captured_lit == 1 && !used_lights && !xgl_light_split);
    assert(profile_counts[XGL_PROFILE_WORLD_LIT_SURFACES] == 2);
    assert(!profile_counts[XGL_PROFILE_POINT_LIGHTS]);
    r_fullbright.value = 1;
    begin_frame();
    assert(captured_count == 12 && captured_lit == 0);
    r_fullbright.value = 0; test_ambient = 1;

    /* A brush entity is illuminated as a whole when its bounds are in reach
     * of a light, and its light counts toward those the frame enables. */
    box = test_model;
    box.mins[0] = box.mins[1] = 0; box.maxs[0] = box.maxs[1] = 128;
    memset(&entity, 0, sizeof(entity));
    entity.model = &box;
    entity.origin[1] = 4936; /* Centered under the second light only. */
    test_light_count = 2;
    test_lights[0].origin[0] = 64; test_lights[0].origin[2] = 32; test_lights[0].range = 200;
    test_lights[1].origin[0] = 64; test_lights[1].range = 200;
    cl_visedicts[0] = &entity; cl_numvisedicts = 1;
    box.type = mod_brush;
    begin_frame();
    assert(used_lights == 3 && XGL_BrushEntityLights(&entity) == 2);
    captured_count = 0;
    XGL_DrawBrushModel(&entity);
    assert(captured_count == 12 && captured_lit == 1);
    entity.origin[1] = 2000;
    begin_frame();
    assert(used_lights == 1 && !XGL_BrushEntityLights(&entity));
    captured_count = 0;
    XGL_DrawBrushModel(&entity);
    assert(captured_count == 12 && captured_lit == 0);
    /* A rotated entity is bounded by its radius about its origin. */
    entity.angles[1] = 45; box.radius = 64;
    entity.origin[0] = 64; entity.origin[2] = 32;
    entity.origin[1] = 5000 + 263;
    assert(XGL_BrushEntityLights(&entity) == 2);
    entity.origin[1] = 5000 + 265;
    assert(!XGL_BrushEntityLights(&entity));
    r_drawentities.value = 0; entity.origin[1] = 5000;
    begin_frame();
    assert(used_lights == 1); /* Hidden entities need no light. */
    r_drawentities.value = 1;
    test_ambient = .5f;
    begin_frame();
    assert(XGL_BrushEntityLights(&entity) == (XGL_LIT_AMBIENT | 2));
    r_fullbright.value = 1;
    assert(!XGL_BrushEntityLights(&entity));
    r_fullbright.value = 0; test_ambient = 1;
    cl_numvisedicts = 0;
    XGL_WorldShutdown();
}

/* xgl_flatwall: a wall not cut along shapes is one color, its texture's
 * mean, and the texture is not sampled at all: not at its vertices, and not
 * to decide where triangles go, so that a pattern the wall does not show
 * earns none. Changing the setting makes the walls again. */
static void test_flat_walls(void)
{
    int i, c, count, calls, flat_count;
    float ratio;
    setup_world();
    pattern_material = 1;
    xgl_detailtris.value = 4096;
    begin_frame(); begin_frame();
    count = captured_count;
    assert(count > 6 && box_calls > 0 && !average_calls);
    /* Sampled: the pattern shows, so the vertices differ in hue... */
    for (i = 0; i < count; ++i)
        if (fabs(captured[i].color.rgb[0] * 3 - captured[i].color.rgb[2]) > .001f) break;
    assert(i < count);
    xgl_flatwall.value = 1;
    calls = box_calls;
    begin_frame(); begin_frame();
    /* ...flat: every vertex in the ratio 60:120:180 whatever its light,
     * the texture not sampled once, and under even light fewer triangles
     * than the pattern earned. */
    flat_count = captured_count;
    assert(flat_count >= 6 && flat_count < count && average_calls > 0);
    for (i = 0; i < flat_count; ++i) {
        ratio = captured[i].color.rgb[0] / 60;
        assert(ratio > 0);
        for (c = 1; c < 3; ++c)
            assert(fabs(captured[i].color.rgb[c] - ratio * 60 * (c + 1)) < .01f);
    }
    assert(box_calls == calls);
    calls = average_calls;
    begin_frame();
    assert(average_calls == calls && captured_count == flat_count);
    xgl_flatwall.value = 0;
    begin_frame(); begin_frame();
    for (i = 0; i < count; ++i)
        if (fabs(captured[i].color.rgb[0] * 3 - captured[i].color.rgb[2]) > .001f) break;
    assert(captured_count == count && i < count);
    XGL_WorldShutdown();
}

static void test_map_load_prebuild(void)
{
    int samples;
    setup_world();
    xgl_world_prebuild = 1;
    XGL_WorldNewMap();
    /* The coarse mesh, its bounds and its filtered material samples exist
     * before the first frame; no light or gamma work was needed for them. */
    assert(xgl_surfaces[0].coarse.vertices && xgl_surfaces[0].coarse.count == 6);
    assert(xgl_surfaces[0].coarse_attempted && xgl_surfaces[0].center_valid);
    /* One filtered sample for each of the face's four corners. */
    assert(box_calls == 4 && !filter_calls && !gamma_copies && !captured_calls);
    assert(xgl_surfaces[0].coarse.texture == 1 && xgl_surfaces[0].coarse.unique == 4);
    samples = sample_calls;
    xgl_detailtris.value = 0;
    begin_frame();
    /* The first frame only applies light: nothing is built or sampled. */
    assert(captured_count == 6 && sample_calls == samples && box_calls == 4);
    assert(profile_counts[XGL_PROFILE_WORLD_MESH_BUILDS] == 0);
    assert(profile_counts[XGL_PROFILE_WORLD_COLOR_UPDATES] == 1);
    assert(profile_sections[XGL_PROFILE_WORLD_BUILD] == 0);
    assert(fabs(captured[0].color.rgb[0] - 102.0f / 255) < .0001);
    /* Detail is still built on demand. */
    xgl_detailtris.value = 4096;
    begin_frame();
    assert(captured_count == 192 && profile_counts[XGL_PROFILE_WORLD_MESH_BUILDS] == 1);
    assert(box_calls > 4 + 41);
    /* Sky and water are prebuilt as geometry only; their colors are animated. */
    setup_world();
    test_surface.flags = SURF_DRAWTURB;
    xgl_world_prebuild = 1;
    XGL_WorldNewMap();
    assert(xgl_surfaces[0].coarse.vertices && !filter_calls && !box_calls && !sample_calls);
    /* Beyond its share of the cache, load-time building leaves the remaining
     * faces to be built when they are first seen. */
    setup_world();
    xgl_world_prebuild = 1;
    xgl_prebuild_bytes = 0;
    XGL_WorldNewMap();
    xgl_prebuild_bytes = XGL_WORLD_CACHE_BYTES / 8 * 5;
    assert(!xgl_surfaces[0].coarse.vertices && !xgl_surfaces[0].coarse_attempted);
    xgl_detailtris.value = 0;
    begin_frame();
    assert(captured_count == 6 && profile_counts[XGL_PROFILE_WORLD_MESH_BUILDS] == 1);
    /* A failed load-time build leaves the complete streamed fallback. */
    setup_world();
    xgl_world_prebuild = 1;
    fail_alloc_after = 1; /* The cache index succeeds; the mesh does not. */
    XGL_WorldNewMap();
    fail_alloc_after = -1;
    assert(xgl_surfaces && !xgl_surfaces[0].coarse.vertices);
    xgl_detailtris.value = 0;
    begin_frame();
    assert(captured_count == 6 && profile_counts[XGL_PROFILE_WORLD_FALLBACK_SURFACES] == 1);
}

static void test_detail_build_limit(void)
{
    size_t coarse_bytes;
    setup_pair(32, 64, 0, 128);
    /* The limit counts triangles built per frame. One mesh is always
     * allowed, so the larger-ranked face is detailed now and the other in
     * the next frame. */
    xgl_detailbuild.value = 10;
    begin_frame();
    assert(profile_counts[XGL_PROFILE_WORLD_MESH_BUILDS] == 3); /* 2 coarse + 1 detail */
    assert(xgl_surfaces[1].detail.vertices && !xgl_surfaces[0].detail.vertices);
    assert(!xgl_surfaces[0].detail_attempted && captured_count == 6 + 192);
    assert(xgl_detail_built == 64);
    begin_frame();
    assert(profile_counts[XGL_PROFILE_WORLD_MESH_BUILDS] == 1);
    assert(xgl_surfaces[0].detail.vertices && captured_count == 48 + 192);
    begin_frame();
    assert(profile_counts[XGL_PROFILE_WORLD_MESH_BUILDS] == 0 && captured_count == 48 + 192);
    /* Zero removes the limit. */
    setup_pair(32, 64, 0, 128);
    begin_frame();
    assert(profile_counts[XGL_PROFILE_WORLD_MESH_BUILDS] == 4 && captured_count == 48 + 192);
    /* A face too small to subdivide keeps no second mesh, and examining it
     * still spends some of the frame's allowance: here, all of it. */
    setup_pair(0, 16, 64, 16);
    xgl_detailbuild.value = XGL_DETAIL_ATTEMPT;
    begin_frame();
    assert(profile_counts[XGL_PROFILE_WORLD_MESH_BUILDS] == 2 && captured_count == 12);
    assert(profile_counts[XGL_PROFILE_WORLD_MESH_FAILURES] == 0);
    assert(xgl_surfaces[0].detail_attempted + xgl_surfaces[1].detail_attempted == 1);
    assert(!xgl_surfaces[0].detail.vertices && !xgl_surfaces[1].detail.vertices);
    coarse_bytes = (6 * (sizeof(xgl_color_vertex_t) + sizeof(unsigned short)) +
                    4 * sizeof(xgl_cached_vertex_t) + 7) & ~(size_t)7;
    /* The test's light reaches both faces: each has an illuminated copy. */
    assert(xgl_surfaces[0].coarse.lit && xgl_surfaces[1].coarse.lit);
    assert(xgl_cache_bytes == 2 * (sizeof(*xgl_surfaces) + 3 * sizeof(int)) + 2 * coarse_bytes +
                              2 * 6 * sizeof(xgl_native_vertex_t));
    begin_frame();
    assert(xgl_surfaces[0].detail_attempted && xgl_surfaces[1].detail_attempted);
    begin_frame();
    assert(profile_counts[XGL_PROFILE_WORLD_MESH_BUILDS] == 0 && captured_count == 12);
    assert(!xgl_detail_built);
    XGL_WorldShutdown();
}

static int pair_bucket(int face)
{
    vec3_t delta;
    VectorSubtract(xgl_surfaces[face].center, r_origin, delta);
    return XGL_DetailBucket(xgl_surfaces[face].area / (DotProduct(delta, delta) + 64));
}

static void test_detail_hysteresis(void)
{
    /* Equal faces side by side; the allowance covers the detail of one. */
    setup_pair(0, 128, 128, 128);
    xgl_detailtris.value = 64;
    r_origin[0] = 64;
    begin_frame();
    assert(pair_bucket(0) > pair_bucket(1) + XGL_DETAIL_KEEP);
    assert(xgl_surfaces[0].detail_frame == r_framecount && xgl_detail_used == 64);
    assert(xgl_surfaces[1].detail_frame != r_framecount);
    /* The other face now ranks one step higher. Without the preference for
     * last frame's choice the detail would hop across; it stays put. */
    r_origin[0] = 132;
    begin_frame();
    assert(pair_bucket(1) == pair_bucket(0) + 1);
    assert(xgl_surfaces[0].detail_frame == r_framecount);
    assert(xgl_surfaces[1].detail_frame != r_framecount);
    begin_frame();
    assert(xgl_surfaces[0].detail_frame == r_framecount);
    /* A clearly larger estimate still takes the allowance. */
    r_origin[0] = 150;
    begin_frame();
    assert(pair_bucket(1) > pair_bucket(0) + XGL_DETAIL_KEEP);
    assert(xgl_surfaces[1].detail_frame == r_framecount);
    assert(xgl_surfaces[0].detail_frame != r_framecount);
    /* And then it is the new holder that is kept. */
    r_origin[0] = 132;
    begin_frame();
    assert(xgl_surfaces[1].detail_frame == r_framecount);
    r_origin[0] = 124;
    begin_frame();
    assert(pair_bucket(0) == pair_bucket(1) + 1);
    assert(xgl_surfaces[1].detail_frame == r_framecount);
    /* The estimate's rank grows with size and is bounded at both ends. */
    assert(XGL_DetailBucket(0) == 0 && XGL_DetailBucket(-1) == 0);
    assert(XGL_DetailBucket(1e-9f) == 0);
    assert(XGL_DetailBucket(1e9f) == XGL_DETAIL_BUCKETS - 1 - XGL_DETAIL_KEEP);
    assert(XGL_DetailBucket(2) == XGL_DetailBucket(1) + 4);
    assert(XGL_DetailBucket(1.5f) == XGL_DetailBucket(1) + 2);
    XGL_WorldShutdown();
}

static void test_detail_eviction(void)
{
    size_t detail_bytes, full;
    detail_bytes = (192 * (sizeof(xgl_color_vertex_t) + sizeof(unsigned short)) +
                    41 * sizeof(xgl_cached_vertex_t) + 7) & ~(size_t)7;
    setup_pair(0, 128, 1024, 128);
    test_light_count = 0; /* Illuminated copies have a test of their own. */
    xgl_detaildistance.value = 200; /* Only the face near the viewer. */
    r_origin[0] = 64;
    begin_frame();
    assert(xgl_surfaces[0].detail.vertices && !xgl_surfaces[1].detail.vertices);
    assert(xgl_surfaces[0].detail.bytes == detail_bytes);
    assert(!xgl_surfaces[0].detail.lit && plain_count() == captured_count);
    /* Pretend the rest of the 8 MiB is in use, then walk to the other face.
     * In the next frame the first detail mesh is still too recent to free:
     * the new build is refused and counted, and the face stays coarse. */
    full = xgl_cache_bytes;
    xgl_cache_bytes = XGL_WORLD_CACHE_BYTES;
    r_origin[0] = 1088;
    begin_frame();
    assert(profile_counts[XGL_PROFILE_WORLD_MESH_FAILURES] == 1);
    assert(profile_counts[XGL_PROFILE_WORLD_EVICTIONS] == 0);
    assert(xgl_surfaces[0].detail.vertices && !xgl_surfaces[1].detail.vertices);
    assert(xgl_surfaces[1].detail_retry == r_framecount + XGL_DETAIL_RETRY_FRAMES);
    assert(captured_count == 12);
    begin_frame(); /* No retry yet: nothing is built or freed. */
    assert(profile_counts[XGL_PROFILE_WORLD_MESH_FAILURES] == 0 && captured_count == 12);
    /* When the retry comes due, the idle mesh is evicted to make room. */
    r_framecount = xgl_surfaces[1].detail_retry - 1;
    begin_frame();
    assert(profile_counts[XGL_PROFILE_WORLD_EVICTIONS] == 1);
    assert(profile_counts[XGL_PROFILE_WORLD_MESH_BUILDS] == 1);
    assert(!xgl_surfaces[0].detail.vertices && !xgl_surfaces[0].detail_attempted);
    assert(xgl_surfaces[1].detail.vertices && captured_count == 6 + 192);
    assert(xgl_cache_bytes == XGL_WORLD_CACHE_BYTES);
    /* Walking back rebuilds the first face's detail the same way. */
    r_origin[0] = 64;
    r_framecount += 2;
    begin_frame();
    assert(profile_counts[XGL_PROFILE_WORLD_EVICTIONS] == 1);
    assert(xgl_surfaces[0].detail.vertices && !xgl_surfaces[1].detail.vertices);
    assert(captured_count == 6 + 192);
    xgl_cache_bytes = full;
    XGL_WorldShutdown();
}

static void test_state_order_and_clip_flags(void)
{
    /* BSP order reaches the sky face first; it is still drawn after the wall. */
    setup_pair(0, 128, 128, 128);
    pair_surfaces[0].flags = SURF_DRAWSKY;
    xgl_detailtris.value = 0;
    XGL_WorldNewMap();
    XGL_Flush(); ++r_framecount; captured_count = captured_calls = 0;
    set_frustum(0);
    box_tests = 0;
    XGL_DrawWorld();
    assert(captured_count == 6 && captured_lit == 1 && captured[0].position[0] == 128);
    /* Every box is inside all four planes: the root's four tests settle it
     * for the whole tree. */
    assert(box_tests == 4);
    XGL_DrawWorldSpecial();
    assert(captured_count == 12 && captured_lit == 0 && captured[6].position[0] == 0);
    XGL_DrawWorldSpecial(); /* The list is the frame's; nothing accumulates. */
    assert(captured_count == 18);

    /* One plane crosses the root box: only that plane is tested again below.
     * The visible leaf lies inside it, so its faces are drawn. */
    setup_world();
    xgl_detailtris.value = 0;
    test_node.minmaxs[3] = test_node.minmaxs[4] = 128;
    test_leaves[1].minmaxs[0] = 64;
    test_leaves[1].minmaxs[3] = test_leaves[1].minmaxs[4] = 128;
    test_leaves[1].minmaxs[5] = 64;
    XGL_Flush(); ++r_framecount; captured_count = 0;
    set_frustum(0);
    frustum[2].dist = 64;
    box_tests = 0;
    XGL_DrawWorld();
    assert(captured_count == 6 && box_tests == 5);
    /* The same plane moved beyond the leaf rejects it. */
    XGL_Flush(); ++r_framecount; captured_count = 0;
    frustum[2].dist = 130;
    box_tests = 0;
    XGL_DrawWorld();
    assert(captured_count == 0 && box_tests <= 4);
}

/* Walls are stored and drawn without normals. One that a dynamic light
 * reaches is drawn from a second copy that has them, made when first
 * needed and given up again when memory is short and no light has come. */
static void test_illuminated_copies(void)
{
    xgl_surface_mesh_t *mesh;
    size_t before, lit_bytes, full, detail_bytes;
    float color;
    int i, retry;
    setup_world();
    xgl_detailtris.value = 0; /* The two-triangle coarse mesh. */
    test_light_count = 0;
    begin_frame();
    mesh = &xgl_surfaces[0].coarse;
    /* No light: the stored vertices themselves are lent, without normals. */
    assert(captured_count == 6 && captured_lit == 0 && plain_count() == 6);
    assert(queued_count == 6 && queued[0] == (const void *)mesh->vertices);
    assert(queued_size[0] == sizeof(xgl_color_vertex_t));
    assert(!mesh->lit && !mesh->lit_bytes);
    before = xgl_cache_bytes;
    /* A light arrives: a copy with the face's normal is made and lent. */
    test_light_count = 1;
    begin_frame();
    lit_bytes = 6 * sizeof(xgl_native_vertex_t);
    assert(captured_count == 6 && captured_lit == 1 && plain_count() == 0);
    assert(mesh->lit && mesh->lit_bytes == lit_bytes && xgl_cache_bytes == before + lit_bytes);
    assert(queued_count == 6 && queued[0] == (const void *)mesh->lit);
    assert(queued_size[0] == sizeof(xgl_native_vertex_t));
    for (i = 0; i < 6; ++i) {
        assert(captured[i].normal[0] == 0 && captured[i].normal[1] == 0 && captured[i].normal[2] == 1);
        assert(!memcmp(captured[i].position, mesh->vertices[i].position, sizeof(vec3_t)));
        assert(!memcmp(captured[i].color.rgb, mesh->vertices[i].color.rgb, sizeof(vec3_t)));
    }
    color = captured[0].color.rgb[0];
    /* It is kept from frame to frame... */
    begin_frame();
    assert(xgl_cache_bytes == before + lit_bytes && queued[0] == (const void *)mesh->lit);
    /* ...and follows the wall's colors. Here a light style dims while the
     * light is away; the copy is brought up to date when the light returns. */
    test_light_count = 0;
    d_lightstylevalue[0] = 128;
    begin_frame();
    assert(plain_count() == 6 && fabs(captured[0].color.rgb[0] - color * .5f) < .0001);
    assert(mesh->lit && !mesh->lit_current);
    test_light_count = 1;
    begin_frame();
    assert(plain_count() == 0 && mesh->lit_current);
    assert(fabs(captured[0].color.rgb[0] - color * .5f) < .0001);
    /* While the wall is illuminated a style change reaches both. */
    d_lightstylevalue[0] = 256;
    begin_frame();
    assert(plain_count() == 0 && fabs(captured[0].color.rgb[0] - color) < .0001);
    assert(fabs(mesh->vertices[0].color.rgb[0] - color) < .0001);
    /* A copy drawn in this frame is still lent out: nothing may free it. */
    full = xgl_cache_bytes;
    xgl_cache_bytes = XGL_WORLD_CACHE_BYTES;
    XGL_EvictDetail(1 << 20);
    assert(mesh->lit && xgl_cache_bytes == XGL_WORLD_CACHE_BYTES);
    /* Long after the light has gone, the copy is the first thing to go. */
    test_light_count = 0;
    begin_frame();
    r_framecount += 120;
    XGL_EvictDetail(16);
    assert(!mesh->lit && !mesh->lit_bytes);
    assert(xgl_cache_bytes == XGL_WORLD_CACHE_BYTES - lit_bytes);
    xgl_cache_bytes = full - lit_bytes;
    XGL_WorldShutdown();
    assert(!xgl_cache_bytes);

    /* A face seen from behind its plane is lit on that side. */
    setup_world();
    xgl_detailtris.value = 0;
    test_surface.flags = SURF_PLANEBACK;
    /* Such a face belongs to the leaf on that side; so do the viewer and
     * the light. */
    test_leaves[1].nummarksurfaces = 0;
    test_leaves[2].firstmarksurface = test_marks;
    test_leaves[2].nummarksurfaces = 1;
    r_viewleaf = &test_leaves[2];
    test_vis = 3;
    r_origin[2] = -32; test_lights[0].origin[2] = -32;
    begin_frame();
    assert(captured_count == 6 && captured_lit == 1 && plain_count() == 0);
    for (i = 0; i < 6; ++i) assert(captured[i].normal[2] == -1);
    XGL_WorldShutdown();

    /* Without room for a copy the wall is illuminated all the same: its
     * vertices are copied out with the normal, frame by frame, and the full
     * cache is not searched for room again until some time has passed. */
    setup_world();
    test_light_count = 0;
    begin_frame(); /* Builds the detail mesh; the coarse one is idle. */
    assert(xgl_surfaces[0].detail.vertices && captured_count == 192);
    detail_bytes = xgl_surfaces[0].detail.bytes;
    xgl_detailtris.value = 0; /* From here on the coarse mesh is drawn. */
    mesh = &xgl_surfaces[0].coarse;
    full = xgl_cache_bytes;
    xgl_cache_bytes = XGL_WORLD_CACHE_BYTES;
    test_light_count = 1;
    begin_frame();
    /* The idle detail mesh is too recent to give up. */
    assert(captured_count == 6 && captured_lit == 1 && plain_count() == 0 && !queued_count);
    for (i = 0; i < 6; ++i) assert(captured[i].normal[2] == 1);
    assert(!mesh->lit && xgl_surfaces[0].detail.vertices);
    assert(profile_counts[XGL_PROFILE_WORLD_EVICTIONS] == 0);
    retry = xgl_lit_retry;
    assert(retry == r_framecount + XGL_DETAIL_RETRY_FRAMES);
    r_framecount += 8;
    begin_frame(); /* It is old enough now, but it is not yet time to look. */
    assert(!mesh->lit && xgl_surfaces[0].detail.vertices && !queued_count);
    assert(xgl_lit_retry == retry && captured_lit == 1);
    r_framecount = retry - 1;
    begin_frame();
    assert(profile_counts[XGL_PROFILE_WORLD_EVICTIONS] == 1);
    assert(mesh->lit && !xgl_surfaces[0].detail.vertices && queued_count == 6);
    assert(xgl_cache_bytes == XGL_WORLD_CACHE_BYTES - detail_bytes + 6 * sizeof(xgl_native_vertex_t));
    xgl_cache_bytes = full - detail_bytes + 6 * sizeof(xgl_native_vertex_t);
    /* With room, no search is needed and none is waited for. */
    XGL_WorldShutdown();
    assert(!xgl_cache_bytes);
}

static void test_brush_entity_basis_and_external_cache(void)
{
    static model_t external;
    static msurface_t external_surfaces[XGL_BRUSH_CACHE_FACES + 1];
    entity_t entity, second;
    int i, filters;
    setup_world();
    xgl_detailtris.value = 0;
    begin_frame();
    /* An unrotated entity is translated exactly; no trigonometry per face. */
    memset(&entity, 0, sizeof(entity));
    entity.model = &test_model;
    entity.origin[0] = 10; entity.origin[1] = -20; entity.origin[2] = 30;
    captured_count = 0; angle_calls = 0;
    XGL_DrawBrushModel(&entity);
    assert(captured_count == 6 && angle_calls == 1);
    for (i = 0; i < 6; ++i) {
        assert(captured[i].position[0] == xgl_surfaces[0].coarse.vertices[i].position[0] + 10);
        assert(captured[i].position[1] == xgl_surfaces[0].coarse.vertices[i].position[1] - 20);
        assert(captured[i].position[2] == 30 && captured[i].normal[2] == 1);
    }
    /* The same orientation is reused, also by another entity. */
    second = entity; second.origin[0] = 300;
    XGL_DrawBrushModel(&second);
    XGL_DrawBrushModel(&entity);
    assert(angle_calls == 1);
    entity.angles[1] = 90;
    captured_count = 0;
    XGL_DrawBrushModel(&entity);
    assert(angle_calls == 2 && captured_count == 6);
    assert(fabs(captured[1].position[0] - 10) < .001 && fabs(captured[1].position[1] - 108) < .001);
    XGL_DrawBrushModel(&entity);
    assert(angle_calls == 2);

    /* An external brush model (an ammo box) has its own surfaces. Its meshes
     * are now built and sampled once, not streamed and resampled per frame. */
    external = test_model;
    for (i = 0; i <= XGL_BRUSH_CACHE_FACES; ++i) external_surfaces[i] = test_surface;
    external.surfaces = external_surfaces;
    external.numsurfaces = external.nummodelsurfaces = 1;
    memset(&entity, 0, sizeof(entity));
    entity.model = &external;
    entity.origin[2] = 5;
    memset(profile_counts, 0, sizeof(profile_counts));
    captured_count = 0; filters = box_calls;
    XGL_DrawBrushModel(&entity);
    assert(captured_count == 6 && captured[0].position[2] == 5);
    assert(profile_counts[XGL_PROFILE_WORLD_MESH_BUILDS] == 1);
    assert(profile_counts[XGL_PROFILE_WORLD_FALLBACK_SURFACES] == 0);
    assert(profile_counts[XGL_PROFILE_WORLD_CACHED_SURFACES] == 1);
    assert(box_calls == filters + 4);
    begin_frame();
    memset(profile_counts, 0, sizeof(profile_counts));
    captured_count = 0;
    XGL_DrawBrushModel(&entity);
    assert(captured_count == 6 && box_calls == filters + 4);
    assert(profile_counts[XGL_PROFILE_WORLD_MESH_BUILDS] == 0);
    assert(profile_counts[XGL_PROFILE_WORLD_COLOR_HITS] == 1);
    assert(xgl_brush_cache[0].model == &external && xgl_brush_cache[0].count == 1);
    /* A model with too many faces for a slot streams, complete, as before. */
    external.numsurfaces = XGL_BRUSH_CACHE_FACES + 1;
    captured_count = 0;
    memset(profile_counts, 0, sizeof(profile_counts));
    XGL_DrawBrushModel(&entity);
    assert(captured_count == 6);
    assert(profile_counts[XGL_PROFILE_WORLD_FALLBACK_SURFACES] == 1);
    /* More models than slots: the least recently drawn one is replaced, but
     * never one drawn in the current frame. */
    external.numsurfaces = 1;
    for (i = 0; i < XGL_BRUSH_CACHE_MODELS; ++i) {
        external.surfaces = external_surfaces + i + 1;
        captured_count = 0;
        memset(profile_counts, 0, sizeof(profile_counts));
        XGL_DrawBrushModel(&entity);
        assert(captured_count == 6);
        /* Slot 0 is from an earlier frame and is reused first; when all the
         * others hold this frame's models, the next one streams. */
        assert(profile_counts[XGL_PROFILE_WORLD_FALLBACK_SURFACES] ==
               (unsigned long)(i == XGL_BRUSH_CACHE_MODELS - 1));
    }
    /* A new map releases every external cache with the world's. */
    XGL_WorldShutdown();
    assert(!xgl_cache_bytes && !xgl_brush_cache[0].faces && !xgl_brush_cache[1].faces);
}

/* Walls cut along the shapes of their textures. The texture is 64 texels
 * square: a ground with a panel on it and a thin strip across, in the tones
 * of one of two frames. The test face shows it four times. */
static byte shape_images[2][64 * 64];
static const int shape_tones[2][3] = {{200, 40, 250}, {30, 90, 120}};
static texture_t shape_frame;
static byte shape_light[33 * 33];

static int shape_picture(int image, int x, int y)
{
    x &= 63; y &= 63;
    if (y >= 52 && y < 56) return shape_tones[image][2];
    if (x >= 16 && x < 40 && y >= 12 && y < 44) return shape_tones[image][1];
    return shape_tones[image][0];
}

static void setup_shapes(void)
{
    int image, x, y;
    setup_world();
    for (image = 0; image < 2; ++image)
        for (y = 0; y < 64; ++y)
            for (x = 0; x < 64; ++x)
                shape_images[image][y * 64 + x] = (byte)shape_picture(image, x, y);
    shape_texels[0] = shape_images[0]; shape_texels[1] = shape_images[1];
    shape_width = shape_height = 64;
    test_texture.width = test_texture.height = 64;
    xgl_shapes.value = 1;
    /* Walls are cut along shapes out to 768 units, and have the ordinary
     * finer mesh only to 256. Most of these tests are of walls that are
     * cut, or are left plain beyond the ordinary range; a wall too far off
     * to be cut within it has a test of its own. */
    xgl_detaildistance.value = 256;
    xgl_shapereach.value = 3;
    printed[0] = 0;
    XGL_WorldNewMap();
}

/* What was drawn is the face, whole, in triangles of one flat color each:
 * the picture's at the triangle's middle. Fullbright frames only. Returns
 * the number of triangles. */
static int check_shape_frame(int image, float offset_z)
{
    const xgl_native_vertex_t *vertex;
    float x, y, expected;
    int i, j, k;
    assert(captured_count >= 9 && captured_count % 3 == 0);
    assert(fabs(captured_area() - 128.0f * 128.0f) < 2);
    for (i = 0; i < captured_count; i += 3) {
        vertex = &captured[i];
        x = (vertex[0].position[0] + vertex[1].position[0] + vertex[2].position[0]) / 3;
        y = (vertex[0].position[1] + vertex[1].position[1] + vertex[2].position[1]) / 3;
        expected = shape_picture(image, (int)floor(x), (int)floor(y)) / 255.0f;
        for (j = 0; j < 3; ++j) {
            assert(vertex[j].position[2] == offset_z);
            for (k = 0; k < 3; ++k) assert(fabs(vertex[j].color.rgb[k] - expected) < 4 / 255.0f);
        }
    }
    return captured_count / 3;
}

static void test_shaped_wall(void)
{
    static model_t external;
    static msurface_t external_surface;
    const xgl_native_vertex_t *vertex;
    entity_t entity;
    int i, j, k, triangles, shaded, calls;
    setup_shapes();
    /* The textures were examined while the map loaded, and it says so. They
     * are examined as work that a second processor may share. */
    assert(texel_calls == 1 && share_calls == 1);
    assert(strstr(printed, "XGL: wall textures examined for shapes: 1 in 0.5 s, 1 with shapes\n"));
    r_fullbright.value = 1;
    begin_frame();
    assert(texel_calls == 1);
    triangles = check_shape_frame(0, 0);
    assert(xgl_surfaces[0].shape_step > 0 && xgl_surfaces[0].shape_need == xgl_surfaces[0].shape_step);
    assert(xgl_surfaces[0].detail.count == triangles * 3 && triangles <= XGL_SHAPE_TRIANGLES);
    assert(profile_counts[XGL_PROFILE_WORLD_MESH_BUILDS] == 2);
    assert(profile_counts[XGL_PROFILE_WORLD_DETAIL_SURFACES] == 1);
    assert(profile_counts[XGL_PROFILE_WORLD_DETAIL_TRIANGLES] == (unsigned long)triangles);
    assert(profile_counts[XGL_PROFILE_WORLD_SHAPE_SURFACES] == 1);
    assert(profile_counts[XGL_PROFILE_WORLD_SHAPE_TRIANGLES] == (unsigned long)triangles);
    /* The pieces have the colors the division found: nothing was sampled. */
    assert(!box_calls && !sample_calls);
    /* The mesh is kept: the next frame builds and colors nothing. */
    begin_frame();
    assert(check_shape_frame(0, 0) == triangles);
    assert(!profile_counts[XGL_PROFILE_WORLD_MESH_BUILDS]);
    assert(profile_counts[XGL_PROFILE_WORLD_COLOR_HITS] == 1);
    assert(!profile_counts[XGL_PROFILE_WORLD_COLOR_UPDATES] && !box_calls);
    /* Baked light is looked up at every corner of every piece: with light
     * that grows along s, so does each triangle's color. */
    r_fullbright.value = 0;
    for (i = 0; i < 81; ++i) test_samples[i] = (byte)(40 + 8 * (i % 9));
    XGL_WorldNewMap();
    begin_frame();
    assert(captured_count == triangles * 3);
    shaded = 0;
    for (i = 0; i < captured_count; i += 3) {
        vertex = &captured[i];
        for (j = 0; j < 3; ++j)
            for (k = 0; k < 3; ++k) {
                if (vertex[j].position[0] < vertex[k].position[0] - .5f) {
                    assert(vertex[j].color.rgb[0] <= vertex[k].color.rgb[0]);
                    shaded += vertex[j].color.rgb[0] < vertex[k].color.rgb[0];
                }
            }
    }
    assert(shaded > triangles);
    /* A box built as maps are, drawn as an entity, is cut the same way. */
    r_fullbright.value = 1;
    external = test_model; external_surface = test_surface;
    external.surfaces = &external_surface;
    memset(&entity, 0, sizeof(entity));
    entity.model = &external;
    entity.origin[2] = 5;
    begin_frame();
    memset(profile_counts, 0, sizeof(profile_counts));
    captured_count = 0; calls = box_calls;
    XGL_DrawBrushModel(&entity);
    assert(check_shape_frame(0, 5) == triangles);
    assert(profile_counts[XGL_PROFILE_WORLD_SHAPE_SURFACES] == 1 && box_calls == calls);
    /* Switched off, the wall is the ordinary sampled mesh again; switched
     * back on, the texture is not examined a second time. */
    xgl_shapes.value = 0;
    begin_frame();
    assert(!profile_counts[XGL_PROFILE_WORLD_SHAPE_SURFACES] && box_calls > calls);
    assert(xgl_surfaces[0].shape_need == -1 && !xgl_surfaces[0].shape_step);
    calls = texel_calls;
    xgl_shapes.value = 1;
    begin_frame();
    assert(check_shape_frame(0, 0) == triangles && texel_calls == calls);
    assert(profile_counts[XGL_PROFILE_WORLD_SHAPE_SURFACES] == 1);
    /* A mesh evicted for want of memory is built again when next wanted. */
    XGL_Flush();
    XGL_EvictDetailFrom(&xgl_surfaces[0], 0);
    assert(!xgl_surfaces[0].detail.vertices && !xgl_surfaces[0].shape_step);
    begin_frame();
    assert(check_shape_frame(0, 0) == triangles);
    assert(profile_counts[XGL_PROFILE_WORLD_MESH_BUILDS] == 1);
    XGL_WorldShutdown();
}

static void test_shape_distance(void)
{
    const xgl_surface_mesh_t *mesh;
    const xgl_color_vertex_t *kept;
    xgl_shape_terms_t terms;
    float z, distances[4];
    int i, step, steps[4], triangles[4], cuts[4], near_step, frames;
    setup_shapes();
    r_fullbright.value = 1;
    xgl_detaildensity.value = 160;
    r_origin[2] = 700;
    begin_frame();
    /* Far off, the plain mesh shows all the wall can be given. */
    assert(xgl_surfaces[0].shape_need == 0 && !xgl_surfaces[0].detail.vertices);
    assert(captured_count == 6);
    /* Nearer, it is cut, and the nearer the finer. With no limit on
     * building it always has just what its distance asks for. */
    distances[0] = 250; distances[1] = 120; distances[2] = 60; distances[3] = 30;
    for (i = 0; i < 4; ++i) {
        r_origin[2] = distances[i];
        begin_frame();
        steps[i] = xgl_surfaces[0].shape_step;
        triangles[i] = captured_count / 3;
        assert(steps[i] == XGL_SurfaceShapeStep(&test_surface, distances[i] * distances[i]));
        assert(steps[i] > 0 && xgl_surfaces[0].detail.count == captured_count);
        assert(fabs(captured_area() - 128.0f * 128.0f) < 2);
        /* Finer is more cuts; not always more triangles, since a long piece
         * is halved for the light along it and its parts need not be. */
        XGL_ShapeTerms(XGL_SurfaceShapes(&test_surface), steps[i], XGL_SHAPED_WALLS, &terms);
        cuts[i] = XGL_ShapeCuts(XGL_SurfaceShapes(&test_surface), &terms);
        if (i) assert(steps[i] >= steps[i - 1] && cuts[i] >= cuts[i - 1]);
    }
    assert(steps[3] > steps[0] && cuts[3] > cuts[0]);
    /* Where every cut is made, each piece is one color of the picture. */
    assert(check_shape_frame(0, 0) == triangles[3]);
    /* A step is a set of cuts: the lowest of those that make the same. */
    step = XGL_SurfaceShapeStep(&test_surface, 0);
    assert(step == steps[3]);
    for (i = 3; i >= 0; --i) {
        r_origin[2] = distances[i];
        begin_frame();
        assert(xgl_surfaces[0].shape_step == steps[i] && captured_count == triangles[i] * 3);
    }
    /* Too far for any cut, it draws its plain mesh again. */
    r_origin[2] = 700;
    begin_frame();
    assert(xgl_surfaces[0].detail_frame != r_framecount && captured_count == 6);
    /* With building limited, as in play, the wall is made finer at once
     * but coarser only when half the pieces or fewer are asked for, and
     * then only in one frame out of four. */
    xgl_detailbuild.value = 128;
    r_origin[2] = 30;
    begin_frame();
    near_step = xgl_surfaces[0].shape_step;
    assert(near_step == steps[3]);
    kept = xgl_surfaces[0].detail.vertices;
    for (z = 30; z < 700; z += 1) {
        step = XGL_SurfaceShapeStep(&test_surface, z * z);
        if (xgl_shape_levels[step] * 2 <= xgl_shape_levels[near_step]) break;
        if (step == near_step) continue;
        /* A pace back: fewer pieces asked for, the mesh stays. */
        r_origin[2] = z;
        begin_frame();
        assert(xgl_surfaces[0].shape_need == step);
        assert(xgl_surfaces[0].shape_step == near_step && xgl_surfaces[0].detail.vertices == kept);
    }
    assert(z < 700);
    r_origin[2] = z;
    for (frames = 0; frames < 8 && xgl_surfaces[0].shape_step == near_step; ++frames) {
        begin_frame();
        if (r_framecount % XGL_SHAPE_COARSEN) assert(xgl_surfaces[0].shape_step == near_step);
    }
    assert(frames >= 1 && frames <= XGL_SHAPE_COARSEN && xgl_surfaces[0].shape_step == step);
    assert(r_framecount % XGL_SHAPE_COARSEN == 0);
    /* And finer again in the very next frame. */
    r_origin[2] = 30;
    begin_frame();
    assert(xgl_surfaces[0].shape_step == near_step);
    mesh = &xgl_surfaces[0].detail;
    assert(mesh->count == triangles[3] * 3);
    XGL_WorldShutdown();
}

/* A small face of a cut wall, or a far one, is allowed no triangles of the
 * ordinary kind. It is cut along the shapes all the same: it was once given
 * its plain mesh over again and counted as cut. */
static void test_small_face_of_shaped_wall(void)
{
    xgl_shape_tree_t *tree;
    const xgl_shape_node_t *node;
    float low[2], distance, first;
    int i, j, step, colors;
    setup_shapes();
    r_fullbright.value = 1;
    xgl_detaildensity.value = 160;
    tree = XGL_SurfaceShapes(&test_surface);
    assert(tree);
    /* A face 24 units square, laid across the texture's first cut. */
    node = &tree->nodes[0];
    assert((node->flags & XGL_SHAPE_AXIS) < 2);
    low[0] = low[1] = 20;
    low[node->flags & XGL_SHAPE_AXIS] = node->d + tree->origin[node->flags & XGL_SHAPE_AXIS] - 12;
    for (i = 0; i < 4; ++i) {
        test_vertices[i].position[0] = low[0] + (i == 1 || i == 2 ? 24 : 0);
        test_vertices[i].position[1] = low[1] + (i >= 2 ? 24 : 0);
    }
    test_surface.extents[0] = test_surface.extents[1] = 24;
    XGL_WorldNewMap();
    r_origin[0] = low[0] + 12; r_origin[1] = low[1] + 12;
    /* From here the face may have no ordinary triangle at all, and its
     * texture two pieces or more to a repeat. */
    distance = 320;
    assert(XGL_DetailWant(24.0f * 24.0f, distance * distance) == 0);
    step = XGL_SurfaceShapeStep(&test_surface, distance * distance);
    assert(step > 0);
    r_origin[2] = distance;
    begin_frame();
    assert(xgl_surfaces[0].shape_need == step && xgl_surfaces[0].shape_step == step);
    assert(xgl_surfaces[0].detail.vertices && xgl_surfaces[0].detail_frame == r_framecount);
    /* Drawn in pieces: more than its plain two triangles, in two colors. */
    assert(captured_count > 6 && captured_count == xgl_surfaces[0].detail.count);
    assert(fabs(captured_area() - 24.0f * 24.0f) < .5f);
    first = captured[0].color.rgb[0]; colors = 1;
    for (i = 0; i < captured_count; i += 3) {
        for (j = 1; j < 3; ++j) assert(captured[i + j].color.rgb[0] == captured[i].color.rgb[0]);
        if (fabs(captured[i].color.rgb[0] - first) > 8 / 255.0f) colors = 2;
    }
    assert(colors == 2);
    assert(profile_counts[XGL_PROFILE_WORLD_SHAPE_SURFACES] == 1);
    assert(profile_counts[XGL_PROFILE_WORLD_SHAPE_TRIANGLES] == (unsigned long)(captured_count / 3));
    assert(!profile_counts[XGL_PROFILE_WORLD_MESH_FAILURES]);
    XGL_WorldShutdown();
}

/* Square faces in the plane of the test face, for the tests of walls: the
 * corners of each, counterclockwise, and which of its sides is an edge
 * another face had first (the number of that edge, to be gone along the
 * other way), or zero. Edge 0 is not used: it cannot be gone along both
 * ways. */
static msurface_t wall_surfaces[4], *wall_marks[4];
static mvertex_t wall_vertices[16];
static medge_t wall_edges[20];
static int wall_surfedges[16], wall_edge_count;
static mtexinfo_t wall_texinfo;

static void wall_face(int face, float x0, float y0, float x1, float y1, const int *shared)
{
    int i, edge;
    wall_surfaces[face] = test_surface;
    wall_surfaces[face].firstedge = face * 4;
    wall_surfaces[face].extents[0] = (short)(x1 - x0); wall_surfaces[face].extents[1] = (short)(y1 - y0);
    for (i = 0; i < 4; ++i) {
        wall_vertices[face * 4 + i].position[0] = i == 1 || i == 2 ? x1 : x0;
        wall_vertices[face * 4 + i].position[1] = i >= 2 ? y1 : y0;
        wall_vertices[face * 4 + i].position[2] = 0;
        if (shared && shared[i]) { wall_surfedges[face * 4 + i] = -shared[i]; continue; }
        edge = wall_edge_count++;
        wall_edges[edge].v[0] = (unsigned short)(face * 4 + i);
        wall_edges[edge].v[1] = (unsigned short)(face * 4 + (i + 1) % 4);
        wall_surfedges[face * 4 + i] = edge;
    }
    wall_marks[face] = &wall_surfaces[face];
}

static void wall_world(int faces)
{
    test_model.surfaces = wall_surfaces;
    test_model.numsurfaces = test_model.nummodelsurfaces = faces;
    test_model.vertexes = wall_vertices; test_model.edges = wall_edges; test_model.surfedges = wall_surfedges;
    test_model.numedges = wall_edge_count;
    test_node.numsurfaces = (unsigned short)faces;
    test_leaves[1].firstmarksurface = wall_marks; test_leaves[1].nummarksurfaces = faces;
    XGL_WorldNewMap();
}

/* Faces in one plane with one texture laid one way, joined by their edges,
 * are one wall, and a wall is cut alike all over: every face of it at the
 * finest step any of them asks for. */
static void test_shaped_walls(void)
{
    static const int beside[4] = {0, 0, 0, 2}, above[4] = {3, 0, 0, 0};
    float distance[4];
    int i, own[4], frames, first, step;
    setup_shapes();
    r_fullbright.value = 1;
    xgl_detaildensity.value = 160;
    xgl_detailbuild.value = 0;
    memset(wall_edges, 0, sizeof(wall_edges));
    wall_edge_count = 1;
    wall_face(0, 0, 0, 128, 128, NULL);          /* Edges 1 to 4. */
    wall_face(1, 128, 0, 256, 128, beside);      /* Its last side is edge 2 of the first. */
    wall_face(2, 0, 128, 128, 256, above);       /* Its first side is edge 3 of the first. */
    wall_face(3, 600, 0, 728, 128, NULL);        /* Apart from them all. */
    /* The face above is of the same texture laid by another record. */
    wall_texinfo = test_texinfo;
    wall_surfaces[2].texinfo = &wall_texinfo;
    wall_world(4);
    assert(xgl_surfaces[0].wall == 0 && xgl_surfaces[1].wall == 0);
    assert(xgl_surfaces[2].wall == 2 && xgl_surfaces[3].wall == 3);
    /* From over the first face: it is near, the one beside it farther. */
    r_origin[0] = r_origin[1] = 64; r_origin[2] = 200;
    distance[0] = 200.0f * 200.0f;
    distance[1] = 128.0f * 128.0f + distance[0];
    distance[2] = 128.0f * 128.0f + distance[0];
    distance[3] = 600.0f * 600.0f + distance[0];
    for (i = 0; i < 4; ++i) own[i] = XGL_SurfaceShapeStep(&wall_surfaces[i], distance[i]);
    assert(own[0] > 0 && own[1] < own[0] && own[3] == 0);
    begin_frame();
    /* The far face of the wall is cut as the near one is. */
    assert(xgl_surfaces[0].shape_step == own[0] && xgl_surfaces[1].shape_need == own[0]);
    assert(xgl_surfaces[1].shape_step == own[0] && xgl_surfaces[1].detail_frame == r_framecount);
    /* The faces of other walls have what their own distance asks. */
    assert(xgl_surfaces[2].shape_need == own[2] && xgl_surfaces[3].shape_need == 0);
    assert(!xgl_surfaces[3].detail.vertices);
    assert(xgl_surfaces[0].detail.count == xgl_surfaces[1].detail.count);
    assert(fabs(captured_area() - 128.0f * 128.0f * 4) < 8);
    /* Farther off the wall asks for half the pieces or fewer. With building
     * limited a wall waits its turn to be made coarser, and then all of it
     * goes together: it is not left cut two ways. */
    xgl_detailbuild.value = 128;
    r_origin[2] = 300;
    step = XGL_SurfaceShapeStep(&wall_surfaces[0], 300.0f * 300.0f);
    assert(step > 0 && xgl_shape_levels[step] * 2 <= xgl_shape_levels[own[0]]);
    first = -1;
    for (frames = 0; frames < 2 * XGL_SHAPE_COARSEN && first < 0; ++frames) {
        begin_frame();
        assert(xgl_surfaces[0].shape_need == step && xgl_surfaces[1].shape_need == step);
        if (xgl_surfaces[0].shape_step != own[0] || xgl_surfaces[1].shape_step != own[0]) first = frames;
        else assert(r_framecount % XGL_SHAPE_COARSEN);
    }
    assert(first >= 0 && first < XGL_SHAPE_COARSEN && r_framecount % XGL_SHAPE_COARSEN == 0);
    assert(xgl_surfaces[0].shape_step == step && xgl_surfaces[1].shape_step == step);
    /* Without the edges to tell by, every face is a wall of its own. */
    XGL_WorldShutdown();
    setup_shapes();
    xgl_detaildensity.value = 160;
    xgl_detailbuild.value = 0;
    test_model.surfaces = wall_surfaces;
    test_model.numsurfaces = test_model.nummodelsurfaces = 4;
    test_model.vertexes = wall_vertices; test_model.edges = wall_edges; test_model.surfedges = wall_surfedges;
    test_model.numedges = 0;
    test_node.numsurfaces = 4;
    test_leaves[1].firstmarksurface = wall_marks; test_leaves[1].nummarksurfaces = 4;
    XGL_WorldNewMap();
    for (i = 0; i < 4; ++i) assert(xgl_surfaces[i].wall == i);
    r_origin[0] = r_origin[1] = 64; r_origin[2] = 200;
    begin_frame();
    assert(xgl_surfaces[0].shape_need == own[0] && xgl_surfaces[1].shape_need == own[1]);
    XGL_WorldShutdown();
}

/* A wall's step is that of its nearest face from where the viewer stands,
 * whether the traversal found that face or not: turning the head, which
 * takes the near end of a wall out of view and brings it back, changes
 * nothing of the rest. And the wall goes plain, and is cut again, as one. */
static void test_wall_by_position(void)
{
    static const int beside[4] = {0, 0, 0, 2};
    const void *mesh;
    float first_cut, z;
    int own[2], lowest;
    setup_shapes();
    r_fullbright.value = 1;
    xgl_detaildensity.value = 160;
    xgl_detailbuild.value = 0;
    memset(wall_edges, 0, sizeof(wall_edges));
    wall_edge_count = 1;
    wall_face(0, 0, 0, 128, 128, NULL);
    wall_face(1, 128, 0, 256, 128, beside);
    wall_world(2);
    assert(xgl_surfaces[0].wall == 0 && xgl_surfaces[1].wall == 0);
    assert(xgl_surfaces[0].wall_next == 1 && xgl_surfaces[1].wall_next == -1);
    /* Over the first face, which the traversal does not find: only the one
     * beside it, farther off, is in a leaf the view reaches. */
    wall_marks[0] = &wall_surfaces[1];
    test_leaves[1].nummarksurfaces = 1;
    r_origin[0] = r_origin[1] = 64; r_origin[2] = 200;
    own[0] = XGL_SurfaceShapeStep(&wall_surfaces[0], 200.0f * 200.0f);
    own[1] = XGL_SurfaceShapeStep(&wall_surfaces[1], 128.0f * 128.0f + 200.0f * 200.0f);
    assert(own[1] > 0 && own[0] > own[1]);
    begin_frame();
    assert(xgl_surfaces[1].shape_need == own[0] && xgl_surfaces[1].shape_step == own[0]);
    assert(xgl_surfaces[1].detail_frame == r_framecount && captured_count == xgl_surfaces[1].detail.count);
    assert(!xgl_surfaces[0].coarse.vertices && !xgl_surfaces[0].detail.vertices);
    mesh = xgl_surfaces[1].detail.vertices;
    /* Turning toward the near face: it is built, coarse and cut, and the
     * far one is as it was. */
    wall_marks[0] = &wall_surfaces[0]; wall_marks[1] = &wall_surfaces[1];
    test_leaves[1].nummarksurfaces = 2;
    begin_frame();
    assert(xgl_surfaces[0].shape_step == own[0] && xgl_surfaces[0].detail_frame == r_framecount);
    assert(xgl_surfaces[1].detail.vertices == mesh && xgl_surfaces[1].shape_step == own[0]);
    assert(profile_counts[XGL_PROFILE_WORLD_MESH_BUILDS] == 2);
    /* And away again. */
    wall_marks[0] = &wall_surfaces[1];
    test_leaves[1].nummarksurfaces = 1;
    begin_frame();
    assert(xgl_surfaces[1].detail.vertices == mesh && xgl_surfaces[1].detail_frame == r_framecount);
    assert(!profile_counts[XGL_PROFILE_WORLD_MESH_BUILDS]);
    /* Farther off than the far face would be cut on its own account, and
     * just nearer than the near one is first cut: the wall is cut. */
    for (z = 700; z > 100 && XGL_SurfaceShapeStep(&wall_surfaces[0], z * z) <= 0; z -= 1) {}
    first_cut = z;
    lowest = XGL_SurfaceShapeStep(&wall_surfaces[0], first_cut * first_cut);
    assert(first_cut > 200 && first_cut < 600 && lowest > 0);
    r_origin[2] = first_cut - 4;
    assert(XGL_SurfaceShapeStep(&wall_surfaces[1], 128.0f * 128.0f + r_origin[2] * r_origin[2]) == 0);
    begin_frame();
    assert(xgl_surfaces[1].shape_need == lowest && xgl_surfaces[1].shape_step == lowest);
    assert(captured_count > 6);
    /* The wall stays cut a margin beyond that, by the near face's distance. */
    r_origin[2] = first_cut + 40;
    begin_frame();
    assert(xgl_surfaces[1].shape_need == lowest && xgl_surfaces[1].detail_frame == r_framecount);
    /* Half as far again: plain, at once, and its cut mesh waits. */
    r_origin[2] = first_cut * 1.5f;
    begin_frame();
    assert(xgl_surfaces[1].shape_need == 0 && captured_count == 6);
    assert(XGL_SurfaceIsCut(&xgl_surfaces[1]) && xgl_surfaces[1].detail_frame != r_framecount);
    r_origin[2] = first_cut + 40;
    begin_frame();
    assert(xgl_surfaces[1].shape_need == 0 && captured_count == 6);
    /* Near enough again: cut as before, and nothing is built for it. */
    r_origin[2] = first_cut - 4;
    begin_frame();
    assert(xgl_surfaces[1].shape_need == lowest && captured_count > 6);
    assert(xgl_surfaces[1].detail_frame == r_framecount && !profile_counts[XGL_PROFILE_WORLD_MESH_BUILDS]);
    XGL_WorldShutdown();
}

/* A face that should be cut and has no cut mesh is built before any other
 * mesh this frame: a wall plain where it should be cut shows more than a
 * wall a step too coarse, or an ordinary one waiting for its detail. */
static void test_unbuilt_shaped_first(void)
{
    static texture_t ordinary;
    int i;
    setup_shapes();
    xgl_detaildensity.value = 160;
    memset(wall_edges, 0, sizeof(wall_edges));
    wall_edge_count = 1;
    wall_face(0, 0, 0, 128, 128, NULL);
    wall_face(1, 200, 0, 328, 128, NULL);
    /* The near face is of an ordinary texture with something to show. */
    ordinary = test_texture;
    ordinary.gl_texturenum = 2;
    wall_texinfo = test_texinfo;
    wall_texinfo.texture = &ordinary;
    wall_surfaces[0].texinfo = &wall_texinfo;
    shape_texels[1] = NULL; /* No texels to examine: no shapes. */
    pattern_material = 1;
    xgl_detailbuild.value = 16; /* One mesh a frame. */
    wall_world(2);
    r_origin[0] = r_origin[1] = 64; r_origin[2] = 100;
    assert(XGL_SurfaceShapeStep(&wall_surfaces[0], 100.0f * 100.0f) < 0);
    assert(XGL_SurfaceShapeStep(&wall_surfaces[1], 200.0f * 200.0f + 100.0f * 100.0f) > 0);
    begin_frame();
    /* The near face ranks first; the far one is built first. */
    assert(xgl_surfaces[0].bucket > xgl_surfaces[1].bucket);
    assert(XGL_SurfaceIsCut(&xgl_surfaces[1]) && xgl_surfaces[1].detail_frame == r_framecount);
    assert(!xgl_surfaces[0].detail.vertices);
    for (i = 0; i < 4 && !xgl_surfaces[0].detail.vertices; ++i) begin_frame();
    assert(xgl_surfaces[0].detail.vertices && XGL_SurfaceIsCut(&xgl_surfaces[1]));
    XGL_WorldShutdown();
}

/* A face that is cut stays cut until it is well beyond where it would first
 * be cut, and in range of detail as much longer: stepping back and forth
 * across either distance changes nothing. */
static void test_shape_margin(void)
{
    static model_t external;
    static msurface_t external_surface;
    xgl_surface_cache_t *face;
    entity_t entity;
    float first_cut, z;
    int i;
    setup_shapes();
    r_fullbright.value = 1;
    xgl_detaildensity.value = 160;
    xgl_detailbuild.value = 0;
    /* Where the wall is first cut, coming nearer. */
    for (z = 700; z > 100 && XGL_SurfaceShapeStep(&test_surface, z * z) <= 0; z -= 1) {}
    first_cut = z;
    assert(first_cut > 200 && first_cut < 600);
    r_origin[2] = first_cut + 40;
    begin_frame();
    assert(captured_count == 6 && !XGL_SurfaceIsCut(&xgl_surfaces[0]));
    r_origin[2] = first_cut - 4;
    begin_frame();
    assert(captured_count > 6 && XGL_SurfaceIsCut(&xgl_surfaces[0]));
    /* Back past that distance: still cut, at the lowest step that cuts. */
    r_origin[2] = first_cut + 40;
    begin_frame();
    assert(XGL_SurfaceShapeStep(&test_surface, r_origin[2] * r_origin[2]) == 0);
    assert(xgl_surfaces[0].shape_need > 0 && captured_count > 6);
    assert(xgl_surfaces[0].detail_frame == r_framecount);
    /* Half as far again and more: plain. */
    r_origin[2] = first_cut * 1.5f;
    begin_frame();
    assert(xgl_surfaces[0].shape_need == 0 && captured_count == 6);
    /* And plain it stays, coming back, until it is as near as at first. */
    r_origin[2] = first_cut + 40;
    begin_frame();
    assert(xgl_surfaces[0].shape_need == 0 && captured_count == 6);
    r_origin[2] = first_cut - 4;
    begin_frame();
    assert(captured_count > 6);
    /* The range of detail has the same margin for a face that is cut. The
     * face reaches about 90 units from its middle. */
    xgl_detaildistance.value = 250;
    xgl_shapereach.value = 1;
    assert(first_cut > 345);
    r_origin[2] = 330;
    begin_frame();
    assert(captured_count > 6 && xgl_surfaces[0].detail_frame == r_framecount);
    r_origin[2] = 400; /* Out of range for a plain face, in for a cut one. */
    begin_frame();
    assert(captured_count > 6 && xgl_surfaces[0].detail_frame == r_framecount);
    r_origin[2] = 460; /* Out of range for either. */
    begin_frame();
    assert(captured_count == 6);
    r_origin[2] = 400;
    begin_frame();
    assert(captured_count == 6);
    r_origin[2] = 330;
    begin_frame();
    assert(captured_count > 6);
    /* A box drawn as an entity is a wall to itself, with the same margin
     * between cut and plain; and once plain it is drawn plain at once, its
     * cut mesh kept for when it is wanted again. It is first cut from
     * farther off than a wall of the same texture is: about twice as far. */
    xgl_detaildistance.value = 768;
    xgl_detailbuild.value = 128;
    external = test_model; external_surface = test_surface;
    external.surfaces = &external_surface;
    memset(&entity, 0, sizeof(entity));
    entity.model = &external;
    for (z = 1500; z > 100 && XGL_ShapeStep(XGL_SurfaceShapes(&test_surface), z * z, XGL_SHAPED_BOXES) <= 0; z -= 1) {}
    assert(z > 1.6f * first_cut && z < 2.4f * first_cut);
    first_cut = z;
    for (i = 0; i < 6; ++i) {
        static const float back[6] = {40, -4, 40, 0, 40, -4};
        r_origin[2] = back[i] ? first_cut + back[i] : first_cut * 1.5f;
        begin_frame();
        memset(profile_counts, 0, sizeof(profile_counts));
        captured_count = 0;
        XGL_DrawBrushModel(&entity);
        face = XGL_BrushModelFace(&external, &external_surface);
        assert(face);
        /* Plain; cut; kept cut; plain; plain; cut again, and nothing built. */
        if (i == 1 || i == 2 || i == 5) assert(captured_count > 6 && XGL_SurfaceIsCut(face));
        else assert(captured_count == 6);
        if (i >= 3) assert(XGL_SurfaceIsCut(face) && !profile_counts[XGL_PROFILE_WORLD_MESH_BUILDS]);
    }
    XGL_WorldShutdown();
}

/* A wall of a texture with shapes that is too far off for any cut is drawn
 * as a wall with no shapes is: within the ordinary range of detail, and
 * where it is large enough on the screen to be given any, it has the
 * ordinary finer mesh. What it was cut into gives way to that, at once; out
 * in the ring that only walls cut along shapes have, and where it is too
 * small, its plain mesh serves and the cut one waits. */
static void test_shaped_wall_too_far(void)
{
    static model_t door;
    entity_t entity;
    const void *kept;
    float first_cut, z;
    int plain, calls;
    setup_shapes();
    r_fullbright.value = 1;
    xgl_detaildensity.value = 160;
    xgl_detaildistance.value = 768;
    xgl_shapereach.value = 1.25f;
    /* Something for the ordinary mesh to show: a dark disc in each repeat. */
    pattern_material = 1;
    for (z = 700; z > 100 && XGL_SurfaceShapeStep(&test_surface, z * z) <= 0; z -= 1) {}
    first_cut = z;
    assert(first_cut > 350 && first_cut < 420);
    /* Too far for any cut, and wanting ten triangles or so. */
    r_origin[2] = 500;
    begin_frame();
    assert(xgl_surfaces[0].shape_need == 0 && !XGL_SurfaceIsCut(&xgl_surfaces[0]));
    assert(captured_count > 6 && xgl_surfaces[0].detail.vertices && !xgl_surfaces[0].shape_step);
    assert(xgl_surfaces[0].detail_frame == r_framecount && captured_count == xgl_surfaces[0].detail.count);
    assert(profile_counts[XGL_PROFILE_WORLD_DETAIL_SURFACES] == 1);
    assert(!profile_counts[XGL_PROFILE_WORLD_SHAPE_SURFACES] && box_calls > 0);
    assert(fabs(captured_area() - 128.0f * 128.0f) < 2);
    plain = captured_count;
    /* Near enough, it is cut, and its pieces have their colors from the
     * division: nothing more is sampled for them. */
    r_origin[2] = 300;
    calls = box_calls;
    begin_frame();
    assert(XGL_SurfaceIsCut(&xgl_surfaces[0]) && xgl_surfaces[0].detail_frame == r_framecount);
    assert(profile_counts[XGL_PROFILE_WORLD_SHAPE_SURFACES] == 1 && box_calls == calls);
    assert(profile_counts[XGL_PROFILE_WORLD_MESH_BUILDS] == 1);
    /* Past the margin it is plain at once: nothing drawn is in pieces, and
     * the ordinary mesh is back in the very frame, building not being
     * limited here. */
    r_origin[2] = 560;
    begin_frame();
    assert(xgl_surfaces[0].shape_need == 0 && !XGL_SurfaceIsCut(&xgl_surfaces[0]));
    assert(!profile_counts[XGL_PROFILE_WORLD_SHAPE_SURFACES]);
    assert(profile_counts[XGL_PROFILE_WORLD_MESH_BUILDS] == 1 && captured_count > 6);
    assert(xgl_surfaces[0].detail.vertices && !xgl_surfaces[0].shape_step);
    assert(plain > 6);
    /* Farther still it is too small for any finer mesh: the plain one
     * serves, and the cut one waits. */
    r_origin[2] = 300;
    begin_frame();
    assert(XGL_SurfaceIsCut(&xgl_surfaces[0]));
    kept = xgl_surfaces[0].detail.vertices;
    r_origin[2] = 600;
    begin_frame();
    assert(xgl_surfaces[0].shape_need == 0 && captured_count == 6);
    assert(XGL_SurfaceIsCut(&xgl_surfaces[0]) && xgl_surfaces[0].detail.vertices == kept);
    assert(xgl_surfaces[0].detail_frame != r_framecount);
    /* Out in the ring beyond the ordinary range likewise. The range is 300
     * here and the face reaches 90 from its middle; cut walls have three
     * times the range. */
    xgl_detaildistance.value = 300;
    xgl_shapereach.value = 3;
    r_origin[2] = 300;
    begin_frame();
    assert(XGL_SurfaceIsCut(&xgl_surfaces[0]));
    kept = xgl_surfaces[0].detail.vertices;
    r_origin[2] = 560;
    begin_frame();
    assert(xgl_surfaces[0].shape_need == 0 && captured_count == 6);
    assert(XGL_SurfaceIsCut(&xgl_surfaces[0]) && xgl_surfaces[0].detail.vertices == kept);
    r_origin[2] = 300;
    begin_frame();
    assert(XGL_SurfaceIsCut(&xgl_surfaces[0]) && !profile_counts[XGL_PROFILE_WORLD_MESH_BUILDS]);
    /* And within the ordinary range of 390, fresh from a new map: the
     * ordinary mesh at 388, where the wall is not yet cut, and none
     * beyond. */
    XGL_WorldNewMap();
    r_origin[2] = first_cut + 3;
    assert(r_origin[2] < 390);
    begin_frame();
    assert(xgl_surfaces[0].shape_need == 0 && captured_count > 6 && !XGL_SurfaceIsCut(&xgl_surfaces[0]));
    XGL_WorldNewMap();
    r_origin[2] = 395;
    begin_frame();
    assert(xgl_surfaces[0].shape_need == 0 && captured_count == 6 && !xgl_surfaces[0].detail.vertices);
    XGL_WorldShutdown();

    /* Two walls go plain in one frame, with building limited to a mesh a
     * frame. One has its ordinary mesh at once and the other only its
     * plain one until the next frame; what either was cut into is gone
     * from the first, and nothing drawn is in pieces. */
    setup_shapes();
    r_fullbright.value = 1;
    xgl_detaildensity.value = 160;
    xgl_detaildistance.value = 768;
    xgl_shapereach.value = 1.25f;
    pattern_material = 1;
    memset(wall_edges, 0, sizeof(wall_edges));
    wall_edge_count = 1;
    wall_face(0, 0, 0, 128, 128, NULL);
    wall_face(1, 256, 0, 384, 128, NULL);
    wall_world(2);
    r_origin[0] = 192; r_origin[1] = 64; r_origin[2] = 300;
    begin_frame();
    assert(XGL_SurfaceIsCut(&xgl_surfaces[0]) && XGL_SurfaceIsCut(&xgl_surfaces[1]));
    xgl_detailbuild.value = 16;
    r_origin[2] = 540;
    begin_frame();
    assert(!XGL_SurfaceIsCut(&xgl_surfaces[0]) && !XGL_SurfaceIsCut(&xgl_surfaces[1]));
    assert(!profile_counts[XGL_PROFILE_WORLD_SHAPE_SURFACES]);
    assert(profile_counts[XGL_PROFILE_WORLD_MESH_BUILDS] == 1);
    assert(!xgl_surfaces[0].detail.vertices != !xgl_surfaces[1].detail.vertices);
    plain = captured_count;
    assert(plain > 12);
    begin_frame();
    assert(profile_counts[XGL_PROFILE_WORLD_MESH_BUILDS] == 1);
    assert(xgl_surfaces[0].detail.vertices && xgl_surfaces[1].detail.vertices && captured_count == 2 * (plain - 6));
    XGL_WorldShutdown();

    /* A door is drawn apart from the world, by its own distance, and is
     * treated the same way. The door is a second face of the map that no
     * leaf shows, set well away from the world's own. */
    setup_shapes();
    r_fullbright.value = 1;
    xgl_detaildensity.value = 160;
    xgl_detaildistance.value = 768;
    xgl_shapereach.value = 1.25f;
    pattern_material = 1;
    memset(wall_edges, 0, sizeof(wall_edges));
    wall_edge_count = 1;
    wall_face(0, 0, 0, 128, 128, NULL);
    wall_face(1, 0, 0, 128, 128, NULL);
    wall_world(2);
    test_leaves[1].nummarksurfaces = 1;
    door = test_model;
    door.firstmodelsurface = 1; door.nummodelsurfaces = 1;
    memset(&entity, 0, sizeof(entity));
    entity.model = &door;
    entity.origin[0] = 2000;
    r_origin[0] = 2064; r_origin[2] = 500;
    begin_frame();
    memset(profile_counts, 0, sizeof(profile_counts));
    captured_count = 0;
    XGL_DrawBrushModel(&entity);
    assert(captured_count > 6 && !XGL_SurfaceIsCut(&xgl_surfaces[1]) && xgl_surfaces[1].detail.vertices);
    assert(!profile_counts[XGL_PROFILE_WORLD_SHAPE_SURFACES]);
    r_origin[2] = 300;
    begin_frame();
    memset(profile_counts, 0, sizeof(profile_counts));
    captured_count = 0;
    XGL_DrawBrushModel(&entity);
    assert(captured_count > 6 && XGL_SurfaceIsCut(&xgl_surfaces[1]));
    assert(profile_counts[XGL_PROFILE_WORLD_SHAPE_SURFACES] == 1);
    r_origin[2] = 560;
    begin_frame();
    memset(profile_counts, 0, sizeof(profile_counts));
    captured_count = 0;
    XGL_DrawBrushModel(&entity);
    assert(captured_count > 6 && !XGL_SurfaceIsCut(&xgl_surfaces[1]));
    assert(!profile_counts[XGL_PROFILE_WORLD_SHAPE_SURFACES] && profile_counts[XGL_PROFILE_WORLD_MESH_BUILDS] == 1);
    /* Too small for a finer mesh: plain, and what it was cut into waits. */
    r_origin[2] = 300;
    begin_frame();
    XGL_DrawBrushModel(&entity);
    assert(XGL_SurfaceIsCut(&xgl_surfaces[1]));
    kept = xgl_surfaces[1].detail.vertices;
    r_origin[2] = 600;
    begin_frame();
    captured_count = 0;
    XGL_DrawBrushModel(&entity);
    assert(captured_count == 6 && XGL_SurfaceIsCut(&xgl_surfaces[1]) && xgl_surfaces[1].detail.vertices == kept);
    /* Beyond the ordinary range, in the ring: the same. */
    xgl_detaildistance.value = 300;
    xgl_shapereach.value = 3;
    r_origin[2] = 280;
    begin_frame();
    XGL_DrawBrushModel(&entity);
    assert(XGL_SurfaceIsCut(&xgl_surfaces[1]));
    kept = xgl_surfaces[1].detail.vertices;
    r_origin[2] = 560;
    begin_frame();
    captured_count = 0;
    XGL_DrawBrushModel(&entity);
    assert(captured_count == 6 && XGL_SurfaceIsCut(&xgl_surfaces[1]) && xgl_surfaces[1].detail.vertices == kept);
    XGL_WorldShutdown();
}

/* How far off the test face is first cut along shapes, as one of a kind.
 * The frame comes first: a changed setting is taken up when the world is
 * next drawn, and the steps worked out for the old settings then no longer
 * hold. */
static float first_cut_distance(int kind)
{
    xgl_shape_tree_t *tree;
    float z;
    begin_frame();
    tree = XGL_SurfaceShapes(&test_surface);
    assert(tree);
    for (z = 3000; z > 1 && XGL_ShapeStep(tree, z * z, kind) <= 0; z -= 1) {}
    return z;
}

/* The three settings that make more of walls cut along shapes: what a cut
 * must gain, how many pieces a wall is given for its distance, and how far
 * off it is cut at all. Each at 1 is the wall as the detail settings alone
 * would have it. */
static byte faint_image[64 * 64];
static void test_shape_settings(void)
{
    static model_t door, external;
    static msurface_t external_surface;
    xgl_shape_terms_t terms;
    xgl_shape_tree_t *tree;
    entity_t entity;
    float plain, half, wall, twice, box, worth, z;
    int x, y, finer;
    /* A faint panel: seen from far off, cutting round it gains less than
     * the detail settings ask of a split. */
    setup_world();
    for (y = 0; y < 64; ++y)
        for (x = 0; x < 64; ++x)
            faint_image[y * 64 + x] = (byte)(x >= 16 && x < 40 && y >= 12 && y < 44 ? 108 : 100);
    shape_texels[0] = faint_image;
    shape_width = shape_height = 64;
    test_texture.width = test_texture.height = 64;
    xgl_shapes.value = 1;
    xgl_detaildensity.value = 160;
    r_fullbright.value = 1;
    XGL_WorldNewMap();
    plain = first_cut_distance(XGL_SHAPED_WALLS);
    tree = XGL_SurfaceShapes(&test_surface);
    XGL_ShapeTerms(tree, 3, XGL_SHAPED_WALLS, &terms);
    worth = terms.worth;
    assert(worth > 0);
    /* Asked for half as much, it is cut from more than twice as far. */
    xgl_shapeworth.value = .5f;
    half = first_cut_distance(XGL_SHAPED_WALLS);
    XGL_ShapeTerms(tree, 3, XGL_SHAPED_WALLS, &terms);
    assert(fabs(terms.worth - worth / 2) < worth * .001f);
    assert(plain > 60 && plain < 160 && half > 2 * plain);
    /* What a cut must gain is judged where the wall is, however many
     * pieces it is given there: twice the pieces, or a box's four times,
     * bring this wall no cut that was not worth making. And the steps of a
     * wall and of a box are worked out apart: asking after the one leaves
     * the other's as they were. */
    xgl_shapeworth.value = 1;
    assert(first_cut_distance(XGL_SHAPED_WALLS) == plain);
    assert(first_cut_distance(XGL_SHAPED_BOXES) == plain);
    assert(first_cut_distance(XGL_SHAPED_WALLS) == plain);
    xgl_shapedensity.value = 2;
    assert(first_cut_distance(XGL_SHAPED_WALLS) == plain);
    xgl_shapedensity.value = 1;
    xgl_shapeworth.value = .5f;
    assert(first_cut_distance(XGL_SHAPED_WALLS) == half);
    /* Between the two distances the wall is cut at .5 and not at 1. */
    r_origin[2] = (plain + half) / 2;
    begin_frame();
    assert(captured_count > 6 && XGL_SurfaceIsCut(&xgl_surfaces[0]));
    assert(profile_counts[XGL_PROFILE_WORLD_SHAPE_SURFACES] == 1);
    xgl_shapeworth.value = 1;
    begin_frame();
    assert(!XGL_SurfaceIsCut(&xgl_surfaces[0]) && !profile_counts[XGL_PROFILE_WORLD_SHAPE_SURFACES]);
    /* The setting is kept between a sixteenth and four. */
    xgl_shapeworth.value = 0;
    begin_frame();
    XGL_ShapeTerms(tree, 3, XGL_SHAPED_WALLS, &terms);
    assert(fabs(terms.worth - worth / 16) < worth * .001f);
    xgl_shapeworth.value = 100;
    begin_frame();
    XGL_ShapeTerms(tree, 3, XGL_SHAPED_WALLS, &terms);
    assert(fabs(terms.worth - worth * 4) < worth * .004f);
    XGL_WorldShutdown();

    /* The pieces a wall is given. The panel in strong tones: every cut is
     * worth making, and only the count of pieces holds them back. */
    setup_shapes();
    r_fullbright.value = 1;
    xgl_detaildensity.value = 160;
    wall = first_cut_distance(XGL_SHAPED_WALLS);
    box = first_cut_distance(XGL_SHAPED_BOXES);
    tree = XGL_SurfaceShapes(&test_surface);
    xgl_shapedensity.value = 2;
    twice = first_cut_distance(XGL_SHAPED_WALLS);
    /* Twice the pieces is the same pieces from the square root of two times
     * as far. */
    assert(twice > 1.38f * wall && twice < 1.45f * wall);
    /* A box has four times the pieces whatever the walls have: it is first
     * cut from twice as far as a wall at 1, and as before with walls at 2. */
    assert(box > 1.95f * wall && box < 2.05f * wall);
    assert(first_cut_distance(XGL_SHAPED_BOXES) == box);
    /* With the walls at more than four, it has what they have. */
    xgl_shapedensity.value = 8;
    z = first_cut_distance(XGL_SHAPED_WALLS);
    assert(z > 2.7f * wall && first_cut_distance(XGL_SHAPED_BOXES) == z);
    /* The setting is kept between one and sixteen. */
    xgl_shapedensity.value = 0;
    assert(first_cut_distance(XGL_SHAPED_WALLS) == wall);
    xgl_shapedensity.value = 100;
    z = first_cut_distance(XGL_SHAPED_WALLS);
    assert(z > 3.9f * wall && z < 4.1f * wall);
    /* At every distance a wall at 2 is cut at least as finely as at 1. */
    finer = 0;
    for (z = 40; z < 600; z += 7) {
        xgl_shapedensity.value = 1;
        begin_frame();
        x = XGL_ShapeStep(tree, z * z, XGL_SHAPED_WALLS);
        xgl_shapedensity.value = 2;
        begin_frame();
        y = XGL_ShapeStep(tree, z * z, XGL_SHAPED_WALLS);
        assert(y >= x);
        finer += y > x;
    }
    assert(finer > 10);

    /* How far off. The detail range is 250 units and the face reaches about
     * 90 from its middle, so it is in range to 340; with twice the pieces
     * it would be cut to well beyond that, and the range is what stops it. */
    xgl_detaildistance.value = 250;
    xgl_shapereach.value = 1;
    assert(twice > 500);
    r_origin[2] = 360;
    XGL_WorldNewMap(); /* A wall that was cut is kept cut from farther off. */
    begin_frame();
    assert(captured_count == 6 && !xgl_surfaces[0].detail.vertices);
    /* At 1.25 it is in range to 250 * 1.25 + 90: about 403. */
    xgl_shapereach.value = 1.25f;
    begin_frame();
    assert(captured_count > 6 && XGL_SurfaceIsCut(&xgl_surfaces[0]));
    r_origin[2] = 395;
    XGL_WorldNewMap();
    begin_frame();
    assert(captured_count > 6 && XGL_SurfaceIsCut(&xgl_surfaces[0]));
    r_origin[2] = 412;
    XGL_WorldNewMap();
    begin_frame();
    assert(captured_count == 6 && !xgl_surfaces[0].detail.vertices);
    /* The setting is kept between one and four: at four, in range to 1090. */
    xgl_shapereach.value = 0;
    r_origin[2] = 360;
    begin_frame();
    assert(captured_count == 6 && !xgl_surfaces[0].detail.vertices);
    xgl_shapereach.value = 100;
    xgl_shapedensity.value = 16;
    r_origin[2] = 1080;
    begin_frame();
    assert(captured_count > 6 && XGL_SurfaceIsCut(&xgl_surfaces[0]));
    r_origin[2] = 1100;
    XGL_WorldNewMap();
    begin_frame();
    assert(captured_count == 6 && !xgl_surfaces[0].detail.vertices);
    /* A wall with no shapes has the detail range as it is: in the ring
     * beyond it no finer mesh is built for it, whatever it has to show. */
    xgl_shapereach.value = 1.25f;
    xgl_shapedensity.value = 2;
    xgl_shapes.value = 0;
    pattern_material = 1;
    r_origin[2] = 360;
    begin_frame();
    assert(captured_count == 6 && !xgl_surfaces[0].detail.vertices);
    r_origin[2] = 330;
    begin_frame();
    assert(captured_count > 6 && xgl_surfaces[0].detail.vertices);
    pattern_material = 0;
    xgl_shapes.value = 1;
    XGL_WorldShutdown();

    /* A door is a wall: its faces are drawn apart from the world's, by
     * their own distance, and have the walls' reach. The door here is a
     * second face of the map that no leaf shows. */
    setup_shapes();
    r_fullbright.value = 1;
    xgl_detaildensity.value = 160;
    xgl_shapedensity.value = 2;
    xgl_detaildistance.value = 250;
    xgl_shapereach.value = 1;
    memset(wall_edges, 0, sizeof(wall_edges));
    wall_edge_count = 1;
    wall_face(0, 0, 0, 128, 128, NULL);
    wall_face(1, 0, 0, 128, 128, NULL);
    wall_world(2);
    test_leaves[1].nummarksurfaces = 1;
    door = test_model;
    door.firstmodelsurface = 1; door.nummodelsurfaces = 1;
    memset(&entity, 0, sizeof(entity));
    entity.model = &door;
    entity.origin[0] = 400; /* Well away from the world's own face. */
    r_origin[0] = 464; r_origin[2] = 300;
    begin_frame();
    captured_count = 0;
    XGL_DrawBrushModel(&entity);
    assert(captured_count == 6 && !XGL_SurfaceIsCut(&xgl_surfaces[1]));
    xgl_shapereach.value = 1.25f; /* In range to 312. */
    begin_frame();
    captured_count = 0;
    XGL_DrawBrushModel(&entity);
    assert(captured_count > 6 && XGL_SurfaceIsCut(&xgl_surfaces[1]));
    r_origin[2] = 320;
    XGL_WorldNewMap();
    begin_frame();
    captured_count = 0;
    XGL_DrawBrushModel(&entity);
    assert(captured_count == 6 && !XGL_SurfaceIsCut(&xgl_surfaces[1]));
    /* A door with no shapes has the detail range as it is, whatever it has
     * to show: plain at 300, the finer mesh at 240. */
    xgl_shapes.value = 0;
    pattern_material = 1;
    r_origin[2] = 300;
    begin_frame();
    captured_count = 0;
    XGL_DrawBrushModel(&entity);
    assert(captured_count == 6 && !xgl_surfaces[1].detail.vertices);
    r_origin[2] = 240;
    begin_frame();
    captured_count = 0;
    XGL_DrawBrushModel(&entity);
    assert(captured_count > 6 && xgl_surfaces[1].detail.vertices);
    pattern_material = 0;
    xgl_shapes.value = 1;
    /* A box has twice the detail range whatever the walls have, and never
     * less than they have. */
    external = test_model; external_surface = test_surface;
    external.surfaces = &external_surface;
    external.numsurfaces = external.nummodelsurfaces = 1;
    entity.model = &external;
    xgl_shapereach.value = 1;
    r_origin[2] = 480;
    begin_frame();
    captured_count = 0;
    XGL_DrawBrushModel(&entity);
    assert(captured_count > 6 && XGL_SurfaceIsCut(XGL_BrushModelFace(&external, &external_surface)));
    r_origin[2] = 520;
    XGL_WorldNewMap();
    begin_frame();
    captured_count = 0;
    XGL_DrawBrushModel(&entity);
    assert(captured_count == 6);
    xgl_shapereach.value = 3; /* In range to 750. */
    begin_frame();
    captured_count = 0;
    XGL_DrawBrushModel(&entity);
    assert(captured_count > 6 && XGL_SurfaceIsCut(XGL_BrushModelFace(&external, &external_surface)));
    XGL_WorldShutdown();
}

/* The boxes of health and ammunition are built and drawn from allowances
 * of their own: they neither wait behind the walls of the room nor are left
 * plain when the walls have spent theirs, and they take nothing from the
 * walls. A door is a wall, and has the walls' allowances. */
static int draw_brush(entity_t *entity)
{
    captured_count = 0;
    XGL_DrawBrushModel(entity);
    return captured_count / 3;
}

static void test_box_allowances(void)
{
    static model_t boxes[2], door;
    static msurface_t box_surfaces[2];
    entity_t box_entity[2], door_entity;
    xgl_surface_cache_t *face[2];
    int i, triangles, used, built;
    setup_shapes();
    r_fullbright.value = 1;
    xgl_detaildensity.value = 160;
    memset(wall_edges, 0, sizeof(wall_edges));
    wall_edge_count = 1;
    wall_face(0, 0, 0, 128, 128, NULL);
    wall_face(1, 0, 0, 128, 128, NULL); /* The door's: no leaf shows it. */
    wall_world(2);
    test_leaves[1].nummarksurfaces = 1;
    door = test_model;
    door.firstmodelsurface = 1; door.nummodelsurfaces = 1;
    memset(&door_entity, 0, sizeof(door_entity));
    door_entity.model = &door;
    for (i = 0; i < 2; ++i) {
        boxes[i] = test_model; box_surfaces[i] = wall_surfaces[0];
        boxes[i].surfaces = &box_surfaces[i];
        boxes[i].numsurfaces = boxes[i].nummodelsurfaces = 1;
        memset(&box_entity[i], 0, sizeof(box_entity[i]));
        box_entity[i].model = &boxes[i];
    }
    r_origin[2] = 60;
    /* Building: one mesh a frame for the walls, and one for the boxes. The
     * wall takes the walls'; the first box is built all the same, the
     * second waits for the next frame, and so does the door. */
    xgl_detailbuild.value = 16;
    begin_frame();
    assert(XGL_SurfaceIsCut(&xgl_surfaces[0]) && xgl_detail_built >= 16 && !xgl_box_built);
    built = xgl_detail_built;
    triangles = draw_brush(&box_entity[0]);
    face[0] = XGL_BrushModelFace(&boxes[0], &box_surfaces[0]);
    assert(triangles > 2 && XGL_SurfaceIsCut(face[0]));
    assert(xgl_detail_built == built && xgl_box_built >= 8);
    assert(draw_brush(&box_entity[1]) == 2);
    face[1] = XGL_BrushModelFace(&boxes[1], &box_surfaces[1]);
    assert(!XGL_SurfaceIsCut(face[1]));
    assert(draw_brush(&door_entity) == 2 && !XGL_SurfaceIsCut(&xgl_surfaces[1]));
    begin_frame();
    assert(!xgl_detail_built && !xgl_box_built);
    assert(draw_brush(&box_entity[0]) == triangles && !xgl_box_built);
    assert(draw_brush(&box_entity[1]) == triangles && XGL_SurfaceIsCut(face[1]));
    built = xgl_box_built;
    assert(built >= 8 && !xgl_detail_built);
    assert(draw_brush(&door_entity) == triangles && XGL_SurfaceIsCut(&xgl_surfaces[1]));
    assert(xgl_detail_built >= 16 && xgl_box_built == built);
    /* The boxes' is half the walls': with the walls allowed one and a half
     * times what a box's face comes to, the second box still waits. */
    xgl_detailbuild.value = built * 1.5f;
    XGL_WorldNewMap();
    begin_frame();
    assert(draw_brush(&box_entity[0]) == triangles && xgl_box_built == built);
    assert(draw_brush(&box_entity[1]) == 2 && xgl_box_built == built);
    assert(draw_brush(&door_entity) == triangles);
    /* And with the walls allowed three times that, both are built. */
    xgl_detailbuild.value = built * 3.0f;
    XGL_WorldNewMap();
    begin_frame();
    assert(draw_brush(&box_entity[0]) == triangles && xgl_box_built == built);
    assert(draw_brush(&box_entity[1]) == triangles && xgl_box_built == 2 * built);
    /* Drawing: the boxes have a quarter of the walls' triangles to
     * themselves. Here that is just one box's worth: the first is drawn
     * cut though the walls have spent all of theirs, the second plain, and
     * the door plain. Nothing is taken from the walls'. */
    xgl_detailbuild.value = 0;
    xgl_detailtris.value = (float)(4 * triangles);
    begin_frame();
    assert(!xgl_box_used);
    xgl_detail_used = used = 8 * triangles;
    assert(draw_brush(&box_entity[0]) == triangles && xgl_box_used == triangles);
    assert(draw_brush(&box_entity[1]) == 2 && xgl_box_used == triangles);
    assert(draw_brush(&door_entity) == 2);
    assert(xgl_detail_used == used);
    /* Each frame has the allowance afresh, and what the door takes is the
     * walls'. */
    begin_frame();
    used = xgl_detail_used;
    assert(used == triangles && !xgl_box_used);
    assert(draw_brush(&box_entity[1]) == triangles && xgl_detail_used == used);
    assert(draw_brush(&door_entity) == triangles && xgl_detail_used == used + triangles);
    assert(xgl_box_used == triangles);
    /* With less than one box's worth a box is drawn plain. */
    xgl_detailtris.value = (float)(4 * triangles - 4);
    begin_frame();
    assert(draw_brush(&box_entity[0]) == 2 && !xgl_box_used);
    XGL_WorldShutdown();
}

/* A wall of a small texture is given pieces, and weighs a cut, as a wall of
 * the same picture at full size would be: a sign 32 texels square has as
 * much to show as a panel of 64. */
static byte small_shape_image[32 * 32];
/* A box too far off for any cut is left as it is, though it is within the
 * ordinary range and large enough for a finer mesh. Its meshes are those of
 * every box of its model: a near one is cut, and a far one must not take
 * what the near one is drawn from. The texture is the faint panel, which is
 * cut only from close by. */
static void test_box_too_far(void)
{
    static model_t box;
    static msurface_t box_surface;
    entity_t near_box, far_box;
    xgl_surface_cache_t *face;
    const void *kept;
    float plain;
    int x, y, triangles;
    setup_world();
    for (y = 0; y < 64; ++y)
        for (x = 0; x < 64; ++x)
            faint_image[y * 64 + x] = (byte)(x >= 16 && x < 40 && y >= 12 && y < 44 ? 108 : 100);
    shape_texels[0] = faint_image;
    shape_width = shape_height = 64;
    test_texture.width = test_texture.height = 64;
    xgl_shapes.value = 1;
    xgl_detaildensity.value = 160;
    r_fullbright.value = 1;
    /* Something for an ordinary finer mesh to show, were one built. */
    pattern_material = 1;
    XGL_WorldNewMap();
    plain = first_cut_distance(XGL_SHAPED_BOXES);
    assert(plain > 60 && plain < 160);
    box = test_model; box_surface = test_surface;
    box.surfaces = &box_surface;
    box.numsurfaces = box.nummodelsurfaces = 1;
    memset(&near_box, 0, sizeof(near_box));
    near_box.model = &box;
    far_box = near_box;
    far_box.origin[0] = 400;
    r_origin[2] = 50;
    begin_frame();
    triangles = draw_brush(&near_box);
    face = XGL_BrushModelFace(&box, &box_surface);
    assert(triangles > 2 && XGL_SurfaceIsCut(face));
    kept = face->detail.vertices;
    /* The far one, 400 off: in range, wanting sixteen triangles, and plain. */
    assert(XGL_DetailWant(face->area, 400.0f * 400.0f) >= XGL_DETAIL_WANT_MIN);
    assert(draw_brush(&far_box) == 2);
    assert(XGL_SurfaceIsCut(face) && face->detail.vertices == kept);
    /* And so on, frame after frame, with nothing built. */
    begin_frame();
    assert(draw_brush(&near_box) == triangles);
    assert(draw_brush(&far_box) == 2);
    assert(draw_brush(&near_box) == triangles);
    assert(XGL_SurfaceIsCut(face) && face->detail.vertices == kept);
    assert(!profile_counts[XGL_PROFILE_WORLD_MESH_BUILDS]);
    XGL_WorldShutdown();
}

static void test_small_shape_distance(void)
{
    xgl_shape_tree_t *tree;
    xgl_shape_terms_t full, small;
    int x, y, step, full_area, near_triangles;
    setup_shapes();
    xgl_detaildensity.value = 160;
    tree = XGL_SurfaceShapes(&test_surface);
    assert(tree && tree->width == 64 && tree->area == 64 * 64);
    full_area = tree->area;
    step = XGL_ShapeStep(tree, 250.0f * 250.0f, XGL_SHAPED_WALLS);
    assert(step > 0);
    XGL_ShapeTerms(tree, step, XGL_SHAPED_WALLS, &full);
    XGL_WorldShutdown();
    /* The same picture, half the size. */
    setup_world();
    for (y = 0; y < 32; ++y)
        for (x = 0; x < 32; ++x) small_shape_image[y * 32 + x] = (byte)shape_picture(0, 2 * x, 2 * y);
    shape_texels[0] = small_shape_image; shape_texels[1] = NULL;
    shape_width = shape_height = 32;
    test_texture.width = test_texture.height = 32;
    xgl_shapes.value = 1;
    XGL_WorldNewMap();
    r_fullbright.value = 1;
    xgl_detaildensity.value = 160;
    tree = XGL_SurfaceShapes(&test_surface);
    assert(tree && tree->width == 32 && tree->height == 32 && tree->area == full_area);
    /* By its own texels a repeat would have less than two pieces from 250
     * units and the wall would be plain. It is cut. */
    assert(32 * 32 * xgl_detaildensity.value / ((250.0f * 250.0f + 64) * XGL_SHAPE_PER_PIECE) < 2);
    assert(XGL_ShapeStep(tree, 250.0f * 250.0f, XGL_SHAPED_WALLS) > 0);
    /* The same step asks as much of where a cut comes in the order and of
     * how wide a part must be, which is a matter of pixels; and a quarter
     * of the gain, there being a quarter of the texels to gain it among. */
    XGL_ShapeTerms(tree, step, XGL_SHAPED_WALLS, &small);
    assert(small.most == full.most && small.thin == full.thin);
    assert(fabs(small.worth * 4 - full.worth) <= 1e-4f * full.worth);
    r_origin[2] = 700;
    begin_frame();
    assert(xgl_surfaces[0].shape_need == 0 && captured_count == 6);
    r_origin[2] = 250;
    begin_frame();
    assert(xgl_surfaces[0].shape_need > 0 && xgl_surfaces[0].shape_step == xgl_surfaces[0].shape_need);
    assert(captured_count > 6 && xgl_surfaces[0].detail.count == captured_count);
    assert(fabs(captured_area() - 128.0f * 128.0f) < 2);
    near_triangles = captured_count / 3;
    r_origin[2] = 60;
    begin_frame();
    assert(captured_count / 3 >= near_triangles);
    assert(fabs(captured_area() - 128.0f * 128.0f) < 2);
    XGL_WorldShutdown();
}

/* A leaf is tested against the view by its box, and all its faces are
 * marked when it reaches in. A face that lies wholly outside the view is
 * then left out of the frame: not drawn, colored, lit or animated. It is
 * still made ready, so that turning toward it finds its mesh built. */
static void test_faces_outside_view(void)
{
    int i, builds, triangles;
    setup_world();
    xgl_subdivide.value = 256;
    pattern_material = 1; /* A dark disc: the face has a detailed mesh. */
    /* The node and its leaves reach far beyond the face, into any view. */
    for (i = 0; i < 3; ++i) {
        test_node.minmaxs[i] = -2048; test_node.minmaxs[3 + i] = 2048;
        test_leaves[1].minmaxs[i] = test_leaves[2].minmaxs[i] = -2048;
        test_leaves[1].minmaxs[3 + i] = test_leaves[2].minmaxs[3 + i] = 2048;
    }
    /* Standing back from the face and looking away from it. */
    r_origin[0] = -200; r_origin[1] = 64; r_origin[2] = 32;
    set_view(-1, 0, 0, 0, 1, 0, 0, 0, 1);
    begin_frame();
    assert(captured_count == 0 && captured_calls == 0);
    assert(profile_counts[XGL_PROFILE_WORLD_HIDDEN_SURFACES] == 1);
    assert(!profile_counts[XGL_PROFILE_WORLD_CACHED_SURFACES]);
    assert(!profile_counts[XGL_PROFILE_WORLD_COLOR_HITS] && !profile_counts[XGL_PROFILE_WORLD_COLOR_UPDATES]);
    assert(!profile_counts[XGL_PROFILE_WORLD_DETAIL_SURFACES]);
    /* No light is switched on for a wall that is not drawn. */
    assert(!used_lights && !profile_counts[XGL_PROFILE_WORLD_LIT_SURFACES]);
    /* It took nothing from the allowance, but its meshes are built. */
    assert(!xgl_detail_used && xgl_surfaces[0].detail_frame != r_framecount);
    assert(xgl_surfaces[0].coarse.vertices && xgl_surfaces[0].detail.vertices);
    assert(xgl_surfaces[0].detail_used == r_framecount);
    builds = (int)profile_counts[XGL_PROFILE_WORLD_MESH_BUILDS];
    assert(builds == 2);
    triangles = xgl_surfaces[0].detail.count / 3;
    /* Turning round: it is drawn at once, in detail, and nothing is built. */
    set_view(1, 0, 0, 0, -1, 0, 0, 0, 1);
    begin_frame();
    assert(captured_count == triangles * 3 && triangles > 40);
    assert(!profile_counts[XGL_PROFILE_WORLD_HIDDEN_SURFACES]);
    assert(!profile_counts[XGL_PROFILE_WORLD_MESH_BUILDS]);
    assert(profile_counts[XGL_PROFILE_WORLD_DETAIL_SURFACES] == 1 && xgl_detail_used == triangles);
    assert(used_lights == 1);
    /* And away again. */
    set_view(-1, 0, 0, 0, 1, 0, 0, 0, 1);
    begin_frame();
    assert(captured_count == 0 && !xgl_detail_used && !used_lights);
    /* A face the edge of the view crosses is drawn whole. Standing over
     * the face and looking level, only its far part is below the view. */
    r_origin[0] = 64;
    set_view(1, 0, 0, 0, -1, 0, 0, 0, 1);
    begin_frame();
    assert(captured_count == triangles * 3 && !profile_counts[XGL_PROFILE_WORLD_HIDDEN_SURFACES]);
    /* Looking straight up from there, every corner is behind, but no one
     * plane of the view has the whole box beyond it: such a face is drawn,
     * as it always was. */
    set_view(0, 0, 1, 0, -1, 0, -1, 0, 0);
    begin_frame();
    assert(captured_count == triangles * 3);
    /* A node wholly inside the view has no face tested at all. */
    r_origin[0] = -200;
    set_view(1, 0, 0, 0, -1, 0, 0, 0, 1);
    for (i = 0; i < 3; ++i) { test_node.minmaxs[i] = 0; test_node.minmaxs[3 + i] = 128; }
    test_node.minmaxs[5] = 0;
    xgl_surfaces[0].bounds[0][0] = xgl_surfaces[0].bounds[1][0] = -5000; /* Would be hidden if asked. */
    begin_frame();
    assert(captured_count == triangles * 3);
    XGL_WorldShutdown();

    /* Water outside the view is not animated; in view it is. */
    setup_world();
    test_surface.flags = SURF_DRAWTURB;
    for (i = 0; i < 3; ++i) {
        test_node.minmaxs[i] = -2048; test_node.minmaxs[3 + i] = 2048;
        test_leaves[1].minmaxs[i] = test_leaves[2].minmaxs[i] = -2048;
        test_leaves[1].minmaxs[3 + i] = test_leaves[2].minmaxs[3 + i] = 2048;
    }
    r_origin[0] = -200; r_origin[1] = 64; r_origin[2] = 32;
    set_view(-1, 0, 0, 0, 1, 0, 0, 0, 1);
    begin_frame();
    assert(captured_count == 0 && !profile_counts[XGL_PROFILE_WORLD_ANIMATED_VERTICES]);
    assert(profile_counts[XGL_PROFILE_WORLD_HIDDEN_SURFACES] == 1);
    /* Its finer grid is ready all the same. */
    assert(xgl_surfaces[0].detail.vertices && xgl_surfaces[0].detail_frame != r_framecount);
    set_view(1, 0, 0, 0, -1, 0, 0, 0, 1);
    begin_frame();
    assert(captured_count == xgl_surfaces[0].detail.count && captured_count > 6);
    assert(profile_counts[XGL_PROFILE_WORLD_ANIMATED_VERTICES] == (unsigned long)captured_count);
    assert(!profile_counts[XGL_PROFILE_WORLD_MESH_BUILDS]);
    XGL_WorldShutdown();
}

/* A map that has the textures of the one before does not examine them
 * again; a texture loaded with other texels is examined; and the going
 * map's leftover materials are released each time a map has loaded. */
static void test_shape_map_change(void)
{
    static model_t box;
    static msurface_t box_surface;
    static mtexinfo_t box_texinfo;
    static texture_t box_texture;
    int sweeps, triangles, special;
    setup_shapes();
    assert(texel_calls == 1);
    r_fullbright.value = 1;
    begin_frame();
    triangles = check_shape_frame(0, 0);
    /* The same map again, as after a death. */
    sweeps = texture_sweeps;
    printed[0] = 0;
    XGL_WorldFlush();
    XGL_WorldNewMap();
    assert(texture_sweeps == sweeps + 1);
    assert(texel_calls == 1 && !strstr(printed, "examined for shapes"));
    begin_frame();
    assert(check_shape_frame(0, 0) == triangles);
    /* Another map, whose texture of that name is another picture. */
    shape_texels[0] = shape_images[1];
    ++texture_revision;
    printed[0] = 0;
    XGL_WorldFlush();
    XGL_WorldNewMap();
    assert(texel_calls == 2);
    assert(strstr(printed, "XGL: wall textures examined for shapes: 1 in 0.5 s, 1 with shapes\n"));
    begin_frame();
    check_shape_frame(1, 0);
    XGL_WorldShutdown();

    /* The textures of the boxes and the other models built as maps are
     * examined with the map's own, as work a second processor may share:
     * here a box whose one texture the map has not. */
    setup_shapes();
    assert(texel_calls == 1 && share_calls == 1);
    box = test_model; box_surface = test_surface;
    box_texture = test_texture; box_texture.gl_texturenum = 2;
    box_texinfo = test_texinfo; box_texinfo.texture = &box_texture;
    box_surface.texinfo = &box_texinfo;
    box.surfaces = &box_surface;
    box.numsurfaces = box.nummodelsurfaces = 1;
    box.type = mod_brush;
    strcpy(box.name, "maps/b_test.bsp");
    cl.model_precache[1] = &box;
    printed[0] = 0;
    XGL_WorldNewMap();
    assert(texel_calls == 2 && share_calls == 2);
    assert(strstr(printed, "XGL: wall textures examined for shapes: 1 in 0.5 s, 1 with shapes\n"));
    /* One of the map's own doors is among the map's faces, and is not gone
     * through again. */
    ++texture_revision;
    strcpy(box.name, "*1");
    printed[0] = 0;
    XGL_WorldFlush();
    XGL_WorldNewMap();
    assert(texel_calls == 3 && share_calls == 3);
    assert(strstr(printed, "XGL: wall textures examined for shapes: 1 in 0.5 s, 1 with shapes\n"));
    XGL_WorldShutdown();

    /* Water and sky are never cut along shapes: their textures are not
     * examined, in that pass or after. */
    for (special = 0; special < 2; ++special) {
        setup_shapes();
        test_surface.flags = special ? SURF_DRAWSKY : SURF_DRAWTURB;
        ++texture_revision;
        texel_calls = share_calls = 0;
        printed[0] = 0;
        XGL_WorldFlush();
        XGL_WorldNewMap();
        assert(!texel_calls && !share_calls && !strstr(printed, "examined for shapes"));
        XGL_WorldShutdown();
    }
}

static void test_shape_animation(void)
{
    int triangles;
    setup_shapes();
    r_fullbright.value = 1;
    /* Two frames with the same shapes in other tones. */
    shape_frame = test_texture;
    shape_frame.gl_texturenum = 2;
    test_texture.anim_total = shape_frame.anim_total = 2;
    test_texture.anim_min = 0; test_texture.anim_max = 1; test_texture.anim_next = &shape_frame;
    shape_frame.anim_min = 1; shape_frame.anim_max = 2; shape_frame.anim_next = &test_texture;
    /* The first is known from the map before; only the other is examined,
     * and here it is the worker, with its own copy of the examination, that
     * examines it. What it finds serves as what the main thread found. */
    share_seconds = 1;
    XGL_WorldNewMap();
    share_seconds = 0;
    assert(texel_calls == 2 && share_calls == 2);
    cl.time = 0;
    begin_frame();
    triangles = check_shape_frame(0, 0);
    /* The wall keeps its mesh as the texture changes: every piece takes
     * the new frame's color, and nothing is built or sampled. */
    cl.time = .1;
    begin_frame();
    assert(check_shape_frame(1, 0) == triangles);
    assert(!profile_counts[XGL_PROFILE_WORLD_MESH_BUILDS]);
    assert(profile_counts[XGL_PROFILE_WORLD_COLOR_UPDATES] == 1);
    cl.time = .2;
    begin_frame();
    assert(check_shape_frame(0, 0) == triangles);
    assert(!profile_counts[XGL_PROFILE_WORLD_MESH_BUILDS] && !box_calls);
    XGL_WorldShutdown();
}

/* A piece's color runs across it as its part of the texture does. Three
 * pictures, 64 texels square: the panel with its tone climbing two levels a
 * texel from left to right, and the strip's climbing faintly along its
 * length; the same with the tone falling down the panel instead, another
 * frame of it; and the strip alone. */
static byte run_images[3][64 * 64];
static int run_picture(int image, int x, int y)
{
    x &= 63; y &= 63;
    if (y >= 52 && y < 56) return 150 + x * 12 / 64;
    if (image < 2 && x >= 16 && x < 40 && y >= 12 && y < 44)
        return image ? 104 - 2 * (y - 12) : 40 + 2 * (x - 16);
    return 200;
}

static void setup_runs(int image)
{
    int i, x, y;
    setup_world();
    for (i = 0; i < 3; ++i)
        for (y = 0; y < 64; ++y)
            for (x = 0; x < 64; ++x) run_images[i][y * 64 + x] = (byte)run_picture(i, x, y);
    shape_texels[0] = run_images[image]; shape_texels[1] = run_images[1];
    shape_width = shape_height = 64;
    test_texture.width = test_texture.height = 64;
    xgl_shapes.value = 1;
    r_fullbright.value = 1;
    XGL_WorldNewMap();
}

/* How far what was drawn is from a picture, in levels of 255: at every
 * corner of every triangle, against the texel just inside the triangle
 * from that corner. The worst in the panel, the worst anywhere, and the
 * mean; and how many triangles are not of one color. */
static void run_errors(int image, float *panel, float *worst, float *mean, int *shaded)
{
    const xgl_native_vertex_t *vertex;
    float x, y, cx, cy, error, sum;
    int i, j, k, tx, ty;
    *panel = *worst = 0; *shaded = 0;
    sum = 0;
    assert(captured_count >= 9 && captured_count % 3 == 0);
    assert(fabs(captured_area() - 128.0f * 128.0f) < 2);
    for (i = 0; i < captured_count; i += 3) {
        vertex = &captured[i];
        cx = (vertex[0].position[0] + vertex[1].position[0] + vertex[2].position[0]) / 3;
        cy = (vertex[0].position[1] + vertex[1].position[1] + vertex[2].position[1]) / 3;
        k = 0;
        for (j = 0; j < 3; ++j) {
            assert(vertex[j].color.rgb[1] == vertex[j].color.rgb[0] && vertex[j].color.rgb[2] == vertex[j].color.rgb[0]);
            k += vertex[j].color.rgb[0] != vertex[0].color.rgb[0];
            x = vertex[j].position[0] + (cx - vertex[j].position[0]) * .02f;
            y = vertex[j].position[1] + (cy - vertex[j].position[1]) * .02f;
            tx = (int)floor(x); ty = (int)floor(y);
            error = (float)fabs(vertex[j].color.rgb[0] * 255 - run_picture(image, tx, ty));
            sum += error;
            if (error > *worst) *worst = error;
            if ((tx & 63) >= 16 && (tx & 63) < 40 && (ty & 63) >= 12 && (ty & 63) < 44 && error > *panel)
                *panel = error;
        }
        *shaded += k != 0;
    }
    *mean = sum / captured_count;
}

static void test_shape_shading(void)
{
    static const byte color[3] = {100, 250, 4};
    static xgl_native_vertex_t flat[XGL_SHAPE_TRIANGLES * 3];
    xgl_shape_shade_t shade;
    const xgl_shape_shade_t *shades;
    xgl_shape_tree_t *tree;
    float where[2], panel, worst, mean, flat_panel, flat_mean;
    byte material[3];
    int i, k, count, shaded, runs;
    /* One vertex. The color runs from the part's middle to where the vertex
     * is, each of red, green and blue by its own slopes, to the nearest
     * level and no farther than black or white. */
    memset(&shade, 0, sizeof(shade));
    shade.along[0] = 2; shade.along[1] = 3; shade.along[2] = -2;
    shade.down[0] = 1; shade.down[1] = 0; shade.down[2] = -1;
    shade.center[0] = 10; shade.center[1] = 20;
    shade.low[0] = 4; shade.high[0] = 16; shade.low[1] = 12; shade.high[1] = 28;
    where[0] = 12; where[1] = 23;
    XGL_ShapeMaterial(color, NULL, where, 0, material);
    assert(material[0] == 100 && material[1] == 250 && material[2] == 4);
    XGL_ShapeMaterial(color, &shade, where, 0, material);
    assert(material[0] == 107 && material[1] == 255 && material[2] == 0);
    /* Along a way the piece runs across every repeat, there is no run. */
    XGL_ShapeMaterial(color, &shade, where, 1, material);
    assert(material[0] == 103 && material[1] == 250 && material[2] == 1);
    XGL_ShapeMaterial(color, &shade, where, 2, material);
    assert(material[0] == 104 && material[1] == 255 && material[2] == 0);
    XGL_ShapeMaterial(color, &shade, where, 3, material);
    assert(material[0] == 100 && material[1] == 250 && material[2] == 4);
    /* The run goes on two texels past the part and no farther. */
    where[0] = 17.5f;
    XGL_ShapeMaterial(color, &shade, where, 2, material);
    assert(material[0] == 115);
    where[0] = 40;
    XGL_ShapeMaterial(color, &shade, where, 2, material);
    assert(material[0] == 116);
    where[0] = 2.5f;
    XGL_ShapeMaterial(color, &shade, where, 2, material);
    assert(material[0] == 85);
    where[0] = -50; where[1] = 100;
    XGL_ShapeMaterial(color, &shade, where, 0, material);
    assert(material[0] == 94 && material[1] == 226 && material[2] == 10);
    shade.along[0] = .3f; shade.down[0] = 0;
    where[0] = 11; where[1] = 20;
    XGL_ShapeMaterial(color, &shade, where, 0, material);
    assert(material[0] == 100);
    shade.along[0] = .6f;
    XGL_ShapeMaterial(color, &shade, where, 0, material);
    assert(material[0] == 101);

    /* The wall drawn with each piece in one color: no triangle has two,
     * and in the panel the color is five or six levels out at the sides of
     * each of the bands it is cut into. */
    setup_runs(0);
    xgl_shapeshade.value = 0;
    begin_frame();
    run_errors(0, &flat_panel, &worst, &flat_mean, &shaded);
    assert(!shaded && flat_panel >= 5 && flat_panel <= 7 && worst <= 7);
    count = captured_count;
    assert(count <= XGL_SHAPE_TRIANGLES * 3);
    memcpy(flat, captured, (size_t)count * sizeof(flat[0]));
    assert(!box_calls && !sample_calls);
    /* With the runs it is the same triangles, and in the panel every corner
     * of every one of them, in all four repeats the face shows, is within
     * two levels of the picture there. Nothing was sampled for it. */
    xgl_shapeshade.value = 1;
    begin_frame();
    assert(captured_count == count && !box_calls && !sample_calls);
    for (i = 0; i < count; ++i)
        for (k = 0; k < 3; ++k) assert(captured[i].position[k] == flat[i].position[k]);
    run_errors(0, &panel, &worst, &mean, &shaded);
    assert(panel <= 2 && worst <= 7 && shaded >= 32 && mean < flat_mean / 2);
    /* The other frame of the texture, laid over the same division, has its
     * own runs: down the panel. */
    shape_frame = test_texture;
    shape_frame.gl_texturenum = 2;
    test_texture.anim_total = shape_frame.anim_total = 2;
    test_texture.anim_min = 0; test_texture.anim_max = 1; test_texture.anim_next = &shape_frame;
    shape_frame.anim_min = 1; shape_frame.anim_max = 2; shape_frame.anim_next = &test_texture;
    XGL_WorldNewMap();
    cl.time = 0;
    begin_frame();
    run_errors(0, &panel, &worst, &mean, &shaded);
    assert(panel <= 2 && captured_count == count);
    cl.time = .1;
    begin_frame();
    assert(!profile_counts[XGL_PROFILE_WORLD_MESH_BUILDS] && captured_count == count);
    run_errors(1, &panel, &worst, &mean, &shaded);
    assert(panel <= 2 && shaded >= 32);
    /* The bands lie across the fall, each the height of the panel: the
     * fall shows in every one of them from top to bottom, where in one
     * color each they would be thirty levels out at top and bottom. */
    for (i = 0; i < count; i += 3)
        for (k = 1; k < 3; ++k) {
            const xgl_native_vertex_t *a = &captured[i], *b = &captured[i + k];
            int ax = (int)floor(a->position[0] * .98f + b->position[0] * .02f) & 63;
            int ay = (int)floor(a->position[1]) & 63, by = (int)floor(b->position[1]) & 63;
            if (ax < 17 || ax >= 39 || ay < 12 || ay > 44 || by < 12 || by > 44) continue;
            if (b->position[1] > a->position[1] + 8) assert(b->color.rgb[0] < a->color.rgb[0]);
        }
    XGL_WorldShutdown();

    /* The strip alone. Its tone climbs along its length, and its part of
     * the division has that run; but the strip is one piece the width of
     * the face, across every repeat, where the tone climbs and falls back
     * twice over. It is drawn in its one color. */
    setup_runs(2);
    xgl_shapeshade.value = 1;
    begin_frame();
    tree = XGL_SurfaceShapes(&test_surface);
    shades = XGL_ShapeShades(tree, &test_texture);
    assert(tree && shades);
    runs = 0;
    for (i = 0; i < tree->count; ++i) runs += shades[i].along[0] > .1f;
    assert(runs > 0);
    run_errors(2, &panel, &worst, &mean, &shaded);
    assert(!shaded && worst <= 7);
    XGL_WorldShutdown();
}

/* Whether textures with grain are judged with their grain left out is a
 * setting, and how far: changing it has every texture examined again, since
 * which of them have shapes was settled the other way. The texture is slabs
 * of two tones under grain that swamps them: no shapes as things stand, and
 * shapes with the grain out. */
static byte grainy_image[64 * 64];
static void test_shape_grain_setting(void)
{
    unsigned int n;
    int x, y, course, slab, calls;
    setup_world();
    for (y = 0; y < 64; ++y)
        for (x = 0; x < 64; ++x) {
            course = y / 16; slab = (x + (course & 1) * 16) / 32;
            n = (unsigned int)x * 73856093u ^ (unsigned int)y * 19349663u;
            n = (n ^ (n >> 13)) * 1274126177u;
            grainy_image[y * 64 + x] = (byte)(((course + slab) & 1 ? 162 : 138) + (int)((n >> 8) % 1000) * 81 / 1000 - 40);
        }
    shape_texels[0] = grainy_image;
    shape_width = shape_height = 64;
    test_texture.width = test_texture.height = 64;
    xgl_shapes.value = 1;
    xgl_detaildensity.value = 160;
    r_fullbright.value = 1;
    printed[0] = 0;
    XGL_WorldNewMap();
    begin_frame();
    assert(strstr(printed, "XGL: wall textures examined for shapes: 1 in 0.5 s, 0 with shapes\n"));
    assert(!XGL_SurfaceShapes(&test_surface) && !profile_counts[XGL_PROFILE_WORLD_SHAPE_SURFACES]);
    /* Asked for: examined again in the next frame, and the wall is cut. */
    calls = texel_calls;
    xgl_shapegrain.value = .6f;
    printed[0] = 0;
    begin_frame();
    assert(texel_calls == calls + 1);
    assert(strstr(printed, "XGL: wall textures examined for shapes: 1 in 0.5 s, 1 with shapes\n"));
    assert(XGL_SurfaceShapes(&test_surface) && XGL_SurfaceIsCut(&xgl_surfaces[0]));
    assert(profile_counts[XGL_PROFILE_WORLD_SHAPE_SURFACES] == 1);
    /* Left as it is, nothing is examined again: not in the next frame, nor
     * for the next map, which has the same texture. */
    calls = texel_calls;
    printed[0] = 0;
    begin_frame();
    XGL_WorldNewMap();
    begin_frame();
    assert(texel_calls == calls && !strstr(printed, "examined") && XGL_SurfaceIsCut(&xgl_surfaces[0]));
    /* More than can be asked is the most, .95: going from the one to the
     * other changes nothing that was settled. */
    xgl_shapegrain.value = 5;
    begin_frame();
    assert(texel_calls == calls + 1 && XGL_SurfaceIsCut(&xgl_surfaces[0]));
    calls = texel_calls;
    xgl_shapegrain.value = .95f;
    begin_frame();
    assert(texel_calls == calls && XGL_SurfaceIsCut(&xgl_surfaces[0]));
    /* And back to how things stand. */
    xgl_shapegrain.value = 0;
    printed[0] = 0;
    begin_frame();
    assert(texel_calls == calls + 1 && strstr(printed, "1 in 0.5 s, 0 with shapes\n"));
    assert(!XGL_SurfaceShapes(&test_surface) && !profile_counts[XGL_PROFILE_WORLD_SHAPE_SURFACES]);
    XGL_WorldShutdown();
}

static void test_shape_limits(void)
{
    int i, triangles;
    /* A face that shows the texture sixteen times. Every cut would
     * make more pieces than one mesh holds: it is cut at the finest step
     * that fits, and that is found out once. */
    setup_shapes();
    for (i = 1; i < 4; ++i) {
        test_vertices[i].position[0] *= 2;
        test_vertices[i].position[1] *= 2;
    }
    memset(shape_light, 64, sizeof(shape_light));
    test_surface.samples = shape_light;
    test_surface.extents[0] = test_surface.extents[1] = 256;
    xgl_subdivide.value = 256;
    XGL_WorldNewMap();
    begin_frame();
    assert(xgl_surfaces[0].detail.vertices && xgl_surfaces[0].shape_most > 1);
    assert(xgl_surfaces[0].shape_step == xgl_surfaces[0].shape_most - 1);
    assert(xgl_surfaces[0].shape_need > xgl_surfaces[0].shape_step);
    triangles = xgl_surfaces[0].detail.count / 3;
    assert(triangles > 2 && triangles <= XGL_SHAPE_TRIANGLES && captured_count == triangles * 3);
    assert(fabs(captured_area() - 256.0f * 256.0f) < 16);
    assert(profile_counts[XGL_PROFILE_WORLD_MESH_BUILDS] == 2 && xgl_detail_built == triangles);
    begin_frame();
    assert(captured_count == triangles * 3 && !xgl_detail_built);
    assert(!profile_counts[XGL_PROFILE_WORLD_MESH_BUILDS]);
    /* With pieces kept so short for the light that no step fits, the face
     * keeps its plain mesh, and is not tried again either. */
    xgl_subdivide.value = 8;
    begin_frame();
    assert(!xgl_surfaces[0].detail.vertices && xgl_surfaces[0].shape_most == 1);
    assert(!xgl_surfaces[0].shape_step && xgl_surfaces[0].shape_need > 0);
    assert(captured_count == 6 && xgl_detail_built == XGL_DETAIL_ATTEMPT);
    assert(!profile_counts[XGL_PROFILE_WORLD_SHAPE_SURFACES]);
    begin_frame();
    assert(captured_count == 6 && !xgl_detail_built);
    XGL_WorldShutdown();
}

/* A repeat may have 96 pieces. The picture is that many tiles, eight
 * across and twelve down, each of one tone and no two that touch alike; the
 * face shows it once, from close by. Every tile is drawn as a piece of its
 * own. (With the 48 a repeat could have until 0.1.18, tiles were left
 * joined in twos, in a tone between theirs.) */
static byte tiles_image[64 * 64];
static int tiles_picture(int x, int y)
{
    static const int below[13] = {0, 5, 10, 16, 21, 26, 32, 37, 42, 48, 53, 58, 64};
    int column, row;
    x &= 63; y &= 63;
    column = x / 8;
    for (row = 0; y >= below[row + 1]; ++row) {}
    return (column & 1 ? 200 : 50) + 12 * ((3 * row + 5 * column) % 8) - 42;
}

static void test_shape_many_pieces(void)
{
    const xgl_native_vertex_t *vertex;
    xgl_shape_tree_t *tree;
    float x, y, expected;
    int i, j, k;
    setup_world();
    for (i = 0; i < 64 * 64; ++i) tiles_image[i] = (byte)tiles_picture(i % 64, i / 64);
    shape_texels[0] = tiles_image;
    shape_width = shape_height = 64;
    test_texture.width = test_texture.height = 64;
    for (i = 1; i < 4; ++i) {
        test_vertices[i].position[0] *= .5f;
        test_vertices[i].position[1] *= .5f;
    }
    test_surface.extents[0] = test_surface.extents[1] = 64;
    xgl_shapes.value = 1;
    xgl_detailface.value = 1024;
    r_fullbright.value = 1;
    XGL_WorldNewMap();
    begin_frame();
    tree = XGL_SurfaceShapes(&test_surface);
    assert(tree && XGL_SHAPE_PIECES >= 96 && tree->count == 2 * 96 - 1);
    assert(XGL_SurfaceIsCut(&xgl_surfaces[0]));
    assert(profile_counts[XGL_PROFILE_WORLD_SHAPE_SURFACES] == 1);
    /* Two triangles to a tile: their corners all meet. */
    assert(captured_count == 96 * 2 * 3 && xgl_surfaces[0].detail.count == captured_count);
    assert(fabs(captured_area() - 64.0f * 64.0f) < 1);
    for (i = 0; i < captured_count; i += 3) {
        vertex = &captured[i];
        x = (vertex[0].position[0] + vertex[1].position[0] + vertex[2].position[0]) / 3;
        y = (vertex[0].position[1] + vertex[1].position[1] + vertex[2].position[1]) / 3;
        expected = tiles_picture((int)floor(x), (int)floor(y)) / 255.0f;
        for (j = 0; j < 3; ++j)
            for (k = 0; k < 3; ++k) assert(fabs(vertex[j].color.rgb[k] - expected) < 2 / 255.0f);
    }
    XGL_WorldShutdown();
}

/* Everything a mesh holds, to compare another with. */
typedef struct {
    int count, unique;
    xgl_color_vertex_t *vertices;
    xgl_cached_vertex_t *data;
    unsigned short *corner;
} mesh_copy_t;

static void copy_mesh(mesh_copy_t *copy, const xgl_surface_mesh_t *mesh)
{
    assert(mesh->vertices && mesh->count > 0 && mesh->unique > 0);
    copy->count = mesh->count; copy->unique = mesh->unique;
    copy->vertices = (xgl_color_vertex_t *)malloc((size_t)mesh->count * sizeof(*copy->vertices));
    copy->data = (xgl_cached_vertex_t *)malloc((size_t)mesh->unique * sizeof(*copy->data));
    copy->corner = (unsigned short *)malloc((size_t)mesh->count * sizeof(*copy->corner));
    assert(copy->vertices && copy->data && copy->corner);
    memcpy(copy->vertices, mesh->vertices, (size_t)mesh->count * sizeof(*copy->vertices));
    memcpy(copy->data, mesh->data, (size_t)mesh->unique * sizeof(*copy->data));
    memcpy(copy->corner, mesh->corner, (size_t)mesh->count * sizeof(*copy->corner));
}

static void same_mesh(const mesh_copy_t *copy, const xgl_surface_mesh_t *mesh)
{
    int i, k;
    assert(mesh->vertices && mesh->count == copy->count && mesh->unique == copy->unique);
    assert(!memcmp(mesh->corner, copy->corner, (size_t)mesh->count * sizeof(*copy->corner)));
    for (i = 0; i < mesh->count; ++i)
        for (k = 0; k < 3; ++k) {
            assert(mesh->vertices[i].position[k] == copy->vertices[i].position[k]);
            assert(mesh->vertices[i].color.rgb[k] == copy->vertices[i].color.rgb[k]);
        }
    for (i = 0; i < mesh->unique; ++i) {
        assert(mesh->data[i].st[0] == copy->data[i].st[0] && mesh->data[i].st[1] == copy->data[i].st[1]);
        assert(mesh->data[i].spacing == copy->data[i].spacing);
        assert(!memcmp(mesh->data[i].material, copy->data[i].material, 3));
        assert(!memcmp(mesh->data[i].samples, copy->data[i].samples, MAXLIGHTMAPS));
    }
}

static void free_mesh_copy(mesh_copy_t *copy)
{
    free(copy->vertices); free(copy->data); free(copy->corner);
    memset(copy, 0, sizeof(*copy));
}

/* So many of the worker's places are taken, by jobs for no face that the
 * worker never hands back. */
static void take_places(int count)
{
    int i;
    assert(!xgl_build_job_count && !background_waiting_count);
    memset(xgl_build_jobs, 0, sizeof(xgl_build_jobs));
    for (i = 0; i < count; ++i) xgl_build_jobs[i].active = 1;
    xgl_build_job_count = count;
}

/* The face a waiting job is for. */
static xgl_surface_cache_t *waiting_face(int index)
{
    assert(index < background_waiting_count);
    return ((xgl_build_job_t *)background_waiting[index].argument)->cache;
}

/* With a second processor the detailed meshes are built by the worker.
 * The main thread asks, draws what it has meanwhile, and takes each mesh
 * over when it is built. What is built is what the main thread builds. */
static void test_worker_builds(void)
{
    static model_t external, externals[3];
    static msurface_t external_surface, external_surfaces[3];
    static entity_t entities[3];
    mesh_copy_t wanted[2];
    xgl_surface_cache_t *face;
    entity_t entity;
    size_t bytes;
    int i, calls, stops, unique[2], frame, blocks, locks;

    /* Built by the main thread, to compare with. */
    setup_pair(32, 64, 0, 128);
    begin_frame();
    assert(xgl_surfaces[0].detail.vertices && xgl_surfaces[1].detail.vertices);
    assert(captured_count == 48 + 192 && !background_waiting_count);
    copy_mesh(&wanted[0], &xgl_surfaces[0].detail);
    copy_mesh(&wanted[1], &xgl_surfaces[1].detail);
    unique[0] = wanted[0].unique; unique[1] = wanted[1].unique;

    /* With a worker, both are asked for in the first frame, the larger
     * first, whatever the frame's building allowance, and none of that is
     * spent; the frame draws the plain meshes. The texture's reduced
     * images are made ready before the worker is given the job. */
    setup_pair(32, 64, 0, 128);
    smp_active = 1;
    xgl_detailbuild.value = 10;
    begin_frame();
    assert(profile_counts[XGL_PROFILE_WORLD_MESH_BUILDS] == 2); /* the two plain ones */
    assert(background_waiting_count == 2 && xgl_build_job_count == 2 && !xgl_detail_built);
    assert(waiting_face(0) == &xgl_surfaces[1] && waiting_face(1) == &xgl_surfaces[0]);
    assert(xgl_surfaces[0].building == XGL_BUILDING_PLAIN && xgl_surfaces[1].building == XGL_BUILDING_PLAIN);
    assert(xgl_surfaces[0].detail_attempted && xgl_surfaces[1].detail_attempted);
    assert(!xgl_surfaces[0].detail.vertices && !xgl_surfaces[1].detail.vertices && captured_count == 12);
    assert(texture_prepares == 2 && texture_prepared == 1);
    /* Until the worker gets to them the frames draw as before, and ask
     * for nothing twice. */
    begin_frame();
    assert(background_waiting_count == 2 && captured_count == 12);
    assert(!profile_counts[XGL_PROFILE_WORLD_MESH_BUILDS] && texture_prepares == 2);
    /* The worker builds one, and samples the texture for its vertices: the
     * main thread takes the mesh over in its next frame and has only to
     * color it. The other face goes on as it was. */
    calls = box_calls;
    assert(run_background(1) == 1);
    assert(box_calls >= calls + unique[1]);
    assert(!xgl_surfaces[1].detail.vertices && xgl_surfaces[1].building);
    calls = box_calls;
    bytes = xgl_cache_bytes;
    begin_frame();
    assert(profile_counts[XGL_PROFILE_WORLD_MESH_BUILDS] == 1);
    assert(profile_counts[XGL_PROFILE_WORLD_BUILD_VERTICES] == (unsigned long)unique[1]);
    assert(xgl_surfaces[1].detail.vertices && !xgl_surfaces[1].building && xgl_build_job_count == 1);
    assert(xgl_surfaces[1].detail_frame == r_framecount && xgl_surfaces[1].detail_used == r_framecount);
    assert(!xgl_surfaces[0].detail.vertices && xgl_surfaces[0].building == XGL_BUILDING_PLAIN);
    assert(captured_count == 6 + 192 && box_calls == calls && !xgl_detail_built);
    /* The wall that still waits is drawn after the other, though the
     * traversal found it first: its mesh might have come meanwhile. */
    for (i = 0; i < 6; ++i)
        assert(captured[192 + i].position[0] >= 32 && captured[192 + i].position[0] <= 96 &&
               captured[192 + i].position[1] <= 64);
    for (i = 0; i < 192 && captured[i].position[1] <= 64; ++i) {}
    assert(i < 192);
    assert(xgl_surfaces[0].detail_frame == -1);
    /* It is the cache's from now, with the copy made of it for the light. */
    assert(xgl_cache_bytes == bytes + xgl_surfaces[1].detail.bytes + xgl_surfaces[1].detail.lit_bytes);
    same_mesh(&wanted[1], &xgl_surfaces[1].detail);
    assert(run_background(5) == 1);
    begin_frame();
    assert(profile_counts[XGL_PROFILE_WORLD_MESH_BUILDS] == 1 && !xgl_build_job_count);
    assert(captured_count == 48 + 192);
    same_mesh(&wanted[0], &xgl_surfaces[0].detail);
    same_mesh(&wanted[1], &xgl_surfaces[1].detail);
    /* And that is all: nothing more is asked for or built. */
    begin_frame();
    assert(!background_waiting_count && !profile_counts[XGL_PROFILE_WORLD_MESH_BUILDS]);
    assert(captured_count == 48 + 192 && !background_stops);

    /* A texture that changes with time is sampled as it shows when the
     * mesh is drawn, by the main thread: the worker leaves that. */
    setup_pair(32, 64, 0, 128);
    test_texture.anim_total = 1; test_texture.anim_min = 0; test_texture.anim_max = 1;
    test_texture.anim_next = &test_texture;
    smp_active = 1;
    begin_frame();
    assert(background_waiting_count == 2);
    assert(run_background(2) == 2);
    calls = box_calls;
    begin_frame();
    assert(captured_count == 48 + 192 && box_calls == calls + unique[0] + unique[1]);
    same_mesh(&wanted[0], &xgl_surfaces[0].detail);
    same_mesh(&wanted[1], &xgl_surfaces[1].detail);

    /* A face with nothing to show in more detail is found so by the
     * worker, once. */
    setup_pair(0, 16, 64, 16);
    smp_active = 1;
    begin_frame();
    assert(background_waiting_count == 2 && captured_count == 12);
    assert(run_background(2) == 2);
    begin_frame();
    assert(!profile_counts[XGL_PROFILE_WORLD_MESH_BUILDS] && !profile_counts[XGL_PROFILE_WORLD_MESH_FAILURES]);
    assert(!xgl_surfaces[0].detail.vertices && !xgl_surfaces[1].detail.vertices);
    assert(xgl_surfaces[0].detail_attempted && xgl_surfaces[1].detail_attempted);
    assert(!xgl_surfaces[0].building && !xgl_surfaces[1].building && !xgl_build_job_count);
    begin_frame();
    assert(!background_waiting_count && captured_count == 12);

    /* A worker forced on where there is one processor only takes turns
     * with the main thread: the meshes are then the main thread's to build,
     * as without it, and the models are prepared with it as before. */
    setup_pair(32, 64, 0, 128);
    smp_active = smp_single = 1;
    calls = alias_prepasses;
    begin_frame();
    assert(captured_count == 48 + 192 && !background_waiting_count && !xgl_build_job_count);
    assert(!scratch_locks && alias_prepasses == calls + 1);
    assert(!xgl_surfaces[0].building && !xgl_surfaces[1].building);
    same_mesh(&wanted[0], &xgl_surfaces[0].detail);
    same_mesh(&wanted[1], &xgl_surfaces[1].detail);

    /* When the worker can take no more, the face waits: the main thread
     * does not build it instead, and it is asked for again. */
    setup_pair(32, 64, 0, 128);
    smp_active = 1;
    background_refuse = 1;
    begin_frame();
    assert(!background_waiting_count && !xgl_build_job_count && captured_count == 12);
    assert(profile_counts[XGL_PROFILE_WORLD_MESH_BUILDS] == 2 && !xgl_detail_built);
    assert(!xgl_surfaces[0].building && !xgl_surfaces[0].detail_attempted);
    assert(!xgl_surfaces[1].building && !xgl_surfaces[1].detail_attempted);
    background_refuse = 0;
    begin_frame();
    assert(background_waiting_count == 2 && xgl_surfaces[0].building && xgl_surfaces[1].building);

    /* There is one scratch to build in. When the main thread must build a
     * mesh itself, the plain one of a face first seen, here a box's, it has
     * the scratch for as long, between two of the worker's meshes, and
     * whatever was in it before is nothing to that mesh. What the worker
     * was asked for stays asked. The box's own finer mesh is then the
     * worker's to build like any other. */
    external = test_model; external_surface = pair_surfaces[1];
    external.surfaces = &external_surface;
    external.numsurfaces = external.nummodelsurfaces = 1;
    memset(&entity, 0, sizeof(entity));
    entity.model = &external;
    captured_count = 0;
    locks = scratch_locks;
    XGL_DrawBrushModel(&entity);
    face = XGL_BrushModelFace(&external, &external_surface);
    assert(scratch_locks == locks + 1 && !scratch_held && !background_stops);
    assert(face && face->coarse.vertices && captured_count == 6);
    assert(face->coarse.count == xgl_surfaces[1].coarse.count && face->coarse.unique == xgl_surfaces[1].coarse.unique);
    for (i = 0; i < face->coarse.count; ++i)
        assert(VectorCompare(face->coarse.vertices[i].position, xgl_surfaces[1].coarse.vertices[i].position));
    assert(xgl_surfaces[0].building && xgl_surfaces[1].building);
    assert(background_waiting_count == 3 && waiting_face(2) == face && face->building == XGL_BUILDING_PLAIN);
    assert(xgl_build_job_count == 3);
    begin_frame();
    assert(background_waiting_count == 3 && xgl_build_job_count == 3);
    captured_count = 0;
    XGL_DrawBrushModel(&entity);
    assert(scratch_locks == locks + 1 && background_waiting_count == 3 && captured_count == 6);
    assert(run_background(3) == 3);
    begin_frame();
    captured_count = 0;
    XGL_DrawBrushModel(&entity);
    assert(xgl_surfaces[0].detail.vertices && xgl_surfaces[1].detail.vertices && face->detail.vertices);
    assert(captured_count == 192 && !xgl_build_job_count && !background_stops);
    same_mesh(&wanted[0], &xgl_surfaces[0].detail);
    same_mesh(&wanted[1], &xgl_surfaces[1].detail);
    same_mesh(&wanted[1], &face->detail);
    /* With nothing asked of the worker the main thread does not trouble
     * with the lock. */
    setup_pair(32, 64, 0, 128);
    begin_frame();
    assert(captured_count == 48 + 192 && !scratch_locks);

    /* A box whose meshes are given up for another's has what the worker
     * builds for it thrown away. */
    setup_pair(32, 64, 0, 128);
    smp_active = 1;
    xgl_detailtris.value = 0; /* The walls ask for nothing yet. */
    begin_frame();
    xgl_detailtris.value = 4096;
    captured_count = 0;
    XGL_DrawBrushModel(&entity);
    face = XGL_BrushModelFace(&external, &external_surface);
    assert(background_waiting_count == 1 && waiting_face(0) == face && face->building);
    XGL_Flush();
    XGL_FreeBrushCache(&xgl_brush_cache[0]);
    assert(background_waiting_count == 1 && !waiting_face(0) && xgl_build_job_count == 1);
    blocks = live_blocks;
    bytes = xgl_cache_bytes;
    assert(run_background(1) == 1 && live_blocks == blocks + 1);
    xgl_detailtris.value = 0;
    begin_frame();
    assert(!xgl_build_job_count && xgl_cache_bytes == bytes && live_blocks == blocks);
    assert(!profile_counts[XGL_PROFILE_WORLD_MESH_BUILDS] && !profile_counts[XGL_PROFILE_WORLD_MESH_FAILURES]);
    /* That is the box's job alone: what the worker has for the walls stays
     * theirs, and they have their meshes of it. */
    setup_pair(32, 64, 0, 128);
    smp_active = 1;
    begin_frame();
    captured_count = 0;
    XGL_DrawBrushModel(&entity);
    face = XGL_BrushModelFace(&external, &external_surface);
    assert(background_waiting_count == 3 && waiting_face(2) == face);
    XGL_Flush();
    XGL_FreeBrushCache(&xgl_brush_cache[0]);
    assert(waiting_face(0) == &xgl_surfaces[1] && waiting_face(1) == &xgl_surfaces[0] && !waiting_face(2));
    assert(xgl_surfaces[0].building && xgl_surfaces[1].building && xgl_build_job_count == 3);
    assert(run_background(3) == 3);
    xgl_detailtris.value = 4096;
    begin_frame();
    assert(captured_count == 48 + 192 && !xgl_build_job_count && !xgl_brush_cache[0].faces);
    same_mesh(&wanted[0], &xgl_surfaces[0].detail);
    same_mesh(&wanted[1], &xgl_surfaces[1].detail);

    /* The settings change while the worker has jobs: they are given up
     * with everything else that was built for the old settings. */
    setup_pair(32, 64, 0, 128);
    smp_active = 1;
    begin_frame();
    assert(background_waiting_count == 2 && !background_stops);
    assert(run_background(1) == 1);
    xgl_detailerror.value = 8;
    begin_frame();
    assert(background_stops == 1 && background_waiting_count == 2 && xgl_build_job_count == 2);
    assert(profile_counts[XGL_PROFILE_WORLD_MESH_BUILDS] == 2);
    assert(!xgl_surfaces[0].detail.vertices && !xgl_surfaces[1].detail.vertices);
    /* What it had built and not handed over is not left lying when the map
     * goes, nor is what it had not begun ever run. */
    assert(run_background(1) == 1);
    XGL_WorldShutdown();
    assert(background_stops == 2 && !background_waiting_count && !xgl_build_job_count);
    assert(!xgl_cache_bytes && !live_blocks);

    /* The worker finds no memory for a mesh: the face keeps what it has
     * and asks again after a while, as when the main thread finds none. */
    setup_pair(32, 64, 0, 128);
    smp_active = 1;
    begin_frame();
    fail_alloc_after = 0;
    assert(run_background(1) == 1);
    fail_alloc_after = -1;
    assert(run_background(1) == 1);
    begin_frame();
    assert(profile_counts[XGL_PROFILE_WORLD_MESH_FAILURES] == 1 && profile_counts[XGL_PROFILE_WORLD_MESH_BUILDS] == 1);
    assert(!xgl_surfaces[1].detail.vertices && xgl_surfaces[0].detail.vertices);
    assert(xgl_surfaces[1].detail_retry == r_framecount + XGL_DETAIL_RETRY_FRAMES && !xgl_surfaces[1].building);
    assert(captured_count == 6 + 48);

    /* No room in the cache for what the worker built: it is thrown away,
     * the face keeps what it has, and asks again after a while. */
    setup_pair(32, 64, 0, 128);
    smp_active = 1;
    begin_frame();
    assert(run_background(2) == 2);
    bytes = xgl_cache_bytes;
    xgl_cache_bytes = XGL_WORLD_CACHE_BYTES;
    begin_frame();
    xgl_cache_bytes = bytes;
    assert(profile_counts[XGL_PROFILE_WORLD_MESH_FAILURES] == 2 && !profile_counts[XGL_PROFILE_WORLD_MESH_BUILDS]);
    assert(!xgl_surfaces[0].detail.vertices && !xgl_surfaces[1].detail.vertices && captured_count == 12);
    assert(!xgl_build_job_count && !background_waiting_count);
    assert(xgl_surfaces[0].detail_retry == r_framecount + XGL_DETAIL_RETRY_FRAMES);
    assert(xgl_surfaces[1].detail_retry == r_framecount + XGL_DETAIL_RETRY_FRAMES);
    frame = xgl_surfaces[0].detail_retry;
    begin_frame();
    assert(!background_waiting_count);
    r_framecount = frame - 1;
    begin_frame();
    assert(background_waiting_count == 2);
    /* Asked again, they are waiting for no later frame. */
    assert(!xgl_surfaces[0].detail_retry && !xgl_surfaces[1].detail_retry);
    assert(run_background(2) == 2);
    begin_frame();
    assert(captured_count == 48 + 192);

    /* The worker has room for so many jobs, and the last two places are
     * for boxes alone: the walls of a room just entered, which are asked
     * for first in every frame, cannot take them all. Here the walls'
     * thirty are taken. Two boxes are given a place each; a third waits,
     * and so do the walls. */
    setup_pair(32, 64, 0, 128);
    xgl_detailtris.value = 0;
    begin_frame();
    for (i = 0; i < 3; ++i) {
        externals[i] = test_model; external_surfaces[i] = pair_surfaces[1];
        externals[i].surfaces = &external_surfaces[i];
        externals[i].numsurfaces = externals[i].nummodelsurfaces = 1;
        memset(&entities[i], 0, sizeof(entities[i]));
        entities[i].model = &externals[i];
        XGL_DrawBrushModel(&entities[i]); /* Their plain meshes. */
    }
    xgl_detailtris.value = 4096;
    smp_active = 1;
    assert(XGL_BUILD_JOBS - XGL_BUILD_JOBS_BOXES == 30);
    take_places(XGL_BUILD_JOBS - XGL_BUILD_JOBS_BOXES);
    begin_frame();
    assert(!background_waiting_count && !xgl_surfaces[0].building && !xgl_surfaces[1].building);
    for (i = 0; i < 3; ++i) XGL_DrawBrushModel(&entities[i]);
    assert(background_waiting_count == 2 && xgl_build_job_count == XGL_BUILD_JOBS);
    assert(XGL_BrushModelFace(&externals[0], &external_surfaces[0])->building);
    assert(XGL_BrushModelFace(&externals[1], &external_surfaces[1])->building);
    assert(!XGL_BrushModelFace(&externals[2], &external_surfaces[2])->building);
    assert(!background_stops);
    /* A place freed is the next one asked for. */
    for (i = 0; i < XGL_BUILD_JOBS - XGL_BUILD_JOBS_BOXES; ++i) xgl_build_jobs[i].active = 0;
    xgl_build_job_count = 2;
    begin_frame();
    for (i = 0; i < 3; ++i) XGL_DrawBrushModel(&entities[i]);
    assert(background_waiting_count == 5 && xgl_build_job_count == 5);
    assert(run_background(5) == 5);
    begin_frame();
    captured_count = 0;
    for (i = 0; i < 3; ++i) XGL_DrawBrushModel(&entities[i]);
    assert(captured_count == 3 * 192 && !xgl_build_job_count);
    XGL_Flush();

    /* The worker switched off with meshes built and not handed over: they
     * are taken over all the same, and the main thread builds from then on. */
    setup_pair(32, 64, 0, 128);
    smp_active = 1;
    begin_frame();
    assert(run_background(1) == 1 && background_waiting_count == 1);
    assert(run_background(1) == 1);
    smp_active = 0;
    stops = background_stops;
    begin_frame();
    assert(captured_count == 48 + 192 && !xgl_build_job_count && background_stops == stops);
    same_mesh(&wanted[0], &xgl_surfaces[0].detail);
    same_mesh(&wanted[1], &xgl_surfaces[1].detail);
    /* Or with some not built yet: the first mesh the main thread builds
     * itself gives those up, and it builds them too. */
    setup_pair(32, 64, 0, 128);
    smp_active = 1;
    begin_frame();
    assert(background_waiting_count == 2);
    smp_active = 0;
    begin_frame();
    assert(xgl_surfaces[0].building && xgl_surfaces[1].building && captured_count == 12);
    XGL_WorldBuildsStop();
    assert(!xgl_surfaces[0].building && !xgl_surfaces[1].building && !xgl_build_job_count);
    begin_frame();
    assert(captured_count == 48 + 192 && !background_waiting_count);
    same_mesh(&wanted[0], &xgl_surfaces[0].detail);
    XGL_WorldShutdown();
    free_mesh_copy(&wanted[0]); free_mesh_copy(&wanted[1]);
}

/* The same for the meshes of walls cut along the shapes of their textures:
 * the worker cuts them, from what the main thread worked out of the wall's
 * step beforehand. */
static void test_worker_cuts(void)
{
    mesh_copy_t wanted;
    const xgl_surface_cache_t *wall;
    float z;
    int i, triangles, step, most, need, near_step, frames, blocks;

    /* Cut by the main thread, to compare with. */
    setup_shapes();
    r_fullbright.value = 1;
    begin_frame();
    triangles = check_shape_frame(0, 0);
    step = xgl_surfaces[0].shape_step;
    assert(step > 0);
    copy_mesh(&wanted, &xgl_surfaces[0].detail);

    /* With a worker: asked for at once, drawn plain meanwhile, and cut the
     * same when the worker has done. No texture is made ready for it: the
     * pieces have their colors from the division. */
    setup_shapes();
    r_fullbright.value = 1;
    smp_active = 1;
    begin_frame();
    assert(background_waiting_count == 1 && waiting_face(0) == &xgl_surfaces[0]);
    assert(xgl_surfaces[0].building == XGL_BUILDING_CUT && !xgl_surfaces[0].shape_step);
    assert(captured_count == 6 && !profile_counts[XGL_PROFILE_WORLD_SHAPE_SURFACES] && !texture_prepares);
    i = box_calls;
    assert(run_background(1) == 1);
    begin_frame();
    assert(check_shape_frame(0, 0) == triangles && xgl_surfaces[0].shape_step == step);
    assert(profile_counts[XGL_PROFILE_WORLD_MESH_BUILDS] == 1 && profile_counts[XGL_PROFILE_WORLD_SHAPE_SURFACES] == 1);
    assert(!xgl_surfaces[0].building && !xgl_build_job_count && box_calls == i);
    same_mesh(&wanted, &xgl_surfaces[0].detail);
    begin_frame();
    assert(check_shape_frame(0, 0) == triangles && !background_waiting_count);
    free_mesh_copy(&wanted);

    /* The texture is loaded again as another picture while the worker has
     * the wall to cut: the division it was to cut along goes, and the
     * worker is stopped before it does. */
    setup_shapes();
    r_fullbright.value = 1;
    smp_active = 1;
    begin_frame();
    assert(background_waiting_count == 1 && xgl_surfaces[0].building == XGL_BUILDING_CUT);
    i = background_stops;
    shape_texels[0] = shape_images[1];
    ++texture_revision;
    assert(XGL_TextureShapes(&test_texture));
    assert(background_stops == i + 1 && !background_waiting_count && !xgl_build_job_count);
    assert(!xgl_surfaces[0].building && !xgl_surfaces[0].detail_attempted);
    XGL_WorldShutdown();
    assert(!live_blocks);

    /* A face too large for the step asked: the worker cuts it at the finest
     * step that fits, and the face is told which, as when the main thread
     * finds it out. */
    for (i = 0; i < 2; ++i) {
        setup_shapes();
        test_vertices[1].position[0] *= 2; test_vertices[2].position[0] *= 2;
        test_vertices[2].position[1] *= 2; test_vertices[3].position[1] *= 2;
        memset(shape_light, 64, sizeof(shape_light));
        test_surface.samples = shape_light;
        test_surface.extents[0] = test_surface.extents[1] = 256;
        xgl_subdivide.value = 256;
        XGL_WorldNewMap();
        smp_active = i;
        begin_frame();
        if (i) {
            assert(!xgl_surfaces[0].detail.vertices && !xgl_surfaces[0].shape_most);
            assert(run_background(1) == 1);
            begin_frame();
            assert(xgl_surfaces[0].shape_most == most && xgl_surfaces[0].shape_step == step);
            assert(xgl_surfaces[0].shape_need == need && xgl_surfaces[0].detail.count / 3 == triangles);
            /* It asks for nothing finer again. */
            begin_frame();
            assert(!background_waiting_count && captured_count == triangles * 3);
        }
        most = xgl_surfaces[0].shape_most; step = xgl_surfaces[0].shape_step;
        need = xgl_surfaces[0].shape_need; triangles = xgl_surfaces[0].detail.count / 3;
        assert(most > 1 && step == most - 1 && need > step && triangles > 2);
    }

    /* The wall goes too far off for any cut while the worker still has the
     * cutting of it: that is wanted no longer, and the ordinary finer mesh
     * is asked for in its place at once. What comes of the cutting is
     * thrown away. */
    setup_shapes();
    r_fullbright.value = 1;
    xgl_detaildensity.value = 160;
    xgl_detaildistance.value = 768;
    xgl_shapereach.value = 1.25f;
    pattern_material = 1;
    smp_active = 1;
    r_origin[2] = 300;
    begin_frame();
    assert(background_waiting_count == 1 && xgl_surfaces[0].building == XGL_BUILDING_CUT);
    r_origin[2] = 600; /* Beyond where it is kept cut, and too small for a finer mesh. */
    begin_frame();
    assert(xgl_surfaces[0].shape_need == 0);
    r_origin[2] = 500;
    begin_frame();
    assert(xgl_surfaces[0].shape_need == 0 && xgl_surfaces[0].building == XGL_BUILDING_PLAIN);
    assert(background_waiting_count == 2 && !waiting_face(0) && waiting_face(1) == &xgl_surfaces[0]);
    /* It keeps to that: the ordinary mesh it now waits for is not given up
     * in its turn, frame after frame. */
    begin_frame();
    assert(xgl_surfaces[0].shape_need == 0 && xgl_surfaces[0].building == XGL_BUILDING_PLAIN);
    assert(background_waiting_count == 2 && !waiting_face(0) && waiting_face(1) == &xgl_surfaces[0]);
    blocks = live_blocks;
    assert(run_background(2) == 2 && live_blocks == blocks + 2);
    begin_frame();
    assert(live_blocks == blocks + 1 && profile_counts[XGL_PROFILE_WORLD_MESH_BUILDS] == 1);
    assert(xgl_surfaces[0].detail.vertices && !xgl_surfaces[0].shape_step && !XGL_SurfaceIsCut(&xgl_surfaces[0]));
    assert(captured_count > 6 && !profile_counts[XGL_PROFILE_WORLD_SHAPE_SURFACES] && !xgl_build_job_count);
    /* And the other way: near enough to be cut while the worker has the
     * ordinary mesh still to build. */
    XGL_WorldNewMap();
    r_origin[2] = 500;
    begin_frame();
    assert(background_waiting_count == 1 && xgl_surfaces[0].building == XGL_BUILDING_PLAIN);
    r_origin[2] = 300;
    begin_frame();
    assert(xgl_surfaces[0].shape_need > 0 && xgl_surfaces[0].building == XGL_BUILDING_CUT);
    assert(background_waiting_count == 2 && !waiting_face(0) && waiting_face(1) == &xgl_surfaces[0]);
    assert(run_background(2) == 2);
    begin_frame();
    assert(XGL_SurfaceIsCut(&xgl_surfaces[0]) && profile_counts[XGL_PROFILE_WORLD_MESH_BUILDS] == 1);
    assert(profile_counts[XGL_PROFILE_WORLD_SHAPE_SURFACES] == 1 && !xgl_build_job_count);

    /* A cut mesh gives way whoever has it. One the worker has still to cut
     * is wanted no longer: the face waits for nothing from then on, and what
     * the worker cuts all the same is thrown away. */
    setup_shapes();
    r_fullbright.value = 1;
    smp_active = 1;
    begin_frame();
    assert(background_waiting_count == 1 && waiting_face(0) == &xgl_surfaces[0]);
    assert(xgl_surfaces[0].building == XGL_BUILDING_CUT && xgl_surfaces[0].detail_attempted);
    XGL_ShapeGivesWay(&xgl_surfaces[0]);
    assert(!xgl_surfaces[0].building && !xgl_surfaces[0].detail_attempted);
    assert(background_waiting_count == 1 && !waiting_face(0) && xgl_build_job_count == 1);
    blocks = live_blocks;
    assert(run_background(1) == 1 && live_blocks == blocks + 1);
    xgl_detailtris.value = 0;
    begin_frame();
    assert(live_blocks == blocks && !xgl_build_job_count && !xgl_surfaces[0].detail.vertices);
    assert(!profile_counts[XGL_PROFILE_WORLD_MESH_BUILDS] && !profile_counts[XGL_PROFILE_WORLD_MESH_FAILURES]);
    /* An ordinary mesh the worker has to build is no cut mesh, and stays
     * asked for. */
    XGL_WorldNewMap();
    xgl_shapes.value = 0;
    xgl_detailtris.value = 4096;
    pattern_material = 1;
    XGL_WorldNewMap();
    begin_frame();
    assert(background_waiting_count == 1 && xgl_surfaces[0].building == XGL_BUILDING_PLAIN);
    XGL_ShapeGivesWay(&xgl_surfaces[0]);
    assert(xgl_surfaces[0].building == XGL_BUILDING_PLAIN && xgl_surfaces[0].detail_attempted);
    assert(waiting_face(0) == &xgl_surfaces[0]);
    assert(run_background(1) == 1);
    begin_frame();
    assert(xgl_surfaces[0].detail.vertices && captured_count > 6 && !xgl_build_job_count);

    /* A wall is made coarser when its turn comes, as before, and the turn
     * is marked taken when the coarser mesh is taken over. */
    setup_shapes();
    r_fullbright.value = 1;
    xgl_detaildensity.value = 160;
    xgl_detailbuild.value = 128;
    smp_active = 1;
    r_origin[2] = 30;
    begin_frame();
    assert(run_background(1) == 1);
    begin_frame();
    near_step = xgl_surfaces[0].shape_step;
    assert(near_step > 0 && XGL_SurfaceIsCut(&xgl_surfaces[0]));
    for (z = 30; z < 700; z += 1) {
        step = XGL_SurfaceShapeStep(&test_surface, z * z);
        if (xgl_shape_levels[step] * 2 <= xgl_shape_levels[near_step]) break;
    }
    assert(z < 700 && step > 0);
    r_origin[2] = z;
    for (frames = 0; frames < 8 && !background_waiting_count; ++frames) {
        begin_frame();
        if (r_framecount % XGL_SHAPE_COARSEN) assert(!background_waiting_count);
    }
    assert(background_waiting_count == 1 && r_framecount % XGL_SHAPE_COARSEN == 0);
    assert(xgl_surfaces[0].shape_step == near_step && xgl_coarsen_frame != r_framecount);
    assert(run_background(1) == 1);
    begin_frame();
    wall = XGL_WallOf(&xgl_surfaces[0]);
    assert(xgl_surfaces[0].shape_step == step && xgl_coarsen_wall == wall && xgl_coarsen_frame == r_framecount);
    XGL_WorldShutdown();
    assert(!live_blocks);
}

/* The walls that wait for the worker are drawn after the others, and what
 * the worker has built by then is taken over first: a mesh it is quick
 * with is drawn in the frame that asked for it. */
static void test_worker_same_frame(void)
{
    static texture_t ordinary;
    mesh_copy_t wanted[2];
    const xgl_surface_cache_t *wall;
    float z;
    int step, near_step, far_triangles, near_triangles, frames;
    int pass, triangles, plain, shaped;

    setup_pair(32, 64, 0, 128);
    begin_frame();
    copy_mesh(&wanted[0], &xgl_surfaces[0].detail);
    copy_mesh(&wanted[1], &xgl_surfaces[1].detail);

    /* The worker builds the first that was asked for, the larger, while
     * the frame's walls are drawn. */
    setup_pair(32, 64, 0, 128);
    smp_active = 1;
    midframe_jobs = 1;
    begin_frame();
    midframe_jobs = 0;
    assert(background_waiting_count == 1 && xgl_build_job_count == 1 && waiting_face(0) == &xgl_surfaces[0]);
    assert(xgl_surfaces[1].detail.vertices && !xgl_surfaces[1].building);
    assert(xgl_surfaces[1].detail_frame == r_framecount && xgl_surfaces[1].detail_used == r_framecount);
    assert(captured_count == 6 + 192 && xgl_detail_used == 64);
    assert(profile_counts[XGL_PROFILE_WORLD_DETAIL_SURFACES] == 1);
    assert(profile_counts[XGL_PROFILE_WORLD_MESH_BUILDS] == 2 + 1);
    same_mesh(&wanted[1], &xgl_surfaces[1].detail);
    /* The other is as it was: plain, waiting, and not marked for a frame. */
    assert(!xgl_surfaces[0].detail.vertices && xgl_surfaces[0].building == XGL_BUILDING_PLAIN);
    assert(xgl_surfaces[0].detail_frame == -1);
    /* Both at once. */
    setup_pair(32, 64, 0, 128);
    smp_active = 1;
    midframe_jobs = 2;
    begin_frame();
    assert(!background_waiting_count && !xgl_build_job_count);
    assert(captured_count == 48 + 192 && xgl_detail_used == 16 + 64);
    same_mesh(&wanted[0], &xgl_surfaces[0].detail);
    same_mesh(&wanted[1], &xgl_surfaces[1].detail);
    /* And nothing more is asked for in the frames after. */
    begin_frame();
    assert(!background_waiting_count && captured_count == 48 + 192);
    assert(!profile_counts[XGL_PROFILE_WORLD_MESH_BUILDS]);

    /* A mesh that comes so takes only what the frame's allowance has left,
     * and the higher rank is served first, as in every later frame: here
     * the larger face has its mesh and the smaller, found first by the
     * traversal, has not room for its own. */
    setup_pair(32, 64, 0, 128);
    smp_active = 1;
    xgl_detailtris.value = 70;
    midframe_jobs = 2;
    begin_frame();
    midframe_jobs = 0;
    assert(xgl_surfaces[0].detail.vertices && xgl_surfaces[1].detail.vertices);
    assert(captured_count == 6 + 192 && xgl_detail_used == 64);
    assert(xgl_surfaces[1].detail_frame == r_framecount && xgl_surfaces[0].detail_frame == -1);
    begin_frame();
    assert(captured_count == 6 + 192 && xgl_detail_used == 64);
    /* With no allowance left at all it waits for a later frame. */
    setup_pair(32, 64, 0, 128);
    smp_active = 1;
    xgl_detailtris.value = 63;
    midframe_jobs = 2;
    begin_frame();
    midframe_jobs = 0;
    assert(xgl_surfaces[1].detail.vertices && xgl_surfaces[1].detail_frame == -1);
    assert(captured_count == 48 + 6 && xgl_detail_used == 16);

    /* The walls are left behind, out of range of all detail, while the
     * worker has their meshes in hand. They wait for nothing then: they are
     * drawn plain though the meshes come while the frame is drawn, and those
     * are taken over when the next begins and kept for the way back. */
    setup_pair(32, 64, 0, 128);
    smp_active = 1;
    begin_frame();
    assert(background_waiting_count == 2 && captured_count == 12);
    r_origin[2] = 4000;
    midframe_jobs = 2;
    begin_frame();
    midframe_jobs = 0;
    assert(captured_count == 12 && !xgl_detail_used && !background_waiting_count);
    assert(xgl_surfaces[0].building && xgl_surfaces[1].building && xgl_build_job_count == 2);
    assert(xgl_surfaces[0].detail_frame == -1 && xgl_surfaces[1].detail_frame == -1);
    begin_frame();
    assert(captured_count == 12 && !xgl_detail_used && !xgl_build_job_count);
    assert(xgl_surfaces[0].detail.vertices && xgl_surfaces[1].detail.vertices);
    r_origin[2] = 32;
    begin_frame();
    assert(captured_count == 48 + 192 && xgl_detail_used == 16 + 64 && !background_waiting_count);
    assert(!profile_counts[XGL_PROFILE_WORLD_MESH_BUILDS]);
    same_mesh(&wanted[0], &xgl_surfaces[0].detail);
    same_mesh(&wanted[1], &xgl_surfaces[1].detail);

    /* Where a dynamic light reaches some walls only, they are drawn apart
     * from the rest, and each kind has its waiting walls last. What was
     * taken over when the first kind was drawn serves the second too. */
    setup_pair(0, 128, 1024, 128);
    xgl_detaildistance.value = 4096;
    smp_active = 1;
    midframe_jobs = 2;
    XGL_Flush(); ++r_framecount; captured_count = captured_calls = 0;
    efrag_before = efrag_calls;
    memset(profile_counts, 0, sizeof(profile_counts));
    set_frustum(0);
    XGL_DrawWorld();
    midframe_jobs = 0;
    assert(xgl_light_split && captured_count == 192 && captured_lit == 1);
    assert(xgl_surfaces[0].detail_frame == r_framecount && !xgl_build_job_count);
    assert(xgl_surfaces[1].detail.vertices && xgl_surfaces[1].detail_frame == XGL_DETAIL_PENDING);
    XGL_DrawWorldUnlit();
    assert(captured_count == 384 && captured_lit == 0 && xgl_detail_used == 128);
    assert(xgl_surfaces[1].detail_frame == r_framecount);
    XGL_DrawWorldSpecial();
    XGL_WorldShutdown();
    free_mesh_copy(&wanted[0]); free_mesh_copy(&wanted[1]);

    /* A wall cut along shapes that is cut finer as the viewer comes near:
     * the finer mesh takes the place of the coarser in the same frame, and
     * the frame counts the triangles it draws. */
    setup_shapes();
    r_fullbright.value = 1;
    xgl_detaildensity.value = 160;
    xgl_detailbuild.value = 128;
    smp_active = 1;
    r_origin[2] = 30;
    begin_frame();
    assert(run_background(1) == 1);
    begin_frame();
    near_step = xgl_surfaces[0].shape_step;
    near_triangles = xgl_surfaces[0].detail.count / 3;
    for (z = 30; z < 700; z += 1) {
        step = XGL_SurfaceShapeStep(&test_surface, z * z);
        if (xgl_shape_levels[step] * 2 <= xgl_shape_levels[near_step]) break;
    }
    assert(z < 700 && step > 0);
    XGL_WorldNewMap();
    r_origin[2] = z;
    begin_frame();
    assert(run_background(1) == 1);
    begin_frame();
    far_triangles = xgl_surfaces[0].detail.count / 3;
    assert(xgl_surfaces[0].shape_step == step && far_triangles < near_triangles);
    assert(captured_count == far_triangles * 3 && xgl_detail_used == far_triangles);
    r_origin[2] = 30;
    midframe_jobs = 1;
    begin_frame();
    assert(xgl_surfaces[0].shape_step == near_step && !xgl_surfaces[0].building && !xgl_build_job_count);
    assert(captured_count == near_triangles * 3 && xgl_detail_used == near_triangles);
    assert(check_shape_frame(0, 0) == near_triangles);
    /* The other way it waits its turn, and is then made coarser in the
     * frame that asks, the turn marked taken. */
    r_origin[2] = z;
    for (frames = 0; frames < 8 && xgl_surfaces[0].shape_step == near_step; ++frames) {
        begin_frame();
        if (r_framecount % XGL_SHAPE_COARSEN) assert(xgl_surfaces[0].shape_step == near_step);
    }
    wall = XGL_WallOf(&xgl_surfaces[0]);
    assert(xgl_surfaces[0].shape_step == step && r_framecount % XGL_SHAPE_COARSEN == 0);
    assert(xgl_coarsen_wall == wall && xgl_coarsen_frame == r_framecount);
    assert(captured_count == far_triangles * 3 && xgl_detail_used == far_triangles);
    midframe_jobs = 0;

    /* The worker finds that a wall has nothing to be cut into after all,
     * while the frame draws it with the mesh it had: that mesh goes, the
     * wall is drawn plain, and its triangles are counted no longer. */
    r_origin[2] = 30;
    midframe_jobs = midframe_nothing = 1;
    begin_frame();
    midframe_jobs = midframe_nothing = 0;
    assert(!xgl_surfaces[0].detail.vertices && !xgl_surfaces[0].shape_step && xgl_surfaces[0].shape_most == 1);
    assert(captured_count == 6 && !xgl_detail_used && !xgl_build_job_count);
    begin_frame();
    assert(captured_count == 6 && !background_waiting_count);
    XGL_WorldShutdown();
    assert(!live_blocks);

    /* The walls cut along shapes may run somewhat over the allowance. A
     * wall's first cut mesh, come while the frame is drawn, is shown within
     * what they may have, as it is when the main thread cuts it. */
    setup_shapes();
    r_fullbright.value = 1;
    begin_frame();
    triangles = check_shape_frame(0, 0);
    assert(triangles >= 5 && (triangles - 1) * XGL_SHAPE_OVER >= triangles);
    for (pass = 0; pass < 2; ++pass) {
        setup_shapes();
        r_fullbright.value = 1;
        xgl_detailtris.value = (float)(triangles - 1);
        smp_active = pass;
        midframe_jobs = pass;
        begin_frame();
        midframe_jobs = 0;
        assert(check_shape_frame(0, 0) == triangles && xgl_detail_used == triangles);
        assert(xgl_surfaces[0].detail_frame == r_framecount && !xgl_build_job_count);
    }
    /* That is for the walls that are cut. A wall with no shapes to cut
     * along keeps to the allowance itself, whatever else is in view: here
     * its first mesh is a triangle too many for that, though with the cut
     * wall beside it the two are within what cut walls may have. */
    for (pass = 0; pass < 3; ++pass) {
        setup_shapes();
        r_fullbright.value = 1;
        memset(wall_edges, 0, sizeof(wall_edges));
        wall_edge_count = 1;
        wall_face(0, 0, 0, 128, 128, NULL);
        wall_face(1, 200, 0, 264, 64, NULL); /* One repeat of the texture. */
        ordinary = test_texture;
        ordinary.gl_texturenum = 2;
        wall_texinfo = test_texinfo;
        wall_texinfo.texture = &ordinary;
        wall_surfaces[0].texinfo = &wall_texinfo;
        shape_texels[1] = NULL; /* No texels to examine: no shapes. */
        pattern_material = 3;
        wall_world(2);
        r_origin[0] = r_origin[1] = 64; r_origin[2] = 100;
        if (pass) xgl_detailtris.value = (float)(plain - 1);
        smp_active = pass == 2;
        midframe_jobs = pass == 2 ? 2 : 0;
        begin_frame();
        midframe_jobs = 0;
        assert(xgl_surfaces[1].shape_need > 0 && xgl_surfaces[0].shape_need < 0);
        assert(XGL_SurfaceIsCut(&xgl_surfaces[1]) && xgl_surfaces[1].detail_frame == r_framecount);
        if (!pass) {
            /* With allowance enough both are shown. */
            assert(xgl_surfaces[0].detail_frame == r_framecount);
            plain = xgl_surfaces[0].detail.count / 3;
            shaped = xgl_surfaces[1].detail.count / 3;
            assert(shaped > 0 && plain > shaped && xgl_detail_used == plain + shaped);
            assert(plain + shaped <= (plain - 1) * XGL_SHAPE_OVER);
            continue;
        }
        assert(xgl_surfaces[0].detail.vertices && xgl_surfaces[0].detail.count / 3 == plain);
        assert(xgl_surfaces[0].detail_frame == -1 && xgl_detail_used == shaped);
        assert(captured_count == 6 + shaped * 3 && !xgl_build_job_count);
    }
    XGL_WorldShutdown();
    assert(!live_blocks);
}

/* A mesh that was built to a limit is built again, larger, when the face
 * comes to want twice as much. The worker's meshes say what they were
 * limited to as the main thread's do, and the larger mesh takes the place
 * of the smaller in the frame's count when it comes while the frame is
 * drawn. */
static void test_worker_limits(void)
{
    int pass, stage, face, count[2][2], limit[2][2], triangles;
    for (pass = 0; pass < 2; ++pass) {
        setup_pair(32, 64, 0, 128);
        xgl_subdivide.value = 256;
        xgl_detaildistance.value = 2000;
        xgl_detaildensity.value = 160;
        pattern_material = 3; /* Busy enough to use any number of triangles. */
        XGL_WorldNewMap();
        smp_active = pass;
        for (stage = 0; stage < 2; ++stage) {
            r_origin[2] = stage ? 100 : 200;
            midframe_jobs = pass ? 2 : 0;
            begin_frame();
            midframe_jobs = 0;
            assert(!xgl_build_job_count && !background_waiting_count);
            /* The larger face ranks first, and the traversal finds the
             * smaller first. */
            assert(xgl_surfaces[1].bucket > xgl_surfaces[0].bucket);
            triangles = 0;
            for (face = 0; face < 2; ++face) {
                assert(xgl_surfaces[face].detail.vertices && xgl_surfaces[face].detail_frame == r_framecount);
                if (!pass) {
                    count[stage][face] = xgl_surfaces[face].detail.count / 3;
                    limit[stage][face] = xgl_surfaces[face].detail_limit;
                }
                assert(xgl_surfaces[face].detail.count / 3 == count[stage][face]);
                assert(xgl_surfaces[face].detail_limit == limit[stage][face]);
                triangles += count[stage][face];
            }
            assert(xgl_detail_used == triangles && captured_count == triangles * 3);
            /* Limited at first, to what was wanted from so far off; then
             * wanted larger. */
            if (!stage) assert(limit[0][0] > 0 && limit[0][1] > 0);
            else assert(count[1][0] > count[0][0] && count[1][1] > count[0][1]);
        }
        /* And no more is asked for from there. */
        begin_frame();
        assert(!background_waiting_count && !profile_counts[XGL_PROFILE_WORLD_MESH_BUILDS]);
        assert(xgl_detail_used == count[1][0] + count[1][1]);
    }
    XGL_WorldShutdown();
    assert(!live_blocks);
}

/* The faces outside the view are asked for too, with the worker: but they
 * may fill only so many of its places, and those in view the rest. */
static void test_worker_hidden(void)
{
    int i, turbulent;
    for (turbulent = 0; turbulent < 2; ++turbulent) {
        setup_world();
        xgl_subdivide.value = 256;
        pattern_material = 1; /* A dark disc: the face has a detailed mesh. */
        if (turbulent) test_surface.flags = SURF_DRAWTURB;
        for (i = 0; i < 3; ++i) {
            test_node.minmaxs[i] = -2048; test_node.minmaxs[3 + i] = 2048;
            test_leaves[1].minmaxs[i] = test_leaves[2].minmaxs[i] = -2048;
            test_leaves[1].minmaxs[3 + i] = test_leaves[2].minmaxs[3 + i] = 2048;
        }
        /* Standing back from the face and looking away from it. */
        r_origin[0] = -200; r_origin[1] = 64; r_origin[2] = 32;
        set_view(-1, 0, 0, 0, 1, 0, 0, 0, 1);
        smp_active = 1;
        assert(XGL_BUILD_JOBS_HIDDEN == 16 && XGL_BUILD_JOBS_HIDDEN < XGL_BUILD_JOBS - XGL_BUILD_JOBS_BOXES);
        /* The cache is started for the map before the places are taken:
         * starting it stops whatever the worker has in hand. */
        XGL_WorldNewMap();
        assert(xgl_surfaces && !xgl_build_job_count);
        /* As many as they may fill are in hand: it has its plain mesh
         * from the main thread, and the finer one is not asked for. */
        take_places(XGL_BUILD_JOBS_HIDDEN);
        begin_frame();
        assert(profile_counts[XGL_PROFILE_WORLD_HIDDEN_SURFACES] == 1 && xgl_surfaces[0].coarse.vertices);
        assert(!background_waiting_count && !xgl_surfaces[0].building && !xgl_surfaces[0].detail_attempted);
        begin_frame();
        assert(!background_waiting_count && !xgl_surfaces[0].building && !xgl_surfaces[0].detail_attempted);
        /* Turning round: a face in view has a place. */
        set_view(1, 0, 0, 0, -1, 0, 0, 0, 1);
        begin_frame();
        assert(!profile_counts[XGL_PROFILE_WORLD_HIDDEN_SURFACES]);
        assert(background_waiting_count == 1 && xgl_surfaces[0].building == XGL_BUILDING_PLAIN);
        assert(xgl_build_job_count == XGL_BUILD_JOBS_HIDDEN + 1);
        XGL_WorldBuildsStop();
        assert(!xgl_build_job_count && !xgl_surfaces[0].building);
        /* With one place fewer in hand the face outside the view is asked
         * for, and is ready when the view turns to it. */
        set_view(-1, 0, 0, 0, 1, 0, 0, 0, 1);
        take_places(XGL_BUILD_JOBS_HIDDEN - 1);
        begin_frame();
        assert(background_waiting_count == 1 && xgl_surfaces[0].building == XGL_BUILDING_PLAIN);
        assert(captured_count == 0);
        assert(run_background(1) == 1);
        begin_frame();
        assert(xgl_surfaces[0].detail.vertices && captured_count == 0 && !xgl_detail_used);
        set_view(1, 0, 0, 0, -1, 0, 0, 0, 1);
        begin_frame();
        assert(captured_count == xgl_surfaces[0].detail.count && captured_count > 6);
        assert(!background_waiting_count);
        for (i = 0; i < XGL_BUILD_JOBS_HIDDEN - 1; ++i) xgl_build_jobs[i].active = 0;
        xgl_build_job_count = 0;
        /* The worker may have such a face built while the frame that asked
         * for it is still drawing. No wall of that frame waits for a mesh:
         * it is taken over when the next frame begins. */
        XGL_WorldNewMap();
        set_view(-1, 0, 0, 0, 1, 0, 0, 0, 1);
        midframe_jobs = 1;
        begin_frame();
        midframe_jobs = 0;
        assert(!background_waiting_count && xgl_build_job_count == 1);
        assert(xgl_surfaces[0].building == XGL_BUILDING_PLAIN && !xgl_surfaces[0].detail.vertices);
        begin_frame();
        assert(!xgl_build_job_count && !xgl_surfaces[0].building && xgl_surfaces[0].detail.vertices);
        assert(captured_count == 0 && !xgl_detail_used);
        XGL_WorldShutdown();
        assert(!live_blocks);
    }

    /* Water outside the view is asked for as the walls there are, and may
     * fill no more places than they. With those all taken it waits; a wall
     * in view, asked for after it, has a place all the same. */
    setup_pair(-400, 64, 200, 128);
    pair_surfaces[0].flags = SURF_DRAWTURB;
    xgl_subdivide.value = 256;
    xgl_detaildistance.value = 2000;
    pattern_material = 1;
    for (i = 0; i < 3; ++i) {
        test_node.minmaxs[i] = -2048; test_node.minmaxs[3 + i] = 2048;
        test_leaves[1].minmaxs[i] = test_leaves[2].minmaxs[i] = -2048;
        test_leaves[1].minmaxs[3 + i] = test_leaves[2].minmaxs[3 + i] = 2048;
    }
    r_origin[0] = 0; r_origin[1] = 64; r_origin[2] = 32;
    set_view(1, 0, 0, 0, -1, 0, 0, 0, 1);
    smp_active = 1;
    XGL_WorldNewMap();
    take_places(XGL_BUILD_JOBS_HIDDEN);
    begin_frame();
    assert(profile_counts[XGL_PROFILE_WORLD_HIDDEN_SURFACES] == 1);
    assert(xgl_surfaces[0].coarse.vertices && !xgl_surfaces[0].building && !xgl_surfaces[0].detail_attempted);
    assert(background_waiting_count == 1 && waiting_face(0) == &xgl_surfaces[1]);
    assert(xgl_surfaces[1].building == XGL_BUILDING_PLAIN && xgl_build_job_count == XGL_BUILD_JOBS_HIDDEN + 1);
    /* With a place to spare the water is asked for too, and first. */
    XGL_WorldBuildsStop();
    take_places(XGL_BUILD_JOBS_HIDDEN - 1);
    begin_frame();
    assert(background_waiting_count == 2 && waiting_face(0) == &xgl_surfaces[0] && waiting_face(1) == &xgl_surfaces[1]);
    XGL_WorldBuildsStop();
    XGL_WorldShutdown();
    assert(!live_blocks);
}

int main(void)
{
    test_adaptive_detail();
    test_zigzag_base();
    test_uniform_detail();
    test_detail_by_apparent_size();
    test_refinement_stress();
    test_grid_meshes_and_ripples();
    test_borrowed_mesh_lifetime();
    test_cache_and_styles();
    test_projected_detail_priority();
    test_pvs_and_fallback();
    test_profile_cache_events();
    test_brush_water_and_point_light();
    test_animated_water_and_sky();
    test_unlit_without_dynamic_light();
    test_dynamic_light_range();
    test_illuminated_copies();
    test_map_load_prebuild();
    test_flat_walls();
    test_detail_build_limit();
    test_detail_hysteresis();
    test_detail_eviction();
    test_state_order_and_clip_flags();
    test_brush_entity_basis_and_external_cache();
    test_shaped_wall();
    test_shape_distance();
    test_small_shape_distance();
    test_shaped_walls();
    test_wall_by_position();
    test_unbuilt_shaped_first();
    test_shape_margin();
    test_shaped_wall_too_far();
    test_shape_settings();
    test_box_allowances();
    test_box_too_far();
    test_small_face_of_shaped_wall();
    test_shape_map_change();
    test_faces_outside_view();
    test_shape_animation();
    test_shape_shading();
    test_shape_grain_setting();
    test_shape_limits();
    test_shape_many_pieces();
    test_worker_builds();
    test_worker_cuts();
    test_worker_same_frame();
    test_worker_limits();
    test_worker_hidden();
    XGL_WorldShutdown();
    assert(xgl_cache_bytes == 0 && xgl_surfaces == NULL);
    puts("XGL world/light contracts passed");
    return 0;
}
