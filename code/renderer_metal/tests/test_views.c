// SPDX-License-Identifier: GPL-2.0-or-later
#include "../tr_world.c"
#include "../tr_temporal.c"
#include <assert.h>

trGlobals_t tr;
backEndState_t backEnd;
refimport_t ri;
cvar_t *r_fatpvs, *r_lockpvs, *r_showcluster, *r_novis;

// All splits intersect the fat box. The last leaf in BSP order contains the eye.
// Each cluster sees only itself, so replacing the eye's PVS would drop its leaf.
static void checkClusters(int count)
{
    static mnode_t nodes[256];
    static byte vis[128][16];
    world_t world = {0};
    cvar_t off = {0}, radius = {0}, novis = {0};
    cplane_t plane = {.normal = {1, 0, 0}};
    radius.value = 32;
    r_lockpvs = r_showcluster = &off;
    r_novis = &novis;
    r_fatpvs = &radius;
    tr.world = &world;
    tr.viewCluster = -1;
    world.nodes = nodes;
    world.numDecisionNodes = count - 1;
    world.numnodes = count * 2 - 1;
    world.vis = &vis[0][0];
    world.clusterBytes = sizeof(vis[0]);
    world.numClusters = count;
    memset(nodes, 0, sizeof(nodes));
    for (int i = 0; i < count; ++i) {
        vis[i][i >> 3] = 1 << (i & 7);
        nodes[count - 1 + i].cluster = i;
        if (i == count - 1) break;
        nodes[i].contents = CONTENTS_NODE;
        nodes[i].plane = &plane;
        nodes[i].children[0] = &nodes[count - 1 + i];
        nodes[i].children[1] = &nodes[i == count - 2 ? 2 * count - 2 : i + 1];
        nodes[i].children[0]->parent = &nodes[i];
        nodes[i].children[1]->parent = &nodes[i];
    }
    for (int side = -1; side <= 1; side += 2) {
        tr.viewParms.pvsOrigin[0] = side;
        R_MarkLeaves();
        assert(R_PointInLeaf(tr.viewParms.pvsOrigin)->visframe == tr.visCount);
        int visible = 0;
        for (int i = count - 1; i < world.numnodes; ++i)
            visible += nodes[i].visframe == tr.visCount;
        assert(visible == (count < MAX_FATPVS_CLUSTERS ? count : MAX_FATPVS_CLUSTERS));
        int frame = tr.visCount;
        R_MarkLeaves();
        assert(tr.visCount == frame);
    }

    // Only the first leaf sees cluster zero. Zero-initialized internal
    // nodes outside its path must not acquire the current visibility tag.
    radius.value = 0;
    tr.viewCluster = -1;
    tr.viewParms.pvsOrigin[0] = 1;
    R_MarkLeaves();
    // Toggling visibility at a stationary camera must invalidate the cache.
    novis.integer = 1;
    novis.modified = qtrue;
    R_MarkLeaves();
    assert(nodes[world.numnodes - 1].visframe == tr.visCount);
    novis.integer = 0;
    novis.modified = qtrue;
    R_MarkLeaves();
    for (int i = 0; i < world.numnodes; ++i)
        assert((nodes[i].visframe == tr.visCount) == (i == 0 || i == count - 1));
}

static void checkGridLights(void)
{
    srfGridMesh_t grid = {.meshBounds = {{-1, -1, -1}, {1, 1, 1}}};
    dlight_t lights[3] = {
        {.origin = {100, 0, 0}, .transformed = {0, 0, 0}, .radius = 1},
        {.origin = {0, 0, 0}, .transformed = {-100, 0, 0}, .radius = 1},
        {.origin = {102, 0, 0}, .transformed = {2, 0, 0}, .radius = 1}
    };
    tr.refdef.dlights = lights;
    assert(R_FastDlightGrid(&grid, 7) == 5 && grid.dlightBits == 5);
    assert(R_FastDlightGrid(&grid, 2) == 0 && !grid.dlightBits);
    tr.refdef.dlights = NULL;
}

static void checkHistory(void)
{
    const int views[][4] = {{192, 108, 1536, 864}, {0, 0, 1920, 1080}, {192, 108, 1536, 864},
                            {193, 108, 1536, 864}, {193, 109, 1536, 864}, {193, 109, 1535, 863}};
    cvar_t cut = {.value = 64};
    r_temporalCutDist = &cut;
    memcpy(backEnd.viewParms.world.modelMatrix, rt_identity, sizeof(rt_identity));
    for (int i = 0; i < ARRAY_LEN(views); ++i) {
        for (int repeat = 0; repeat < 2; ++repeat) {
            ++rt.frame;
            backEnd.viewParms.ori.origin[0]++;
            R_TemporalCamera(&rt.camera[0], views[i]);
            assert(rt.camera[0].history == repeat);
        }
    }
}

int main(void)
{
    checkGridLights();
    checkHistory();
    checkClusters(1);
    checkClusters(31);
    checkClusters(32);
    checkClusters(33);
    checkClusters(128);
    puts("Viewport history, PVS capacity, camera movement and cache reuse passed");
}
