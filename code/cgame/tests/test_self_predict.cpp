/*
===========================================================================
Copyright (C) 2026 the OpenMoHAA team

This file is part of OpenMoHAA source code.

OpenMoHAA source code is free software; you can redistribute it
and/or modify it under the terms of the GNU General Public License as
published by the Free Software Foundation; either version 2 of the License,
or (at your option) any later version.
===========================================================================
*/

// Local player prediction must remember the top speed the server gave for each
// movement mode (including across MoveOnServerClock split commands), check
// standing clearance under low ceilings, fade remaining lateral misses over
// cg_errordecay into the eye offset, stop at walls, and never glide across
// teleports, movers, or non-predicted states. On an entity that stands still
// (the bridge of obj_team4) the view must be the same as on the world.
// A frame without a new snapshot must not replay the commands before it, and
// must show what replaying them would.

#include "../cg_local.h"
#include "../../fgame/bg_speed.h"
#include "../../fgame/g_playermove.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

extern "C" {

static cvar_t g_zeroCvar;
cvar_t       *developer = &g_zeroCvar;

cgs_t              cgs;
cg_t               cg;
clientGameImport_t cgi;
target_game_e      cg_target_game;
int                cg_protocol;
centity_t          cg_entities[MAX_GENTITIES];

cvar_t *cg_errorDecay                 = &g_zeroCvar;
cvar_t *cg_fov                        = &g_zeroCvar;
cvar_t *cg_nopredict                  = &g_zeroCvar;
cvar_t *cg_showmiss                   = &g_zeroCvar;
cvar_t *cg_synchronousClients         = &g_zeroCvar;
cvar_t *cg_traceinfo                  = &g_zeroCvar;
cvar_t *cl_movefps                    = &g_zeroCvar;
cvar_t *pmove_fixed                   = &g_zeroCvar;
cvar_t *pmove_msec                    = &g_zeroCvar;
cvar_t *cg_3rd_person                 = &g_zeroCvar;
cvar_t *cg_acidtrip                   = &g_zeroCvar;
cvar_t *cg_cameradist                 = &g_zeroCvar;
cvar_t *cg_cameraheight               = &g_zeroCvar;
cvar_t *cg_cameraverticaldisplacement = &g_zeroCvar;
cvar_t *cg_hidetempmodels             = &g_zeroCvar;
cvar_t *cg_stats                      = &g_zeroCvar;
cvar_t *cg_viewmodel_movedrop         = &g_zeroCvar;
cvar_t *cg_viewsize                   = &g_zeroCvar;
cvar_t *r_lerpmodels                  = &g_zeroCvar;
cvar_t *vss_draw                      = &g_zeroCvar;

void CG_TransitionPlayerState(playerState_t *, playerState_t *) {}
void CG_CalcViewModelMovement(float, float, vec_t *, vec_t *vMovement) { VectorClear(vMovement); }
void CG_ViewKick_Eyes(vec3_t) {}
void CG_ViewKick_Frame(float kick[2]) { kick[0] = kick[1] = 0; }
void CG_ProcessSnapshots(void) {}
void CG_RP_BeginFrame(void) {}
void CG_RP_ClickAngles(vec3_t) {}
qboolean CG_RP_ServerOrigin(const centity_t *, int, vec3_t) { return qfalse; }
void CG_ScoresDown_f(void) {}
void CG_ScoresUp_f(void) {}
void CG_ProcessPlayerModel(void) {}
void CG_AddPacketEntities(void) {}
void CG_AddMarks(void) {}
void CG_UpdateTestEmitter(void) {}
void CG_AddPendingEffects(void) {}
void CG_AddTempModels(void) {}
void CG_AddVSSSources(void) {}
void CG_AddBulletTracers(void) {}
void CG_AddBulletImpacts(void) {}
void CG_AddBeams(void) {}
void CG_DrawActive(stereoFrame_t) {}

} // extern "C"

static int g_failures;

#define CHECK(cond)                                                         \
    do {                                                                    \
        if (!(cond)) {                                                      \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            g_failures++;                                                   \
        }                                                                   \
    } while (0)

static float g_ceilingZ    = 0.0f; // > 0: solid ceiling at z >= g_ceilingZ for x <= g_ceilingEndX
static float g_ceilingEndX = 1e9f;
static float g_wallY       = 0.0f; // != 0: solid wall at y >= g_wallY
static float g_waterZ      = 0.0f; // > 0: water for z <= g_waterZ
static int   g_floorEnt    = 0; // the floor is this brush entity, 0 = the world
static float g_floorSpeed  = 0.0f;
static float g_floorTurn   = 0.0f;
static float g_stairY      = 0.0f; // the floor ends here with a stair down
static float g_ledgeY      = 0.0f; // and the stair with a ledge

// solid under top, up to an edge on the right
static void LedgeTrace(
    trace_t *r, const vec3_t s, const vec3_t mins, const vec3_t maxs, const vec3_t e, float top, float edge
)
{
    const float d       = 0.125f;
    const float from[2] = {s[2] + mins[2] - top, edge - (s[1] + maxs[1])};
    const float to[2]   = {e[2] + mins[2] - top, edge - (e[1] + maxs[1])};
    float       enter   = -1.0f;
    float       leave   = 1.0f;
    int         side    = 0;
    for (int i = 0; i < 2; i++) {
        if (from[i] > 0.0f && (to[i] >= d || to[i] >= from[i])) {
            return;
        }
        if (from[i] > to[i] && from[i] > 0.0f) {
            const float t = std::max(0.0f, (from[i] - d) / (from[i] - to[i]));
            if (t > enter) {
                enter = t;
                side  = i;
            }
        } else if (to[i] > 0.0f) {
            leave = std::min(leave, (from[i] + d) / (from[i] - to[i]));
        }
    }
    if (enter < 0.0f || enter >= leave || enter >= r->fraction) {
        return;
    }
    r->fraction = enter;
    for (int i = 0; i < 3; i++) {
        r->endpos[i] = s[i] + enter * (e[i] - s[i]);
    }
    VectorSet(r->plane.normal, 0.0f, side ? -1.0f : 0.0f, side ? 0.0f : 1.0f);
    r->entityNum = ENTITYNUM_WORLD;
    r->contents  = CONTENTS_SOLID;
}

