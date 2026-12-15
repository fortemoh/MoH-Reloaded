// SPDX-License-Identifier: GPL-2.0-or-later
#include "../tr_shade.c"
#include "../tr_shade_calc.c"
#include <assert.h>

trGlobals_t tr;
backEndState_t backEnd;
refimport_t ri;
cvar_t *r_drawspherelights, *r_static_shaderdata0, *r_static_shaderdata1, *r_static_shaderdata2;
cvar_t *r_static_shadermultiplier0, *r_static_shadermultiplier1, *r_static_shadermultiplier2, *r_static_shadermultiplier3;

static void checkDotView(alphaGen_t gen)
{
    shaderStage_t stage = {.rgbGen = CGEN_IDENTITY, .alphaGen = gen, .alphaMax = 1};
    VectorSet(backEnd.refdef.viewaxis[0], 1, 0, 0);
    ComputeColors(&stage);
    byte x = tess.svars.colors[0][3], y = tess.svars.colors[1][3];
    assert(x != y);

    VectorSet(backEnd.refdef.viewaxis[0], 0, 1, 0);
    ComputeColors(&stage);
    assert(tess.svars.colors[0][3] == y && tess.svars.colors[1][3] == x);
}

static void checkGrid(void)
{
    static cStaticModelUnpacked_t model;
    static trRefEntity_t entity;
    static dlight_t light;
    byte colors[8];
    tr.identityLight = 1;
    tr.identityLightByte = 255;
    backEnd.refdef.rdflags = RDF_NOWORLDMODEL;
    backEnd.currentStaticModel = &model;
    backEnd.refdef.dlights = &light;
    VectorSet(model.origin, 10, 0, 0);
    VectorSet(light.origin, 20, 0, 0);
    VectorSet(light.color, 0.0625f, 0, 0);
    light.radius = 10;

    for (int n = 0; n < 3; ++n) {
        backEnd.refdef.num_dlights = n & 1;
        RB_CalcLightGridColor(colors);
        assert(colors[0] == (n == 1 ? 196 : 150));
        assert(colors[1] == 150 && colors[2] == 150 && colors[3] == 255);
        assert(!memcmp(colors, colors + 4, 4));
    }
    backEnd.refdef.num_dlights = 1;
    VectorCopy(model.origin, light.origin);
    RB_CalcLightGridColor(colors);
    assert(colors[0] == 255 && colors[1] == colors[2] && colors[1] > 0);

    backEnd.currentStaticModel = NULL;
    backEnd.currentEntity = &entity;
    entity.iGridLighting = 0x12345678;
    RB_CalcLightGridColor(colors);
    assert(!memcmp(colors, &entity.iGridLighting, 4) && !memcmp(colors, colors + 4, 4));
}

int main(void)
{
    // Another scene has advanced the front end. The portal transforms the
    // drawing camera, but these shader inputs still use the queued scene.
    tr.refdef.sky_alpha = 1;
    VectorSet(tr.refdef.vieworg, 11, 12, 0);
    VectorSet(tr.refdef.viewaxis[0], 0, 1, 0);
    backEnd.viewParms.isPortal = qtrue;
    VectorSet(backEnd.viewParms.ori.origin, 20, 30, 0);
    VectorSet(backEnd.viewParms.ori.axis[0], 0, 0, 1);
    backEnd.refdef.sky_alpha = 0.25f;
    VectorSet(backEnd.refdef.vieworg, 2, -4, 0);
    tess.numVertexes = 2;

    shaderStage_t stage = {.rgbGen = CGEN_IDENTITY, .alphaGen = AGEN_SKYALPHA};
    ComputeColors(&stage);
    assert(tess.svars.colors[0][3] == 63 && tess.svars.colors[1][3] == 63);
    stage.alphaGen = AGEN_ONE_MINUS_SKYALPHA;
    ComputeColors(&stage);
    assert(tess.svars.colors[0][3] == 191 && tess.svars.colors[1][3] == 191);

    const vec2_t rate = {0.5f, 2};
    float st[] = {0, 1, 2, 3};
    RB_CalcParallaxTexCoords(rate, st);
    assert(st[0] == 1 && st[1] == -7 && st[2] == 3 && st[3] == -5);

    VectorSet(tess.normal[0], 1, 0, 0);
    VectorSet(tess.normal[1], 0, 1, 0);
    checkDotView(AGEN_DOT_VIEW);
    checkDotView(AGEN_ONE_MINUS_DOT_VIEW);
    checkGrid();
    puts("Queued sky alpha, parallax, dot-view shaders and grid lighting passed");
}
