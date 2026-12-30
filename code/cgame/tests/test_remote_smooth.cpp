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

// How evenly remote prediction draws another player beside the local view, and
// how well a shot at the drawn player lands.
//
// The game's own code draws: cg_remotepredict.cpp and remote_predict.cpp place
// the other player, cg_predict.c the local view, from snapshots of a server
// that moves both with bg_pmove.cpp. Around them a simulation, in microseconds
// and the same on every run: two clients with their own clocks (the time sync
// of CL_AdjustTimeDelta, commands on cl_movefps's grid or one a frame, packets
// at cl_maxpackets), a network with a ping, jitter and loss in both directions,
// and a server of 20 frames a second that runs commands as they arrive (stock)
// or on its own clock (g_playermove.h).
//
//   test_remote_smooth                               the checks
//   test_remote_smooth table [only stop] [seeds 3]   every scenario, ping and frame rate
//   test_remote_smooth trace stop [ping 50 fps 125]  one run, a line a frame
//   test_remote_smooth shots                         how far off shots are, as Check compares them
//   test_remote_smooth own stop [ping 50 fps 125]    its local view and commands, to compare two builds
//
// (also: seconds, jitter, loss, packets, otherfps, otherjitter, otherloss,
// uneven 0.8 for frames of uneven length, clock 1 for the server's own clock, mix 1 for another connection of the
// other player in every run, predict 0, set <cvar> <value>)

#include "../cg_remotepredict.cpp"
#include "../../fgame/bg_speed.h"
#include "../../fgame/g_playermove.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <queue>
#include <string>
#include <vector>

/*
==================
What cg_predict.c and cg_remotepredict.cpp use of the rest
==================
*/

extern "C" {
static cvar_t g_zero;
cvar_t       *developer = &g_zero;

cgs_t              cgs;
cg_t               cg;
clientGameImport_t cgi;
target_game_e      cg_target_game;
int                cg_protocol = 8;
centity_t          cg_entities[MAX_GENTITIES];

static cvar_t g_decay, g_pmoveMsec;
cvar_t       *cg_errorDecay = &g_decay;
cvar_t       *pmove_msec    = &g_pmoveMsec;
cvar_t       *cg_fov = &g_zero, *cg_nopredict = &g_zero, *cg_showmiss = &g_zero, *cg_synchronousClients = &g_zero;
cvar_t       *cg_traceinfo = &g_zero, *pmove_fixed = &g_zero, *cg_lagometer = &g_zero;
cvar_t       *cl_movefps = &g_zero;

void        CG_TransitionPlayerState(playerState_t *, playerState_t *) {}
const char *CG_ConfigString(int id) { return id == CS_MODELS + 2 ? "models/weapons/thompsonsmg.tik" : ""; }
}

/*
==================
The world: convex brushes, traced by a box or a capsule as cm_trace.c does
==================
*/

struct Plane {
    float n[3], d;
};
typedef std::vector<Plane> Brush;

static std::vector<Brush> g_world;

static Brush BoxBrush(const vec3_t lo, const vec3_t hi)
{
    Brush b;
    for (int i = 0; i < 3; i++) {
        Plane p = {};
        p.n[i]  = 1;
        p.d     = hi[i];
        b.push_back(p);
        p.n[i] = -1;
        p.d    = -lo[i];
        b.push_back(p);
    }
    return b;
}

static void TraceBrush(trace_t *tr, const Brush &b, const vec3_t start, const vec3_t end, const vec3_t mins, const vec3_t maxs, bool capsule)
{
    const float  eps = 0.125f;
    float        enter = -1, leave = 1;
    bool         startout = false, getout = false;
    const Plane *clip = NULL;
    vec3_t       s, e, half;
    float        radius = 0, up = 0;

    for (int i = 0; i < 3; i++) {
        const float mid = 0.5f * (mins[i] + maxs[i]);
        s[i]            = start[i] + mid;
        e[i]            = end[i] + mid;
        half[i]         = maxs[i] - mid;
    }
    if (capsule) {
        radius = std::min(half[0], half[2]);
        up     = half[2] - radius;
    }
    for (const Plane &p : b) {
        const float reach = capsule ? radius + fabsf(p.n[2]) * up
                                    : fabsf(p.n[0]) * half[0] + fabsf(p.n[1]) * half[1] + fabsf(p.n[2]) * half[2];
        const float d1 = DotProduct(s, p.n) - p.d - reach;
        const float d2 = DotProduct(e, p.n) - p.d - reach;

        getout |= d2 > 0;
        startout |= d1 > 0;
        if (d1 > 0 && (d2 >= eps || d2 >= d1)) {
            return;
        }
        if (d1 <= 0 && d2 <= 0) {
            continue;
        }
        if (d1 > d2) {
            const float f = std::max(0.0f, (d1 - eps) / (d1 - d2));
            if (f > enter) {
                enter = f;
                clip  = &p;
            }
        } else {
            leave = std::min(leave, std::min(1.0f, (d1 + eps) / (d1 - d2)));
        }
    }
    if (!startout) {
        tr->startsolid = qtrue;
        if (!getout) {
            tr->allsolid = qtrue;
            tr->fraction = 0;
        }
        return;
    }
    if (enter < leave && enter > -1 && clip && enter < tr->fraction) {
        tr->fraction = enter;
        VectorCopy(clip->n, tr->plane.normal);
        tr->plane.dist = clip->d;
    }
}

static void TraceWorld(trace_t *tr, const std::vector<Brush> &brushes, const vec3_t start, const vec3_t end, const vec3_t mins, const vec3_t maxs, bool capsule)
{
    static const vec3_t zero = {0, 0, 0};

    memset(tr, 0, sizeof(*tr));
    tr->fraction = 1;
    for (const Brush &b : brushes) {
        TraceBrush(tr, b, start, end, mins ? mins : zero, maxs ? maxs : zero, capsule);
    }
    for (int i = 0; i < 3; i++) {
        tr->endpos[i] = start[i] + tr->fraction * (end[i] - start[i]);
    }
    tr->entityNum = tr->fraction < 1 || tr->startsolid ? ENTITYNUM_WORLD : ENTITYNUM_NONE;
    tr->contents  = tr->entityNum == ENTITYNUM_WORLD ? CONTENTS_SOLID : 0;
}

/*
==================
The simulation
==================
*/

static const vec3_t BODY_MINS = {(float)MINS_X, (float)MINS_Y, (float)MINS_Z};
static const vec3_t BODY_MAXS = {(float)MAXS_X, (float)MAXS_Y, (float)MAXS_Z};
static const int    FRAME     = 50; // the server's frame, ms

// a small generator of its own: the same numbers everywhere
struct Rng {
    uint64_t s;
    explicit Rng(uint64_t seed) : s(seed * 0x9E3779B97F4A7C15ull + 1) {}
    double u()
    {
        s ^= s << 13;
        s ^= s >> 7;
        s ^= s << 17;
        return (double)(s >> 11) / 9007199254740992.0;
    }
};

struct Keys {
    int   f = 0, r = 0;
    float yaw  = 0;
    int   lean = 0; // -1 left, 1 right
    bool  jump = false;
};
typedef std::function<Keys(double)> Script; // of the time in ms

// one way of a connection
struct Path {
    double delay, jitter, loss;
    Rng    rng;
    double last = 0;

    // when a packet sent at t arrives, -1 when it is lost
    double send(double t)
    {
        double d = delay;
        if (jitter > 0) {
            // mostly a little late, sometimes a lot
            d += -log(1.0 - rng.u() * 0.999) * jitter * 0.5;
            if (rng.u() < 0.02) {
                d += rng.u() * 5 * jitter;
            }
        }
        if (loss > 0 && rng.u() < loss) {
            return -1;
        }
        last = std::max(last + 0.001, t + d); // packets stay in order
        return last;
    }
};

// a client's clock and commands (cl_cgame.cpp, cl_input.cpp)
struct Client {
    double    offset     = 0;   // its millisecond counter against the server's clock
    int       interval   = 0;   // cl_movefps's grid in ms, 0: a command a frame
    int       packetMsec = 0;   // 1000 / cl_maxpackets
    int       delta      = 0;   // cl.serverTimeDelta
    bool      first      = true;
    bool      extrapolated = false, newSnap = false;
    int       snapTime = 0;
    int       realtime = 0, serverTime = 0, oldServerTime = 0;
    double    frac = 0, oldFrac = 0, nowFrac = 0;
    int       lastPacket = -1000, sentTo = 0;

    struct Cmd {
        usercmd_t c;
        double    made; // the frame's moment on the client's clock
        double    at;   // and on the simulation's
        double    arrived;
    };
    std::vector<Cmd> cmds;

    void clock(double t)
    {
        const double local = t + offset;
        realtime           = (int)floor(local);
        nowFrac            = std::min(0.999, floor((local - realtime) * 1000) / 1000);
    }
    void add(int time, const Keys &k, double t)
    {
        Cmd c = {};
        c.c.serverTime  = time;
        c.c.forwardmove = (signed char)k.f;
        c.c.rightmove   = (signed char)k.r;
        c.c.buttons     = BUTTON_RUN | (k.lean < 0 ? BUTTON_LEAN_LEFT : k.lean > 0 ? BUTTON_LEAN_RIGHT : 0);
        c.c.angles[YAW] = ANGLE2SHORT(k.yaw);
        c.made          = realtime + delta + (interval ? nowFrac : 0);
        c.at            = t;
        c.arrived       = -1;
        cmds.push_back(c);
    }
    // CL_SendCmd; whether a packet goes out now
    bool sendCmd(double t, const Script &keys)
    {
        const int now = realtime + delta;
        if (first) {
            return false;
        }
        if (interval) {
            const int last    = cmds.empty() ? -100000 : cmds.back().c.serverTime;
            const int elapsed = now - last;
            if (elapsed < -100 || elapsed > 100) {
                add(now, keys(t), t);
            } else if (elapsed >= interval) {
                for (int n = 1 + (elapsed - interval) / interval, i = 1; i <= n; i++) {
                    add(last + interval * i, keys(t), t);
                }
            } else {
                return false;
            }
        } else {
            // the time of the frame before's cgame, as CL_CreateCmd stamps it
            if (!cmds.empty() && serverTime <= cmds.back().c.serverTime) {
                return false;
            }
            add(serverTime, keys(t), t);
        }
        if (realtime - lastPacket < packetMsec) {
            return false;
        }
        lastPacket = realtime;
        return true;
    }
    bool dueAfterDrift() const
    {
        return interval && !cmds.empty() && realtime + delta - cmds.back().c.serverTime >= interval;
    }
    // CL_SetCGameTime; false when the frame's draw waits for a command newly due
    bool setTime()
    {
        if (first) {
            if (!newSnap) {
                return false;
            }
            first   = false;
            newSnap = false;
            delta   = snapTime - realtime;
        }
        serverTime = realtime + delta;
        frac       = interval ? nowFrac : 0;
        if (serverTime < oldServerTime) {
            serverTime = oldServerTime;
            frac       = oldFrac;
        } else if (serverTime == oldServerTime && frac < oldFrac) {
            frac = oldFrac;
        }
        if (realtime + delta >= snapTime - 5) {
            extrapolated = true;
        }
        if (newSnap) {
            newSnap            = false;
            const int newDelta = snapTime - realtime, off = abs(newDelta - delta);
            if (off > 500) {
                delta      = newDelta;
                serverTime = oldServerTime = snapTime;
                frac = oldFrac = 0;
            } else if (off > 100) {
                delta = (delta + newDelta) >> 1;
            } else if (extrapolated) {
                extrapolated = false;
                delta -= 2;
            } else {
                delta++;
                return !dueAfterDrift();
            }
        }
        return true;
    }
    void drawn()
    {
        oldServerTime = serverTime;
        oldFrac       = frac;
    }
};

// jumps as the game has them (Player::Jump and its states): crouched and with the jump key down until the takeoff, a
// server frame later, then at airspeed. Without it a jumper runs on as fast as before, which no player can
static int g_gameJump = 0;

struct Body {
    playerState_t     ps;
    playerMoveClock_t clock;
    int               lastCmd = 0;
    usercmd_t         ucmd    = {};
    int               legs = 1, legsStart = 0, slot = 0;
    int               slotAnim[2] = {1, 1};
    float             slotTime[2] = {0, 0}, slotWeight[2] = {1, 0};
    vec3_t            origin; // of the last server frame, for the other's collision
    struct At {
        int    time;
        vec3_t org;
    };
    std::vector<At> path; // where each of their commands took them, by its time
    int             jumpAt = 0, jumpKey = 0; // with g_gameJump: when they take off, and for how long the key is down yet (ms)
};

struct Snap {
    int           serverTime;
    playerState_t ps;
    entityState_t other;
    int           ping;
    bool          valid;
};

