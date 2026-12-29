/*
===========================================================================
Copyright (C) 2026 Project: Omaha
Copyright (C) 2026 the OpenMoHAA team

This file is part of OpenMoHAA source code.

OpenMoHAA source code is free software; you can redistribute it
and/or modify it under the terms of the GNU General Public License as
published by the Free Software Foundation; either version 2 of the License,
or (at your option) any later version.

OpenMoHAA source code is distributed in the hope that it will be
useful, but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with OpenMoHAA source code; if not, write to the Free Software
Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA  02110-1301  USA
===========================================================================
*/

// Remote prediction's model (remote_predict.cpp; Project: Omaha's test, copied
// with notuern's permission): the physics must match bg_pmove, the animation
// names must parse, keys must be recovered from velocities, and the lead must
// come out of command acks.

#include "q_shared.h"
#include "bg_public.h"
#include "../remote_predict.h"
#include "../../fgame/bg_lean.h"

#include <initializer_list>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_failures;

static void expect_true(int condition, const char *message)
{
    if (!condition) {
        fprintf(stderr, "FAIL: %s\n", message);
        g_failures++;
    }
}

static void expect_near(double value, double expected, double epsilon, const char *message)
{
    if (value < expected - epsilon || value > expected + epsilon) {
        fprintf(stderr, "FAIL: %s (got %f expected %f)\n", message, value, expected);
        g_failures++;
    }
}

// the world is the half space below z = 0
static void Flat_Trace(
    trace_t     *tr,
    const vec3_t start,
    const vec3_t mins,
    const vec3_t maxs,
    const vec3_t end,
    int          passEntityNum,
    int          contentMask,
    int          capsule,
    qboolean     traceDeep
)
{
    float startBottom = start[2] + mins[2];
    float endBottom   = end[2] + mins[2];

    memset(tr, 0, sizeof(*tr));
    tr->entityNum = ENTITYNUM_NONE;
    tr->fraction  = 1.0f;
    VectorCopy(end, tr->endpos);
    if (startBottom < 0) {
        tr->startsolid = qtrue;
        tr->allsolid   = endBottom < 0 ? qtrue : qfalse;
        tr->fraction   = 0;
        VectorCopy(start, tr->endpos);
    } else if (endBottom < 0) {
        float f = (startBottom - 0.125f) / (startBottom - endBottom);
        tr->fraction = f < 0 ? 0 : f;
        for (int i = 0; i < 3; i++) {
            tr->endpos[i] = start[i] + (end[i] - start[i]) * tr->fraction;
        }
    } else {
        return;
    }
    tr->plane.normal[2] = 1.0f;
    tr->contents        = CONTENTS_SOLID;
    tr->entityNum       = ENTITYNUM_WORLD;
}

static float s_waterTop; // water stands up to there

static int Flat_PointContents(const vec3_t point, int passEntityNum)
{
    return point[2] < 0 ? CONTENTS_SOLID : point[2] < s_waterTop ? CONTENTS_WATER : 0;
}

// RP_PmoveStep against the real Pmove on a flat floor, with the server's
// floor projection between commands (Player::GetMoveInfo). In water to the feet,
// the waist and over the head too
static void test_physics_matches_pmove(int water)
{
    static const float tops[4] = {0, 10, 50, 100};
    playerState_t ps;
    pmove_t       pm;
    float         st[4] = {0, 0, 0, 0};
    double        worst = 0;
    int           t     = 1000;

    srand(7);
    memset(&ps, 0, sizeof(ps));
    ps.commandTime        = t;
    ps.gravity            = 800;
    ps.pm_type            = PM_NORMAL;
    ps.groundEntityNum    = ENTITYNUM_WORLD;
    ps.walking            = qtrue;
    ps.viewheight         = DEFAULT_VIEWHEIGHT;
    ps.stats[STAT_HEALTH] = 100;
    s_waterTop            = tops[water];

    int   fwd = 0, right = 0, speed = 264;
    float yaw = 0;
    for (int i = 0; i < 2000; i++) {
        static const int moves[3] = {-127, 0, 127};
        int              msec = 1 + rand() % 16;

        if (i % 25 == 0) {
            fwd   = moves[rand() % 3];
            right = moves[rand() % 3];
            speed = (rand() % 2) ? 264 : 158;
        }
        yaw += (float)(rand() % 9 - 4);
        t += msec;

        memset(&pm, 0, sizeof(pm));
        pm.ps              = &ps;
        pm.trace           = Flat_Trace;
        pm.pointcontents   = Flat_PointContents;
        pm.tracemask       = MASK_PLAYERSOLID;
        pm.protocol        = 8;
        pm.cmd.serverTime  = t;
        pm.cmd.forwardmove = (signed char)fwd;
        pm.cmd.rightmove   = (signed char)right;
        pm.cmd.angles[YAW] = (short)ANGLE2SHORT(yaw);
        ps.speed           = speed;
        Pmove(&pm);
        if (ps.groundEntityNum != ENTITYNUM_NONE) {
            ps.velocity[2] = 0;
        }

        RP_PmoveStep(st, msec, fwd, right, (float)SHORT2ANGLE((short)ANGLE2SHORT(yaw)), speed, water, 0);
        worst = fmax(worst, fmax(fabs(st[0] - ps.origin[0]), fabs(st[1] - ps.origin[1])));
    }
    s_waterTop = 0;
    expect_near(worst, 0, water ? 1e-2 : 1e-3, water ? "the same in water" : "flat-ground physics matches bg_pmove");
}

// a jump through the air by the real Pmove, for every way the keys can point:
// the keys are found from it, and where it goes in the next 200 ms, with its height
static void test_air_matches_pmove(void)
{
    double worst = 0;
    int    found = 0, total = 0;

    for (int k = 0; k < 9; k++) {
        const int        fwd = (k / 3 - 1) * 127, right = (k % 3 - 1) * 127;
        const rpServer_t srv = {0, 50, 800};
        playerState_t    ps;
        rpPlayer_t       p;
        int              t = 10000;

        memset(&ps, 0, sizeof(ps));
        ps.commandTime        = t;
        ps.gravity            = 800;
        ps.pm_type            = PM_NORMAL;
        ps.groundEntityNum    = ENTITYNUM_NONE;
        ps.stats[STAT_HEALTH] = 100;
        ps.origin[2]          = 1000; // nothing to land on
        ps.velocity[0]        = 200;
        ps.velocity[1]        = 60;
        ps.velocity[2]        = 299;
        ps.speed              = 220; // everyone's in the air, with an SMG too
        RP_Reset(&p);
        for (int s = 0; s < 12; s++) {
            vec3_t from, ahead;

            for (int c = 0; c < 6 + 25; c++) {
                pmove_t pm;

                if (c == 6) {
                    // what the server sends of it
                    rpObs_t o;

                    memset(&o, 0, sizeof(o));
                    o.serverTime = 20000 + s * 50;
                    o.trTime     = t;
                    o.yaw        = 30;
                    o.runSpeed   = 262;
                    o.legs.cls   = RPL_JUMP;
                    for (int i = 0; i < 3; i++) {
                        o.origin[i]   = truncf(ps.origin[i] * 16) / 16;
                        o.velocity[i] = truncf(ps.velocity[i] * 8) / 8;
                    }
                    RP_Ingest(&p, &o, &srv);
                    VectorCopy(ps.origin, from);
                }
                static playerState_t kept;
                static int           keptTime;
                if (c == 6) {
                    kept     = ps;
                    keptTime = t;
                }
                t += 8;
                memset(&pm, 0, sizeof(pm));
                pm.ps              = &ps;
                pm.trace           = Flat_Trace;
                pm.pointcontents   = Flat_PointContents;
                pm.tracemask       = MASK_PLAYERSOLID;
                pm.protocol        = 8;
                pm.cmd.serverTime  = t;
                pm.cmd.forwardmove = (signed char)fwd;
                pm.cmd.rightmove   = (signed char)right;
                pm.cmd.angles[YAW] = (short)ANGLE2SHORT(30);
                Pmove(&pm);
                if (c == 6 + 24) {
                    VectorSubtract(ps.origin, from, ahead);
                    ps = kept; // back to the snapshot
                    t  = keptTime;
                }
            }
            if (s) {
                float at[3];

                total++;
                found += p.airKey == k;
                expect_true(RP_PredictAir(&p, 200, at), "a prediction in the air");
                for (int i = 0; i < 3; i++) {
                    worst = fmax(worst, fabs(at[i] - ahead[i]));
                }
            }
        }
    }
    expect_true(found == total, "the keys held in the air");
    expect_near(worst, 0, 0.1, "200 ms through the air as bg_pmove goes");
}

// one who falls, lands and runs on, by the real Pmove: where RP_PredictAir has
// them land, RP_PredictLanded takes them on. And a runner with the jump key down,
// who slows on the ground
static void test_landing_matches_pmove(void)
{
    for (int k = 0; k < 4; k++) {
        // (or a runner steps off an edge, at their whole speed, or one lands with their feet in water)
        const int        jumpKey = k == 1, edge = k == 2, wet = k == 3;
        const rpServer_t srv = {0, 50, 800};
        playerState_t    ps;
        rpPlayer_t       p;
        int              t = 10000, landed = 0;
        vec3_t           from = {0, 0, 0}, touch = {0, 0, 0};
        float            at[3], run[2];

        memset(&ps, 0, sizeof(ps));
        ps.commandTime        = t;
        ps.gravity            = 800;
        ps.pm_type            = PM_NORMAL;
        ps.groundEntityNum    = jumpKey ? ENTITYNUM_WORLD : ENTITYNUM_NONE;
        ps.walking            = jumpKey ? qtrue : qfalse;
        ps.stats[STAT_HEALTH] = 100;
        ps.origin[2]          = jumpKey ? 0.125f : 20;
        ps.velocity[0]        = jumpKey || edge ? 262 : 170;
        ps.speed              = 262;
        s_waterTop            = wet ? 2 : 0;
        RP_Reset(&p);
        for (int s = -2; s < 0 && edge; s++) {
            rpObs_t o;

            memset(&o, 0, sizeof(o));
            o.serverTime  = 20000 + s * 50;
            o.trTime      = t + s * 50;
            o.runSpeed    = 262;
            o.origin[0]   = s * 13.1f;
            o.origin[2]   = 20;
            o.velocity[0] = 262;
            o.onGround    = 1;
            RP_ClassifyAnim("smg_stand_run_fwd", &o.legs);
            RP_Ingest(&p, &o, &srv);
        }
        for (int c = 0; c < 18 + 25; c++) {
            pmove_t pm;

            if (jumpKey ? c == 0 || c == 6 : c == 0 || c == 6 || c == 12 || c == 18) {
                rpObs_t o;

                if (jumpKey && c) {
                    break;
                }
                memset(&o, 0, sizeof(o));
                o.serverTime = 20000 + c / 6 * 50;
                o.trTime     = t;
                o.runSpeed   = 262;
                o.legs.cls   = RPL_FALL;
                VectorCopy(ps.origin, o.origin);
                VectorCopy(ps.velocity, o.velocity);
                RP_Ingest(&p, &o, &srv);
                VectorCopy(ps.origin, from);
            }
            t += 8;
            memset(&pm, 0, sizeof(pm));
            pm.ps              = &ps;
            pm.trace           = Flat_Trace;
            pm.pointcontents   = Flat_PointContents;
            pm.tracemask       = MASK_PLAYERSOLID;
            pm.protocol        = 8;
            pm.cmd.serverTime  = t;
            pm.cmd.forwardmove = 127;
            pm.cmd.upmove      = jumpKey ? 127 : 0;
            ps.speed           = ps.groundEntityNum == ENTITYNUM_NONE ? 220 : 262; // (in the air airspeed, 200 by sv_dmspeedmult 1.1)
            Pmove(&pm);
            if (!landed && c >= 18 && ps.groundEntityNum != ENTITYNUM_NONE) {
                landed = (c - 17) * 8;
                VectorCopy(ps.origin, touch);
            }
            if (landed && ps.groundEntityNum != ENTITYNUM_NONE) {
                ps.velocity[2] = 0;
            }
        }
        if (jumpKey) {
            float st[4] = {0, 0, 262, 0};

            for (int c = 0; c < 6; c++) {
                RP_PmoveStep(st, 8, 127, 0, 0, (int)(262 * 0.7071f), 0, 0);
            }
            expect_near(ps.velocity[0], st[2], 0.5, "the jump key down slows a runner");
            expect_near(ps.origin[0], st[0], 0.1, "and holds them back");
            continue;
        }
        // (at their whole speed the air tells no keys: they are those they ran off the edge with)
        expect_true(landed > 0 && p.airKey == 7, "they land, running forward");
        RP_PredictAir(&p, (float)landed, at);
        expect_near(at[0], touch[0] - from[0], 0.6, "the way through the air to the landing");
        RP_PredictLanded(&p, (float)landed, 200, 0, wet, run);
        if (wet) {
            expect_near(at[0] + run[0], ps.origin[0] - from[0], 1, "who lands in water is as slow as it makes them");
        } else if (edge) {
            // (with what the air left of their speed: 1.7 units behind one who gains that back, 4.3 with RP_LANDED_RUN of it)
            expect_near(at[0] + run[0], ps.origin[0] - from[0], 2, "off an edge they run on with their speed");
        } else {
            // (RP_LANDED_RUN: a little behind one who runs on at once, for those who don't)
            expect_near(at[0] + run[0], ps.origin[0] - from[0], 5, "and on along the ground");
            expect_true(at[0] + run[0] < ps.origin[0] - from[0], "no further than one who runs on");
        }
        RP_PredictLanded(&p, (float)landed, 200, 1, wet, touch);
        expect_near(touch[0], run[0], 0.01, "the same with the forward key given");
    }
    s_waterTop = 0;
}

