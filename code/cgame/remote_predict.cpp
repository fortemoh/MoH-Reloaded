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

// remote_predict.cpp: remote prediction's model (Added; see
// remote_predict.h). Project: Omaha's, copied with notuern's permission.
// Changed: its blend of three moves is one of ten (RP_Shares), fitted anew.

#include "remote_predict.h"
#include "remote_predict_fit.h"
#include "../fgame/bg_lean.h"

#include <math.h>
#include <stdint.h>
#include <string.h>
#include <ctype.h>
#include <initializer_list>

#define RP_SWITCH_COST 1.0 // u/s a key switch must gain to be believed
#define RP_ANIM_COST   3.0 // u/s for keys the legs animation contradicts
#define RP_AIR_SPEED   220.0f // what everyone's keys push with in the air, whatever they carry: airspeed 200 by
                              // sv_dmspeedmult 1.1 (on recorded matches: half of all pushes are 220, to 5 units)
#define RP_LANDED_RUN  0.8f  // who lands runs on at no less of their speed than that: some stop or jump again, and it is
                             // the nearest for all of them on recorded matches (0.6 to 1 tried)
#define RP_JUMP_CROUCH 0.6f  // the jump's states crouch the player until they leave the ground (sv_crouchspeedmult)
#define RP_AIR_DOUBT   6.0 // u/s left unexplained from which the keys held in the air aren't believed
#define RP_SPEED_DOUBT 2.0 // u/s left unexplained from which another run speed is tried
#define RP_YAW_TAU     150.0f // ms: how fast an extrapolated turn dies out
#define RP_FACE_TAU    100.0f // ms: and for the way they are drawn facing (the nearest on recorded matches)
#define RP_TURN_TAU    500.0f // ms: and for RPM_TURN,
#define RP_SWEEP_TAU   300.0f // RPM_SWEEP
#define RP_EVEN_TURN   0.08f  // degrees a ms: a turn faster than that (slower ones of people are the same by chance now and then),
#define RP_EVEN_OFF    0.0025f // and by no more than that differently from the one before is the same
#define RP_SHARES_FAR  340.0f // ms ahead: the shares stay as they are from here on
#define RP_SHIFT       (20.0f / 40000.0f) // units a ms2: how far the network's shift of 1 goes
#define RP_TURN_ON     0.3f  // degrees a ms: how fast a turn of 1 by the network's reckoning is
#define RP_SLIDE_EVEN  12.0f // u/s a snapshot: who slides along a wall gains or loses no more
#define RP_STEADY_TURN 0.02f // degrees a ms: who turns faster than that,
#define RP_STEADY      0.25f // and by no more than this part of it differently from the snapshot before, turns steadily
#define RP_VEER        0.35f // degrees a ms: who turns off (RPM_LEFT, RPM_RIGHT) sets off so,
#define RP_VEER_TAU    300.0f // and it dies out
#define RP_WALL_NEAR   60.0f // units: the walls are told twice, from RP_RAY_REACH on and from here on
#define RP_PUSH_FULL   30.0  // ms: how late (or early) against their usual a player's last command counts whole,
#define RP_LATE        10.0f // ms: a command later (or earlier) than that is no matter of where the frame falls between packets
#define RP_PUSH_DWELL  4     // from so many snapshots with the same keys on, or
#define RP_PUSH_EVEN   2.0f  // with a velocity that changed by no more than this (u/s)
// Frames in a row on which the server ran none of the player's commands before
// the prediction holds them where the server has them. Changed: 4, it was 3,
// measured on one public server. On 133 recorded matches two in five of the
// stalls that reach 3 frames last 2 more, three in four of those that reach 4:
// held after 3, most were let go again at once, there and back. (Running on:
// 4 to 6 % less shaking, nothing further off)
#define RP_STALL_FRAMES 4
#define RP_MAX_INTERVAL 300    // longest command span accepted for inference (ms)
#define RP_MAX_HORIZON  1000.0 // ms: cap prediction during multi-second snapshot freezes

static const int rpKeys[9][2] = {
    {-127, -127}, {-127, 0}, {-127, 127}, {0, -127}, {0, 0}, {0, 127}, {127, -127}, {127, 0}, {127, 127},
};
#define RP_KEY_NONE    4
#define RP_KEY_FORWARD 7

/*
==================
Movement physics: flat ground, XY, float32 as bg_pmove (PM_Friction,
PM_GetMove, PM_CmdScale, PM_Accelerate, PM_WalkMove, then
Player::GetMoveInfo's floor projection, which leaves no z speed between
commands).
==================
*/

static float RP_ShortYaw(double yaw)
{
    int s = (int)(yaw * 65536.0 / 360.0) & 65535;
    if (s >= 32768) {
        s -= 65536;
    }
    return (float)(s * (360.0 / 65536.0));
}

// Added: in water players walk on the ground (there is no swimming), wishing for
// no more than this share of their speed (PM_WalkMove): strafing is slower than
// that anyway in water to the feet
static float RP_WaterCap(int water)
{
    return water == 1 ? 0.8f : 0.5f;
}

// the way a view faces on the ground
static void RP_Facing(float yaw, float facing[2])
{
    facing[0] = cosf(yaw * (float)(3.14159265358979323846 / 180));
    facing[1] = sinf(yaw * (float)(3.14159265358979323846 / 180));
}

static void RP_LaneKeys(rpLanes_t *l, int i, int forwardmove, int rightmove, int speed, int water, int oldCmdScale)
{
    // PM_GetMove, PM_CmdScale
    const float fmove = forwardmove < 0 ? forwardmove * 0.80f : (float)forwardmove, smove = rightmove * 0.85f;
    const float wish  = sqrtf(fmove * fmove + smove * smove);
    const int   mx    = (int)fmaxf(fabsf(fmove), fabsf(smove));
    float       pace  = 0;

    if (mx) {
        // (the wish's length is the keys', whichever way they face)
        pace = (float)speed * mx / (127.0f * (oldCmdScale ? wish : sqrtf((float)(forwardmove * forwardmove + rightmove * rightmove))));
        if (water) {
            pace = fminf(pace, speed * RP_WaterCap(water) / wish);
        }
    }
    l->forward[i] = fmove * pace;
    l->right[i]   = smove * pace;
    l->wish[i]    = wish * pace;
}

// Changed: several moves at once, each with its own keys and facing, one after the other in
// memory and without a branch, so that the compiler can run them side by side
template<int COUNT>
static void RP_PmoveLanes(rpLanes_t *l, int msec, int water)
{
    const float t = msec * 0.001f, drag = 6.0f * t, wet = 2.0f * water * t;

    for (int i = 0; i < COUNT; i++) {
        // PM_Friction
        const float speed   = sqrtf(l->vx[i] * l->vx[i] + l->vy[i] * l->vy[i]);
        const float control = speed < 50.0f ? 50.0f : speed;
        const float kept    = speed - control * drag - speed * wet;
        const float part    = speed < 1.0f || kept < 0.0f ? 0.0f : kept / (speed < 1.0f ? 1.0f : speed);
        const float vx = l->vx[i] * part, vy = l->vy[i] * part;
        // PM_WalkMove
        const float wx = l->ahead[i] * l->forward[i] + l->aside[i] * l->right[i];
        const float wy = l->aside[i] * l->forward[i] - l->ahead[i] * l->right[i];
        // PM_Accelerate
        const float px = wx - vx, py = wy - vy;
        const float push = sqrtf(px * px + py * py), can = 8.0f * t * l->wish[i];
        const float gain = push < 0.0003f ? 0.0f : (can > push ? 1.0f : can / (push < 0.0003f ? 1.0f : push));
        const float nx = vx + gain * px, ny = vy + gain * py;
        // PM_ClipVelocity on a floor stops a crawl; PM_SlideMove moves flat
        const float still = nx * nx + ny * ny < 0.005f ? 0.0f : 1.0f;

        l->vx[i] = nx * still;
        l->vy[i] = ny * still;
        l->x[i] += l->vx[i] * t;
        l->y[i] += l->vy[i] * t;
    }
}

void RP_PmoveStep(
    float st[4], int msec, int forwardmove, int rightmove, float yaw, int speed, int water, int oldCmdScale
)
{
    rpLanes_t one;
    float     facing[2];

    RP_Facing(yaw, facing);
    RP_LaneKeys(&one, 0, forwardmove, rightmove, speed, water, oldCmdScale);
    one.x[0]     = st[0];
    one.y[0]     = st[1];
    one.vx[0]    = st[2];
    one.vy[0]    = st[3];
    one.ahead[0] = facing[0];
    one.aside[0] = facing[1];
    RP_PmoveLanes<1>(&one, msec < 1 ? 1 : msec > 200 ? 200 : msec, water);
    st[0] = one.x[0];
    st[1] = one.y[0];
    st[2] = one.vx[0];
    st[3] = one.vy[0];
}

/*
==================
Animations
==================
*/

void RP_ClassifyAnim(const char *name, rpAnim_t *out)
{
    char        buf[64];
    const char *tok[8];
    int         n = 0;
    char       *s;

    memset(out, 0, sizeof(*out));
    if (!name || !name[0]) {
        return;
    }
    strncpy(buf, name, sizeof(buf) - 1);
    buf[sizeof(buf) - 1] = 0;
    for (s = buf; *s; s++) {
        *s = (char)tolower((unsigned char)*s);
    }
    // Added: what a torso's animation does
    {
        static const struct {
            const char *part;
            int         does;
        } torsos[] = {
            {"reload", RPT_RELOAD}, {"rechamber", RPT_RECHAMBER}, {"pain", RPT_PAIN},    {"charge", RPT_CHARGE},
            {"bash", RPT_BASH},     {"throw", RPT_BASH},          {"fire", RPT_FIRE},    {"attack", RPT_FIRE},
            {"raise", RPT_RAISE},   {"lower", RPT_LOWER},         {"putaway", RPT_LOWER}, {"holster", RPT_LOWER},
        };

        for (const auto &t : torsos) {
            if (strstr(buf, t.part)) {
                out->torso = t.does;
                break;
            }
        }
    }
    if (!strncmp(buf, "ladder_", 7)) {
        out->cls    = RPL_OTHER;
        out->ladder = !strncmp(buf + 7, "up_", 3) ? RPC_UP
                    : !strncmp(buf + 7, "down_", 5) ? RPC_DOWN
                    : !strcmp(buf + 7, "geton_bottom") ? RPC_GETON
                    : !strcmp(buf + 7, "getoff_top") ? RPC_GETOFF
                    : !strcmp(buf + 7, "geton_top") ? RPC_GETON_DOWN
                    : !strcmp(buf + 7, "getoff_bottom") ? RPC_GETOFF_DOWN
                                                    : RPC_HOLD;
        return;
    }
    s = buf;
    tok[n++] = s;
    for (; *s && n < 8; s++) {
        if (*s == '_') {
            *s       = 0;
            tok[n++] = s + 1;
        }
    }
#define TOK(i) (n - (i) >= 0 ? tok[n - (i)] : "")
    for (int i = 0; i < n; i++) {
        if (!strncmp(tok[i], "death", 5)) {
            out->cls = RPL_DEAD;
            return;
        }
    }
    for (int i = 0; i < n; i++) {
        if (!strcmp(tok[i], "jump") || !strcmp(tok[i], "takeoff")) {
            out->cls = RPL_JUMP;
            for (int j = 0; j < n; j++) {
                if (!strcmp(tok[j], "run")) {
                    out->run = 1;
                }
                if (!strcmp(tok[j], "takeoff")) {
                    out->takeoff = 1;
                }
            }
            return;
        }
    }
    if (!strcmp(TOK(1), "fall")) {
        out->cls = RPL_FALL;
        return;
    }
    if (!strcmp(TOK(1), "land") || (n >= 2 && !strcmp(TOK(2), "land"))) {
        out->cls = RPL_LAND;
        return;
    }
    {
        int into = 0, wall = 0;
        for (int i = 0; i < n; i++) {
            into |= !strcmp(tok[i], "into");
            wall |= !strcmp(tok[i], "wall");
        }
        if (into && wall) {
            out->cls = RPL_WALLRUN;
            out->run = 1;
            return;
        }
    }
    if (n >= 3 && (!strcmp(TOK(3), "stand") || !strcmp(TOK(3), "crouch"))
        && (!strcmp(TOK(2), "run") || !strcmp(TOK(2), "walk"))) {
        const char *d = TOK(1);
        int         dir = !strcmp(d, "fwd") ? RPD_FWD
                        : !strcmp(d, "back") ? RPD_BACK
                        : !strcmp(d, "left") ? RPD_LEFT
                        : !strcmp(d, "right") ? RPD_RIGHT
                                              : RPD_NONE;
        if (dir != RPD_NONE) {
            out->cls    = RPL_MOVE;
            out->crouch = !strcmp(TOK(3), "crouch");
            out->run    = !strcmp(TOK(2), "run");
            out->dir    = dir;
            return;
        }
    }
    if (n >= 2 && (!strcmp(TOK(2), "stand") || !strcmp(TOK(2), "crouch")) && !strcmp(TOK(1), "idle")) {
        out->cls    = RPL_IDLE;
        out->crouch = !strcmp(TOK(2), "crouch");
        return;
    }
#undef TOK
    out->cls = RPL_OTHER;
}

/*
==================
History
==================
*/

void RP_Reset(rpPlayer_t *p)
{
    memset(p, 0, sizeof(*p));
}

static rpRecord_t *RP_At(rpPlayer_t *p, int back)
{
    if (back >= p->count) {
        return NULL;
    }
    return &p->rec[(p->head - back + RP_HISTORY) % RP_HISTORY];
}

static const rpRecord_t *RP_AtC(const rpPlayer_t *p, int back, int limit = RP_RECENT)
{
    if (back >= p->count || back >= limit) {
        return NULL;
    }
    return &p->rec[(p->head - back + RP_HISTORY) % RP_HISTORY];
}

// Added: the record before the one back records ago that had another last command:
// between the two their commands ran. Records with the same one say nothing new
static const rpRecord_t *RP_MovedBefore(const rpPlayer_t *p, int back, int *at)
{
    const rpRecord_t *r = RP_AtC(p, back);

    for (int i = back + 1; r; i++) {
        const rpRecord_t *older = RP_AtC(p, i);

        if (!older || older->obs.trTime != r->obs.trTime) {
            *at = i;
            return older;
        }
    }
    return NULL;
}

const rpRecord_t *RP_Newest(const rpPlayer_t *p)
{
    return RP_AtC(p, 0);
}

static double RP_Wrap180(double a)
{
    if (!(a >= -1080.0 && a <= 1080.0)) {
        a = isfinite(a) ? fmod(a, 360.0) : 0.0;
    }
    while (a > 180.0) {
        a -= 360.0;
    }
    while (a < -180.0) {
        a += 360.0;
    }
    return a;
}

static int RP_WishSpeed(const rpObs_t *o, int runSpeed)
{
    double w = (double)runSpeed;
    double vxy, v3, vz;

    if (o->legs.cls == RPL_MOVE && !o->legs.run) {
        w *= 0.6;
    }
    if (o->legs.crouch || o->legs.cls == RPL_JUMP) {
        w *= 0.6;
    }
    if (o->level) {
        return (int)w;
    }
    // on a slope the wish velocity follows the ground, so less of it is horizontal
    vxy = sqrt((double)o->velocity[0] * o->velocity[0] + (double)o->velocity[1] * o->velocity[1]);
    vz  = o->velocity[2];
    v3  = sqrt(vxy * vxy + vz * vz);
    if (v3 > 50 && fabs(vz) < 150) {
        return (int)floor((double)(int)w * (vxy / (v3 > 1e-6 ? v3 : 1e-6)));
    }
    return (int)w;
}

