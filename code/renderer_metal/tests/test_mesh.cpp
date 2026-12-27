// SPDX-License-Identifier: GPL-2.0-or-later
#include <initializer_list>
#include <cassert>
#include "../tr_model.cpp"
#include "../tr_staticmodels.cpp"

skelSurfaceGame_s::skelSurfaceGame_s() = default;
trGlobals_t tr;
backEndState_t backEnd;
shaderCommands_t tess;
refimport_t ri;
backEndData_t *backEndData;
cvar_t *r_drawspherelights;

static void checkLod()
{
    skelSurfaceGame_t sf{};
    skelIndex_t levels[TIKI_MAX_VERTEXES];
    sf.pCollapseIndex = levels;
    for (int n : {3, 4, 5, 8, 17, TIKI_MAX_VERTEXES}) {
        sf.numVerts = n;
        for (int i = 0; i < n; ++i) levels[i] = (n - i) / 2;
        for (int cutoff = -1; cutoff <= n; ++cutoff) {
            int count = n;
            if (n > 3) {
                while (count && levels[count - 1] < cutoff) --count;
                if (count < 3) count = 0;
            }
            assert(R_LodVertexCount(&sf, cutoff) == count);
        }
    }

    skelIndex_t triangles[] = {0, 1, 2, 1, 3, 4};
    skelIndex_t collapse[] = {0, 1, 2, 2, 3};
    sf.numVerts = 5;
    sf.numTriangles = 2;
    sf.pTriangles = triangles;
    sf.pCollapse = collapse;
    assert(RB_AppendMeshIndexes(&sf, 5, 6) == 6);
    assert(tess.indexes[5] == 10);
    assert(RB_AppendMeshIndexes(&sf, 4, 9) == 3);
    assert(RB_AppendMeshIndexes(&sf, 4, 12345) == 3);
    assert(tess.indexes[8] == 11 && tess.indexes[11] == 12347);
    assert(collapsedNumLists == 1);
    collapsedPoolUsed = COLLAPSED_POOL;
    assert(RB_AppendMeshIndexes(&sf, 3, 11) == 3);
    assert(tess.numIndexes == 15 && tess.indexes[14] == 13 && collapsedPoolUsed == 3);
    R_CollapsedReset();
}

static void checkVertices()
{
    static backEndData_t data;
    world_t world{};
    tr.world = &world;
    backEndData = &data;
    cStaticModelUnpacked_t sm{};
    staticSurface_t surface{};
    skelSurfaceGame_t sf{};
    vec4_t xyz[2] = {{1, 2, 3, 1}, {4, 5, 6, 1}};
    vec4_t normals[2] = {{0, 0, 1, 0}, {1, 0, 0, 0}};
    vec2_t st[2][2] = {{{1, 2}, {3, 4}}, {{5, 6}, {7, 8}}};
    byte colors[16] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 2, 3, 255, 5, 6, 7, 255};
    sf.pStaticXyz = xyz;
    sf.pStaticNormal = normals;
    sf.pStaticTexCoords = st;
    surface.surface = &sf;
    surface.ofsStaticData = 1;
    sm.firstVertexData = 4;
    world.numStaticModelData = 4;
    data.staticModelData = colors;
    RB_StaticMeshVertexes(&surface, &sm, 7, 2);
    assert(!memcmp(tess.xyz + 7, xyz, sizeof(xyz)));
    assert(!memcmp(tess.normal + 7, normals, sizeof(normals)));
    assert(!memcmp(tess.texCoords + 7, st, sizeof(st)));
    assert(!memcmp(tess.vertexColors + 7, colors + 8, 8));
    data.staticModelData = nullptr;
    RB_StaticMeshVertexes(&surface, &sm, 8, 1);
    for (byte c : tess.vertexColors[8]) assert(c == 255);
    assert(tess.vertexColors[7][0] == 1 && tess.vertexColors[9][0] == 0);
    // Late fallback must handle both deferred and already rebased indices.
    const short local[] = {1, 0, 1};
    staticJob_t &job = tess.staticJobs[0];
    job.surface = &surface;
    job.staticModel = &sm;
    job.numVertexes = 2;
    job.numIndexes = 3;
    job.staticBase = 70000;
    for (int deferred : {0, 1}) {
        tess.numStaticJobs = 1;
        tess.staticIndexes = deferred ? local : nullptr;
        for (int i = 0; i < 3; i++) tess.indexes[i] = deferred ? 99 : job.staticBase + local[i];
        RB_StaticMaterialize();
        assert(!tess.numStaticJobs && !tess.staticIndexes);
        for (int i = 0; i < 3; i++) assert(tess.indexes[i] == local[i]);
    }
    tr.world = nullptr;
}

