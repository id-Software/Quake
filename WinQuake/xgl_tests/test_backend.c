/* Native API state/geometry contracts, not a device renderer or ABI test.
 * Compile against the actual Sun SDK headers; only exercised calls are mocked. */
#include <assert.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../xgl_profile.h"
#include "../xgl_backend.c"

viddef_t vid;
refdef_t r_refdef;
vec3_t r_origin, vpn, vright, vup;
client_state_t cl;
dlight_t cl_dlights[MAX_DLIGHTS];
cvar_t r_dynamic = {"r_dynamic", "1", false, false, 0, NULL};
byte xgl_palette[768], gammatable[256];

static int handles[12];
static Xgl_matrix_f3d model_matrix, view_matrix;
static Xgl_bounds_d3d current_window, current_clip;
static Xgl_usgn32 write_mask;
static Xgl_boolean switches[6];
static int actions, orientation, mapping, clip_planes, hlhsr, illumination;
static int clear_calls, swap_calls, polygon_calls, text_calls, extent_calls, flush_calls;
static int text_color_sets, audio_updates;
/* The device's viewport: the whole window while XGL maps automatically,
 * else what the renderer set. viewport_origin shifts the automatic one, to
 * model a device whose viewport is not plain window rows. */
static Xgl_bounds_d3d dc_viewport, clear_viewport;
static int viewport_sets, viewport_gets, viewport_origin;
static int transparency, freeze_z;
static int transparency_sets;
static float current_ambient, text_height, current_spacing;
static int spacing_mode, proportional_metrics;
static int vertical_advance;
static Xgl_color text_color, polygon_color;
static Xgl_pt_color_normal_f3d submitted_vertex;
static Xgl_pt_color_normal_f3d submitted_vertices[8192];
static const void *submitted_sources[8192 / 3];
/* Points submitted without normals are recorded with a zero normal. */
static byte submitted_plain[8192];
static int submitted_count;
/* Triangle strip calls, and the points of the last. */
static int strip_calls, strip_points;
static Xgl_color recorded_quad_colors[1024];
static Xgl_pt_f2d recorded_quad_points[1024][4];
static const Xgl_pt_list *queued_quad_lists[1024];
static const Xgl_color_facet *queued_quad_facets[1024];
static int queued_quad_indices[1024], queued_quad_count;
static int recorded_quads, quad_batches[1024], quad_batch_count;
static char native_events[16384];
static int native_event_count;
static Xgl_pt_d3d light_position[6];
static double light_falloff[6];
static int switch_sets, ambient_sets;
static Xgl_pt_f2d recorded_position[4096];
static Xgl_pt_f2d recorded_glyph_position[8192];
static char recorded_glyph[8192];
static int glyph_count;
static Xgl_pt_f2d *queued_position[4096];
static Xgl_pt_f2d queued_copy[4096];
static const char *queued_string[4096];
static char queued_string_copy[4096][XGL_UI_TEXT_RUN + 1];
static int queued_count;
static unsigned long profile_counts[XGL_PROFILE_COUNTER_COUNT];
static int profile_sections[XGL_PROFILE_SECTION_COUNT];
static Xgl_error_info injected_error;
static jmp_buf expected_failure;
static int expect_failure;
static char fatal_message[1024];

void XGL_ProfileInit(void) {}
void XGL_ProfileBeginFrame(void) {}
void XGL_ProfileEndFrame(void) {}
double XGL_ProfileNow(void) { return 0; }
double XGL_ProfileDetailNow(void) { return 0; }
void XGL_ProfileAdd(xgl_profile_section_t section, double start)
{
    assert((unsigned int)section < XGL_PROFILE_SECTION_COUNT);
    (void)start;
    ++profile_sections[section];
}
void XGL_ProfileCount(xgl_profile_counter_t counter, unsigned long count)
{
    assert((unsigned int)counter < XGL_PROFILE_COUNTER_COUNT);
    profile_counts[counter] += count;
}
void XGL_AudioUpdate(void) { ++audio_updates; }

/* The buffer switch thread, played on one thread: a call handed over stays
 * pending until the test lets the retrace come, or the backend waits for
 * it. Every mock XGL call checks that none is made meanwhile. */
static int thread_on, thread_busy, thread_inside;
static int read_inputs, switch_waits, thread_switches, close_calls, switch_error;
static void (*thread_call)(void);
int XGL_SMPSwitchActive(void) { return thread_on; }
int XGL_SMPSwitch(void (*function)(void))
{
    if (!thread_on || thread_busy) return 0;
    thread_call = function;
    thread_busy = 1;
    return 1;
}
int XGL_SMPSwitchBusy(void) { return thread_busy; }
static void retrace(void)
{
    if (!thread_busy) return;
    thread_inside = 1;
    thread_call();
    thread_inside = 0;
    thread_busy = 0;
}
void XGL_SMPSwitchWait(void) { ++switch_waits; retrace(); }
void XGL_ReadInput(void) { assert(!thread_busy); ++read_inputs; }
static void native_call(void) { assert(!thread_busy || thread_inside); }

static void native_event(char event)
{
    assert(native_event_count + 1 < (int)sizeof(native_events));
    native_events[native_event_count++] = event;
    native_events[native_event_count] = 0;
}

void Sys_Error(char *format, ...)
{
    va_list args;
    va_start(args, format);
    if (expect_failure) {
        vsprintf(fatal_message, format, args);
        va_end(args);
        longjmp(expected_failure, 1);
    }
    vfprintf(stderr, format, args);
    va_end(args);
    fputc('\n', stderr);
    abort();
}

void xgl_object_set(Xgl_object object, ...)
{
    va_list args;
    int attribute, value, light;
    Xgl_color *color;
    native_call();
    va_start(args, object);
    while ((attribute = va_arg(args, int)) != 0) {
        switch (attribute) {
        case XGL_CTX_VDC_WINDOW: current_window = *va_arg(args, Xgl_bounds_d3d *); break;
        case XGL_CTX_VIEW_CLIP_BOUNDS: current_clip = *va_arg(args, Xgl_bounds_d3d *); break;
        case XGL_CTX_DC_VIEWPORT:
            /* Only with XGL's automatic mapping off, as the benchmark's
             * viewport probe did on the device. */
            assert(object == xb.scene && mapping == XGL_VDC_MAP_OFF);
            dc_viewport = *va_arg(args, Xgl_bounds_d3d *);
            ++viewport_sets;
            break;
        case XGL_3D_CTX_Z_BUFFER_WRITE_MASK: write_mask = va_arg(args, Xgl_usgn32); break;
        case XGL_3D_CTX_LIGHT_SWITCHES:
            memcpy(switches, va_arg(args, Xgl_boolean *), sizeof(switches));
            ++switch_sets; break;
        case XGL_LIGHT_COLOR:
            color = va_arg(args, Xgl_color *);
            if (object == xb.lights[0]) { current_ambient = color->rgb.r; ++ambient_sets; }
            break;
        case XGL_CTX_STEXT_COLOR:
            text_color = *va_arg(args, Xgl_color *); ++text_color_sets; break;
        case XGL_CTX_STEXT_CHAR_HEIGHT: text_height = (float)va_arg(args, double); break;
        case XGL_CTX_STEXT_CHAR_SPACING: current_spacing = (float)va_arg(args, double); break;
        case XGL_3D_CTX_SURF_FRONT_TRANSP:
        case XGL_3D_CTX_SURF_BACK_TRANSP: (void)va_arg(args, double); break;
        case XGL_LIGHT_ATTENUATION_1: assert(va_arg(args, double) == 1.0); break;
        case XGL_LIGHT_ATTENUATION_2:
            for (light = 1; light < 5 && object != xb.lights[light]; ++light) {}
            assert(light < 5);
            light_falloff[light] = va_arg(args, double);
            break;
        case XGL_LIGHT_POSITION:
            for (light = 1; light < 5 && object != xb.lights[light]; ++light) {}
            assert(light < 5);
            light_position[light] = *va_arg(args, Xgl_pt_d3d *);
            break;
        case XGL_CTX_NEW_FRAME_ACTION: actions = va_arg(args, int); break;
        case XGL_CTX_VDC_ORIENTATION: orientation = va_arg(args, int); break;
        case XGL_CTX_VDC_MAP:
            value = va_arg(args, int);
            if (object == xb.scene && value != XGL_VDC_MAP_OFF) {
                /* The renderer hands back a full viewport: it does not
                 * count on XGL replacing a shorter one. */
                if (mapping == XGL_VDC_MAP_OFF)
                    assert(dc_viewport.ymin == viewport_origin &&
                           dc_viewport.ymax == viewport_origin + xb.height - 1);
                memset(&dc_viewport, 0, sizeof(dc_viewport));
                dc_viewport.xmax = xb.width - 1;
                dc_viewport.ymin = viewport_origin;
                dc_viewport.ymax = viewport_origin + xb.height - 1;
                dc_viewport.zmax = 16777215;
            }
            mapping = value;
            break;
        case XGL_CTX_CLIP_PLANES: clip_planes = va_arg(args, int); break;
        case XGL_3D_CTX_HLHSR_MODE: hlhsr = va_arg(args, int); break;
        case XGL_3D_CTX_SURF_FRONT_ILLUMINATION: illumination = va_arg(args, int); break;
        case XGL_3D_CTX_SURF_TRANSP_METHOD:
            transparency = va_arg(args, int); ++transparency_sets; break;
        case XGL_3D_CTX_BLEND_FREEZE_Z_BUFFER: freeze_z = va_arg(args, int); break;
        case XGL_3D_CTX_SURF_TRANSP_BLEND_EQ:
        case XGL_3D_CTX_BLEND_DRAW_MODE:
        case XGL_CTX_SURF_FRONT_COLOR_SELECTOR:
        case XGL_LIGHT_TYPE: value = va_arg(args, int); (void)value; break;
        default:
            fprintf(stderr, "Uncaptured XGL attribute %d\n", attribute);
            abort();
        }
    }
    va_end(args);
}

void xgl_object_get(Xgl_object object, Xgl_attribute attribute, void *result)
{
    native_call();
    if (attribute == XGL_CTX_DC_VIEWPORT) {
        /* Read while XGL's own mapping is in force. */
        assert(object == xb.scene && mapping == XGL_VDC_MAP_ALL);
        *(Xgl_bounds_d3d *)result = dc_viewport;
        ++viewport_gets;
        return;
    }
    assert(object == xb.system && attribute == XGL_SYS_ST_ERROR_INFO);
    *(Xgl_error_info *)result = injected_error;
}

void xgl_transform_write(Xgl_trans transform, void *matrix)
{
    native_call();
    if (transform == xb.view) memcpy(view_matrix, matrix, sizeof(view_matrix));
    else {
        assert(transform == xb.model);
        memcpy(model_matrix, matrix, sizeof(model_matrix));
    }
}

void xgl_context_flush(Xgl_ctx context, Xgl_flush_action action)
{
    int i;
    native_call();
    assert(action == XGL_FLUSH_SYNCHRONIZE || action == XGL_FLUSH_BUFFERS);
    assert(context == xb.scene || context == xb.ui);
    if (action == XGL_FLUSH_BUFFERS) {
        /* Sent on, not waited for. */
        native_event(context == xb.ui ? 'b' : 'B');
        return;
    }
    ++flush_calls;
    native_event(context == xb.ui ? 'f' : 'F');
    if (context == xb.ui) {
        for (i = 0; i < queued_count; ++i) {
            assert(queued_position[i]->x == queued_copy[i].x);
            assert(queued_position[i]->y == queued_copy[i].y);
            assert(!strcmp(queued_string[i], queued_string_copy[i]));
        }
        for (i = 0; i < queued_quad_count; ++i) {
            assert(queued_quad_lists[i]->pt_type == XGL_PT_F2D);
            assert(queued_quad_lists[i]->num_pts == 4);
            assert(!memcmp(queued_quad_lists[i]->pts.f2d,
                recorded_quad_points[queued_quad_indices[i]],
                sizeof(recorded_quad_points[0])));
            assert(!memcmp(&queued_quad_facets[i]->color,
                &recorded_quad_colors[queued_quad_indices[i]], sizeof(Xgl_color)));
        }
        queued_quad_count = 0;
        queued_count = 0;
    }
}

void xgl_context_new_frame(Xgl_ctx context)
{
    native_call();
    assert(context == xb.scene);
    if (actions & XGL_CTX_NEW_FRAME_SWITCH_BUFFER) {
        native_event('S');
        ++swap_calls;
        thread_switches += thread_inside;
        /* The error callback runs on whichever thread made the call. */
        if (switch_error) {
            switch_error = 0;
            native_error(xb.system);
        }
    }
    if (actions & XGL_CTX_NEW_FRAME_HLHSR_ACTION) {
        assert(write_mask == (Xgl_usgn32)0xffffffffUL);
        assert(transparency == XGL_TRANSP_NONE && !freeze_z);
        native_event('C');
        ++clear_calls;
        clear_viewport = dc_viewport;
    }
}

/* One strip of points that carry their own colors, as the Sun ZX was
 * found to draw them: no facet data, no normals, and so unlit. Its points
 * are recorded with the triangles'. */
