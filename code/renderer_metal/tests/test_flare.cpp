// SPDX-License-Identifier: GPL-2.0-or-later
#include "../tr_sun_flare.cpp"
#include <cassert>

backEndState_t backEnd;
shaderCommands_t tess;
suninfo_t s_sun;
cvar_t *r_lightcoronasize, *r_targetGame;
static int vertices, traces;
static bool blocked;

void mbPushMatrix() {}
void mbPopMatrix() {}
void mbLoadIdentity() {}
void mbMatrixMode(int) {}
void mbOrtho(double, double, double, double, double, double) {}
void RB_Color4f(float, float, float, float) {}
void RB_Texcoord2f(float, float) {}
void RB_StreamBegin(shader_t *) {}
void RB_Vertex2f(float, float) { ++vertices; }
void RB_StreamEnd() {}
shader_t *R_FindShader(const char *, int, qboolean, qboolean, qboolean, qboolean) { abort(); }
char *COM_ParseExt(char **, qboolean) { abort(); }
int Q_stricmp(const char *, const char *) { abort(); }

mnode_t *R_PointInLeaf(const vec3_t p)
{
    static mnode_t leaf;
    leaf.area = -1;
    assert(VectorCompare(p, backEnd.viewParms.ori.origin));
    return &leaf;
}

static void trace(trace_t *hit, const vec3_t start, const vec3_t end, const vec3_t, const vec3_t, int, int, int)
{
    // Sun and ordinary entities use the active view. A sky entity tests
    // the visible sky surface along the corresponding player-camera ray.
    if (traces++ == 1 && backEnd.viewParms.isPortalSky) {
        assert(VectorCompare(start, backEnd.refdef.vieworg));
        assert(end[0] > start[0] && end[1] == start[1] && end[2] == start[2]);
    } else {
        assert(VectorCompare(start, backEnd.viewParms.ori.origin));
    }
    hit->surfaceFlags = blocked ? 0 : SURF_SKY;
    hit->fraction = blocked ? 0.5f : 1;
}

int main()
{
    // Queue a translated view looking along +Y, then advance the front end.
    VectorSet(tr.viewParms.ori.origin, 300, 30, 7);
    VectorSet(tr.viewParms.ori.axis[0], 0, 1, 0);
    VectorSet(tr.viewParms.ori.axis[1], -1, 0, 0);
    VectorSet(tr.viewParms.ori.axis[2], 0, 0, 1);
    R_RotateForViewer();
    tr.viewParms.projectionMatrix[0] = 2;
    tr.viewParms.projectionMatrix[5] = 1;
    tr.viewParms.projectionMatrix[11] = -1;
    backEnd.viewParms = tr.viewParms;
    tr.viewParms = {};
    tr.ori.modelMatrix[0] = 99;
    backEnd.ori.modelMatrix[0] = 88; // last model in the draw list

    static cvar_t targetGame;
    r_targetGame = &targetGame;
    ri.CM_BoxTrace = trace;
    s_sun.exists = sunFlare.initted = qtrue;
    VectorSet(s_sun.flaredirection, 0.25f, 1, 0);
    sunFlare.num_flares = torches.num_flares = 1;
    trRefEntity_t entity = {};
    VectorSet(entity.e.origin, 300, 62, 7);
    backEnd.refdef.entities = &entity;
    backEnd.refdef.num_entities = 1;
    VectorCopy(backEnd.viewParms.ori.origin, backEnd.refdef.vieworg);
    AxisCopy(backEnd.viewParms.ori.axis, backEnd.refdef.viewaxis);

    for (int view = 0; view < 3; ++view) {
        backEnd.viewParms.isPortal = view == 1;
        backEnd.viewParms.isPortalSky = view == 2;
        if (view) {
            // Straight ahead in the portal corresponds to +X in the player's scene.
            VectorSet(backEnd.refdef.vieworg, 10, 20, 30);
            AxisClear(backEnd.refdef.viewaxis);
        }
        entity.e.renderfx = RF_VIEWLENSFLARE | (backEnd.viewParms.isPortalSky ? RF_SKYENTITY : 0);
        traces = vertices = 0;
        R_DrawLensFlares();
        assert(tr.ori.modelMatrix[0] == 99 && backEnd.ori.modelMatrix[0] == 88);
        assert(traces == 2 && vertices == 8);
        assert(sunFlare.screen[0] == 0.5f && sunFlare.screen[1] == 0);
        assert(torches.screen[0] == 0 && torches.screen[1] == 0);
    }
    // Offscreen suns still generate flares, unlike offscreen torches.
    VectorSet(s_sun.flaredirection, 0.75f, 1, 0);
    VectorSet(entity.e.origin, 324, 62, 7);
    traces = vertices = 0;
    R_DrawLensFlares();
    assert(traces == 1 && vertices == 4 && sunFlare.screen[0] == 1.5f);
    s_sun.exists = qfalse;
    backEnd.viewParms.isPortalSky = qfalse;
    entity.e.renderfx = RF_LENSFLARE;
    static shader_t corona;
    static cvar_t size;
    coronaShader = &corona;
    r_lightcoronasize = &size;
    dlights.num_flares = 1;
    auto check = [&](float x, float y, int rays, int verts) {
        VectorSet(entity.e.origin, x, y, 7);
        traces = vertices = 0;
        R_DrawLensFlares();
        assert(traces == rays && vertices == verts);
    };
    check(300, 62, 1, 8); // flare and corona share the same visibility test
    blocked = true;
    check(300, 62, 1, 0);
    blocked = false;
    check(324, 62, 1, 4); // offscreen center, corona only
    dlights.dot_min = 1;
    check(300, 62, 1, 4); // outside the flare cone
    check(300, -2, 0, 0); // behind the camera
    dlights.dot_min = 0;
    entity.e.renderfx |= RF_VIEWLENSFLARE;
    check(300, 62, 2, 12); // independent effects on one entity
    puts("Queued sun, lens flare, corona visibility and sky traces passed");
}