static void FloorTrace(trace_t *r, const vec3_t s, const vec3_t mins, const vec3_t e, int entityNum)
{
    const float z0 = s[2] + mins[2];
    const float z1 = e[2] + mins[2];
    const float d  = 0.125f;
    if (z1 < z0 && z1 < d) {
        const float t = std::max(0.0f, (z0 - d) / (z0 - z1));
        if (t <= 1.0f && t < r->fraction) {
            r->fraction = t;
            for (int i = 0; i < 3; i++) {
                r->endpos[i] = s[i] + t * (e[i] - s[i]);
            }
            r->plane.normal[2] = 1.0f;
            r->plane.type      = PLANE_Z;
            r->entityNum       = entityNum;
            r->contents        = CONTENTS_SOLID;
        }
    }
}

static void BoxTrace(
    trace_t     *r,
    const vec3_t s,
    const vec3_t mi,
    const vec3_t ma,
    const vec3_t e,
    int,
    int
)
{
    const vec3_t zero = {0, 0, 0};
    const float *mins = mi ? mi : zero;
    const float *maxs = ma ? ma : zero;

    memset(r, 0, sizeof(*r));
    r->fraction  = 1.0f;
    r->entityNum = ENTITYNUM_NONE;
    VectorCopy(e, r->endpos);

    if (g_ceilingZ > 0.0f && s[0] <= g_ceilingEndX && s[2] + maxs[2] > g_ceilingZ) {
        r->startsolid = qtrue;
        r->allsolid   = qtrue;
        r->fraction   = 0.0f;
        r->entityNum  = ENTITYNUM_WORLD;
        r->contents   = CONTENTS_SOLID;
        return;
    }

    if (g_wallY != 0.0f) {
        const float y0 = s[1] + maxs[1];
        const float y1 = e[1] + maxs[1];
        if (y0 > g_wallY) {
            r->startsolid = qtrue;
            r->fraction   = 0.0f;
            r->entityNum  = ENTITYNUM_WORLD;
            r->contents   = CONTENTS_SOLID;
            return;
        }
        if (y1 > g_wallY && y1 > y0) {
            const float t = (g_wallY - y0) / (y1 - y0);
            if (t >= 0.0f && t < r->fraction) {
                r->fraction = t;
                for (int i = 0; i < 3; i++) {
                    r->endpos[i] = s[i] + t * (e[i] - s[i]);
                }
                r->plane.normal[1] = -1.0f;
                r->entityNum       = ENTITYNUM_WORLD;
                r->contents        = CONTENTS_SOLID;
            }
        }
    }

    if (g_stairY != 0.0f) {
        LedgeTrace(r, s, mins, maxs, e, 0.0f, g_stairY);
        LedgeTrace(r, s, mins, maxs, e, -16.0f, g_ledgeY);
    } else if (!g_floorEnt) {
        FloorTrace(r, s, mins, e, ENTITYNUM_WORLD);
    }
}

static void ServerPmoveTrace(
    trace_t     *r,
    const vec3_t s,
    const vec3_t mi,
    const vec3_t ma,
    const vec3_t e,
    int,
    int,
    int,
    qboolean
)
{
    BoxTrace(r, s, mi, ma, e, 0, 0);
    if (g_floorEnt) {
        FloorTrace(r, s, mi, e, g_floorEnt);
    }
}

static int PointContentsStub(const vec3_t p, int)
{
    return (g_waterZ > 0.0f && p[2] <= g_waterZ) ? CONTENTS_WATER : 0;
}

static void RunServerPmove(playerState_t &ps, const usercmd_t &c)
{
    pmove_t p;
    memset(&p, 0, sizeof(p));
    p.ps               = &ps;
    p.cmd              = c;
    p.trace            = ServerPmoveTrace;
    p.pointcontents    = PointContentsStub;
    p.tracemask        = MASK_PLAYERSOLID;
    p.pmove_msec       = 8;
    p.protocol         = cg_protocol;
    p.leanMax          = 40.0f;
    p.leanAdd          = 10.0f;
    p.leanRecoverSpeed = 15.0f;
    p.leanSpeed        = 4.0f;
    p.alwaysAllowLean  = qtrue;
    Pmove(&p);
}

struct Input {
    float f      = 0.0f;
    float r      = 0.0f;
    bool  run    = true;
    bool  crouch = false;
    bool  jump   = false;
    int   gun    = 0;
};

struct Snap {
    int           at;
    int           svTime;
    playerState_t ps;
};

struct ShotBody {
    int   cmdTime;
    float y;
};

struct World {
    std::vector<usercmd_t> cmds;
    std::vector<Snap>      snaps;
    std::vector<ShotBody>  shots;
    int                    cmdStep    = 10;
    int                    movefpsVal = 100;
};

static cvar_t g_movefpsCvar, g_msecCvar, g_decayCvar, g_traceCvar;
static const World *g_world;
static int          g_cmdNow;
static int          g_cmdReads;

static void QuietPrintf(const char *, ...) {}