struct Config {
    const char *name   = "straight";
    double      ping   = 50;
    double      fps    = 125;
    double      jitter = 2, loss = 0.005;
    double      otherPing = 60, otherJitter = 3, otherLoss = 0.005;
    double      otherFps  = 125;
    int         otherPackets = 60;
    int         otherInterval = 0;
    bool        moveClock = false; // the server moves players on its own clock (g_playermove.h)
    bool        predict   = true;
    bool        enemy     = false; // the other player is on the other team
    double      pingOff   = 0; // added to the ping
    double      dies      = 0; // when the other player is shot (ms, 0: never)
    double      lives     = 0; // and when they are back, where their keys have taken them (0: never),
    bool        together  = false; // which reaches us with the snapshot after it
    double      uneven    = 0; // how much frames differ in length (0: all alike, 1: from none to twice as long), and one in a hundred takes 25 ms
    double      seconds   = 20;
    int         seed      = 1;
    double      apart     = 60; // the other player starts that far to our right
    double      ahead     = 0;  // and that far in front
    double      height    = 0;  // of the ground both start on
    double      climbs    = 0;  // when the other one is on a ladder, for 20 rungs (ms, 0: never)
    Script      me, other;
};

struct FrameOut {
    double t;        // when it was drawn
    double dt;
    vec3_t view;     // the local eye, without its height
    vec3_t drawn;    // the other player
    vec3_t hit;      // where the server has them when a click on this frame fires
    vec3_t hitVel;   // how they move there
    int    hitHeld;  // and for how long they have held their keys (ms)
    bool   hasHit;
    double lead;
    double clock;    // cg.time and the part of its millisecond
    double yaw, stockYaw; // the way the other player is drawn facing, and stock would have them
    double hitYaw;        // and the way they face on the frame whose pose a shot meets
    double lean, stockLean, hitLean; // their lean, likewise
    int    legs;    // the animation that has most of their legs,
    double legsAt;  // and how far into it they are drawn (s)
    int    moveWorld, movePlayers; // the traces our own movement took: against the world, against the other player
    int    placeWorld;             // and those the other player's place took
};

static int                     g_click = 0;
static Client                 *g_me;
static std::vector<Snap>       g_snaps;
static int                     g_latest;
static const Script           *g_meKeys;
static double                  g_now;
static Body                   *g_traceOther;
static std::vector<Brush>      g_temp(1);
static bool                    g_dead;   // the other player, and where
static vec3_t                  g_deadAt;
static vec3_t                  g_grab;   // where a climber took hold
static std::vector<std::pair<int, float>> g_climb; // how high a climber is after each server frame

static void ServerTrace(trace_t *r, const vec3_t s, const vec3_t mi, const vec3_t ma, const vec3_t e, int, int, qboolean cyl, qboolean)
{
    TraceWorld(r, g_world, s, e, mi, ma, cyl);
    if (g_traceOther) {
        vec3_t             lo, hi;
        trace_t            t;
        std::vector<Brush> b(1);
        VectorAdd(g_traceOther->ps.origin, BODY_MINS, lo);
        VectorAdd(g_traceOther->ps.origin, BODY_MAXS, hi);
        b[0] = BoxBrush(lo, hi);
        TraceWorld(&t, b, s, e, mi, ma, cyl);
        if (t.allsolid || t.fraction < r->fraction) {
            t.entityNum = 1;
            *r          = t;
        } else if (t.startsolid) {
            r->startsolid = qtrue;
        }
    }
}
static float g_waterTop = -100000; // water stands up to there
static int  Contents(const vec3_t p, int) { return p[2] < g_waterTop ? CONTENTS_WATER : 0; }
static void Quiet(const char *, ...) {}

static void RunMove(Body &b, Body &other, const usercmd_t &c)
{
    pmove_t p;
    memset(&p, 0, sizeof(p));
    b.ps.speed         = BG_SpeedTimes(BG_SpeedTimes(250, 0.96f), 1.1f); // an SMG at sv_dmspeedmult 1.1
    b.ps.pm_flags      = 0;
    p.ps               = &b.ps;
    p.cmd              = c;
    if (g_gameJump) {
        if (b.ps.groundEntityNum == ENTITYNUM_NONE) {
            b.ps.speed = BG_SpeedTimes(200, 1.1f);
        } else if (b.jumpAt) {
            b.ps.speed = BG_SpeedTimes(b.ps.speed, 0.6f);
        }
        p.cmd.upmove = b.jumpKey > 0 ? 127 : c.upmove;
    }
    p.trace            = ServerTrace;
    p.pointcontents    = Contents;
    p.tracemask        = MASK_PLAYERSOLID;
    p.pmove_msec       = 8;
    p.protocol         = cg_protocol;
    p.leanMax          = 40;
    p.leanAdd          = 10;
    p.leanRecoverSpeed = 15;
    p.leanSpeed        = 4;
    p.alwaysAllowLean  = qtrue;
    g_traceOther       = &other;
    Pmove(&p);
    g_traceOther = NULL;
    Body::At a;
    a.time = b.ps.commandTime;
    VectorCopy(b.ps.origin, a.org);
    b.path.push_back(a);
}

static void Animate(Body &b, int serverTime)
{
    const int legs = g_gameJump && b.jumpAt ? 10 : b.ps.groundEntityNum == ENTITYNUM_NONE ? 6 : b.ucmd.forwardmove > 0 ? 2 : b.ucmd.forwardmove < 0 ? 3 : b.ucmd.rightmove < 0 ? 4 : b.ucmd.rightmove > 0 ? 5 : 1;

    if (legs != b.legs) {
        b.legs             = legs;
        b.slot ^= 1;
        b.slotAnim[b.slot]   = legs;
        b.slotTime[b.slot]   = 0;
        b.slotWeight[b.slot] = 0;
    }
    b.slotWeight[b.slot]     = std::min(1.0f, b.slotWeight[b.slot] + 0.25f);
    b.slotWeight[b.slot ^ 1] = 1 - b.slotWeight[b.slot];
    for (float &t : b.slotTime) {
        t = fmodf(t + FRAME * 0.001f, 0.8f);
    }
}

static long g_worldTraces, g_playerTraces; // of cg_predict.c and the placement

static void InitImports()
{
    g_decay.value = 100, g_decay.integer = 100;
    g_pmoveMsec.value = 8, g_pmoveMsec.integer = 8;
    cg_protocol    = 8;
    cg_target_game = TG_MOH;
    cgi.Printf = cgi.DPrintf = Quiet;
    cgi.Cvar_Get             = [](const char *name, const char *value, int) -> cvar_t * {
        static std::vector<std::pair<std::string, cvar_t *>> all;
        for (auto &p : all) {
            if (p.first == name) {
                return p.second;
            }
        }
        cvar_t *c = (cvar_t *)calloc(1, sizeof(cvar_t));
        c->value  = (float)atof(value);
        c->integer = atoi(value);
        c->string = strcpy((char *)malloc(strlen(value) + 1), value);
        all.push_back({name, c});
        return c;
    };
    cgi.Cvar_Set = [](const char *name, const char *value) {
        cvar_t *c  = cgi.Cvar_Get(name, value, 0);
        c->value   = (float)atof(value);
        c->integer = atoi(value);
    };
    cgi.GetCurrentCmdNumber = []() -> int { return (int)g_me->cmds.size() - 1; };
    cgi.GetUserCmd          = [](int n, usercmd_t *c) -> qboolean {
        if (n < 0 || n >= (int)g_me->cmds.size()) {
            memset(c, 0, sizeof(*c));
            return qfalse;
        }
        *c = g_me->cmds[n].c;
        return qtrue;
    };
    cgi.GetUserCmdFrameTime   = [](int n) -> double { return g_me->cmds[n].made; };
    cgi.GetUserCmdLead        = []() -> int { return 0; };
    cgi.GetRenderTimeFraction = []() -> float { return (float)g_me->frac; };
    cgi.GetLiveUserCmd        = [](usercmd_t *c) {
        if (g_me->cmds.empty()) {
            memset(c, 0, sizeof(*c));
            return;
        }
        *c = g_me->cmds.back().c;
        if (g_me->interval) {
            const Keys k    = (*g_meKeys)(g_now);
            c->forwardmove  = (signed char)k.f;
            c->rightmove    = (signed char)k.r;
            c->angles[YAW]  = ANGLE2SHORT(k.yaw);
            c->serverTime  += g_me->interval;
        }
    };
    cgi.GetViewUserCmd = [](usercmd_t *c) {
        if (g_me->cmds.empty()) {
            memset(c, 0, sizeof(*c));
            return;
        }
        *c = g_me->cmds.back().c;
        if (g_me->interval) {
            const Keys k   = (*g_meKeys)(g_now);
            c->angles[YAW] = ANGLE2SHORT(k.yaw);
        }
    };
    cgi.GetCurrentSnapshotNumber = [](int *n, int *time) {
        *n    = g_latest;
        *time = g_latest >= 0 ? g_snaps[g_latest].serverTime : 0;
    };
    cgi.GetSnapshot = [](int n, snapshot_t *s) -> qboolean {
        if (n < 0 || n >= (int)g_snaps.size() || !g_snaps[n].valid) {
            return qfalse;
        }
        const Snap &g         = g_snaps[n];
        s->snapFlags          = 0;
        s->ping               = g.ping;
        s->serverTime         = g.serverTime;
        s->ps                 = g.ps;
        s->numEntities        = 2;
        s->entities[0]        = g.other;
        memset(&s->entities[1], 0, sizeof(entityState_t));
        s->entities[1].number     = 200; // the weapon in their hands
        s->entities[1].parent     = 1;
        s->entities[1].modelindex = 2;
        s->entities[1].eType      = ET_MODELANIM;
        s->number_of_sounds       = 0;
        return qtrue;
    };
    cgi.CM_BoxTrace = [](trace_t *r, const vec3_t a, const vec3_t b, const vec3_t mi, const vec3_t ma, clipHandle_t, int, int cyl) {
        g_worldTraces++;
        TraceWorld(r, g_world, a, b, mi, ma, cyl);
    };
    cgi.CM_PointContents = [](const vec3_t p, clipHandle_t) -> int { return Contents(p, 0); };
    cgi.CM_InlineModel   = [](int) -> clipHandle_t { return 0; };
    cgi.CM_TempBoxModel  = [](const vec3_t mi, const vec3_t ma, int) -> clipHandle_t {
        g_temp[0] = BoxBrush(mi, ma);
        return 1;
    };
    cgi.CM_TransformedBoxTrace = [](trace_t *r, const vec3_t a, const vec3_t b, const vec3_t mi, const vec3_t ma, clipHandle_t, int, const vec3_t org, const vec3_t, int cyl) {
        vec3_t s, e;
        g_playerTraces++;
        VectorSubtract(a, org, s);
        VectorSubtract(b, org, e);
        TraceWorld(r, g_temp, s, e, mi, ma, cyl);
        VectorAdd(r->endpos, org, r->endpos);
    };
    cgi.R_Model_GetHandle = [](qhandle_t h) -> dtiki_t * { return h ? (dtiki_t *)&g_zero : NULL; };
    cgi.TIKI_NumAnims     = [](dtiki_t *) -> int { return 11; };
    cgi.Anim_NameForNum   = [](dtiki_t *, int a) -> const char * {
        static const char *names[] = {
            "", "smg_stand_idle", "smg_stand_run_fwd", "smg_stand_run_back", "smg_stand_run_left", "smg_stand_run_right", "smg_fall",
            "ladder_up_left", "ladder_up_right", "ladder_getoff_top", "mp40_jump_run_takeoff"
        };
        return names[a];
    };
    cgi.Anim_Time            = [](dtiki_t *, int) -> float { return 0.8f; };
    cgi.Anim_FlagsSkel       = [](dtiki_t *, int a) -> int { return a < 7 ? RP_SKEL_LOOP : 0; };
    cgi.Lagometer_Prediction = [](int, float, int, float, float) {};
    cgs.model_draw[1]        = 1;
}

// CG_ProcessSnapshots, CG_SetNextSnap and CG_TransitionSnapshot, as far as two players need them
static void ProcessSnapshots()
{
    static snapshot_t store[2];
    auto              read = [](void) -> snapshot_t              *{
        snapshot_t *dest = cg.snap == &store[0] ? &store[1] : &store[0];
        while (cgs.processedSnapshotNum < g_latest) {
            if (cgi.GetSnapshot(++cgs.processedSnapshotNum, dest)) {
                return dest;
            }
        }
        return NULL;
    };
    if (!cg.snap) {
        cg.snap = read();
        if (!cg.snap) {
            return;
        }
        for (int i = 0; i < cg.snap->numEntities; i++) {
            centity_t *c    = &cg_entities[cg.snap->entities[i].number];
            c->currentState = cg.snap->entities[i];
            c->nextState    = c->currentState;
            c->currentValid = qtrue;
            VectorCopy(c->currentState.origin, c->lerpOrigin);
            VectorCopy(c->currentState.origin, c->netLerpOrigin);
        }
        CG_BuildSolidList();
    }
    for (;;) {
        if (!cg.nextSnap) {
            snapshot_t *s = read();
            if (!s) {
                break;
            }
            cg.nextSnap = s;
            for (int i = 0; i < s->numEntities; i++) {
                centity_t *c   = &cg_entities[s->entities[i].number];
                c->nextState   = s->entities[i];
                c->interpolate = c->currentValid;
            }
            CG_BuildSolidList();
        }
        if (cg.time >= cg.snap->serverTime && cg.time < cg.nextSnap->serverTime) {
            break;
        }
        cg.snap     = cg.nextSnap;
        cg.nextSnap = NULL;
        for (int i = 0; i < cg.snap->numEntities; i++) {
            centity_t *c    = &cg_entities[cg.snap->entities[i].number];
            c->currentState = c->nextState;
            c->currentValid = qtrue;
            c->interpolate  = qfalse;
        }
    }
}

