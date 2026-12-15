// SPDX-License-Identifier: GPL-2.0-or-later
#include "../tr_main.c"
#include "../tr_shader.c"
#include <assert.h>

static backEndData_t data;
backEndData_t *backEndData = &data;
int r_numsprites;

static void checkKey(unsigned key, int shader, int entity, int light, int model)
{
    shader_t *decoded;
    int n, map;
    qboolean isStatic;
    R_DecomposeSort(key, &n, &decoded, &map, &isStatic);
    assert(decoded == tr.sortedShaders[shader] && n == entity);
    assert(map == light && !!isStatic == model);
    assert(key != ~0u);
}

// Exercise a full list with sparse digits, the top bit and separated runs of equal keys.
static void checkSparseRuns(drawSurf_t *list)
{
    static surfaceType_t ids[MAX_DRAWSURFS];
    static const unsigned keys[] = { 0x10, 0x8010, 0x00108010, 0x80000010 };
    for (int i = 0; i < MAX_DRAWSURFS; i++) {
        list[i].sort = keys[3 - (i / 2) % 4];
        list[i].surface = &ids[i];
    }
    R_RadixSort(list, MAX_DRAWSURFS);
    for (int i = 0; i < MAX_DRAWSURFS; i++) {
        const int group = i / (MAX_DRAWSURFS / 4);
        const int run = (i % (MAX_DRAWSURFS / 4)) / 2;
        assert(list[i].sort == keys[group]);
        assert(list[i].surface == &ids[run * 8 + (3 - group) * 2 + i % 2]);
    }
}

static void checkRunLimits(drawSurf_t *list)
{
    static surfaceType_t ids[MAX_DRAWSURFS];
    const int n = MAX_DRAWSURFS;
    R_RadixSort(list, 0);
    R_RadixSort(list, 1);
    for (int test = 0; test < 4; ++test) {
        for (int i = 0; i < n; ++i) {
            list[i].surface = &ids[i];
            switch (test) {
            case 0: list[i].sort = 1; break;
            case 1: list[i].sort = i != n - 1; break;
            case 2: list[i].sort = i == 0; break;
            case 3: list[i].sort = (i & 1) ? 0 : ~0u; break;
            }
        }
        R_RadixSort(list, n);
        for (int i = 0; i < n; ++i) {
            int original = i;
            if (test == 1) original = (i + n - 1) % n;
            if (test == 2) original = (i + 1) % n;
            if (test == 3) original = (2 * i + (i < n / 2)) % n;
            assert(list[i].surface == &ids[original]);
            if (i) assert(list[i-1].sort <= list[i].sort);
        }
    }
}

int main(void)
{
    static shader_t low, high;
    static surfaceType_t surfaces[300];
    drawSurf_t *list = data.drawSurfs;
    tr.refdef.drawSurfs = list;
    tr.refdef.spriteSurfs = data.spriteSurfs;
    tr.shiftedEntityNum = 4095 << QSORT_ENTITYNUM_SHIFT;
    tr.shiftedIsStatic = 1 << QSORT_STATICMODEL_SHIFT;
    tr.sortedShaders[0] = &low;
    tr.sortedShaders[2048] = &high;
    high.sortedIndex = 2048;
    R_AddDrawSurf(surfaces, &high, 15);
    R_AddDrawSurf(surfaces + 1, &low, 15);
    assert(list[0].sort > list[1].sort);

    for (int count = 200; count <= 300; count += 100) {
        tr.refdef.numDrawSurfs = 0;
        for (int i = 0; i < count; i++)
            R_AddDrawSurf(surfaces + i, i % 2 ? &low : &high, 15);
        R_RadixSort(list, count);
        for (int i = 0; i < count; i++) {
            checkKey(list[i].sort, i < count/2 ? 0 : 2048, 4095, 15, 1);
            assert(list[i].surface == surfaces + (2*i % count) + (i < count/2));
        }
    }
    checkSparseRuns(list);
    checkRunLimits(list);
    for (int i = 1; i < MAX_SHADERS; ++i) {
        high.sortedIndex = i;
        tr.sortedShaders[i] = &high;
        tr.refdef.numDrawSurfs = 0;
        R_AddDrawSurf(surfaces, &high, 15);
        checkKey(list->sort, i, 4095, 15, 1);
        assert((list->sort >> QSORT_SHADERNUM_SHIFT) == (unsigned)i);
    }

    // Insertion between queueing and execution shifts ordinary keys and the
    // sprite's shader number. The already sorted sprite distance stays intact.
    tr.shiftedEntityNum = ENTITYNUM_WORLD << QSORT_ENTITYNUM_SHIFT;
    tr.shiftedIsStatic = tr.refdef.numDrawSurfs = 0;
    high.sortedIndex = 2047;
    R_AddDrawSurf(surfaces, &high, 7);
    R_AddSpriteSurf(surfaces + 1, &high, 128);
    unsigned spriteKey = data.spriteSurfs->sort;
    assert(spriteKey == (2047u << 21 | (unsigned)(MAX_SPRITE_DIST_SQUARED - 128)));
    r_numsprites = data.commands.used = 1;
    data.sprites[0].shaderNum = 2047;
    FixRenderCommandList(2047);
    assert((list->sort >> QSORT_SHADERNUM_SHIFT) == 2048);
    checkKey(list->sort, 2048, ENTITYNUM_WORLD, 7, 0);
    assert(data.sprites[0].shaderNum == 2048 && data.spriteSurfs->sort == spriteKey);
    puts("All shader indices, stable radix ordering, queued insertion and sprite keys passed");
}