static void SetupCgameHooks(int movefpsVal, float decayMs, int protocol = 8)
{
    static bool initialized = false;
    g_movefpsCvar.integer   = movefpsVal;
    g_movefpsCvar.value     = (float)movefpsVal;
    g_msecCvar.integer      = 8;
    g_msecCvar.value        = 8.0f;
    g_decayCvar.integer     = (int)decayMs;
    g_decayCvar.value       = decayMs;
    cg_protocol             = protocol;
    cgs.serverFrameMsec     = 50;
    cgs.gametype            = GT_TEAM;

    if (initialized) {
        return;
    }
    initialized     = true;
    cl_movefps      = &g_movefpsCvar;
    pmove_msec      = &g_msecCvar;
    cg_errorDecay   = &g_decayCvar;
    cg_traceinfo    = &g_traceCvar;
    cgi.Printf      = QuietPrintf;
    cgi.DPrintf     = QuietPrintf;
    cgi.GetCurrentCmdNumber = []() -> int { return g_cmdNow; };
    cgi.GetUserCmd          = [](int n, usercmd_t *c) -> qboolean {
        g_cmdReads++;
        if (n < 0 || !g_world || g_world->cmds.empty()) {
            memset(c, 0, sizeof(*c));
            return qfalse;
        }
        *c = g_world->cmds[std::min((int)g_world->cmds.size() - 1, n)];
        return qtrue;
    };
    cgi.GetLiveUserCmd = [](usercmd_t *c) {
        *c = g_world->cmds[std::min((int)g_world->cmds.size() - 1, g_cmdNow + 1)];
    };
    cgi.GetViewUserCmd = [](usercmd_t *c) {
        *c = g_world->cmds[g_cmdNow];
    };
    cgi.GetRenderTimeFraction = []() -> float { return 0.0f; };
    cgi.GetUserCmdLead        = []() -> int { return 0; };
    cgi.CM_BoxTrace           = [](
        trace_t     *r,
        const vec3_t a,
        const vec3_t b,
        const vec3_t mi,
        const vec3_t ma,
        clipHandle_t,
        int          mask,
        int          cyl
    ) { BoxTrace(r, a, mi, ma, b, mask, cyl); };
    cgi.CM_PointContents  = [](const vec3_t p, clipHandle_t) -> int { return PointContentsStub(p, 0); };
    cgi.R_Model_GetHandle = [](qhandle_t) -> dtiki_t * { return nullptr; };
    cgi.Tag_NumForName    = [](dtiki_t *, const char *) -> int { return -1; };
    cgi.CM_InlineModel    = [](int index) -> clipHandle_t { return index; };
    cgi.CM_TransformedPointContents = [](const vec3_t, clipHandle_t, const vec3_t, const vec3_t) -> int { return 0; };
    cgi.CM_TransformedBoxTrace      = [](
        trace_t     *r,
        const vec3_t a,
        const vec3_t b,
        const vec3_t mi,
        const vec3_t,
        clipHandle_t,
        int,
        const vec3_t,
        const vec3_t,
        int
    ) {
        memset(r, 0, sizeof(*r));
        r->fraction = 1.0f;
        VectorCopy(b, r->endpos);
        FloorTrace(r, a, mi, b, g_floorEnt);
    };
}

static bool ServerCanStand(const playerState_t &sv)
{
    const vec3_t mins = {(float)MINS_X, (float)MINS_Y, (float)MINS_Z};
    const vec3_t maxs = {(float)MAXS_X, (float)MAXS_Y, (float)MAXS_Z};
    trace_t      tr;
    BoxTrace(&tr, sv.origin, mins, maxs, sv.origin, MASK_PLAYERSOLID, qtrue);
    return !tr.startsolid && !tr.allsolid;
}

// a connection that swings: some commands come 30 ms sooner than usual. The server tells the newest
// one then, except when a jump or a crouch begins (Player::EndFrame)
static bool g_uneven = false;
static int  g_gapAt  = 0; // the commands of 200 ms from then on all come at the end of them

