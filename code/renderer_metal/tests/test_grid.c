// SPDX-License-Identifier: GPL-2.0-or-later
#include "../tr_surface.c"
#include <assert.h>

shaderCommands_t tess;
backEndState_t backEnd;
trGlobals_t tr;
refimport_t ri;
cvar_t *r_lodCurveError;
cvar_t *r_metalStaticWorld, *r_primitives, *r_developer, *r_showtris, *r_shownormals;
static int flushed, checkGrid, firstVertex, firstIndex, quads, width;

static void verifyBatch(void)
{
    assert(tess.numVertexes < SHADER_MAX_VERTEXES && tess.numIndexes < SHADER_MAX_INDEXES);
    if (firstIndex == tess.numIndexes) {
        assert(firstVertex == tess.numVertexes);
        assert(!tess.dlightBits);
        return;
    }
    assert(tess.dlightBits == 4);
    for (int i = firstIndex; i < tess.numIndexes; i += 6) {
        const int v = quads + quads / (width - 1);
        const int order[] = {v, v + width, v + 1, v + 1, v + width, v + width + 1};
        for (int j = 0; j < 6; ++j) {
            const unsigned n = tess.indexes[i + j];
            assert(n >= firstVertex && n < tess.numVertexes);
            assert(tess.xyz[n][0] == order[j]);
            assert(tess.normal[n][2] == 1 && tess.vertexColors[n][3] == 255);
            assert(tess.texCoords[n][1][0] == (tess.dlightMap ? 0.75f : 0.5f));
        }
        ++quads;
    }
}

void RB_EndSurface(void)
{
    assert(++flushed <= 5);
    if (checkGrid) verifyBatch();
    else assert(!tess.dlightBits);
}

void RB_BeginSurface(shader_t *shader)
{
    tess.numVertexes = firstVertex = 0;
    tess.numIndexes = firstIndex = 0;
    tess.dlightBits = 0;
}

static void grid(int size, int verts, int indexes, int map)
{
    float errors[MAX_GRID_SIZE] = {0};
    srfGridMesh_t *g = calloc(1, sizeof(*g) + (size * size - 1) * sizeof(drawVert_t));
    width = g->width = g->height = size;
    g->widthLodError = g->heightLodError = errors;
    g->lightmapOffset[0] = 0.25f;
    g->dlightBits = 4;
    for (int i = 0; i < size * size; ++i) {
        g->verts[i].xyz[0] = i;
        g->verts[i].normal[2] = 1;
        g->verts[i].lightmap[0] = 0.5f;
        g->verts[i].color[3] = 255;
    }
    checkGrid = 1;
    flushed = quads = tess.dlightBits = 0;
    tess.dlightMap = map;
    tess.numVertexes = firstVertex = verts;
    tess.numIndexes = firstIndex = indexes;
    RB_SurfaceGrid(g);
    verifyBatch();
    assert(quads == (size - 1) * (size - 1));
    free(g);
}

void RB_StageIteratorLightmappedMultitextureUnfogged(void) {}
void RB_StaticMeshVertexes(staticSurface_t *surf, cStaticModelUnpacked_t *model, int base, int count)
{
    assert(0 && "unexpected model in face batch");
}
void RB_MaterializeMeshIndexes(void)
{
    assert(0 && "unexpected mesh index slice in face batch");
}

