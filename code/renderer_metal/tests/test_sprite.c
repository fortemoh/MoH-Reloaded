// SPDX-License-Identifier: GPL-2.0-or-later
#include "../tr_backend.c"
#include <assert.h>

trGlobals_t tr;
glstate_t glState;
refimport_t ri;
cvar_t *r_nobind;
static int binds;
void mbBindTexture(int target, unsigned int name)
{
    assert(target == MB_TEXTURE_2D && name == glState.currenttextures[glState.currenttmu]);
    ++binds;
}

static void checkUploadBinding(void)
{
    static image_t light = {.texnum = 1}, image = {.texnum = 2};
    static cvar_t override = {.integer = 1};
    r_nobind = &override;
    tr.dlightImage = &light;
    R_Bind(&image);
    assert(glState.currenttextures[0] == 1);
    R_BindForUpload(&image);
    assert(glState.currenttextures[0] == 2);
    R_BindForUpload(&image);
    R_Bind(&image);
    assert(glState.currenttextures[0] == 1 && binds == 3);
    override.integer = 0;
    R_Bind(&image);
    assert(glState.currenttextures[0] == 2 && binds == 4);
    puts("Draw overrides and direct texture uploads passed");
}

static shader_t *active;
static int queued, drawn, batches, worldLoads;
static int matrixMode = MB_MODELVIEW;
static qboolean depth, projection, temporal;

static refSprite_t sprites[] = {
    { .shaderNum = 0 },
    { .shaderNum = 0, .shaderTime = 1 }, // ignored by an ordinary shader
    { .shaderNum = 0, .renderfx = RF_DEPTHHACK },
    { .shaderNum = 0 },
    { .shaderNum = 1 },
    { .shaderNum = 0 },
    { .shaderNum = 2, .shaderTime = 1 },
    { .shaderNum = 2, .shaderTime = 1 }, // noMerge still separates equal times
    { .shaderNum = 2, .shaderTime = 2 },
    { .shaderNum = 2, .shaderTime = 2, .renderfx = RF_DEPTHHACK },
};

static void queueSprite(void *surface)
{
    assert(surface == &sprites[queued]);
    assert(active == tr.sortedShaders[sprites[queued].shaderNum]);
    ++queued;
}

void (*rb_surfaceTable[SF_NUM_SURFACE_TYPES])(void *) = { [SF_SPRITE] = queueSprite };

void mbMatrixMode(int mode) { matrixMode = mode; }
void RB_TemporalProjection(qboolean hack) { temporal = hack; }
void mbDepthRange(double near, double far)
{
    assert(near == 0 && (far == DEPTHHACK_FAR || far == 1));
    depth = far == DEPTHHACK_FAR;
}

void mbLoadMatrixf(const float *m)
{
    if (matrixMode == MB_PROJECTION) {
        assert(m == backEnd.viewParms.vmProjectionMatrix || m == backEnd.viewParms.projectionMatrix);
        projection = m == backEnd.viewParms.vmProjectionMatrix;
    } else {
        assert(m[0] == backEnd.viewParms.world.modelMatrix[0]);
        ++worldLoads;
    }
}

void RB_BeginSurface(shader_t *shader)
{
    assert(!active);
    active = shader;
}

void RB_EndSurface(void)
{
    // The renderer consumes shared state at flush, after vertices have been queued.
    assert(active && drawn < queued && rb_spriteBatch && worldLoads == 1 && matrixMode == MB_MODELVIEW);
    for (; drawn < queued; ++drawn) {
        refSprite_t *s = &sprites[drawn];
        assert(active == tr.sortedShaders[s->shaderNum]);
        assert(depth == !!(s->renderfx & RF_DEPTHHACK));
        assert(projection == depth && temporal == depth);
        if (active->flags & SHADER_ENTITY_TIME)
            assert(backEnd.shaderStartTime == s->shaderTime);
    }
    active = NULL;
    ++batches;
}

int main(void)
{
    checkUploadBinding();
    static shader_t merged, ordinary, animated;
    merged.entityMergable = animated.entityMergable = qtrue;
    animated.flags = SHADER_ENTITY_TIME;
    tr.sortedShaders[0] = &merged;
    tr.sortedShaders[1] = &ordinary;
    tr.sortedShaders[2] = &animated;
    backEnd.viewParms.world.modelMatrix[0] = 2;
    backEnd.viewParms.vmProjection = backEnd.temporalScene = qtrue;

    drawSurf_t list[ARRAY_LEN(sprites)];
    for (int i = 0; i < ARRAY_LEN(sprites); ++i) {
        sprites[i].surftype = SF_SPRITE;
        list[i].surface = &sprites[i].surftype;
    }
    RB_RenderSpriteSurfList(list, ARRAY_LEN(list));
    assert(!active && !rb_spriteBatch && drawn == ARRAY_LEN(list));
    assert(batches == ARRAY_LEN(list) - 1 && worldLoads == 1); // only the first pair merges
    assert(!depth && !projection && !temporal && matrixMode == MB_MODELVIEW);
    return 0;
}