// Added: how fast keys held run on level ground, as a share of the run speed
// (PM_CmdScale), and which way against the view (degrees, positive to the left)
static double RP_KeyPace(int key, int oldCmdScale, double *angle)
{
    const int    f = rpKeys[key][0], s = rpKeys[key][1];
    const double fmove = f < 0 ? f * 0.80 : f, smove = s * 0.85;
    const int    mx    = (int)fmax(fabs(fmove), fabs(smove));
    const double wish  = sqrt(fmove * fmove + smove * smove);

    *angle = atan2(-smove, fmove) * (180.0 / 3.14159265358979323846);
    return mx ? wish * mx / (127.0 * (oldCmdScale ? wish : sqrt((double)(f * f + s * s)))) : 0;
}

// Added: the run speed a player who moves evenly shows: their speed over the
// pace of the keys that run that way, 0 when no keys do (they slide along
// something) or the legs don't tell a run from a walk. The run speed was
// learned from every even run with the forward legs, but a run forward and
// sideways has them too, at 0.928 of the speed, and nothing was learned with no
// weapon in the hands: about a third of the time a player ran on evenly the
// model had them speed up or slow down to a wrong speed, and each snapshot put
// them back.
static float RP_EvenRunSpeed(
    const float velocity[3], float yaw, const rpAnim_t *legs, int water, int oldCmdScale, int forwardOnly
)
{
    const double speed = sqrt(
        (double)velocity[0] * velocity[0] + (double)velocity[1] * velocity[1] + (double)velocity[2] * velocity[2]
    );
    const double way = atan2((double)velocity[1], (double)velocity[0]) * (180.0 / 3.14159265358979323846) - yaw;

    if (legs->cls != RPL_MOVE || speed < (water > 1 ? 20 : 60) || fabsf(velocity[2]) > 150) {
        return 0;
    }
    for (int k = 0; k < 9; k++) {
        double angle, pace;

        if (k == RP_KEY_NONE || (forwardOnly && k != RP_KEY_FORWARD)) {
            continue;
        }
        pace = RP_KeyPace(k, oldCmdScale, &angle);
        if (water) {
            // the most they may wish for, and what the water's friction leaves of it
            pace = fmin(pace, RP_WaterCap(water)) * 8.0 / (6.0 + 2.0 * water);
        }
        if (fabs(RP_Wrap180(RP_Wrap180(way) - angle)) < 1.0) {
            const double run = speed / (pace * (legs->run ? 1.0 : 0.6) * (legs->crouch ? 0.6 : 1.0));

            return run > 100 && run < 500 ? (float)run : 0;
        }
    }
    return 0;
}

static double RP_AnimPenalty(int key, int adir)
{
    int f = rpKeys[key][0], r = rpKeys[key][1];

    if ((f == 0 && r == 0) || adir == RPD_NONE) {
        return 0;
    }
    switch (adir) {
    case RPD_FWD:
        return f > 0 ? 0 : RP_ANIM_COST;
    case RPD_BACK:
        return f < 0 ? 0 : RP_ANIM_COST;
    case RPD_LEFT:
        return r < 0 ? 0 : RP_ANIM_COST;
    default:
        return r > 0 ? 0 : RP_ANIM_COST;
    }
}

// the keys of the newest record at its wish speed
static void RP_InferKeys(rpPlayer_t *p, const rpServer_t *srv)
{
    rpRecord_t *cur  = RP_At(p, 0);
    rpRecord_t *prev = RP_At(p, 1);
    double      best = 1e30;
    int         bk = -1, bs = 0;

    cur->key   = -1;
    cur->sw    = 0;
    cur->res   = 1e30f;
    cur->dwell = 0;
    if (!cur->trans) {
        return;
    }
    // Every trial uses the same yaw at each step. A switch after step i
    // always starts from the same velocity under the previous keys.
    const int total = cur->obs.trTime - prev->obs.trTime;
    const int full = total / RP_PATH_STEP;
    const int n = (total + RP_PATH_STEP - 1) / RP_PATH_STEP;
    const double dyaw = RP_Wrap180((double)cur->obs.yaw - (double)prev->obs.yaw);
    struct {
        float vx, vy, facing[2];
        int msec;
    } step[(RP_MAX_INTERVAL + RP_PATH_STEP - 1) / RP_PATH_STEP];
    step[0].vx = prev->obs.velocity[0];
    step[0].vy = prev->obs.velocity[1];
    for (int i = 0; i < n; i++) {
        const int end = i + 1 == n ? total : (i + 1) * RP_PATH_STEP;
        step[i].msec = end - i * RP_PATH_STEP;
        const float yaw = RP_ShortYaw(prev->obs.yaw + dyaw * end / total);
        RP_Facing(yaw, step[i].facing);
    }

    // how far each of the keys ends off their velocity, taken after so many steps (Changed:
    // all keys side by side, only for the switches that are asked for)
    float     off[RP_MAX_INTERVAL / RP_PATH_STEP + 1][9];
    bool      ran[RP_MAX_INTERVAL / RP_PATH_STEP + 1] = {false};
    rpLanes_t lanes;

    memset(&lanes, 0, sizeof(lanes));
    for (int k = 0; k < 9; k++) {
        RP_LaneKeys(&lanes, k, rpKeys[k][0], rpKeys[k][1], cur->W, cur->obs.water, srv->oldCmdScale);
    }
    auto miss = [&](int k, int s) {
        if (!ran[s]) {
            ran[s] = true;
            for (int j = 0; j < 9; j++) {
                lanes.vx[j] = step[s].vx;
                lanes.vy[j] = step[s].vy;
            }
            for (int i = s; i < n; i++) {
                for (int j = 0; j < RP_LANES; j++) {
                    lanes.ahead[j] = step[i].facing[0];
                    lanes.aside[j] = step[i].facing[1];
                }
                RP_PmoveLanes<RP_LANES>(&lanes, step[i].msec, cur->obs.water);
                // The first pass runs all keys, including the previous ones.
                // Reuse that velocity at every possible switch.
                if (s == 0 && prev->key >= 0 && i + 1 < full) {
                    step[i + 1].vx = lanes.vx[prev->key];
                    step[i + 1].vy = lanes.vy[prev->key];
                }
            }
            for (int j = 0; j < 9; j++) {
                off[s][j] = hypotf(lanes.vx[j] - cur->obs.velocity[0], lanes.vy[j] - cur->obs.velocity[1]);
            }
        }
        return off[s][k];
    };

    // the keys they held before first: they mostly still do, and then no switch is tried
    for (int i9 = prev->key >= 0 ? -1 : 0; i9 < 9; i9++) {
        const int    k   = i9 < 0 ? prev->key : i9;
        const double pen = RP_AnimPenalty(k, cur->obs.legs.dir);

        if (i9 >= 0 && k == prev->key) {
            continue;
        }
        // First hold k throughout, then try switches that leave a full command.
        const int trials = prev->key >= 0 && prev->key != k && full ? full : 1;
        for (int s = 0; s < trials; s++) {
            const double cost = s ? RP_SWITCH_COST : 0;
            // of two that are as good the first in order wins, though they are tried out of it
            const double beat = k < bk ? best + 1e-6 : best - 1e-6;
            if (cost + pen >= beat) {
                break;
            }
            const double e = miss(k, s) + cost + pen;
            if (e < beat) {
                best = e;
                bk   = k;
                bs   = s * RP_PATH_STEP;
            }
        }
    }
    cur->key = bk;
    cur->sw  = bs;
    cur->res = (float)best;
    if (prev->key >= 0 && prev->key == bk) {
        cur->dwell = prev->dwell + 1;
    }
}

// a record on which the server ran none of the player's commands: their last
// command time is the one of the record a frame before (their packets weren't
// arriving, so the server held them still)
static int RP_Stalled(const rpRecord_t *r, const rpRecord_t *older, int frameMsec)
{
    return r && older && r->obs.trTime && older->obs.trTime == r->obs.trTime
        && r->obs.serverTime == older->obs.serverTime + frameMsec;
}

static void RP_AirStep(float at[3], float v[3], int msec, const float wish[2], float gravity);
static void RP_AirWish(int key, float share, float yaw, int oldCmdScale, float wish[2]);

// keys on the first grounded snapshot after being in the air: step air down to
// cur's height, then flat-ground physics for the rest of the command span
static void RP_InferLanding(rpPlayer_t *p, const rpServer_t *srv)
{
    rpRecord_t       *cur  = RP_At(p, 0);
    const rpRecord_t *prev = RP_AtC(p, 1);

    if (!prev || !prev->air || cur->air || !cur->obs.trTime || !prev->obs.trTime
        || cur->obs.teleportBit != prev->obs.teleportBit) {
        return;
    }
    const int step  = cur->obs.serverTime - prev->obs.serverTime;
    const int total = cur->obs.trTime - prev->obs.trTime;
    if ((step != srv->frameMsec && step != 2 * srv->frameMsec) || total <= 0 || total > RP_MAX_INTERVAL) {
        return;
    }
    const float  g      = srv->gravity > 0 ? srv->gravity : 800.0f;
    const float  dz     = cur->obs.origin[2] - prev->obs.origin[2];
    const double dyaw   = RP_Wrap180((double)cur->obs.yaw - (double)prev->obs.yaw);
    const int    prior  = p->airKey;
    const int    allGround = !prev->jumpIn && fabsf(prev->obs.velocity[2]) < 1.0f && fabsf(dz) <= 0.5f;
    double       best   = RP_AIR_DOUBT;
    int          bk     = -1;

    for (int k = 0; k < 9; k++) {
        if (!allGround && k != RP_KEY_NONE && k != prior) {
            continue;
        }
        const double pen    = RP_AnimPenalty(k, cur->obs.legs.dir);
        const double cost   = prior >= 0 && k != prior ? RP_SWITCH_COST : 0;
        float        at[3]  = {0, 0, 0};
        float        v[3]   = {prev->obs.velocity[0], prev->obs.velocity[1], prev->obs.velocity[2]};
        int          landed = allGround || (!prev->jumpIn && v[2] <= 0 && dz >= -0.25f) ? 1 : 0;

        if (pen + cost >= best) {
            continue;
        }
        for (int t = 0; t < total; t += RP_PATH_STEP) {
            const int   msec = total - t < RP_PATH_STEP ? total - t : RP_PATH_STEP;
            const float yaw  = RP_ShortYaw(prev->obs.yaw + dyaw * (t + msec) / total);

            if (!landed) {
                float wish[2];

                RP_AirWish(k, 1.0f, yaw, srv->oldCmdScale, wish);
                RP_AirStep(at, v, msec, wish, g);
                if (v[2] <= 0 && at[2] <= dz + 0.25f) {
                    landed = 1;
                }
            } else {
                float st[4] = {0, 0, v[0], v[1]};

                RP_PmoveStep(st, msec, rpKeys[k][0], rpKeys[k][1], yaw, cur->W, cur->obs.water, srv->oldCmdScale);
                v[0] = st[2];
                v[1] = st[3];
            }
        }
        const double e = hypot((double)(v[0] - cur->obs.velocity[0]), (double)(v[1] - cur->obs.velocity[1])) + pen + cost;

        if (e < best) {
            best = e;
            bk   = k;
        }
    }
    if (bk < 0) {
        return;
    }
    cur->key   = bk;
    cur->sw    = 0;
    cur->res   = (float)best;
    cur->dwell = prior >= 0 && bk == prior ? 1 : 0;
}

static void RP_AddSpeed(rpSpeeds_t &speeds, int speed)
{
    auto &v = speeds.sample;

    memmove(v + 1, v, sizeof(v) - sizeof(v[0]));
    v[0] = (unsigned short)speed;
}

static int RP_SpeedMedian(const rpSpeeds_t &speeds)
{
    rpSpeeds_t sorted = {};
    auto      &v      = sorted.sample;
    int        n      = 0;

    for (int x : speeds.sample) {
        if (!x) {
            break;
        }
        int j = n++;
        while (j && v[j - 1] > x) {
            v[j] = v[j - 1];
            j--;
        }
        v[j] = (unsigned short)x;
    }
    return v[n / 2];
}

// Walking need not be a fixed fraction of running. Both tables store
// the equivalent run speed so RP_WishSpeed applies the stance just once.
static int RP_MoveSpeed(const rpObs_t &o, const rpRecord_t *prev, int oldCmdScale, rpSpeeds_t *speeds, int fallback)
{
    if (prev && o.legs.cls == RPL_MOVE && o.trTime != prev->obs.trTime && o.water == prev->obs.water) {
        const rpObs_t &q = prev->obs;
        const bool steady = fabsf(o.velocity[0] - q.velocity[0]) < 0.5f && fabsf(o.velocity[1] - q.velocity[1]) < 0.5f
                         && fabs(RP_Wrap180((double)o.yaw - q.yaw)) < 0.5;

        // A turn can preserve speed. Allow twice the normal tolerance
        // for a dip while turning before accepting a new speed.
        if (steady || fabsf(hypotf(o.velocity[0], o.velocity[1]) - hypotf(q.velocity[0], q.velocity[1])) < 0.5f) {
            const float along[3] = {o.velocity[0], o.velocity[1], o.level ? 0 : o.velocity[2]};
            const int   speed    = (int)(RP_EvenRunSpeed(along, o.yaw, &o.legs, o.water, oldCmdScale, 0) + 0.5f);

            if (speed && (steady || fabsf((float)speed - o.runSpeed) > 2 * RP_SPEED_DOUBT)) {
                // Keep slope and weapon transitions out of the shared table.
                // Even on flat ground a command can leave some vertical speed.
                if (speeds && o.weapon == q.weapon && fabsf(o.velocity[2]) <= 16) {
                    RP_AddSpeed(*speeds, speed);
                }
                return speed;
            }
        }
    }
    const int speed = speeds ? RP_SpeedMedian(*speeds) : 0;

    // Keep the newest measurement when it agrees with the median.
    if (speed && fabsf((float)speeds->sample[0] - speed) <= RP_SPEED_DOUBT) {
        return speeds->sample[0];
    }
    return speed ? speed : fallback;
}

static void RP_Infer(rpPlayer_t *p, const rpServer_t *srv, const rpSpeeds_t *speeds, int fallback)
{
    rpRecord_t       *cur  = RP_At(p, 0);
    const rpRecord_t *prev = RP_At(p, 1);

    if (prev && (RP_Stalled(cur, prev, srv->frameMsec) || cur->obs.stumbled) && cur->air == prev->air && cur->obs.teleportBit == prev->obs.teleportBit) {
        // Added: the server ran none of their commands: what the record before told
        // of their keys still holds. It was forgotten, and learned again from nothing
        cur->trans = prev->trans;
        cur->W     = prev->W;
        cur->key   = prev->key;
        cur->sw    = prev->sw;
        cur->res   = prev->res;
        cur->dwell = prev->dwell;
        return;
    }
    RP_InferKeys(p, srv);
    // Zooming can change a weapon's speed. Try alternatives only if
    // the usual speed fails to explain the movement.
    if (cur->trans && cur->res >= RP_SPEED_DOUBT) {
        int other = 0;
        if (speeds) {
            for (int speed : speeds->sample) {
                if (!speed) {
                    break;
                }
                if (fabsf((float)RP_WishSpeed(&cur->obs, speed) - cur->W) > RP_SPEED_DOUBT) {
                    other = speed;
                    break;
                }
            }
        }
        const int tries[] = {other, cur->obs.runSpeed, fallback};

        for (int speed : tries) {
            const int W = speed > 0 ? RP_WishSpeed(&cur->obs, speed) : 0;

            if (!W || W == cur->W) {
                continue;
            }
            const rpRecord_t was = *cur;
            cur->W = W;
            RP_InferKeys(p, srv);
            if (cur->res + RP_SWITCH_COST >= was.res) {
                *cur = was;
            }
        }
    }
    if (!cur->trans && prev && prev->air && !cur->air) {
        RP_InferLanding(p, srv);
    }
}