// the first snapshot back on the ground after a jump or a fall: its keys are
// found over the air and ground parts of the step, so a stop brakes at once
// instead of coasting on, and a fall animation already on the floor counts as grounded
static void test_landing_keys(void)
{
    const rpServer_t srv = {0, 50, 800};

    for (int keep = 0; keep < 2; keep++) {
        playerState_t ps;
        rpPlayer_t    p;
        int           t = 10000;
        float         out[2];

        memset(&ps, 0, sizeof(ps));
        ps.commandTime        = t;
        ps.gravity            = 800;
        ps.pm_type            = PM_NORMAL;
        ps.groundEntityNum    = ENTITYNUM_WORLD;
        ps.walking            = qtrue;
        ps.stats[STAT_HEALTH] = 100;
        ps.origin[2]          = 0.125f;
        ps.velocity[0]        = 262;
        ps.speed              = 262;
        RP_Reset(&p);

        // five grounded snapshots running forward before leaving the ground
        for (int s = 0; s < 5; s++) {
            rpObs_t o;

            for (int c = 0; c < 6; c++) {
                pmove_t pm;

                t += 8;
                memset(&pm, 0, sizeof(pm));
                pm.ps              = &ps;
                pm.trace           = Flat_Trace;
                pm.pointcontents   = Flat_PointContents;
                pm.tracemask       = MASK_PLAYERSOLID;
                pm.protocol        = 8;
                pm.cmd.serverTime  = t;
                pm.cmd.forwardmove = 127;
                Pmove(&pm);
                ps.velocity[2] = 0;
            }
            memset(&o, 0, sizeof(o));
            o.serverTime = 20000 + s * 50;
            o.trTime     = t;
            o.runSpeed   = 262;
            o.legs.cls   = RPL_MOVE;
            o.legs.run   = 1;
            o.legs.dir   = RPD_FWD;
            VectorCopy(ps.origin, o.origin);
            VectorCopy(ps.velocity, o.velocity);
            RP_Ingest(&p, &o, &srv);
        }

        // one snapshot falling 8 units above the floor
        ps.groundEntityNum = ENTITYNUM_NONE;
        ps.walking         = qfalse;
        ps.origin[2]       = 8.125f;
        ps.velocity[0]     = 200;
        ps.velocity[2]     = -220;
        {
            rpObs_t o;

            memset(&o, 0, sizeof(o));
            o.serverTime = 20250;
            o.trTime     = t;
            o.runSpeed   = 262;
            o.legs.cls   = RPL_FALL;
            VectorCopy(ps.origin, o.origin);
            VectorCopy(ps.velocity, o.velocity);
            RP_Ingest(&p, &o, &srv);
        }

        // they touch down mid-frame and either keep running or let go of the keys
        for (int c = 0; c < 6; c++) {
            pmove_t pm;

            t += 8;
            memset(&pm, 0, sizeof(pm));
            pm.ps              = &ps;
            pm.trace           = Flat_Trace;
            pm.pointcontents   = Flat_PointContents;
            pm.tracemask       = MASK_PLAYERSOLID;
            pm.protocol        = 8;
            pm.cmd.serverTime  = t;
            pm.cmd.forwardmove = keep || ps.groundEntityNum == ENTITYNUM_NONE ? 127 : 0;
            ps.speed           = ps.groundEntityNum == ENTITYNUM_NONE ? 220 : 262;
            Pmove(&pm);
            if (ps.groundEntityNum != ENTITYNUM_NONE) {
                ps.velocity[2] = 0;
            }
        }
        {
            rpObs_t o;

            memset(&o, 0, sizeof(o));
            o.serverTime = 20300;
            o.trTime     = t;
            o.runSpeed   = 262;
            o.legs.cls   = keep ? RPL_FALL : RPL_IDLE;
            o.onGround   = keep;
            VectorCopy(ps.origin, o.origin);
            VectorCopy(ps.velocity, o.velocity);
            RP_Ingest(&p, &o, &srv);
            expect_true(!RP_Newest(&p)->air && p.pathValid, "paths built on the landing snapshot");
            expect_true(RP_Newest(&p)->key == (keep ? 7 : 4), "landing keys recovered");
            if (keep) {
                expect_true(RP_Newest(&p)->dwell == 1, "kept keys are not marked just changed");
                // a takeoff animation that has already landed on a higher step keeps MPF_POSITION_CROUCHING (0.6x)
                for (int c = 0; c < 6; c++) {
                    pmove_t pm;

                    t += 8;
                    memset(&pm, 0, sizeof(pm));
                    pm.ps              = &ps;
                    pm.trace           = Flat_Trace;
                    pm.pointcontents   = Flat_PointContents;
                    pm.tracemask       = MASK_PLAYERSOLID;
                    pm.protocol        = 8;
                    pm.cmd.serverTime  = t;
                    pm.cmd.forwardmove = 127;
                    ps.speed           = (int)(262 * 0.6);
                    Pmove(&pm);
                    ps.velocity[2] = 0;
                }
                o.serverTime   = 20350;
                o.trTime       = t;
                o.legs.cls     = RPL_JUMP;
                o.legs.takeoff = 1;
                o.onGround     = 1;
                VectorCopy(ps.origin, o.origin);
                VectorCopy(ps.velocity, o.velocity);
                RP_Ingest(&p, &o, &srv);
                expect_true(!RP_Newest(&p)->air && RP_Newest(&p)->jumpIn == 0, "lingering takeoff on the floor is not a new jump");
                expect_true(RP_Newest(&p)->W == (int)(262 * 0.6) && RP_Newest(&p)->key == 7, "crouched takeoff speed recovers forward key");
            } else {
                expect_true(RP_Newest(&p)->dwell == 0, "keys let go on landing start at zero dwell");
                RP_Predict(&p, 20550, 0, out, NULL);
                expect_true(out[0] < o.velocity[0] * 0.22f, "a stop on landing brakes instead of coasting");
            }
        }
    }
}

// who wades is run on to where the water ends, and from there as out of it, or as in it to the feet
static void test_water_ahead(void)
{
    const rpServer_t srv = {0, 50, 800};

    for (int then = 0; then < 2; then++) {
        rpPlayer_t p;
        rpObs_t    o;
        float      at[2], again[2], st[4] = {0, 0, 0, 0};

        RP_Reset(&p);
        for (int s = 0; s < 24; s++) {
            memset(&o, 0, sizeof(o));
            o.serverTime  = 10000 + s * 50;
            o.trTime      = o.serverTime - 40;
            o.runSpeed    = 262;
            o.water       = 2;
            o.waterAt     = 100;
            o.waterThen   = then;
            o.origin[0]   = st[0];
            o.velocity[0] = st[2];
            RP_ClassifyAnim("smg_stand_run_fwd", &o.legs);
            RP_Ingest(&p, &o, &srv);
            for (int left = 50; left > 0; left -= 8) {
                RP_PmoveStep(st, left < 8 ? left : 8, 127, 0, 0, 262, 2, 0);
            }
        }
        st[0] = 0, st[2] = o.velocity[0];
        for (int msec = 0; msec < 200; msec += 10) {
            RP_PmoveStep(st, 10, 127, 0, 0, 262, msec < 100 ? 2 : then, 0);
        }
        RP_Predict(&p, o.serverTime + 200, 0, at, NULL);
        expect_near(at[0], st[0], 0.5f, "who wades is run on by the depth there");
        // a lead that falls runs the path again: in the water at first, as before
        RP_Predict(&p, o.serverTime + 60, 0, again, NULL);
        RP_Predict(&p, o.serverTime + 200, 0, again, NULL);
        expect_near(again[0], at[0], 0.001f, "and by it again from the start");
    }
}

// a run is taken to end earlier, as some stop (RP_Hold)
static void test_hold(void)
{
    const rpServer_t srv = {0, 50, 800};
    double           hold[4]; // who has run for four seconds on the level, up a slope, and strafed to either side

    for (int who = 0; who < 4; who++) {
        const float side = who < 2 ? 0 : who == 2 ? -1.0f : 1.0f;
        rpPlayer_t  p;
        rpObs_t     o;

        RP_Reset(&p);
        for (int s = 0; s <= 80; s++) {
            memset(&o, 0, sizeof(o));
            o.serverTime  = 10000 + s * 50;
            o.trTime      = 9900 + s * 50;
            o.runSpeed    = 262;
            o.legs.cls    = RPL_MOVE;
            o.legs.run    = 1;
            o.legs.dir    = side ? side < 0 ? RPD_RIGHT : RPD_LEFT : RPD_FWD;
            o.velocity[0] = side ? 0 : 262;
            o.velocity[1] = side * 209.6f;
            o.velocity[2] = side ? 0 : 30; // (a long command's shows on the level too)
            o.origin[0]   = s * o.velocity[0] / 20;
            o.origin[1]   = s * o.velocity[1] / 20;
            o.origin[2]   = who == 1 ? s * 1.5f : 0;
            RP_Ingest(&p, &o, &srv);
        }
        hold[who] = RP_Hold(&p, 340);
        expect_true(RP_Hold(&p, 210) == 0, "nobody is held back up to some 120 ms of ping");
        expect_true(RP_Hold(&p, 240) <= RP_Hold(&p, 270) && RP_Hold(&p, 270) < hold[who], "and more and more from there on");
        expect_near(RP_Hold(&p, 400), hold[who], 0.001, "up to a lead of 340 ms");

        o.serverTime += 50;
        o.trTime += 50;
        o.legs.cls    = RPL_FALL;
        o.velocity[2] = -200;
        o.origin[2] -= 10;
        RP_Ingest(&p, &o, &srv);
        expect_true(RP_Hold(&p, 340) == 0, "and nobody in the air");
        expect_true(who == 1 || !p.slopeAt, "and a fall is no slope");
    }
    expect_true(hold[0] < hold[1], "less on the level than on a slope");
    expect_near(hold[2], hold[3], 0.02, "and as much to both sides");
}

// a runner toward a wall: not on into it, but slower and to the side that is open
static void test_walls(void)
{
    float at[3][2]; // with no wall, one ahead and to the right, one ahead and to the left

    for (int k = 0; k < 3; k++) {
        const rpServer_t srv = {0, 50, 800};
        rpPlayer_t       p;
        rpObs_t          o;
        float            horizon;

        RP_Reset(&p);
        for (int i = 0; i < 12; i++) {
            memset(&o, 0, sizeof(o));
            o.serverTime  = 10000 + i * 50;
            o.trTime      = o.serverTime - 40;
            o.origin[0]   = i * 13.1f;
            o.velocity[0] = 262;
            o.runSpeed    = 262;
            RP_ClassifyAnim("smg_stand_run_fwd", &o.legs);
            if (k) {
                // 60 units ahead at the last of them, the side open from 45 degrees on
                const float nearWall = fmaxf(0, 1 - (60 + (11 - i) * 13.1f) / RP_RAY_REACH);

                for (int r = 0; r <= 4; r++) {
                    o.wall[k == 1 ? r : RP_RAYS - 1 - r] = nearWall;
                }
            }
            RP_Ingest(&p, &o, &srv);
        }
        expect_true(RP_Predict(&p, o.serverTime + 200, 0, at[k], &horizon), "a runner toward a wall");
    }
    expect_near(at[0][1], 0, 1.5, "straight on with nothing there");
    // (2.4 units; 3.2 before the network was told of the time before. Near the walls of the matches it is nearer than then)
    expect_true(at[1][0] < at[0][0] - 2.2f && at[2][0] < at[0][0] - 2.2f, "less far with a wall ahead");
    expect_true(at[1][1] > 2 && at[2][1] < -2, "to the side that is open");
    expect_near(at[1][1], -at[2][1], 0.01, "the same to both sides");
    expect_near(at[1][0], at[2][0], 0.01, "and as far");
    expect_near(at[0][1], 0, 0.01, "to no side with nothing there");
}

