// CPU-only snapshot probe. The next tessellation reuses the same live slots.
#include "tr_terrain.c"
#include <pthread.h>
#define REQUIRE(e) do { if (!(e)) { fprintf(stderr,"terrain:%d: %s\n",__LINE__, #e); abort(); } } while (0)
trGlobals_t tr;
glconfig_t glConfig;
refimport_t ri;
static world_t world;
static cTerraPatchUnpacked_t patch;
static terraTri_t triangles[4];
static glIndex_t arena[MAX_TERRAIN_FRAME_INDEXES + 2], cache[TER_PATCH_MAX_INDEXES];
static short cached;
static backEndData_t data;
backEndData_t *backEndData = &data;
static cvar_t caching;
cvar_t *r_terrainCache;
static int unsafe;
static void *draw(void *arg) {
    terrainPatchFrame_t *f = arg;
    if (!f->indexes) {
        REQUIRE(f->live->iTriHead == 3 && g_pTris[3].iPt[0] == 73);
        unsafe++;
    } else {
        REQUIRE(f->numIndexes == 6);
        for (int i=0; i<6; ++i) REQUIRE(f->indexes[i] == 7+i);
    }
    return NULL;
}
static int pages;
static void *allocate(int bytes) {
    REQUIRE(bytes == TERRAIN_PATCHES_PER_PAGE * TER_PATCH_MAX_INDEXES * sizeof(glIndex_t));
    ++pages;
    return malloc(bytes);
}
int main(void) {
    glConfig.smpActive = qtrue;
    ri.Malloc = allocate;
    tr.world = &world;
    world.terraPatches = &patch;
    g_pTris = triangles;
    data.terrainIndexes = arena;
    g_pPatchIndexes = cache;
    g_pPatchNumIndexes = &cached;
    r_terrainCache = &caching;
    for (int c=0; c<=4; c+=4) for(int left=0; left<=7; ++left) {
        pthread_t worker;
        caching.integer = c;
        cached = -1;
        patch.drawinfo.iTriHead = 1;
        patch.drawinfo.nTris = 2;
        triangles[1].iNext = 2;
        triangles[1].byConstChecks = triangles[2].byConstChecks = 4;
        for(int i=0; i<6; ++i) triangles[1+i/3].iPt[i%3] = 7+i;
        data.numTerrainIndexes = MAX_TERRAIN_FRAME_INDEXES - left;
        arena[MAX_TERRAIN_FRAME_INDEXES] = 0x12345678;
        terrainPatchFrame_t *f = (terrainPatchFrame_t *)R_TerrainFrameSurface(&patch);
        REQUIRE(data.numTerrainIndexes <= MAX_TERRAIN_FRAME_INDEXES);
        REQUIRE(arena[MAX_TERRAIN_FRAME_INDEXES] == 0x12345678);
        // A legal schedule: the next front end completes before the worker loads its first index.
        patch.drawinfo.iTriHead = 3;
        triangles[3].iPt[0] = 73;
        memset(cache, 0x33, sizeof(cache));
        REQUIRE(!pthread_create(&worker, NULL, draw, f));
        REQUIRE(!pthread_join(worker, NULL));
    }
    REQUIRE(!unsafe && pages == 1);
    // Reuse the same slot twice, from the first page through the last.
    for (int pass=0; pass<2; ++pass) {
        data.numTerrainSurfs = 0;
        data.numTerrainIndexes = MAX_TERRAIN_FRAME_INDEXES;
        patch.drawinfo.iTriHead = 1;
        caching.integer = 0;
        for (int i=0; i<MAX_TERRAIN_FRAME_PATCHES; ++i) {
            triangles[1].iPt[0] = i + pass;
            terrainPatchFrame_t *f = (terrainPatchFrame_t *)R_TerrainFrameSurface(&patch);
            REQUIRE(f == data.terrainSurfs + i && f->indexes && f->numIndexes == 6);
        }
        REQUIRE(*R_TerrainFrameSurface(&patch) == SF_SKIP);
        REQUIRE(pages == ARRAY_LEN(data.terrainOverflow));
        for (int i=0; i<MAX_TERRAIN_FRAME_PATCHES; ++i)
            REQUIRE(data.terrainSurfs[i].indexes[0] == i + pass);
    }
    printf("PASS terrain cached/uncached cases=16 mutable_worker_reads=%d pages=%d patches=%d twice\n",
           unsafe, pages, MAX_TERRAIN_FRAME_PATCHES);
    for (int j=0; j<ARRAY_LEN(data.terrainOverflow); ++j) free(data.terrainOverflow[j]);
    return 0;
}