static void checkStaticFaces(srfTriangles_t *tris)
{
    static cvar_t enabled = {.integer = 1}, off = {0};
    world_t world = {.staticFaces = 1};
    tr.world = &world;
    r_metalStaticWorld = &enabled;
    r_primitives = r_developer = r_showtris = r_shownormals = &off;
    tess.currentStageIteratorFunc = RB_StageIteratorLightmappedMultitextureUnfogged;
    RB_BeginSurface(tess.shader);
    tess.dlightMap = 0;

    const unsigned order[] = {2, 0, 1, 2, 3, 0};
    const size_t offset = offsetof(srfSurfaceFace_t, points) + 4 * sizeof(float[VERTEXSIZE]);
    srfSurfaceFace_t *face = calloc(1, offset + sizeof(order));
    face->ofsIndices = offset;
    memcpy((byte *)face + offset, order, sizeof(order));
    face->points[2][0] = 12;
    face->points[3][0] = 13;
    face->numPoints = 3;
    face->numIndices = 3;
    face->staticVertex = 70000;
    // Poison stale mesh data. The two face jobs must recover their own counts on fallback.
    memset(tess.staticJobs, 0xff, 2 * sizeof(tess.staticJobs[0]));
    RB_SurfaceFace(face);
    srfSurfaceFace_t *quad = malloc(offset + sizeof(order));
    memcpy(quad, face, offset + sizeof(order));
    quad->numPoints = 4;
    quad->numIndices = 6;
    quad->staticVertex = 100;
    RB_SurfaceFace(quad);
    assert(tess.numStaticJobs == 2 && tess.numStaticVertexes == 7);
    assert(tess.indexes[0] == 70002 && tess.indexes[7] == 103);

    // CPU geometry ends the static prefix, even if another eligible face follows.
    RB_SurfaceTriangles(tris);
    RB_SurfaceFace(face);
    assert(tess.numStaticJobs == 2 && tess.numStaticVertexes == 7);
    assert(tess.numVertexes == 13 && tess.numIndexes == 15);
    RB_StaticMaterialize();
    const unsigned expected[] = {2, 0, 1, 5, 3, 4, 5, 6, 3, 7, 8, 9, 12, 10, 11};
    assert(!memcmp(tess.indexes, expected, sizeof(expected)));
    assert(tess.xyz[2][0] == 12 && tess.xyz[6][0] == 13 && tess.xyz[12][0] == 12);
    assert(!tess.numStaticJobs && !tess.numStaticVertexes);
    free(quad);
    free(face);
    tr.world = NULL;
}

int main(void)
{
    shader_t shader = {0}; // Only the queued view needs normals for projected lights.
    cvar_t lod = {.value = 250};
    r_lodCurveError = &lod;
    backEnd.refdef.num_dlights = 3;
    tess.shader = &shader;
    for (int map = 0; map < 2; ++map) {
        // Appending a strip must leave the earlier geometry and the next slots intact.
        tess.indexes[8] = tess.indexes[63] = 123;
        tess.xyz[6][0] = tess.xyz[23][0] = -1;
        grid(4, 7, 9, map);
        assert(!flushed && tess.numVertexes == 23 && tess.numIndexes == 63);
        assert(tess.indexes[8] == 123 && tess.indexes[63] == 123);
        assert(tess.xyz[6][0] == -1 && tess.xyz[23][0] == -1);
        grid(3, 0, SHADER_MAX_INDEXES - 15, map);
        assert(flushed == 1);
        grid(3, SHADER_MAX_VERTEXES - 6, 0, map);
        assert(flushed == 1);
        grid(MAX_GRID_SIZE, 0, 0, map);
        assert(flushed == 2);
    }
    checkGrid = flushed = tess.dlightBits = 0;
    tess.numVertexes = SHADER_MAX_VERTEXES - 2;
    int indices[] = {0, 1, 2};
    drawVert_t verts[3] = {0};
    srfTriangles_t tris = {.dlightBits = 4, .numVerts = 3, .numIndexes = 3, .verts = verts, .indexes = indices};
    verts[2].normal[0] = 1;
    RB_SurfaceTriangles(&tris);
    assert(tess.normal[2][0] == 1);
    assert(flushed == 1 && tess.numVertexes == 3 && tess.dlightBits == 4);
    backEnd.refdef.num_dlights = tess.dlightBits = 0;
    tr.refdef.num_dlights = 3; // A later view cannot affect this unlit batch.
    tess.numVertexes = tess.numIndexes = 0;
    verts[2].normal[0] = -1;
    RB_SurfaceTriangles(&tris);
    assert(tess.normal[2][0] == 1);
    shader.needsLSpherical = qtrue;
    tess.numVertexes = tess.numIndexes = 0;
    RB_SurfaceTriangles(&tris);
    assert(tess.normal[2][0] == -1);
    RB_AddSurfaceLights(4);
    assert(!tess.dlightBits);
    checkStaticFaces(&tris);
    puts("Static face batches and mixed CPU fallback passed");
    puts("Grid seams, capacity, lightmap offsets and projected lights after flush passed");
}
