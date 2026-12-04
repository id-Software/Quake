/*
 * Sun XGL renderer entry points. Derived from Quake's GPL renderer.
 * Copyright (C) 1996-1997 Id Software, Inc.
 * GNU GPL version 2 or (at your option) any later version.
 */
#include "quakedef.h"
#include "xgl_render.h"
#include "xgl_audio.h"
#include "xgl_profile.h"
#include "xgl_smp.h"

entity_t r_worldentity, *currententity;
qboolean r_cache_thrash;
vec3_t modelorg, r_entorigin;
vec3_t vup, vpn, vright, r_origin;
int r_visframecount, r_framecount;
int c_brush_polys, c_alias_polys;
mplane_t frustum[4];
refdef_t r_refdef;
mleaf_t *r_viewleaf, *r_oldviewleaf;
texture_t *r_notexture_mip;

cvar_t r_norefresh = {"r_norefresh", "0", false, false, 0, NULL};
cvar_t r_drawentities = {"r_drawentities", "1", false, false, 0, NULL};
cvar_t r_drawviewmodel = {"r_drawviewmodel", "1", false, false, 0, NULL};
cvar_t r_speeds = {"r_speeds", "0", false, false, 0, NULL};
cvar_t r_fullbright = {"r_fullbright", "0", false, false, 0, NULL};
cvar_t r_wateralpha = {"r_wateralpha", "1", false, false, 0, NULL};
cvar_t r_dynamic = {"r_dynamic", "1", false, false, 0, NULL};
cvar_t r_novis = {"r_novis", "0", false, false, 0, NULL};
extern cvar_t xgl_subdivide, xgl_detailtris, xgl_detaildistance, xgl_detailbuild;
extern cvar_t xgl_detailerror, xgl_detailface, xgl_detailedge, xgl_detaildensity;
extern cvar_t xgl_shapes, xgl_shapeworth, xgl_shapedensity, xgl_shapereach, xgl_shapeshade, xgl_shapegrain;
extern cvar_t xgl_flatwall;
void V_SetContentsColor(int contents);

void R_InitTextures (void)
{
    int x, y, mip, size;
    byte *pixels;
    r_notexture_mip = (texture_t *)Hunk_AllocName(sizeof(texture_t) + 340, "notexture");
    r_notexture_mip->width = r_notexture_mip->height = 16;
    strcpy(r_notexture_mip->name, "xgl_missing");
    size = sizeof(texture_t);
    for (mip = 0; mip < 4; ++mip) {
        r_notexture_mip->offsets[mip] = size;
        pixels = (byte *)r_notexture_mip + size;
        for (y = 0; y < (16 >> mip); ++y)
            for (x = 0; x < (16 >> mip); ++x)
                *pixels++ = ((y < (8 >> mip)) ^ (x < (8 >> mip))) ? 0 : 15;
        size += (16 >> mip) * (16 >> mip);
    }
    r_notexture_mip->gl_texturenum = XGL_LoadTexture("xgl_missing", 16, 16,
        (byte *)r_notexture_mip + r_notexture_mip->offsets[0], false, false);
}

static void XGL_TimeRefresh_f (void)
{
    double start, elapsed;
    float angle;
    int i;
    if (cls.state != ca_connected || !cl.worldmodel) return;
    angle = r_refdef.viewangles[1];
    start = Sys_FloatTime();
    for (i = 0; i < 128; ++i) {
        r_refdef.viewangles[1] = i * (360.0f / 128);
        XGL_BeginFrame();
        R_RenderView();
        XGL_EndFrame();
    }
    elapsed = Sys_FloatTime() - start;
    r_refdef.viewangles[1] = angle;
    /* Those frames cleared the status bar away without drawing one. */
    Sbar_Changed();
    if (elapsed > 0) Con_Printf("%f seconds (%f fps)\n", elapsed, 128 / elapsed);
}