void xgl_triangle_strip(Xgl_ctx context, Xgl_facet_list *facets, Xgl_pt_list *list)
{
    Xgl_pt_color_f3d point;
    Xgl_usgn32 i;
    native_call();
    assert(context == xb.scene && !facets && list && !list->bbox);
    assert(mapping != XGL_VDC_MAP_OFF);
    assert(list->pt_type == XGL_PT_COLOR_F3D && list->num_pts >= 3);
    assert(illumination == XGL_ILLUM_NONE_INTERP_COLOR);
    native_event('R');
    ++strip_calls;
    strip_points = (int)list->num_pts;
    for (i = 0; i < list->num_pts; ++i) {
        assert(submitted_count < (int)(sizeof(submitted_vertices) / sizeof(submitted_vertices[0])));
        memcpy(&point, (const byte *)list->pts.color_f3d + i * sizeof(point), sizeof(point));
        memset(&submitted_vertices[submitted_count], 0, sizeof(submitted_vertices[0]));
        submitted_vertices[submitted_count].x = point.x;
        submitted_vertices[submitted_count].y = point.y;
        submitted_vertices[submitted_count].z = point.z;
        submitted_vertices[submitted_count].color = point.color;
        submitted_plain[submitted_count++] = 1;
    }
}

void xgl_multi_simple_polygon(Xgl_ctx context, Xgl_facet_flags flags,
                              Xgl_facet_list *facets, Xgl_bbox *box,
                              Xgl_usgn32 count, Xgl_pt_list *lists)
{
    Xgl_usgn32 i;
    int j;
    (void)flags;
    native_call();
    assert(!box && count > 0);
    assert(context == xb.scene || context == xb.ui);
    /* Nothing is drawn through a viewport the renderer cut short. */
    assert(mapping != XGL_VDC_MAP_OFF);
    ++polygon_calls;
    if (lists[0].pt_type == XGL_PT_COLOR_F3D) {
        Xgl_pt_color_f3d point;
        assert(lists[0].num_pts == 3 && !facets);
        /* Illumination needs normals: these are only ever drawn unlit. */
        assert(illumination == XGL_ILLUM_NONE_INTERP_COLOR);
        native_event('G');
        for (i = 0; i < count; ++i) {
            /* One call holds points of one kind. */
            assert(lists[i].pt_type == XGL_PT_COLOR_F3D && lists[i].num_pts == 3);
            assert(submitted_count + 3 <= (int)(sizeof(submitted_vertices) / sizeof(submitted_vertices[0])));
            submitted_sources[submitted_count / 3] = lists[i].pts.color_f3d;
            for (j = 0; j < 3; ++j) {
                memcpy(&point, (const byte *)lists[i].pts.color_f3d + j * sizeof(point), sizeof(point));
                memset(&submitted_vertices[submitted_count], 0, sizeof(submitted_vertices[0]));
                submitted_vertices[submitted_count].x = point.x;
                submitted_vertices[submitted_count].y = point.y;
                submitted_vertices[submitted_count].z = point.z;
                submitted_vertices[submitted_count].color = point.color;
                if (!i && !j) submitted_vertex = submitted_vertices[submitted_count];
                submitted_plain[submitted_count++] = 1;
            }
        }
    } else if (lists[0].pt_type == XGL_PT_COLOR_NORMAL_F3D) {
        assert(lists[0].num_pts == 3 && !facets);
        native_event('G');
        /* The renderer owns an SDK-layout-compatible record. Read its bytes
         * like the external native library rather than making host compiler
         * aliasing assumptions between the two C struct types. */
        memcpy(&submitted_vertex, lists[0].pts.color_normal_f3d, sizeof(submitted_vertex));
        for (i = 0; i < count; ++i) {
            assert(lists[i].pt_type == XGL_PT_COLOR_NORMAL_F3D && lists[i].num_pts == 3);
            assert(submitted_count + 3 <= (int)(sizeof(submitted_vertices) / sizeof(submitted_vertices[0])));
            submitted_sources[submitted_count / 3] = lists[i].pts.color_normal_f3d;
            for (j = 0; j < 3; ++j) {
                memcpy(&submitted_vertices[submitted_count],
                       (const byte *)lists[i].pts.color_normal_f3d + j * sizeof(submitted_vertex),
                       sizeof(submitted_vertex));
                submitted_plain[submitted_count++] = 0;
            }
        }
    } else {
        assert(facets && facets->facet_type == XGL_FACET_COLOR);
        /* multi_simple_polygon consumes one list of facet colors, not an
         * array of one-facet descriptors. Every batched quad keeps its color. */
        assert(facets->num_facets == count);
        polygon_color = facets->facets.color_facets[0].color;
        if (context == xb.ui) {
            native_event('Q');
            assert(quad_batch_count < (int)(sizeof(quad_batches) / sizeof(quad_batches[0])));
            quad_batches[quad_batch_count++] = (int)count;
            for (i = 0; i < count; ++i) {
                assert(lists[i].pt_type == XGL_PT_F2D && lists[i].num_pts == 4);
                assert(recorded_quads < (int)(sizeof(recorded_quad_colors) / sizeof(recorded_quad_colors[0])));
                recorded_quad_colors[recorded_quads] = facets->facets.color_facets[i].color;
                memcpy(recorded_quad_points[recorded_quads], lists[i].pts.f2d,
                       sizeof(recorded_quad_points[recorded_quads]));
                assert(queued_quad_count < (int)(sizeof(queued_quad_lists) / sizeof(queued_quad_lists[0])));
                queued_quad_lists[queued_quad_count] = &lists[i];
                queued_quad_facets[queued_quad_count] = &facets->facets.color_facets[i];
                queued_quad_indices[queued_quad_count++] = recorded_quads;
                ++recorded_quads;
            }
        } else native_event('A');
    }
}

static int space_mode;

static void mock_glyph(int ch, Xgl_bounds_f2d *bounds, Xgl_pt_f2d *advance)
{
    assert(ch >= 32 && ch <= 126);
    if (ch == ' ') {
        /* No ink. A monospaced font advances one glyph cell; space_mode
         * models a proportional font with a narrower space. */
        bounds->xmin = bounds->xmax = bounds->ymin = bounds->ymax = 0;
        advance->x = (space_mode ? .35f : .7f) * text_height;
        advance->y = 0;
        return;
    }
    bounds->xmin = -.1f * text_height;
    bounds->xmax = .6f * text_height;
    bounds->ymin = 0;
    bounds->ymax = .8f * text_height;
    if (ch == 'g') { bounds->ymin = -.3f * text_height; bounds->ymax = .5f * text_height; }
    if (ch == '|') bounds->xmax = bounds->xmin;
    if (ch == '-') bounds->ymin = bounds->ymax = .3f * text_height;
    if (ch == '.') { bounds->xmax = bounds->xmin; bounds->ymax = bounds->ymin; }
    advance->x = .7f * text_height;
    advance->y = 0;
    if (vertical_advance && ch == 'g') advance->y = .1f * text_height;
    if (proportional_metrics && ch == 'i') {
        bounds->xmax = .1f * text_height;
        advance->x = .3f * text_height;
    }
    if (proportional_metrics && ch == 'W') {
        bounds->xmax = .8f * text_height;
        advance->x = .95f * text_height;
    }
}

static float mock_spacing(void)
{
    if (spacing_mode == 2) return 0;
    return current_spacing * (spacing_mode == 1 ? 1 : text_height);
}

void xgl_stroke_text_extent(Xgl_ctx context, void *string,
                            Xgl_bounds_f2d *bounds, Xgl_pt_f2d *advance)
{
    const char *text;
    Xgl_bounds_f2d glyph;
    Xgl_pt_f2d step;
    float cursor, cursor_y;
    int first;
    native_call();
    assert(context == xb.ui && text_height > 0);
    ++extent_calls;
    text = (const char *)string; cursor = cursor_y = 0; first = 1;
    while (*text) {
        mock_glyph((unsigned char)*text++, &glyph, &step);
        glyph.xmin += cursor; glyph.xmax += cursor;
        glyph.ymin += cursor_y; glyph.ymax += cursor_y;
        if (first) { *bounds = glyph; first = 0; }
        else {
            if (glyph.xmin < bounds->xmin) bounds->xmin = glyph.xmin;
            if (glyph.xmax > bounds->xmax) bounds->xmax = glyph.xmax;
            if (glyph.ymin < bounds->ymin) bounds->ymin = glyph.ymin;
            if (glyph.ymax > bounds->ymax) bounds->ymax = glyph.ymax;
        }
        cursor += step.x + mock_spacing();
        cursor_y += step.y;
    }
    advance->x = cursor; advance->y = cursor_y;
}

void xgl_stroke_text(Xgl_ctx context, void *string, void *origin, void *direction)
{
    const char *text;
    Xgl_bounds_f2d bounds;
    Xgl_pt_f2d advance;
    float cursor, cursor_y;
    native_call();
    assert(context == xb.ui && !direction && *(char *)string);
    native_event('T');
    assert(text_calls < 4096 && queued_count < 4096);
    recorded_position[text_calls++] = *(Xgl_pt_f2d *)origin;
    queued_position[queued_count] = (Xgl_pt_f2d *)origin;
    queued_string[queued_count] = (const char *)string;
    assert(strlen((const char *)string) <= XGL_UI_TEXT_RUN);
    strcpy(queued_string_copy[queued_count], (const char *)string);
    queued_copy[queued_count++] = *(Xgl_pt_f2d *)origin;
    text = (const char *)string; cursor = cursor_y = 0;
    assert(((const char *)string)[strlen((const char *)string) - 1] != ' ');
    while (*text) {
        if (*text != ' ') {
            assert(glyph_count < 8192);
            recorded_glyph[glyph_count] = *text;
            recorded_glyph_position[glyph_count] = *(Xgl_pt_f2d *)origin;
            recorded_glyph_position[glyph_count].y += cursor_y;
            recorded_glyph_position[glyph_count++].x += cursor;
        }
        mock_glyph((unsigned char)*text++, &bounds, &advance);
        cursor += advance.x + mock_spacing();
        cursor_y += advance.y;
    }
}

void xgl_window_raster_resize(Xgl_win_ras raster) { native_call(); assert(raster == xb.raster); }
void xgl_close(Xgl_sys_state system) { native_call(); assert(system == xb.system); ++close_calls; }

static void reset_backend(void)
{
    int i;
    memset(&xb, 0, sizeof(xb));
    memset(&vid, 0, sizeof(vid));
    memset(&r_refdef, 0, sizeof(r_refdef));
    memset(&cl, 0, sizeof(cl));
    memset(cl_dlights, 0, sizeof(cl_dlights));
    memset(r_origin, 0, sizeof(r_origin));
    memset(vpn, 0, sizeof(vpn));
    memset(vright, 0, sizeof(vright));
    memset(vup, 0, sizeof(vup));
    memset(&injected_error, 0, sizeof(injected_error));
    thread_on = thread_busy = thread_inside = 0;
    read_inputs = switch_waits = thread_switches = close_calls = switch_error = 0;
    xb.system = &handles[0]; xb.raster = &handles[1];
    xb.scene = &handles[2]; xb.ui = &handles[3];
    xb.model = &handles[4]; xb.view = &handles[5];
    for (i = 0; i < 6; ++i) xb.lights[i] = &handles[6 + i];
    xb.width = vid.width = 640; xb.height = vid.height = 480;
    xb.maximum_z = 16777215;
    xb.frame = 1; xb.current_text_height = xb.current_text_spacing = -1;
    xb.applied_lit = xb.applied_zwrite = xb.applied_mask = -1; xb.applied_opacity = -1;
    xgl_ambient.value = 1; xgl_maxlights.value = 4; r_dynamic.value = 1;
    xgl_lightfalloff.value = 8; xgl_lightrange.value = 2;
    xgl_uiwait.value = 1;
    switch_sets = ambient_sets = 0;
    memset(switches, 0, sizeof(switches));
    for (i = 0; i < 95; ++i) xb.glyphs[i][0] = (char)(i + 32);
    for (i = 0; i < 256; ++i) gammatable[i] = (byte)i;
    for (i = 0; i < XGL_BATCH_TRIANGLES; ++i) {
        xb.lists[i].pt_type = XGL_PT_COLOR_NORMAL_F3D;
        xb.lists[i].num_pts = 3;
        xb.lists[i].pts.color_normal_f3d = (Xgl_pt_color_normal_f3d *)(xb.points + i * 3);
    }
    clear_calls = swap_calls = polygon_calls = text_calls = extent_calls = flush_calls = 0;
    text_color_sets = audio_updates = submitted_count = 0;
    strip_calls = strip_points = 0;
    glyph_count = spacing_mode = proportional_metrics = vertical_advance = 0;
    space_mode = 0;
    current_spacing = 0;
    memset(profile_counts, 0, sizeof(profile_counts));
    memset(profile_sections, 0, sizeof(profile_sections));
    recorded_quads = quad_batch_count = native_event_count = 0;
    native_events[0] = 0;
    queued_count = queued_quad_count = 0;
    actions = orientation = clip_planes = hlhsr = illumination = 0;
    mapping = XGL_VDC_MAP_ALL;
    viewport_sets = viewport_gets = viewport_origin = 0;
    memset(&dc_viewport, 0, sizeof(dc_viewport));
    dc_viewport.xmax = 639; dc_viewport.ymax = 479; dc_viewport.zmax = 16777215;
    clear_viewport = dc_viewport;
    write_mask = 0; transparency = freeze_z = 0;
    transparency_sets = 0;
    r_refdef.vrect.x = 40; r_refdef.vrect.y = 30;
    r_refdef.vrect.width = 560; r_refdef.vrect.height = 400;
    r_refdef.fov_x = r_refdef.fov_y = 90;
    r_origin[0] = 10; r_origin[1] = 20; r_origin[2] = 30;
    vpn[0] = 1; vright[1] = -1; vup[2] = 1;
}

