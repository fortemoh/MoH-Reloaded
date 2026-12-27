// SPDX-License-Identifier: GPL-2.0-or-later
#include <algorithm>
#include <cassert>
#include "../tr_sphere_shade.cpp"

trGlobals_t tr;
backEndState_t backEnd;
refimport_t ri;
vec3_t vec3_origin;
cvar_t *r_drawspherelights, *r_entlight_scale, *r_targetGame;
static mnode_t leaf;
static int traces;

mnode_t *R_PointInLeaf(const vec3_t) { return &leaf; }
float NormalizeColor(const vec3_t, vec3_t) { abort(); }

void R_GetLightingGridValue(const vec3_t, vec3_t light) { VectorClear(light); }

static void checkQueuedLighting()
{
    static cvar_t scale = {};
    r_entlight_scale = &scale;
    tr.identityLight = tr.overbrightMult = scale.value = 1;
    backEnd.currentSphere = &backEnd.spareSphere;
    VectorSet(ambientlight, 30, 30, 30);
    for (int flags : {0, RDF_FULLBRIGHT}) {
        tr.refdef.rdflags = flags ^ RDF_FULLBRIGHT;
        backEnd.refdef.rdflags = flags;
        RB_Sphere_ResetPointColors();
        assert(backEnd.currentSphere->ambient.level[0] == (flags ? 50 : 30));
    }
}

static void trace(trace_t *result, const vec3_t, const vec3_t end, const vec3_t, const vec3_t, int, int, int)
{
    ++traces;
    result->surfaceFlags = s_cmNoCurves->integer ? SURF_SKY : 0;
    VectorCopy(end, result->endpos);
}

static void checkLights(const int *strength, int n)
{
    spherel_t *refs[13] = {&tr.sSunLight};
    int order[12];
    leaf.lights = refs;
    leaf.numlights = n + 1;
    for (int i = 0; i < n; ++i) {
        spherel_t &light = tr.sLights[i];
        refs[i + 1] = &light;
        order[i] = i;
        light.leaf = &leaf;
        VectorSet(light.origin, 50, 50, 50); // squared distance 7500, no change to intensity
        light.intensity = strength[i];
        light.color[0] = i + 1;
    }
    std::stable_sort(order, order + n, [&](int a, int b) { return strength[a] > strength[b]; });
    for (int sun = 0; sun <= 1; ++sun) {
        s_sun.exists = sun;
        for (int limit = 0; limit <= 8; ++limit) {
            vec3_t pos[9] = {}, rgb[9] = {};
            int count = R_GatherLightSources(vec3_origin, pos, rgb, limit);
            assert(count == std::min(limit, n + sun));
            if (count && sun) assert(pos[0][2] == 16384);
            for (int j = sun; j < count; ++j) {
                int id = order[j - sun];
                assert(pos[j][2] == 50);
                assert(fabsf(rgb[j][0] - strength[id] * (id + 1) / 200.f) < 1e-6f);
            }
            assert(pos[count][2] == 0);
        }
    }
}

int main()
{
    static world_t world;
    byte vis = 1;
    cvar_t curves = {}, lights = {}, targetGame = {};
    s_cmNoCurves = &curves;
    r_drawspherelights = &lights;
    r_targetGame = &targetGame;
    lights.integer = 1;
    tr.world = &world;
    world.vis = &vis;
    ri.CM_BoxTrace = trace;
    s_sun.direction[2] = 1;
    for (int i = 0; i < 4; ++i) {
        curves.integer = i & 1;
        for (int repeat = 0; repeat < 2; ++repeat) {
            vec3_t end;
            qboolean hit;
            RB_Sphere_SunTrace(vec3_origin, end, &hit);
            assert(traces == i + 1 && hit == curves.integer && end[2] == 16384);
        }
    }
    int ties[] = {8, 7, 5, 7, 12, 10, 12, 6, 11, 8, 11, 9};
    for (int n = 0; n <= 12; ++n) checkLights(ties, n);
    int keys[] = {5, 6, 7, 8, 9, 10, 11, 12};
    do {
        checkLights(keys, 8);
    } while (std::next_permutation(keys, keys + 8));
    checkQueuedLighting();
    puts("Queued lighting, sun trace cache and strongest lights passed (ties, 40320 permutations, limits 0-8, with and without sun)");
}