// the stock position of another player (CG_CalcEntityNetLerpPositions, cg_smoothClients 1)
static void NetLerp(centity_t *c)
{
    auto eval = [](const entityState_t &s, int at, vec3_t out) {
        const float dt = std::max(0, std::min(at, 100 + s.pos.trTime) - s.pos.trTime) / 1000.0f;
        VectorMA(s.origin, dt, s.pos.trDelta, out);
    };
    if (c->interpolate) {
        vec3_t a, b;
        eval(c->currentState, cg.snap->serverTime, a);
        eval(c->nextState, cg.nextSnap->serverTime, b);
        for (int i = 0; i < 3; i++) {
            c->lerpOrigin[i] = a[i] + cg.frameInterpolation * (b[i] - a[i]);
        }
        c->lerpAngles[YAW] = LerpAngle(c->currentState.angles[YAW], c->nextState.angles[YAW], cg.frameInterpolation);
    } else {
        eval(c->currentState, cg.time, c->lerpOrigin);
        c->lerpAngles[YAW] = c->currentState.angles[YAW];
    }
}

struct Run {
    std::vector<FrameOut> frames;
    std::vector<Body::At> mePath, otherPath;
    std::vector<Client::Cmd> cmds; // our own
};

static Run Simulate(const Config &cfg)
{
    enum { EV_PACKET_ME, EV_PACKET_OTHER, EV_SERVER, EV_SNAP_ME, EV_SNAP_OTHER, EV_FRAME_ME, EV_TICK_ME, EV_FRAME_OTHER };
    struct Event {
        double t;
        int    order, type, a, b;
        bool operator<(const Event &o) const { return t != o.t ? t > o.t : order > o.order; }
    };
    std::priority_queue<Event> q;
    int                        order = 0;
    auto                       push  = [&](double t, int type, int a = 0, int b = 0) { q.push({t, order++, type, a, b}); };

    Run    out;
    Client me, other;
    Body   bodies[2];
    Rng    rng(cfg.seed * 7919 + 17);
    Path   meUp    = {(cfg.ping + cfg.pingOff) / 2, cfg.jitter, cfg.loss, Rng(cfg.seed * 31 + 1)};
    Path   meDown  = {(cfg.ping + cfg.pingOff) / 2, cfg.jitter, cfg.loss, Rng(cfg.seed * 31 + 2)};
    Path   hisUp   = {cfg.otherPing / 2, cfg.otherJitter, cfg.otherLoss, Rng(cfg.seed * 31 + 3)};
    Path   hisDown = {cfg.otherPing / 2, cfg.otherJitter, cfg.otherLoss, Rng(cfg.seed * 31 + 4)};

    struct Tick { // a server frame: our newest command it had, where the other player was
        int    time;
        double t;
        vec3_t org, vel;
        int    held;
        float  yaw, lean;
    };
    std::vector<Tick> ticks;
    int               heldSince = 0, heldF = 0, heldR = 0;

    memset(&cg, 0, sizeof(cg));
    memset(cg_entities, 0, sizeof(centity_t) * 256);
    cgs.gametype             = GT_TEAM;
    cgs.processedSnapshotNum = -1;
    g_snaps.clear();
    g_latest = -1;
    g_dead   = false;
    g_climb.clear();
    g_me     = &me;
    g_meKeys = &cfg.me;
    cl_movefps = cgi.Cvar_Get("cl_movefps", "100", 0);
    CG_RP_RegisterCvars();
    CG_RP_Init();
    cg_remotePrediction->integer = cfg.predict;

    me.offset     = 1000 + rng.u();
    me.interval   = 10;
    me.packetMsec = 8;
    other.offset     = 5000 + rng.u();
    other.interval   = cfg.otherInterval;
    other.packetMsec = 1000 / cfg.otherPackets;

    for (int i = 0; i < 2; i++) {
        Body &b = bodies[i];
        memset(&b.ps, 0, sizeof(b.ps));
        b.ps.clientNum          = i;
        b.ps.gravity            = 800;
        b.ps.viewheight         = DEFAULT_VIEWHEIGHT;
        b.ps.groundEntityNum    = ENTITYNUM_WORLD;
        b.ps.commandTime        = 1;
        b.ps.stats[STAT_HEALTH] = 100;
        b.ps.walking            = qtrue;
        b.ps.origin[0]          = i ? (float)cfg.ahead : 0;
        b.ps.origin[1]          = i ? (float)-cfg.apart : 0;
        b.ps.origin[2]          = (float)cfg.height + 0.125f;
        PlayerMove_Reset(&b.clock, 1, qtrue);
    }

    const double serverPhase = 0.3; // the server's frames start a little into the ms
    const double end         = cfg.seconds * 1000;
    push(1000 + serverPhase, EV_SERVER, 1000);
    push(1000 + rng.u(), EV_FRAME_ME);
    push(1000 + rng.u() * 8, EV_FRAME_OTHER);

    double tickAt   = -1;
    auto   sendCmds = [&](Client &c, Path &up, int type, double t) {
        const int to   = (int)c.cmds.size();
        const int from = std::max(0, c.sentTo - (to - c.sentTo) - 1); // cl_packetdup 1
        const double at = up.send(t);
        c.sentTo        = to;
        if (at >= 0) {
            push(at, type, from, to);
        }
    };
    int svsTime = 1000;

    while (!q.empty()) {
        const Event ev = q.top();
        q.pop();
        const double t = ev.t;
        if (t > end) {
            break;
        }
        switch (ev.type) {
        case EV_PACKET_ME:
        case EV_PACKET_OTHER: {
            const int i = ev.type == EV_PACKET_ME ? 0 : 1;
            Client   &c = i ? other : me;
            Body     &b = bodies[i];
            for (int n = ev.a; n < ev.b; n++) {
                Client::Cmd &cmd = c.cmds[n];
                if (cmd.arrived < 0) {
                    cmd.arrived = t;
                }
                if (cmd.c.serverTime > svsTime || cmd.c.serverTime <= b.lastCmd) {
                    continue;
                }
                b.lastCmd = cmd.c.serverTime;
                b.ucmd    = cmd.c;
                if (cfg.moveClock) {
                    if (PlayerMove_AcceptCmd(&b.clock, cmd.c.serverTime)) {
                        PlayerMove_PushCmd(&b.clock, &cmd.c);
                    }
                } else {
                    RunMove(b, bodies[!i], cmd.c);
                }
            }
            break;
        }
        case EV_SERVER: {
            svsTime = ev.a;
            for (int i = 0; i < 2; i++) {
                Body &b = bodies[i];
                if (cfg.moveClock) {
                    PlayerMove_UpdateDelay(&b.clock, svsTime, b.ps.velocity[0] == 0 && b.ps.velocity[1] == 0 && !b.ucmd.forwardmove && !b.ucmd.rightmove ? qtrue : qfalse);
                    if (b.clock.hasDelay) {
                        usercmd_t steps[PLAYERMOVE_MAX_STEPS];
                        int       start = 0, clk = 0;
                        qboolean  released = qfalse;
                        const int n = PlayerMove_BuildTickSteps(&b.clock, svsTime, FRAME, steps, &start, &clk, &released);
                        b.ps.commandTime = start;
                        for (int k = 0; k < n; k++) {
                            RunMove(b, bodies[!i], steps[k]);
                        }
                        b.ps.commandTime = clk;
                    }
                }
                const bool jump = i && cfg.other(svsTime).jump && b.ps.groundEntityNum != ENTITYNUM_NONE;
                if (g_gameJump) {
                    b.jumpKey = std::max(0, b.jumpKey - FRAME);
                    if (b.jumpAt && svsTime >= b.jumpAt) {
                        b.ps.velocity[2] += sqrtf(2 * 800 * 56.0f);
                        b.ps.groundEntityNum = ENTITYNUM_NONE;
                        b.jumpAt = 0;
                    } else if (jump && !b.jumpAt && !b.jumpKey) {
                        b.jumpAt  = svsTime + FRAME;
                        b.jumpKey = 200;
                    }
                } else if (jump) {
                    b.ps.velocity[2] += 271; // Player::Jump: 46 units high
                    b.ps.groundEntityNum = ENTITYNUM_NONE;
                }
                Animate(b, svsTime);
            }
            Tick tk = {svsTime, t, {}, {}, 0, bodies[1].ps.viewangles[YAW], bodies[1].ps.fLeanAngle};
            VectorCopy(bodies[1].ps.origin, tk.org);
            VectorCopy(bodies[1].ps.velocity, tk.vel);
            if (bodies[1].ucmd.forwardmove != heldF || bodies[1].ucmd.rightmove != heldR) {
                heldF     = bodies[1].ucmd.forwardmove;
                heldR     = bodies[1].ucmd.rightmove;
                heldSince = svsTime;
            }
            tk.held = svsTime - heldSince;
            ticks.push_back(tk);

            Snap s;
            memset(&s, 0, sizeof(s));
            s.serverTime = svsTime;
            s.ps         = bodies[0].ps;
            s.ps.stats[STAT_TEAM] = cfg.enemy ? TEAM_AXIS : TEAM_ALLIES;
            for (int i = 0; i < 3; i++) {
                s.ps.origin[i]   = roundf(s.ps.origin[i] * 16.0f) / 16.0f;
                s.ps.velocity[i] = truncf(s.ps.velocity[i] * 8.0f) / 8.0f;
            }
            const Body    &b = bodies[1];
            entityState_t &e = s.other;
            e.number         = 1;
            e.eType          = ET_PLAYER;
            e.eFlags         = EF_ALLIES;
            e.parent         = ENTITYNUM_NONE;
            e.modelindex     = 1;
            e.groundEntityNum = b.ps.groundEntityNum;
            for (int i = 0; i < 3; i++) {
                e.netorigin[i] = e.origin[i] = truncf(b.ps.origin[i] * 16.0f) / 16.0f; // (as protocol 8 sends it; 17 rounds to quarters)
                e.pos.trDelta[i]             = truncf(b.ps.velocity[i] * 8.0f) / 8.0f;
            }
            e.pos.trTime     = cfg.moveClock ? PlayerMove_TrTime(&b.clock, svsTime, b.ps.commandTime) : b.ps.commandTime;
            e.netangles[YAW] = e.angles[YAW] = b.ps.viewangles[YAW];
            e.actionWeight = 1;
            if (cfg.lives > 0 && svsTime >= cfg.lives) {
                e.eFlags ^= EF_TELEPORT_BIT;
            } else if (cfg.dies > 0 && svsTime >= cfg.dies) {
                // where they were hit
                if (!g_dead) {
                    g_dead = true;
                    VectorCopy(e.origin, g_deadAt);
                }
                e.eFlags |= EF_DEAD;
                VectorCopy(g_deadAt, e.origin);
                VectorCopy(g_deadAt, e.netorigin);
                VectorClear(e.pos.trDelta);
            }
            for (int i = 0; i < MAX_FRAMEINFOS; i++) {
                e.frameInfo[i].index = -1;
            }
            for (int i = 0; i < 2; i++) {
                if (b.slotWeight[i] > 0) {
                    e.frameInfo[i] = {b.slotAnim[i], b.slotTime[i], b.slotWeight[i]};
                }
            }
            if (cfg.climbs > 0 && svsTime >= cfg.climbs) {
                if (g_climb.empty()) {
                    VectorCopy(e.origin, g_grab);
                }
                e.origin[0] = e.netorigin[0] = g_grab[0];
                e.origin[1] = e.netorigin[1] = g_grab[1];
                VectorClear(e.pos.trDelta);
                // by the frames of the server: 16 units a rung, four frames each, then off at the top
                static const float rung[4] = {0.1f, 8.9f, 7.0f, 0}, off[17] = {0.1f, 5.6f, 10.2f, 0, 1.7f, 12.6f, 1.6f, 0, 13.4f, 2.5f, 29.4f, 21, -8.1f, 0, 0, 0, 0};
                const int          n = (int)(svsTime - cfg.climbs) / FRAME;
                float              up = 0;
                for (int i = 0; i <= n; i++) {
                    up += i < 80 ? rung[i % 4] : i < 97 ? off[i - 80] : 0;
                }
                e.origin[2] += up;
                e.netorigin[2] = e.origin[2];
                if (n < 97) {
                    e.eFlags |= EF_CLIMBWALL;
                    e.frameInfo[2] = {n >= 80 ? 9 : 7 + (n / 4) % 2, std::min(0.05f * ((n < 80 ? n % 4 : n - 80) + 1), n < 80 ? 1 / 6.0f : 5 / 6.0f), 1};
                }
                g_climb.push_back({svsTime, e.origin[2]});
            }
            for (int i = 0; i < NUM_BONE_CONTROLLERS; i++) {
                e.bone_tag[i] = -1;
            }
            e.bone_tag[RP_PELVIS_BONE]          = RP_PELVIS_BONE;
            e.bone_angles[RP_PELVIS_BONE][ROLL] = RP_LEAN_PELVIS * b.ps.fLeanAngle;
            vec3_t lo, hi;
            VectorCopy(BODY_MINS, lo);
            VectorCopy(BODY_MAXS, hi);
            e.solid = BoundingBoxToInteger(lo, hi);
            s.ping  = (int)cfg.ping;
            g_snaps.push_back(s);
            const int n = (int)g_snaps.size() - 1;
            double    at = meDown.send(t);
            if (at >= 0 && !(cfg.together && svsTime == cfg.lives)) {
                if (cfg.together && svsTime == cfg.lives + FRAME) {
                    push(at - 1e-6, EV_SNAP_ME, n - 1);
                }
                push(at, EV_SNAP_ME, n);
            }
            at = hisDown.send(t);
            if (at >= 0) {
                push(at, EV_SNAP_OTHER, svsTime);
            }
            push(svsTime + FRAME + serverPhase, EV_SERVER, svsTime + FRAME);
            break;
        }
        case EV_SNAP_ME:
            g_snaps[ev.a].valid = true;
            g_latest            = ev.a;
            me.snapTime         = g_snaps[ev.a].serverTime;
            me.newSnap          = true;
            break;
        case EV_SNAP_OTHER:
            other.snapTime = ev.a;
            other.newSnap  = true;
            break;
        case EV_FRAME_OTHER:
            other.clock(t);
            if (other.sendCmd(t, cfg.other)) {
                sendCmds(other, hisUp, EV_PACKET_OTHER, t);
            }
            other.setTime();
            other.drawn();
            push(t + 1000.0 / cfg.otherFps, EV_FRAME_OTHER);
            break;
        case EV_TICK_ME:
        case EV_FRAME_ME: {
            const bool render = ev.type == EV_FRAME_ME;
            g_now             = t;
            me.clock(t);
            if (me.sendCmd(t, cfg.me)) {
                sendCmds(me, meUp, EV_PACKET_ME, t);
            }
            const bool ready = me.setTime();
            if (render && !ready) {
                push(t + 0.03, EV_FRAME_ME, 1); // the draw waits one look at the input
                break;
            }
            if (render) {
                cg.time      = me.serverTime;
                cg.frametime = me.serverTime - me.oldServerTime;
                ProcessSnapshots();
                if (cg.snap) {
                    FrameOut f = {};
                    CG_RP_BeginFrame();
                    cg.frameInterpolation =
                        cg.nextSnap ? ((float)(cg.time - cg.snap->serverTime) + (float)me.frac) / (cg.nextSnap->serverTime - cg.snap->serverTime) : 0;
                    f.moveWorld   = -g_worldTraces;
                    f.movePlayers = -g_playerTraces;
                    CG_PredictPlayerState();
                    f.moveWorld += g_worldTraces;
                    f.movePlayers += g_playerTraces;
                    VectorCopy(cg.predicted_player_state.origin, f.view);
                    CG_AddPredictedError(f.view);
                    centity_t *c = &cg_entities[1];
                    NetLerp(c);
                    f.stockYaw   = c->lerpAngles[YAW];
                    f.placeWorld = -g_worldTraces;
                    CG_RP_UpdateEntity(c);
                    f.placeWorld += g_worldTraces;
                    VectorCopy(c->lerpOrigin, f.drawn);
                    f.yaw   = c->lerpAngles[YAW];
                    {
                        // their pose: the lean and the legs are looked at
                        static refEntity_t model, posed;
                        const float        now  = c->currentState.bone_angles[RP_PELVIS_BONE][ROLL];
                        const float        next = c->interpolate ? c->nextState.bone_angles[RP_PELVIS_BONE][ROLL] : now;
                        memset(&model, 0, sizeof(model));
                        model.tiki = (dtiki_t *)&g_zero;
                        for (int i = 0; i < MAX_FRAMEINFOS; i++) {
                            model.frameInfo[i] = c->currentState.frameInfo[i];
                            // as cg_modelanim.c has it between two snapshots
                            const frameInfo_t &a = c->currentState.frameInfo[i], &b = c->nextState.frameInfo[i];
                            if (c->interpolate && a.weight > 0 && a.index == b.index && b.weight > 0) {
                                const float gap = RP_AnimTimeGap(b.time, a.time, cgi.Anim_Time(model.tiki, a.index), true);
                                model.frameInfo[i].time   = a.time + cg.frameInterpolation * gap;
                                model.frameInfo[i].weight = a.weight + cg.frameInterpolation * (b.weight - a.weight);
                            }
                        }
                        f.stockLean = (now + cg.frameInterpolation * (next - now)) / RP_LEAN_PELVIS;
                        const bool        own  = CG_RP_PoseModel(c, &model, &posed);
                        const refEntity_t &pose = own ? posed : model;
                        const int         slot = pose.frameInfo[1].weight > pose.frameInfo[0].weight;

                        f.lean   = own ? s_ents[1].poseShown[RPV_LEAN] : f.stockLean;
                        f.legs   = pose.frameInfo[slot].weight > 0.5f ? pose.frameInfo[slot].index : -1;
                        f.legsAt = pose.frameInfo[slot].time;
                    }
                    f.t     = t;
                    f.dt    = out.frames.empty() ? 0 : t - out.frames.back().t;
                    f.clock = me.serverTime + me.frac;
                    f.lead  = s_frameLead;
                    out.frames.push_back(f);
                }
                me.drawn();
                // the frame's work and the limiter's: a few hundredths of a ms
                double period = 1000.0 / cfg.fps;
                if (cfg.uneven > 0) {
                    period *= 1 + cfg.uneven * (2 * rng.u() - 1);
                    period = rng.u() < 0.01 ? 25 : std::max(period, 0.1);
                }
                push(t + (ev.a ? -0.03 : 0) + period + (cfg.fps > 500 ? (rng.u() - 0.5) * 0.4 * period : 0), EV_FRAME_ME);
            }
            // the next command's own frame, when no drawn one comes at its moment
            if (!me.first && !me.cmds.empty()) {
                const int    wait = me.cmds.back().c.serverTime + me.interval - (me.realtime + me.delta);
                const double at   = me.realtime + std::max(wait, 1) - me.offset + 0.004;
                if (at > t && at != tickAt) {
                    tickAt = at;
                    push(at, EV_TICK_ME);
                }
            }
            break;
        }
        }
    }

    // where a click on each frame's picture lands: the command that carries it
    // (half a step sooner in a step's first half: cl_movesubgrid), the server
    // frame it fires on
    // (at the picture's first moment; with g_click at any of the time it is on screen, as people do)
    size_t n = 0;
    Rng    clickRng(cfg.seed * 131 + 9);
    for (size_t i = 0; i < out.frames.size(); i++) {
        FrameOut    &f     = out.frames[i];
        const double later = g_click && i + 1 < out.frames.size() ? clickRng.u() * (out.frames[i + 1].t - f.t) : 0;
        while (n < me.cmds.size() && me.cmds[n].at <= f.t + later) {
            n++;
        }
        if (n >= me.cmds.size() || me.cmds[n].arrived < 0) {
            continue;
        }
        double at = me.cmds[n].arrived;
        if (n > 0 && f.clock + later - me.cmds[n - 1].c.serverTime < me.interval / 2) {
            at -= me.interval / 2;
        }
        auto it = std::lower_bound(ticks.begin(), ticks.end(), at, [](const Tick &a, double v) { return a.t < v; });
        if (it != ticks.end()) {
            VectorCopy(it->org, f.hit);
            VectorCopy(it->vel, f.hitVel);
            f.hitHeld = it->held;
            f.hitYaw  = it == ticks.begin() ? it->yaw : (it - 1)->yaw;
            f.hitLean = it == ticks.begin() ? it->lean : (it - 1)->lean;
            f.hasHit = true;
        }
    }
    out.cmds      = me.cmds;
    out.mePath    = bodies[0].path;
    out.otherPath = bodies[1].path;
    return out;
}

