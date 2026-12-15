// SPDX-License-Identifier: GPL-2.0-or-later
#include "../tr_surface.c"
#include <assert.h>

shaderCommands_t tess;
backEndState_t backEnd;
refimport_t ri;
terrainVert_t *g_pVert;
terraTri_t *g_pTris;

void RB_EndSurface(void) { assert(0); }
void RB_BeginSurface(shader_t *shader) { assert(0); }

int main(void)
{
    terrainVert_t vertices[8] = {0};
    terraTri_t tris[5] = {0};
    srfTerrain_t patch = {.iVertHead = 6, .iTriHead = 4, .nVerts = 4, .nTris = 2};
    g_pVert = vertices;
    g_pTris = tris;
    vertices[6].iNext = 2;
    vertices[2].iNext = 7;
    vertices[7].iNext = 3;
    tris[4] = (terraTri_t){.iPt = {2, 7, 6}, .iNext = 1, .byConstChecks = 4};
    tris[1] = (terraTri_t){.iPt = {7, 2, 3}};
    vertices[2].texCoords[1][0] = 0.75f;
    patch.dlightBits = 2;
    tess.numVertexes = 3;
    tess.numIndexes = 6;
    RB_DrawTerrainTris(&patch);
    assert(tess.numVertexes == 7 && tess.numIndexes == 9);
    assert(tess.indexes[6] == 4 && tess.indexes[7] == 5 && tess.indexes[8] == 3);
    assert(tess.texCoords[4][1][0] == 0.75f && tess.dlightBits == 2);

    // Same order, new draw base, height and lighting.
    uint64_t start = patch.orderStart;
    VectorSet(vertices[2].xyz, LIGHTMAP_SIZE, 0, 13);
    patch.dlightMap = 1;
    patch.lmapStep = 2;
    patch.lmapX = 0.125f;
    patch.lmapY = 0.5f;
    RB_DrawTerrainTris(&patch);
    assert(patch.orderStart == start && tess.xyz[8][2] == 13);
    assert(tess.normal[8][2] == 1 && tess.vertexColors[8][3] == 255);
    assert(tess.texCoords[8][1][0] == 0.625f && tess.texCoords[8][1][1] == 0.5f);
    assert(tess.indexes[9] == 8 && tess.indexes[10] == 9 && tess.indexes[11] == 7);

    // Fill the ring with a different order.
    srfTerrain_t other = patch;
    other.iTriHead = 1;
    other.nTris = 1;
    tris[1].byConstChecks = 4;
    for (int i = 0; i < 20000; i++) {
        other.orderStart = 0;
        tess.numIndexes = tess.numVertexes = 0;
        RB_DrawTerrainTris(&other);
        assert(tess.indexes[0] == 2 && tess.indexes[1] == 1 && tess.indexes[2] == 3);
    }

    // The first order has been evicted. Restore the masked triangle.
    tris[1].byConstChecks = 0;
    RB_DrawTerrainTris(&patch);
    assert(patch.orderStart != start && tess.numIndexes == 6);
    assert(tess.indexes[3] == 5 && tess.indexes[4] == 6 && tess.indexes[5] == 4);
    puts("Terrain order, draw masks, height morphing, lighting and eviction passed");
}