static void project(float forward, float right, float up, double clip[4])
{
    double world[4];
    int i, j;
    for (i = 0; i < 3; ++i)
        world[i] = r_origin[i] + forward * vpn[i] + right * vright[i] + up * vup[i];
    world[3] = 1;
    for (j = 0; j < 4; ++j) {
        clip[j] = 0;
        for (i = 0; i < 4; ++i) clip[j] += world[i] * view_matrix[i][j];
    }
}

static void check_device_position(const double clip[4], double x, double y)
{
    double device_x, device_y;
    assert(clip[3] > 0);
    device_x = (clip[0] / clip[3] - current_window.xmin) /
        (current_window.xmax - current_window.xmin) * (xb.width - 1);
    device_y = (clip[1] / clip[3] - current_window.ymin) /
        (current_window.ymax - current_window.ymin) * (xb.height - 1);
    assert(fabs(device_x - x) < .001);
    assert(fabs(device_y - y) < .001);
}

static void check_camera_rectangle(double left, double top, double right, double bottom)
{
    double clip[4];
    XGL_BeginScene();
    assert(mapping == XGL_VDC_MAP_ALL && orientation == XGL_Y_DOWN_Z_AWAY);
    assert(hlhsr == XGL_HLHSR_Z_BUFFER && clip_planes != 0);
    assert(current_clip.xmin == -1 && current_clip.xmax == 1);
    assert(current_clip.ymin == -1 && current_clip.ymax == 1);
    assert(current_clip.zmin == 0 && current_clip.zmax == 1);
    assert(current_window.zmin == 0 && current_window.zmax == 1);
    project(0, 0, 0, clip); assert(fabs(clip[3]) < .0001);
    project(100, 0, 0, clip);
    assert(fabs(clip[0]) < .0001 && fabs(clip[1]) < .0001 && fabs(clip[3] - 100) < .0001);
    check_device_position(clip, (left + right) * .5, (top + bottom) * .5);
    /* The near plane sits where the shrunken view weapon needs it. */
    assert(XGL_NEAR_CLIP == .5 && XGL_VIEWMODEL_SCALE * 4 == XGL_NEAR_CLIP);
    project((float)XGL_NEAR_CLIP, 0, 0, clip); assert(fabs(clip[2] / clip[3]) < .0001);
    project(4096, 0, 0, clip); assert(fabs(clip[2] / clip[3] - 1) < .0001);
    project((float)XGL_NEAR_CLIP * .75f, 0, 0, clip); assert(clip[2] < 0);
    project(8192, 0, 0, clip); assert(clip[2] > clip[3]);
    project(100, 100, 100, clip);
    assert(fabs(clip[0] / clip[3] - 1) < .0001);
    assert(fabs(clip[1] / clip[3] + 1) < .0001);
    check_device_position(clip, right, top);
    project(100, -100, -100, clip);
    check_device_position(clip, left, bottom);
    project(100, -100, 100, clip);
    check_device_position(clip, left, top);
    project(100, 100, -100, clip);
    check_device_position(clip, right, bottom);
    project(100, 101, 0, clip);
    assert(clip[0] > current_clip.xmax * clip[3]);
    project(100, 0, 101, clip);
    assert(clip[1] < current_clip.ymin * clip[3]);
}

static void test_camera(void)
{
    reset_backend();
    check_camera_rectangle(40, 30, 599, 429);
    r_refdef.vrect.x = r_refdef.vrect.y = 0;
    r_refdef.vrect.width = 640; r_refdef.vrect.height = 480;
    check_camera_rectangle(0, 0, 639, 479);
    assert(current_window.xmin == -1 && current_window.xmax == 1);
    assert(current_window.ymin == -1 && current_window.ymax == 1);
    XGLB_Resize(800, 600);
    vid.width = 320; vid.height = 240;
    r_refdef.vrect.x = 17; r_refdef.vrect.y = 13;
    r_refdef.vrect.width = 277; r_refdef.vrect.height = 201;
    check_camera_rectangle(42.5, 32.5, 734, 534);
}

static void project_device_row(double y, float distance, double clip[4])
{
    double sy, top, span, normalized, ty;
    sy = (double)xb.height / vid.height;
    top = r_refdef.vrect.y * sy;
    span = r_refdef.vrect.height * sy - 1;
    normalized = -1 + 2 * (y - top) / span;
    ty = 1.0 / tan(r_refdef.fov_y * M_PI / 360.0);
    project(distance, 0, (float)(-distance * normalized / ty), clip);
}

static void check_console_clip_rows(const int *lines, int count)
{
    Xgl_matrix_f3d original_view;
    Xgl_bounds_d3d original_window;
    double sy, top, span, edge, expected, above[4], below[4], crossing[4];
    double fa, fb, fraction;
    int i, j, waits, polygons;
    XGL_SetConsoleClip(0); XGL_BeginScene();
    memcpy(original_view, view_matrix, sizeof(original_view));
    original_window = current_window;
    sy = (double)xb.height / vid.height;
    top = r_refdef.vrect.y * sy;
    span = r_refdef.vrect.height * sy - 1;
    waits = flush_calls; polygons = polygon_calls;
    for (i = 0; i < count; ++i) {
        XGL_SetConsoleClip(lines[i]); XGL_BeginScene();
        assert(xb.scene_active);
        assert(!memcmp(original_view, view_matrix, sizeof(original_view)));
        assert(!memcmp(&original_window, &current_window, sizeof(original_window)));
        assert(current_clip.xmin == -1 && current_clip.xmax == 1);
        assert(current_clip.ymax == 1 && current_clip.zmin == 0 && current_clip.zmax == 1);
        edge = lines[i] * sy - 1;
        if (edge < top) edge = top;
        expected = -1 + 2 * (edge - top) / span;
        assert(fabs(current_clip.ymin - expected) < .0000001);
        project_device_row(edge - .25, 100, above);
        project_device_row(edge + .25, 200, below);
        /* Check the actual homogeneous half-space, at unequal depths. */
        fa = above[1] - current_clip.ymin * above[3];
        fb = below[1] - current_clip.ymin * below[3];
        assert(fa < 0 && fb > 0);
        fraction = fa / (fa - fb);
        for (j = 0; j < 4; ++j) crossing[j] = above[j] + fraction * (below[j] - above[j]);
        assert(fabs(crossing[1] - current_clip.ymin * crossing[3]) < .000001);
        check_device_position(crossing,
            r_refdef.vrect.x * (double)xb.width / vid.width +
            (r_refdef.vrect.width * (double)xb.width / vid.width - 1) * .5, edge);
        /* Below-console content stays at its original screen coordinates. */
        project_device_row(top + span * .9, 100, below);
        check_device_position(below,
            r_refdef.vrect.x * (double)xb.width / vid.width +
            (r_refdef.vrect.width * (double)xb.width / vid.width - 1) * .5,
            top + span * .9);
    }
    assert(flush_calls == waits && polygon_calls == polygons);
}

static void test_console_clip_projection(void)
{
    static const int ordinary[] = {0, 1, 29, 30, 31, 32, 120, 240, 429, 240, 31, 0};
    static const int scaled[] = {0, 12, 13, 14, 24, 120, 213, 14, 0};
    static const int full_view[] = {0, 1, 120, 239, 240, 479, 240, 0};
    int waits;
    reset_backend();
    check_console_clip_rows(ordinary, sizeof(ordinary) / sizeof(ordinary[0]));
    XGL_SetConsoleClip(-10);
    assert(xb.console_lines == 0);
    XGL_SetConsoleClip(10000);
    assert(xb.console_lines == (int)vid.height);
    XGL_BeginFrame();
    assert(!xb.console_lines);
    waits = flush_calls;
    XGL_BeginScene();
    assert(xb.scene_active && current_clip.ymin == -1 && flush_calls == waits);
    XGLB_Resize(800, 600);
    vid.width = 320; vid.height = 240;
    r_refdef.vrect.x = 17; r_refdef.vrect.y = 13;
    r_refdef.vrect.width = 277; r_refdef.vrect.height = 201;
    r_refdef.fov_x = 100; r_refdef.fov_y = 70;
    check_console_clip_rows(scaled, sizeof(scaled) / sizeof(scaled[0]));
    reset_backend();
    r_refdef.vrect.x = r_refdef.vrect.y = 0;
    r_refdef.vrect.width = 640; r_refdef.vrect.height = 480;
    check_console_clip_rows(full_view, sizeof(full_view) / sizeof(full_view[0]));
}

static void test_console_clip_full_cover(void)
{
    xgl_vertex_t raw[3];
    xgl_native_vertex_t native[3];
    Xgl_matrix_f3d original_view;
    Xgl_bounds_d3d original_window, original_clip;
    int count, clears, polygons, waits;
    reset_backend();
    XGL_BeginFrame(); XGL_BeginScene();
    memcpy(original_view, view_matrix, sizeof(original_view));
    original_window = current_window; original_clip = current_clip;
    memset(raw, 0, sizeof(raw)); memset(native, 0, sizeof(native));
    /* A console need cover only the reduced game rectangle, not the status
     * bar, to suppress its geometry. Existing queued draws still flush. */
    XGL_DrawTriangles(raw, 3, 1, 1, 1);
    XGL_SetConsoleClip(430); XGL_BeginScene();
    assert(!xb.scene_active && !xb.ui_active && !xb.overlay_3d && !xb.count);
    assert(polygon_calls == 1 && submitted_count == 3);
    assert(!memcmp(original_view, view_matrix, sizeof(original_view)));
    assert(!memcmp(&original_window, &current_window, sizeof(original_window)));
    assert(!memcmp(&original_clip, &current_clip, sizeof(original_clip)));
    clears = clear_calls; polygons = polygon_calls; waits = flush_calls;
    XGL_DrawTriangles(raw, 3, 1, 1, 1);
    XGL_DrawTrianglesStrided(raw, 3, sizeof(raw[0]), 1, 1, 1, 1);
    XGL_DrawNativeTriangles(native, 3, 1, 1, 1);
    count = 3;
    assert(!XGL_ReserveTriangles(&count, 1, 1, 1) && count == 0);
    XGL_Flush();
    assert(clear_calls == clears && polygon_calls == polygons && flush_calls == waits);
    assert(!xb.count);
    XGL_EndScene();
    assert(flush_calls == waits + 1); /* Existing scene/UI completion. */
    XGL_UIFill(0, 0, 640, 430, 1, 1);
    XGL_UIText(8, 8, "Console", 1, 8, 8);
    assert(!text_calls && xb.ui_active);
    XGL_EndFrame();
    assert(text_calls == 1 && glyph_count == 7);
    assert(swap_calls == 1 && !xb.frame && !xb.scene_active && !xb.ui_active);

    /* BeginFrame drops the old clip; closing the console restores drawing
     * without needing another explicit clip setter. */
    XGL_BeginFrame(); XGL_BeginScene();
    assert(xb.scene_active && !xb.console_lines && current_clip.ymin == -1);
    XGL_DrawTriangles(raw, 3, 2, 1, 1); XGL_Flush();
    assert(submitted_count == 6);
    /* One clear per frame: the view weapon needs no depth clear of its own. */
    assert(clear_calls == clears + 1);
    /* Repeated scene entry after UI also clears the UI state on full cover. */
    XGL_UIText(8, 8, "H", 1, 8, 8);
    assert(xb.ui_active);
    XGL_SetConsoleClip(vid.height); XGL_BeginScene();
    assert(!xb.scene_active && !xb.ui_active && !xb.overlay_3d);
    XGL_UIText(8, 8, "H", 1, 8, 8);
    assert(xb.ui_active);
    XGL_SetConsoleClip(0); XGL_BeginScene();
    assert(xb.scene_active && !xb.ui_active && current_clip.ymin == -1);
    XGL_EndFrame();
    assert(swap_calls == 2);
}

static void test_first_console_frame(void)
{
    float color[3] = {.15f, .1f, .05f};
    reset_backend();
    xb.frame = 0;
    /* The renderer's startup message draws a console frame before any map
     * or scene has been loaded. Exercise that sequence independently. */
    XGL_BeginFrame();
    assert(xb.frame && !xb.scene_active && clear_calls == 1 && !swap_calls);
    assert(mapping == XGL_VDC_MAP_ALL && !clip_planes);
    XGL_UIFillRGB(0, 0, 640, 480, color, 1);
    XGL_UIText(8, 8, "Loading", 1, 8, 8);
    /* Both wait for the end of the UI: background first, then the text. */
    assert(!polygon_calls && !text_calls);
    assert(xb.ui_active && !xb.scene_active);
    XGL_EndFrame();
    assert(polygon_calls == 1 && text_calls == 1 && glyph_count == 7);
    assert(strchr(native_events, 'Q') < strchr(native_events, 'T'));
    assert(strchr(native_events, 'T') < strchr(native_events, 'S'));
    assert(clear_calls == 1 && swap_calls == 1);
    assert(actions == XGL_CTX_NEW_FRAME_SWITCH_BUFFER);
    assert(!xb.frame && !xb.scene_active && !xb.ui_active && !queued_count);
}