static void test_ladder(void)
{
    float up, forward;

    // a rung is 16 units in four server frames, whichever of them they are in
    for (int frame = 1; frame <= 4; frame++) {
        for (int rungs = 1; rungs <= 3; rungs++) {
            RP_PredictLadder(RPC_UP, fminf(frame * 0.05f, 1 / 6.0f), rungs * 200.0f, 50, &up, &forward);
            expect_near(up, 16 * rungs, 0.01, "so many rungs up");
        }
    }
    RP_PredictLadder(RPC_DOWN, 0.05f, 400, 50, &up, &forward);
    expect_near(up, -16, 0.01, "one rung down");
    RP_PredictLadder(RPC_DOWN, 0.15f, 50, 50, &up, &forward);
    expect_near(up, -10.4, 0.01, "its last step");
    RP_PredictLadder(RPC_UP, 0.05f, 50, 50, &up, &forward);
    expect_near(up, 8.9, 0.01, "the quick part of a rung");
    RP_PredictLadder(RPC_GETOFF, 0.05f, 2000, 50, &up, &forward);
    expect_near(up, 89.9, 0.01, "off the top, and no higher");
    expect_near(forward, 43.6, 0.01, "and forward");
    // the whole way on at the top and off at the bottom, as the animations' files have it (61 and 152.5 units, at 0.52)
    RP_PredictLadder(RPC_GETON_DOWN, 0.05f, 800, 50, &up, &forward);
    expect_near(up, -79.3, 2.5, "on at the top");
    RP_PredictLadder(RPC_GETOFF_DOWN, 0.05f, 800, 50, &up, &forward);
    expect_near(up, -31.7, 0.3, "off at the bottom");
    RP_PredictLadder(RPC_HOLD, 0.3f, 200, 50, &up, &forward);
    expect_near(up, 0, 0.001, "who hangs there stays");
    RP_PredictLadder(RPC_UP, 0.05f, 0, 0, &up, &forward);
    expect_near(up, 0, 0.001, "no time, no way");
}

static void test_classify(void)
{
    rpAnim_t a;

    RP_ClassifyAnim("ladder_up_right", &a);
    expect_true(a.ladder == RPC_UP && a.cls == RPL_OTHER, "up a ladder");
    RP_ClassifyAnim("ladder_getoff_top", &a);
    expect_true(a.ladder == RPC_GETOFF, "off its top");
    RP_ClassifyAnim("ladder_idle_left", &a);
    expect_true(a.ladder == RPC_HOLD, "hanging on it");

    RP_ClassifyAnim("mp40_stand_run_fwd", &a);
    expect_true(a.cls == RPL_MOVE && a.dir == RPD_FWD && a.run && !a.crouch, "mp40_stand_run_fwd");
    RP_ClassifyAnim("unarmed_crouch_walk_left", &a);
    expect_true(a.cls == RPL_MOVE && a.dir == RPD_LEFT && !a.run && a.crouch, "unarmed_crouch_walk_left");
    RP_ClassifyAnim("enfieldl42a1_crouch_run_back", &a);
    expect_true(a.cls == RPL_MOVE && a.dir == RPD_BACK && a.run && a.crouch, "a long weapon prefix");
    RP_ClassifyAnim("rifle_stand_idle", &a);
    expect_true(a.cls == RPL_IDLE && !a.crouch, "rifle_stand_idle");
    RP_ClassifyAnim("pistol_jump_run_takeoff", &a);
    expect_true(a.cls == RPL_JUMP && a.run, "pistol_jump_run_takeoff");
    RP_ClassifyAnim("mp44_fall", &a);
    expect_true(a.cls == RPL_FALL, "mp44_fall");
    RP_ClassifyAnim("mp40_land_hard", &a);
    expect_true(a.cls == RPL_LAND, "mp40_land_hard");
    RP_ClassifyAnim("smg_stand_run_into_wall", &a);
    expect_true(a.cls == RPL_WALLRUN, "run into wall is not a run");
    RP_ClassifyAnim("death_run", &a);
    expect_true(a.cls == RPL_DEAD, "death_run");
    RP_ClassifyAnim("mp40_stand_raise", &a);
    expect_true(a.cls == RPL_OTHER, "a torso animation");
    RP_ClassifyAnim(NULL, &a);
    expect_true(a.cls == RPL_NONE, "no name");

    // what the torso does, which the shares are told
    static const struct {
        const char *name;
        int         does;
    } torsos[] = {
        {"mp40_stand_fire", RPT_FIRE},        {"mp40_reload", RPT_RELOAD},     {"kar98_stand_rechamber", RPT_RECHAMBER},
        {"rifle_stand_raise", RPT_RAISE},     {"mg_crouch_lower", RPT_LOWER},  {"grenade_stand_charge", RPT_CHARGE},
        {"pistol_pain_ducked", RPT_PAIN},     {"rifle_stand_idle", RPT_NONE},  {"mp40_stand_run_fwd", RPT_NONE},
    };
    for (const auto &t : torsos) {
        RP_ClassifyAnim(t.name, &a);
        expect_true(a.torso == t.does, t.name);
    }
}

// somebody dodges, turning, near a wall, with a history of it: the same scene turned over is
// drawn turned over, but for rounding
static void test_sides_alike(void)
{
    const rpServer_t srv = {0, 50, 800};
    float            at[2][2], yaw[2], turn[2];

    for (int side = 0; side < 2; side++) {
        const float sign = side ? -1.0f : 1.0f;
        rpPlayer_t  p;
        rpObs_t     o;

        RP_Reset(&p);
        for (int i = 0; i < 14; i++) {
            const int   left = i / 4 % 2;
            const float a    = 0.05f * i;

            memset(&o, 0, sizeof(o));
            o.serverTime  = 10000 + i * 50;
            o.trTime      = o.serverTime - 40;
            o.runSpeed    = 262;
            o.yaw         = sign * a * (180.0f / (float)M_PI);
            o.velocity[0] = 180 * cosf(a) - (left ? 120.0f : -120.0f) * sinf(a);
            o.velocity[1] = sign * (180 * sinf(a) + (left ? 120.0f : -120.0f) * cosf(a));
            o.origin[0]   = i * 9.0f;
            o.torso       = i > 8 ? RPT_FIRE : RPT_NONE;
            o.pitch       = 5;
            o.lean        = sign * 3.0f * i;
            o.foe         = {1, {300, sign * 90}, {-50, sign * 150}};
            o.mate        = {1, {-20, sign * -45}, {200, sign * 30}};
            RP_ClassifyAnim("smg_stand_run_fwd", &o.legs);
            for (int r = 0; r < 4; r++) {
                o.wall[side ? RP_RAYS - 1 - r : r] = 0.2f + 0.1f * r;
            }
            RP_Ingest(&p, &o, &srv);
        }
        expect_true(p.pathValid && RP_Predict(&p, o.serverTime + 180, 0, at[side], NULL), "one who dodges");
        yaw[side] = RP_PredictYaw(&p, 130, &turn[side]);

        // the turn's speed is the turn's: a ms later they face as much further
        float       other;
        const float later = RP_PredictYaw(&p, 131, &other);
        expect_near(later - yaw[side], (turn[side] + other) / 2, 0.002, "the speed they turn at");
    }
    expect_near(yaw[0], -yaw[1], 0.02, "facing as far to both sides");
    expect_near(turn[0], -turn[1], 0.001, "and turning as fast");
    expect_near(at[0][0], at[1][0], 0.02, "as far to both sides");
    expect_near(at[0][1], -at[1][1], 0.02, "and as far to the side");
    expect_true(fabsf(at[0][1]) > 1, "which is to a side at all");
}

// who runs in a circle is drawn turning on for longer than a turn that dies out (RP_FACE_TAU)
static void test_turns_on(void)
{
    const rpServer_t srv = {0, 50, 800};
    rpPlayer_t       p;
    float            speed;

    RP_Reset(&p);
    for (int i = 0; i < 20; i++) {
        const float a = i * 3 * (float)M_PI / 180;
        rpObs_t     o;

        memset(&o, 0, sizeof(o));
        o.serverTime  = 10000 + i * 50;
        o.trTime      = o.serverTime - 40;
        o.runSpeed    = 262;
        o.yaw         = i * 3.0f;
        o.velocity[0] = 262 * cosf(a);
        o.velocity[1] = 262 * sinf(a);
        o.origin[0]   = 250 * sinf(a);
        o.origin[1]   = 250 * (1 - cosf(a));
        RP_ClassifyAnim("smg_stand_run_fwd", &o.legs);
        RP_Ingest(&p, &o, &srv);
    }
    const float turned = RP_PredictYaw(&p, 150, &speed) - 57; // (of the 9 degrees they go on to turn; 4.7 when it dies out)
    expect_true(turned > 6 && turned < 9, "who runs in a circle turns on");
}

// who runs straight on past an enemy, and is then stopped by a wall that no keys explain, isn't
// drawn to the side for it
static void test_aside(void)
{
    const rpServer_t srv = {0, 50, 800};

    for (int side = -1; side <= 1; side += 2) {
        rpPlayer_t p;
        rpObs_t    o;
        float      at[2];

        RP_Reset(&p);
        for (int i = 0; i < 21; i++) {
            const int runs = i < 20;

            memset(&o, 0, sizeof(o));
            o.serverTime  = 10000 + i * 50;
            o.trTime      = o.serverTime - 40;
            o.origin[0]   = (runs ? i : 20) * 13.1f;
            o.velocity[0] = runs ? 262 : 0;
            o.runSpeed    = 262;
            o.foe         = {1, {300, side * 200.0f}, {0, 0}};
            RP_ClassifyAnim("smg_stand_run_fwd", &o.legs);
            RP_Ingest(&p, &o, &srv);
            expect_true(RP_Predict(&p, o.serverTime + 300, 0, at, NULL), "one who passes an enemy");
            if (i > 6) { // (who has just come into view may do anything. It was 0.4 before the network was taught to leave out small guesses)
                expect_true(fabsf(at[1]) < 0.25f, runs ? "straight on is drawn straight on" : "and stopped by a wall, not to the side");
            }
        }
    }
}

// a client that gets 20 snapshots a second is told the same past by a server of 20 frames a
// second and by one of 40; and one that gets all 40 has it at the same times
static void test_past(void)
{
    const int intervals[] = {50, 50, 25, 12, 10};
    rpPlayer_t p[5];

    for (int k = 0; k < 5; k++) {
        const int        apart = intervals[k];
        const rpServer_t srv   = {0, k == 1 ? 25 : apart, 800};

        RP_Reset(&p[k]);
        for (int t = 0; t <= 600; t += apart) {
            const int left = t / 200 % 2;
            rpObs_t   o;

            memset(&o, 0, sizeof(o));
            o.serverTime  = 10000 + t;
            o.trTime      = o.serverTime - 40;
            o.runSpeed    = 262;
            o.yaw         = 0.02f * t;
            o.lean        = 0.05f * t;
            o.velocity[0] = 180;
            o.velocity[1] = left ? 120 : -120;
            o.origin[0]   = t * 0.18f;
            RP_ClassifyAnim("smg_stand_run_fwd", &o.legs);
            RP_Ingest(&p[k], &o, &srv);
        }
    }
    for (int i = 0; i < RP_FACTS; i++) {
        expect_near(p[1].facts[i], p[0].facts[i], 0.001, "the same past from a faster server");
        const int past = i >= RP_FACTS_NOW && i < RP_FACTS_NOW + RP_PAST * RP_PAST_FACTS && (i - RP_FACTS_NOW) % RP_PAST_FACTS < 4;
        const int look = i >= RP_FACTS - RP_LOOK_FACTS && i < RP_FACTS - RP_LOOK_FACTS + 5;

        if (past || look) {
            expect_near(p[2].facts[i], p[0].facts[i], 0.02, "and at the same times with more snapshots");
        }
    }
    // At 80 and 100 Hz even the oldest sample needs its predecessor for the turn rate.
    for (int k : {3, 4}) {
        for (int i = RP_FACTS_NOW; i < RP_FACTS_NOW + RP_PAST * RP_PAST_FACTS; i += RP_PAST_FACTS) {
            expect_near(p[k].facts[i], 1, 0, "full history at high snapshot rates");
            expect_near(p[k].facts[i + 3], 0.2, 0.001, "turn rate at high snapshot rates");
        }
    }
}