static World Simulate(
    Input (*inFn)(int t, int t0),
    int  t0,
    int  ping,
    int  phase,
    bool card15,
    int  cmdStep,
    int  movefpsVal,
    bool subgridWarmup,
    bool shSprint
)
{
    static const float gunSpeed[] = {0.96f, 0.80f};
    World              w;
    w.cmdStep    = cmdStep;
    w.movefpsVal = movefpsVal;

    playerState_t sv;
    memset(&sv, 0, sizeof(sv));
    sv.gravity              = 800;
    sv.viewheight           = DEFAULT_VIEWHEIGHT;
    sv.origin[2]            = 0.125f;
    sv.groundEntityNum      = g_floorEnt ? g_floorEnt : ENTITYNUM_WORLD;
    sv.speed                = 262;
    sv.commandTime          = 1;
    sv.stats[STAT_HEALTH]   = 100;
    sv.walking              = qtrue;

    playerMoveClock_t mc;
    PlayerMove_Reset(&mc, 1, qtrue);

    size_t    next            = 0;
    bool      duck            = false;
    bool      prevThinkCrouch = false;
    bool      prevThinkJump   = false;
    bool      jumpQueued      = false;
    bool      jumpHeld        = false;
    int       jumpStart       = 0;
    bool      jumpFall        = false; // falls ducked, lands standing (FALL_DUCKED_WANT_STAND)
    float     fallSpeed       = 0.0f;
    int       landTime        = -1000; // LAND_IMPACT plays, without +JUMP
    int       sprintStart     = 0;
    int       nextCmdAt       = cmdStep;
    usercmd_t lastUcmd        = {};

    auto calcSpeed = [&](playerState_t &ps, const usercmd_t &c, int svTime) -> int {
        const int gun       = inFn(c.serverTime, t0).gun;
        ps.activeItems[1] = gun;
        if (ps.groundEntityNum == ENTITYNUM_NONE) {
            return BG_SpeedTimes(200, 1.1f);
        }
        const bool sprinting = shSprint && (c.buttons & BUTTON_RUN) && sprintStart && (svTime - sprintStart) > 5000;
        int        sp        = (c.buttons & BUTTON_RUN) ? (sprinting ? 300 : 250) : 150;
        if (duck || jumpStart) {
            sp = BG_SpeedTimes(sp, 0.6f);
        }
        sp = BG_SpeedTimes(sp, gunSpeed[gun]);
        return BG_SpeedTimes(sp, 1.1f);
    };

    for (int t = 1; t < t0 + 750; t++) {
        const Input in = inFn(t, t0);
        if (t == nextCmdAt) {
            usercmd_t c;
            memset(&c, 0, sizeof(c));
            c.serverTime  = t;
            c.forwardmove = (signed char)(in.f * 127.0f);
            c.rightmove   = (signed char)(in.r * 127.0f);
            if (in.run) {
                c.buttons |= BUTTON_RUN;
            }
            c.upmove = in.crouch ? -127 : (in.jump ? 127 : 0);
            w.cmds.push_back(c);
            if (subgridWarmup && cmdStep == 10 && t < 1400) {
                usercmd_t half  = c;
                half.serverTime = t + 5;
                w.cmds.push_back(half);
            }
            nextCmdAt += cmdStep;
        }

        for (; next < w.cmds.size(); next++) {
            const usercmd_t &c = w.cmds[next];
            const int late = g_gapAt && c.serverTime >= g_gapAt ? Q_max(0, g_gapAt + 200 - c.serverTime) : 0;
            if (c.serverTime + ping / 2 + late - (g_uneven && c.serverTime / 70 % 3 == 0 ? 30 : 0) > t) {
                break;
            }
            if (c.upmove < 0) {
                jumpQueued = false;
            } else if (c.upmove > 0 && !jumpHeld) {
                jumpQueued = true;
            }
            jumpHeld = c.upmove > 0;
            lastUcmd = c;
            if (shSprint) {
                if ((c.buttons & BUTTON_RUN) && c.forwardmove && !c.rightmove && !c.upmove) {
                    if (!sprintStart) {
                        sprintStart = t;
                    }
                } else {
                    sprintStart = 0;
                }
            }
            if (card15) {
                if (PlayerMove_AcceptCmd(&mc, c.serverTime)) {
                    PlayerMove_PushCmd(&mc, &c);
                }
            } else {
                sv.speed    = calcSpeed(sv, c, t);
                sv.pm_flags = (sv.pm_flags & ~(PMF_DUCKED | PMF_VIEW_JUMP_START))
                            | (duck ? PMF_DUCKED : 0)
                            | (jumpStart ? PMF_VIEW_JUMP_START : 0);
                RunServerPmove(sv, c);
                w.shots.push_back({sv.commandTime, sv.origin[1]});
            }
        }

        if ((t + phase) % 50 == 0) {
            playerState_t newest = sv;
            if (sv.groundEntityNum == g_floorEnt) {
                // a mover takes whoever stands on it along (G_Push)
                const float turn = DEG2RAD(g_floorTurn * 0.05f);
                const float x    = sv.origin[0];
                const float y    = sv.origin[1];
                sv.origin[0]     = x * cosf(turn) - y * sinf(turn);
                sv.origin[1]     = x * sinf(turn) + y * cosf(turn) + g_floorSpeed * 0.05f;
            }
            if (card15) {
                const qboolean still = (sv.velocity[0] == 0.0f && sv.velocity[1] == 0.0f
                                        && !mc.lastCmd.forwardmove && !mc.lastCmd.rightmove && !mc.lastCmd.upmove)
                                         ? qtrue
                                         : qfalse;
                PlayerMove_UpdateDelay(&mc, t, still);
                if (mc.hasDelay) {
                    usercmd_t steps[PLAYERMOVE_MAX_STEPS];
                    int       st = 0, clk = 0;
                    qboolean  rel = qfalse;
                    const int n   = PlayerMove_BuildTickSteps(&mc, t, 50, steps, &st, &clk, &rel);
                    sv.commandTime = st;
                    for (int k = 0; k < n; k++) {
                        sv.speed    = calcSpeed(sv, steps[k], t);
                        sv.pm_flags = (sv.pm_flags & ~(PMF_DUCKED | PMF_VIEW_JUMP_START))
                                    | (duck ? PMF_DUCKED : 0)
                                    | (jumpStart ? PMF_VIEW_JUMP_START : 0);
                        RunServerPmove(sv, steps[k]);
                    }
                    sv.commandTime = clk;

                    playerState_t eyePs = sv;
                    usercmd_t     preview[PLAYERMOVE_CMD_CAP];
                    const int     pn = n > 0 ? PlayerMove_BuildPreviewSteps(&mc, clk, 50, preview) : 0;
                    for (int k = 0; k < pn; k++) {
                        eyePs.speed = calcSpeed(eyePs, preview[k], t);
                        RunServerPmove(eyePs, preview[k]);
                    }
                    w.shots.push_back({pn > 0 ? preview[pn - 1].serverTime : clk, eyePs.origin[1]});
                    newest = eyePs;
                }
            }

            const float  velocityZ  = sv.velocity[2];
            const int    viewheight = sv.viewheight;
            // Player::Think (EvaluateState on global/mike_legs.st) runs after MoveOnServerClock,
            // followed by SetupView -> SetPlayerView updating ps.viewheight before the next ClientMove
            const bool   condCrouch = lastUcmd.upmove < 0;
            const bool   plusCrouch = condCrouch && !prevThinkCrouch;
            const bool   condJump   = jumpQueued || lastUcmd.upmove > 0;
            const bool   plusJump   = condJump && !prevThinkJump;
            const vec3_t duckEye    = {sv.origin[0], sv.origin[1], sv.origin[2] + (float)CROUCH_VIEWHEIGHT};
            const bool   eyeInWater = (PointContentsStub(duckEye, 0) & MASK_WATER) != 0;
            prevThinkCrouch         = condCrouch;
            prevThinkJump           = condJump;

            if (jumpStart && ++jumpStart > 5) {
                jumpStart = 0;
                jumpFall  = true;
            }
            if (sv.groundEntityNum == ENTITYNUM_NONE) {
                fallSpeed = sv.velocity[2];
            } else {
                if (fallSpeed <= -180.0f) {
                    landTime = t;
                }
                fallSpeed = 0.0f;
                jumpFall  = false;
            }
            if (!duck) {
                if (plusCrouch && sv.groundEntityNum != ENTITYNUM_NONE && !eyeInWater) {
                    duck = true;
                } else if (plusJump && !jumpStart && sv.groundEntityNum != ENTITYNUM_NONE && !eyeInWater
                           && t >= landTime + 533) {
                    jumpStart = 1;
                }
            } else if ((plusCrouch || condJump || eyeInWater) && ServerCanStand(sv)) {
                duck = false;
            }
            jumpQueued = false;

            if (jumpStart == 2) {
                sv.velocity[2] += sqrtf(2.0f * 800.0f * 56.0f);
                sv.walking = qfalse;
            }
            sv.viewheight = duck || jumpFall ? CROUCH_VIEWHEIGHT
                                 : (jumpStart && cg_protocol < PROTOCOL_MOHTA_MIN ? JUMP_START_VIEWHEIGHT
                                                                                  : DEFAULT_VIEWHEIGHT);

            Snap sn = {t + ping - ping / 2, t, sv};
            if (g_uneven && sv.velocity[2] == velocityZ && sv.viewheight == viewheight) {
                PlayerMove_Report(&sn.ps, &newest);
            }
            VectorClear(sn.ps.falldir); // not in a snapshot
            for (int i = 0; i < 3; i++) {
                sn.ps.origin[i]   = truncf(sn.ps.origin[i] * 16.0f) / 16.0f;
                sn.ps.velocity[i] = truncf(sn.ps.velocity[i] * 8.0f) / 8.0f;
            }
            w.snaps.push_back(sn);
        }
    }
    return w;
}

struct Metrics {
    double              beside;
    double              jerk;
    double              gunDrift;
    double              fade; // the most of a correction in the view
    double              rise; // the first frame off the ground after t0, ms
    double              cached; // the share of frames that didn't replay every command
    std::vector<double> eyes;
};