static void test_clear_and_lighting(void)
{
    xgl_vertex_t vertices[3];
    float color[3] = {.2f, .3f, .4f};
    reset_backend();
    XGL_UIFillRGB(0, 0, 640, 480, color, .5f);
    assert(mapping == XGL_VDC_MAP_DEVICE);
    assert(write_mask == 0 && freeze_z && transparency == XGL_TRANSP_BLENDED);
    XGL_BeginFrame();
    assert(clear_calls == 1 && actions == (XGL_CTX_NEW_FRAME_CLEAR | XGL_CTX_NEW_FRAME_HLHSR_ACTION));
    assert(mapping == XGL_VDC_MAP_ALL);
    assert(!clip_planes);
    XGL_BeginScene();
    memset(vertices, 0, sizeof(vertices));
    vertices[0].normal[2] = vertices[1].normal[2] = vertices[2].normal[2] = 1;
    XGL_DrawTriangles(vertices, 3, 2, 1, 1);
    XGL_Flush();
    assert(illumination == XGL_ILLUM_PER_VERTEX && switches[5]);
    assert(fabs(current_ambient - .5f) < .0001);
    assert(submitted_vertex.normal.z == 1);
    XGL_DrawTriangles(vertices, 3, 1, 1, 1);
    XGL_Flush();
    assert(!switches[5] && fabs(current_ambient - 1) < .0001);
    assert(switch_sets == 2 && ambient_sets == 2);
    XGL_DrawTriangles(vertices, 3, 0, .5f, 0);
    XGL_Flush();
    assert(illumination == XGL_ILLUM_NONE_INTERP_COLOR && write_mask == 0);
    assert(clear_calls == 1);
    /* Unlit drawing ignores the lights: neither they nor the ambient level
     * are touched on the way out of illumination. */
    assert(switch_sets == 2 && ambient_sets == 2);
    /* Three batches in three different states; an unchanged state is free. */
    assert(profile_counts[XGL_PROFILE_STATE_CHANGES] == 3);
    assert(profile_sections[XGL_PROFILE_STATE] == 3);
    XGL_DrawTriangles(vertices, 3, 0, .5f, 0);
    XGL_Flush();
    assert(profile_counts[XGL_PROFILE_STATE_CHANGES] == 3);
}

/* A frame can ask its clear to leave the status bar's rows alone. The
 * viewport is cut short for the clear only, the way the benchmark's probe
 * did it on the device, and nothing is drawn until XGL's own mapping of the
 * whole window is back. */
static void test_frame_keep(void)
{
    xgl_vertex_t raw[3];
    int i;
    reset_backend();
    memset(raw, 0, sizeof(raw));
    /* Unasked, a frame clears the whole window and touches no viewport. */
    XGL_BeginFrame();
    assert(clear_calls == 1 && !viewport_sets && !viewport_gets);
    assert(clear_viewport.ymax == 479 && XGL_FrameKeepStreak() == 0);
    assert(!profile_counts[XGL_PROFILE_BAR_KEPT]);
    XGL_EndFrame();
    /* Asked: XGL's viewport is read once, the clear stops 48 rows short of
     * the bottom, and the mapping is whole again afterwards. */
    for (i = 1; i <= 3; ++i) {
        XGL_SetFrameKeep(48);
        XGL_BeginFrame();
        assert(clear_calls == 1 + i && viewport_gets == 1 && viewport_sets == 2 * i);
        assert(clear_viewport.ymin == 0 && clear_viewport.ymax == 479 - 48);
        assert(clear_viewport.xmin == 0 && clear_viewport.xmax == 639);
        assert(mapping == XGL_VDC_MAP_ALL && dc_viewport.ymax == 479);
        assert(XGL_FrameKeepStreak() == i);
        assert(profile_counts[XGL_PROFILE_BAR_KEPT] == (unsigned long)i);
        XGL_BeginScene();
        XGL_DrawTriangles(raw, 3, 0, 1, 1);
        XGL_UIFill(0, 0, 8, 8, 1, 1);
        XGL_EndFrame();
    }
    /* The request is for one frame. */
    XGL_BeginFrame();
    assert(clear_viewport.ymax == 479 && XGL_FrameKeepStreak() == 0 && viewport_sets == 6);
    XGL_EndFrame();
    /* Other rows are another bar: the count starts again. */
    XGL_SetFrameKeep(48); XGL_BeginFrame(); XGL_EndFrame();
    XGL_SetFrameKeep(48); XGL_BeginFrame(); XGL_EndFrame();
    assert(XGL_FrameKeepStreak() == 2);
    XGL_SetFrameKeep(24); XGL_BeginFrame();
    assert(clear_viewport.ymax == 479 - 24 && XGL_FrameKeepStreak() == 1);
    XGL_EndFrame();
    /* Nothing sensible is left to clear, or to keep. */
    XGL_SetFrameKeep(480); XGL_BeginFrame();
    assert(clear_viewport.ymax == 479 && XGL_FrameKeepStreak() == 0);
    XGL_EndFrame();
    XGL_SetFrameKeep(-5); XGL_BeginFrame();
    assert(clear_viewport.ymax == 479 && XGL_FrameKeepStreak() == 0);
    XGL_EndFrame();
    /* A screen row must be a device row. */
    vid.height = 240;
    XGL_SetFrameKeep(24); XGL_BeginFrame();
    assert(clear_viewport.ymax == 479 && XGL_FrameKeepStreak() == 0);
    XGL_EndFrame();
    vid.height = 480;
    /* A resized window has new buffers and another viewport. */
    XGL_SetFrameKeep(48); XGL_BeginFrame(); XGL_EndFrame();
    XGL_SetFrameKeep(48); XGL_BeginFrame(); XGL_EndFrame();
    assert(XGL_FrameKeepStreak() == 2 && viewport_gets == 1);
    XGLB_Resize(320, 240);
    vid.width = 320; vid.height = 240;
    assert(XGL_FrameKeepStreak() == 0);
    mapping = XGL_VDC_MAP_ALL;
    dc_viewport.xmax = 319; dc_viewport.ymax = 239;
    XGL_SetFrameKeep(48); XGL_BeginFrame();
    assert(viewport_gets == 2 && clear_viewport.ymax == 239 - 48 && XGL_FrameKeepStreak() == 1);
    XGL_EndFrame();

    /* A device whose viewport is not the window's rows from the top is left
     * alone: everything is cleared, and the caller is told. */
    reset_backend();
    viewport_origin = 16; dc_viewport.ymin = 16; dc_viewport.ymax = 16 + 479;
    for (i = 0; i < 2; ++i) {
        XGL_SetFrameKeep(48); XGL_BeginFrame();
        assert(viewport_gets == 1 && !viewport_sets && XGL_FrameKeepStreak() == 0);
        assert(clear_viewport.ymin == 16 && clear_viewport.ymax == 16 + 479);
        assert(!profile_counts[XGL_PROFILE_BAR_KEPT]);
        XGL_EndFrame();
    }
}

/* Text waits in the backend's queue; these contracts look at it drawn. */
static void ui_now(void) { submit_ui_text(); }

static void test_fonts_and_gamma(void)
{
    int extents, i;
    float original_height, color[3] = {0, .5f, 1};
    xgl_vertex_t vertices[3];
    reset_backend();
    XGL_UIText(10, 20, "Hg|-. ", 1, 8, 8);
    assert(!text_calls && extent_calls == 98); /* Measured when asked for. */
    ui_now();
    assert(text_calls == 4 && glyph_count == 5 && extent_calls == 98);
    for (i = 1; i < 5; ++i)
        assert(recorded_glyph_position[i].y == recorded_glyph_position[0].y);
    extents = extent_calls; original_height = text_height;
    XGL_UIText(10, 40, "H", 1, 8, 8);
    assert(extent_calls == extents);
    XGL_UIText(10, 60, "H", 1, 16, 16);
    assert(extent_calls == extents + 98 && text_height > original_height);
    XGL_UIText(10, 80, "H", 1, 8, 8);
    assert(extent_calls == extents + 98);
    /* Drawn by size: the two small runs first, then the large one, with
     * one change of height where the calls in order would have made two. */
    ui_now();
    assert(text_calls == 7 && text_height > original_height);
    assert(recorded_position[4].y < recorded_position[5].y);
    assert(recorded_position[5].y > recorded_position[6].y);
    XGL_UIFlush();
    assert(queued_count == 0);
    for (i = 0; i < 256; ++i) gammatable[i] = (byte)(255 - i);
    xgl_palette[3] = 64; xgl_palette[4] = 128; xgl_palette[5] = 255;
    XGL_BeginFrame();
    XGL_UIText(0, 0, "H", 1, 8, 8);
    ui_now();
    assert(fabs(text_color.rgb.r - 191.0 / 255) < .0001);
    assert(fabs(text_color.rgb.g - 127.0 / 255) < .0001 && text_color.rgb.b == 0);
    XGL_UIFillRGB(0, 0, 8, 8, color, 1);
    XGL_UIFlush();
    assert(polygon_color.rgb.r == 1 && polygon_color.rgb.b == 0);
    assert(fabs(polygon_color.rgb.g - 127.0 / 255) < .0001);
    XGL_BeginScene();
    memset(vertices, 0, sizeof(vertices));
    vertices[0].color[0] = -.5f; vertices[0].color[1] = .5f; vertices[0].color[2] = 2;
    XGL_DrawTriangles(vertices, 3, 1, 1, 1); XGL_Flush();
    assert(submitted_vertex.color.rgb.r == 1 && submitted_vertex.color.rgb.b == 0);
    assert(fabs(submitted_vertex.color.rgb.g - 127.0 / 255) < .0001);
}

static void test_strided_prepared_colors(void)
{
    typedef struct {
        xgl_vertex_t draw;
        unsigned long unrelated[5];
    } padded_vertex_t;
    padded_vertex_t vertices[XGL_BATCH_TRIANGLES * 3 + 3];
    xgl_vertex_t raw[3];
    unsigned int revision;
    int i, count;
    reset_backend();
    revision = XGL_ColorRevision();
    assert(revision != 0 && XGL_ColorRevision() == revision);
    XGL_BeginFrame();
    assert(XGL_ColorRevision() == revision);
    for (i = 0; i < 256; ++i) gammatable[i] = (byte)(255 - i);
    XGL_BeginFrame();
    assert(XGL_ColorRevision() != revision);
    revision = XGL_ColorRevision();
    XGL_BeginFrame();
    assert(XGL_ColorRevision() == revision);
    XGL_BeginScene();
    count = (int)(sizeof(vertices) / sizeof(vertices[0]));
    memset(vertices, 0xcd, sizeof(vertices));
    for (i = 0; i < count; ++i) {
        vertices[i].draw.position[0] = (float)i;
        vertices[i].draw.position[1] = (float)i + .25f;
        vertices[i].draw.position[2] = (float)i + .5f;
        vertices[i].draw.normal[0] = 0;
        vertices[i].draw.normal[1] = 0;
        vertices[i].draw.normal[2] = 1;
        vertices[i].draw.color[0] = 0;
        vertices[i].draw.color[1] = .5f;
        vertices[i].draw.color[2] = 1;
        XGL_PrepareColor(vertices[i].draw.color);
    }
    XGL_DrawTrianglesStrided(&vertices[0].draw, count, sizeof(vertices[0]), 1, 1, 1, 1);
    XGL_Flush();
    assert(submitted_count == count && polygon_calls == 2);
    for (i = 0; i < count; ++i) {
        assert(submitted_vertices[i].x == (float)i);
        assert(submitted_vertices[i].y == (float)i + .25f);
        assert(submitted_vertices[i].z == (float)i + .5f);
        assert(submitted_vertices[i].normal.z == 1);
        assert(submitted_vertices[i].color.rgb.r == 1 && submitted_vertices[i].color.rgb.b == 0);
        assert(fabs(submitted_vertices[i].color.rgb.g - 127.0 / 255) < .0001);
    }
    /* The existing entry point still accepts raw colors and applies gamma
     * once; prepared cache colors must not receive that conversion again. */
    memset(raw, 0, sizeof(raw));
    for (i = 0; i < 3; ++i) { raw[i].color[1] = .5f; raw[i].color[2] = 1; }
    XGL_DrawTriangles(raw, 3, 1, 1, 1);
    XGL_Flush();
    assert(submitted_vertex.color.rgb.r == 1 && submitted_vertex.color.rgb.b == 0);
    assert(fabs(submitted_vertex.color.rgb.g - 127.0 / 255) < .0001);
}

static void fill_native_vertices(xgl_native_vertex_t *vertices, int count, int first)
{
    int i;
    for (i = 0; i < count; ++i) {
        vertices[i].position[0] = (float)(first + i);
        vertices[i].position[1] = .25f;
        vertices[i].position[2] = .5f;
        vertices[i].normal[0] = vertices[i].normal[1] = 0;
        vertices[i].normal[2] = 1;
        vertices[i].color.rgb[0] = .2f;
        vertices[i].color.rgb[1] = .4f;
        vertices[i].color.rgb[2] = .6f;
    }
}