/*
==================
Measures
==================
*/

struct Result {
    double wobble;   // RMS of what is left of the relative position's error without its slow part, units
    double jump;     // the largest step of the relative position in one frame beyond the true one, units
    double jump99;
    double speed;    // RMS of the relative speed's error frame to frame, units a second
    double change;   // RMS of that error's change from one frame to the next, units a second
    double hit;      // share of clicks within 12 units
    double miss;     // mean distance, units
    double lag;      // a player who has held their keys for 600 ms: how far they are drawn behind where the shot finds them, units
    double turnMiss; // one who changed them in the last 300 ms before the shot: how far off, units
    int    frames;
    double ownWobble; // the local view's own part of the two
    double ownJump;
    double height;     // RMS of the other player's height's change from one frame's speed to the next, units a second
    double heightMiss; // mean distance of their height from the server's at the shot, units
};

static void PathAt(const std::vector<Body::At> &p, double time, vec3_t out)
{
    auto it = std::lower_bound(p.begin(), p.end(), time, [](const Body::At &a, double v) { return a.time < v; });
    if (it == p.begin() || it == p.end()) {
        VectorCopy(it == p.end() ? p.back().org : it->org, out);
        return;
    }
    const Body::At &b = *it, &a = *(it - 1);
    const double    f = (time - a.time) / std::max(1, b.time - a.time);
    for (int i = 0; i < 3; i++) {
        out[i] = (float)(a.org[i] + f * (b.org[i] - a.org[i]));
    }
}

static Result Measure(const Run &run, double skip = 4000, FILE *trace = NULL)
{
    Result              r = {};
    std::vector<size_t> use;
    for (size_t i = 1; i < run.frames.size(); i++) {
        if (run.frames[i].t > skip && run.frames[i].t < run.frames.back().t - 500) {
            use.push_back(i);
        }
    }
    const size_t n = use.size();
    if (!n) {
        return r;
    }

    // the true relative motion: both players' own paths, each at the moment nearest what was drawn
    auto offsetOf = [&](const std::vector<Body::At> &path, bool view) {
        double best = 1e30, at = 0;
        double lo = -400, hi = 400, step = 20;
        for (int pass = 0; pass < 4; pass++) {
            const double from = lo, to = hi;
            for (double c = from; c <= to; c += step) {
                double sum = 0;
                for (size_t j = 0; j < n; j += std::max<size_t>(1, n / 400)) {
                    const FrameOut &f = run.frames[use[j]];
                    vec3_t          p, d;
                    PathAt(path, f.t + c, p);
                    VectorSubtract(view ? f.view : f.drawn, p, d);
                    d[2] = 0;
                    sum += VectorLength(d);
                }
                if (sum < best) {
                    best = sum;
                    at   = c;
                }
            }
            lo = at - step;
            hi = at + step;
            step /= 8;
        }
        return at;
    };
    const double cMe = offsetOf(run.mePath, true), cHim = offsetOf(run.otherPath, false);

    std::vector<double> dx(n), dy(n), dz(n), t(n), ox(n), oy(n);
    for (size_t j = 0; j < n; j++) {
        const FrameOut &f = run.frames[use[j]];
        vec3_t          a, b;
        PathAt(run.mePath, f.t + cMe, a);
        PathAt(run.otherPath, f.t + cHim, b);
        dx[j] = (f.drawn[0] - f.view[0]) - (b[0] - a[0]);
        dy[j] = (f.drawn[1] - f.view[1]) - (b[1] - a[1]);
        dz[j] = (f.drawn[2] - f.view[2]) - (b[2] - a[2]);
        ox[j] = f.view[0] - a[0];
        oy[j] = f.view[1] - a[1];
        t[j]  = f.t;
    }
    // less its mean over the 250 ms around: an offset that stays isn't seen as shaking
    double sum = 0, vsum = 0;
    size_t lo = 0, hi = 0, count = 0, lagCount = 0, turnCount = 0;
    double sx = 0, sy = 0, sz = 0, sox = 0, soy = 0, osum = 0;
    std::vector<double> jumps;
    double              csum = 0, wasX = 0, wasY = 0, wasZ = 0, zsum = 0;
    for (size_t j = 0; j < n; j++) {
        while (hi < n && t[hi] <= t[j] + 125) {
            sx += dx[hi], sy += dy[hi], sz += dz[hi], sox += ox[hi], soy += oy[hi];
            hi++;
        }
        while (t[lo] < t[j] - 125) {
            sx -= dx[lo], sy -= dy[lo], sz -= dz[lo], sox -= ox[lo], soy -= oy[lo];
            lo++;
        }
        const double m  = (double)(hi - lo);
        const double hx = dx[j] - sx / m, hy = dy[j] - sy / m;
        sum += hx * hx + hy * hy;
        osum += (ox[j] - sox / m) * (ox[j] - sox / m) + (oy[j] - soy / m) * (oy[j] - soy / m);
        if (j) {
            const double jx = dx[j] - dx[j - 1], jy = dy[j] - dy[j - 1], step = sqrt(jx * jx + jy * jy);
            const double dt = (t[j] - t[j - 1]) * 0.001;
            jumps.push_back(step);
            r.ownJump = std::max(r.ownJump, (double)hypot(ox[j] - ox[j - 1], oy[j] - oy[j - 1]));
            vsum += step * step / (dt * dt);
            if (j > 1) {
                csum += (jx / dt - wasX) * (jx / dt - wasX) + (jy / dt - wasY) * (jy / dt - wasY);
            }
            const double jz = (run.frames[use[j]].drawn[2] - run.frames[use[j - 1]].drawn[2]) / dt;
            zsum += (jz - wasZ) * (jz - wasZ);
            wasZ = jz;
            wasX = jx / dt;
            wasY = jy / dt;
            if (trace) {
                const FrameOut &f = run.frames[use[j]];
                fprintf(trace, "%.3f\t%.3f\t%.4f\t%.4f\t%.4f\t%.4f\t%.4f\t%.4f\t%.3f\t%.3f\t%.3f\t%.3f\n", f.t, f.dt, dx[j], dy[j], dz[j], hx, hy, step, f.lead, f.clock - f.t, f.drawn[0], f.drawn[2]);
            }
        }
        const FrameOut &f = run.frames[use[j]];
        if (f.hasHit) {
            const double ex = f.drawn[0] - f.hit[0], ey = f.drawn[1] - f.hit[1], e = sqrt(ex * ex + ey * ey);
            r.hit += e <= 12;
            r.miss += e;
            r.heightMiss += fabs(f.drawn[2] - f.hit[2]);
            const double v = hypot(f.hitVel[0], f.hitVel[1]);
            if (f.hitHeld >= 600 && v > 50) {
                r.lag -= (ex * f.hitVel[0] + ey * f.hitVel[1]) / v;
                lagCount++;
            } else if (f.hitHeld < 300) {
                r.turnMiss += e;
                turnCount++;
            }
            count++;
        }
    }
    r.wobble = sqrt(sum / n);
    r.ownWobble = sqrt(osum / n);
    r.speed  = sqrt(vsum / jumps.size());
    r.change = sqrt(csum / jumps.size());
    r.height = sqrt(zsum / jumps.size());
    r.jump   = *std::max_element(jumps.begin(), jumps.end());
    std::nth_element(jumps.begin(), jumps.begin() + jumps.size() * 99 / 100, jumps.end());
    r.jump99 = jumps[jumps.size() * 99 / 100];
    r.hit /= std::max<size_t>(1, count);
    r.miss /= std::max<size_t>(1, count);
    r.heightMiss /= std::max<size_t>(1, count);
    r.lag /= std::max<size_t>(1, lagCount);
    r.turnMiss /= std::max<size_t>(1, turnCount);
    r.frames = (int)n;
    return r;
}

