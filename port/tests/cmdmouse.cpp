// SPDX-License-Identifier: GPL-2.0-or-later
// Offline, using the real mouse sampler, command builder and sender, and first snapshot after a video restart.
// clang++ -DAPP_MODULE -std=gnu++17 -O1 -Icode -Icode/qcommon -Icode/fgame -Wl,-dead_strip port/tests/cmdmouse.cpp code/client/cl_cgame.cpp -o /tmp/cmdmouse
#include "../../code/client/cl_input.cpp"
#include <cassert>

refexport_t re;
qboolean com_renderFrame;
static int viewInputs;
clientActive_t cl;
clientStatic_t cls;
clientConnection_t clc;
static int catcher;
static qboolean menu, scoreboard, console, binding;
clientGameExport_t *cge;
int anykeydown, com_frameTime;
static cvar_t zero, unit, scale, rate;
cvar_t *paused = &zero, *com_protocol = &zero, *cl_debugMove = &zero, *cl_timeNudge = &zero, *cl_freelook = &unit;
cvar_t *cl_mouseAccel = &zero, *cl_mouseAccelStyle = &zero, *cl_mouseAccelOffset = &unit;
cvar_t *cl_showMouseRate = &zero, *cl_sensitivity = &unit, *m_filter = &zero;
cvar_t *m_yaw = &unit, *m_pitch = &unit, *m_side = &scale, *m_forward = &scale;
cvar_t *j_yaw = &zero, *j_pitch = &zero, *j_side = &zero, *j_forward = &zero, *j_up = &zero;
cvar_t *j_yaw_axis = &zero, *j_pitch_axis = &zero, *j_side_axis = &zero, *j_forward_axis = &zero, *j_up_axis = &zero;
cvar_t *cl_movefps = &rate, *cl_maxpackets = &rate, *cl_packetdup = &zero, *cl_lanForcePackets = &zero, *cl_nodelta = &zero;
cvar_t *cl_showSend = &zero, *cl_timedemo = &zero, *com_sv_running = &zero, *com_timescale = &unit, *com_fixedtime = &zero;
long long com_frameUs;

UColor::UColor(float, float, float, float) {}
void Com_Printf(const char *, ...) {}
void Com_DPrintf(const char *, ...) { assert(false); }
void SCR_DebugGraph(float) {}
qboolean UI_MenuActive() { return menu; }
qboolean UI_ScoreboardCursor() { return scoreboard; }
qboolean UI_ConsoleIsVisible() { return console; }
qboolean UI_BindActive() { return binding; }
qboolean IN_IsCursorActive() { return qtrue; }
void IN_GetMousePosition(int *, int *) { assert(false); }
cvar_t *com_unfocused = &zero;
qboolean UI_ConsoleIsOpen() { return qfalse; }
int Key_GetCatcher() { return catcher; }
void CL_LatencyMouseMove() {}
void CL_LatencyMouseEvent() {}
cvar_t *cl_activeAction = &zero;
void UI_ServerLoaded() {}
void Cbuf_AddText(const char *) { assert(false); }
void Cvar_Set(const char *, const char *) { assert(false); }
int64_t Sys_Microseconds() { return 1000; }
signed char ClampChar(int n) { return n < -128 ? -128 : n > 127 ? 127 : n; }
static const char *keyArgs[] = {"", "184", "1000"}; // a wheel key, and the time of its event
char *Cmd_Argv(int arg) { return (char *)keyArgs[arg]; }
void Com_Error(int, const char *, ...) { abort(); }
int Com_HashKey(char *, int) { return 0; }
float AngleNormalize180(float) { abort(); }
qboolean Sys_IsLANAddress(netadr_t) { return qfalse; }
void MSG_Init(msg_t *, byte *, size_t) {}
void MSG_Bitstream(msg_t *) {}
void MSG_WriteByte(msg_t *, int) {}
void MSG_WriteLong(msg_t *, int) {}
void MSG_WriteScrambledString(msg_t *, const char *) {}
void MSG_WriteDeltaEyeInfo(msg_t *, usereyes_t *, usereyes_t *) {}
void MSG_WriteDeltaUsercmdKey(msg_t *, int, usercmd_t *, usercmd_t *) {}
void CL_Netchan_Transmit(netchan_t *chan, msg_t *) { chan->outgoingSequence++; }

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