/* xgl_quality ultralow|low|medium|high|ultra sets the detail settings together, as a
 * rough tier. It is a command, not a setting: it takes effect where it
 * stands among the others, so a setting given after it changes that one
 * setting and leaves the rest of the tier, and one given before it is
 * replaced. Medium is what the settings are to begin with. */
static const char *const xgl_quality_settings[] = {
    "xgl_subdivide", "xgl_detailerror", "xgl_detailedge", "xgl_detailface", "xgl_detaildensity",
    "xgl_detailtris", "xgl_detaildistance", "xgl_detailbuild", "xgl_shapes",
    "xgl_shapeworth", "xgl_shapedensity", "xgl_shapereach", "xgl_shapegrain",
    "xgl_alias_subdivide", "xgl_weapon_subdivide", "xgl_flame_subdivide", "xgl_entity_triangles",
    "xgl_sprite_cells", "xgl_hudpieces"
};
#define XGL_QUALITY_SETTINGS ((int)(sizeof(xgl_quality_settings) / sizeof(xgl_quality_settings[0])))
static const struct {
    const char *name;
    const char *values[XGL_QUALITY_SETTINGS];
} xgl_quality_tiers[] = {
    {"ultralow", {"256", "48", "48",   "32",  "30",   "256",  "256",   "32", "1",  "1", "1",    "1",   "0", "0", "0", "0",     "0",  "2",  "4"}},
    {"low",    {"256", "32", "32",   "64",  "60",   "512",  "320",   "48", "1",  "1", "1",    "1",   "0", "0", "0", "0",     "0",  "4",  "8"}},
    {"medium", {"128", "16", "16",  "192", "160",  "3072",  "512",  "192", "1", ".5", "2", "1.25",  ".6", "1", "1", "0",   "512",  "8", "16"}},
    {"high",   { "64", "10", "10",  "384", "320", "12288", "1024",  "768", "1", ".5", "2", "1.25", ".75", "2", "1", "2",  "2048", "12", "32"}},
    {"ultra",  { "32",  "6",  "6", "1024", "640", "32768", "2048", "3072", "1", ".5", "2", "1.25", ".85", "2", "2", "2", "16384", "16", "64"}}
};
/* Each tier is a guess at what one kind of Sun graphics hardware can draw,
 * and may be asked for by that hardware's name. Medium is the ZX the
 * renderer was made on. Sun's GBench figures give the SX about a quarter
 * of the ZX's shaded triangles, and the CG12, in a slower machine, is taken
 * as half of that again; the
 * Creator3D and Elite3D are taken as some four and some forty times the ZX,
 * on far faster processors. Only the ZX figures have been measured here. */
static const struct { const char *name, *tier; } xgl_quality_names[] = {
    {"cg", "ultralow"}, {"cg12", "ultralow"}, {"sx", "low"}, {"zx", "medium"},
    {"creator", "high"}, {"creator3d", "high"}, {"elite", "ultra"}, {"elite3d", "ultra"}
};
static const char *xgl_quality_last = "medium";

static void XGL_Quality_f (void)
{
    const char *tier;
    int i, j;
    if (Cmd_Argc() == 2) {
        tier = Cmd_Argv(1);
        for (i = 0; i < (int)(sizeof(xgl_quality_names) / sizeof(xgl_quality_names[0])); ++i)
            if (!Q_strcasecmp(Cmd_Argv(1), (char *)xgl_quality_names[i].name)) tier = xgl_quality_names[i].tier;
        for (i = 0; i < (int)(sizeof(xgl_quality_tiers) / sizeof(xgl_quality_tiers[0])); ++i) {
            if (Q_strcasecmp((char *)tier, (char *)xgl_quality_tiers[i].name)) continue;
            for (j = 0; j < XGL_QUALITY_SETTINGS; ++j)
                Cvar_Set((char *)xgl_quality_settings[j], (char *)xgl_quality_tiers[i].values[j]);
            xgl_quality_last = xgl_quality_tiers[i].name;
            return;
        }
    }
    Con_Printf("usage: xgl_quality ultralow | low | medium | high | ultra\n");
    Con_Printf("or by hardware: cg12 (ultralow), sx (low), zx (medium), creator (high), elite (ultra)\n");
    Con_Printf("last chosen: %s; settings given since may have changed it\n", xgl_quality_last);
}