// frames in a row, up to the newest record, on which none of their commands ran
static int RP_StalledFrames(const rpPlayer_t *p, int frameMsec)
{
    int n = 0;

    while (RP_Stalled(RP_AtC(p, n), RP_AtC(p, n + 1), frameMsec)) {
        n++;
    }
    return n;
}

// Changed: the player's usual clock offset (snapshot time - command time), the
// mean of the records without the highest and the lowest. It was the median of
// the last 8, halved with the rest of the push. Between a player's packets
// their last command is up to a packet's interval old (40 ms at the stock
// cl_maxpackets 30), a different age in every snapshot, and the median of 8 of
// those moves by several ms from one snapshot to the next: with the push whole
// (RP_Predict), what it moves by is what the drawn player shakes by. And with
// the mean the push is nothing on average, so a player who runs on is drawn
// no further ahead or behind than with the half push.
static double RP_UsualOffset(const rpPlayer_t *p, int frameMsec)
{
    int    n = 0, low = 0, high = 0;
    double sum = 0;

    // records on which none of their commands ran would pull it toward the
    // stall for a while after they resume; without them it stays their usual
    // offset. When every record is one (a long stall), use them all.
    for (int pass = 0; pass < 2 && !n; pass++) {
        for (int i = 0; i < RP_RECENT; i++) {
            const rpRecord_t *r = RP_AtC(p, i);
            if (!r) {
                break;
            }
            if (!r->obs.trTime || (!pass && RP_Stalled(r, RP_AtC(p, i + 1), frameMsec))) {
                continue;
            }
            const int age = r->obs.serverTime - r->obs.trTime;
            low  = !n || age < low ? age : low;
            high = !n || age > high ? age : high;
            sum += age;
            n++;
        }
    }
    if (n < 8) {
        return n ? sum / n : 0;
    }
    return (sum - low - high) / (n - 2);
}

/*
 * Added: in the air. bg_pmove's push there (PM_AirMove, PM_Accelerate) is toward
 * the velocity the keys ask for, which has no height: it slows a player who
 * jumps or falls up and down too, by up to a third of what gravity does. A
 * coast under gravity alone had them 3 to 4 units too low on the way down, and
 * running on sideways at a speed they were losing.
 */

// the share of their speed keys push with while the jump key is down as well:
// PM_CmdScale takes it for a third way to go
static float RP_JumpShare(int key)
{
    const int    f = rpKeys[key][0], s = rpKeys[key][1];
    const double fmove = fabs(f < 0 ? f * 0.80 : f), smove = fabs(s * 0.85);
    const int    mx    = (int)fmax(fmove, smove);

    if (!mx) {
        return 0;
    }
    return (float)(127.0 / mx * sqrt((double)(f * f + s * s) / (f * f + s * s + 127 * 127)));
}

// one command in the air: PM_AirMove, then PM_SlideMove with nothing in the way
static void RP_AirStep(float at[3], float v[3], int msec, const float wish[2], float gravity)
{
    const float t       = msec * 0.001f;
    const float push[3] = {wish[0] - v[0], wish[1] - v[1], -v[2]};
    const float length  = sqrtf(push[0] * push[0] + push[1] * push[1] + push[2] * push[2]);
    const float can     = fminf(t * sqrtf(wish[0] * wish[0] + wish[1] * wish[1]), length); // pm_airaccelerate is 1

    for (int i = 0; i < 3; i++) {
        if (length > 0) {
            v[i] += push[i] / length * can;
        }
        at[i] += v[i] * t;
    }
    at[2] -= 0.5f * gravity * t * t;
    v[2] -= gravity * t;
}

// the velocity keys held in the air ask for
static void RP_AirWish(int key, float share, float yaw, int oldCmdScale, float wish[2])
{
    double angle, pace, way;

    if (key < 0 || key == RP_KEY_NONE) {
        wish[0] = wish[1] = 0;
        return;
    }
    pace    = RP_KeyPace(key, oldCmdScale, &angle) * RP_AIR_SPEED * share;
    way     = (yaw + angle) * (3.14159265358979323846 / 180.0);
    wish[0] = (float)(cos(way) * pace);
    wish[1] = (float)(sin(way) * pace);
}

// the keys a player in the air holds, by how their velocity changed since the
// record before: each asks for another push, which differ by 10 units a second
// over a server frame. With the jump key still down the others push with less
// (PM_CmdScale counts it)
static void RP_AirKeys(rpPlayer_t *p, const rpServer_t *srv)
{
    const rpRecord_t  *r = RP_AtC(p, 0), *q = RP_AtC(p, 1);
    const int          total = q ? r->obs.trTime - q->obs.trTime : 0;
    double             best  = RP_AIR_DOUBT;

    if (!q || !q->air || q->jumpIn) {
        // just off the ground: the keys they ran with
        p->airKey   = q && !q->air ? q->key : q ? p->airKey : -1;
        p->airShare = r->obs.legs.cls == RPL_JUMP && p->airKey >= 0 ? RP_JumpShare(p->airKey) : 1; // the jump key still down
        p->airPush  = 1;
        return;
    }
    if (!r->obs.trTime || !q->obs.trTime || total < 1 || total > RP_MAX_INTERVAL) {
        return;
    }
    // Added: whether they hold any, also against a wall, which takes the speed they
    // would show it by: the push takes height speed too (RP_AirStep), up to that much
    const float mid = 0.5f * (q->obs.velocity[2] + r->obs.velocity[2]), secs = total * 0.001f;
    const float most = RP_AIR_SPEED * secs * mid / sqrtf(RP_AIR_SPEED * RP_AIR_SPEED + mid * mid);

    if (most > 2) {
        p->airPush = q->obs.velocity[2] - r->obs.velocity[2] - p->gravity * secs > 0.35f * most;
    }
    const double dyaw = RP_Wrap180((double)r->obs.yaw - (double)q->obs.yaw);
    for (int k = 0; k < 9; k++) {
        const float shares[2] = {1.0f, RP_JumpShare(k)};

        for (float share : shares) {
            float at[3] = {0, 0, 0}, v[3] = {q->obs.velocity[0], q->obs.velocity[1], q->obs.velocity[2]};

            for (int t = 0; t < total; t += RP_PATH_STEP) {
                const int msec = total - t < RP_PATH_STEP ? total - t : RP_PATH_STEP;
                float     wish[2];

                RP_AirWish(k, share, (float)(q->obs.yaw + dyaw * (t + msec) / total), srv->oldCmdScale, wish);
                RP_AirStep(at, v, msec, wish, p->gravity);
            }
            const double dx = v[0] - r->obs.velocity[0], dy = v[1] - r->obs.velocity[1], dz = v[2] - r->obs.velocity[2];
            const double e  = sqrt(dx * dx + dy * dy + dz * dz) + (k != p->airKey ? 0.5 : share != p->airShare ? 0.25 : 0);

            if (e < best) {
                best        = e;
                p->airKey   = k;
                p->airShare = share;
            }
            if (k == RP_KEY_NONE) {
                break;
            }
        }
    }
}

// RP_PredictAir, with the velocity they have then
static int RP_RunAir(const rpPlayer_t *p, float horizonMsec, float out[3], float v[3])
{
    const rpRecord_t *r = RP_AtC(p, 0);
    float             wish[2];
    float             left = fminf(horizonMsec, (float)RP_MAX_HORIZON);

    out[0] = out[1] = out[2] = 0;
    v[0] = v[1] = v[2] = 0;
    if (!r || !r->air) {
        return 0;
    }
    v[0] = r->obs.velocity[0];
    v[1] = r->obs.velocity[1];
    v[2] = r->obs.velocity[2];
    if (r->jumpIn) {
        // still on the ground until then, with the jump key down: PM_CmdScale
        // counts it, and the jump's states crouch them, so a runner has half their
        // speed left when they leave (40 to 55 % of it on recorded matches)
        const float ground = fminf(fmaxf(left, 0), (float)r->jumpIn);
        const int   key    = p->airKey >= 0 ? p->airKey : RP_KEY_NONE;
        const float run    = (float)r->obs.runSpeed;
        float       st[4]  = {0, 0, v[0], v[1]};

        if (p->airKey < 0) {
            st[0] = v[0] * ground * 0.001f;
            st[1] = v[1] * ground * 0.001f;
        }
        for (float t = ground; t > 0 && p->airKey >= 0; t -= RP_PATH_STEP) {
            RP_PmoveStep(
                st, (int)(fminf(t, RP_PATH_STEP) + 0.5f), rpKeys[key][0], rpKeys[key][1], r->obs.yaw,
                (int)(run * RP_JUMP_CROUCH * RP_JumpShare(key)), r->obs.water, p->oldCmdScale
            );
        }
        out[0] = st[0];
        out[1] = st[1];
        v[0]   = st[2];
        v[1]   = st[3];
        left -= ground;
        v[2] += sqrtf(2.0f * p->gravity * RP_JUMP_HEIGHT); // Player::Jump adds it
    }
    RP_AirWish(p->airKey, p->airShare, r->obs.yaw, p->oldCmdScale, wish);
    for (; left > 0; left -= RP_PATH_STEP) {
        if (left >= RP_PATH_STEP) {
            RP_AirStep(out, v, RP_PATH_STEP, wish, p->gravity);
        } else {
            // the rest of a step, in proportion
            float at[3] = {out[0], out[1], out[2]};

            RP_AirStep(at, v, RP_PATH_STEP, wish, p->gravity);
            for (int i = 0; i < 3; i++) {
                out[i] += (at[i] - out[i]) * left / RP_PATH_STEP;
            }
        }
    }
    return 1;
}

int RP_PredictAir(const rpPlayer_t *p, float horizonMsec, float out[3])
{
    float v[3];

    return RP_RunAir(p, horizonMsec, out, v);
}

// so long on the ground from that velocity, with these keys, in water so deep
static void RP_RunOn(const rpPlayer_t *p, int key, float vx, float vy, float msec, int water, float out[2])
{
    const rpRecord_t *r     = RP_AtC(p, 0);
    const float       run   = (float)r->obs.runSpeed * (r->obs.legs.crouch ? 0.6f : 1.0f);
    float             st[4] = {0, 0, vx, vy};
    double            angle;
    // Added: a jump takes speed, a step off an edge doesn't: who still has what their keys run
    // at goes on with it. They were drawn a fifth slower over every curb and put forward after
    // it. (Water slows them by itself)
    const float       pace  = run * (float)RP_KeyPace(key, p->oldCmdScale, &angle);
    const float       kept  = water ? 1 : sqrtf(vx * vx + vy * vy) / fmaxf(pace, 1);
    const float       share = fmaxf(RP_LANDED_RUN, fminf(1, kept));

    for (float left = fminf(msec, (float)RP_MAX_HORIZON); left > 0; left -= RP_PATH_STEP) {
        const float x = st[0], y = st[1];

        RP_PmoveStep(st, RP_PATH_STEP, rpKeys[key][0], rpKeys[key][1], r->obs.yaw, (int)(run * share), water, p->oldCmdScale);
        if (left < RP_PATH_STEP) {
            st[0] = x + (st[0] - x) * left / RP_PATH_STEP;
            st[1] = y + (st[1] - y) * left / RP_PATH_STEP;
        }
    }
    out[0] = st[0];
    out[1] = st[1];
}

void RP_PredictLanded(const rpPlayer_t *p, float airMsec, float horizonMsec, int forward, int water, float out[2])
{
    const int   key  = forward ? RP_KEY_FORWARD : p->airKey;
    const float left = horizonMsec - airMsec;
    float       at[3], v[3];

    out[0] = out[1] = 0;
    if (!RP_RunAir(p, airMsec, at, v) || left <= 0) {
        return;
    }
    if (key < 0) {
        out[0] = v[0] * left * 0.001f;
        out[1] = v[1] * left * 0.001f;
        return;
    }
    RP_RunOn(p, key, v[0], v[1], left, water, out);
}

// Added: whether a player's jump, announced a snapshot ago, left the ground with
// their next command, as a server's bots do (all 311 jumps of theirs on recorded
// matches), or RP_JUMP_DELAY after the animation like everyone's: by how much of
// its speed gravity has taken since
static void RP_JumpSeen(rpPlayer_t *p, int frameMsec)
{
    const rpRecord_t *r = RP_AtC(p, 0), *q = RP_AtC(p, 1);

    // (not on a slope, whose speed adds to the jump's, nor when few of their commands ran since)
    if (!q || !q->jumpIn || r->obs.serverTime - q->obs.serverTime != frameMsec || r->obs.trTime - q->obs.trTime < frameMsec - 10
        || fabsf(q->obs.velocity[2]) > 10 || r->obs.velocity[2] < 100) {
        return;
    }
    const float speed = sqrtf(2.0f * p->gravity * RP_JUMP_HEIGHT);
    const float flown = (speed - r->obs.velocity[2]) / (p->gravity * 1.15f) * 1000.0f; // (the air slows them too)
    const float left  = r->obs.trTime - q->obs.trTime - flown;

    p->jumpsAtOnce = left < 0.5f * RP_JUMP_DELAY;
}

static int RP_KeyIndex(int forwardmove, int rightmove)
{
    return (forwardmove > 0 ? 2 : forwardmove < 0 ? 0 : 1) * 3 + (rightmove > 0 ? 2 : rightmove < 0 ? 0 : 1);
}

// Added: the rate a bot turns at (degrees a ms), 0 when it isn't one or doesn't turn. The
// server moves bots itself, by the same angle each frame: over the last three snapshots
// the turn is exactly the same, and the command time is exactly one frame on each time.
// Theirs goes on so in 99 of 100 cases on the recorded matches
static float RP_EvenTurn(const rpPlayer_t *p, int frameMsec)
{
    float rate[3];

    for (int i = 0; i < 3; i++) {
        const rpRecord_t *r = RP_AtC(p, i), *q = RP_AtC(p, i + 1);

        if (!r || !q || r->air || q->air || r->obs.trTime - q->obs.trTime != frameMsec
            || r->obs.serverTime - q->obs.serverTime != frameMsec) {
            return 0;
        }
        rate[i] = (float)(RP_Wrap180((double)r->obs.yaw - (double)q->obs.yaw) / frameMsec);
        if (fabsf(rate[i]) < RP_EVEN_TURN || fabsf(rate[i] - rate[0]) > RP_EVEN_OFF) {
            return 0;
        }
    }
    // at the same speed, and their way turns with them
    const rpRecord_t *r = RP_AtC(p, 0), *q = RP_AtC(p, 1);
    const float speed = hypotf(r->obs.velocity[0], r->obs.velocity[1]), was = hypotf(q->obs.velocity[0], q->obs.velocity[1]);
    const double way = (atan2(r->obs.velocity[1], r->obs.velocity[0]) - atan2(q->obs.velocity[1], q->obs.velocity[0]))
                     * (180.0 / 3.14159265358979323846);

    if (speed < 60 || was < 60 || fabsf(speed - was) > 3 || fabs(RP_Wrap180(way) / frameMsec - rate[0]) > 5 * RP_EVEN_OFF) {
        return 0;
    }
    return (rate[0] + rate[1] + rate[2]) / 3;
}