static void test_native_batches(void)
{
    xgl_native_vertex_t cached[XGL_BATCH_TRIANGLES * 3 + 3], *reserved;
    xgl_vertex_t raw[3];
    int i, count, total;
    reset_backend();
    count = 3;
    assert(!XGL_ReserveTriangles(&count, 1, 1, 1) && count == 0);
    XGL_BeginScene();
    fill_native_vertices(cached, XGL_BATCH_TRIANGLES * 3 + 3, 0);
    XGL_DrawNativeTriangles(cached, 6, 1, 1, 1);
    assert(xb.count == 6 && !polygon_calls);
    assert((const void *)xb.lists[0].pts.color_normal_f3d == cached);
    count = XGL_BATCH_TRIANGLES * 3;
    reserved = XGL_ReserveTriangles(&count, 1, 1, 1);
    assert(reserved == xb.points + 6 && count == XGL_BATCH_TRIANGLES * 3 - 6);
    fill_native_vertices(reserved, count, 6);
    assert(!polygon_calls); /* a full reservation is not submitted unfilled */
    XGL_Flush();
    assert(submitted_count == XGL_BATCH_TRIANGLES * 3 && polygon_calls == 1);
    assert(submitted_sources[0] == cached && submitted_sources[1] == cached + 3);
    for (i = 0; i < submitted_count; ++i) {
        assert(submitted_vertices[i].x == (float)i);
        assert(submitted_vertices[i].normal.z == 1);
        assert(submitted_vertices[i].color.rgb.r == .2f);
    }
    assert(profile_counts[XGL_PROFILE_NATIVE_CACHED_VERTICES] == 6);
    assert(profile_counts[XGL_PROFILE_NATIVE_DIRECT_VERTICES] == (unsigned long)count);
    assert(!profile_counts[XGL_PROFILE_VERTEX_PACKED]);
    /* Native volatile submission has consumed the records before a cached
     * mesh or the owned batch can be changed/reused. */
    cached[0].position[0] = -99;
    reserved[0].position[0] = -88;
    assert(submitted_vertices[0].x == 0 && submitted_vertices[6].x == 6);

    reset_backend(); XGL_BeginScene();
    fill_native_vertices(cached, XGL_BATCH_TRIANGLES * 3 + 3, 0);
    XGL_DrawNativeTriangles(cached, XGL_BATCH_TRIANGLES * 3 + 3, 1, 1, 1);
    assert(polygon_calls == 1 && xb.count == 3);
    memset(raw, 0, sizeof(raw));
    for (i = 0; i < 3; ++i) { raw[i].position[0] = 771.0f + i; raw[i].color[0] = 1; }
    XGL_DrawTriangles(raw, 3, 1, 1, 1);
    count = 3;
    reserved = XGL_ReserveTriangles(&count, 1, 1, 1);
    assert(reserved && count == 3);
    fill_native_vertices(reserved, count, 774);
    XGL_Flush();
    total = XGL_BATCH_TRIANGLES * 3 + 9;
    assert(submitted_count == total && polygon_calls == 2);
    for (i = 0; i < total; ++i) assert(submitted_vertices[i].x == (float)i);
    assert(submitted_sources[256] == cached + XGL_BATCH_TRIANGLES * 3);
    assert(submitted_sources[257] == xb.points + 3);
    assert(submitted_sources[258] == xb.points + 6);
    assert(profile_counts[XGL_PROFILE_NATIVE_CACHED_VERTICES] == 771);
    assert(profile_counts[XGL_PROFILE_NATIVE_DIRECT_VERTICES] == 3);
    assert(profile_counts[XGL_PROFILE_VERTEX_PACKED] == 3);

    /* State boundaries flush completed borrowed and reserved records. */
    reset_backend(); XGL_BeginScene();
    XGL_DrawNativeTriangles(cached, 3, 1, 1, 1);
    count = 3;
    reserved = XGL_ReserveTriangles(&count, 0, .5f, 0);
    assert(polygon_calls == 1 && count == 3);
    fill_native_vertices(reserved, count, 3);
    XGL_Flush();
    assert(polygon_calls == 2 && submitted_count == 6);
    assert(illumination == XGL_ILLUM_NONE_INTERP_COLOR);
    assert(transparency == XGL_TRANSP_BLENDED && freeze_z && !write_mask);
    count = 3;
    assert(!XGL_ReserveTriangles(&count, 1, 0, 1) && !count);
    XGL_DrawNativeTriangles(cached, 3, 1, 0, 1);
    assert(!xb.count && polygon_calls == 2);
}

static void fill_color_vertices(xgl_color_vertex_t *vertices, int count, int first)
{
    int i;
    for (i = 0; i < count; ++i) {
        vertices[i].position[0] = (float)(first + i);
        vertices[i].position[1] = .25f;
        vertices[i].position[2] = .5f;
        vertices[i].color.rgb[0] = .2f;
        vertices[i].color.rgb[1] = .4f;
        vertices[i].color.rgb[2] = .6f;
    }
}

/* Unlit geometry is submitted as points without normals. A polygon call
 * holds points of one kind, so the two kinds never share a batch. */
static void test_color_batches(void)
{
    static xgl_color_vertex_t cached[XGL_BATCH_TRIANGLES * 3 + 3];
    xgl_color_vertex_t *reserved;
    xgl_native_vertex_t normals[3], *lit;
    xgl_vertex_t raw[3];
    unsigned long changes;
    int i, count, total;
    reset_backend();
    /* Without a scene nothing is lent, reserved or drawn. */
    fill_color_vertices(cached, XGL_BATCH_TRIANGLES * 3 + 3, 0);
    count = 3;
    assert(!XGL_ReserveColorTriangles(&count, 1, 1) && count == 0);
    XGL_DrawColorTriangles(cached, 3, 1, 1);
    assert(!xb.count);
    XGL_BeginScene();
    XGL_DrawColorTriangles(cached, 6, 1, 1);
    assert(xb.count == 6 && !polygon_calls);
    assert(xb.lists[0].pt_type == XGL_PT_COLOR_F3D && xb.lists[0].num_pts == 3);
    assert((const void *)xb.lists[0].pts.color_f3d == cached);
    assert((const void *)xb.lists[1].pts.color_f3d == cached + 3);
    /* Borrowed and reserved records of the same kind share a batch. */
    count = XGL_BATCH_TRIANGLES * 3;
    reserved = XGL_ReserveColorTriangles(&count, 1, 1);
    assert(reserved == xb.color_points + 6 && count == XGL_BATCH_TRIANGLES * 3 - 6);
    fill_color_vertices(reserved, count, 6);
    assert(!polygon_calls);
    XGL_Flush();
    assert(submitted_count == XGL_BATCH_TRIANGLES * 3 && polygon_calls == 1);
    assert(illumination == XGL_ILLUM_NONE_INTERP_COLOR);
    assert(submitted_sources[0] == cached && submitted_sources[2] == xb.color_points + 6);
    for (i = 0; i < submitted_count; ++i) {
        assert(submitted_plain[i] && submitted_vertices[i].x == (float)i);
        assert(submitted_vertices[i].y == .25f && submitted_vertices[i].z == .5f);
        assert(submitted_vertices[i].color.rgb.r == .2f && submitted_vertices[i].color.rgb.g == .4f);
        assert(submitted_vertices[i].color.rgb.b == .6f);
    }
    assert(profile_counts[XGL_PROFILE_NATIVE_CACHED_VERTICES] == 6);
    assert(profile_counts[XGL_PROFILE_NATIVE_DIRECT_VERTICES] == (unsigned long)count);

    /* More than a batch is split; the remainder waits for the next flush. */
    reset_backend(); XGL_BeginScene();
    XGL_DrawColorTriangles(cached, XGL_BATCH_TRIANGLES * 3 + 3, 1, 1);
    assert(polygon_calls == 1 && xb.count == 3);
    /* Unlit triangles through the general entry points are packed the same
     * way and join that batch. */
    memset(raw, 0, sizeof(raw));
    for (i = 0; i < 3; ++i) {
        raw[i].position[0] = 771.0f + i; raw[i].normal[2] = 1; raw[i].color[0] = 1;
    }
    XGL_DrawTriangles(raw, 3, 0, 1, 1);
    assert(xb.count == 6 && polygon_calls == 1);
    assert((const void *)xb.lists[1].pts.color_f3d == xb.color_points + 3);
    XGL_Flush();
    total = XGL_BATCH_TRIANGLES * 3 + 6;
    assert(submitted_count == total && polygon_calls == 2);
    for (i = 0; i < total; ++i) assert(submitted_plain[i] && submitted_vertices[i].x == (float)i);
    assert(profile_counts[XGL_PROFILE_VERTEX_PACKED] == 3);

    /* A change of kind ends the batch even when the drawing state is the
     * same, and is not a state change. */
    reset_backend(); XGL_BeginScene();
    XGL_DrawColorTriangles(cached, 3, 1, 1);
    XGL_Flush();
    changes = profile_counts[XGL_PROFILE_STATE_CHANGES];
    XGL_DrawColorTriangles(cached, 3, 1, 1);
    count = 3;
    lit = XGL_ReserveTriangles(&count, 0, 1, 1);
    assert(lit == xb.points && count == 3 && polygon_calls == 2 && xb.count == 3);
    assert(xb.lists[0].pt_type == XGL_PT_COLOR_NORMAL_F3D);
    fill_native_vertices(lit, 3, 3);
    XGL_DrawColorTriangles(cached + 6, 3, 1, 1);
    assert(polygon_calls == 3 && xb.count == 3 && xb.lists[0].pt_type == XGL_PT_COLOR_F3D);
    XGL_Flush();
    assert(polygon_calls == 4 && submitted_count == 12);
    assert(submitted_plain[0] && submitted_plain[3] && !submitted_plain[6] && submitted_plain[9]);
    assert(submitted_vertices[6].normal.z == 1 && submitted_vertices[9].x == 6);
    assert(profile_counts[XGL_PROFILE_STATE_CHANGES] == changes);

    /* Illuminated triangles keep their normals; the unlit ones that follow
     * drop them, with the one state change between. */
    reset_backend(); XGL_BeginScene();
    fill_native_vertices(normals, 3, 0);
    XGL_DrawNativeTriangles(normals, 3, 1, 1, 1);
    XGL_DrawTrianglesStrided(raw, 3, sizeof(raw[0]), 1, 1, 1, 1);
    assert(!polygon_calls && xb.count == 6);
    XGL_DrawColorTriangles(cached, 3, 1, 1);
    assert(polygon_calls == 1 && submitted_count == 6 && illumination == XGL_ILLUM_PER_VERTEX);
    assert(!submitted_plain[0] && !submitted_plain[3]);
    XGL_DrawTrianglesStrided(raw, 3, sizeof(raw[0]), 0, 1, 1, 1);
    XGL_Flush();
    assert(polygon_calls == 2 && submitted_count == 12);
    assert(submitted_plain[6] && submitted_plain[9]);
    assert(submitted_vertices[9].x == 771 && submitted_vertices[9].color.rgb.r == 1);
    assert(profile_counts[XGL_PROFILE_STATE_CHANGES] == 2);

    /* Blended, depth-preserving use (water) and invisible geometry. */
    reset_backend(); XGL_BeginScene();
    XGL_DrawColorTriangles(cached, 3, .5f, 0);
    XGL_Flush();
    assert(polygon_calls == 1 && transparency == XGL_TRANSP_BLENDED && freeze_z && !write_mask);
    XGL_DrawColorTriangles(cached, 3, 0, 1);
    count = 3;
    assert(!XGL_ReserveColorTriangles(&count, 0, 1) && !count);
    assert(!xb.count && polygon_calls == 1);
}

static void test_color_strips(void)
{
    xgl_color_vertex_t points[8], cached[6];
    xgl_native_vertex_t normals[3];
    int i;
    reset_backend();
    fill_color_vertices(points, 8, 0);
    fill_color_vertices(cached, 6, 100);
    /* Without a scene, or without three points, nothing is drawn. */
    XGL_DrawColorStrip(points, 8, 1, 1);
    XGL_BeginScene();
    XGL_DrawColorStrip(points, 2, 1, 1);
    XGL_DrawColorStrip(NULL, 8, 1, 1);
    assert(!strip_calls && !submitted_count);
    /* A strip is one native call, made at once. Triangles of the same
     * state that wait in the batch stay there. */
    XGL_DrawColorTriangles(cached, 6, 1, 1);
    XGL_DrawColorStrip(points, 8, 1, 1);
    assert(strip_calls == 1 && strip_points == 8 && !polygon_calls && xb.count == 6);
    assert(submitted_count == 8 && illumination == XGL_ILLUM_NONE_INTERP_COLOR);
    for (i = 0; i < 8; ++i) {
        assert(submitted_plain[i] && submitted_vertices[i].x == (float)i);
        assert(submitted_vertices[i].y == .25f && submitted_vertices[i].color.rgb.b == .6f);
    }
    assert(profile_counts[XGL_PROFILE_TRIANGLES] == 6);
    assert(profile_counts[XGL_PROFILE_STRIP_CALLS] == 1);
    assert(profile_counts[XGL_PROFILE_STRIP_TRIANGLES] == 6);
    assert(profile_counts[XGL_PROFILE_NATIVE_DIRECT_VERTICES] == 8);
    assert(profile_counts[XGL_PROFILE_STATE_CHANGES] == 1 && profile_sections[XGL_PROFILE_SUBMIT] == 1);
    XGL_DrawColorStrip(points + 2, 3, 1, 1);
    assert(strip_calls == 2 && strip_points == 3 && profile_counts[XGL_PROFILE_STATE_CHANGES] == 1);
    XGL_Flush();
    assert(polygon_calls == 1 && submitted_count == 8 + 3 + 6);
    assert(profile_counts[XGL_PROFILE_TRIANGLES] == 6 + 1 + 2);
    assert(profile_counts[XGL_PROFILE_STRIP_TRIANGLES] == 7);
    /* A strip has no normals and is unlit: illuminated triangles that
     * wait are sent first, with the one state change between. */
    reset_backend(); XGL_BeginScene();
    fill_native_vertices(normals, 3, 0);
    XGL_DrawNativeTriangles(normals, 3, 1, 1, 1);
    XGL_DrawColorStrip(points, 5, 1, 1);
    assert(polygon_calls == 1 && strip_calls == 1 && !xb.count);
    assert(strchr(native_events, 'G') < strchr(native_events, 'R'));
    assert(illumination == XGL_ILLUM_NONE_INTERP_COLOR);
    assert(profile_counts[XGL_PROFILE_STATE_CHANGES] == 2);
    /* Blended triangles that wait go first as well: their order shows. */
    reset_backend(); XGL_BeginScene();
    XGL_DrawColorTriangles(cached, 3, .5f, 0);
    XGL_DrawColorStrip(points, 4, .5f, 0);
    assert(polygon_calls == 1 && strip_calls == 1 && !xb.count);
    assert(strchr(native_events, 'G') < strchr(native_events, 'R'));
    assert(transparency == XGL_TRANSP_BLENDED && freeze_z && !write_mask);
    /* Triangles after a strip join a batch of the strip's state. */
    XGL_DrawColorTriangles(cached, 3, .5f, 0);
    assert(polygon_calls == 1 && xb.count == 3);
    XGL_Flush();
    assert(profile_counts[XGL_PROFILE_STATE_CHANGES] == 1);
    /* Invisible geometry is not sent. */
    XGL_DrawColorStrip(points, 4, 0, 1);
    assert(strip_calls == 1);
}