/* The settings Quake saves in config.cfg, and what each was before any
 * configuration was read. A saved value outlasts the run it was given in,
 * and is easily forgotten. */
static const char *const xgl_saved_settings[] = {
    "xgl_smp", "xgl_alias_subdivide", "xgl_entity_triangles", "xgl_sprite_cells",
    "xgl_hudpieces", "xgl_playercolors", "xgl_ambient", "xgl_maxlights",
    "xgl_swapthread"
};
#define XGL_SAVED_SETTINGS ((int)(sizeof(xgl_saved_settings) / sizeof(xgl_saved_settings[0])))
static float xgl_saved_defaults[XGL_SAVED_SETTINGS];
static int xgl_saved_noted;

static float XGL_SavedValue (const char *name)
{
    char *text = Cvar_VariableString((char *)name);
    /* xgl_smp may be given by name. */
    if (!Q_strcasecmp(text, "auto")) return -1;
    if (!Q_strcasecmp(text, "on")) return 1;
    if (!Q_strcasecmp(text, "off")) return 0;
    return Q_atof(text);
}

int XGL_StartupDone (void)
{
    extern sizebuf_t cmd_text;
    return host_initialized && !cmd_text.cursize;
}

/* Whether the command line gives a setting, by name or through
 * xgl_quality, which sets `tiered` ones. */
static int XGL_OnCommandLine (const char *name)
{
    int i, j, tiered;
    tiered = 0;
    for (j = 0; j < XGL_QUALITY_SETTINGS; ++j)
        if (!strcmp(name, xgl_quality_settings[j])) tiered = 1;
    for (i = 1; i < com_argc; ++i) {
        if (!com_argv[i] || com_argv[i][0] != '+') continue;
        if (!Q_strcasecmp(com_argv[i] + 1, (char *)name)) return 1;
        if (tiered && !Q_strcasecmp(com_argv[i] + 1, "xgl_quality")) return 1;
    }
    return 0;
}

void XGL_NoteSavedSettings (void)
{
    char line[512];
    int i, count;
    if (xgl_saved_noted) return;
    xgl_saved_noted = 1;
    count = 0;
    strcpy(line, "XGL: saved settings in use, not the defaults:");
    for (i = 0; i < XGL_SAVED_SETTINGS; ++i) {
        if (XGL_SavedValue(xgl_saved_settings[i]) == xgl_saved_defaults[i]) continue;
        if (XGL_OnCommandLine(xgl_saved_settings[i])) continue;
        sprintf(line + strlen(line), "%s %s %.20s", count++ ? "," : "", xgl_saved_settings[i],
                Cvar_VariableString((char *)xgl_saved_settings[i]));
    }
    if (count) Con_SafePrintf("%s\n", line);
}