// Added: for how many of the last four snapshots they have turned at nearly the same rate,
// as a part of them, to the left above 0 and to the right below. On the recorded matches
// who has for all four goes on with 82 to 94 of 100 parts of a turn of 20 to 90 degrees a
// second over the next 250 ms, who has for none or one with 50 to 80
static float RP_SteadyTurn(const rpPlayer_t *p)
{
    float later = 0;
    int   n     = 0;

    for (int i = 0; i < 5; i++) {
        const rpRecord_t *r = RP_AtC(p, i), *q = RP_AtC(p, i + 1);

        if (!r || !q || r->air || q->air || r->obs.trTime - q->obs.trTime < 10) {
            break;
        }
        const float rate = (float)RP_Wrap180((double)r->obs.yaw - (double)q->obs.yaw) / (r->obs.trTime - q->obs.trTime);

        if (i ? fabsf(rate - later) >= RP_STEADY * fmaxf(fabsf(rate), fabsf(later)) : fabsf(rate) < RP_STEADY_TURN) {
            break;
        }
        n     = i;
        later = rate;
    }
    return later > 0 ? 0.25f * n : -0.25f * n;
}

static float RP_Within(double value, double most)
{
    return (float)fmax(-most, fmin(value, most));
}

static float RP_Ago(int now, int then, float msec)
{
    return then ? msec / (now - then + msec) : 0;
}

// how many snapshots 50 ms are. By how far apart they come, and not by the server's frames: a
// client that asks for 20 a second (snaps, the default) gets no more from one that runs 40
static int RP_Every(const rpPlayer_t *p)
{
    const rpRecord_t *older = RP_AtC(p, 4);
    const int         apart = older ? (RP_AtC(p, 0)->obs.serverTime - older->obs.serverTime) / 4 : 50;

    return apart < 50 ? (50 + apart / 2) / (apart > 10 ? apart : 10) : 1;
}

// Added: what the shares are told of the time before: how they moved and turned at the
// last snapshots, the way they face now as forward, and what their torso does. (The fit
// was made with exactly these)
static void RP_AddPast(rpPlayer_t *p, int every)
{
    const rpRecord_t *r = RP_AtC(p, 0);
    const float       W = r->W > 60 ? r->W : 60;
    const int         now = r->obs.serverTime;
    float            *x = p->facts + RP_FACTS_NOW;

    for (int i = 0; i < RP_PAST; i++, x += RP_PAST_FACTS) {
        const rpRecord_t *q     = RP_AtC(p, i * every, RP_HISTORY);
        const rpRecord_t *older = RP_AtC(p, (i + 1) * every, RP_HISTORY);

        if (!q) {
            continue;
        }
        const float *v = q->obs.velocity;

        x[0] = 1;
        x[1] = RP_Within((v[0] * p->facing[0] + v[1] * p->facing[1]) / W, 2);
        x[2] = RP_Within((v[1] * p->facing[0] - v[0] * p->facing[1]) / W, 2);
        if (older) {
            const double dt = fmax(1.0, q->obs.trTime - older->obs.trTime);

            x[3] = RP_Within(RP_Wrap180((double)q->obs.yaw - older->obs.yaw) / dt * 10, 4);
            x[4] = RP_Within(dt / 50 - 1, 2);
        }
        if (q->key >= 0) {
            x[5] = 1;
            x[6] = (float)((rpKeys[q->key][0] > 0) - (rpKeys[q->key][0] < 0));
            x[7] = (float)((rpKeys[q->key][1] < 0) - (rpKeys[q->key][1] > 0));
        }
    }
    // (a time a server left out is worked out from what it sends besides, and may be anything)
    const float in = fminf(fmaxf(r->obs.torsoTime, 0), 60);

    x[r->obs.torso] = 1;
    x += RPT_COUNT;
    x[0] = in / (in + 0.3f);
    x[1] = RP_Ago(now, p->firedAt, 300);
    x[2] = RP_Ago(now, p->stoodAt, 500);
    x[3] = RP_Ago(now, p->movedAt, 500);
    x[4] = RP_Ago(now, p->airAt, 300);
    x[5] = W / 264.0f;
    x[6] = RP_Within(r->obs.velocity[2] / 100, 2);
    x[7] = r->obs.legs.cls == RPL_LAND;
    x[8] = r->obs.legs.cls == RPL_MOVE;
}

// Added: and what they look at, how they lean, and who is near them
static void RP_AddLook(rpPlayer_t *p, int every)
{
    const rpRecord_t *r = RP_AtC(p, 0), *q = RP_AtC(p, every), *older = RP_AtC(p, 3 * every);
    const rpOther_t  *foe = &r->obs.foe, *mate = &r->obs.mate;
    const float       c = p->facing[0], s = p->facing[1];
    float            *x = p->facts + RP_FACTS - RP_LOOK_FACTS;

    x[0] = r->obs.pitch / 45;
    x[1] = q ? fabsf(r->obs.pitch - q->obs.pitch) / 45 * 4 : 0;
    x[2] = r->obs.lean / 40;
    x[3] = q ? q->obs.lean / 40 : 0;
    x[4] = older ? older->obs.lean / 40 : 0;
    x[5] = fabsf(x[2]);
    if (foe->there) {
        const float ahead = foe->at[0] * c + foe->at[1] * s, left = foe->at[1] * c - foe->at[0] * s;
        const float angle = atan2f(left, ahead);

        x[6]  = 1;
        x[7]  = 400 / (401 + hypotf(ahead, left));
        x[8]  = 1 / (1 + 15 * fabsf(angle));
        x[9]  = angle / (0.1f + fabsf(angle));
        x[10] = hypotf(foe->velocity[0], foe->velocity[1]) / 264;
        x[11] = RP_Within((foe->velocity[0] * c + foe->velocity[1] * s) / 264, 1.5);
        x[12] = RP_Within((foe->velocity[1] * c - foe->velocity[0] * s) / 264, 1.5);
    }
    if (mate->there) {
        const float far = hypotf(mate->at[0], mate->at[1]) + 1, near = 60 / (60 + far);

        x[13] = 1;
        x[14] = near * (mate->at[0] * c + mate->at[1] * s) / far;
        x[15] = near * (mate->at[1] * c - mate->at[0] * s) / far;
        x[16] = near * RP_Within((mate->velocity[0] * c + mate->velocity[1] * s) / 264, 1.5);
        x[17] = near * RP_Within((mate->velocity[1] * c - mate->velocity[0] * s) / 264, 1.5);
        x[18] = near;
    }
    x[19] = r->obs.upper;
}

// Added: keeps when they last fired, stood, moved, were in the air and on a slope
static void RP_KeepPast(rpPlayer_t *p)
{
    const rpRecord_t *r   = RP_AtC(p, 0), *q = RP_AtC(p, 1);
    const int         now = r->obs.serverTime;

    if (r->obs.torso == RPT_FIRE) {
        p->firedAt = now;
    }
    if (r->air) {
        p->airAt = now;
    } else if (q && fabsf(r->obs.velocity[2]) >= 20 && fabsf(r->obs.origin[2] - q->obs.origin[2]) >= 0.02f * (now - q->obs.serverTime)) {
        p->slopeAt = now; // (after a long command their speed downward shows on the level too, but they stay as high)
    }
    if (hypotf(r->obs.velocity[0], r->obs.velocity[1]) < 5) {
        p->stoodAt = now;
    } else {
        p->movedAt = now;
    }
}

// the keys of each move, in water so deep
static void RP_MoveKeys(rpPlayer_t *p, int water)
{
    const rpRecord_t *r = RP_AtC(p, 0);
    const int         f = rpKeys[r->key][0], s = rpKeys[r->key][1];

    for (int m = 0; m < RPM_COUNT; m++) {
        const int key = m == RPM_STOP ? RP_KEY_NONE : m == RPM_FLIP ? RP_KeyIndex(f, -s) : m == RPM_DROP && f && s ? RP_KeyIndex(f, 0) : r->key;

        RP_LaneKeys(&p->lane, m, rpKeys[key][0], rpKeys[key][1], r->W, water, p->oldCmdScale);
    }
    p->laneWater = water;
}

// puts the moves back at the newest record
static void RP_LanesBack(rpPlayer_t *p)
{
    const rpRecord_t *r = RP_AtC(p, 0);

    RP_MoveKeys(p, r->obs.water);
    for (int i = 0; i < RP_LANES; i++) {
        p->lane.x[i] = p->lane.y[i] = 0;
        p->lane.vx[i]    = r->obs.velocity[0];
        p->lane.vy[i]    = r->obs.velocity[1];
        p->lane.ahead[i] = p->facing[0];
        p->lane.aside[i] = p->facing[1];
    }
}

// Added: gets the moves from the newest record ready to run (RP_Reach), and what
// their shares are told
static void RP_StartMoves(rpPlayer_t *p, int frameMsec)
{
    int               back = 0, further;
    const rpRecord_t *r = RP_AtC(p, 0), *q = RP_MovedBefore(p, 0, &back), *older = q ? RP_MovedBefore(p, back, &further) : NULL;
    const int         f = rpKeys[r->key][0], s = rpKeys[r->key][1];
    const double      speed = sqrt((double)r->obs.velocity[0] * r->obs.velocity[0] + (double)r->obs.velocity[1] * r->obs.velocity[1]);
    double            change = 0, dt = 50, held;
    int               changes = 0, seen = 0;
    float            *x = p->facts;

    p->factsAdded = 0;
    p->evenTurn   = RP_EvenTurn(p, frameMsec);

    p->turn[0] = p->turn[1] = 0;
    if (q) {
        const double dvx = (double)r->obs.velocity[0] - q->obs.velocity[0], dvy = (double)r->obs.velocity[1] - q->obs.velocity[1];
        const double yaw = RP_Wrap180((double)r->obs.yaw - (double)q->obs.yaw);

        change = sqrt(dvx * dvx + dvy * dvy);
        dt     = fmax(1.0, r->obs.trTime - q->obs.trTime);
        if (r->obs.trTime > q->obs.trTime) {
            p->turn[0] = p->turn[1] = (float)(yaw / (r->obs.trTime - q->obs.trTime));
        }
        if (older && r->trans && q->trans && r->obs.trTime > older->obs.trTime) {
            p->turn[1] = (float)((yaw + RP_Wrap180((double)q->obs.yaw - (double)older->obs.yaw)) / (r->obs.trTime - older->obs.trTime));
        }
    }

    // how long they have held these keys, and held the ones before
    if (q && q->key >= 0 && r->trans) {
        if (q->key != r->key && back == 1) { // (further back: that change is counted already)
            const int at = q->obs.trTime + r->sw;

            // (after a jump, or when they came into view with them, the time they took the keys
            // isn't known, but how long they have been seen with them is: it was 0 then)
            p->holdBefore = p->changeTime ? (float)(at - p->changeTime) : (float)(q->dwell * (r->obs.serverTime - q->obs.serverTime));
            p->changeTime = at;
        }
    } else {
        p->holdBefore = 0;
        p->changeTime = 0;
    }
    held = p->changeTime ? r->obs.trTime - p->changeTime : 1000;
    for (int i = 0; i < 12; i++) {
        const rpRecord_t *a = RP_AtC(p, i), *b = RP_AtC(p, i + 1);

        if (!a || !b || a->key < 0 || b->key < 0) {
            break;
        }
        seen++;
        changes += a->key != b->key;
    }

    // (the fit was made with exactly these, on servers of 20 frames a second. Who gets 30 or 40
    // snapshots a second is told the past by nearly the same times: every so many of them. The
    // last two turns and how often the keys changed are by snapshots all the same)
    const int every = RP_Every(p);
    const int dwell = r->dwell / every;

    memset(x, 0, sizeof(p->facts));
    x[0]  = 1;
    x[1]  = (float)fmin(speed / ((r->W > 1 ? r->W : 1) * (r->obs.water ? RP_WaterCap(r->obs.water) * 8 / (6 + 2 * r->obs.water) : 1)), 1.5);
    x[2]  = (float)fmin(r->res / 8.0, 3.0);
    x[3]  = dwell == 0;
    x[4]  = dwell == 1;
    x[5]  = (float)fmin(dwell / 10.0, 2.0);
    x[6]  = (float)fmin(change / dt * 10.0, 4.0);
    x[7]  = (float)fmin(fabs(p->turn[0]) * 10.0, 4.0);
    x[8]  = f == 0 && s == 0;
    x[9]  = f > 0 && s == 0;
    x[10] = f < 0 && s == 0;
    x[11] = f == 0 && s != 0;
    x[12] = f != 0 && s != 0;
    x[13] = seen ? 2.0f * changes / seen : 0;
    x[14] = (float)fmin(held / 500.0, 2.0);
    x[15] = (float)fmin(p->holdBefore / 500.0, 2.0);
    x[16] = p->holdBefore > 0 && held > p->holdBefore;
    x[17] = !r->obs.legs.run;
    x[18] = r->obs.legs.crouch;
    x[19] = RP_AnimPenalty(r->key, r->obs.legs.dir) > 0;
    x[20] = r->obs.legs.cls == RPL_IDLE;
    x[21] = seen < 4;
    x[22] = (float)fmin(fabs(p->turn[1]) * 10.0, 4.0);
    x[23] = (float)fmin(fabs(p->turn[1] - p->turn[0]) * 10.0, 4.0);
    x[24] = (float)fmax(0.0, fmin(p->late / 30.0, 2.0));
    x[25] = (float)fmax(0.0, fmin(-p->late / 30.0, 2.0));
    // Added: the walls around, and which way they turn and strafe already
    for (int i = 0; i < RP_RAYS; i++) {
        const float wall = r->obs.wall[i];

        x[RP_SIDED + i]           = wall;
        x[RP_SIDED + RP_RAYS + i] = fmaxf(0, 1 - (1 - wall) * RP_RAY_REACH / RP_WALL_NEAR);
    }
    x[44] = RP_Within(p->turn[0] * 10.0, 4);
    x[45] = RP_Within(p->turn[1] * 10.0, 4);
    x[46] = s > 0 ? -1.0f : s < 0 ? 1.0f : 0.0f;
    x[47] = f < 0 ? -x[46] : 0.0f;
    x[48] = RP_SteadyTurn(p);
    RP_Facing(r->obs.yaw, p->facing);
    RP_AddPast(p, every);
    RP_AddLook(p, every);
    for (int i = 0; i < RP_FACTS; i++) {
        x[i] = fabsf(x[i]) < 100 ? x[i] : 0; // (none is near that: only a broken server's)
    }

    RP_LanesBack(p);
    p->firstStep = 0;
    p->lastStep  = -1;
    p->pathValid = 1;
}

// a new history, of the same player
static void RP_StartAnew(rpPlayer_t *p)
{
    const int jumpsAtOnce = p->jumpsAtOnce;

    RP_Reset(p);
    p->jumpsAtOnce = jumpsAtOnce;
}

