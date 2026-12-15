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
    cvar_t off = {0}, radius = {0};
    cplane_t plane = {.normal = {1, 0, 0}};
    radius.value = 32;
    r_lockpvs = r_showcluster = r_novis = &off;
    r_fatpvs = &radius;
    tr.world = &world;
    tr.viewCluster = -1;
    world.nodes = nodes;
    world.numnodes = count * 2 - 1;
    world.vis = &vis[0][0];
    world.clusterBytes = sizeof(vis[0]);
    world.numClusters = count;
    memset(nodes, 0, sizeof(nodes));
    for (int i = 0; i < count; ++i) {
        vis[i][i >> 3] = 1 << (i & 7);
        nodes[count - 1 + i].cluster = i;
        if (i == count - 1) break;
        nodes[i].contents = nodes[i].cluster = -1;
        nodes[i].plane = &plane;
        nodes[i].children[0] = &nodes[count - 1 + i];
        nodes[i].children[1] = &nodes[i == count - 2 ? 2 * count - 2 : i + 1];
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
    checkHistory();
    checkClusters(1);
    checkClusters(31);
    checkClusters(32);
    checkClusters(33);
    checkClusters(128);
    puts("Viewport history, PVS capacity, camera movement and cache reuse passed");
}