// what a broken server sends makes nobody's place no number
static void test_broken(void)
{
    const rpServer_t srv = {0, 50, 800};

    for (float bad : {-0.3f, -1.0f, INFINITY, -INFINITY, NAN}) {
        for (int what = 0; what < 4; what++) {
            rpPlayer_t p;
            rpObs_t    o;
            float      at[2], turn;

            RP_Reset(&p);
            for (int i = 0; i < 6; i++) {
                memset(&o, 0, sizeof(o));
                o.serverTime  = 10000 + i * 50;
                o.trTime      = o.serverTime - 40;
                o.runSpeed    = 262;
                o.velocity[0] = 262;
                o.origin[0]   = i * 13.1f;
                o.torso       = RPT_FIRE;
                RP_ClassifyAnim("smg_stand_run_fwd", &o.legs);
                (what == 0 ? o.torsoTime : what == 1 ? o.pitch : what == 2 ? o.lean : o.foe.at[0]) = bad;
                o.foe.there = 1;
                RP_Ingest(&p, &o, &srv);
            }
            expect_true(RP_Predict(&p, o.serverTime + 180, 0, at, NULL) && isfinite(at[0]) && isfinite(at[1]), "a place from a broken server");
            expect_true(isfinite(RP_PredictYaw(&p, 130, &turn)) && isfinite(turn), "and a way they face");
        }
    }
}

// a player runs forward, then strafes right, as a server would show them
static void test_keys_from_velocity(void)
{
    rpPlayer_t p;
    rpServer_t srv     = {0, 50};
    float      st[4]   = {0, 0, 0, 0};
    int        trTime  = 10000;
    int        correct = 0, total = 0;

    RP_Reset(&p);
    for (int s = 0; s < 40; s++) {
        int     fwd   = s < 20 ? 127 : 0;
        int     right = s < 20 ? 0 : 127;
        rpObs_t o;

        for (int c = 0; c < 6; c++) {
            RP_PmoveStep(st, 8, fwd, right, 30.0f, 264, 0, 0);
        }
        trTime += 48;
        memset(&o, 0, sizeof(o));
        o.serverTime  = 20000 + s * 50;
        o.trTime      = trTime;
        o.origin[0]   = st[0];
        o.origin[1]   = st[1];
        o.velocity[0] = st[2];
        o.velocity[1] = st[3];
        o.yaw         = 30.0f;
        o.runSpeed    = 264;
        o.legs.cls    = RPL_MOVE;
        o.legs.run    = 1;
        o.legs.dir    = s < 20 ? RPD_FWD : RPD_RIGHT;
        RP_Ingest(&p, &o, &srv);
        if (s > 0) {
            const rpRecord_t *r   = RP_Newest(&p);
            int               key = fwd > 0 ? 7 : 5; // (127, 0) and (0, 127) in the key table
            total++;
            correct += r->key == key;
        }
    }
    expect_true(correct == total, "keys recovered from velocities");

    // steady strafing: the held keys keep the strafe speed, and the blend (which mixes
    // in a little "keys released") stays close to it and points the same way
    {
        float d[2], h;
        int   ok   = RP_Predict(&p, 20000 + 39 * 50 + 100, -1, d, &h);
        float v    = sqrtf(st[2] * st[2] + st[3] * st[3]);
        const float  keep[4] = {p.lane.x[RPM_KEEP], p.lane.y[RPM_KEEP], p.lane.vx[RPM_KEEP], p.lane.vy[RPM_KEEP]};
        float held = sqrtf(keep[0] * keep[0] + keep[1] * keep[1]);
        float dist = sqrtf(d[0] * d[0] + d[1] * d[1]);
        expect_true(ok, "a prediction");
        expect_near(held, v * 0.008f * p.lastStep, 0.05, "the held keys keep the strafe speed");
        expect_true(dist > 0.9f * v * h / 1000.0f && dist <= v * h / 1000.0f + 0.01f, "blend close to the held path");
        expect_true(d[0] * st[2] + d[1] * st[3] > 0.99f * dist * v, "same direction");
    }

    // a target before the newest record predicts no lead, and never reads
    // before the paths
    {
        float d[2] = {1, 1}, h = 1;
        int   ok   = RP_Predict(&p, 20000 + 39 * 50 - 50, -1, d, &h);
        expect_true(ok, "a prediction for a past target");
        expect_near(h, 0, 0.0001, "a past target: no horizon");
        expect_near(d[0], 0, 0.0001, "a past target: no move (x)");
        expect_near(d[1], 0, 0.0001, "a past target: no move (y)");
    }
    // a far target stays within the paths
    {
        float d[2], h;
        int   ok = RP_Predict(&p, 20000 + 39 * 50 + 100000, -1, d, &h);
        expect_true(ok && d[0] == d[0] && d[1] == d[1], "a prediction for a far target");
    }
}

// A player running forward at yaw 30, from command switchAt on (-1: never)
// strafing right instead, 6 commands of 8 ms a server frame, fed up to snapshot
// last; snapshots 10 to 10 + lost - 1 never come. Returns the newest record.
static const rpRecord_t *feed_lost(rpPlayer_t *p, int switchAt, int lost, int last)
{
    const rpServer_t srv   = {0, 50};
    float            st[4] = {0, 0, 0, 0};
    int              cmd   = 0;

    RP_Reset(p);
    for (int s = 0; s <= last; s++) {
        rpObs_t o;

        for (int c = 0; c < 6; c++, cmd++) {
            const int strafe = switchAt >= 0 && cmd >= switchAt;
            RP_PmoveStep(st, 8, strafe ? 0 : 127, strafe ? 127 : 0, 30.0f, 264, 0, 0);
        }
        if (s >= 10 && s < 10 + lost) {
            continue;
        }
        memset(&o, 0, sizeof(o));
        o.serverTime  = 20000 + s * 50;
        o.trTime      = 10000 + cmd * 8;
        o.origin[0]   = st[0];
        o.origin[1]   = st[1];
        o.velocity[0] = st[2];
        o.velocity[1] = st[3];
        o.yaw         = 30.0f;
        o.runSpeed    = 264;
        o.legs.cls    = RPL_MOVE;
        o.legs.run    = 1;
        o.legs.dir    = switchAt >= 0 && cmd > switchAt ? RPD_RIGHT : RPD_FWD;
        RP_Ingest(p, &o, &srv);
    }
    return RP_Newest(p);
}

// A snapshot lost on the way: the next one comes two server frames later. The
// keys are still found over that span, and the snapshot after is no change of
// keys. Two lost in a row are not bridged.
static void test_lost_snapshot(void)
{
    rpPlayer_t        p;
    const rpRecord_t *r;
    const int         dwell = feed_lost(&p, -1, 1, 9)->dwell;

    r = feed_lost(&p, -1, 1, 11);
    expect_true(r->trans && p.pathValid, "over one lost snapshot: the keys are found, the paths built");
    expect_true(r->key == 7 && r->sw == 0 && r->dwell == dwell + 1, "over one lost snapshot: the run held on");
    r = feed_lost(&p, -1, 1, 12);
    expect_true(r->key == 7 && r->dwell == dwell + 2, "after one lost snapshot: no change of keys");

    // The first 60 commands ran before the gap. Switch from forward
    // to right at each of the 12 possible times in the missing interval.
    for (int step = 0; step < 12; step++) {
        r = feed_lost(&p, 60 + step, 1, 11);
        expect_true(r->trans && r->key == 5 && r->sw == step * 8, "recover each switch time across a lost snapshot");
    }
    r = feed_lost(&p, 66, 1, 12);
    expect_true(r->key == 5 && r->dwell == 1, "after one lost snapshot: the strafe held on");

    r = feed_lost(&p, -1, 2, 12);
    expect_true(!r->trans && r->key < 0 && !p.pathValid, "two lost snapshots: not bridged");
}

static void test_short_intervals_and_ties(void)
{
    const rpServer_t srv = {0, 50};
    rpPlayer_t p = {};
    rpObs_t o = {};
    o.serverTime = 1000;
    o.trTime = 900;
    o.runSpeed = 264;
    RP_Ingest(&p, &o, &srv);

    // A shorter interval still has a held-key candidate, even with no previous key.
    for (int msec = 1; msec <= RP_PATH_STEP; ++msec) {
        o.serverTime += 50;
        o.trTime += msec;
        RP_Ingest(&p, &o, &srv);
        const rpRecord_t *r = RP_Newest(&p);
        expect_true(r->key == 4 && !r->sw && r->res == 0, "stationary on a partial step");
    }
    o.serverTime += 50;
    o.trTime += 300;
    RP_Ingest(&p, &o, &srv);
    expect_true(RP_Newest(&p)->key == 4 && !RP_Newest(&p)->sw, "maximum span with a partial last step");
    o.serverTime += 50;
    o.trTime += 301;
    RP_Ingest(&p, &o, &srv);
    expect_true(RP_Newest(&p)->key == -1 && !p.pathValid, "span beyond inference limit");
    // With every direction tied, the first unpenalized candidate wins.
    o.runSpeed = 0;
    o.legs.dir = RPD_FWD;
    o.serverTime += 50;
    o.trTime += 48;
    RP_Ingest(&p, &o, &srv);
    expect_true(RP_Newest(&p)->key == 4, "animation penalty breaks a zero-speed tie");
    o.legs.dir = RPD_NONE;
    o.serverTime += 50;
    o.trTime += 48;
    RP_Ingest(&p, &o, &srv);
    expect_true(RP_Newest(&p)->key == 0 && !RP_Newest(&p)->sw, "first equal candidate wins");
}

static void test_reset_on_teleport(void)
{
    rpPlayer_t p;
    rpServer_t srv = {0, 50};
    rpObs_t    o;

    RP_Reset(&p);
    memset(&o, 0, sizeof(o));
    o.serverTime = 1000;
    o.trTime     = 900;
    o.runSpeed   = 264;
    RP_Ingest(&p, &o, &srv);
    o.serverTime = 1050;
    o.trTime     = 950;
    o.origin[0]  = 2000; // no one runs 2000 units in 50 ms
    RP_Ingest(&p, &o, &srv);
    expect_true(p.count == 1, "a jump across the map starts a new history");
}

// a late command is made up for whole on an even run, which it would shake,
// and by half just after a start, which the whole would draw further off
static void test_late_command(void)
{
    for (int standing : {0, 20}) {
        const rpServer_t srv    = {0, 50};
        const int        last   = standing ? standing + 2 : 30;
        float            st[4]  = {0, 0, 0, 0};
        int              trTime = 10000;
        rpPlayer_t       p;
        rpObs_t          o;
        float            d[2], h;

        RP_Reset(&p);
        for (int s = 1; s <= last; s++) {
            const int late = s == last ? 16 : 0; // two commands of it missing

            for (int c = late / 8; c < 6 + (s % 4 == 0); c++) {
                RP_PmoveStep(st, 8, s > standing ? 127 : 0, 0, 30.0f, 262, 0, 0);
                trTime += 8;
            }
            memset(&o, 0, sizeof(o));
            o.serverTime  = 10100 + s * 50;
            o.trTime      = trTime;
            o.origin[0]   = st[0];
            o.origin[1]   = st[1];
            o.velocity[0] = st[2];
            o.velocity[1] = st[3];
            o.yaw         = 30.0f;
            o.runSpeed    = 262;
            o.legs.cls    = s > standing ? RPL_MOVE : RPL_IDLE;
            o.legs.run    = 1;
            o.legs.dir    = s > standing ? RPD_FWD : RPD_NONE;
            RP_Ingest(&p, &o, &srv);
        }
        const double late = o.serverTime - o.trTime - p.usualOffset;
        expect_true(late > 10 && late < 30, "their last command is late");
        RP_Predict(&p, o.serverTime + 100, -1, d, &h);
        expect_near(h, 100 + (standing ? 0.5 : 1.0) * late, 0.01, standing ? "after a start: half of it" : "on an even run: all of it");
    }
}