void RP_Ingest(rpPlayer_t *p, const rpObs_t *obs, const rpServer_t *srv)
{
    rpRecord_t *prev = RP_At(p, 0);
    rpRecord_t *cur;
    float       vz;

    if (prev && !obs->reset) {
        // a jump no run could make: a respawn or teleport without the teleport bit
        float dx = obs->origin[0] - prev->obs.origin[0];
        float dy = obs->origin[1] - prev->obs.origin[1];
        int   ms = obs->serverTime - prev->obs.serverTime;
        // Changed: over the time their commands ran for, when that is longer:
        // after a stall they land at once, and 250 ms of running counted as a
        // teleport, which forgets the player's keys
        if (obs->trTime && prev->obs.trTime && obs->trTime - prev->obs.trTime > ms) {
            ms = obs->trTime - prev->obs.trTime < 1000 ? obs->trTime - prev->obs.trTime : 1000;
        }
        float dt = ms * 0.001f;
        if (sqrtf(dx * dx + dy * dy) > 500.0f * dt + 32.0f) {
            RP_StartAnew(p);
            prev = NULL;
        }
    }
    // (Changed: a teleport by its bit too. A short one passed for running)
    if (obs->reset || (prev && (obs->serverTime <= prev->obs.serverTime || obs->teleportBit != prev->obs.teleportBit))) {
        RP_StartAnew(p);
        prev = NULL;
    }
    p->head = (p->head + 1) % RP_HISTORY;
    if (p->count < RP_HISTORY) {
        p->count++;
    }
    cur = &p->rec[p->head];
    memset(cur, 0, sizeof(*cur));
    cur->obs = *obs;

    const int   w       = obs->weapon;
    rpWeapon_t *weapon  = srv->learn && w >= 0 && w < RP_WEAPONS && obs->runSpeed > 0 ? &srv->learn->weapon[w] : nullptr;
    const bool  walking = obs->legs.cls == RPL_MOVE && !obs->legs.run;
    rpSpeeds_t *speeds  = weapon ? (walking ? &weapon->walk : &weapon->run) : nullptr;
    const int   backup  = weapon ? RP_SpeedMedian(walking ? weapon->run : weapon->walk) : 0;

    cur->W   = RP_WishSpeed(obs, RP_MoveSpeed(*obs, prev, srv->oldCmdScale, speeds, backup ? backup : obs->runSpeed));
    vz       = obs->velocity[2];
    cur->air = !obs->onGround && (obs->legs.cls == RPL_JUMP || obs->legs.cls == RPL_FALL || (fabsf(vz) > 150 && !obs->onSlope));
    // Added: a takeoff animation on a player still on the ground (on a slope
    // they have some vertical speed), who was on it a snapshot ago: the jump
    // gets its speed RP_JUMP_DELAY after the state began, on the first server
    // frame from then
    if (prev && !prev->air && cur->air && obs->legs.cls == RPL_JUMP && obs->legs.takeoff && fabsf(vz) <= 150) {
        const int frame = srv->frameMsec > 0 ? srv->frameMsec : 50;

        cur->jumpIn = (RP_JUMP_DELAY + frame - 1) / frame * frame;
        if (p->jumpsAtOnce) {
            cur->jumpIn = 1;
        }
    }
    if (prev) {
        int dtr  = obs->trTime - prev->obs.trTime;
        int step = obs->serverTime - prev->obs.serverTime;
        // Changed: over a snapshot lost between them (two server frames) too:
        // the server ran every command between the two command times, and the
        // keys are found over that span as over one frame's.
        cur->trans = obs->trTime && prev->obs.trTime && obs->teleportBit == prev->obs.teleportBit
                  && (step == srv->frameMsec || step == 2 * srv->frameMsec) && dtr > 0 && dtr <= RP_MAX_INTERVAL && !cur->air
                  && !prev->air;
    }
    RP_Infer(p, srv, speeds, backup);
    p->silent      = RP_StalledFrames(p, srv->frameMsec);
    p->usualOffset = RP_UsualOffset(p, srv->frameMsec);

    p->late        = (float)((double)(obs->serverTime - obs->trTime) - p->usualOffset);
    p->lateFor     = 0;
    for (int i = 1; i <= 3 && fabsf(p->late) > RP_LATE; i++) {
        const rpRecord_t *older = RP_AtC(p, i);

        if (!older || !older->obs.trTime
            || (older->obs.serverTime - older->obs.trTime - p->usualOffset) * (p->late > 0 ? 1 : -1) < 0.6 * fabsf(p->late)) {
            break;
        }
        p->lateFor = i;
    }

    p->oldCmdScale = srv->oldCmdScale;
    p->gravity     = srv->gravity > 0 ? srv->gravity : 800.0f;
    RP_JumpSeen(p, srv->frameMsec);
    if (cur->air) {
        RP_AirKeys(p, srv);
    }

    RP_KeepPast(p);
    p->pathValid = 0;
    if (cur->key >= 0 && !cur->air) {
        RP_StartMoves(p, srv->frameMsec);
    }
}

/*
==================
Where they will be

Added: the share of each move, by a small network fitted on recorded matches
(807,000 snapshots of 133 matches on stock 1.11 and OpenMoHAA servers), for the
smallest distance between where a player is drawn and where the server had them,
with little change from one snapshot to the next. Its weights are fixed: the same
for every player on every server, and nothing is learned from anybody in a game.
It is told of the walls around them (CG_RP_Walls): nobody runs on into a wall, and
a corner is seen before the turn.

Changed: two hidden layers, and it is told how they moved, turned and held their
keys at the last five snapshots, a quarter of a second, what their torso does (who
fires was drawn 1.4 units too far on), where they look, how they lean and who is near
them. Beside the shares it gives a small shift of their mean, how their view turns on
(RP_PredictYaw), and how much earlier a run ends (RP_Hold; fitted last, with the rest as
it is). It was taught by the mean of larger ones, which has less of the matches' chance
in it than one fit has, and also by players of the simulation and by bots, so that who
moves like clockwork is no worse off
==================
*/

// the times ahead at which the network gives the shares (ms). Between two of them they go straight
static const float rpKnots[RP_KNOTS] = {0, 40, 80, 120, 160, 210, 270, RP_SHARES_FAR};

// Folded & register-tiled portable MLP tables built once at runtime from remote_predict_fit.h.
// Exploits RP_Turn left/right mirror symmetry in both Layer 1 (inputs) and Layer 3 (outputs),
// fuses rpFitHold linearly into the Layer 1 squash pass, and keeps dense Layer 2/3 accumulators
// in wide SIMD register tiles (32/24 floats) to saturate FMA pipelines without stack writeback.
namespace {

constexpr int RP_L1_EVEN_SING  = 83;                        // non-bias even inputs (row 0 is bias)
constexpr int RP_L1_PAIRS      = 8;                         // 2 * (RP_RAYS / 2) swapped wall ray pairs
constexpr int RP_L1_EVEN_ROWS  = RP_L1_EVEN_SING + RP_L1_PAIRS; // 91
constexpr int RP_L1_ODD_SING   = 27;
constexpr int RP_L1_ODD_ROWS   = RP_L1_ODD_SING + RP_L1_PAIRS;  // 35

constexpr int RP_L2_TILE       = 32;
constexpr int RP_L2_TILES      = RP_FIT_SECOND / RP_L2_TILE; // 64 / 32 = 2

// Layer 3 symmetry split per knot:
//   Even (10/knot -> 80 total = 32 + 32 + 16): RPM_KEEP..RPM_SWEEP (0..7), shift_along (10), LR_avg
//   Odd  ( 3/knot -> 24 total): shift_aside (11), turn (12), LR_diff
constexpr int RP_L3_EVEN_KNOT  = 10;
constexpr int RP_L3_ODD_KNOT   = 3;
constexpr int RP_L3_EVEN_OUT   = RP_KNOTS * RP_L3_EVEN_KNOT; // 80
constexpr int RP_L3_ODD_OUT    = RP_KNOTS * RP_L3_ODD_KNOT;  // 24

static_assert(RP_FIT_FIRST % 16 == 0, "RP_FIT_FIRST must be a multiple of 16");
static_assert(RP_FIT_SECOND % RP_L2_TILE == 0, "RP_FIT_SECOND must be a multiple of 32");
static_assert(RP_L3_EVEN_OUT == 80 && RP_L3_ODD_OUT == 24, "unexpected Layer 3 symmetry dimensions");
static_assert(RP_FACTS == 1 + RP_L1_EVEN_SING + RP_L1_ODD_SING + 2 * RP_L1_PAIRS, "symmetry index count mismatch");

struct rpFoldedNet_t {
    uint8_t evenIdx[RP_L1_EVEN_SING];
    uint8_t oddIdx[RP_L1_ODD_SING];
    uint8_t pairA[RP_L1_PAIRS];
    uint8_t pairB[RP_L1_PAIRS];

    // Layer 1 row-major (contiguous 352-float streaming rows, 4 rows per accumulator pass)
    alignas(64) float l1Bias[RP_FIT_FIRST];
    alignas(64) float l1Even[RP_L1_EVEN_ROWS][RP_FIT_FIRST];
    alignas(64) float l1Odd[RP_L1_ODD_ROWS][RP_FIT_FIRST];
    alignas(64) float holdT[RP_HOLDS][RP_FIT_FIRST];

    // Layer 2 blocked into 2 tiles of 32 outputs (8+8 SIMD regs per tile)
    alignas(64) float l2Bias[RP_L2_TILES][RP_L2_TILE];
    alignas(64) float l2W[RP_L2_TILES][RP_FIT_FIRST][RP_L2_TILE];

    // Layer 3 symmetry-folded: 80 even outputs (32 + 32 + 16) + 24 odd outputs
    alignas(64) float l3EvenBias[RP_L3_EVEN_OUT];
    alignas(64) float l3EvenW0[RP_FIT_SECOND][32];
    alignas(64) float l3EvenW1[RP_FIT_SECOND][32];
    alignas(64) float l3EvenW2[RP_FIT_SECOND][16];
    alignas(64) float l3OddW[RP_FIT_SECOND][RP_L3_ODD_OUT];

    rpFoldedNet_t()
    {
        int8_t kind[RP_FACTS] = {}; // 0: even, 1: odd, 2: pair
        int    nPair = 0;
        for (int i = 0; i < RP_RAYS / 2; i++) {
            for (int first = RP_SIDED; first < RP_SIDED + 2 * RP_RAYS; first += RP_RAYS) {
                const int a  = first + i;
                const int b  = first + RP_RAYS - 1 - i;
                pairA[nPair] = (uint8_t)a;
                pairB[nPair] = (uint8_t)b;
                kind[a] = kind[b] = 2;
                nPair++;
            }
        }
        for (int i = RP_SIDED + 2 * RP_RAYS; i < RP_FACTS_NOW; i++) {
            kind[i] = 1;
        }
        for (int i = 0; i < RP_PAST; i++) {
            const int base = RP_FACTS_NOW + i * RP_PAST_FACTS;
            kind[base + 2] = 1;
            kind[base + 3] = 1;
            kind[base + 7] = 1;
        }
        {
            const int lookBase = RP_FACTS - RP_LOOK_FACTS;
            for (int i : {2, 3, 4, 9, 12, 15, 17}) {
                kind[lookBase + i] = 1;
            }
        }
        int nEven = 0, nOdd = 0;
        for (int i = 1; i < RP_FACTS; i++) {
            if (kind[i] == 0) {
                evenIdx[nEven++] = (uint8_t)i;
            } else if (kind[i] == 1) {
                oddIdx[nOdd++] = (uint8_t)i;
            }
        }

        // Pack Layer 1 row-major
        memcpy(l1Bias, rpFitFirst[0], sizeof(l1Bias));
        for (int r = 0; r < RP_L1_EVEN_SING; r++) {
            memcpy(l1Even[r], rpFitFirst[evenIdx[r]], sizeof(l1Even[r]));
        }
        for (int r = 0; r < RP_L1_ODD_SING; r++) {
            memcpy(l1Odd[r], rpFitFirst[oddIdx[r]], sizeof(l1Odd[r]));
        }
        for (int q = 0; q < RP_L1_PAIRS; q++) {
            const int a = pairA[q], b = pairB[q];
            for (int j = 0; j < RP_FIT_FIRST; j++) {
                l1Even[RP_L1_EVEN_SING + q][j] = rpFitFirst[a][j] + rpFitFirst[b][j];
                l1Odd[RP_L1_ODD_SING + q][j]   = rpFitFirst[a][j] - rpFitFirst[b][j];
            }
        }

        // Transpose rpFitHold (first 352 rows -> [2][352])
        for (int j = 0; j < RP_FIT_FIRST; j++) {
            for (int h = 0; h < RP_HOLDS; h++) {
                holdT[h][j] = rpFitHold[j][h];
            }
        }

        // Pack Layer 2 into 2 tiles of 32 outputs
        for (int t = 0; t < RP_L2_TILES; t++) {
            const int j0 = t * RP_L2_TILE;
            for (int c = 0; c < RP_L2_TILE; c++) {
                l2Bias[t][c] = rpFitSecond[RP_FIT_FIRST][j0 + c];
            }
            for (int i = 0; i < RP_FIT_FIRST; i++) {
                for (int c = 0; c < RP_L2_TILE; c++) {
                    l2W[t][i][c] = rpFitSecond[i][j0 + c];
                }
            }
        }

        // Pack Layer 3 with output symmetry folding
        auto setEven = [&](int dst, float bias, auto weightAt) {
            l3EvenBias[dst] = bias;
            for (int i = 0; i < RP_FIT_SECOND; i++) {
                const float w = weightAt(i);
                if (dst < 32) {
                    l3EvenW0[i][dst] = w;
                } else if (dst < 64) {
                    l3EvenW1[i][dst - 32] = w;
                } else {
                    l3EvenW2[i][dst - 64] = w;
                }
            }
        };
        static const int evenMap[9] = {0, 1, 2, 3, 4, 5, 6, 7, 10};
        for (int k = 0; k < RP_KNOTS; k++) {
            const int oBase = k * RP_OUT;
            const int eBase = k * RP_L3_EVEN_KNOT;
            const int dBase = k * RP_L3_ODD_KNOT;

            for (int m = 0; m < 9; m++) {
                const int col = oBase + evenMap[m];
                setEven(eBase + m, rpFitOut[RP_FIT_SECOND][col], [&](int i) { return rpFitOut[i][col]; });
            }
            {
                const int colL = oBase + RPM_LEFT;
                const int colR = oBase + RPM_RIGHT;
                setEven(
                    eBase + 9,
                    0.5f * (rpFitOut[RP_FIT_SECOND][colL] + rpFitOut[RP_FIT_SECOND][colR]),
                    [&](int i) { return 0.5f * (rpFitOut[i][colL] + rpFitOut[i][colR]); }
                );
                for (int i = 0; i < RP_FIT_SECOND; i++) {
                    l3OddW[i][dBase + 2] = 0.5f * (rpFitOut[i][colL] - rpFitOut[i][colR]);
                }
            }
            for (int m = 0; m < 2; m++) {
                const int col = oBase + RPM_COUNT + 1 + m;
                for (int i = 0; i < RP_FIT_SECOND; i++) {
                    l3OddW[i][dBase + m] = rpFitOut[i][col];
                }
            }
        }
    }
};

static const rpFoldedNet_t &RP_FoldedNet(void)
{
    static const rpFoldedNet_t net;
    return net;
}

static void RP_AccumSparse(
    const float (*__restrict weights)[RP_FIT_FIRST],
    const uint8_t *__restrict idx,
    const float *__restrict val,
    int count,
    float *__restrict acc
)
{
    for (int j0 = 0; j0 < RP_FIT_FIRST; j0 += 32) {
        float a[32];
        for (int c = 0; c < 32; c++) {
            a[c] = acc[j0 + c];
        }
        int k = 0;
        for (; k + 2 <= count; k += 2) {
            const float             v0 = val[k], v1 = val[k + 1];
            const float *__restrict r0 = weights[idx[k]] + j0;
            const float *__restrict r1 = weights[idx[k + 1]] + j0;
            for (int c = 0; c < 32; c++) {
                a[c] += v0 * r0[c];
                a[c] += v1 * r1[c];
            }
        }
        if (k < count) {
            const float             v0 = val[k];
            const float *__restrict r0 = weights[idx[k]] + j0;
            for (int c = 0; c < 32; c++) {
                a[c] += v0 * r0[c];
            }
        }
        for (int c = 0; c < 32; c++) {
            acc[j0 + c] = a[c];
        }
    }
}

template<int N>
static void RP_DenseTile(
    const float *__restrict in,
    const float (*__restrict w)[N],
    const float *__restrict bias,
    float *__restrict out
)
{
    alignas(64) float acc[N];
    if (bias) {
        for (int c = 0; c < N; c++) {
            acc[c] = bias[c];
        }
    } else {
        for (int c = 0; c < N; c++) {
            acc[c] = 0.0f;
        }
    }
    for (int i = 0; i < RP_FIT_SECOND; i++) {
        const float             v  = in[i];
        const float *__restrict wi = w[i];
        for (int c = 0; c < N; c++) {
            acc[c] += v * wi[c];
        }
    }
    for (int c = 0; c < N; c++) {
        out[c] = acc[c];
    }
}

struct rpStepLut_t {
    float yawGoneRad[RP_PATH_STEPS + 1];
    float turnGoneRad[RP_PATH_STEPS + 1];
    float sweepGoneRad[RP_PATH_STEPS + 1];
    float veerCos[RP_PATH_STEPS + 1];
    float veerSin[RP_PATH_STEPS + 1];