static float testGlobalRadius(dtiki_t *)
{
    return 1.0f;
}

static void checkLights()
{
    cvar_t enabled{};
    r_drawspherelights = &enabled;
    enabled.integer = 1;
    ri.TIKI_GlobalRadius = testGlobalRadius;
    cStaticModelUnpacked_t models[2]{};
    dlight_t lights[MAX_DLIGHTS]{};
    backEnd.refdef.dlights = lights;
    backEnd.refdef.num_dlights = MAX_DLIGHTS;
    models[1].origin[0] = 99;
    models[0].axis[0][0] = 1;
    for (auto &light : lights) {
        light.origin[0] = 2;
        light.radius = 1;
    }
    for (int i : {0, 1, 0}) {
        backEnd.currentStaticModel = &models[i];
        RB_Static_BuildDLights();
        assert(backEnd.numStaticLights == (i ? 0 : MAX_DLIGHTS));
        if (!i) assert(backEnd.staticLights[0].transformed[0] == 2);
    }
    enabled.integer = 0;
    RB_Static_BuildDLights();
    assert(backEnd.numStaticLights == 0);
}

skelBoneCache_t TIKI_Skel_Bones[1];
int skeletorMorphCache[1];
cvar_t *r_primitives;
static mbSkinDraw_t submitted;
int mbIndexStatic(const short *, int) { return -1; }
void mbIndexReset(void) {}
qboolean mbSkinBegin(const mbSkinDraw_t *draw)
{
    submitted = *draw;
    return qtrue;
}
void RB_CalcLightGridColor(unsigned char *) {}
void RB_Light_Fullbright(unsigned char *) {}
void RB_Light_Real(unsigned char *) {}

static void checkSkinColors()
{
    trRefEntity_t ent{};
    cStaticModelUnpacked_t model{};
    sphereor_t sphere{};
    cvar_t lights{}, primitives{};
    r_drawspherelights = &lights;
    r_primitives = &primitives;
    lights.integer = 1;
    backEnd.currentEntity = &ent;
    backEnd.currentStaticModel = nullptr;
    backEnd.currentSphere = &sphere;
    sphere.TessFunction = RB_CalcLightGridColor;
    tess.numSkinJobs = 1;
    tess.skinDraw[0].firstVertex = 0;
    tess.skinDraw[0].numVertexes = tess.numVertexes = 3;
    tess.dlightBits = 0;
    for (int color : {0x12345678, -1, 0}) {
        ent.iGridLighting = color;
        assert(RB_SkinBegin() == 2 && submitted.numLights == 0);
        assert(!memcmp(submitted.ambient, &color, sizeof(color)));
    }

    // Cases where the entity's grid value isn't the color of this draw.
    backEnd.currentEntity = &tr.worldEntity;
    assert(RB_SkinBegin() == 1 && submitted.numLights == -1);
    backEnd.currentEntity = nullptr;
    assert(RB_SkinBegin() == 1);
    backEnd.currentEntity = &ent;
    backEnd.currentStaticModel = &model;
    assert(RB_SkinBegin() == 1);
    backEnd.currentStaticModel = nullptr;
    lights.integer = 0;
    assert(RB_SkinBegin() == 1);
    lights.integer = 1;
    sphere.TessFunction = RB_Light_Fullbright;
    assert(RB_SkinBegin() == 1);
    sphere.TessFunction = RB_Light_Real;
    sphere.numRealLights = 1;
    sphere.light[0].eType = LIGHT_POINT;
    assert(RB_SkinBegin() == 2 && submitted.numLights == 1);
    assert(submitted.lights == sphere.light);
    puts("Skinned grid RGBA and lighting fallbacks passed");
}


int main()
{
    checkLod();
    checkVertices();
    checkLights();
    checkSkinColors();
    puts("Mesh LOD, collapse reuse, static vertex copies and changing lights passed");
}