// late once, a command is made up for; late for the fourth snapshot in a row, their connection has become slower
static void test_late(void)
{
    rpPlayer_t p;
    rpServer_t srv = {0, 50};
    rpObs_t    o;
    float      d[2], h;

    RP_Reset(&p);
    memset(&o, 0, sizeof(o));
    o.runSpeed    = 264;
    o.velocity[0] = 264;
    for (int i = 0; i < 30; i++) {
        const int late = i < 26 ? 0 : 60;

        o.serverTime = 1000 + i * 50;
        o.trTime     = o.serverTime - 100 - late;
        o.origin[0]  = 264 * 0.001f * (o.trTime - 900);
        RP_Ingest(&p, &o, &srv);
        RP_Predict(&p, o.serverTime + 100, -1, d, &h);
        if (i == 25) {
            expect_near(h, 100, 0.01, "their commands on time");
        } else if (i == 26) {
            expect_true(h > 135, "late once: nearly all of it is made up for");
        }
    }
    expect_true(h > 100 && h < 106, "late for the fourth time: it stays late");
}

static void test_stall(void)
{
    rpPlayer_t p;
    rpServer_t srv = {0, 50};
    rpObs_t    o;
    float      d[2], h;

    RP_Reset(&p);
    memset(&o, 0, sizeof(o));
    o.runSpeed    = 264;
    o.velocity[0] = 264;
    // running along x, their commands reaching the server 100 ms behind its time
    for (int i = 0; i < 6; i++) {
        o.serverTime = 1000 + i * 50;
        o.trTime     = o.serverTime - 100;
        o.origin[0]  = 264 * 0.05f * i;
        RP_Ingest(&p, &o, &srv);
    }
    expect_true(RP_Predict(&p, o.serverTime + 100, -1, d, &h), "a prediction while they run");
    expect_near(h, 100, 0.01, "horizon: the 100 ms to the target, their commands on time");
    expect_true(RP_Predict(&p, o.serverTime + 200, -1, d, &h), "a prediction with a 200 ms lead");
    expect_near(h, 200, 0.01, "the whole lead, whatever its length");

    // their packets stop: the server holds them, their last command time stays
    for (int i = 0; i < 2; i++) {
        o.serverTime += 50;
        RP_Ingest(&p, &o, &srv);
    }
    expect_true(RP_Predict(&p, o.serverTime + 100, -1, d, &h), "a prediction after two silent frames");
    expect_near(h, 165, 0.01, "two silent frames: runs on by 30 ms of the backlog and half of the rest");
    expect_true(RP_Predict(&p, o.serverTime + 100, 10, d, &h), "a prediction with 10 ms of push allowed");
    expect_near(h, 110, 0.01, "the push takes what cg_remotePredictionMaxLead leaves: 10 ms");
    expect_true(RP_Predict(&p, o.serverTime + 100, 0, d, &h), "a prediction with no push allowed");
    expect_near(h, 100, 0.01, "no room: the lead only");
    o.serverTime += 50;
    RP_Ingest(&p, &o, &srv);
    expect_true(RP_Predict(&p, o.serverTime + 100, -1, d, &h) && h > 100, "three silent frames: most stalls end here, runs on");
    o.serverTime += 50;
    RP_Ingest(&p, &o, &srv);
    expect_true(RP_Predict(&p, o.serverTime + 100, -1, d, &h), "a prediction after four silent frames");
    expect_near(h, 0, 0.001, "four silent frames: held where the server has them");
    expect_near(d[0], 0, 0.001, "no displacement");
    expect_near(d[1], 0, 0.001, "none sideways either");

    // their commands land: 250 ms of running in one frame, then on time again
    o.serverTime += 50;
    o.trTime     = o.serverTime - 100;
    o.origin[0] += 264 * 0.25f;
    RP_Ingest(&p, &o, &srv);
    expect_true(p.count > 1, "a burst their commands explain keeps the history");
    expect_true(RP_Predict(&p, o.serverTime + 100, -1, d, &h), "a prediction after the burst");
    expect_near(h, 100, 0.01, "the stalled records don't drag the usual offset: the full horizon again");
}

// A player who runs evenly and whose packets come every 40 ms: their last
// command is 60 to 100 ms old in a snapshot, another age in each. Drawn from
// the snapshots as they come, one that takes over from another must not move
// them, and on average they are where they really are at the target
static void test_even_run(void)
{
    rpPlayer_t p;
    rpServer_t srv = {0, 50};
    rpObs_t    o;
    float      d[2], h, worst = 0;
    double     last = 0, sum = 0;
    int        n = 0;

    RP_Reset(&p);
    memset(&o, 0, sizeof(o));
    o.runSpeed    = 264;
    o.velocity[0] = 264;
    o.legs.cls    = RPL_MOVE;
    o.legs.run    = 1;
    o.legs.dir    = RPD_FWD;
    for (int i = 0; i < 80; i++) {
        o.serverTime = 1000 + i * 50;
        o.trTime     = (o.serverTime - 60) / 40 * 40;
        o.origin[0]  = 264 * 0.001f * o.trTime;
        RP_Ingest(&p, &o, &srv);
        // each snapshot is drawn from while the target is 75 to 125 ms past it
        for (int t = 75; t < 125; t += 4) {
            const double target = o.serverTime + t;
            double       x;

            expect_true(RP_Predict(&p, target, -1, d, &h), "a prediction of an even run");
            x = o.origin[0] + d[0] - 264 * 0.001 * target; // against one who runs evenly
            if (i >= 40) {
                if (t == 75) {
                    worst = Q_max(worst, (float)fabs(x - last));
                }
                sum += h - (t + o.serverTime - o.trTime);
                n++;
            }
            last = x;
        }
    }
    // (half the push left 20 ms of age between two snapshots: 2.6 units and more)
    expect_true(worst < 1.0f, "an even run: a new snapshot hardly moves the player");
    // 60 to 100 ms old, in steps of 10: 75 on average
    expect_near(sum / n, -75, 1.0, "an even run: their usual age is made up for, no more and no less");
}

static void test_lead(void)
{
    rpLead_t l;

    RP_LeadReset(&l);
    expect_true(RP_LeadMean(&l, 50) < 0, "no lead before any ack");
    // commands every 10 ms reach the server 90-100 ms after their serverTime
    for (int s = 0; s < 40; s++) {
        int S = 100000 + s * 50;
        RP_LeadPush(&l, S, S - 95, S - 85);
    }
    expect_near(RP_LeadMean(&l, 50), 90 + 25, 0.01, "lead = arrival delay + half a frame");
}

// the lead from our own commands against what clicks at every moment really
// wait: a picture every frameMs, commands of 10 ms, uplink ms to the server,
// server frames of 50 ms. cmdFrames 0: a command is made by the first
// picture's frame at or after its time (every frame draws); 1: by a frame of
// its own at its time, or as soon as the picture's frame, which takes work
// ms, is done (cl_movefps on the metal branch). base: the server's clock at
// the start (it runs from the server's start: 86400000 a day up)
static void check_click_lead(
    double frameMs, double uplink, double lossEvery, int cmdFrames, double work, double tolerance, int base = 0
)
{
    static rpClickLead_t l;
    static double        arrival[60000]; // by command number: time it is at the server
    static int           stamp[60000];
    static double        made[60000];
    static double        frame[120000];   // every client frame, drawn or not
    static double        picture[120000]; // the picture on screen after it
    int                  cmds = 1, given = 1, frames = 0, k = 1;
    double               shown = 0, prev = 0, truth = 0, weight = 0;
    const int            total = 20000;
    int                  serverFrame = base + 50, acked = 0;

    RP_ClickReset(&l);
    stamp[0]   = base;
    arrival[0] = base;
    made[0]    = base;
    for (double t = base + frameMs; t < base + total; t += frameMs) {
        // the frame's time as the client has it: a millisecond and its part
        const float  part = Q_min((float)(t - (int)t), 0.999f);
        const double now  = (int)t + (double)part;

        // the commands due, with a 10 ms grid
        while (now - stamp[cmds - 1] >= 10) {
            double m = stamp[cmds - 1] + 10;

            if (m < prev + work) {
                m = prev + work;
            }
            if (!cmdFrames || m >= now) {
                m = now; // this frame makes it
            } else if (!frames || frame[frames - 1] != m) {
                frame[frames]   = m;
                picture[frames] = shown;
                frames++;
            }
            stamp[cmds]   = stamp[cmds - 1] + 10;
            made[cmds]    = m;
            arrival[cmds] = m + uplink;
            if (lossEvery > 0 && (int)(cmds / lossEvery) != (int)((cmds - 1) / lossEvery)) {
                arrival[cmds] += 60; // held up
            }
            if (arrival[cmds] < arrival[cmds - 1]) {
                arrival[cmds] = arrival[cmds - 1];
            }
            cmds++;
        }
        // the cgame's frame
        for (; given < cmds; given++) {
            RP_ClickCmd(&l, stamp[given], made[given]);
        }
        RP_ClickFrame(&l, (int)t, part, 10, 0);
        frame[frames]   = now;
        picture[frames] = shown = now; // its moment, not its millisecond
        frames++;
        prev = now;

        // server frames that came by now
        while (serverFrame + uplink <= t) {
            while (acked + 1 < cmds && arrival[acked + 1] <= serverFrame) {
                acked++;
            }
            RP_ClickAck(&l, serverFrame, stamp[acked]);
            serverFrame += 50;
        }
    }
    // the same clicks by hand: one made between two client frames is read by
    // the second, goes in the first command made from then on and fires on the
    // first server frame at or after it has arrived; those of the 64 server
    // frames the mean is of
    for (int g = 1; g < frames; g++) {
        double S;

        while (k < cmds && made[k] < frame[g] - 0.0001) {
            k++; // made before this frame: not this frame's
        }
        if (k == cmds) {
            break;
        }
        S = 50.0 * ceil(arrival[k] / 50.0);
        if (S > serverFrame - 50 - 64 * 50 && S <= serverFrame - 50) {
            truth += (S - picture[g - 1]) * (frame[g] - frame[g - 1]);
            weight += frame[g] - frame[g - 1];
        }
    }
    expect_true(RP_ClickMean(&l) > 0, "a lead from our own commands");
    expect_near(RP_ClickMean(&l), truth / weight, tolerance, "the lead of our own commands is what clicks wait");
    // the aim's own delay by hand: a server frame fires with the view of the newest command it has,
    // which is the picture drawn before the frame that made that command
    {
        double sum = 0;
        int    n = 0, c = 0, g = 0;

        for (int S = (serverFrame - 50) - 63 * 50; S <= serverFrame - 50; S += 50) {
            while (c + 1 < cmds && arrival[c + 1] <= S) {
                c++;
            }
            while (g + 1 < frames && frame[g + 1] < made[c] - 0.0001) {
                g++;
            }
            sum += S - picture[g]; // (a frame that only makes commands shows the picture before it)
            n++;
        }
        expect_true(RP_AimMean(&l) > 0, "the aim's delay from our own commands");
        expect_near(RP_AimMean(&l), sum / n, tolerance > 1 ? 4 : 1.0, "the aim's delay is what the newest view waits");
        expect_true(RP_AimMean(&l) < RP_ClickMean(&l), "the newest view is younger than the average click");
    }
}

// snapshots lost on the way: a picture every 10 ms, its click in the command
// 10 ms after it, server frames of 50 ms that have run the commands up to
// 40 ms before them. A snapshot that follows the one before has five clicks,
// which waited 90, 80, 70, 60 and 50 ms: 70. The one after `lost` lost ones
// has theirs too, which fired a frame or more before it
static float click_lead_with_lost(int frameMsec, int lost, int *measured)
{
    static rpClickLead_t l;
    rpClick_t            c;
    int                  picture = 1010;

    RP_ClickReset(&l);
    memset(&c, 0, sizeof(c));
    c.msec = 10;
    for (int s = 0; s < 40; s++) {
        const int S = 1100 + s * 50;

        for (; picture < S + 20; picture += 10) {
            c.picture = picture;
            c.stamp   = picture + 10;
            RP_ClickPush(&l, &c);
        }
        if (s >= 20 && s < 20 + lost) {
            continue;
        }
        l.frameMsec = frameMsec;
        RP_ClickAck(&l, S, S - 40);
    }
    *measured = l.count;
    return RP_ClickMean(&l);
}