    rpStepLut_t()
    {
        const float degToRad = (float)(3.14159265358979323846 / 180.0);
        for (int step = 0; step <= RP_PATH_STEPS; step++) {
            const float dt     = (float)(step * RP_PATH_STEP);
            yawGoneRad[step]   = RP_YAW_TAU * (1.0f - expf(-dt / RP_YAW_TAU)) * degToRad;
            turnGoneRad[step]  = RP_TURN_TAU * (1.0f - expf(-dt / RP_TURN_TAU)) * degToRad;
            sweepGoneRad[step] = RP_SWEEP_TAU * (1.0f - expf(-dt / RP_SWEEP_TAU)) * degToRad;
            const float vAngle = RP_VEER * RP_VEER_TAU * (1.0f - expf(-dt / RP_VEER_TAU)) * degToRad;
            veerCos[step]      = cosf(vAngle);
            veerSin[step]      = sinf(vAngle);
        }
    }
};

static const rpStepLut_t &RP_StepLut(void)
{
    static const rpStepLut_t lut;
    return lut;
}

} // namespace

// what the network makes of the facts, at each of rpKnots: once a snapshot, for the scene as
// it is and turned over, so that both sides are the same
static void RP_AddFacts(rpPlayer_t *p)
{
    static_assert(RP_FIT_FACTS == RP_FACTS && RP_FIT_OUT == RP_KNOTS * RP_OUT, "remote_predict_fit.h has another size");
    if (p->factsAdded) {
        return;
    }
    const rpFoldedNet_t &net = RP_FoldedNet();
    const float         *x   = p->facts;
    const float          x0  = x[0];

    // Collect sparse non-zero even and odd inputs once
    uint8_t evenAt[RP_L1_EVEN_ROWS];
    float   evenVal[RP_L1_EVEN_ROWS];
    int     nEven = 0;
#if defined(__clang__)
#pragma clang loop unroll(disable)
#endif
    for (int r = 0; r < RP_L1_EVEN_SING; r++) {
        const float v = x[net.evenIdx[r]];
        if (v != 0.0f) {
            evenAt[nEven]  = (uint8_t)r;
            evenVal[nEven] = v;
            nEven++;
        }
    }
    uint8_t oddAt[RP_L1_ODD_ROWS];
    float   oddVal[RP_L1_ODD_ROWS];
    int     nOdd = 0;
#if defined(__clang__)
#pragma clang loop unroll(disable)
#endif
    for (int r = 0; r < RP_L1_ODD_SING; r++) {
        const float v = x[net.oddIdx[r]];
        if (v != 0.0f) {
            oddAt[nOdd]  = (uint8_t)r;
            oddVal[nOdd] = v;
            nOdd++;
        }
    }
    for (int q = 0; q < RP_L1_PAIRS; q++) {
        const float a = x[net.pairA[q]], b = x[net.pairB[q]];
        const float s = 0.5f * (a + b);
        const float d = 0.5f * (a - b);
        if (s != 0.0f) {
            evenAt[nEven]  = (uint8_t)(RP_L1_EVEN_SING + q);
            evenVal[nEven] = s;
            nEven++;
        }
        if (d != 0.0f) {
            oddAt[nOdd]  = (uint8_t)(RP_L1_ODD_SING + q);
            oddVal[nOdd] = d;
            nOdd++;
        }
    }

    // Layer 1 (mirror-folded, 4-row streaming)
    alignas(64) float evenAcc[RP_FIT_FIRST];
    alignas(64) float oddAcc[RP_FIT_FIRST] = {};
    for (int j = 0; j < RP_FIT_FIRST; j++) {
        evenAcc[j] = x0 * net.l1Bias[j];
    }
    RP_AccumSparse(net.l1Even, evenAt, evenVal, nEven, evenAcc);
    RP_AccumSparse(net.l1Odd, oddAt, oddVal, nOdd, oddAcc);

    // Fuse Layer 1 squash + linear rpFitHold fold (4-lane SIMD reduction)
    alignas(64) float first0[RP_FIT_FIRST];
    alignas(64) float first1[RP_FIT_FIRST];
    float             h0v[4] = {}, h1v[4] = {};
    const float *__restrict h0W = net.holdT[0];
    const float *__restrict h1W = net.holdT[1];
    for (int j = 0; j < RP_FIT_FIRST; j += 4) {
        for (int c = 0; c < 4; c++) {
            const float e   = evenAcc[j + c];
            const float o   = oddAcc[j + c];
            const float a   = e + o;
            const float b   = e - o;
            const float sa  = a / (1.0f + fabsf(a));
            const float sb  = b / (1.0f + fabsf(b));
            first0[j + c]   = sa;
            first1[j + c]   = sb;
            const float avg = 0.5f * (sa + sb);
            h0v[c] += avg * h0W[j + c];
            h1v[c] += avg * h1W[j + c];
        }
    }
    const float slopeAgo = RP_Ago(RP_AtC(p, 0)->obs.serverTime, p->slopeAt, 1000);
    p->holds[0] = rpFitHold[RP_FIT_FIRST + 1][0] + (h0v[0] + h0v[1]) + (h0v[2] + h0v[3]) + slopeAgo * rpFitHold[RP_FIT_FIRST][0];
    p->holds[1] = rpFitHold[RP_FIT_FIRST + 1][1] + (h1v[0] + h1v[1]) + (h1v[2] + h1v[3]) + slopeAgo * rpFitHold[RP_FIT_FIRST][1];

    // Layer 2 (352 -> 64 dense, 2 tiles of 32 outputs, 16 SIMD accumulators/tile) + squash + even/odd split
    alignas(64) float sEven[RP_FIT_SECOND];
    alignas(64) float sOdd[RP_FIT_SECOND];
    for (int t = 0; t < RP_L2_TILES; t++) {
        float acc0[RP_L2_TILE], acc1[RP_L2_TILE];
        const float *__restrict bias = net.l2Bias[t];
        for (int c = 0; c < RP_L2_TILE; c++) {
            acc0[c] = bias[c];
            acc1[c] = bias[c];
        }
        for (int i = 0; i < RP_FIT_FIRST; i++) {
            const float             a = first0[i];
            const float             b = first1[i];
            const float *__restrict w = net.l2W[t][i];
            for (int c = 0; c < RP_L2_TILE; c++) {
                acc0[c] += a * w[c];
                acc1[c] += b * w[c];
            }
        }
        const int j0 = t * RP_L2_TILE;
        for (int c = 0; c < RP_L2_TILE; c++) {
            const float s0 = acc0[c] / (1.0f + fabsf(acc0[c]));
            const float s1 = acc1[c] / (1.0f + fabsf(acc1[c]));
            sEven[j0 + c]  = 0.5f * (s0 + s1);
            sOdd[j0 + c]   = 0.5f * (s0 - s1);
        }
    }

    // Layer 3 (64 -> 80 even [32+32+16] + 24 odd, clean register-tiled SIMD passes)
    alignas(64) float evenOut[RP_L3_EVEN_OUT];
    alignas(64) float oddOut[RP_L3_ODD_OUT];
    RP_DenseTile<32>(sEven, net.l3EvenW0, net.l3EvenBias, evenOut);
    RP_DenseTile<32>(sEven, net.l3EvenW1, net.l3EvenBias + 32, evenOut + 32);
    RP_DenseTile<16>(sEven, net.l3EvenW2, net.l3EvenBias + 64, evenOut + 64);
    RP_DenseTile<RP_L3_ODD_OUT>(sOdd, net.l3OddW, NULL, oddOut);

    for (int k = 0; k < RP_KNOTS; k++) {
        const float *e   = evenOut + k * RP_L3_EVEN_KNOT;
        const float *o   = oddOut + k * RP_L3_ODD_KNOT;
        float       *dst = p->knot[k];

        for (int m = 0; m < 8; m++) {
            dst[m] = e[m];
        }
        dst[RPM_LEFT]      = e[9] + o[2];
        dst[RPM_RIGHT]     = e[9] - o[2];
        dst[RPM_COUNT]     = e[8];
        dst[RPM_COUNT + 1] = o[0];
        dst[RPM_COUNT + 2] = o[1];
    }
    p->factsAdded = 1;
}

// the first of the two of rpKnots around a time ahead, and what the network gives at both
static int RP_Between(rpPlayer_t *p, float at, const float **from, const float **to)
{
    int k = 0;

    RP_AddFacts(p);
    while (k < RP_KNOTS - 2 && at >= rpKnots[k + 1]) {
        k++;
    }
    *from = p->knot[k];
    *to   = p->knot[k + 1];
    return k;
}

// the shares at t ms after the newest record, and how far the mean of the moves is off
// on average (units, along the way they face and to its left)
static void RP_Shares(rpPlayer_t *p, double t, float share[RPM_COUNT], float shift[2])
{
    // (further ahead than they were fitted for, as at the end of that)
    const float  at = (float)fmin(t, RP_SHARES_FAR);
    const float *from, *to;
    const int    k    = RP_Between(p, at, &from, &to);
    const float  part = (at - rpKnots[k]) / (rpKnots[k + 1] - rpKnots[k]);
    float        most, sum = 0;

    for (int m = 0; m < RPM_COUNT; m++) {
        share[m] = from[m] + part * (to[m] - from[m]);
    }
    for (int i = 0; i < 2; i++) {
        shift[i] = at * at * RP_SHIFT * (from[RPM_COUNT + i] + part * (to[RPM_COUNT + i] - from[RPM_COUNT + i]));
    }
    most = share[0];
    for (int m = 1; m < RPM_COUNT; m++) {
        most = fmaxf(most, share[m]);
    }
    for (int m = 0; m < RPM_COUNT; m++) {
        share[m] = expf(share[m] - most);
        sum += share[m];
    }
    for (int m = 0; m < RPM_COUNT; m++) {
        share[m] /= sum;
    }
}

// runs the moves on by one step, to that step of the path
static void RP_StepMoves(rpPlayer_t *p, int step)
{
    const rpStepLut_t &lut = RP_StepLut();
    const float        c = p->facing[0], s = p->facing[1];
    const float        t0 = p->turn[0], t1 = p->turn[1];

    if (t0 != 0.0f) {
        // RPM_KEEP, RPM_FLIP and RPM_DROP share turn[0] and RP_YAW_TAU
        const float angle0 = t0 * lut.yawGoneRad[step];
        const float cos0 = cosf(angle0), sin0 = sinf(angle0);
        const float ah0 = c * cos0 - s * sin0;
        const float as0 = s * cos0 + c * sin0;
        p->lane.ahead[RPM_KEEP] = p->lane.ahead[RPM_FLIP] = p->lane.ahead[RPM_DROP] = ah0;
        p->lane.aside[RPM_KEEP] = p->lane.aside[RPM_FLIP] = p->lane.aside[RPM_DROP] = as0;

        // RPM_TURN uses turn[0] with RP_TURN_TAU
        const float angleT = t0 * lut.turnGoneRad[step];
        const float cosT = cosf(angleT), sinT = sinf(angleT);
        p->lane.ahead[RPM_TURN] = c * cosT - s * sinT;
        p->lane.aside[RPM_TURN] = s * cosT + c * sinT;
    }
    if (t1 != 0.0f) {
        const float angleS = t1 * lut.sweepGoneRad[step];
        const float cosS = cosf(angleS), sinS = sinf(angleS);
        p->lane.ahead[RPM_SWEEP] = c * cosS - s * sinS;
        p->lane.aside[RPM_SWEEP] = s * cosS + c * sinS;
    }
    // RPM_LEFT / RPM_RIGHT veer at constant RP_VEER / RP_VEER_TAU
    {
        const float vc = lut.veerCos[step], vs = lut.veerSin[step];
        p->lane.ahead[RPM_LEFT]  = c * vc - s * vs;
        p->lane.aside[RPM_LEFT]  = s * vc + c * vs;
        p->lane.ahead[RPM_RIGHT] = c * vc + s * vs;
        p->lane.aside[RPM_RIGHT] = s * vc - c * vs;
    }
    RP_PmoveLanes<RP_LANES>(&p->lane, RP_PATH_STEP, p->laneWater);
}

// the place these parts of the moves make at the step they have been run to
static void RP_Mean(const rpPlayer_t *p, const float part[RPM_COUNT], float t, float out[2])
{
    const rpRecord_t *r = RP_AtC(p, 0);

    out[0] = out[1] = 0;
    for (int m = 0; m < RPM_COUNT; m++) {
        out[0] += part[m] * (m == RPM_COAST ? r->obs.velocity[0] * (t / 1000) : p->lane.x[m]);
        out[1] += part[m] * (m == RPM_COAST ? r->obs.velocity[1] * (t / 1000) : p->lane.y[m]);
    }
}

// the mean of all the moves at the step they have been run to, with the network's shift
static void RP_Expect(rpPlayer_t *p, float t, float out[2])
{
    const float *v = RP_AtC(p, 0)->obs.velocity;
    float        share[RPM_COUNT], shift[2];

    RP_Shares(p, t, share, shift);
    RP_Mean(p, share, t, out);
    if (v[0] * v[0] + v[1] * v[1] < 1) {
        return; // (who stands, or was stopped by a wall, isn't shifted)
    }
    out[0] += shift[0] * p->facing[0] - shift[1] * p->facing[1];
    out[1] += shift[0] * p->facing[1] + shift[1] * p->facing[0];
}

