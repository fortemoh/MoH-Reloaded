// SPDX-License-Identifier: GPL-2.0-or-later
// Offline, using the real mouse sampler, preview and command builder.
// clang++ -std=gnu++17 -O1 -Icode -Icode/qcommon -Icode/fgame -Wl,-dead_strip port/tests/cmdmouse.cpp -o /tmp/cmdmouse
#include "../../code/client/cl_input.cpp"
#include <cassert>

refexport_t re;
qboolean com_renderFrame;
static int viewInputs;
clientActive_t cl;
clientStatic_t cls;
clientGameExport_t *cge;
int anykeydown, com_frameTime;
static cvar_t zero, unit, scale;
cvar_t *paused = &zero, *com_protocol = &zero, *cl_debugMove = &zero, *cl_timeNudge = &zero, *cl_freelook = &unit;
cvar_t *cl_mouseAccel = &zero, *cl_mouseAccelStyle = &zero, *cl_mouseAccelOffset = &unit;
cvar_t *cl_showMouseRate = &zero, *cl_sensitivity = &unit, *m_filter = &zero;
cvar_t *m_yaw = &unit, *m_pitch = &unit, *m_side = &scale, *m_forward = &scale;
cvar_t *j_yaw = &zero, *j_pitch = &zero, *j_side = &zero, *j_forward = &zero, *j_up = &zero;
cvar_t *j_yaw_axis = &zero, *j_pitch_axis = &zero, *j_side_axis = &zero, *j_forward_axis = &zero, *j_up_axis = &zero;

UColor::UColor(float, float, float, float) {}
void Com_Printf(const char *, ...) {}
void Com_DPrintf(const char *, ...) { assert(false); }
void SCR_DebugGraph(float) {}
qboolean UI_MenuActive() { return qfalse; }
qboolean UI_ConsoleIsOpen() { return qfalse; }
int Key_GetCatcher() { return 0; }
void CL_LatencyMouseMove() {}
void CL_LatencyMouseEvent() {}
float CL_RenderTimeFraction() { return 0; }
int64_t Sys_Microseconds() { return 1000; }
signed char ClampChar(int n) { return n < -128 ? -128 : n > 127 ? 127 : n; }

static void check(usercmd_t cmd, int side, int forward, bool moved)
{
    assert(cmd.rightmove == side && cmd.forwardmove == forward);
    assert(bool(cmd.buttons & BUTTON_ANY) == moved);
}

static void sample(int x, int y)
{
    cmd_interval = 10;
    CL_MouseEvent(x, y, 0);
    CL_ViewMove();
}

int main()
{
    cl_run = cl_yawspeed = cl_pitchspeed = cl_anglespeedkey = &zero;
    unit.integer = unit.value = 1;
    scale.value = 0.5f;
    in_strafe.active = qtrue;
    cl.cmdNumber = frame_msec = 1;

    sample(7, 5);
    for (int i = 0; i < 2; ++i) {
        usercmd_t preview;
        float phase;
        assert(CL_GetLiveUserCmd(&preview, &phase));
        check(preview, 3, -2, true);
    }
    CL_ResetCmdGrid(); // switch to stock, with a frame too early to make a command
    CL_ResetCmdGrid();
    CL_MouseEvent(1, 1, 0);
    check(CL_CreateCmd(), 4, -3, true); // round the combined samples only once
    check(CL_CreateCmd(), 0, 0, false);
    sample(0, 0); // back to the grid
    check(CL_CreateCmd(), 0, 0, false);

    sample(6, -4);
    CL_ResetCmdGrid();
    check(CL_CreateCmd(), 3, 2, true); // no new sample on the stock frame
    CL_MouseEvent(-4, -8, 0);
    check(CL_CreateCmd(), -2, 4, true); // ordinary stock
    sample(4, 2);
    check(CL_CreateCmd(), 2, -1, true); // ordinary grid

    sample(6, 4);
    CL_ClearButtons(); // unpause
    check(CL_CreateCmd(), 0, 0, false);
    m_filter = &unit;
    CL_ClearButtons();
    sample(8, 4);
    CL_ClearButtons(); // clear the prior sample as well as the pending command
    sample(0, 0);
    check(CL_CreateCmd(), 0, 0, false);
    sample(8, 4);
    check(CL_CreateCmd(), 2, -1, true);
    sample(0, 0);
    check(CL_CreateCmd(), 2, -1, true);
    m_filter = &zero;

    sample(8, 4);
    Com_Memset(&cl, 0, sizeof(cl)); // CL_ClearState on disconnect or a new gamestate
    check(CL_CreateCmd(), 0, 0, false);

    in_strafe.active = qfalse;
    sample(2, 3);
    CL_ResetCmdGrid();
    check(CL_CreateCmd(), 0, 0, true);
    check(CL_CreateCmd(), 0, 0, false);
    assert(cl.viewangles[YAW] == -2 && cl.viewangles[PITCH] == 3);
    // A command-only tick and an idle view must leave the pending frame alone.
    re.ViewInput = [] { ++viewInputs; };
    com_renderFrame = qfalse;
    sample(2, 3);
    com_renderFrame = qtrue;
    sample(0, 0);
    assert(viewInputs == 0);
    sample(1, 0);
    assert(viewInputs == 1);
    re.ViewInput = nullptr;
    sample(0, 1);
    assert(viewInputs == 1);
    puts("mouse command transitions, preview, pause, gamestate and view passed");
}
