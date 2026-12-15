// SPDX-License-Identifier: GPL-2.0-or-later
#include "../tr_bsp.c"
#include <assert.h>

refimport_t ri;
static mnode_t storage[9];
static void *allocate(int size, ha_pref pref)
{
    assert(size <= sizeof(storage));
    memset(storage, 0, sizeof(storage));
    return storage;
}

static void checkLeaves(int version, int n)
{
    byte bytes[8 * sizeof(dleaf_t)] = {0};
    cplane_t plane = {0};
    dnode_t root = {.children = {-1, -n}};
    msurface_t *marks[8] = {0};
    const int stride = version == 17 ? 56 : 64;
    for (int i = 0; i < n; ++i) {
        dleaf_t leaf = {.cluster = i, .area = i + 3, .mins = {-i, 1, 2}, .maxs = {3, 4, i},
                        .firstLeafSurface = i, .firstTerraPatch = 17 + i, .numTerraPatches = 2,
                        .firstStaticModel = 312, .numStaticModels = 27};
        memcpy(bytes + stride * i, &leaf, stride);
    }
    map_version = version;
    s_worldData = (world_t){.planes = &plane, .numplanes = 1, .marksurfaces = marks};
    gamelump_t nodes = {.buffer = (void *)&root, .length = sizeof(root)};
    gamelump_t leaves = {.buffer = bytes, .length = n * stride};
    R_LoadNodesAndLeafs(&nodes, &leaves);
    assert(s_worldData.numnodes == n + 1 && s_worldData.numClusters == n);
    assert(storage->plane == &plane && storage->children[1] == &storage[n]);
    assert(storage[1].parent == storage && storage[n].parent == storage);
    for (int i = 0; i < n; ++i) {
        mnode_t *leaf = &storage[i + 1];
        assert(leaf->cluster == i && leaf->area == i + 3);
        assert(leaf->mins[0] == -i && leaf->maxs[2] == i);
        assert(leaf->firstmarksurface == &marks[i]);
        assert(leaf->firstTerraPatch == 17 + i && leaf->numTerraPatches == 2);
    }
}

int main(void)
{
    ri.Hunk_Alloc = allocate;
    checkLeaves(17, 2);
    checkLeaves(17, 8); // 448 bytes would also divide evenly into seven modern leaves.
    checkLeaves(19, 2);
    checkLeaves(19, 8);
    puts("Legacy and modern BSP leaves, parents and surface ranges passed");
}