void R_Init (void)
{
    XGL_ProfileInit();
    XGL_AudioInit();
    Cvar_RegisterVariable(&r_norefresh);
    Cvar_RegisterVariable(&r_drawentities);
    Cvar_RegisterVariable(&r_drawviewmodel);
    Cvar_RegisterVariable(&r_speeds);
    Cvar_RegisterVariable(&r_fullbright);
    Cvar_RegisterVariable(&r_wateralpha);
    Cvar_RegisterVariable(&r_dynamic);
    Cvar_RegisterVariable(&r_novis);
    Cvar_RegisterVariable(&xgl_subdivide);
    Cvar_RegisterVariable(&xgl_detailtris);
    Cvar_RegisterVariable(&xgl_detaildistance);
    Cvar_RegisterVariable(&xgl_detailbuild);
    Cvar_RegisterVariable(&xgl_detailerror);
    Cvar_RegisterVariable(&xgl_detailface);
    Cvar_RegisterVariable(&xgl_detailedge);
    Cvar_RegisterVariable(&xgl_detaildensity);
    Cvar_RegisterVariable(&xgl_shapes);
    Cvar_RegisterVariable(&xgl_shapeworth);
    Cvar_RegisterVariable(&xgl_shapedensity);
    Cvar_RegisterVariable(&xgl_shapereach);
    Cvar_RegisterVariable(&xgl_shapeshade);
    Cvar_RegisterVariable(&xgl_flatwall);
    Cvar_RegisterVariable(&xgl_shapegrain);
    Cmd_AddCommand("timerefresh", XGL_TimeRefresh_f);
    Cmd_AddCommand("xgl_quality", XGL_Quality_f);
    Cmd_AddCommand("pointfile", R_ReadPointFile_f);
    XGL_TextureInit();
    XGL_EntitiesInit();
    R_InitParticles();
    XGL_SMPInit();
    {
        int i;
        for (i = 0; i < XGL_SAVED_SETTINGS; ++i)
            xgl_saved_defaults[i] = XGL_SavedValue(xgl_saved_settings[i]);
        xgl_saved_noted = 0;
    }
    Con_Printf("XGL renderer: sampled material geometry, native lighting and native UI\n");
}

void R_NewMap (void)
{
    int i;
    for (i = 0; i < 256; ++i) d_lightstylevalue[i] = 264;
    memset(&r_worldentity, 0, sizeof(r_worldentity));
    r_worldentity.model = cl.worldmodel;
    currententity = &r_worldentity;
    for (i = 0; i <= cl.worldmodel->numleafs; ++i) cl.worldmodel->leafs[i].efrags = NULL;
    r_viewleaf = r_oldviewleaf = NULL;
    R_ClearParticles();
    /* The worker shares in what follows, if there is to be one: the first
     * map may load before the screen has taken the setting up. */
    XGL_SMPPrepare();
    XGL_WorldNewMap();
    XGL_AliasNewMap();
}

qboolean R_CullBox (vec3_t mins, vec3_t maxs)
{
    int i;
    for (i = 0; i < 4; ++i)
        if (BoxOnPlaneSide(mins, maxs, &frustum[i]) == 2) return true;
    return false;
}

static void XGL_SetFrustum (void)
{
    double sine, cosine, angle;
    int i, j, axis;
    /* Each axis uses its own FOV, including non-square and reduced views. */
    for (axis = 0; axis < 2; ++axis) {
        angle = (axis ? r_refdef.fov_y : r_refdef.fov_x) * (M_PI / 360.0);
        sine = sin(angle); cosine = cos(angle);
        for (j = 0; j < 3; ++j) {
            frustum[axis * 2].normal[j] = vpn[j] * sine + (axis ? vup[j] : vright[j]) * cosine;
            frustum[axis * 2 + 1].normal[j] = vpn[j] * sine - (axis ? vup[j] : vright[j]) * cosine;
        }
    }
    for (i = 0; i < 4; ++i) {
        frustum[i].type = PLANE_ANYZ;
        frustum[i].dist = DotProduct(r_origin, frustum[i].normal);
        frustum[i].signbits = 0;
        for (j = 0; j < 3; ++j)
            if (frustum[i].normal[j] < 0) frustum[i].signbits |= 1 << j;
    }
}