static void test_click_lead_lost_snapshots(void)
{
    int n;

    expect_near(click_lead_with_lost(50, 0, &n), 70, 0.01, "no snapshot lost: what the clicks wait");
    expect_true(n == 40, "no snapshot lost: every one is measured");
    // on the next one's time they would be 71.25 and 73.75
    expect_near(click_lead_with_lost(50, 1, &n), 70, 0.01, "a lost snapshot's clicks are not timed by the next one");
    expect_true(n == 38, "the snapshot after a lost one measures nothing");
    expect_near(click_lead_with_lost(50, 2, &n), 70, 0.01, "two lost snapshots' clicks are not timed by the next one");
    expect_true(n == 37, "the snapshot after two lost ones measures nothing");
    // the server's frame unknown: as before
    expect_near(click_lead_with_lost(0, 1, &n), 71.25, 0.01, "no server frame known: every snapshot is measured");
    expect_true(n == 39, "no server frame known: every snapshot is measured");
    // a server that sends one frame in two: which frame ran a command is never known
    expect_true(click_lead_with_lost(25, 0, &n) < 0 && n == 1, "a snapshot every other server frame: only the first is measured");
}

static void test_click_lead(void)
{
    static rpClickLead_t l;
    rpClick_t            c;

    RP_ClickReset(&l);
    expect_true(RP_ClickMean(&l) < 0, "no lead before any ack");
    expect_true(RP_AimMean(&l) < 0, "no aim's delay before any ack");
    for (int cmdFrames = 0; cmdFrames <= 1; cmdFrames++) {
        check_click_lead(1000.0 / 30, 70, 0, cmdFrames, 0.3, 0.05);
        check_click_lead(1000.0 / 60, 70, 0, cmdFrames, 0.3, 0.05);
        check_click_lead(8, 71, 0, cmdFrames, 0.3, 0.05);
        check_click_lead(7, 73, 0, cmdFrames, 0.3, 0.05);
        check_click_lead(1000.0 / 240, 70, 0, cmdFrames, 0.3, 0.05);
        check_click_lead(2, 72, 0, cmdFrames, 0.3, 0.05);
        // a picture's frame that is still at work when a command is due
        check_click_lead(1000.0 / 60, 77, 0, cmdFrames, 12, 0.05);
        check_click_lead(7, 73, 0, cmdFrames, 6.5, 0.05);
        // commands held up on the way are left out of the mean
        check_click_lead(4, 40, 100, cmdFrames, 0.3, 2.5);
        // a server up a day and three days: the clock past what a float holds to
        // the millisecond (8 and 16 ms apart), measured as at its start
        check_click_lead(1000.0 / 240, 70, 0, cmdFrames, 0.3, 0.05, 86400000);
        check_click_lead(7, 73, 0, cmdFrames, 0.3, 0.05, 259200000);
    }

    // the sub-grid: a click read by a picture's frame that makes no command, the
    // frame before in the first half of the step, goes half a step sooner, or
    // in that frame when it is past the half
    RP_ClickReset(&l);
    RP_ClickFrame(&l, 995, 0, 10, 1);
    RP_ClickCmd(&l, 1000, 1000);
    RP_ClickFrame(&l, 1003, 0.25f, 10, 1);
    expect_near(l.clicks[l.head - 1].early, 5, 0.001, "a click before the half step: half a step sooner");
    expect_near(l.clicks[l.head - 1].msec, 3.25, 0.001, "the picture's clicks since the command's frame");
    RP_ClickFrame(&l, 1007, 0.5f, 10, 1);
    expect_near(l.clicks[l.head - 1].early, 2.5, 0.001, "a click read past the half step: sent by that frame");
    expect_true(l.clicks[l.head - 1].picture == 1003.25 && l.clicks[l.head - 1].stamp == 1010, "on the picture it saw, for the next command");
    RP_ClickFrame(&l, 1009, 0, 10, 1);
    expect_near(l.clicks[l.head - 1].early, 0, 0.001, "a click after a frame past the half step waits for the grid");

    // a map change: what waits from before it goes
    RP_ClickReset(&l);
    memset(&c, 0, sizeof(c));
    c.msec = 4;
    for (int i = 0; i < 50; i++) {
        c.picture = 100000 + i * 4;
        c.stamp   = c.picture + 5;
        RP_ClickPush(&l, &c);
    }
    c.picture = 500;
    c.stamp   = 505;
    RP_ClickPush(&l, &c);
    expect_true((l.head - l.tail + RP_CLICKS) % RP_CLICKS == 1, "only the new game's click waits");
    for (int s = 0; s < 8; s++) {
        RP_ClickAck(&l, 550 + s * 50, 505 + s * 50);
    }
    expect_true(l.head != l.tail || l.count > 0, "clicks of the new game are measured");
    expect_true(l.count == 1, "one click, one snapshot of it");

    // more clicks than there is room for, none acked: the oldest go
    RP_ClickReset(&l);
    for (int i = 0; i < RP_CLICKS * 3; i++) {
        c.picture = 1000 + i;
        c.stamp   = c.picture + 5;
        RP_ClickPush(&l, &c);
    }
    expect_true((l.head - l.tail + RP_CLICKS) % RP_CLICKS == RP_CLICKS - 1, "a full queue keeps the newest");
}

static void test_learn(void)
{
    rpLearn_t  l;
    rpServer_t srv = {0, 50};
    rpAnim_t   fwd = {RPL_MOVE, RPD_FWD, 0, 1, 0};
    rpAnim_t   str = {RPL_MOVE, RPD_LEFT, 0, 1, 0};

    RP_LearnReset(&l);
    for (int i = 0; i < 8; i++) {
        const float ahead[3] = {0, 263.875f, 0};
        RP_LearnObserve(&l, &srv, 51, &fwd, ahead, 90);
    }
    expect_true(RP_LearnRunSpeed(&l, 51) == 264, "run speed learned per weapon");
    for (int i = 0; i < 10; i++) {
        const float left[3] = {-264 * 0.843f, 0, 0};
        RP_LearnObserve(&l, &srv, 51, &str, left, 90);
    }
    expect_true(srv.oldCmdScale == 1, "fast strafing means the old PM_CmdScale");
}

// feeds a player who holds the same keys, until they run evenly
static void feed_even(rpPlayer_t *p, int fwd, int right, float yaw, int speed, int runSpeed, int dir, int run)
{
    const rpServer_t srv   = {0, 50};
    float            st[4] = {0, 0, 0, 0};

    RP_Reset(p);
    for (int s = 1; s <= 30; s++) {
        rpObs_t o;

        for (int c = 0; c < 6; c++) {
            RP_PmoveStep(st, 8, fwd, right, yaw, speed, 0, 0);
        }
        memset(&o, 0, sizeof(o));
        o.serverTime  = 20000 + s * 50;
        o.trTime      = 10000 + s * 48;
        o.origin[0]   = st[0];
        o.origin[1]   = st[1];
        o.velocity[0] = truncf(st[2] * 8) / 8;
        o.velocity[1] = truncf(st[3] * 8) / 8;
        o.yaw         = yaw;
        o.runSpeed    = runSpeed;
        o.legs.cls    = RPL_MOVE;
        o.legs.run    = run;
        o.legs.dir    = dir;
        RP_Ingest(p, &o, &srv);
    }
}

// Players who run on evenly are run on at the speed they have, whatever their
// weapon's run speed is taken to be. Recorded matches had them speed up or slow
// down to a wrong one about a third of the time: a run forward and sideways
// (forward legs, 0.928 of the speed) was learned as the weapon's run speed, and
// with no weapon in the hands none was.
static void test_even_run_speed(void)
{
    static const struct {
        int         fwd, right, speed, runSpeed, dir, run;
        const char *what;
    } cases[] = {
        {127, 0, 275, 264, RPD_FWD, 1, "no weapon in the hands: faster than the run speed taken"},
        {127, 0, 220, 264, RPD_FWD, 1, "slower than the run speed taken"},
        {127, 127, 262, 262, RPD_FWD, 1, "forward and right"},
        {127, -127, 262, 243, RPD_FWD, 1, "forward and left, its speed once taken for the run speed"},
        {0, 127, 262, 243, RPD_RIGHT, 1, "strafing"},
        {-127, 0, 262, 243, RPD_BACK, 1, "backward"},
        {-127, -127, 262, 243, RPD_BACK, 1, "backward and left"},
        {127, 0, 157, 243, RPD_FWD, 0, "walking"},
    };

    for (const auto &c : cases) {
        rpPlayer_t  p;
        const float yaw = 30.0f;

        feed_even(&p, c.fwd, c.right, yaw, c.speed, c.runSpeed, c.dir, c.run);
        const rpRecord_t *r = RP_Newest(&p);
        float             d[2], h;

        expect_true(r->key == (c.fwd > 0 ? 2 : c.fwd < 0 ? 0 : 1) * 3 + (c.right > 0 ? 2 : c.right < 0 ? 0 : 1), c.what);
        expect_true(r->res < 1, c.what);
        RP_Predict(&p, r->obs.serverTime + 150, -1, d, &h);
        for (int i = 0; i < 2; i++) {
            expect_near((i ? p.lane.y : p.lane.x)[RPM_KEEP], r->obs.velocity[i] * p.lastStep * 0.008f, 0.5f, c.what);
        }
    }

    // and the weapon's run speed comes from running straight ahead alone
    rpLearn_t   l;
    rpServer_t  srv  = {0, 50};
    rpAnim_t    legs = {RPL_MOVE, RPD_FWD, 0, 1, 0};
    const float ahead[3] = {262, 0, 0}, aside[3] = {262 * 0.928f * cosf(0.70511f), -262 * 0.928f * sinf(0.70511f), 0};

    RP_LearnReset(&l);
    for (int i = 0; i < 9; i++) {
        RP_LearnObserve(&l, &srv, 0, &legs, ahead, 0);
    }
    for (int i = 0; i < 30; i++) {
        RP_LearnObserve(&l, &srv, 0, &legs, aside, 0);
    }
    expect_true(RP_LearnRunSpeed(&l, 0) == 262, "a run forward and sideways teaches no run speed");
}

// A new track gets the server's speeds for this weapon, including a
// separate walk speed. No estimate follows the player to another weapon.
static void test_shared_speeds(void)
{
    rpLearn_t  learn = {};
    rpServer_t srv   = {0, 50, 800, &learn};
    rpPlayer_t a = {}, b = {};
    rpObs_t    o = {};

    o.weapon   = 51;
    o.runSpeed = 264;
    o.legs     = {RPL_MOVE, RPD_FWD, 0, 1};
    auto move = [&](rpPlayer_t &p, float x, float y) {
        o.serverTime += 50;
        o.trTime += 50;
        o.velocity[0] = x;
        o.velocity[1] = y;
        RP_Ingest(&p, &o, &srv);
        return RP_Newest(&p)->W;
    };

    move(a, 260, 0);
    o.yaw = 90;
    move(a, 0, 260);
    expect_true(move(b, 0, 0) == 264, "small dip in a turn leaves the weapon speed alone");

    RP_Reset(&b);
    o.yaw = 0;
    move(a, 220, 0);
    o.yaw = 90;
    move(a, 0, 220);
    expect_true(move(b, 0, 0) == 220, "a steady turn tells another runner the weapon speed");
    o.legs.run = 0;
    move(a, 0, 135);
    move(a, 0, 135);
    RP_Reset(&b);
    expect_true(move(b, 0, 0) == 135, "walk speed shared separately");
    o.legs.run = 1;
    RP_Reset(&b);
    expect_true(move(b, 0, 0) == 220, "walking leaves the run speed intact");

    o.weapon = 52;
    expect_true(move(a, 0, 0) == 264, "weapon switch uses the new weapon");
    o.weapon = 51;
    RP_LearnReset(&learn);
    expect_true(move(b, 0, 0) == 264, "clearing the server leaves no player speed");

    // A slope or a repeated command must not set a speed for others.
    o.velocity[2] = 90;
    move(a, 0, 200);
    move(a, 0, 200);
    o.velocity[2] = 0;
    o.trTime -= 50;
    move(a, 0, 200);
    RP_Reset(&b);
    expect_true(move(b, 0, 0) == 264, "no speed from a slope or a stalled command");
}