// the view turns a degree a frame, and the clicks come in these: the usercmd's and its packet's yaw
static void checkAim(int primary, int secondary, int yaw)
{
    static int now;
    in_buttons[0] = in_buttons[1] = {};
    cl.cmds[cl.cmdNumber & CMD_MASK].serverTime = now += 1000; // a usercmd was just made
    const int before = cl.cmdNumber;
    for (int frame = 1; cl.cmdNumber == before; ++frame) {
        cls.realtime = com_frameTime = now + frame;
        cl.viewangles[YAW] = frame;
        if (frame == primary) in_buttons[0].wasPressed = qtrue;
        if (frame == secondary) in_buttons[1].wasPressed = qtrue;
        CL_SendCmd();
        CL_ClickEyeInfo();
    }
    assert(cl.cmds[cl.cmdNumber & CMD_MASK].angles[YAW] == ANGLE2SHORT(yaw));
    assert(cl.outPackets[(clc.netchan.outgoingSequence - 1) & PACKET_MASK].p_eyeinfo.angles[1] == yaw);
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

    // A jump on the wheel is pressed and released at one time. The preview shows it, and the commands hold it
    // for a server's frame.
    cl.cmdNumber = 1;
    com_frameTime = 1000;
    IN_UpDown();
    IN_UpUp();
    usercmd_t preview;
    float phase;
    assert(CL_GetLiveUserCmd(&preview, &phase) && preview.upmove == 127);
    for (; com_frameTime < 1100; com_frameTime += 10) {
        assert(CL_CreateCmd().upmove == (com_frameTime < 1050 ? 127 : 0));
    }

    // A video restart can recapture the window before play or the view resumes.
    in_guimouse = qtrue;
    clc.state = CA_PRIMED;
    CL_RestoreGameMouse();
    assert(in_guimouse);
    char empty[] = "";
    cl_activeAction->string = empty;
    CL_FirstSnapshot();
    assert(clc.state == CA_ACTIVE && !in_guimouse);

    in_guimouse = qtrue;
    catcher = KEYCATCH_UI;
    CL_RestoreGameMouse();
    assert(in_guimouse);
    catcher = 0;
    for (qboolean *owner : {&menu, &scoreboard, &console, &binding}) {
        *owner = qtrue;
        CL_RestoreGameMouse();
        assert(in_guimouse);
        *owner = qfalse;
    }

    // Ordinary frames never change ownership. The first delta after activation turns the view.
    CL_UpdateMouse();
    assert(in_guimouse);
    CL_RestoreGameMouse();
    assert(!in_guimouse);
    const float yaw = cl.viewangles[YAW];
    sample(3, 0);
    assert(cl.viewangles[YAW] == yaw - 3);

    // A click aims where the view was in its frame. The primary's wins, in either order.
    static clientGameExport_t game;
    game.CG_WeaponCommandButtonBits = []() -> int { return 0; };
    game.CG_EyeOffset = [](vec3_t *offset) { VectorClear(*offset); };
    game.CG_EyeAngles = [](vec3_t *angles) { VectorCopy(cl.viewangles, *angles); };
    cge = &game;
    cl_movesubgrid = &zero;
    rate.integer = 100; // a usercmd every 10 ms
    checkAim(3, 0, 3);
    checkAim(0, 3, 3);
    checkAim(3, 6, 3);
    checkAim(6, 3, 6);
    checkAim(10, 3, 10);
    puts("mouse commands, wheel jump, click aim, preview, pause, gamestate, view and input ownership passed");
}