static void test_prepared_palette(void)
{
    float expected[3], actual[3];
    int i, component, pass;
    reset_backend();
    for (i = 0; i < 768; ++i) xgl_palette[i] = (byte)(i * 73);
    for (pass = 0; pass < 2; ++pass) {
        for (i = 0; i < 256; ++i) gammatable[i] = (byte)(pass ? 255 - i : i);
        XGL_BeginFrame();
        for (i = 0; i < 256; ++i) {
            for (component = 0; component < 3; ++component)
                expected[component] = xgl_palette[i * 3 + component] / 255.0f;
            XGL_PrepareColor(expected);
            XGL_PreparePaletteColor(i + 256, actual);
            assert(!memcmp(expected, actual, sizeof(expected)));
        }
    }
}

static void check_text_cells(const char *text, float x, float y,
                             float cell, float height, int first)
{
    xgl_font_size_t *font;
    const Xgl_bounds_f2d *bounds;
    float sx, sy, expected;
    int character, index;
    font = font_size(cell, height);
    sx = (float)xb.width / vid.width; sy = (float)xb.height / vid.height;
    index = first;
    while (*text) {
        character = ((unsigned char)*text++) & 127;
        if (character < 32 || character > 126) character = '?';
        if (character != ' ' && x + cell > 0 && x < vid.width &&
            y + height > 0 && y < vid.height) {
            assert(index < glyph_count && recorded_glyph[index] == character);
            bounds = &font->bounds[character - 32];
            expected = x*sx + (cell*sx - (bounds->xmax - bounds->xmin))*.5f - bounds->xmin;
            assert(fabs(recorded_glyph_position[index].x - expected) < .003);
            assert(fabs(recorded_glyph_position[index].y - (y*sy + font->ascent)) < .003);
            ++index;
        }
        x += cell;
    }
    assert(index == glyph_count);
}

static void ui_text_now(float x, float y, const char *text, int color, float cell, float height)
{
    XGL_UIText(x, y, text, color, cell, height);
    ui_now();
}

static void test_text_runs(void)
{
    char mutable_text[65], long_text[301];
    const char *mixed = "HHiiWW Hg|-. HHH";
    int first, extents, calls, i;
    reset_backend();
    /* A measured one-cell space stays inside the run: one native call. */
    ui_text_now(8, 16, "HHH Loading", 2, 8, 8);
    assert(text_calls == 1 && glyph_count == 10);
    assert(profile_counts[XGL_PROFILE_TEXT_CALLS] == 1);
    assert(profile_counts[XGL_PROFILE_GLYPHS] == 10);
    assert(!strcmp(queued_string_copy[0], "HHH Loading"));
    check_text_cells("HHH Loading", 8, 16, 8, 8, 0);
    first = glyph_count; extents = extent_calls;
    ui_text_now(32, 24, "HHH", 3, 8, 8);
    assert(extent_calls == extents && text_calls == 2);
    check_text_cells("HHH", 32, 24, 8, 8, first);
    XGL_UIFlush();
    assert(!queued_count);

    /* Leading, repeated and trailing spaces never reach the native call as
     * a run's first or last character, and never move a later glyph. */
    reset_backend();
    ui_text_now(8, 16, "  HH   HH  H  ", 2, 8, 8);
    assert(text_calls == 1 && glyph_count == 5);
    assert(!strcmp(queued_string_copy[0], "HH   HH  H"));
    check_text_cells("  HH   HH  H  ", 8, 16, 8, 8, 0);
    XGL_UIFlush();

    /* A font whose space is not one cell wide keeps splitting at spaces. */
    reset_backend(); space_mode = 1;
    ui_text_now(8, 16, "HHH Loading", 2, 8, 8);
    assert(text_calls == 2 && glyph_count == 10);
    assert(!strcmp(queued_string_copy[0], "HHH") && !strcmp(queued_string_copy[1], "Loading"));
    check_text_cells("HHH Loading", 8, 16, 8, 8, 0);
    XGL_UIFlush();

    /* Unequal widths/advances keep the old centered glyph origins. A run
     * may end at an unusual glyph but cannot shift following characters. */
    reset_backend(); proportional_metrics = 1;
    ui_text_now(8, 16, mixed, 2, 8, 8);
    assert(text_calls > 3 && text_calls < glyph_count);
    check_text_cells(mixed, 8, 16, 8, 8, 0);
    first = glyph_count;
    ui_text_now(-16, 32, "ABHHH", 2, 8, 8);
    check_text_cells("ABHHH", -16, 32, 8, 8, first);
    first = glyph_count;
    ui_text_now(632, 48, "HHHH", 2, 8, 8);
    check_text_cells("HHHH", 632, 48, 8, 8, first);
    first = glyph_count;
    ui_text_now(16, -8, "HHHH", 2, 8, 8);
    assert(glyph_count == first);
    first = glyph_count;
    ui_text_now(16, 64, "\001\310 H", 2, 8, 8);
    check_text_cells("\001\310 H", 16, 64, 8, 8, first);
    XGL_UIFlush();

    /* Calibration uses the native result, including implementations with
     * a different spacing unit or no useful spacing response. */
    reset_backend(); spacing_mode = 1;
    ui_text_now(0, 0, "HHHH", 2, 8, 8);
    assert(text_calls == 1);
    check_text_cells("HHHH", 0, 0, 8, 8, 0);
    reset_backend(); spacing_mode = 2;
    ui_text_now(0, 0, "HHHH", 2, 8, 8);
    assert(text_calls == 4 && current_spacing == 0);
    check_text_cells("HHHH", 0, 0, 8, 8, 0);
    reset_backend(); vertical_advance = 1;
    ui_text_now(0, 0, "HHggHH", 2, 8, 8);
    assert(text_calls == 3);
    check_text_cells("HHggHH", 0, 0, 8, 8, 0);
    XGL_UIFlush();

    /* Neither caller storage nor scratch strings may be borrowed by an
     * asynchronous native submission. Flush checks every saved byte. */
    reset_backend();
    memset(mutable_text, 'H', 64); mutable_text[64] = 0;
    XGL_UIText(0, 0, mutable_text, 2, 8, 8);
    /* Queued, not drawn: the caller's buffer may change at once. */
    assert(!text_calls);
    memset(mutable_text, 'Q', 64);
    for (i = 0; i < 79; ++i) XGL_UIText(0, 8, mutable_text, 2, 8, 8);
    /* The queue's storage filled on the way and was drawn then. */
    assert(text_calls > 0 && text_calls < 80 && flush_calls >= 1);
    XGL_UIFlush();
    assert(text_calls == 80 && glyph_count == 5120);
    for (i = 0; i < 5120; ++i) assert(recorded_glyph[i] == (i < 64 ? 'H' : 'Q'));
    assert(!queued_count && !xb.ui_text_used && !xb.ui_run_first && !xb.ui_glyph_count);

    reset_backend();
    xb.width = vid.width = 3000;
    memset(long_text, 'H', 300); long_text[300] = 0;
    ui_text_now(0, 0, long_text, 2, 8, 8);
    assert(text_calls == 3 && glyph_count == 300);
    check_text_cells(long_text, 0, 0, 8, 8, 0);
    calls = text_calls;
    XGLB_Resize(1500, 480);
    first = glyph_count;
    ui_text_now(0, 0, "HHH", 2, 8, 8);
    assert(text_calls == calls + 1);
    check_text_cells("HHH", 0, 0, 8, 8, first);
    XGL_UIFlush();
}

static void test_ui_batch_order_and_capacity(void)
{
    float red[3] = {1, 0, 0}, green[3] = {0, 1, 0}, blue[3] = {0, 0, 1};
    const char *quad, *text, *alpha;
    int i, colors;
    reset_backend();
    XGL_UIFillRGB(0, 0, 20, 20, red, 1);
    XGL_UIFillRGB(2, 3, 12, 10, green, 1);
    assert(polygon_calls == 0);
    XGL_UIText(3, 4, "H", 1, 8, 8);
    /* Nothing is drawn yet: the text waits, and the rectangles with it. */
    assert(!polygon_calls && !text_calls);
    /* A rectangle elsewhere joins them, and so does one that only touches
     * the text's cell, which is 3..11 across and 4..12 down. */
    XGL_UIFillRGB(40, 5, 8, 8, blue, 1);
    XGL_UIFillRGB(11, 4, 8, 8, blue, 1);
    XGL_UIFillRGB(3, 12, 8, 8, blue, 1);
    assert(!polygon_calls && !text_calls);
    /* One that would cover part of the text has the text drawn first, over
     * every rectangle asked for so far: what the calls in order would show. */
    XGL_UIFillRGB(4, 5, 8, 8, blue, 1);
    assert(polygon_calls == 1 && quad_batches[0] == 5 && recorded_quads == 5 && text_calls == 1);
    assert(recorded_quad_colors[0].rgb.r == 1 && recorded_quad_colors[1].rgb.g == 1);
    assert(recorded_quad_points[0][0].x == 0 && recorded_quad_points[1][0].x == 2);
    assert(recorded_quad_points[1][0].y == 3 && recorded_quad_points[1][2].y == 13);
    quad = strchr(native_events, 'Q'); text = strchr(native_events, 'T');
    assert(quad && text && quad < text);
    /* A blended rectangle goes through the 3D context; what waits is
     * completed before it. */
    XGL_UIFillRGB(0, 0, 30, 30, red, .5f);
    assert(polygon_calls == 3 && quad_batches[1] == 1 && recorded_quads == 6);
    assert(recorded_quad_colors[5].rgb.b == 1 && recorded_quad_points[5][0].x == 4);
    quad = strchr(text, 'Q'); alpha = strchr(native_events, 'A');
    assert(quad && alpha && text < quad && quad < alpha);
    XGL_UIFillRGB(1, 2, 8, 8, green, 1);
    XGL_EndFrame();
    quad = strchr(alpha, 'Q');
    assert(quad && strchr(quad, 'S') && quad < strchr(quad, 'S'));
    assert(recorded_quads == 7 && recorded_quad_colors[6].rgb.g == 1);

    /* Text drawn early stays where the device may still be reading it, and
     * later text does not take its place. */
    reset_backend();
    XGL_UIText(0, 0, "HHH", 1, 8, 8);
    XGL_UIFillRGB(0, 0, 8, 8, red, 1);
    assert(text_calls == 1 && !polygon_calls && xb.ui_run_first == 1);
    XGL_UIText(0, 16, "gg", 1, 8, 8);
    assert(xb.ui_glyph_count == 2 && xb.ui_text_used == 7 && text_calls == 1);
    XGL_UIFlush(); /* The fake device checks every string it was given. */
    assert(text_calls == 2 && polygon_calls == 1 && !queued_count);
    assert(!strcmp(queued_string_copy[0], "HHH") && !strcmp(queued_string_copy[1], "gg"));
    assert(!xb.ui_run_first && !xb.ui_glyph_count && !xb.ui_text_used);

    /* A status bar: boxes and their labels by turns, no box over another's
     * label. One call draws every rectangle; the labels follow, those of
     * one size and color together, in the order they were asked for. */
    reset_backend();
    for (i = 0; i < 6; ++i) {
        XGL_UIFillRGB((float)(i * 40), 400, 32, 16, red, 1);
        XGL_UIText((float)(i * 40 + 4), 404, "HH", i & 1 ? 2 : 1, i % 3 == 2 ? 6.0f : 8.0f, 8);
    }
    assert(!polygon_calls && !text_calls);
    colors = text_color_sets;
    XGL_UIFlush();
    assert(polygon_calls == 1 && quad_batches[0] == 6 && text_calls == 6);
    quad = strchr(native_events, 'Q');
    assert(quad && !strncmp(quad, "QTTTTTTf", 8));
    assert(profile_counts[XGL_PROFILE_TEXT_CALLS] == 6 && profile_counts[XGL_PROFILE_GLYPHS] == 12);
    assert(profile_counts[XGL_PROFILE_POLYGON_CALLS] == 1);
    /* Boxes 0 and 4, 1 and 3, then 2, then 5: four colors set, not six. */
    assert(text_color_sets == colors + 4);
    assert(recorded_position[0].x < recorded_position[1].x);
    assert(recorded_position[1].x > recorded_position[2].x);
    assert(recorded_position[2].x < recorded_position[3].x);
    assert(recorded_position[3].x > recorded_position[4].x);
    assert(recorded_position[4].x < recorded_position[5].x);

    reset_backend();
    for (i = 0; i < XGL_UI_QUADS + 3; ++i)
        XGL_UIFillRGB((float)(i % 100), 0, 1, 1, i & 1 ? red : green, 1);
    XGL_UIFlush();
    assert(quad_batch_count == 2 && quad_batches[0] == XGL_UI_QUADS && quad_batches[1] == 3);
    assert(recorded_quads == XGL_UI_QUADS + 3);
    for (i = 0; i < recorded_quads; ++i) {
        assert(recorded_quad_points[i][0].x == (float)(i % 100));
        assert(recorded_quad_colors[i].rgb.r == (float)(i & 1));
        assert(recorded_quad_colors[i].rgb.g == (float)(!(i & 1)));
    }
}