// the path is run only as far as a frame needs it: in whatever order the
// frames ask, they get what a fresh one does
static void test_path_order(void)
{
    static const int leads[] = {100, 104, 148, 60, 0, 310, 220, 500, 7};
    rpPlayer_t       p, fresh;

    feed_even(&p, 127, 127, 30.0f, 262, 262, RPD_FWD, 1);
    fresh = p;
    for (int lead : leads) {
        rpPlayer_t  q = fresh;
        float       a[2], b[2];
        const double target = RP_Newest(&p)->obs.serverTime + lead;

        RP_Predict(&p, target, -1, a, NULL);
        RP_Predict(&q, target, -1, b, NULL);
        expect_true(a[0] == b[0] && a[1] == b[1], "the same prediction in any order");
    }
}

// an even animation whose time was rounded up or down runs on at the server's clock
static void test_rounded_anim_time(void)
{
    for (float step : {0.04f, 0.05f, 0.06f}) {
        const rpSlot_t prev = {3, 1.00f, 1}, cur = {3, 1.00f + step, 1};
        expect_near(RP_PredictAnimTime(&prev, &cur, 50, 100, 9, 1), 1.00f + step + 0.1f, 0.0001f, "a rounded step is an even one");
    }
    const rpSlot_t prev = {3, 1.00f, 1}, cur = {3, 1.02f, 1};
    expect_near(RP_PredictAnimTime(&prev, &cur, 50, 100, 9, 1), 1.06f, 0.0001f, "a slow one keeps its pace");
}

// a takeoff animation on the ground announces the jump a server frame ahead
static void test_jump_announced(void)
{
    rpPlayer_t p;
    rpServer_t srv = {0, 50};
    rpObs_t    o;
    rpAnim_t   a;

    RP_ClassifyAnim("smg_jump_takeoff", &a);
    expect_true(a.cls == RPL_JUMP && a.takeoff, "a standing takeoff is one");
    RP_ClassifyAnim("rifle_jump_run_takeoff", &a);
    expect_true(a.cls == RPL_JUMP && a.takeoff && a.run, "a running takeoff is one");
    RP_ClassifyAnim("smg_jump_run", &a);
    expect_true(a.cls == RPL_JUMP && !a.takeoff, "the jump itself isn't");

    RP_Reset(&p);
    memset(&o, 0, sizeof(o));
    o.runSpeed = 264;
    RP_ClassifyAnim("smg_stand_idle", &o.legs);
    o.serverTime = 1000;
    o.trTime     = 950;
    RP_Ingest(&p, &o, &srv);
    expect_true(RP_Newest(&p)->jumpIn == 0, "standing: no jump");

    RP_ClassifyAnim("smg_jump_takeoff", &o.legs);
    o.serverTime = 1050;
    o.trTime     = 1000;
    RP_Ingest(&p, &o, &srv);
    expect_true(RP_Newest(&p)->jumpIn == RP_JUMP_DELAY, "the takeoff animation on the ground: the jump comes a frame on");

    // on a slope the ground gives some vertical speed
    RP_Reset(&p);
    RP_ClassifyAnim("smg_stand_run_fwd", &o.legs);
    o.velocity[0] = 250;
    o.velocity[2] = -60;
    o.serverTime  = 1000;
    o.trTime      = 950;
    RP_Ingest(&p, &o, &srv);
    RP_ClassifyAnim("smg_jump_run_takeoff", &o.legs);
    o.serverTime = 1050;
    o.trTime     = 1000;
    RP_Ingest(&p, &o, &srv);
    expect_true(RP_Newest(&p)->jumpIn == RP_JUMP_DELAY, "a takeoff on a slope too");
    o.velocity[0] = 0;

    o.serverTime  = 1100;
    o.trTime      = 1050;
    o.velocity[2] = 299.25f;
    RP_Ingest(&p, &o, &srv);
    expect_true(RP_Newest(&p)->jumpIn == 0 && RP_Newest(&p)->air, "with its speed it is a jump under way");

    // at 30 frames a second the jump comes on the second frame (66 ms)
    srv.frameMsec = 33;
    RP_Reset(&p);
    o.velocity[2] = 0;
    RP_ClassifyAnim("smg_stand_idle", &o.legs);
    o.serverTime = 2000;
    o.trTime     = 1950;
    RP_Ingest(&p, &o, &srv);
    RP_ClassifyAnim("smg_jump_takeoff", &o.legs);
    o.serverTime = 2033;
    o.trTime     = 1983;
    RP_Ingest(&p, &o, &srv);
    expect_true(RP_Newest(&p)->jumpIn == 66, "the first server frame from the delay on");
}

// the pose: each part runs on by the server's rule from two snapshots
static void test_pose_lean(void)
{
    // AA multiplayer: 40 degrees at most, gain 10, at least 4 deg/s, recovery 15
    const float max = 40, add = 10, speed = 4, recover = 15;
    float       lean = -18.74f;

    // the lean key held: bg_pmove's own steps (bg_lean.h)
    for (int t = 0; t < 104; t += 8) {
        lean = PM_LeanLeft(lean, 0.008f, max, add, speed);
    }
    expect_near(RP_PredictLean(0, -18.74f, 104, max, add, speed, recover), lean, 0.01, "a growing lean goes on as PM_LeanLeft");
    expect_true(lean < -31.0f && lean > -34.0f, "about two thirds of the rest in 100 ms");
    expect_near(RP_PredictLean(0, 18.74f, 104, max, add, speed, recover), -lean, 0.01, "and to the right");
    expect_near(RP_PredictLean(-30, -39, 300, max, add, speed, recover), -40, 0.01, "never past the limit");
    expect_true(RP_PredictLean(10, -5, 300, max, add, speed, recover) < -35, "through upright, on to the other side");

    // let go: 15 times the lean a second
    expect_near(RP_PredictLean(-40, -34, 100, max, add, speed, recover), -34 * pow(1 - 0.008 * 15, 12) * (1 - 0.004 * 15), 0.01, "a shrinking lean recovers");
    expect_near(RP_PredictLean(5, 1, 300, max, add, speed, recover), 0, 1e-6, "and stops upright");
    expect_near(RP_PredictLean(-5, -1, 300, max, add, speed, recover), 0, 1e-6, "from the left too");
    // back to exactly upright: recovered, from either side (from the right it was
    // taken for crossing over, and run on out to the left)
    expect_near(RP_PredictLean(0.11f, 0, 100, max, add, speed, recover), 0, 1e-6, "back upright from the right stays upright");
    expect_near(RP_PredictLean(-0.11f, 0, 100, max, add, speed, recover), 0, 1e-6, "back upright from the left stays upright");
    expect_near(RP_PredictLean(6, 0, 100, max, add, speed, recover), 0, 1e-6, "a big lean back upright stays upright");
    expect_true(RP_PredictLean(0.11f, -0.2f, 300, max, add, speed, recover) < -35, "past upright to the left goes on out");
    expect_true(RP_PredictLean(-10, 5, 300, max, add, speed, recover) > 35, "through upright from the left, on to the other side");
    expect_true(RP_PredictLean(0, 0.2f, 300, max, add, speed, recover) > 35, "out from upright goes on out");

    // no change, no horizon, no leaning allowed
    expect_near(RP_PredictLean(-40, -40, 150, max, add, speed, recover), -40, 1e-6, "a held lean stays");
    expect_near(RP_PredictLean(0, 0, 150, max, add, speed, recover), 0, 1e-6, "upright stays");
    expect_near(RP_PredictLean(0, -18, 0, max, add, speed, recover), -18, 1e-6, "no horizon, no change");
    expect_near(RP_PredictLean(0, -18, 150, 0, add, speed, recover), -18, 1e-6, "no leaning on this server");
}

static void test_pose_blend(void)
{
    float out[2];

    {
        // a crossblend of 0.2 s starting: a quarter a frame
        const rpSlot_t prev[2] = {{10, 0.3f, 1.0f}, {-1, 0, 0}};
        const rpSlot_t cur[2]  = {{10, 0.35f, 0.75f}, {22, 0.05f, 0.25f}};

        RP_PredictBlend(prev, cur, 50, 100, out);
        expect_near(out[0], 0.25, 1e-4, "the old animation goes out at the frame's rate");
        expect_near(out[1], 0.75, 1e-4, "and the new one comes in");
        RP_PredictBlend(prev, cur, 50, 150, out);
        expect_near(out[0], 0, 1e-6, "the blend ends");
        expect_near(out[1], 1, 1e-6, "on the new one alone");
        RP_PredictBlend(prev, cur, 50, 320, out);
        expect_true(out[0] == 0 && out[1] == 1, "and stays there");
        RP_PredictBlend(prev, cur, 50, 0, out);
        expect_true(out[0] == 0.75f && out[1] == 0.25f, "nothing ahead, the snapshot's weights");
    }
    {
        const rpSlot_t same[2] = {{10, 0.3f, 1.0f}, {-1, 0, 0}};

        RP_PredictBlend(same, same, 50, 150, out);
        expect_true(out[0] == 1.0f && out[1] == 0, "no blend, no change");
    }
    {
        // the second slot coming in
        const rpSlot_t prev[2] = {{22, 0.1f, 0.5f}, {10, 0.3f, 0.5f}};
        const rpSlot_t cur[2]  = {{22, 0.15f, 0.25f}, {10, 0.35f, 0.75f}};

        RP_PredictBlend(prev, cur, 50, 25, out);
        expect_near(out[0], 0.125, 1e-4, "half a frame on, half a step");
        expect_near(out[1], 0.875, 1e-4, "half a frame on, half a step in");
    }
    {
        // the torso's animation stopping: one going out, nothing in its place
        const rpSlot_t prev[2] = {{31, 0.5f, 0.75f}, {-1, 0, 0}};
        const rpSlot_t cur[2]  = {{31, 0.55f, 0.5f}, {-1, 0, 0}};

        RP_PredictBlend(prev, cur, 50, 50, out);
        expect_near(out[0], 0.25, 1e-4, "a lone animation goes on out");
        RP_PredictBlend(prev, cur, 50, 200, out);
        expect_true(out[0] == 0 && out[1] == 0, "to nothing");
    }
}

static void test_pose_animtime(void)
{
    const rpSlot_t prev = {10, 0.30f, 1.0f}, cur = {10, 0.35f, 1.0f};
    const rpSlot_t wrapped = {10, 0.03f, 1.0f}, paused = {10, 0.30f, 1.0f}, other = {11, 0.02f, 1.0f};

    expect_near(RP_PredictAnimTime(&prev, &cur, 50, 40, 0.4f, 1), 0.39, 1e-4, "an animation runs on at the server's clock");
    expect_near(RP_PredictAnimTime(&prev, &cur, 50, 100, 0.4f, 1), 0.05, 1e-4, "one that repeats starts over");
    expect_near(RP_PredictAnimTime(&prev, &cur, 50, 100, 0.4f, 0), 0.4, 1e-4, "one that doesn't stops at its end");
    expect_near(RP_PredictAnimTime(&cur, &wrapped, 50, 100, 0.4f, 1), 0.13, 1e-4, "started over between the snapshots");
    expect_near(RP_PredictAnimTime(&prev, &paused, 50, 100, 0.4f, 1), 0.30, 1e-4, "a paused one stays");
    expect_near(RP_PredictAnimTime(&prev, &other, 50, 100, 0.4f, 1), 0.12, 1e-4, "a new animation runs at the clock");
    expect_near(RP_PredictAnimTime(NULL, &cur, 50, 100, 0.4f, 1), 0.05, 1e-4, "nothing before it, the clock");
    expect_near(RP_PredictAnimTime(&prev, &cur, 50, 0, 0.4f, 1), 0.35, 1e-6, "nothing ahead, the snapshot's time");
}

static void test_pose_turning(void)
{
    rpAnim_t left, right, fwd, idle, crouchLeft, jump;

    RP_ClassifyAnim("smg_stand_run_left", &left);
    RP_ClassifyAnim("smg_stand_run_right", &right);
    RP_ClassifyAnim("smg_stand_run_fwd", &fwd);
    RP_ClassifyAnim("smg_stand_idle", &idle);
    RP_ClassifyAnim("smg_crouch_run_left", &crouchLeft);
    RP_ClassifyAnim("smg_jump_run_takeoff", &jump);
    expect_true(RP_LegsTurning(&left, 0.7f, &right, 0.3f), "left crossblending to right is a change of direction");
    expect_true(RP_LegsTurning(&fwd, 0.1f, &left, 0.9f), "and forward to left");
    expect_true(RP_LegsTurning(&crouchLeft, 0.5f, &right, 0.5f), "and one that crouches as well");
    expect_true(!RP_LegsTurning(&left, 1.0f, &right, 0.0f), "a run alone is none");
    expect_true(!RP_LegsTurning(&left, 0.0f, &right, 1.0f), "in either slot");
    expect_true(!RP_LegsTurning(&left, 0.5f, &crouchLeft, 0.5f), "crouching while running on the same way is none");
    expect_true(!RP_LegsTurning(&idle, 0.5f, &left, 0.5f), "starting to run is none");
    expect_true(!RP_LegsTurning(&left, 0.5f, &idle, 0.5f), "nor stopping");
    expect_true(!RP_LegsTurning(&left, 0.5f, &jump, 0.5f), "nor a jump out of a run");
}