static void SetFloor(entityState_t &es, int svTime)
{
    es.number      = g_floorEnt;
    es.modelindex  = 1;
    es.solid       = SOLID_BMODEL;
    es.origin[1]   = g_floorSpeed * svTime / 1000.0f;
    es.angles[YAW] = g_floorTurn * svTime / 1000.0f;
}

// interpolating: with the newest snapshot as cg.nextSnap, as in a game
static Metrics Measure(const World &w, int t0, float decayMs = 100.0f, int protocol = 8, bool interpolating = false)
{
    SetupCgameHooks(w.movefpsVal, decayMs, protocol);
    g_world = &w;
    memset(&cg, 0, sizeof(cg));
    cgs.evenMoves = (qboolean)g_uneven;

    static snapshot_t snap, next;
    snap    = {};
    next    = {};
    snap.ps = w.snaps[0].ps;
    cg.snap = &snap;

    centity_t          &floor = cg_entities[g_floorEnt];
    size_t              have = 0, shIdx = 0;
    const int           step = 4;
    std::vector<double> eyes;
    std::vector<int>    times;
    double              maxBeside = 0.0, maxGunDrift = 0.0, maxFade = 0.0, rise = -1.0;
    int                 cached = 0;

    for (int t = 250; t < t0 + 700; t += step) {
        while (have < w.snaps.size() && w.snaps[have].at <= t) {
            snap.ps         = w.snaps[have].ps;
            snap.serverTime = w.snaps[have].svTime;
            have++;
        }
        if (interpolating) {
            next.ps         = w.snaps[have - 1].ps;
            next.serverTime = w.snaps[have - 1].svTime;
            snap.ps         = w.snaps[have - 2].ps;
            snap.serverTime = w.snaps[have - 2].svTime;
            cg.nextSnap     = &next;

            cg.frameInterpolation = std::min(1.0f, (t - w.snaps[have - 1].at) / 50.0f);
        }
        if (g_floorEnt) {
            snapshot_t &newest = interpolating ? next : snap;
            SetFloor(floor.currentState, snap.serverTime);
            SetFloor(floor.nextState, newest.serverTime);
            floor.interpolate  = (qboolean)interpolating;
            newest.numEntities = 1;
            newest.entities[0] = floor.nextState;
            CG_BuildSolidList();
        }
        g_cmdNow = 0;
        while (g_cmdNow + 1 < (int)w.cmds.size() && w.cmds[g_cmdNow + 1].serverTime <= t) {
            g_cmdNow++;
        }
        cg.time      = t;
        cg.frametime = step;
        g_cmdReads   = 0;
        CG_PredictPlayerState();
        cached += g_cmdReads < CMD_BACKUP;

        const playerState_t &p = cg.predicted_player_state;
        VectorCopy(p.origin, cg.refdef.vieworg);
        VectorClear(cg.refdefViewAngles);

        refEntity_t gun;
        memset(&gun, 0, sizeof(gun));
        AxisClear(gun.axis);
        VectorCopy(p.origin, gun.origin);
        CG_OffsetFirstPersonView(&gun, qfalse);

        vec3_t ofs;
        CG_EyeOffset(&ofs);

        // the frame's entities are placed after the prediction (CG_AddPacketEntities)
        for (int i = 0; i < 3; i++) {
            const float *from = floor.currentState.origin, *to = floor.nextState.origin;
            floor.netLerpOrigin[i] = from[i] + cg.frameInterpolation * (to[i] - from[i]);
            floor.lerpAngles[i] =
                LerpAngle(floor.currentState.angles[i], floor.nextState.angles[i], cg.frameInterpolation);
        }

        if (t >= t0 && t <= t0 + 680) {
            if (rise < 0.0 && p.groundEntityNum == ENTITYNUM_NONE) {
                rise = t - t0;
            }
            vec3_t fade = {0, 0, 0};
            CG_AddPredictedError(fade);
            maxFade     = std::max(maxFade, (double)VectorLength(fade));
            maxGunDrift = std::max(maxGunDrift, (double)fabs(gun.origin[1] - cg.refdef.vieworg[1]));
            const int cmdTime = w.cmds[g_cmdNow].serverTime;
            while (shIdx < w.shots.size() && w.shots[shIdx].cmdTime < cmdTime) {
                shIdx++;
            }
            if (shIdx < w.shots.size() && w.shots[shIdx].cmdTime == cmdTime && abs(t - cmdTime) < step) {
                const double shotStart = w.shots[shIdx].y + ofs[1];
                maxBeside              = std::max(maxBeside, fabs(shotStart - cg.refdef.vieworg[1]));
            }
        }
        eyes.push_back(cg.refdef.vieworg[1]);
        times.push_back(t - t0);
    }

    double maxJerk = 0.0;
    for (size_t i = 2; i < eyes.size(); i++) {
        if (times[i] < 0 || times[i] > 680) {
            continue;
        }
        maxJerk = std::max(maxJerk, fabs(eyes[i] - 2.0 * eyes[i - 1] + eyes[i - 2]));
    }
    return {maxBeside, maxJerk, maxGunDrift, maxFade, rise, (double)cached / eyes.size(), eyes};
}

// cg_traceinfo turns the cache off
static Metrics MeasureReplayed(const World &w, int t0)
{
    g_traceCvar.integer    = 1;
    const Metrics replayed = Measure(w, t0);
    g_traceCvar.integer    = 0;
    CHECK(replayed.cached == 0.0);
    return replayed;
}

static Input ActWalk(int t, int t0)
{
    Input i;
    i.r   = 1.0f;
    i.run = !(t >= t0 || (t >= t0 - 1200 && t < t0 - 600));
    return i;
}

// neither walks nor crouches before t0
static Input ActFirstWalk(int t, int t0)
{
    Input i;
    i.r   = 1.0f;
    i.run = t < t0;
    return i;
}

static Input ActFirstCrouch(int t, int t0)
{
    Input i;
    i.r      = 1.0f;
    i.crouch = t >= t0 && t < t0 + 80;
    return i;
}

// runs for the first time: nothing tells the top speed yet
static Input ActFirstRun(int t, int t0)
{
    Input i;
    i.r   = 1.0f;
    i.run = t >= t0;
    return i;
}