/*
==================
Scenarios
==================
*/

static void SetWorld(const char *name)
{
    const vec3_t lo = {-100000, -100000, -64}, hi = {100000, 100000, 0};
    g_world.clear();
    g_world.push_back(BoxBrush(lo, hi));
    g_waterTop = -100000;
    if (!strcmp(name, "stairs") || !strcmp(name, "low stairs")) {
        // flights of 16 steps, 8 high and 16 deep, up and down again, every 1000 units;
        // low: under a ceiling 120 units above every step, where there is room for the
        // server's step up only at the riser itself
        for (int f = 0; f < 12; f++) {
            for (int s = 0; s < 16; s++) {
                const vec3_t a = {1500.0f + f * 1000 + s * 16, -1000, 0};
                const vec3_t b = {1500.0f + f * 1000 + 768 - s * 16, 1000, 8.0f * (s + 1)};
                g_world.push_back(BoxBrush(a, b));
                if (name[0] == 'l') {
                    const vec3_t c = {a[0], -1000, b[2] + 120}, d = {a[0] + 16, 1000, 400};
                    const vec3_t e = {b[0] - 16, -1000, b[2] + 120}, g = {b[0], 1000, 400};
                    g_world.push_back(BoxBrush(c, d));
                    g_world.push_back(BoxBrush(e, g));
                }
            }
        }
    } else if (!strcmp(name, "ramps") || !strcmp(name, "waves")) {
        // up 90 units at 35 degrees, along 200, down again, every 1100 units;
        // waves: up 30 at 30 degrees and down again, one after the other
        const bool  waves = name[0] == 'w';
        const float deg = waves ? 30 : 35, high = waves ? 30 : 90, along = waves ? 0.01f : 200;
        const float n = cosf(deg * M_PI / 180), m = sinf(deg * M_PI / 180), run = high * n / m;
        for (int f = 0; f < (waves ? 80 : 14); f++) {
            const vec3_t a = {700 + f * (waves ? 2 * run : 1100), -3000, 0}, b = {a[0] + 2 * run + along, 3000, high};
            Brush        r = BoxBrush(a, b);
            r.push_back({{-m, 0, n}, -m * a[0]});
            r.push_back({{m, 0, n}, m * b[0]});
            g_world.push_back(r);
        }
    } else if (!strcmp(name, "tight stairs")) {
        // steps 12 high and 16 deep with 128 units over each: just room for the server's step
        for (int f = 0; f < 12; f++) {
            for (int s = 0; s < 10; s++) {
                const float  x = 1500.0f + f * 1000, down = x + 416, top = 12.0f * (s + 1);
                const vec3_t a = {x + s * 16, -1000, 0}, b = {down + (10 - s) * 16, 1000, top};
                const vec3_t c = {a[0], -1000, top + 128}, d = {a[0] + 16, 1000, 2000};
                const vec3_t e = {b[0] - 16, -1000, top + 128}, g = {b[0], 1000, 2000};
                g_world.push_back(BoxBrush(a, b));
                g_world.push_back(BoxBrush(c, d));
                g_world.push_back(BoxBrush(e, g));
            }
        }
    } else if (!strcmp(name, "wall")) {
        const vec3_t a = {-100000, -200, 0}, b = {100000, -90, 200};
        g_world.push_back(BoxBrush(a, b));
    } else if (!strcmp(name, "beside")) {
        const vec3_t a = {15.125f, -1000, 0}, b = {200, 1000, 48};
        g_world.push_back(BoxBrush(a, b));
    } else if (!strcmp(name, "stream")) {
        // up over dams of steps, down into water to the waist between them
        g_waterTop = 50;
        for (int f = 0; f < 12; f++) {
            for (int s = 0; s < 6; s++) {
                const vec3_t a = {1000.0f + f * 700 + s * 24, -1000, 0};
                const vec3_t b = {1000.0f + f * 700 + 440 - s * 24, 1000, 12.0f * (s + 1)};
                g_world.push_back(BoxBrush(a, b));
            }
        }
    } else if (!strcmp(name, "crates")) {
        for (int i = 0; i < 20; i++) {
            const vec3_t a = {1000.0f + i * 500, -1000, 0}, b = {1150.0f + i * 500, 1000, 40};
            g_world.push_back(BoxBrush(a, b));
        }
    } else if (!strcmp(name, "gap")) {
        // too wide: they fall past the edge of the other side
        const vec3_t a = {-100000, -100000, 0}, b = {1500, 100000, 200}, c = {1650, -100000, 0}, d = {100000, 100000, 165};
        g_world.push_back(BoxBrush(a, b));
        g_world.push_back(BoxBrush(c, d));
    }
}

static Config Scenario(const char *name, int seed)
{
    Config c;
    c.name = name;
    c.seed = seed;
    if (!strcmp(name, "straight") || !strcmp(name, "stairs") || !strcmp(name, "low stairs")
        || !strcmp(name, "stream")) {
        c.me = c.other = [](double t) { Keys k; k.f = t > 1500 ? 127 : 0; return k; };
    } else if (!strcmp(name, "crates")) {
        // runs into crates and jumps until they are on them
        c.me    = [](double) { return Keys(); };
        c.other = [](double t) { Keys k; k.f = t > 1500 ? 127 : 0; k.jump = fmod(t, 900) < 60; return k; };
    } else if (!strcmp(name, "beside")) {
        // jumps on the spot, to look over it
        c.apart = 60;
        c.me    = [](double) { return Keys(); };
        c.other = [](double t) { Keys k; k.jump = fmod(t, 900) < 60; return k; };
    } else if (!strcmp(name, "gap")) {
        c.height = 200;
        c.other = [](double t) { Keys k; k.f = t > 1500 ? 127 : 0; return k; };
        c.me    = [](double) { return Keys(); };
    } else if (!strcmp(name, "follow")) {
        // close behind them, the view's prediction ahead of where the snapshots have them
        c.apart = 5;
        c.ahead = 50;
        c.me = c.other = [](double t) { Keys k; k.f = t > 1500 ? 127 : 0; return k; };
    } else if (!strcmp(name, "bump")) {
        // forward and back past one who stands in the way, a little off the middle
        c.apart = 9;
        c.ahead = 300;
        c.me    = [](double t) { Keys k; k.f = t > 1500 ? (fmod(t - 1500, 6000) < 3000 ? 127 : -127) : 0; return k; };
        c.other = [](double) { return Keys(); };
    } else if (!strcmp(name, "meet")) {
        // running back and forth against each other
        c.apart = 9;
        c.ahead = 600;
        c.me    = [](double t) { Keys k; k.f = t > 1500 ? (fmod(t - 1500, 6000) < 3000 ? 127 : -127) : 0; return k; };
        c.other = [](double t) { Keys k; k.f = t > 1500 ? (fmod(t - 1500, 6000) < 3000 ? -127 : 127) : 0; return k; };
    } else if (!strcmp(name, "wall")) {
        // the other one runs along a wall and keeps pushing into it
        c.apart = 74;
        c.me    = [](double t) { Keys k; k.f = t > 1500 ? 127 : 0; return k; };
        c.other = [](double t) { Keys k; k.f = t > 1500 ? 127 : 0; k.yaw = -20; return k; };
    } else if (!strcmp(name, "touch")) {
        // shoulder to shoulder, the other one leaning into us a little
        c.apart = 30.5;
        c.me    = [](double t) { Keys k; k.f = t > 1500 ? 127 : 0; return k; };
        c.other = [](double t) { Keys k; k.f = t > 1500 ? 127 : 0; k.yaw = 1.5f; return k; };
    } else if (!strcmp(name, "strafe")) {
        c.me = c.other = [](double t) { Keys k; k.r = t > 1500 ? ((int)(t / 1700) & 1 ? 127 : -127) : 0; return k; };
    } else if (!strcmp(name, "turn")) {
        c.me = c.other = [](double t) { Keys k; k.f = t > 1500 ? 127 : 0; k.yaw = 60.0f * (float)sin(t / 700.0); return k; };
    } else if (!strcmp(name, "lean")) {
        // standing, leaning out to one side and the other
        c.other = [](double t) { Keys k; k.lean = t > 1500 && fmod(t, 1400) < 900 ? ((int)(t / 1400) & 1 ? 1 : -1) : 0; return k; };
        c.me    = [](double) { return Keys(); };
    } else if (!strcmp(name, "stop")) {
        auto go = [](double t) { Keys k; k.f = t > 1500 && fmod(t, 1600) < 1000 ? 127 : 0; return k; };
        c.me    = go;
        c.other = [go](double t) { return go(t - 180); };
    } else if (!strcmp(name, "juke")) {
        // an enemy dodging: left and right for 200 to 700 ms, now and then forward, the view turning a little
        c.apart = 400;
        c.enemy = true;
        c.me    = [](double) { return Keys(); };
        std::vector<double> at;
        std::vector<Keys>   what;
        Rng                 rng(seed * 101 + 4242);
        int                 side = 127;
        for (double when = 1500; when < 400000; when += 200 + rng.u() * 500) {
            Keys k;
            k.r   = side;
            k.f   = rng.u() < 0.35 ? 127 : 0;
            k.yaw = (float)(rng.u() * 60 - 30);
            side  = -side;
            at.push_back(when);
            what.push_back(k);
        }
        c.other = [at, what](double t) {
            const size_t i = std::upper_bound(at.begin(), at.end(), t) - at.begin();
            return i ? what[i - 1] : Keys();
        };
    }
    return c;
}

// another connection in every run, as players have them: no one beat of packets against server frames
static void Mix(Config &c)
{
    static const int    packets[] = {30, 30, 30, 60, 100, 100, 125};
    static const double rates[]   = {60, 85, 85, 125, 125, 125, 240};
    Rng                 rng(c.seed * 977 + 5);

    c.otherPackets = packets[(int)(rng.u() * 7)];
    c.otherFps     = rates[(int)(rng.u() * 7)] * (0.97 + 0.06 * rng.u());
    c.otherPing    = 25 + 100 * rng.u();
    c.otherJitter  = 1 + 8 * rng.u() * rng.u();
    c.otherLoss    = 0.01 * rng.u();
    c.pingOff      = 24 * rng.u() - 12;
}