// makes the path hold the steps from first to last. Only what a frame needs is
// run: a snapshot's frames ask for one step more every RP_PATH_STEP ms
static void RP_Reach(rpPlayer_t *p, int first, int last)
{
    const rpRecord_t *r = RP_AtC(p, 0);

    if (p->lastStep >= 0 && first < p->firstStep) {
        // earlier than before (the lead fell): from the start again
        RP_LanesBack(p);
        p->lastStep = -1;
    }
    if (p->lastStep < 0 || first > p->lastStep + 1) {
        p->firstStep = first; // (the steps between are run but not weighed)
    }
    for (int i = p->lastStep + 1; i <= last; i++) {
        const float t = (float)(i * RP_PATH_STEP);

        if (i && p->evenTurn == 0) {
            if (r->obs.waterAt && t > r->obs.waterAt && p->laneWater != r->obs.waterThen) {
                RP_MoveKeys(p, r->obs.waterThen);
            }
            RP_StepMoves(p, i);
        }
        p->lastStep = i;
        if (i < first) {
            continue;
        }
        if (p->evenTurn != 0) {
            // on along their circle
            const double omega = p->evenTurn * (3.14159265358979323846 / 180.0), angle = omega * t;
            const double vx = r->obs.velocity[0] / 1000.0, vy = r->obs.velocity[1] / 1000.0;

            p->path[i][0] = (float)((vx * sin(angle) - vy * (1 - cos(angle))) / omega);
            p->path[i][1] = (float)((vy * sin(angle) + vx * (1 - cos(angle))) / omega);
        } else {
            RP_Expect(p, t, p->path[i]);
        }
    }
}

// how many snapshots they have run on for as they do now, up to RP_PUSH_DWELL by their
// speed too: no keys explain the way of one who slides along a wall
static int RP_EvenFor(const rpPlayer_t *p)
{
    const rpRecord_t *r = RP_AtC(p, 0);

    for (int i = 0; r->dwell < RP_PUSH_DWELL; i++) {
        const rpRecord_t *older = RP_AtC(p, i + 1);

        if (i == RP_PUSH_DWELL) {
            return RP_PUSH_DWELL;
        }
        if (!older || fabsf(r->obs.velocity[0] - older->obs.velocity[0]) > RP_PUSH_EVEN
            || fabsf(r->obs.velocity[1] - older->obs.velocity[1]) > RP_PUSH_EVEN) {
            break;
        }
    }
    return r->dwell;
}

// one who slides along a wall: the way is the same for some snapshots and the speed nearly,
// though the keys that would explain it change with every one
static int RP_Slides(const rpPlayer_t *p)
{
    const rpRecord_t *r = RP_AtC(p, 0);

    if (r->dwell >= RP_PUSH_DWELL) {
        return 0;
    }
    for (int i = 0; i < RP_PUSH_DWELL; i++) {
        const rpRecord_t *a = RP_AtC(p, i), *b = RP_AtC(p, i + 1);

        if (!b || b->air) {
            return 0;
        }
        const float *v = a->obs.velocity, *w = b->obs.velocity;
        const float  speed = hypotf(v[0], v[1]), was = hypotf(w[0], w[1]);

        if (speed < 60 || was < 60 || fabsf(speed - was) > RP_SLIDE_EVEN || fabsf(v[0] * w[1] - v[1] * w[0]) > 0.02f * speed * was) {
            return 0;
        }
    }
    return 1;
}

// how much of what a player's last command is late (or early) by is made up for (ms)
//
// Added: less of it the longer it has been so. On the recorded matches a command that is
// late for once is made up for in 85 to 92 of 100 parts 150 and 250 ms on; when the three
// before it were as late, in 0 to 30: their connection has become slower, and what is late
// stays late
static double RP_Push(const rpPlayer_t *p, double late)
{
    static const double part[4] = {1, 0.75, 0.35, 0.1};
    const double        whole   = RP_EvenFor(p) >= RP_PUSH_DWELL ? RP_Within(late, RP_PUSH_FULL) : 0;

    return part[p->lateFor] * (whole + 0.5 * (late - whole));
}

// Added: how much earlier a run is taken to end (ms), by the lead (the ping and some 90 ms). Some
// stop before the shot, and nobody can know until the snapshot with the stop is here: until then
// they are drawn past it, by as much more as they are less far behind on the run. From some
// 120 ms of ping on the network says how much of that is worth it, from what it sees of them.
// The same all through a snapshot: a part of the way instead drew them slower within each and
// made them jump with the next
double RP_Hold(rpPlayer_t *p, double lead)
{
    const rpRecord_t *r  = RP_AtC(p, 0);
    const float      *at = rpKnots + RP_KNOTS - 1 - RP_HOLDS; // (none at the first of these)
    const double      t  = fmin(lead, at[2]);

    if (!p->pathValid || !r || p->silent >= RP_STALL_FRAMES
        || (r->key == RP_KEY_NONE && r->obs.velocity[0] == 0 && r->obs.velocity[1] == 0) || t <= at[0]) {
        return 0; // (nobody stops in the air, when stalled, or while standing still)
    }
    RP_AddFacts(p);
    return fmax(0, t < at[1] ? p->holds[0] * (t - at[0]) / (at[1] - at[0])
                             : p->holds[0] + (p->holds[1] - p->holds[0]) * (t - at[1]) / (at[2] - at[1]));
}

int RP_Predict(rpPlayer_t *p, double targetTime, int maxPushMsec, float out[2], float *horizonMsec)
{
    const rpRecord_t *r = RP_AtC(p, 0);
    double            lead, push, h, step;
    int               i;

    out[0] = out[1] = 0;
    if (horizonMsec) {
        *horizonMsec = 0;
    }
    if (!r || !r->obs.trTime) {
        return 0;
    }
    // their packets aren't reaching the server, which holds them where they are:
    // draw them there (out 0, horizon 0). A stall this long usually outlasts the
    // lead, and running them on misses both where they are and where the late
    // burst of their commands then puts them.
    if (p->silent >= RP_STALL_FRAMES) {
        return 1;
    }
    lead = targetTime - r->obs.serverTime;
    // the backlog push: their last command is older than usual, so some of what
    // is late probably lands by the target time. It adds at most maxPushMsec:
    // the ping compensation cg_remotePredictionMaxLead leaves unused, 0 with
    // cg_remotePredictionPush off, < 0 no limit. The lead itself is never cut.
    //
    // Changed: all of what is late (or early) up to RP_PUSH_FULL, half of what
    // is past it; it was half of all of it. Every player's last command is
    // some ms older or newer than usual in every snapshot, by where the server's
    // frame falls between their packets. On the target frame it is as old as
    // usual again, on average, so a player who runs evenly is where their
    // commands put them at the target less their usual offset. Half the push
    // left half of that age in the drawn place, another one with each snapshot:
    // a teammate running beside the view shook by 1 to 3 units, 20 times a
    // second. What is past RP_PUSH_FULL is a connection that stalls, of which
    // half lands in time (measured on public servers).
    //
    // Changed again: whole only for a player who has run on the same for a while.
    // One who has just started or changed them was drawn further off by the whole
    // push than by half of it (0.1 to 0.2 units after a start, on recorded
    // matches), and what it takes from the shaking shows on an even run alone.
    push = RP_Push(p, p->late);
    if (maxPushMsec >= 0 && push > maxPushMsec) {
        push = maxPushMsec;
    }
    h = lead + push - p->hold;
    if (!(h > 0)) {
        h = 0; // a target before the newest record: nothing to run, and never read before the paths
    } else if (h > RP_MAX_HORIZON) {
        h = RP_MAX_HORIZON;
    }
    if (horizonMsec) {
        *horizonMsec = (float)h;
    }

    if (p->pathValid && r->key == RP_KEY_NONE && r->obs.velocity[0] == 0 && r->obs.velocity[1] == 0) {
        return 1; // they stand, and every move they may make here leaves them there
    }
    if (r->air) {
        float at[3];

        RP_PredictAir(p, (float)h, at);
        out[0] = at[0];
        out[1] = at[1];
        return 1;
    }
    if (!p->pathValid || p->count < 2) {
        out[0] = (float)(r->obs.velocity[0] * (h / 1000.0));
        out[1] = (float)(r->obs.velocity[1] * (h / 1000.0));
        return 1;
    }
    step = fmin(h / RP_PATH_STEP, RP_PATH_STEPS);
    i    = step < RP_PATH_STEPS ? (int)step : RP_PATH_STEPS - 1;
    RP_Reach(p, i, i + 1);
    step -= i;
    out[0] = (float)(p->path[i][0] + (p->path[i + 1][0] - p->path[i][0]) * step);
    out[1] = (float)(p->path[i][1] + (p->path[i + 1][1] - p->path[i][1]) * step);
    if (h > RP_PATH_STEP * RP_PATH_STEPS && RP_Slides(p)) {
        // on past the end of the path
        out[0] += (float)(r->obs.velocity[0] * (h - RP_PATH_STEP * RP_PATH_STEPS) / 1000.0);
        out[1] += (float)(r->obs.velocity[1] * (h - RP_PATH_STEP * RP_PATH_STEPS) / 1000.0);
    }
    return 1;
}

// Added: the same displacement at a step of the path, step * RP_PATH_STEP after the
// newest record. Between two of them RP_Predict goes straight
void RP_PredictStep(rpPlayer_t *p, int step, float out[2])
{
    const rpRecord_t *r = RP_Newest(p);
    const float       h = (float)(step * RP_PATH_STEP);

    out[0] = out[1] = 0;
    if (!r || !r->obs.trTime || p->silent >= RP_STALL_FRAMES || step < 0 || step > RP_PATH_STEPS
        || (p->pathValid && r->key == RP_KEY_NONE && r->obs.velocity[0] == 0 && r->obs.velocity[1] == 0)) {
        return;
    }
    if (r->air) {
        float at[3];

        RP_PredictAir(p, h, at);
        out[0] = at[0];
        out[1] = at[1];
    } else if (!p->pathValid || p->count < 2) {
        out[0] = r->obs.velocity[0] * (h / 1000);
        out[1] = r->obs.velocity[1] * (h / 1000);
    } else {
        // (the steps between too: they are asked for next)
        RP_Reach(p, p->lastStep >= 0 && step > p->lastStep ? p->lastStep + 1 : step, step);
        out[0] = p->path[step][0];
        out[1] = p->path[step][1];
    }
}

/*
 * Added: on a ladder the server moves a player by their animation alone, a step
 * each of its frames, whatever commands come. So it is the same every time: on
 * 123 climbs of the recorded matches every step of an animation was the same to a
 * tenth of a unit. How far each has moved them at every 50 ms of it. After a rung
 * up comes the next one, after getting on they climb, after getting off they stand.
 * A rung down is the last: who grabs a ladder slips down by one and hangs there,
 * three times as often as somebody climbs down. (Getting on at the top and off at
 * the bottom are from one climb each, and from the animations' own files.)
 */
void RP_PredictLadder(int doing, float time, float msec, int frameMsec, float *up, float *forward)
{
    static const struct {
        float length;
        int   next, count;
        float up[18], forward[18];
    } moves[] = {
        {},
        {},
        {1 / 6.0f, RPC_UP, 4, {0, 0.1f, 9.0f, 16.0f}, {}},
        {1 / 6.0f, RPC_HOLD, 5, {0, 0, 0, -5.6f, -16.0f}, {}},
        {0.4f, RPC_UP, 9, {0, 0, 0, 0, 0, 0, 3.8f, 20.8f, 31.7f}, {0, 0, 1.5f, 2.9f, 4.4f, 5.8f, 7.9f, 11.7f, 13.9f}},
        {5 / 6.0f, RPC_HOLD, 18,
         {0, 0.1f, 5.7f, 15.9f, 15.9f, 17.6f, 30.2f, 31.8f, 31.8f, 45.2f, 47.7f, 77.1f, 98.1f, 90.0f, 90.0f, 90.0f, 90.0f, 90.0f},
         {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, -1.1f, 4.8f, 21.3f, 30.5f, 37.4f, 42.0f, 43.6f}},
        {5 / 6.0f, RPC_DOWN, 18,
         {0, 0, 0, 0, 0, 0, 0, 8.0f, -21.4f, -31.7f, -39.6f, -47.5f, -47.5f, -53.1f, -63.4f, -63.4f, -65.0f, -77.6f},
         {0, 0, -0.6f, -3.6f, -8.9f, -16.7f, -26.8f, -42.1f, -45.0f, -44.4f, -44.4f, -44.4f, -44.4f, -44.4f, -44.4f, -44.4f, -44.4f, -44.4f}},
        {0.4f, RPC_HOLD, 9,
         {0, 0, 0, -10.9f, -28.0f, -31.8f, -31.8f, -31.8f, -31.8f},
         {0, 0, 0, -2.1f, -5.9f, -8.0f, -9.4f, -10.9f, -12.3f}},
    };
    const float frame = (frameMsec > 0 ? frameMsec : 50) * 0.001f;
    float       left  = msec * 0.001f;

    *up = *forward = 0;
    if (time < 0) {
        time = 0;
    }
    for (int i = 0; i < 16 && doing > RPC_HOLD && doing <= RPC_GETOFF_DOWN && left > 0; i++) {
        // it ends with the server frame that comes to its end
        const float ends = ceilf(moves[doing].length / frame - 0.01f) * frame;
        const float from = time >= moves[doing].length - 0.001f ? ends : time;
        const float to   = fminf(from + left, ends);

        for (int k = 0; k < 2; k++) {
            const float  at   = (k ? to : from) * 20.0f;
            const int    n    = moves[doing].count - 1;
            const int    a    = at < n ? (int)at : n;
            const float  u    = at < n ? at - a : 0;
            const float *rise = moves[doing].up, *go = moves[doing].forward;

            *up += (k ? 1 : -1) * (rise[a] + (u > 0 ? u * (rise[a + 1] - rise[a]) : 0));
            *forward += (k ? 1 : -1) * (go[a] + (u > 0 ? u * (go[a + 1] - go[a]) : 0));
        }
        left -= to - from;
        doing = moves[doing].next;
        time  = 0;
    }
}

/*
==================
Pose
==================
*/

float RP_PredictYaw(rpPlayer_t *p, float horizonMsec, float *speed)
{
    int               at;
    const rpRecord_t *r     = RP_AtC(p, 0), *q = RP_MovedBefore(p, 0, &at);
    const float       ahead = fmaxf(0, horizonMsec);
    float             turn  = 0, left;

    *speed = 0;
    if (!r) {
        return 0;
    }
    if (q && r->obs.trTime > q->obs.trTime && r->obs.trTime - q->obs.trTime <= RP_MAX_INTERVAL) {
        turn = (float)(RP_Wrap180((double)r->obs.yaw - (double)q->obs.yaw) / (r->obs.trTime - q->obs.trTime));
    }
    left   = expf(-ahead / RP_FACE_TAU);
    *speed = turn * left;
    turn *= RP_FACE_TAU * (1 - left);
    // Added: what the turns before it, whom they face and what they do say of it. (Not of one
    // who stands and looks nowhere else: a turn that hasn't begun can't be seen)
    if (p->pathValid && (p->turn[0] != 0 || p->turn[1] != 0 || r->obs.velocity[0] != 0 || r->obs.velocity[1] != 0)) {
        const float *from, *to;
        const float  t    = fminf(ahead, RP_SHARES_FAR);
        const int    k    = RP_Between(p, t, &from, &to);
        const float  each = (to[RPM_COUNT + 2] - from[RPM_COUNT + 2]) / (rpKnots[k + 1] - rpKnots[k]);
        const float  is   = from[RPM_COUNT + 2] + each * (t - rpKnots[k]);

        turn += RP_TURN_ON * t * is;
        if (t == ahead) {
            *speed += RP_TURN_ON * (is + t * each);
        }
    }
    return r->obs.yaw + turn;
}