static void test_completion_and_attribute_reuse(void)
{
    xgl_vertex_t triangle[3];
    int completed, colors, extents;
    reset_backend();
    XGL_UIFlush(); complete_scene();
    assert(flush_calls == 0);
    XGL_BeginScene();
    memset(triangle, 0, sizeof(triangle));
    XGL_DrawTriangles(triangle, 3, 0, 1, 1);
    XGL_EndScene();
    assert(polygon_calls == 1 && flush_calls == 1);
    completed = flush_calls;
    XGL_EndScene(); complete_scene(); XGL_UIFlush();
    assert(flush_calls == completed);
    XGL_UIText(0, 0, "H", 2, 8, 8);
    colors = text_color_sets;
    XGL_UIText(8, 0, "g", 2, 8, 8);
    assert(text_color_sets == colors);
    XGL_UIFlush();
    assert(flush_calls == completed + 1);
    XGL_UIFlush();
    assert(flush_calls == completed + 1);
    extents = extent_calls;
    XGLB_Resize(800, 600);
    XGL_UIText(0, 0, "H", 2, 8, 8);
    assert(extent_calls > extents);
    XGL_EndFrame();
    assert(swap_calls == 1 && !queued_count);
    completed = flush_calls;
    XGL_EndFrame();
    assert(flush_calls == completed && swap_calls == 1);
}

/* The native calls made since the mark, in order. */
static const char *events_since(int mark)
{
    return native_events + mark;
}

/* The buffer switch on a thread of its own: no XGL call while it is there
 * (every mock checks), and the next frame's clear, camera and lights put off
 * until its first drawing call so that the frame's computing overlaps the
 * wait for the retrace. */
/* xgl_uiwait 0 leaves out the main thread's waits for the device within a
 * frame whose switch its own thread makes: each context's output is sent on
 * before the other's follows, in the order it was drawn, and the one wait
 * left is the one after the switch. Without the thread, and wherever the
 * frame's picture is read or its window changed, the waits are as ever. */
static void test_ui_wait(void)
{
    xgl_vertex_t raw[3];
    int mark, waits;
    reset_backend();
    memset(raw, 0, sizeof(raw));
    xgl_uiwait.value = 1;
    thread_on = 1;
    /* As it was: a wait after the scene and one after the text. */
    mark = native_event_count;
    XGL_BeginFrame(); XGL_BeginScene();
    XGL_DrawTriangles(raw, 3, 0, 1, 1);
    XGL_EndScene();
    XGL_UIText(0, 0, "H", 2, 8, 8);
    XGL_EndFrame();
    assert(!strcmp(events_since(mark), "CGFTf") && thread_busy);
    retrace();

    xgl_uiwait.value = 0;
    mark = native_event_count;
    waits = profile_counts[XGL_PROFILE_WAIT_CALLS];
    XGL_BeginFrame(); XGL_BeginScene();
    XGL_DrawTriangles(raw, 3, 0, 1, 1);
    XGL_EndScene();
    assert(xb.scene_pending == 2);
    XGL_UIText(0, 0, "H", 2, 8, 8);
    XGL_EndFrame();
    /* The wait after the last switch, then none: scene sent on once, then
     * the text, sent on before the switch is handed over. */
    assert(!strcmp(events_since(mark), "FCGBTb") && thread_busy && !xb.ui_pending);
    assert(profile_counts[XGL_PROFILE_WAIT_CALLS] == waits + 1);
    /* The switch is waited for afterwards as before. */
    mark = native_event_count;
    XGLB_SwitchFinish();
    assert(!strcmp(events_since(mark), "SF") && !xb.scene_pending);

    /* A frame without text makes no wait and sends the scene on once. */
    mark = native_event_count;
    XGL_BeginFrame(); XGL_BeginScene();
    XGL_DrawTriangles(raw, 3, 0, 1, 1);
    XGL_EndScene();
    XGL_EndFrame();
    assert(!strcmp(events_since(mark), "CGB") && thread_busy);
    XGLB_SwitchFinish();

    /* More of the scene after the text is sent on again before the switch. */
    mark = native_event_count;
    XGL_BeginFrame(); XGL_BeginScene();
    XGL_DrawTriangles(raw, 3, 0, 1, 1);
    XGL_EndScene();
    XGL_UIText(0, 0, "H", 2, 8, 8);
    XGL_BeginScene();
    XGL_DrawTriangles(raw, 3, 0, 1, 1);
    XGL_EndFrame();
    assert(!strcmp(events_since(mark), "CGBTbGB") && thread_busy);
    XGLB_SwitchFinish();

    /* A resized window (and a screenshot, by the same calls) waits for
     * everything first. */
    mark = native_event_count;
    XGL_BeginFrame(); XGL_BeginScene();
    XGL_DrawTriangles(raw, 3, 0, 1, 1);
    XGL_EndScene();
    XGL_UIText(0, 0, "H", 2, 8, 8);
    XGLB_Resize(xb.width, xb.height);
    assert(!strncmp(events_since(mark), "CGBTfF", 6));
    XGL_EndFrame();
    XGLB_SwitchFinish();

    /* Without the thread the setting changes nothing. */
    thread_on = 0;
    mark = native_event_count;
    XGL_BeginFrame(); XGL_BeginScene();
    XGL_DrawTriangles(raw, 3, 0, 1, 1);
    XGL_EndScene();
    XGL_UIText(0, 0, "H", 2, 8, 8);
    XGL_EndFrame();
    assert(!strcmp(events_since(mark), "CGFTfSF"));
    xgl_uiwait.value = 1;
}

static void test_switch_thread(void)
{
    xgl_vertex_t raw[3];
    Xgl_matrix_f3d plain_view;
    Xgl_bounds_d3d plain_window, plain_clip;
    Xgl_pt_d3d plain_light;
    double plain_falloff;
    int mark, clears, flushes;
    reset_backend();
    memset(raw, 0, sizeof(raw));
    cl.time = 1;
    cl_dlights[0].die = 2; cl_dlights[0].radius = 200;
    cl_dlights[0].origin[0] = 50; cl_dlights[0].origin[1] = 60; cl_dlights[0].origin[2] = 70;
    /* Without the thread a frame ends as it always did: the switch and the
     * wait for its completion on the main thread, and no input read. */
    XGL_BeginFrame(); XGL_BeginScene();
    XGL_DrawTriangles(raw, 3, 0, 1, 1);
    XGL_EndFrame();
    assert(!strcmp(native_events, "CGFSF"));
    assert(swap_calls == 1 && !read_inputs && !switch_waits && !xb.switching);
    assert(profile_sections[XGL_PROFILE_SWAP] == 1 && !XGLB_SwitchBusy());
    XGLB_SwitchFinish();
    assert(!strcmp(native_events, "CGFSF") && !switch_waits);
    memcpy(plain_view, view_matrix, sizeof(plain_view));
    plain_window = current_window; plain_clip = current_clip;
    plain_light = light_position[1]; plain_falloff = light_falloff[1];
    assert(plain_light.x == 50 && plain_falloff > 0);

    /* With it: the frame is drawn as before and the switch handed over,
     * input read first. Nothing has waited for anything. */
    thread_on = 1;
    mark = native_event_count;
    XGL_BeginFrame();
    assert(!strcmp(events_since(mark), "C"));
    XGL_BeginScene();
    XGL_DrawTriangles(raw, 3, 0, 1, 1);
    XGL_EndFrame();
    assert(!strcmp(events_since(mark), "CGF"));
    assert(read_inputs == 1 && swap_calls == 1 && thread_busy && XGLB_SwitchBusy());
    assert(actions == XGL_CTX_NEW_FRAME_SWITCH_BUFFER && !switch_waits);
    assert(profile_sections[XGL_PROFILE_SWAP] == 1);

    /* The next frame begins while the thread is busy: its clear, camera and
     * lights wait, the main thread chooses lights and batches triangles. */
    memset(view_matrix, 0, sizeof(view_matrix));
    memset(&current_window, 0, sizeof(current_window));
    memset(light_position, 0, sizeof(light_position));
    clears = clear_calls; flushes = flush_calls;
    XGL_BeginFrame();
    XGL_BeginScene();
    assert(XGL_PointLights(NULL) == 1 && xb.scene_active);
    XGL_UsePointLights(1);
    XGL_DrawTriangles(raw, 3, 0, 1, 1);
    assert(!strcmp(events_since(mark), "CGF") && thread_busy && !switch_waits);
    assert(clear_calls == clears && view_matrix[0][0] == 0 && light_position[1].x == 0);
    /* The first drawing call takes the switch back, waits for the device
     * as the main thread did after its own switch, and then does what was
     * put off, in the order it would have been done. */
    XGL_EndScene();
    assert(!strcmp(events_since(mark), "CGFSFCGF"));
    assert(swap_calls == 2 && thread_switches == 1 && switch_waits == 1 && !thread_busy);
    assert(clear_calls == clears + 1 && flush_calls == flushes + 2);
    assert(profile_sections[XGL_PROFILE_SWAP] == 2);
    assert(!memcmp(view_matrix, plain_view, sizeof(plain_view)));
    assert(!memcmp(&current_window, &plain_window, sizeof(plain_window)));
    assert(!memcmp(&current_clip, &plain_clip, sizeof(plain_clip)));
    assert(!memcmp(&light_position[1], &plain_light, sizeof(plain_light)));
    assert(light_falloff[1] == plain_falloff);
    XGL_EndFrame();
    assert(read_inputs == 2 && thread_busy && swap_calls == 2);

    /* A thread that has returned by the time the next frame begins is not
     * waited for, and nothing is put off. */
    retrace();
    assert(swap_calls == 3 && thread_switches == 2 && !XGLB_SwitchBusy() && xb.switching);
    mark = native_event_count;
    XGL_BeginFrame();
    assert(!strcmp(events_since(mark), "FC") && !xb.switching);
    XGL_BeginScene();
    assert(!xb.scene_begin && !memcmp(view_matrix, plain_view, sizeof(plain_view)));
    XGL_EndFrame();
    assert(thread_busy);

    /* A frame of text alone: the clear comes before the text all the same. */
    mark = native_event_count;
    XGL_BeginFrame();
    assert(!events_since(mark)[0]);
    XGL_UIText(0, 0, "H", 2, 8, 8);
    assert(!strncmp(events_since(mark), "SFCF", 4) && !thread_busy);
    XGL_EndFrame();
    assert(strchr(events_since(mark), 'T') && thread_busy);

    /* A frame with nothing in it is still cleared before it is shown. */
    mark = native_event_count;
    clears = clear_calls;
    XGL_BeginFrame();
    XGL_EndFrame();
    assert(!strcmp(events_since(mark), "SFCF") && clear_calls == clears + 1 && thread_busy);
    /* A frame that never ended (an error threw it away) owes nothing: the
     * next clears once. */
    XGL_BeginFrame();
    assert(xb.frame_begin);
    clears = clear_calls;
    XGL_BeginFrame();
    XGL_BeginScene();
    XGL_DrawTriangles(raw, 3, 0, 1, 1);
    XGL_EndFrame();
    assert(clear_calls == clears + 1 && thread_busy);

    /* The window code, before a call of its own to X, waits the same way. */
    mark = native_event_count;
    XGLB_SwitchFinish();
    assert(!strcmp(events_since(mark), "SF") && !thread_busy && !xb.switching);
    XGLB_SwitchFinish();
    assert(!strcmp(events_since(mark), "SF"));
    /* So do a screenshot and a resized window. */
    XGL_BeginFrame(); XGL_EndFrame();
    assert(thread_busy);
    XGLB_Resize(640, 480);
    assert(!thread_busy && !xb.switching);
    /* The setting turned off: the thread finishes what it has, and the
     * frames after are switched on the main thread again. */
    XGL_BeginFrame(); XGL_EndFrame();
    assert(thread_busy);
    thread_on = 0;
    retrace();
    mark = native_event_count;
    XGL_BeginFrame(); XGL_EndFrame();
    assert(!strcmp(events_since(mark), "FCFSF") && !xb.switching && !thread_busy);

    /* Rows kept for the status bar. While the device's viewport is unknown
     * the frame start is not put off: the answer decides what is kept. */
    reset_backend();
    thread_on = 1;
    XGL_BeginFrame(); XGL_EndFrame();
    XGL_SetFrameKeep(48);
    XGL_BeginFrame();
    assert(!thread_busy && viewport_gets == 1 && clear_viewport.ymax == 479 - 48);
    assert(XGL_FrameKeepStreak() == 1 && profile_counts[XGL_PROFILE_BAR_KEPT] == 1);
    XGL_EndFrame();
    /* Once it is known the clear is put off, and what it will keep is told
     * at once. */
    XGL_SetFrameKeep(48);
    clears = clear_calls;
    XGL_BeginFrame();
    assert(thread_busy && clear_calls == clears && viewport_sets == 2);
    assert(XGL_FrameKeepStreak() == 2 && profile_counts[XGL_PROFILE_BAR_KEPT] == 2);
    XGL_UIFill(0, 0, 8, 8, 1, 1);
    XGL_UIFlush();
    assert(clear_calls == clears + 1 && clear_viewport.ymax == 479 - 48 && viewport_sets == 4);
    assert(mapping == XGL_VDC_MAP_ALL && dc_viewport.ymax == 479 && viewport_gets == 1);
    XGL_EndFrame();
    XGL_BeginFrame();
    assert(thread_busy && XGL_FrameKeepStreak() == 0);
    XGL_EndFrame();
    assert(clear_viewport.ymax == 479);
    /* A device whose viewport cannot be cut keeps nothing, put off or not. */
    reset_backend();
    thread_on = 1;
    viewport_origin = 16; dc_viewport.ymin = 16; dc_viewport.ymax = 16 + 479;
    XGL_BeginFrame(); XGL_EndFrame();
    XGL_SetFrameKeep(48); XGL_BeginFrame();
    assert(!thread_busy && viewport_gets == 1 && XGL_FrameKeepStreak() == 0);
    XGL_EndFrame();
    XGL_SetFrameKeep(48); XGL_BeginFrame();
    assert(thread_busy && XGL_FrameKeepStreak() == 0 && !profile_counts[XGL_PROFILE_BAR_KEPT]);
    XGL_EndFrame();
    assert(!viewport_sets && clear_viewport.ymin == 16 && clear_viewport.ymax == 16 + 479);

    /* An XGL error during the switch is the main thread's to report, when
     * it takes the switch back. */
    reset_backend();
    thread_on = 1;
    XGL_BeginFrame(); XGL_EndFrame();
    injected_error.type = XGL_ERROR_RECOVERABLE;
    injected_error.msg = "switch failed";
    switch_error = 1;
    fatal_message[0] = 0;
    expect_failure = 1;
    if (!setjmp(expected_failure)) {
        XGL_BeginFrame();
        XGL_UIFill(0, 0, 8, 8, 1, .5f);
        assert(!"an error in the switch went unreported");
    }
    expect_failure = 0;
    assert(strstr(fatal_message, "buffer switch") && strstr(fatal_message, "switch failed"));

    /* Shutdown waits for a switch in progress before XGL is closed. */
    reset_backend();
    thread_on = 1;
    XGL_BeginFrame(); XGL_EndFrame();
    assert(thread_busy);
    XGLB_Shutdown();
    assert(swap_calls == 1 && thread_switches == 1 && close_calls == 1 && !thread_busy);
}