void R_RenderView (void)
{
    double start, section_start;
    xgl_profile_draw_scope_t draw_scope;
    if (r_norefresh.value || !cl.worldmodel) return;
    /* BeginFrame has submitted any leftover geometry. Reclaim the previous
     * view's job storage here even if Host_Error interrupted that view. */
    XGL_AliasFinishFrame();
    start = r_speeds.value ? Sys_FloatTime() : 0;
    if (cl.maxclients > 1 && r_fullbright.value) Cvar_Set("r_fullbright", "0");
    R_AnimateLight();
    ++r_framecount;
    VectorCopy(r_refdef.vieworg, r_origin);
    VectorCopy(r_origin, modelorg);
    AngleVectors(r_refdef.viewangles, vpn, vright, vup);
    r_oldviewleaf = r_viewleaf;
    r_viewleaf = Mod_PointInLeaf(r_origin, cl.worldmodel);
    V_SetContentsColor(r_viewleaf->contents);
    V_CalcBlend();
    XGL_SetFrustum();
    c_brush_polys = c_alias_polys = 0;
    r_cache_thrash = false;
    XGL_BeginScene();
    /* Every change between lit and unlit drawing costs about half a
     * millisecond on the Sun ZX, so the frame is ordered by native state,
     * not by kind: first the walls and brush entities a dynamic light
     * reaches, illuminated; then everything else, unlit: the other walls
     * and brush entities, sky, water, sprites, particles and the models,
     * which are shaded on the CPU; blended water last. Depth testing makes
     * the order of opaque geometry irrelevant to the image. */
    section_start = XGL_ProfileNow();
    XGL_DrawWorld();
    XGL_ProfileAdd(XGL_PROFILE_WORLD, section_start);
    /* Like GLQuake, service the original sound mixer during long frames. */
    XGL_AudioUpdate();
    section_start = XGL_ProfileNow();
    XGL_DrawBrushEntities(1);
    XGL_ProfileAdd(XGL_PROFILE_ENTITIES, section_start);
    section_start = XGL_ProfileNow();
    XGL_DrawWorldUnlit();
    XGL_ProfileAdd(XGL_PROFILE_WORLD, section_start);
    section_start = XGL_ProfileNow();
    XGL_DrawBrushEntities(0);
    XGL_ProfileAdd(XGL_PROFILE_ENTITIES, section_start);
    section_start = XGL_ProfileNow();
    XGL_DrawWorldSpecial();
    XGL_ProfileAdd(XGL_PROFILE_WORLD, section_start);
    section_start = XGL_ProfileNow();
    XGL_DrawSprites();
    XGL_ProfileAdd(XGL_PROFILE_ENTITIES, section_start);
    XGL_AudioUpdate();
    section_start = XGL_ProfileNow();
    XGL_ProfileDrawBegin(&draw_scope);
    R_DrawParticles();
    XGL_ProfileDrawEnd(&draw_scope, XGL_PROFILE_DRAW_PARTICLES);
    XGL_ProfileAdd(XGL_PROFILE_EFFECTS, section_start);
    XGL_AudioUpdate();
    section_start = XGL_ProfileNow();
    XGL_DrawAliasEntities();
    XGL_ProfileAdd(XGL_PROFILE_ENTITIES, section_start);
    XGL_AudioUpdate();
    section_start = XGL_ProfileNow();
    XGL_DrawViewModel();
    XGL_ProfileAdd(XGL_PROFILE_VIEWMODEL, section_start);
    XGL_AudioUpdate();
    section_start = XGL_ProfileNow();
    XGL_ProfileDrawBegin(&draw_scope);
    XGL_DrawWater();
    XGL_ProfileDrawEnd(&draw_scope, XGL_PROFILE_DRAW_WATER);
    XGL_ProfileAdd(XGL_PROFILE_EFFECTS, section_start);
    XGL_AudioUpdate();
    XGL_EndScene();
    if (r_speeds.value)
        Con_Printf("%3.1f ms %4i wpoly %4i epoly\n", (Sys_FloatTime() - start) * 1000,
                   c_brush_polys, c_alias_polys);
}

void D_FlushCaches (void)
{
    XGL_AliasFinishFrame();
    /* The map's faces are about to go. What is known of its textures stays
     * for the next map, which may have them too. */
    XGL_WorldFlush();
}