static void test_newest_legs(void)
{
    // a crossblend as the server sends it: the new animation comes into the free
    // slot, takes the weight over in four frames, then the old slot is emptied
    const int   run = 387, other = 388;
    int         index[2], last[2];
    float       w[2], lastW[2];
    int         slot;

    index[0] = run; index[1] = 0; w[0] = 1.0f; w[1] = 0.0f;
    expect_true(RP_NewestLegs(index, w, NULL, NULL, 0) == 0, "no snapshot before: the heavier slot");
    last[0] = run; last[1] = 0; lastW[0] = 1.0f; lastW[1] = 0.0f;
    index[1] = other; w[0] = 0.749f; w[1] = 0.251f;
    slot = RP_NewestLegs(index, w, last, lastW, 0);
    expect_true(slot == 1, "the slot whose animation changed");
    last[1] = other; lastW[0] = 0.749f; lastW[1] = 0.251f;
    w[0] = 0.502f; w[1] = 0.502f;
    slot = RP_NewestLegs(index, w, last, lastW, slot);
    expect_true(slot == 1, "then the one whose weight rises");
    lastW[0] = 0.251f; lastW[1] = 0.749f;
    index[0] = 0; w[0] = 0.0f; w[1] = 1.0f;
    slot = RP_NewestLegs(index, w, last, lastW, slot);
    expect_true(slot == 1, "not the slot the server just emptied");
    last[0] = 0; lastW[0] = 0.0f; lastW[1] = 1.0f;
    slot = RP_NewestLegs(index, w, last, lastW, slot);
    expect_true(slot == 1, "and it stays");
    // both change at once (snapshots lost): the rising one, else the heavier
    index[0] = other; index[1] = run; w[0] = 0.9f; w[1] = 0.1f;
    last[0] = run; last[1] = other; lastW[0] = 0.2f; lastW[1] = 0.8f;
    expect_true(RP_NewestLegs(index, w, last, lastW, 1) == 0, "both changed: the one that rose");
    // nothing changes and the kept slot has lost its weight
    last[0] = other; last[1] = run; lastW[0] = 0.9f; lastW[1] = 0.1f;
    expect_true(RP_NewestLegs(index, w, last, lastW, 1) == 0, "the heavier one when nothing moves");
}

static void test_pose_rhythm(void)
{
    rpAnim_t   left, right, fwd, idle, jump, crouchLeft;
    rpRhythm_t r;

    RP_ClassifyAnim("smg_stand_run_left", &left);
    RP_ClassifyAnim("smg_stand_run_right", &right);
    RP_ClassifyAnim("smg_stand_run_fwd", &fwd);
    RP_ClassifyAnim("smg_stand_idle", &idle);
    RP_ClassifyAnim("smg_jump_run_takeoff", &jump);
    RP_ClassifyAnim("smg_crouch_run_left", &crouchLeft);

    expect_true(RP_LegsAlone(&left, 1.0f, &right, 0.0f), "a run alone");
    expect_true(RP_LegsAlone(&idle, 0.0f, &crouchLeft, 1.0f), "in either slot, crouched too");
    expect_true(!RP_LegsAlone(&left, 0.5f, &right, 0.5f), "not two runs");
    expect_true(!RP_LegsAlone(&left, 0.5f, &crouchLeft, 0.5f), "not one crouching on the same way");
    expect_true(!RP_LegsAlone(&idle, 1.0f, &left, 0.0f), "not standing");
    expect_true(!RP_LegsAlone(&left, 0.0f, &right, 0.0f), "not nothing");

    memset(&r, 0, sizeof(r));
    RP_RhythmObserve(&r, 1000, &idle);
    RP_RhythmObserve(&r, 1050, &left);
    expect_true(r.dir == RPD_LEFT && r.since == 1050 && r.hold == 0, "starting to run begins a hold, none before it");
    expect_true(!RP_RhythmDue(&r, 5000, 190, 50), "no hold known: never due");
    RP_RhythmObserve(&r, 1100, &left);
    RP_RhythmObserve(&r, 1350, &right);
    expect_true(r.dir == RPD_RIGHT && r.since == 1350 && r.hold == 300, "a switch after 300 ms");
    RP_RhythmObserve(&r, 1400, &right);
    expect_true(r.since == 1350 && r.hold == 300, "running on changes nothing");
    expect_true(!RP_RhythmDue(&r, 250, 190, 50), "not due before the last hold is up");
    expect_true(!RP_RhythmDue(&r, 300, 190, 50), "nor when it just is");
    expect_true(RP_RhythmDue(&r, 301, 190, 50), "due once past it");
    expect_true(RP_RhythmDue(&r, 540, 190, 50), "for as long as a switch made then could not have shown");
    expect_true(!RP_RhythmDue(&r, 541, 190, 50), "then they are holding on");
    expect_true(RP_RhythmDue(&r, 400, 100, 50) && !RP_RhythmDue(&r, 451, 100, 50), "a shorter lead, a shorter wait");
    RP_RhythmObserve(&r, 2350, &left);
    expect_true(r.hold == 1000 && r.since == 2350, "a long hold is the new rhythm");
    expect_true(!RP_RhythmDue(&r, 600, 190, 50), "and nothing is due at the old one");
    RP_RhythmObserve(&r, 2400, &crouchLeft);
    expect_true(r.hold == 1000 && r.since == 2350, "crouching on the same way is no switch");
    RP_RhythmObserve(&r, 2600, &jump);
    expect_true(r.dir == RPD_NONE && r.hold == 0, "a jump ends the rhythm");
    expect_true(!RP_RhythmDue(&r, 1100, 190, 50), "so nothing is due");
    RP_RhythmObserve(&r, 3000, &right);
    RP_RhythmObserve(&r, 3200, &idle);
    RP_RhythmObserve(&r, 3500, &right);
    RP_RhythmObserve(&r, 3900, &left);
    expect_true(r.hold == 400, "stopping in between: the hold counts from the new start");
    RP_RhythmObserve(&r, 4100, &fwd);
    expect_true(r.dir == RPD_FWD && r.hold == 200, "any change of the legs' direction counts");
}

static void test_pose_timegap(void)
{
    expect_near(RP_AnimTimeGap(0.30f, 0.50f, 0.8f, 1), -0.20, 1e-5, "shown behind");
    expect_near(RP_AnimTimeGap(0.50f, 0.30f, 0.8f, 1), 0.20, 1e-5, "shown ahead");
    expect_near(RP_AnimTimeGap(0.75f, 0.05f, 0.8f, 1), -0.10, 1e-5, "the shorter way round one that repeats");
    expect_near(RP_AnimTimeGap(0.05f, 0.75f, 0.8f, 1), 0.10, 1e-5, "either way");
    expect_near(RP_AnimTimeGap(0.75f, 0.05f, 0.8f, 0), 0.70, 1e-5, "straight in one that doesn't repeat");
    expect_near(RP_AnimTimeGap(0.30f, 0.50f, 0.0f, 1), -0.20, 1e-5, "and in one without a length");
}

static void test_pose_slot_replaced(void)
{
    expect_true(!RP_SlotReplaced(381, 0.8f, 381), "the same animation goes on in its slot");
    expect_true(RP_SlotReplaced(381, 0.8f, 387), "another animation in the slot: the one drawn fades out");
    expect_true(RP_SlotReplaced(381, 0.8f, -1), "and so it does when the slot is emptied");
    expect_true(!RP_SlotReplaced(-1, 0.0f, 387), "a slot drawn empty has nothing to fade out");
    expect_true(!RP_SlotReplaced(381, 0.005f, 387), "nor has one drawn all but weightless");
}

static void test_stall_step_and_horizon_bounds(void)
{
    rpPlayer_t p;
    rpServer_t srv = {0, 50, 800};
    rpObs_t    o;
    float      d[2], capped[2], h = -1, airHuge[3], airCap[3], landHuge[2], landCap[2];

    feed_even(&p, 127, 0, 0.0f, 262, 262, RPD_FWD, 1);
    RP_PredictStep(&p, -1, d);
    expect_true(d[0] == 0.0f && d[1] == 0.0f, "negative step out of bounds returns zero");
    RP_PredictStep(&p, RP_PATH_STEPS + 1, d);
    expect_true(d[0] == 0.0f && d[1] == 0.0f, "step past RP_PATH_STEPS returns zero");

    // multi-second snapshot freeze caps horizon at 1000 ms
    RP_Predict(&p, RP_Newest(&p)->obs.serverTime + 1000.0, 0, capped, NULL);
    RP_Predict(&p, RP_Newest(&p)->obs.serverTime + 60000.0, 0, d, &h);
    expect_near(h, 1000.0f, 1e-4f, "frozen connection horizon is capped at 1000 ms");
    expect_true(d[0] == capped[0] && d[1] == capped[1], "frozen connection displacement stays bounded");

    // stalled player (silent >= 4): RP_PredictStep holds still just as RP_Predict does
    o = RP_Newest(&p)->obs;
    for (int i = 0; i < 4; i++) {
        o.serverTime += 50;
        RP_Ingest(&p, &o, &srv);
    }
    RP_PredictStep(&p, 4, d);
    expect_true(d[0] == 0.0f && d[1] == 0.0f, "stalled player step prediction stays at zero");

    // airborne and leaning caps on multi-second stalls
    memset(&o, 0, sizeof(o));
    o.serverTime  = 30000;
    o.trTime      = 29980;
    o.velocity[0] = 200.0f;
    o.velocity[2] = 180.0f;
    o.runSpeed    = 262;
    o.legs.cls    = RPL_FALL;
    RP_Reset(&p);
    RP_Ingest(&p, &o, &srv);
    RP_PredictAir(&p, 1000.0f, airCap);
    RP_PredictAir(&p, 60000.0f, airHuge);
    expect_true(airHuge[0] == airCap[0] && airHuge[2] == airCap[2], "air prediction caps multi-second horizon");
    RP_PredictLanded(&p, 100.0f, 1100.0f, 1, 0, landCap);
    RP_PredictLanded(&p, 100.0f, 60000.0f, 1, 0, landHuge);
    expect_true(landHuge[0] == landCap[0] && landHuge[1] == landCap[1], "landed run caps multi-second horizon");
    expect_true(
        RP_PredictLean(5.0f, 10.0f, 60000.0f, 40.0f, 10.0f, 4.0f, 15.0f)
            == RP_PredictLean(5.0f, 10.0f, 1000.0f, 40.0f, 10.0f, 4.0f, 15.0f),
        "lean prediction caps multi-second horizon"
    );

    // non-finite yaw never hangs RP_Wrap180
    o.serverTime += 50;
    o.trTime += 50;
    o.yaw = INFINITY;
    RP_Ingest(&p, &o, &srv);
}

int main(void)
{
    for (int water = 0; water < 4; water++) {
        test_physics_matches_pmove(water);
    }
    test_air_matches_pmove();
    test_landing_matches_pmove();
    test_landing_keys();
    test_water_ahead();
    test_hold();
    test_walls();
    test_ladder();
    test_classify();
    test_sides_alike();
    test_turns_on();
    test_aside();
    test_past();
    test_broken();
    test_keys_from_velocity();
    test_even_run_speed();
    test_shared_speeds();
    test_path_order();
    test_rounded_anim_time();
    test_lost_snapshot();
    test_short_intervals_and_ties();
    test_reset_on_teleport();
    test_late_command();
    test_late();
    test_stall();
    test_even_run();
    test_lead();
    test_click_lead();
    test_click_lead_lost_snapshots();
    test_learn();
    test_jump_announced();
    test_pose_lean();
    test_pose_blend();
    test_pose_animtime();
    test_newest_legs();
    test_pose_turning();
    test_pose_rhythm();
    test_pose_timegap();
    test_pose_slot_replaced();
    test_stall_step_and_horizon_bounds();

    if (g_failures != 0) {
        fprintf(stderr, "%d test(s) failed\n", g_failures);
        return 1;
    }

    printf("test_remote_predict: all tests passed\n");
    return 0;
}