// stops on the ledge, and walks back from it
static Input ActLedge(int t, int t0)
{
    Input i;
    i.r = t < t0 - 300 ? 1.0f : (t < t0 + 150 ? 0.0f : -1.0f);
    return i;
}

// MoHAA toggle-crouch: 80 ms tap at t0 - 1200 crouches (and stays crouched when released),
// 80 ms tap at t0 - 600 stands back up, and 80 ms tap at t0 crouches again at learned speed.
static Input ActCrouchToggle(int t, int t0)
{
    Input i;
    i.r      = 1.0f;
    i.crouch = (t >= t0 - 1200 && t < t0 - 1120) || (t >= t0 - 600 && t < t0 - 520) || (t >= t0 && t < t0 + 80);
    return i;
}

// Toggle crouch on, release Ctrl, then stand up at t0 via second Ctrl tap or via Space (JUMP).
static Input ActStandByCrouchTap(int t, int t0)
{
    Input i;
    i.r      = 1.0f;
    i.crouch = (t >= t0 - 1000 && t < t0 - 920) || (t >= t0 && t < t0 + 80);
    return i;
}

static Input ActStandByJump(int t, int t0)
{
    Input i;
    i.r      = 1.0f;
    i.crouch = (t >= t0 - 1000 && t < t0 - 920);
    i.jump   = (t >= t0 && t < t0 + 80);
    return i;
}

static Input ActJumpThenWalk(int t, int t0)
{
    Input i;
    i.r    = 1.0f;
    i.jump = (t >= t0 - 1300 && t < t0 - 1240);
    i.run  = !(t >= t0 || (t >= t0 - 2300 && t < t0 - 1800));
    return i;
}

static Input ActJump(int t, int t0)
{
    Input i;
    i.r    = 1.0f;
    i.jump = (t >= t0 && t < t0 + 60);
    return i;
}

// crouches once, jumps once, and again: long after the landing, or right at it
static Input ActJumpAgain(int t, int t0)
{
    Input i;
    i.r      = 1.0f;
    i.crouch = (t >= t0 - 3400 && t < t0 - 3320) || (t >= t0 - 3000 && t < t0 - 2920);
    i.jump   = (t >= t0 - 2200 && t < t0 - 2120) || (t >= t0 && t < t0 + 80);
    return i;
}

static Input ActJumpAtLanding(int t, int t0)
{
    Input i = ActJumpAgain(t, t0 + 1200);
    i.jump  = i.jump || (t >= t0 && t < t0 + 80);
    return i;
}

// Under a low ceiling (z = 62 < MAXS_Z = 94), attempt to uncrouch at t0 with both Ctrl and Space.
static Input ActLowCeilingUncrouch(int t, int t0)
{
    Input i;
    i.r      = 1.0f;
    i.crouch = (t >= 300 && t < 380) || (t >= t0 && t < t0 + 80);
    i.jump   = (t >= t0 + 250 && t < t0 + 330);
    return i;
}

// Spearhead / Breakthrough: sprint > 5 s at 1.2x run speed, then immediately strafe-peek at t0.
static Input ActShSprintPeek(int t, int t0)
{
    Input i;
    i.run = true;
    if (t >= 200 && t < 700) {
        i.r = 1.0f; // learn normal run speed (262)
    } else if (t >= 700 && t < t0) {
        i.f = 1.0f; // sprint (> 5000 ms -> 313)
    } else {
        i.r = 1.0f; // strafe corner peek: drops immediately to 262
    }
    return i;
}

static Input ActShSprintCycle(int t, int t0)
{
    Input i;
    if (t >= 200 && t < 800) {
        i.r   = 1.0f;
        i.run = false; // learn walk
    } else if (t >= 800 && t < 6400) {
        i.f   = 1.0f;
        i.run = true; // sprint (> 5000 ms)
    } else if (t >= 6400 && t < t0) {
        i.r   = 1.0f;
        i.run = true; // normal strafe-run
    } else {
        i.r   = 1.0f;
        i.run = false; // walk again: must still remember walk speed!
    }
    return i;
}

// A brief walk ends on the server tick, between two acknowledged runs.
static void CheckPreviewSpeed()
{
    auto briefWalk = [](int t, int t0) {
        Input in;
        in.f = 1;
        in.run = t <= t0 - 50 || t > t0;
        return in;
    };
    g_uneven = true;
    const World w = Simulate(briefWalk, 2100, 200, 0, true, 10, 0, false, false);
    g_uneven = false;
    SetupCgameHooks(0, 100.0f);
    g_world = &w;
    memset(&cg, 0, sizeof(cg));
    static snapshot_t snap;
    cg.snap = &snap;
    cgs.evenMoves = qtrue;
    for (const Snap &s : w.snaps) {
        if (s.svTime < 2000 || s.svTime > 2200) {
            continue;
        }
        snap.ps = s.ps;
        snap.serverTime = cg.time = s.svTime;
        g_cmdNow = cg.time / 10 - 1;
        CG_PredictPlayerState();
    }
    CHECK(snap.ps.commandTime == 2130 && snap.ps.speed == 262);
    CHECK(cg.topSpeed.ground[1][0][1][0] == 262);
    cgs.evenMoves = qfalse;
}

static void CheckMoveDelayReset()
{
    // While moving, a 20 ms change would keep the previous delay indefinitely.
    const World w = Simulate(ActWalk, 5000, 60, 0, false, 10, 100, false, false);
    SetupCgameHooks(0, 100.0f);
    g_world = &w;
    memset(&cg, 0, sizeof(cg));
    static snapshot_t snap;
    snap.ps = w.snaps[0].ps;
    snap.ps.velocity[0] = 262;
    cg.snap = &snap;
    for (int t = 1000; t <= 5050; t += 50) {
        CG_SetEvenMoves(t != 2000 ? qtrue : qfalse);
        if (t == 2000) {
            CHECK(!cg.moveClock.hasDelay && !cg.moveClock.delayCount);
            continue; // no predicted frame between the two changes
        }
        snap.serverTime = cg.time = t;
        snap.ps.commandTime = t - (t < 2000 ? 120 : 100);
        g_cmdNow = t / 10 - 1;
        CG_PredictPlayerState();
        if (t == 1950) {
            CHECK(cg.moveClock.heldDelay == 120);
        } else if (t == 2050 || t == 5050) {
            CHECK(cg.moveClock.hasDelay && cg.physicsTime - cg.moveClock.heldDelay == snap.ps.commandTime);
        }
    }
    cgs.evenMoves = qfalse;
}