/*
==================
The checks
==================
*/

static int g_failures;

static void Expect(bool ok, const char *name, double ping, double fps, const char *what, double value, double limit)
{
    if (!ok) {
        fprintf(stderr, "FAIL: %s, %.0f ms, %.0f fps: %s %.3f, limit %.3f\n", name, ping, fps, what, value, limit);
        g_failures++;
    }
}

// how far off shots are, over eight runs with eight connections
static Result Shots(const char *name, double ping)
{
    Result sum = {};
    for (int seed = 1; seed <= 8; seed++) {
        Config c = Scenario(name, seed);
        Mix(c);
        SetWorld(name);
        c.apart        = std::max(c.apart, 100.0); // our own way free
        c.ping         = ping;
        c.seconds      = 24;
        const Result r = Measure(Simulate(c));
        sum.lag += r.lag / 8;
        sum.turnMiss += r.turnMiss / 8;
        sum.miss += r.miss / 8;
    }
    return sum;
}

// The limits lie between what is drawn now and what was before 2026-12-22 (in brackets: at 150 ms, three runs)
static void Check()
{
    // Our entity and the private player state can disagree. Use the entity once, including
    // its exclusions, and fall back to player state only when the entity is missing.
    {
        static snapshot_t snap;
        entityState_t     target = {};
        entityState_t    &us = snap.entities[0];
        target.number = 1;
        target.eFlags = EF_ALLIES;
        us.eType = ET_PLAYER;
        us.solid = 1;
        us.netorigin[0] = 100;
        snap.ps.origin[0] = 50;
        snap.ps.stats[STAT_TEAM] = TEAM_AXIS;
        snap.ps.stats[STAT_HEALTH] = 100;
        auto checkFoe = [&](const char *what, float expected) {
            rpObs_t o = {};
            CG_RP_Look(&snap, &target, &o);
            const float x = o.foe.there ? o.foe.at[0] : 0;
            Expect(x == expected, "look", 0, 0, what, x, expected);
        };
        snap.numEntities = 1;
        checkFoe("one local entity", 100);
        for (int flags : {EF_DEAD, EF_CLIMBWALL, EF_PLAYER_ARTILLERY}) {
            us.eFlags = flags;
            checkFoe("inactive entity", 0);
        }
        us.eFlags = us.solid = 0;
        checkFoe("non-solid entity", 0);
        snap.numEntities = 0;
        checkFoe("missing entity", 50);
        snap.ps.stats[STAT_HEALTH] = 0;
        checkFoe("dead", 0);
        snap.ps.stats[STAT_HEALTH] = 100;
        snap.ps.pm_type = PM_CLIMBWALL;
        checkFoe("ladder", 0);
        snap.ps.pm_type = PM_NORMAL;
        for (int flag : {PMF_SPECTATING, PMF_TURRET}) {
            snap.ps.pm_flags = flag;
            checkFoe("inactive player state", 0);
        }
    }

    struct Limit {
        const char *name;
        double      wobble; // of the other player beside the view, units
        double      change; // of their speed from frame to frame at 240 frames a second
        double      jump99; // a frame's step beyond the true one at 60 frames a second
    };
    static const Limit limits[] = {
        {"straight", 0.35, 25, 1.0}, // [0.55, 42, 1.8]
        {"touch", 0.35, 25, 1.0},    // [0.53, 41, 1.7]
        {"follow", 0.35, 25, 1.0},   // [1.9, 111, 3.4: our own view ran into them]
        {"wall", 0.25, 23, 0.8},     // [0.40, 32, 1.3]
        {"stairs", 0.35, 25, 1.0},   // [0.55, 42, 1.8]
        {"low stairs", 0.35, 25, 1.0},
        {"turn", 0.50, 50, 1.75},    // [2.1, 877, 2.2]
        {"strafe", 4.00, 130, 12.0}, // [6.2, 1553, 29]
    };

    for (const Limit &l : limits) {
        for (double ping : {50.0, 150.0}) {
            for (double fps : {60.0, 240.0}) {
                Config c = Scenario(l.name, 1);
                SetWorld(l.name);
                c.ping         = ping;
                c.fps          = fps;
                const Result r = Measure(Simulate(c));
                Expect(r.wobble < l.wobble, l.name, ping, fps, "the other player shakes by", r.wobble, l.wobble);
                if (fps == 240) {
                    Expect(r.change < l.change, l.name, ping, fps, "their speed changes by", r.change, l.change);
                } else {
                    Expect(r.jump99 < l.jump99, l.name, ping, fps, "they step by", r.jump99, l.jump99);
                }
                // the client's own clock steps by a ms or two at a snapshot: 0.25 and 0.6 units
                Expect(r.ownWobble < 0.35, l.name, ping, fps, "our own view shakes by", r.ownWobble, 0.35);
                Expect(r.ownJump < 2, l.name, ping, fps, "our own view jumps by", r.ownJump, 2);
                if (!strcmp(l.name, "stairs") && ping == 150 && fps == 240) {
                    Expect(r.height < 35, l.name, ping, fps, "their height's speed changes by", r.height, 35); // [50]
                }
            }
        }
    }
    // frames of uneven length, as an uncapped game's are, and now and then a long one: as even as with even frames.
    // (The code before had a runner step by up to 7 units: it took each frame for as long as the one before)
    for (double ping : {50.0, 150.0}) {
        for (double fps : {240.0, 700.0}) {
            Config c = Scenario("straight", 1);
            SetWorld("straight");
            c.ping         = ping;
            c.fps          = fps;
            c.uneven       = 0.8;
            const Result r = Measure(Simulate(c));
            Expect(r.wobble < 0.15, "straight, uneven frames", ping, fps, "the other player shakes by", r.wobble, 0.15); // [0.58]
            Expect(r.jump < 1.2, "straight, uneven frames", ping, fps, "they jump by", r.jump, 1.2);                    // [6.7]
        }
    }
    // past 320 ms of lead too (250 and 300 ms of ping): the paths ended there and held the runner still for the rest of each snapshot
    for (double ping : {250.0, 300.0}) {
        Config c = Scenario("straight", 1);
        SetWorld("straight");
        c.ping         = ping;
        c.fps          = 240;
        c.uneven       = 0.8;
        const Result r = Measure(Simulate(c));
        Expect(r.wobble < 0.15, "straight, high ping", ping, 240, "the other player shakes by", r.wobble, 0.15); // [1.43, 2.09]
        Expect(r.jump < 1.2, "straight, high ping", ping, 240, "they jump by", r.jump, 1.2);                    // [3.15, 6.00]
        Expect(r.hit > 0.85, "straight, high ping", ping, 240, "clicks within 12 units", r.hit, 0.85);          // [0.98, 0.15]
    }
    // the way they face and their lean: nearer to the server's than stock's, and moving about as evenly
    for (const char *name : {"turn", "lean"}) {
        const bool lean = !strcmp(name, "lean");
        for (double ping : {50.0, 150.0}) {
            for (double uneven : {0.0, 0.8}) {
                Config c = Scenario(name, 1);
                SetWorld(name);
                c.ping   = ping;
                c.fps    = 240;
                c.uneven = uneven;
                const Run run = Simulate(c);
                double    off[2] = {}, kink[2] = {}, speed[2] = {}, n = 0;
                for (size_t i = 1; i < run.frames.size(); i++) {
                    const FrameOut &f = run.frames[i], &g = run.frames[i - 1];
                    if (f.t < 4000 || !f.hasHit) {
                        continue;
                    }
                    const double now[2] = {lean ? f.lean : f.yaw, lean ? f.stockLean : f.stockYaw};
                    const double was[2] = {lean ? g.lean : g.yaw, lean ? g.stockLean : g.stockYaw};
                    n++;
                    for (int k = 0; k < 2; k++) {
                        const double s = AngleSubtract((float)now[k], (float)was[k]) / f.dt;
                        off[k] += fabs(AngleSubtract((float)now[k], (float)(lean ? f.hitLean : f.hitYaw)));
                        kink[k] += (s - speed[k]) * (s - speed[k]);
                        speed[k] = s;
                    }
                }
                Expect(off[0] < 0.75 * off[1], name, ping, 240, "they are drawn off by (degrees)", off[0] / n, 0.75 * off[1] / n);
                // from one frame to the next, degrees a second: the turn no more than stock's; the lean, which is
                // run on by its own rule, between what one stage of 30 ms gave [62, 94] and now
                const double most = lean ? (ping < 100 ? 52 : 75) : 1050 * sqrt(kink[1] / n);
                Expect(1000 * sqrt(kink[0] / n) < most, name, ping, 240, "their turn or lean changes its speed by", 1000 * sqrt(kink[0] / n), most);
            }
        }
    }
    // up a ladder: at the height the shot meets them, that after the server frame before the one that acks it
    for (double ping : {50.0, 150.0}) {
        Config c = Scenario("lean", 1);
        SetWorld("straight");
        c.ping    = ping;
        c.fps     = 240;
        c.uneven  = 0.8;
        c.seconds = 12;
        c.climbs  = 4000;
        const Run run = Simulate(c);
        double    off = 0, most = 0;
        int       n = 0;
        for (size_t i = 1; i < run.frames.size(); i++) {
            const FrameOut &f = run.frames[i], &g = run.frames[i - 1];
            const double    at = f.clock + f.lead - FRAME; // the server's time then
            const int       a = (int)floor((at - 4000) / FRAME);
            if (a < 4 || a + 1 >= (int)g_climb.size() || a > 92) {
                continue;
            }
            const double u = (at - 4000) / FRAME - a;
            off += fabs(f.drawn[2] - g_climb[a].second - u * (g_climb[a + 1].second - g_climb[a].second));
            most = std::max(most, fabs(f.drawn[2] - g.drawn[2]) - 0.6 * f.dt);
            n++;
        }
        Expect(n > 500 && off / n < 1, "up a ladder", ping, 240, "their height is off by", off / n, 1); // [7, 15: stock's place]
        Expect(most < 1, "up a ladder", ping, 240, "they jump by", most, 1);
    }
    // over ramps: sideways a runner has 0.82 of their speed on them (PM_WalkMove clips it to
    // the ground), from the foot on and not only from the next snapshot; and over one after
    // the other, where the speed isn't back at the top before the next takes it
    const struct {
        const char *name;
        double      ping, limit;
    } slopes[] = {
        {"ramps", 50, 0.42},  // [0.75 with their speed at the snapshot all the way; 0.84 before 2026-12-22]
        {"ramps", 100, 0.42}, // [1.04; 1.04]
        {"ramps", 150, 0.42}, // [1.30; 1.24]
        {"waves", 50, 0.50},  // [0.65; 0.60]
        {"waves", 100, 0.60}, // [0.95; 0.67, 1.5 with the speed back at once]
        {"waves", 150, 0.70}, // [1.30; 0.76]
        {"tight stairs", 50, 2.4},  // [2.81; 2.40] the server's player stumbles there
        {"tight stairs", 100, 3.4}, // [4.07; 3.47]
        {"tight stairs", 150, 4.2}, // [5.25; 4.52]
    };
    for (const auto &l : slopes) {
        double wobble = 0;
        for (int seed = 1; seed <= 4; seed++) {
            Config c = Scenario("straight", seed);
            SetWorld(l.name);
            c.ping  = l.ping;
            c.fps   = 240;
            c.me    = [](double) { return Keys(); };
            c.other = l.name[0] == 't' ? +[](double t) { Keys k; k.f = t > 1500 ? 127 : 0; return k; }
                                       : +[](double t) { Keys k; k.f = t > 1500 ? 127 : 0; k.yaw = 10; return k; };
            wobble += Measure(Simulate(c)).wobble / 4;
        }
        Expect(wobble < l.limit, l.name, l.ping, 240, "the other player shakes by", wobble, l.limit);
    }
    // the way over waves is continuous: a move a quarter unit longer ends that much further on. (Where
    // it began and ended at the same height by chance it was taken for level, and jumped by 10 units)
    {
        double worst = 0;
        for (int i = 0; i < 24; i++) {
            Config c = Scenario("straight", 1);
            SetWorld("waves");
            c.fps     = 125;
            c.seconds = 5 + i * 0.13;
            Simulate(c);
            rpEnt_t          &e = s_ents[1];
            const rpRecord_t *r = RP_Newest(&e.rp);
            vec3_t            was = {}, at;
            if (!r || r->air) {
                continue;
            }
            s_place = 1;
            for (int n = 0; n < 320; n++) {
                const float to[2] = {n * 0.25f, 0};
                CG_RP_Place(&e, r, to, to[0] / 262 * 1000 + 1, 1, at, NULL);
                if (n) {
                    worst = std::max(worst, fabs(at[0] - was[0] - 0.25));
                }
                VectorCopy(at, was);
            }
        }
        Expect(worst < 1, "waves", 0, 0, "the place jumps by", worst, 1); // [10.8]
    }
    // a bot, moved by the server itself once a frame, that turns by exactly 6 degrees each: known by
    // three of them, and on along its circle
    for (double ping : {50.0, 100.0, 150.0}) {
        double miss = 0;
        for (int seed = 1; seed <= 3; seed++) {
            Config c = Scenario("straight", seed);
            SetWorld("straight");
            c.ping  = ping;
            c.fps   = 240;
            c.me    = [](double) { return Keys(); };
            c.otherFps      = 20;
            c.otherPackets  = 20;
            c.otherInterval = 50;
            c.otherPing = c.otherJitter = c.otherLoss = 0;
            c.other = [](double t) { Keys k; k.f = t > 1500 ? 127 : 0; k.yaw = (float)fmod(floor(t / 50) * 6, 360); return k; };
            miss += Measure(Simulate(c)).miss / 3;
        }
        const double limit = ping < 75 ? 4.3 : ping < 125 ? 5.2 : 6.5; // [4.8, 6.9, 10.3 as a person]
        Expect(miss < limit, "round in a circle", ping, 240, "they are off by", miss, limit);
    }
    // one who runs dead straight and stops at once, again and again: nobody can know before the snapshot with the
    // stop is here, but they are drawn no further past it than by the code before 2026-12-22
    for (double ping : {150.0, 200.0, 250.0}) {
        double off = 0, frames = 0;
        for (int run : {500, 1500, 4000}) {
            for (int seed = 1; seed <= 6; seed++) {
                Config c = Scenario("straight", seed);
                double was = 0, stopped = -1e9;
                SetWorld("straight");
                c.ping      = ping;
                c.seconds   = 22;
                c.otherPing = 30 + 6 * seed;
                c.me        = [](double) { return Keys(); };
                c.other     = [run](double t) { Keys k; k.f = t > 1500 && fmod(t, run + 1500) < run ? 127 : 0; return k; };
                for (const auto &f : Simulate(c).frames) {
                    if (f.t < 4000 || f.t > c.seconds * 1000 - 1200) {
                        continue;
                    }
                    const double speed = hypot(f.hitVel[0], f.hitVel[1]);
                    stopped = was > 100 && speed < 100 ? f.t : stopped;
                    was     = speed;
                    if (f.t - stopped < 350) {
                        off += fabs(f.drawn[0] - f.hit[0]);
                        frames++;
                    }
                }
            }
        }
        const double limit = ping < 175 ? 4.15 : ping < 225 ? 8.25 : 12.65; // [4.02, 8.10, 12.48 before; without RP_Hold 14.1 at 250]
        Expect(off / frames < limit, "stops at once", ping, 125, "after it they are off by", off / frames, limit);
    }
    // one who runs and stops to a beat is put off once by every start and stop, out and back: nobody can know them.
    // What goes back and forth beyond that is shaking: who slid out was moved on by what they may do next, and back
    double shaken = 0, beats = 0;
    for (int seed = 1; seed <= 12; seed++) {
        Config c = Scenario("stop", seed);
        double way = 0, first = 0, last = 0, high = 0, low = 0;
        int    beat = 0;
        SetWorld("stop");
        c.ping    = 200;
        c.fps     = 240;
        c.seconds = 16;
        c.me      = [](double) { return Keys(); };
        const Run run = Simulate(c);
        for (const auto &f : run.frames) {
            const int now = (int)((f.t - 650) / 1600); // from the middle of one run to that of the next
            vec3_t    at;
            PathAt(run.otherPath, f.t + f.lead, at);
            const double off = f.drawn[0] - at[0];
            if (now != beat) {
                if (beat > 2) {
                    shaken += way - (high - first) - (high - low) - (last - low);
                    beats++;
                }
                beat  = now;
                way   = 0;
                first = last = high = low = off;
            }
            way += fabs(off - last);
            last = off;
            high = std::max(high, off);
            low  = std::min(low, off);
        }
    }
    Expect(shaken / beats < 4.4, "runs and stops to a beat", 200, 240, "they shake by", shaken / beats, 4.4); // [3.73 before 2026-12-24, 4.79 with the slide drawn on]
    // one who jumps, runs on and stops at once: their keys aren't seen in the air, but how long they have run since is
    g_gameJump = 1;
    for (double ping : {150.0, 200.0}) {
        double off = 0, frames = 0;
        for (int run : {800, 3000}) {
            for (int seed = 1; seed <= 6; seed++) {
                Config c = Scenario("straight", seed);
                double was = 0, stopped = -1e9;
                SetWorld("straight");
                c.ping      = ping;
                c.seconds   = 26;
                c.otherPing = 30 + 6 * seed;
                c.me        = [](double) { return Keys(); };
                c.other     = [run](double t) {
                    Keys         k;
                    const double at = fmod(t, run + 2800);
                    k.f    = t > 1500 && at < 1300 + run ? 127 : 0;
                    k.jump = t > 1500 && at > 400 && at < 460;
                    return k;
                };
                for (const auto &f : Simulate(c).frames) {
                    if (f.t < 4000 || f.t > c.seconds * 1000 - 1200) {
                        continue;
                    }
                    const double speed = hypot(f.hitVel[0], f.hitVel[1]);
                    stopped = was > 100 && speed < 100 && fmod(f.t + ping + 90, run + 2800) > 1230 + run ? f.t : stopped;
                    was     = speed;
                    if (f.t - stopped < 350) {
                        off += fabs(f.drawn[0] - f.hit[0]);
                        frames++;
                    }
                }
            }
        }
        const double limit = ping < 175 ? 3.90 : 7.95; // [3.81, 7.82 before 2026-12-22; 4.39, 8.95 when how long they had run was forgotten]
        Expect(off / frames < limit, "stops after a jump", ping, 125, "after it they are off by", off / frames, limit);
    }
    g_gameJump = 0;
    // one who slides along a wall they push into, and one who swings their view from side to side: no further off
    // than by the code before 2026-12-22, at any ping
    const struct {
        const char *name;
        double      ping, miss;
    } sliding[] = {
        {"wall", 150, 2.80}, {"wall", 200, 2.80}, {"wall", 250, 2.80}, // [2.75 before; 3.9 at 250 when a run ended earlier for them too]
        {"turn", 150, 4.60}, {"turn", 200, 5.80}, {"turn", 250, 8.50}, // [4.52, 5.77, 8.46 before; without RP_SteadyTurn 4.8, 6.0, 8.5]
    };
    for (const auto &s : sliding) {
        double miss = 0;
        for (int seed = 1; seed <= 4; seed++) {
            Config c = Scenario(s.name, seed);
            SetWorld(s.name);
            c.ping = s.ping;
            miss += Measure(Simulate(c)).miss / 4;
        }
        Expect(miss < s.miss, s.name, s.ping, 125, "over four connections they are off by", miss, s.miss);
    }
    // what counts as a wall on somebody's way: not a staircase
    {
        const vec3_t mins = {-15, -15, RP_STEPSIZE + 1}, maxs = {15, 15, 80}, from = {1400, 0, 0.125f};
        const vec3_t on = {200, 0, 0}, aside = {0, -200, 0};
        SetWorld("stairs");
        Expect(CG_RP_WallNear(from, on, mins, maxs) == 0, "a staircase", 0, 0, "is a wall", CG_RP_WallNear(from, on, mins, maxs), 0);
        // and down it (from x 2028 on) under a ceiling 120 units above every step
        const vec3_t top = {2000, 0, 128.125f};
        for (int s = -4; s < 16; s++) {
            const float  floor = 8.0f * std::min(16, 15 - s);
            const vec3_t a = {2028.0f + s * 16, -1000, floor + 120}, b = {a[0] + 16, 1000, 400};
            g_world.push_back(BoxBrush(a, b));
        }
        Expect(CG_RP_WallNear(top, on, mins, maxs) == 0, "stairs down under a ceiling", 0, 0, "are a wall", CG_RP_WallNear(top, on, mins, maxs), 0);
        SetWorld("wall");
        const float nearWall = CG_RP_WallNear(from, aside, mins, maxs);
        Expect(fabs(nearWall - (1 - 75 / 200.0)) < 0.01, "a wall 75 units away", 0, 0, "is that near", nearWall, 1 - 75 / 200.0);
        Expect(CG_RP_WallNear(from, on, mins, maxs) == 0, "along the wall", 0, 0, "there is one", 1, 0);
    }
    // a runner who grabs a ladder: over to it with no step, though the server puts them there at once
    {
        Config c = Scenario("straight", 1);
        SetWorld("straight");
        c.ping    = 100;
        c.fps     = 240;
        c.seconds = 9;
        c.climbs  = 7000;
        const Run run = Simulate(c);
        double    most = 0;
        for (size_t i = 1; i < run.frames.size(); i++) {
            const FrameOut &f = run.frames[i], &g = run.frames[i - 1];
            if (f.t > 6000 && f.t < 8000) {
                most = std::max(most, hypot(f.drawn[0] - g.drawn[0], f.drawn[1] - g.drawn[1]) - 0.3 * f.dt);
            }
        }
        Expect(most < 14, "grabs a ladder", 100, 240, "they step by", most, 14); // [32 with no fade there]
    }
    // through water to the waist and out of it again: predicted there too, at the speed it leaves them
    for (double ping : {50.0, 150.0}) {
        Config c = Scenario("stream", 1);
        SetWorld("stream");
        c.ping         = ping;
        c.fps          = 240;
        c.seconds      = 40;
        const Result r = Measure(Simulate(c));
        Expect(r.miss < 4, "stream", ping, 240, "shots are off by", r.miss, 4);                              // [3.7, 11.3]
        Expect(r.jump < (ping > 100 ? 12 : 5), "stream", ping, 240, "they jump by", r.jump, ping > 100 ? 12 : 5); // [12, 32]
    }
    // onto crates, on the spot beside one and past the edge of a gap: at the height they get to
    for (const char *name : {"crates", "beside", "gap"}) {
        for (double ping : {50.0, 150.0}) {
            Config c = Scenario(name, 1);
            SetWorld(name);
            c.ping    = ping;
            c.fps     = 240;
            c.seconds = !strcmp(name, "gap") ? 8 : 20;
            const Run run = Simulate(c);
            double    off = 0, farOff = 0;
            int       n = 0;
            for (const FrameOut &f : run.frames) {
                if (f.hasHit && f.t > 3000) {
                    const double dz = fabs(f.drawn[2] - f.hit[2]);
                    off += dz;
                    farOff += dz > 12;
                    n++;
                }
            }
            if (!strcmp(name, "gap")) {
                Expect(farOff / n < 0.006, name, ping, 240, "more than 12 units too high or low, a share of", farOff / n, 0.006); // [0.018, 0.019]
            } else {
                // [crates 7.0, 2.4; beside, with any wall they touch taken for one they get onto: 9.5, 3.5]
                const double limit = !strcmp(name, "beside") ? (ping > 100 ? 6.5 : 2.7) : (ping > 100 ? 5.6 : 2.1);
                Expect(off / n < limit, name, ping, 240, "their height is off by", off / n, limit);
            }
        }
    }
    // a runner who dies: from ahead of them to where they fell with no step, and there in the end
    for (double ping : {50.0, 150.0}) {
        for (double uneven : {0.0, 0.8}) {
            Config c = Scenario("straight", 1);
            SetWorld("straight");
            c.ping    = ping;
            c.fps     = 240;
            c.uneven  = uneven;
            c.seconds = 9;
            c.dies    = 7000;
            const Run run = Simulate(c);
            double    most = 0, stride = 0;
            for (size_t i = 1; i < run.frames.size(); i++) {
                const FrameOut &f = run.frames[i], &g = run.frames[i - 1];
                if (f.t > 4000) {
                    most = std::max(most, hypot(f.drawn[0] - g.drawn[0], f.drawn[1] - g.drawn[1]) - 0.5 * f.dt);
                    if (f.legs >= 0 && f.legs == g.legs) {
                        const double gap = RP_AnimTimeGap(f.legsAt, g.legsAt, cgi.Anim_Time(NULL, f.legs), true);
                        stride = std::max(stride, fabs(gap * 1000 - f.dt) - 2 * f.dt);
                    }
                }
            }
            const FrameOut &last = run.frames.back();
            Expect(most < 3, "a runner dies", ping, 240, "they step by", most, 3); // [25 and 50]
            Expect(stride < 30, "a runner dies", ping, 240, "their legs step by (ms)", stride, 30); // [80 to 183]
            Expect(hypot(last.drawn[0] - g_deadAt[0], last.drawn[1] - g_deadAt[1]) < 0.1, "a runner dies", ping, 240, "they lie off by",
                   hypot(last.drawn[0] - g_deadAt[0], last.drawn[1] - g_deadAt[1]), 0.1);
        }
    }
    // and who respawns further on: there at once, not on the way there, also when a frame reads the
    // snapshot of it and the next together
    for (bool together : {false, true}) {
        Config c = Scenario("straight", 1);
        SetWorld("straight");
        c.ping     = 100;
        c.fps      = 240;
        c.loss     = 0;
        c.seconds  = 9;
        c.dies     = 7000;
        c.lives    = 7300;
        c.together = together;
        const Run run = Simulate(c);
        double    most = 0;
        for (const FrameOut &f : run.frames) {
            if (f.t > c.lives && f.hasHit) {
                const double dead = hypot(f.drawn[0] - g_deadAt[0], f.drawn[1] - g_deadAt[1]);
                const double back = hypot(f.drawn[0] - f.hit[0], f.drawn[1] - f.hit[1]);
                most = std::max(most, std::min(dead, back));
            }
        }
        Expect(most < 12, together ? "a respawn, two snapshots at once" : "a respawn", 100, 240, "they are drawn between the two by", most, 12);
    }
    // really in each other's way: our own view stays with the server's
    for (const char *name : {"bump", "meet"}) {
        Config c = Scenario(name, 1);
        SetWorld(name);
        c.ping         = 150;
        const Result r = Measure(Simulate(c));
        Expect(r.ownWobble < 0.30, name, 150, c.fps, "our own view shakes by", r.ownWobble, 0.30);
        Expect(r.ownJump < 2, name, 150, c.fps, "our own view jumps by", r.ownJump, 2);
    }
    // Input latency and what a shot meets come before an even picture: the drawn player is no further behind where a
    // shot fired now finds them than before 2026-12-22, running on or right after a turn or a stop, nor further off
    // on average. The numbers are that code's, over the same runs, each with another connection
    const struct {
        const char *name;
        double      ping;
        double      lag, turnMiss, miss;
    } before[] = {
        {"juke", 50, -0.187, 6.192, 5.176},
        {"juke", 100, 0.009, 11.554, 8.911},
        {"juke", 150, 0.439, 18.939, 14.455},
        {"stop", 50, -0.646, 3.567, 3.092},
        {"stop", 100, -0.110, 5.988, 3.938},
        {"stop", 150, 0.688, 10.138, 5.494},
        {"strafe", 50, 0.010, 4.679, 3.108},
        {"strafe", 100, 0.904, 8.913, 3.929},
        {"strafe", 150, 2.185, 14.884, 5.492},
    };
    for (const auto &was : before) {
        const Result r = Shots(was.name, was.ping);
        if (strcmp(was.name, "juke")) { // who hardly ever runs on for long
            Expect(r.lag < was.lag + 0.05, was.name, was.ping, 125, "running on, they are drawn behind by", r.lag, was.lag + 0.05);
        }
        Expect(r.turnMiss < was.turnMiss + 0.05, was.name, was.ping, 125, "after a turn or a stop they are off by", r.turnMiss, was.turnMiss + 0.05);
        Expect(r.miss < was.miss + 0.02, was.name, was.ping, 125, "they are off by", r.miss, was.miss + 0.02);
    }

    // CG_RP_Level rejects collinear reversals and overshoots outside [0, levelMove]
    {
        rpEnt_t    e   = {};
        rpRecord_t rec = {};
        vec3_t     out;

        e.levelTo      = 6;
        e.levelZ       = 12.0f;
        e.gridStep     = 0;
        e.levelMove[0] = 40.0f;
        e.levelMove[1] = 0.0f;
        e.gridTo[1][0] = 15.0f;
        e.gridTo[1][1] = 0.3f;
        Expect(CG_RP_Level(&e, &rec, 1, 1, out) == qtrue, "level", 0, 0, "within segment", 0, 1);
        e.gridTo[1][0] = -5.0f;
        e.gridTo[1][1] = 0.0f;
        Expect(CG_RP_Level(&e, &rec, 1, 1, out) == qfalse, "level", 0, 0, "reversed behind origin", 1, 0);
        e.gridTo[1][0] = 50.0f;
        Expect(CG_RP_Level(&e, &rec, 1, 1, out) == qfalse, "level", 0, 0, "past levelMove", 1, 0);
        e.levelMove[0] = 0.0f;
        e.gridTo[1][0] = 0.0f;
        Expect(CG_RP_Level(&e, &rec, 1, 1, out) == qtrue, "level", 0, 0, "standing at zero", 0, 1);
        e.gridTo[1][0] = 10.0f;
        Expect(CG_RP_Level(&e, &rec, 1, 1, out) == qfalse, "level", 0, 0, "doubled back to zero", 1, 0);
    }

    // CG_RP_ServerOrigin rejects stale PVS re-entry and ladder-exit frames before CG_RP_UpdateEntity runs,
    // and CG_RP_ModelChanged bounds-checks modelindex
    {
        centity_t *c = &cg_entities[1];
        vec3_t     org;

        CG_RP_ModelChanged(-1);
        CG_RP_ModelChanged(MAX_MODELS + 5);
        rpWeapon_t &weapon = s_learn.weapon[2];
        weapon.run.sample[0] = weapon.walk.sample[0] = weapon.forward.sample[0] = 220;
        CG_RP_ModelChanged(2);
        Expect(!weapon.run.sample[0] && !weapon.walk.sample[0] && !weapon.forward.sample[0],
               "model reuse", 0, 0, "clear shared weapon speeds", 1, 0);
        SetWorld("straight");
        Simulate(Scenario("straight", 1));
        s_frameActive            = qtrue;
        s_ents[1].usable         = 1;
        s_ents[1].shownValid     = 1;
        s_ents[1].onLadder       = 0;
        s_ents[1].lastServerTime = s_latestTime;
        s_ents[1].shownFrame     = s_frameCount - 1;
        s_ents[1].placedFor      = RP_Newest(&s_ents[1].rp)->obs.serverTime + 150.0;
        s_moveDelay              = 50.0f;
        Expect(CG_RP_ServerOrigin(c, s_latestTime, org) == qtrue, "origin", 0, 0, "active consecutive frame", 0, 1);
        s_ents[1].onLadder = 1;
        Expect(CG_RP_ServerOrigin(c, s_latestTime, org) == qfalse, "origin", 0, 0, "ladder exit before update", 1, 0);
        s_ents[1].onLadder   = 0;
        s_ents[1].shownFrame = s_frameCount - 2;
        Expect(CG_RP_ServerOrigin(c, s_latestTime, org) == qfalse, "origin", 0, 0, "PVS gap before update", 1, 0);
    }
}

