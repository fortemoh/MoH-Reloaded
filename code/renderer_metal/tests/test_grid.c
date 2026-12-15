// SPDX-License-Identifier: GPL-2.0-or-later
#include "../tr_surface.c"
#include <assert.h>

shaderCommands_t tess;
backEndState_t backEnd;
trGlobals_t tr;
refimport_t ri;
cvar_t *r_lodCurveError;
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

int main(void)
{
    shader_t shader = {0}; // Only the queued view needs normals for projected lights.
    cvar_t lod = {.value = 250};
    r_lodCurveError = &lod;
    backEnd.refdef.num_dlights = 3;
    tess.shader = &shader;
    for (int map = 0; map < 2; ++map) {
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
    puts("Grid seams, capacity, lightmap offsets and projected lights after flush passed");
}