static void test_point_light_selection(void)
{
    static const float distances[7] = {0, 0, 100, 5, 10, 20, 1};
    const xgl_point_light_t *lights;
    xgl_vertex_t vertices[3];
    int i;
    reset_backend();
    memset(vertices, 0, sizeof(vertices));
    vertices[0].normal[2] = vertices[1].normal[2] = vertices[2].normal[2] = 1;
    cl.time = 10;
    for (i = 0; i < 7; ++i) {
        cl_dlights[i].die = i == 0 ? 9 : 20;
        cl_dlights[i].radius = i == 1 ? 0 : 100;
        cl_dlights[i].origin[0] = r_origin[0] + distances[i];
        cl_dlights[i].origin[1] = r_origin[1];
        cl_dlights[i].origin[2] = r_origin[2];
    }
    assert(XGL_PointLights(&lights) == 0);
    XGL_BeginFrame();
    XGL_BeginScene();
    /* The four nearest live lights, nearest first, each with its range. */
    assert(XGL_PointLights(&lights) == 4 && XGL_PointLights(NULL) == 4);
    assert(light_position[1].x == r_origin[0] + 1 && lights[0].origin[0] == r_origin[0] + 1);
    assert(light_position[2].x == r_origin[0] + 5 && lights[1].origin[0] == r_origin[0] + 5);
    assert(light_position[3].x == r_origin[0] + 10);
    assert(light_position[4].x == r_origin[0] + 20 && lights[3].origin[0] == r_origin[0] + 20);
    assert(lights[0].radius == 100 && lights[0].range == 200);
    /* Strength is 1 / (1 + 8 d / radius). */
    for (i = 1; i < 5; ++i) assert(fabs(light_falloff[i] - .08) < 1e-9);
    /* No switch is set until illuminated geometry is drawn: most frames
     * have none, and unlit drawing ignores the lights. */
    assert(!switch_sets);
    XGL_DrawTriangles(vertices, 3, 0, 1, 1);
    XGL_Flush();
    assert(!switch_sets && !ambient_sets);
    XGL_DrawTriangles(vertices, 3, 1, 1, 1);
    XGL_Flush();
    assert(switch_sets == 1 && ambient_sets == 1);
    assert(switches[0] && switches[1] && switches[2] && switches[3] && switches[4]);
    assert(!switches[5]);
    /* The world names the lights its illuminated geometry is in reach of;
     * the others would cost time on every such triangle for nothing. */
    XGL_DrawTriangles(vertices, 3, 1, 1, 1);
    assert(xb.count == 3);
    XGL_UsePointLights(5);
    assert(xb.count == 0); /* The pending batch used the earlier selection. */
    XGL_DrawTriangles(vertices, 3, 1, 1, 1);
    XGL_Flush();
    assert(switch_sets == 2 && ambient_sets == 1);
    assert(switches[0] && switches[1] && !switches[2] && switches[3] && !switches[4]);
    XGL_UsePointLights(5); /* Unchanged: nothing is flushed or set. */
    XGL_DrawTriangles(vertices, 3, 1, 1, 1);
    XGL_Flush();
    assert(switch_sets == 2);
    /* Natively illuminated models use every light, with the fill. */
    XGL_DrawTriangles(vertices, 3, 2, 1, 1);
    XGL_Flush();
    assert(switches[1] && switches[2] && switches[3] && switches[4] && switches[5]);
    XGL_DrawTriangles(vertices, 3, 1, 1, 1);
    XGL_Flush();
    assert(switches[1] && !switches[2] && switches[3] && !switches[4] && !switches[5]);
    XGL_UsePointLights(0);
    XGL_DrawTriangles(vertices, 3, 1, 1, 1);
    XGL_Flush();
    for (i = 1; i < 6; ++i) assert(!switches[i]);
    assert(switches[0]);
    XGL_EndScene();

    xgl_maxlights.value = 2;
    xgl_lightfalloff.value = 1; xgl_lightrange.value = 0;
    XGL_BeginScene();
    assert(XGL_PointLights(&lights) == 2);
    /* A falloff of 1 is the original 1 / (1 + d / radius); range 0: no limit. */
    assert(fabs(light_falloff[1] - .01) < 1e-9 && lights[0].range == 0);
    /* Each scene starts with every chosen light selected. */
    XGL_DrawTriangles(vertices, 3, 1, 1, 1);
    XGL_Flush();
    assert(switches[1] && switches[2] && !switches[3] && !switches[4]);
    XGL_UsePointLights(15); /* Bits beyond the chosen lights are ignored. */
    assert(xb.light_mask == 3);
    XGL_EndScene();
    xgl_lightfalloff.value = 1000; xgl_lightrange.value = -3;
    XGL_BeginScene();
    assert(fabs(light_falloff[1] - .64) < 1e-9 && lights[0].range == 0);
    XGL_EndScene();
    r_dynamic.value = 0;
    XGL_BeginScene();
    assert(XGL_PointLights(&lights) == 0);
    XGL_DrawTriangles(vertices, 3, 1, 1, 1);
    XGL_Flush();
    for (i = 1; i < 6; ++i) assert(!switches[i]);
    assert(switches[0]);
    XGL_EndScene();
    /* Reduced ambient light still needs the illuminated path. */
    assert(XGL_AmbientLight() == 1);
    xgl_ambient.value = .5f;
    assert(XGL_AmbientLight() == .5f);
    xgl_ambient.value = 7;
    assert(XGL_AmbientLight() == 1);
    xgl_ambient.value = -1;
    assert(XGL_AmbientLight() == 0);
}

static void test_error_diagnostics(void)
{
    char first_error[sizeof(xb.error)];
    float color[3] = {1, 0, 0};
    reset_backend();
    xb.stage = "prepare scene camera";
    injected_error.type = XGL_ERROR_RECOVERABLE;
    injected_error.category = XGL_ERROR_USER;
    injected_error.id = "test-id-123";
    injected_error.msg = "test native failure";
    injected_error.cur_op = "Operator: xgl_object_set";
    injected_error.cur_obj = "Object: context";
    injected_error.operand1 = "Attribute: TEST_ATTRIBUTE";
    injected_error.operand2 = "Value: TEST_VALUE";
    assert(native_error(xb.system) == 1);
    assert(xb.errors == 1 && !xb.fatal);
    assert(strstr(xb.error, "prepare scene camera"));
    assert(strstr(xb.error, "test-id-123"));
    assert(strstr(xb.error, "test native failure"));
    assert(strstr(xb.error, "xgl_object_set"));
    assert(strstr(xb.error, "context"));
    assert(strstr(xb.error, "TEST_ATTRIBUTE"));
    assert(strstr(xb.error, "TEST_VALUE"));
    strcpy(first_error, xb.error);
    xb.stage = "later native operation";
    injected_error.type = XGL_ERROR_NONRECOVERABLE;
    injected_error.msg = "later fatal failure";
    assert(native_error(xb.system) == 1);
    assert(xb.errors == 2 && xb.fatal);
    assert(strcmp(first_error, xb.error) == 0);
    expect_failure = 1;
    if (!setjmp(expected_failure)) {
        native_check();
        assert(!"native_check must reject recorded native errors");
    }
    expect_failure = 0;
    assert(strstr(fatal_message, first_error));

    /* Some Solaris runtimes return empty catalog text, as in the reported
     * startup failure. Stage and operands must still identify the call. */
    reset_backend();
    xb.stage = "prepare frame mapping and clear";
    injected_error.id = "";
    injected_error.msg = "Error number ";
    injected_error.cur_op = "Operator: xgl_object_set";
    injected_error.operand1 = "Attribute: TEST_ATTRIBUTE";
    injected_error.operand2 = "Value: TEST_VALUE";
    assert(native_error(xb.system) == 1);
    assert(strstr(xb.error, "prepare frame mapping and clear"));
    assert(strstr(xb.error, "id=?"));
    assert(strstr(xb.error, "object=?"));
    assert(strstr(xb.error, "TEST_ATTRIBUTE") && strstr(xb.error, "TEST_VALUE"));

    reset_backend();
    injected_error.msg = "";
    injected_error.cur_obj = "";
    injected_error.operand2 = "";
    assert(native_error(xb.system) == 1);
    assert(strstr(xb.error, "id=?") && strstr(xb.error, "op=?"));
    assert(strstr(xb.error, "object=?"));
    assert(strstr(xb.error, "operand1=?") && strstr(xb.error, "operand2=?"));
    assert(!strstr(xb.error, "(null)"));

    /* Deferred UI geometry must not reach XGL after an unrecoverable error. */
    reset_backend();
    XGL_UIFillRGB(0, 0, 8, 8, color, 1);
    assert(!polygon_calls);
    injected_error.type = XGL_ERROR_NONRECOVERABLE;
    assert(native_error(xb.system) == 1);
    expect_failure = 1;
    if (!setjmp(expected_failure)) {
        XGL_UIFlush();
        assert(!"queued geometry must stop after a fatal XGL error");
    }
    expect_failure = 0;
    assert(!polygon_calls && !flush_calls);
}

int main(void)
{
    test_first_console_frame();
    test_camera();
    test_console_clip_projection();
    test_console_clip_full_cover();
    test_clear_and_lighting();
    test_frame_keep();
    test_fonts_and_gamma();
    test_text_runs();
    test_strided_prepared_colors();
    test_native_batches();
    test_color_batches();
    test_color_strips();
    test_prepared_palette();
    test_ui_batch_order_and_capacity();
    test_completion_and_attribute_reuse();
    test_point_light_selection();
    test_switch_thread();
    test_ui_wait();
    test_error_diagnostics();
    puts("XGL backend contracts passed (API state/matrices; no device rendering)");
    return 0;
}