static double Arg(int argc, char **argv, const char *name, double value)
{
    for (int i = 2; i + 1 < argc; i++) {
        if (!strcmp(argv[i], name)) {
            return atof(argv[i + 1]);
        }
    }
    return value;
}

int main(int argc, char **argv)
{
    InitImports();
    CG_RP_RegisterCvars();
    if (argc < 2) {
        Check();
        if (g_failures) {
            fprintf(stderr, "test_remote_smooth: %d check(s) failed\n", g_failures);
            return 1;
        }
        printf("test_remote_smooth: all checks passed\n");
        return 0;
    }
    for (int i = 2; i + 2 < argc; i++) {
        if (!strcmp(argv[i], "set")) {
            cgi.Cvar_Set(argv[i + 1], argv[i + 2]);
        }
    }
    const char *scenarios[] = {"straight", "strafe", "turn", "stop", "wall", "stairs", "low stairs", "follow", "touch", "bump", "meet", "juke", "stream", "crates", "beside", "gap"};
    const double seconds    = Arg(argc, argv, "seconds", 30);
    const int    seeds      = (int)Arg(argc, argv, "seeds", 3);
    const int    first      = (int)Arg(argc, argv, "first", 0);

    auto configure = [&](Config &c) {
        c.seconds       = seconds;
        c.moveClock     = Arg(argc, argv, "clock", 0) != 0;
        c.jitter        = Arg(argc, argv, "jitter", 2);
        c.loss          = Arg(argc, argv, "loss", 0.005);
        c.otherPackets  = (int)Arg(argc, argv, "packets", 60);
        c.otherFps      = Arg(argc, argv, "otherfps", 125);
        c.otherInterval = (int)Arg(argc, argv, "othergrid", 0);
        c.otherJitter   = Arg(argc, argv, "otherjitter", 3);
        c.otherLoss     = Arg(argc, argv, "otherloss", 0.005);
        c.otherPing     = Arg(argc, argv, "otherping", 60);
        c.apart         = Arg(argc, argv, "apart", c.apart);
        c.ahead         = Arg(argc, argv, "ahead", c.ahead);
        c.predict       = Arg(argc, argv, "predict", 1) != 0;
        c.uneven        = Arg(argc, argv, "uneven", 0);
        if (Arg(argc, argv, "mix", 0)) {
            Mix(c);
        }
    };

    if (argc > 2 && !strcmp(argv[1], "trace")) {
        Config c = Scenario(argv[2], (int)Arg(argc, argv, "seed", 1));
        configure(c);
        c.ping = Arg(argc, argv, "ping", 50);
        c.fps  = Arg(argc, argv, "fps", 125);
        SetWorld(argv[2]);
        const Result r = Measure(Simulate(c), 4000, stdout);
        fprintf(stderr, "wobble %.3f jump %.2f p99 %.2f speed %.1f hit %.1f%% miss %.2f\n", r.wobble, r.jump, r.jump99, r.speed, r.hit * 100, r.miss);
        return 0;
    }

    if (argc > 2 && !strcmp(argv[1], "own")) {
        // the local view and the commands of one run, bit for bit: to compare two builds
        Config c = Scenario(argv[2], (int)Arg(argc, argv, "seed", 1));
        configure(c);
        c.ping = Arg(argc, argv, "ping", 50);
        c.fps  = Arg(argc, argv, "fps", 125);
        SetWorld(argv[2]);
        const Run run = Simulate(c);
        for (const FrameOut &f : run.frames) {
            printf("V %.6f %a %a %a\n", f.t, f.view[0], f.view[1], f.view[2]);
        }
        double w = 0, m = 0, l = 0;
        for (const FrameOut &f : run.frames) {
            w += f.moveWorld, m += f.movePlayers, l += f.placeWorld;
        }
        const double n = std::max<size_t>(1, run.frames.size());
        fprintf(stderr, "traces a frame: our movement %.2f of the world and %.2f of the other player, their place %.2f\n", w / n, m / n, l / n);
        for (const Client::Cmd &cmd : run.cmds) {
            printf("C %d %d %d %d %d made %.6f sent %.6f at the server %.6f\n", cmd.c.serverTime, cmd.c.forwardmove, cmd.c.rightmove, cmd.c.angles[YAW], cmd.c.buttons, cmd.made, cmd.at, cmd.arrived);
        }
        return 0;
    }

    if (argc > 1 && !strcmp(argv[1], "shots")) {
        for (const char *name : {"juke", "stop", "strafe"}) {
            for (double ping : {50.0, 100.0, 150.0}) {
                const Result r = Shots(name, ping);
                printf("        {\"%s\", %.0f, %.3f, %.3f, %.3f},\n", name, ping, r.lag, r.turnMiss, r.miss);
            }
        }
        return 0;
    }

    printf("%-9s %5s %5s | %7s %7s %7s %7s %7s | %6s %6s | %7s %7s | %7s %6s | %6s %7s\n", "scenario", "ping", "fps", "wobble", "jump99", "jump", "speed", "change", "hit%", "miss", "own", "ownjump", "height", "zmiss", "lag", "turned");
    for (const char *name : scenarios) {
        for (int i = 2; i < argc; i++) {
            if (!strcmp(argv[i], "only") && strcmp(argv[i + 1], name)) {
                goto next;
            }
        }
        for (double ping : {30.0, 50.0, 100.0, 150.0}) {
            for (double fps : {60.0, 125.0, 240.0, 700.0}) {
                Result sum = {};
                SetWorld(name);
                for (int s = 1; s <= seeds; s++) {
                    Config c = Scenario(name, first + s);
                    configure(c);
                    c.ping         = ping;
                    c.fps          = fps;
                    const Result r = Measure(Simulate(c));
                    sum.wobble += r.wobble / seeds;
                    sum.jump = std::max(sum.jump, r.jump);
                    sum.jump99 += r.jump99 / seeds;
                    sum.speed += r.speed / seeds;
                    sum.change += r.change / seeds;
                    sum.hit += r.hit / seeds;
                    sum.miss += r.miss / seeds;
                    sum.ownWobble += r.ownWobble / seeds;
                    sum.height += r.height / seeds;
                    sum.heightMiss += r.heightMiss / seeds;
                    sum.lag += r.lag / seeds;
                    sum.turnMiss += r.turnMiss / seeds;
                    sum.ownJump = std::max(sum.ownJump, r.ownJump);
                }
                printf("%-9s %5.0f %5.0f | %7.3f %7.3f %7.2f %7.1f %7.1f | %6.1f %6.2f | %7.3f %7.2f | %7.1f %6.2f | %6.2f %7.3f\n", name, ping, fps, sum.wobble, sum.jump99, sum.jump, sum.speed, sum.change, sum.hit * 100, sum.miss, sum.ownWobble, sum.ownJump, sum.height, sum.heightMiss, sum.lag, sum.turnMiss);
            }
        }
    next:;
    }
    return 0;
}