#define RP_LEAN_EPS  0.05f  // degrees: a smaller change between snapshots is no change
#define RP_BLEND_EPS 0.004f // one step of the 8-bit weight a snapshot carries

float RP_PredictLean(
    float prev, float cur, float horizonMsec, float leanMax, float leanAdd, float leanSpeed, float leanRecoverSpeed
)
{
    float lean = cur;
    float left = fminf(horizonMsec, (float)RP_MAX_HORIZON);
    int   out; // leaning further out (the key is held) rather than recovering

    if (!(horizonMsec > 0) || leanMax <= 0 || fabsf(cur - prev) <= RP_LEAN_EPS) {
        return cur;
    }
    // Changed: a lean that came back to 0 (as sent: under about 0.1 degree)
    // has recovered (bg_pmove's recovery stops there), not crossed over.
    // (cur > 0) != (prev > 0) counted 0 as the left: a lean from the right
    // back to upright was run on out to the left (15 to 24 degrees over a 50
    // to 90 ms horizon at AA's settings, more with more ping)
    out = fabsf(cur) > fabsf(prev) || (cur != 0 && (cur > 0) != (prev > 0));
    while (left > 0) {
        const float frametime = (left < RP_PATH_STEP ? left : (float)RP_PATH_STEP) * 0.001f;

        left -= RP_PATH_STEP;
        if (out) {
            lean = cur < prev ? PM_LeanLeft(lean, frametime, leanMax, leanAdd, leanSpeed)
                              : PM_LeanRight(lean, frametime, leanMax, leanAdd, leanSpeed);
        } else {
            // bg_pmove's recovery (Pmove, the lean keys up)
            const float angle = lean * frametime * leanRecoverSpeed;
            float       step;

            if (lean <= 0.0f) {
                step = frametime * -leanSpeed;
                if (step >= angle) {
                    step = angle;
                }
                lean -= step;
                if (lean > 0) {
                    lean = 0;
                }
            } else {
                step = frametime * leanSpeed;
                if (step <= angle) {
                    step = angle;
                }
                lean -= step;
                if (lean < 0) {
                    lean = 0;
                }
            }
            if (lean == 0) {
                break;
            }
        }
    }
    return lean;
}

void RP_PredictBlend(const rpSlot_t prev[2], const rpSlot_t cur[2], int frameMsec, float aheadMsec, float out[2])
{
    const float rise[2] = {cur[0].weight - prev[0].weight, cur[1].weight - prev[1].weight};
    int         in      = -1;

    out[0] = cur[0].weight;
    out[1] = cur[1].weight;
    if (!(aheadMsec > 0) || frameMsec <= 0) {
        return;
    }
    if (rise[0] > RP_BLEND_EPS && rise[0] >= rise[1]) {
        in = 0;
    } else if (rise[1] > RP_BLEND_EPS) {
        in = 1;
    }
    if (in >= 0) {
        // one coming in: the other goes out by as much (Player::AdjustAnimBlends)
        float w = cur[in].weight + rise[in] * aheadMsec / frameMsec;
        float old;

        if (w > 1) {
            w = 1;
        }
        old = cur[in ^ 1].weight - (w - cur[in].weight);
        if (old < 0.01f) {
            // the blend is over: the server stops the old one
            old = 0;
            if (cur[in ^ 1].weight > 0) {
                w = 1;
            }
        }
        out[in]     = w;
        out[in ^ 1] = old;
        return;
    }
    // none coming in: one going out with nothing in its place (the torso's animation stopped)
    for (int i = 0; i < 2; i++) {
        if (rise[i] < -RP_BLEND_EPS && prev[i].index == cur[i].index) {
            float w = cur[i].weight + rise[i] * aheadMsec / frameMsec;

            out[i] = w < 0.01f ? 0 : w;
        }
    }
}

float RP_PredictAnimTime(
    const rpSlot_t *prev, const rpSlot_t *cur, int frameMsec, float aheadMsec, float length, int loop
)
{
    float rate = 1.0f; // the server's clock
    float t;

    if (!(aheadMsec > 0)) {
        return cur->time;
    }
    if (prev && frameMsec > 0 && prev->index == cur->index && prev->weight > 0 && cur->time >= prev->time) {
        // as fast as it ran over the last frame: a paused one stays, a synced one keeps its own pace
        rate = (cur->time - prev->time) * 1000.0f / frameMsec;
        // Added: times come in hundredths of a second, so a step may be off by one
        // of them: an even animation, not one that runs a fifth faster for a frame
        if (fabsf(cur->time - prev->time - frameMsec * 0.001f) < 0.0105f) {
            rate = 1.0f;
        } else if (rate > 2.0f) {
            rate = 2.0f;
        }
    }
    t = cur->time + rate * aheadMsec * 0.001f;
    if (length > 0 && t >= length) {
        t = loop ? fmodf(t, length) : length;
    }
    return t;
}

int RP_NewestLegs(
    const int index[2], const float weight[2], const int *lastIndex, const float *lastWeight, int lastSlot
)
{
    int slot = lastSlot;

    if (!lastIndex) {
        return weight[0] >= weight[1] ? 0 : 1;
    }
    {
        const int c0 = index[0] != lastIndex[0] && weight[0] > 0;
        const int c1 = index[1] != lastIndex[1] && weight[1] > 0;

        if (c0 != c1) {
            slot = c0 ? 0 : 1;
        } else if (weight[0] > lastWeight[0] + 1e-3f) {
            slot = 0;
        } else if (weight[1] > lastWeight[1] + 1e-3f) {
            slot = 1;
        } else if (weight[slot] < 0.5f) {
            slot ^= 1;
        }
    }
    return slot;
}

int RP_LegsTurning(const rpAnim_t *a, float weightA, const rpAnim_t *b, float weightB)
{
    return weightA > RP_BLEND_EPS && weightB > RP_BLEND_EPS && a->cls == RPL_MOVE && b->cls == RPL_MOVE
        && a->dir != b->dir;
}

int RP_LegsAlone(const rpAnim_t *a, float weightA, const rpAnim_t *b, float weightB)
{
    if (weightA > RP_BLEND_EPS) {
        return !(weightB > RP_BLEND_EPS) && a->cls == RPL_MOVE;
    }
    return weightB > RP_BLEND_EPS && b->cls == RPL_MOVE;
}

void RP_RhythmObserve(rpRhythm_t *r, int serverTime, const rpAnim_t *newest)
{
    if (newest->cls != RPL_MOVE) {
        // standing, in the air: the rhythm is over
        r->dir  = RPD_NONE;
        r->hold = 0;
        return;
    }
    if (newest->dir == r->dir) {
        return;
    }
    r->hold  = r->dir != RPD_NONE ? serverTime - r->since : 0;
    r->dir   = newest->dir;
    r->since = serverTime;
}

int RP_RhythmDue(const rpRhythm_t *r, float heldMsec, float aheadMsec, int frameMsec)
{
    return r->dir != RPD_NONE && r->hold > 0 && heldMsec > (float)r->hold
        && heldMsec <= (float)r->hold + aheadMsec + (float)frameMsec;
}

float RP_AnimTimeGap(float shown, float now, float length, int loop)
{
    float gap = shown - now;

    if (loop && length > 0) {
        gap = fmodf(gap, length);
        if (gap > 0.5f * length) {
            gap -= length;
        } else if (gap < -0.5f * length) {
            gap += length;
        }
    }
    return gap;
}

int RP_SlotReplaced(int shownAnim, float shownWeight, int anim)
{
    return shownAnim >= 0 && shownAnim != anim && shownWeight > 0.01f;
}

/*
==================
Server learning
==================
*/

void RP_LearnReset(rpLearn_t *l)
{
    memset(l, 0, sizeof(*l));
}

void RP_LearnObserve(
    rpLearn_t *l, rpServer_t *srv, int weaponModel, const rpAnim_t *legs, const float velocity[3], float yaw
)
{
    float run;

    if (weaponModel < 0 || weaponModel >= RP_WEAPONS) {
        return;
    }
    // Keep a straight-ahead reference independent of strafe scaling.
    run = legs->run ? RP_EvenRunSpeed(velocity, yaw, legs, 0, srv->oldCmdScale, 1) : 0;
    if (run > 0) {
        RP_AddSpeed(l->weapon[weaponModel].forward, (int)(run + 0.5f));
        return;
    }
    run = (float)RP_LearnRunSpeed(l, weaponModel);
    if (legs->cls == RPL_MOVE && legs->run && !legs->crouch && (legs->dir == RPD_LEFT || legs->dir == RPD_RIGHT) && run > 0) {
        const float ratio = sqrtf(velocity[0] * velocity[0] + velocity[1] * velocity[1]) / run;
        // stock strafes at 0.716 of run speed, upstream OpenMoHAA at 0.843
        if (fabsf(ratio - 0.716f) < 0.02f) {
            l->strafeStock += 1;
        } else if (fabsf(ratio - 0.843f) < 0.02f) {
            l->strafeOld += 1;
        }
        srv->oldCmdScale = l->strafeOld > l->strafeStock + 3;
    }
}

int RP_LearnRunSpeed(const rpLearn_t *l, int weaponModel)
{
    return weaponModel >= 0 && weaponModel < RP_WEAPONS ? RP_SpeedMedian(l->weapon[weaponModel].forward) : 0;
}

/*
==================
Shooter lead
==================
*/

void RP_LeadReset(rpLead_t *l)
{
    memset(l, 0, sizeof(*l));
}

void RP_LeadPush(rpLead_t *l, int serverTime, int commandTime, int nextCmdTime)
{
    float hi, lo;

    if (commandTime <= 0) {
        return;
    }
    // the command at commandTime arrived by serverTime; the next one didn't
    hi = (float)(serverTime - commandTime);
    lo = nextCmdTime > commandTime ? (float)(serverTime - nextCmdTime) : hi - 10.0f;
    if (lo < 0) {
        lo = 0;
    }
    l->samples[l->head] = 0.5f * (lo + hi);
    l->head             = (l->head + 1) % 64;
    if (l->count < 64) {
        l->count++;
    }
}

static float RP_Median(const float *samples, int n)
{
    float v[64];

    memcpy(v, samples, sizeof(float) * n);
    for (int i = 1; i < n; i++) {
        float x = v[i];
        int   j = i - 1;
        while (j >= 0 && v[j] > x) {
            v[j + 1] = v[j];
            j--;
        }
        v[j + 1] = x;
    }
    return v[n / 2];
}

float RP_LeadMean(const rpLead_t *l, int frameMsec)
{
    int   n = l->count;

    if (n < 4) {
        return -1;
    }
    // a command fires on the frame after it arrives: on average half a frame later
    return RP_Median(l->samples, n) + 0.5f * frameMsec;
}

/*
==================
Shooter lead from our own commands
==================
*/

void RP_ClickReset(rpClickLead_t *l)
{
    memset(l, 0, sizeof(*l));
    l->lastCmd = -1;
}

int RP_ClickPush(rpClickLead_t *l, const rpClick_t *c)
{
    int next;

    if (c->msec <= 0 || c->stamp <= 0) {
        return 0;
    }
    // time went back (a map change or restart): what waits is from before it
    if (l->head != l->tail && c->picture < l->clicks[(l->head + RP_CLICKS - 1) % RP_CLICKS].picture) {
        RP_ClickReset(l);
    }
    next = (l->head + 1) % RP_CLICKS;
    if (next == l->tail) {
        l->tail = (l->tail + 1) % RP_CLICKS;
    }
    l->clicks[l->head] = *c;
    l->head            = next;
    return 1;
}

// the picture's clicks from the frame before to the one at until go with the command of stamp
static void RP_ClickSpan(rpClickLead_t *l, double until, int stamp, float early)
{
    const rpClick_t c = {l->lastPicture, stamp, early, (float)(until - l->from)};

    // not from before the first picture, nor across a hitch
    if (l->lastPicture > 0 && until - l->lastPicture <= 100 && RP_ClickPush(l, &c)) {
        l->from = until;
    }
}

void RP_ClickCmd(rpClickLead_t *l, int stamp, double made)
{
    RP_ClickSpan(l, made, stamp, 0);
    l->lastStamp = stamp;
}

void RP_ClickFrame(rpClickLead_t *l, int time, float fraction, int interval, int subGrid)
{
    // (in double: an int and a float add as a float, which past 2^24 ms of the
    // server's clock, 4.7 hours up, holds no millisecond)
    const double now   = (double)time + fraction;
    const int    stamp = l->lastStamp + interval;

    if (interval > 0 && l->lastStamp > 0) {
        // the sub-grid's command comes at the half step, made by the first frame there: this one when it is past it
        const float early = subGrid && l->from - l->lastStamp < interval / 2 ? interval - interval / 2 : 0;

        RP_ClickSpan(l, now, stamp, early < stamp - now ? early : (float)(stamp - now));
    }
    l->lastPicture = now;
    l->from        = now;
}

// Recompute only when an acknowledgement changes the sample set.
static float RP_FilterClickLead(const float *delays, const float *weights, int n)
{
    float median = RP_Median(delays, n);
    float sum = 0, weight = 0;

    // commands that were held up (a hitch, lost packets) are not what the next ones are
    for (int i = 0; i < n; i++) {
        if (fabsf(delays[i] - median) <= 60) {
            const float share = weights ? weights[i] : 1;

            sum += delays[i] * share;
            weight += share;
        }
    }
    return weight > 0 ? sum / weight : -1;
}

void RP_ClickAck(rpClickLead_t *l, int serverTime, int commandTime)
{
    float sum = 0, weight = 0, aim = 0;
    // a snapshot between the one before and this one was lost or not sent: each
    // of these commands was run in this one's server frame or in one before it,
    // and which is not known. This one's time would be too long for some
    const int gap = l->frameMsec > 0 && l->lastAck > 0 && serverTime - l->lastAck > l->frameMsec;

    l->lastAck = serverTime;
    while (l->tail != l->head) {
        const rpClick_t *c    = &l->clicks[l->tail];
        const float      lead = (float)(serverTime - c->picture - c->early); // (in double: RP_ClickFrame)

        if (c->stamp > commandTime) {
            if (c->stamp > commandTime + 5000) {
                // not from this game's time
                RP_ClickReset(l);
                return;
            }
            break;
        }
        if (!gap && lead > 0 && lead < 1000) {
            sum += lead * c->msec;
            weight += c->msec;
            aim = (float)(serverTime - c->picture);
        }
        l->tail = (l->tail + 1) % RP_CLICKS;
    }
    if (weight > 0) {
        l->mean[l->next]   = sum / weight;
        l->weight[l->next] = weight;
        l->aim[l->next]    = aim;
        l->next            = (l->next + 1) % 64;
        if (l->count < 64) {
            l->count++;
        }
        if (l->count >= 4) {
            l->filtered    = RP_FilterClickLead(l->mean, l->weight, l->count);
            l->filteredAim = RP_FilterClickLead(l->aim, NULL, l->count); // each frame has one
        }
    }
}

float RP_ClickMean(const rpClickLead_t *l)
{
    return l->count < 4 ? -1 : l->filtered;
}

float RP_AimMean(const rpClickLead_t *l)
{
    return l->count < 4 ? -1 : l->filteredAim;
}