int main()
{
    CheckMoveDelayReset();
    CheckPreviewSpeed();
    g_ceilingZ = 0.0f;
    g_wallY    = 0.0f;
    g_waterZ   = 0.0f;

    // snapshots come every 50 ms, frames every 4
    for (int ping : {0, 60, 120}) {
        const World   w    = Simulate(ActWalk, 3600, ping, 15, false, 10, 100, false, false);
        const Metrics flat = Measure(w, 3600);
        CHECK(flat.cached > 0.9 && flat.eyes == MeasureReplayed(w, 3600).eyes);
    }

    // 1. Pre-Card-15 and Card-15 speed learning across cl_movefps 100, subgrid +5ms, cl_movefps 125, and cl_movefps 0
    {
        const Metrics pre100 = Measure(Simulate(ActWalk, 3600, 60, 15, false, 10, 100, false, false), 3600);
        CHECK(pre100.beside < 0.35 && pre100.jerk < 0.25 && pre100.gunDrift < 0.01);

        const Metrics c15_100 = Measure(Simulate(ActWalk, 3600, 60, 15, true, 10, 100, false, false), 3600);
        CHECK(c15_100.beside < 0.35 && c15_100.jerk < 0.25 && c15_100.gunDrift < 0.01);

        // Subgrid +5 ms heldDelay lock on Card-15 server (phase picked so +5 cmd is newest at tick)
        const int     subPhase = (50 - ((5 + 30) % 50)) % 50;
        const Metrics c15_sub  = Measure(Simulate(ActWalk, 3600, 60, subPhase, true, 10, 100, true, false), 3600);
        CHECK(c15_sub.beside < 0.35 && c15_sub.jerk < 0.25);

        // cl_movefps 125 (8 ms commands split across 50 ms server ticks)
        const Metrics c15_125 = Measure(Simulate(ActWalk, 3600, 60, 17, true, 8, 125, false, false), 3600);
        CHECK(c15_125.beside < 0.35 && c15_125.jerk < 0.25);

        // cl_movefps 0 at 250 fps (4 ms commands split across 50 ms server ticks)
        const Metrics c15_raw = Measure(Simulate(ActWalk, 3600, 60, 11, true, 4, 0, false, false), 3600);
        CHECK(c15_raw.beside < 0.35 && c15_raw.jerk < 0.25);
    }

    // 2. Toggle-crouch, stand-up (+CROUCH and JUMP across tick phases), jump windup, and jump lateral fade
    {
        for (int phase : {0, 15, 32, 45}) {
            const Metrics fw = Measure(Simulate(ActFirstWalk, 2400, 150, phase, true, 10, 100, false, false), 2400);
            CHECK(fw.beside < 0.35 && fw.jerk < 0.25);

            const Metrics fc = Measure(Simulate(ActFirstCrouch, 2400, 150, phase, true, 10, 100, false, false), 2400);
            CHECK(fc.beside < 3.5 && fc.jerk < 0.35);

            const Metrics cr = Measure(Simulate(ActCrouchToggle, 3600, 60, phase, true, 10, 100, false, false), 3600);
            CHECK(cr.beside < 3.5 && cr.jerk < 0.35 && cr.gunDrift < 0.01);

            const Metrics sc =
                Measure(Simulate(ActStandByCrouchTap, 3200, 60, phase, true, 10, 100, false, false), 3200);
            CHECK(sc.beside < 3.5 && sc.jerk < 0.35 && sc.gunDrift < 0.01);

            const Metrics sj = Measure(Simulate(ActStandByJump, 3200, 60, phase, true, 10, 100, false, false), 3200);
            CHECK(sj.beside < 3.5 && sj.jerk < 0.35 && sj.gunDrift < 0.01);
        }

        const Metrics jw = Measure(Simulate(ActJumpThenWalk, 3800, 60, 15, true, 10, 100, false, false), 3800);
        CHECK(jw.beside < 0.35 && jw.jerk < 0.25);

        // Unpredicted 1-tick crouch speed before jump glides smoothly (< 1.2 u/frame jerk instead of ~7 u snap)
        const Metrics jp = Measure(Simulate(ActJump, 2400, 60, 15, true, 10, 100, false, false), 2400);
        CHECK(jp.jerk < 1.25 && jp.gunDrift < 0.01);

        g_uneven = true;
        for (int phase : {0, 15, 39, 45}) {
            const Metrics ju = Measure(Simulate(ActJumpAgain, 4200, 150, phase, true, 10, 100, false, false), 4200);
            CHECK(ju.fade < 0.2);
            // nor is our jump half a second after a gap
            g_gapAt = 3500;
            const Metrics jg = Measure(Simulate(ActJumpAgain, 4200, 150, phase, true, 10, 100, false, false), 4200);
            g_gapAt = 0;
            CHECK(jg.fade < 0.2);
        }
        g_uneven = false;

        for (int phase : {0, 15, 32, 45}) {
            const Metrics ja = Measure(Simulate(ActJumpAgain, 4200, 150, phase, true, 10, 100, false, false), 4200);
            CHECK(ja.fade < 4.0 && ja.rise > 0.0 && ja.rise <= 110.0);

            const Metrics jl = Measure(Simulate(ActJumpAtLanding, 3000, 150, phase, true, 10, 100, false, false), 3000);
            CHECK(jl.fade < 4.0);
        }
    }

    // 3. Low ceiling (z = 62 < MAXS_Z = 94) and waist-deep water (z <= 52): zero false posture prediction
    {
        g_ceilingZ        = 62.0f;
        g_ceilingEndX     = 1e9f;
        const Metrics low = Measure(Simulate(ActLowCeilingUncrouch, 2400, 120, 15, true, 10, 100, false, false), 2400);
        g_ceilingZ        = 0.0f;
        CHECK(low.beside < 0.35 && low.jerk < 0.25);

        g_waterZ            = 52.0f;
        const Metrics water = Measure(Simulate(ActCrouchToggle, 2400, 60, 15, true, 10, 100, false, false), 2400);
        g_waterZ            = 0.0f;
        CHECK(water.beside < 0.35 && water.jerk < 0.25);
    }

    // 4. Spearhead / Breakthrough sprinting (PROTOCOL_MOHTA_MIN): keeps walk speed and drops immediately on strafe peek
    {
        const Metrics sh = Measure(
            Simulate(ActShSprintCycle, 7600, 60, 15, true, 10, 100, false, true), 7600, 100.0f, PROTOCOL_MOHTA_MIN
        );
        CHECK(sh.beside < 0.35 && sh.jerk < 0.25);

        const Metrics peek = Measure(
            Simulate(ActShSprintPeek, 6400, 60, 15, true, 10, 100, false, true), 6400, 100.0f, PROTOCOL_MOHTA_MIN
        );
        CHECK(peek.beside < 0.5 && peek.jerk < 0.20 && peek.gunDrift < 0.01);
    }

    // 5. Lateral wall trace stops faded eye 6 units from wall, weapon stays with view; teleports and PMF_NO_PREDICTION clear fade
    {
        const World w = Simulate(ActWalk, 2000, 60, 0, false, 10, 100, false, false);
        SetupCgameHooks(100, 100.0f);
        g_world = &w;
        memset(&cg, 0, sizeof(cg));
        static snapshot_t snap;
        snap    = {};
        snap.ps = w.snaps[0].ps;
        cg.snap = &snap;

        g_cmdNow     = 30;
        cg.time      = 310;
        cg.frametime = 4;
        CG_PredictPlayerState();

        // Place wall at current y + 10 (player box half-width is 15, lateral view trace box is +-6 -> max eye y = wall - 6)
        const float baseY      = cg.predicted_player_state.origin[1];
        g_wallY                = baseY + 10.0f;
        cg.predictedError[1]   = 15.0f; // tries to push eye to baseY + 15, past g_wallY
        cg.predictedErrorTime  = 310;

        VectorCopy(cg.predicted_player_state.origin, cg.refdef.vieworg);
        VectorClear(cg.refdefViewAngles);
        refEntity_t gun;
        memset(&gun, 0, sizeof(gun));
        AxisClear(gun.axis);
        VectorCopy(cg.predicted_player_state.origin, gun.origin);
        CG_OffsetFirstPersonView(&gun, qfalse);
        g_wallY = 0.0f;

        CHECK(cg.refdef.vieworg[1] <= baseY + 4.05f);
        CHECK(fabs(gun.origin[1] - cg.refdef.vieworg[1]) < 0.01f);

        // Respawn teleport with commandTime ahead of lastPredicted clears predictedError immediately
        snap.ps.commandTime = 500;
        snap.ps.origin[1]   = 250.0f;
        cg.thisFrameTeleport = qtrue;
        cg.time              = 320;
        CG_PredictPlayerState();
        VectorCopy(cg.predicted_player_state.origin, cg.refdef.vieworg);
        CG_OffsetFirstPersonView(&gun, qfalse);
        CHECK(fabs(cg.refdef.vieworg[1] - 250.0f) < 0.05f);

        // Entering PMF_NO_PREDICTION (vehicle / turret / spectator follow) clears predictedError immediately
        cg.thisFrameTeleport  = qfalse;
        cg.predictedError[1]  = 12.0f;
        cg.predictedErrorTime = 320;
        snap.ps.pm_flags |= PMF_NO_PREDICTION;
        cg.time = 330;
        CG_PredictPlayerState();
        VectorCopy(cg.predicted_player_state.origin, cg.refdef.vieworg);
        CG_OffsetFirstPersonView(&gun, qfalse);
        CHECK(fabs(cg.refdef.vieworg[1] - 250.0f) < 0.05f);
    }

    // the feet past a ledge, after a stair: the server slides us off it, and lets us walk back
    for (int ping : {60, 150}) {
        for (int phase : {0, 15, 32, 45}) {
            g_stairY         = -100.0f;
            g_ledgeY         = -1e6f;
            const World flat = Simulate(ActLedge, 2400, ping, phase, false, 10, 100, false, false);
            g_ledgeY         = flat.shots[239].y + 5.0f; // where they stop
            for (bool card15 : {false, true}) {
                const World   w     = Simulate(ActLedge, 2400, ping, phase, card15, 10, 100, false, false);
                const Metrics ledge = Measure(w, 2400);
                CHECK(ledge.fade < 0.01 && ledge.beside < 0.5);
                CHECK(ledge.cached > 0.9 && ledge.eyes == MeasureReplayed(w, 2400).eyes);
            }
            g_stairY = g_ledgeY = 0.0f;
        }
    }

    // 6. Corrections on a floor that is an entity: still, sliding and turning
    for (bool interpolating : {false, true}) {
        for (int phase : {0, 15, 32, 45}) {
            const World   onWorld = Simulate(ActFirstRun, 3600, 60, phase, true, 10, 100, false, false);
            const Metrics world   = Measure(onWorld, 3600, 100.0f, 8, interpolating);
            CHECK(world.fade > 1.0);

            g_floorEnt             = 101;
            const World   onEntity = Simulate(ActFirstRun, 3600, 60, phase, true, 10, 100, false, false);
            const Metrics entity   = Measure(onEntity, 3600, 100.0f, 8, interpolating);
            CHECK(entity.eyes == world.eyes && entity.beside == world.beside && entity.gunDrift < 0.01);

            g_floorSpeed         = 100.0f;
            const World   slides = Simulate(ActWalk, 3600, 60, phase, true, 10, 100, false, false);
            const Metrics slide  = Measure(slides, 3600, 100.0f, 8, interpolating);
            g_floorSpeed         = 0.0f;
            CHECK(slide.fade < 0.2);

            g_floorTurn         = 45.0f;
            const World   turns = Simulate(ActWalk, 3600, 60, phase, true, 10, 100, false, false);
            const Metrics turn  = Measure(turns, 3600, 100.0f, 8, interpolating);
            g_floorTurn         = 0.0f;
            CHECK(turn.fade < 0.2);
            g_floorEnt = 0;
        }
    }

    // 7. cg_errordecay 0 disables fade while keeping remembered speeds active
    {
        const Metrics noFade = Measure(Simulate(ActWalk, 3600, 60, 15, true, 10, 100, false, false), 3600, 0.0f);
        CHECK(noFade.beside < 0.35 && noFade.jerk < 0.25);
    }

    if (g_failures) {
        fprintf(stderr, "%d failure(s)\n", g_failures);
        return 1;
    }
    puts("test_self_predict: ok");
    return 0;
}
