// SPDX-License-Identifier: GPL-2.0-or-later
#include "../tr_draw.c"
#include <assert.h>

backEndState_t backEnd;
refimport_t ri;
cvar_t *r_reset_tc_array;
static int clockReads;
static int now(void) { ++clockReads; return 1250; }
static void staleLighting(unsigned char *colors) { abort(); }

void R_IssuePendingRenderCommands(void) {}
void RB_TemporalEndScene(void) {}
void R_State(unsigned long bits) {}
void mbViewport(int x, int y, int w, int h) {}
void mbScissor(int x, int y, int w, int h) {}
void mbMatrixMode(int mode) {}
void mbLoadIdentity(void) {}
void mbOrtho(double l, double r, double b, double t, double n, double f) {}
void mbEnable(int cap) {}
void mbDisable(int cap) {}
void mbDisableClientState(int array) {}
void mbFogf(int name, float value) {}

int main(void)
{
    static cStaticModelUnpacked_t model;
    cvar_t reset = {0};
    r_reset_tc_array = &reset;
    ri.Milliseconds = now;
    backEnd.currentStaticModel = &model;
    backEnd.currentSphere = &backEnd.hudSphere;
    backEnd.hudSphere.TessFunction = staleLighting;
    backEnd.spareSphere.TessFunction = staleLighting;
    backEnd.shaderStartTime = 5;
    Set2DWindow(0, 0, 640, 480, 0, 640, 480, 0, 0, 1);
    assert(backEnd.currentEntity == &backEnd.entity2D && !backEnd.currentStaticModel);
    assert(backEnd.currentSphere && !backEnd.currentSphere->TessFunction);
    assert(backEnd.hudSphere.TessFunction == staleLighting);
    assert(backEnd.in2D && backEnd.shaderStartTime == 0 && backEnd.refdef.floatTime == 1.25);
    Set2DInitialShaderTime(1);
    Set2DWindow(0, 0, 320, 240, 0, 320, 240, 0, 0, 1);
    assert(clockReads == 1 && backEnd.shaderStartTime == 1);
    puts("2D lighting state and shader time across window changes passed");
}
