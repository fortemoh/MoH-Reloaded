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
#include <string.h>
#include <ctype.h>

#define RP_SWITCH_COST 1.0 // u/s a key switch must gain to be believed
#define RP_ANIM_COST   3.0 // u/s for keys the legs animation contradicts
#define RP_AIR_SPEED   220.0f // what everyone's keys push with in the air, whatever they carry: airspeed 200 by
                              // sv_dmspeedmult 1.1 (on recorded matches: half of all pushes are 220, to 5 units)
#define RP_LANDED_RUN  0.8f  // who lands runs on at no less of their speed than that: some stop or jump again, and it is
                             // the nearest for all of them on recorded matches (0.6 to 1 tried)
#define RP_JUMP_CROUCH 0.6f  // the jump's states crouch the player until they leave the ground (sv_crouchspeedmult)
#define RP_AIR_DOUBT   6.0 // u/s left unexplained from which the keys held in the air aren't believed
#define RP_SPEED_DOUBT 2.0 // u/s left unexplained from which another run speed is tried
#define RP_YAW_TAU     150.0 // ms: how fast an extrapolated turn dies out
#define RP_FACE_TAU    100.0 // ms: and for the way they are drawn facing (the nearest on recorded matches)
#define RP_TURN_TAU    500.0 // ms: and for RPM_TURN,
#define RP_SWEEP_TAU   300.0 // RPM_SWEEP
#define RP_EVEN_TURN   0.08f  // degrees a ms: a turn faster than that (slower ones of people are the same by chance now and then),
#define RP_EVEN_OFF    0.0025f // and by no more than that differently from the one before is the same
#define RP_SHARES_FAR  290.0 // ms ahead: the shares stay as they are from here on
#define RP_SPARE       9.6   // ms: a run ends that much earlier with a lead of 330 ms (none up to 230),
#define RP_SPARE_EARLY 3.5   // and that much more yet who has just set off (none after 10 snapshots)
#define RP_SPARE_FAR   0.68  // and this share of a lead past 327.5 ms (up to 20 ms), where paths of 320 ms ended
#define RP_SLIDE_EVEN  12.0f // u/s a snapshot: who slides along a wall gains or loses no more
#define RP_STEADY_TURN 0.02f // degrees a ms: who turns faster than that,
#define RP_STEADY      0.25f // and by no more than this part of it differently from the snapshot before, turns steadily
#define RP_VEER        0.35  // degrees a ms: who turns off (RPM_LEFT, RPM_RIGHT) sets off so,
#define RP_VEER_TAU    300.0 // and it dies out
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

static float RP_Normalize2(float *x, float *y)
{
    float length = *x * *x + *y * *y;
    if (length > 1.1920929e-07f) {
        length = (float)sqrt((double)length);
        float il = 1.0f / length;
        *x *= il;
        *y *= il;
    }
    return length;
}

static void RP_PmoveFacing(
    float st[4], int msec, int forwardmove, int rightmove, const float facing[4], int speed, int water, int oldCmdScale
);

// Added: in water players walk on the ground (there is no swimming), wishing for
// no more than this share of their speed (PM_WalkMove): strafing is slower than
// that anyway in water to the feet
static float RP_WaterCap(int water)
{
    return water == 1 ? 0.8f : 0.5f;
}

// the way a view faces on the ground and the one to its left, as bg_pmove's
// flat renormalized axes (each normalized on its own, as there: turning the one
// for the other rounds differently). A snapshot's trials and moves take the same
// few of them hundreds of times
static void RP_Facing(float yaw, float facing[4])
{
    const float angle = (float)(yaw * (3.14159265358979323846 * 2 / 360));

    facing[1] = (float)sin((double)angle);
    facing[0] = (float)cos((double)angle);
    facing[2] = -facing[1];
    facing[3] = facing[0];
    RP_Normalize2(&facing[0], &facing[1]);
    RP_Normalize2(&facing[2], &facing[3]);
}

void RP_PmoveStep(
    float st[4], int msec, int forwardmove, int rightmove, float yaw, int speed, int water, int oldCmdScale
)
{
    float facing[4];

    RP_Facing(yaw, facing);
    RP_PmoveFacing(st, msec, forwardmove, rightmove, facing, speed, water, oldCmdScale);
}

static void RP_PmoveFacing(
    float st[4], int msec, int forwardmove, int rightmove, const float facing[4], int speed, int water, int oldCmdScale
)
{
    float frametime, fx, fy, lx, ly, vx, vy;
    float fmove, smove, scale, wx, wy, wishspeed;
    int   mx;

    if (msec < 1) {
        msec = 1;
    } else if (msec > 200) {
        msec = 200;
    }
    frametime = (float)(msec * 0.001);
    fx        = facing[0];
    fy        = facing[1];
    lx        = facing[2];
    ly        = facing[3];
    vx        = st[2];
    vy        = st[3];

    // PM_Friction
    {
        float spd = (float)sqrt((double)(vx * vx + vy * vy));
        if (spd < 1) {
            vx = 0;
            vy = 0;
        } else {
            float control  = spd < 50.0f ? 50.0f : spd;
            float drop     = 0.0f + control * 6.0f * frametime;
            if (water) {
                drop += spd * 2.0f * water * frametime;
            }
            float newspeed = spd - drop;
            if (newspeed < 0) {
                newspeed = 0;
            }
            newspeed /= spd;
            vx = vx * newspeed;
            vy = vy * newspeed;
        }
    }

    // PM_GetMove, PM_CmdScale
    fmove = (float)forwardmove;
    if (fmove < 0) {
        fmove *= 0.80f;
    }
    smove = (float)rightmove * 0.85f;
    mx    = (int)fabsf(fmove);
    if (fabsf(smove) > mx) {
        mx = (int)fabsf(smove);
    }
    if (!mx) {
        scale = 0;
    } else {
        float total;
        if (oldCmdScale) {
            total = (float)sqrt((double)(fmove * fmove + smove * smove + 0.0f));
        } else {
            total = (float)sqrt((double)(float)(forwardmove * forwardmove + rightmove * rightmove));
        }
        scale = (float)((double)((float)speed * (float)mx) / (127.0 * (double)total));
    }

    // PM_WalkMove: renormalized flat axes, wish direction and speed
    wx        = fx * fmove - lx * smove;
    wy        = fy * fmove - ly * smove;
    wishspeed = RP_Normalize2(&wx, &wy);
    wishspeed *= scale;
    if (water && wishspeed > speed * RP_WaterCap(water)) {
        wishspeed = speed * RP_WaterCap(water);
    }

    // PM_Accelerate
    {
        float px = wx * wishspeed - vx;
        float py = wy * wishspeed - vy;
        float plen = RP_Normalize2(&px, &py);
        float can  = 8.0f * frametime * wishspeed;
        if (can > plen) {
            can = plen;
        }
        vx = vx + can * px;
        vy = vy + can * py;
    }

    // PM_ClipVelocity on a floor stops a crawl; PM_SlideMove moves flat
    if ((double)(vx * vx + vy * vy) < 0.005) {
        vx = 0;
        vy = 0;
    }
    if (vx != 0 || vy != 0) {
        st[0] = st[0] + vx * frametime;
        st[1] = st[1] + vy * frametime;
    }
    st[2] = vx;
    st[3] = vy;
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

static const rpRecord_t *RP_AtC(const rpPlayer_t *p, int back)
{
    if (back >= p->count) {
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
        float vx, vy, facing[4];
        int msec;
    } step[(RP_MAX_INTERVAL + RP_PATH_STEP - 1) / RP_PATH_STEP];
    float held[4] = {0, 0, prev->obs.velocity[0], prev->obs.velocity[1]};
    for (int i = 0; i < n; i++) {
        const int end = i + 1 == n ? total : (i + 1) * RP_PATH_STEP;
        step[i].msec = end - i * RP_PATH_STEP;
        RP_Facing(RP_ShortYaw(prev->obs.yaw + dyaw * end / total), step[i].facing);
        step[i].vx = held[2];
        step[i].vy = held[3];
        if (prev->key >= 0 && i + 1 < full) {
            RP_PmoveFacing(held, RP_PATH_STEP, rpKeys[prev->key][0], rpKeys[prev->key][1], step[i].facing,
                         cur->W, cur->obs.water, srv->oldCmdScale);
        }
    }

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
            float st[4] = {0, 0, step[s].vx, step[s].vy};
            for (int i = s; i < n; ++i) {
                RP_PmoveFacing(st, step[i].msec, rpKeys[k][0], rpKeys[k][1], step[i].facing, cur->W, cur->obs.water, srv->oldCmdScale);
            }
            const double e = hypot((double)(st[2] - cur->obs.velocity[0]), (double)(st[3] - cur->obs.velocity[1]))
                           + cost + pen;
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
                float st[4] = {0, 0, v[0], v[1]}, facing[4];

                RP_Facing(yaw, facing);
                RP_PmoveFacing(st, msec, rpKeys[k][0], rpKeys[k][1], facing, cur->W, cur->obs.water, srv->oldCmdScale);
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

static void RP_Infer(rpPlayer_t *p, const rpServer_t *srv)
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
    // Added: no keys explain the move at that speed: they may have changed weapons
    // since it was seen. The speed they had before, and their weapon's
    if (cur->trans && cur->res >= RP_SPEED_DOUBT) {
        const int tries[2] = {(int)(p->ownSpeedBefore + 0.5f), cur->obs.runSpeed};

        for (int speed : tries) {
            const rpRecord_t was = *cur;
            const int        W   = speed > 0 ? RP_WishSpeed(&cur->obs, speed) : 0;

            if (!W || W == was.W) {
                continue;
            }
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
        for (int i = 0; i < RP_HISTORY; i++) {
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
        const float run    = p->ownSpeed > 0 ? p->ownSpeed : (float)r->obs.runSpeed;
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
    const float       run   = (p->ownSpeed > 0 ? p->ownSpeed : (float)r->obs.runSpeed) * (r->obs.legs.crouch ? 0.6f : 1.0f);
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

// Added: gets the moves from the newest record ready to run (RP_Reach), and what
// their shares are told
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
            p->holdBefore = p->changeTime ? (float)(at - p->changeTime) : (float)(q->dwell * frameMsec);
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

    // (the fit was made with exactly these: x[1] and x[2], the horizon, come with RP_Reach)
    memset(x, 0, sizeof(p->facts));
    x[0]  = 1;
    x[3]  = (float)fmin(speed / ((r->W > 1 ? r->W : 1) * (r->obs.water ? RP_WaterCap(r->obs.water) * 8 / (6 + 2 * r->obs.water) : 1)), 1.5);
    x[4]  = (float)fmin(r->res / 8.0, 3.0);
    x[5]  = r->dwell == 0;
    x[6]  = r->dwell == 1;
    x[7]  = (float)fmin(r->dwell / 10.0, 2.0);
    x[8]  = (float)fmin(change / dt * 10.0, 4.0);
    x[9]  = (float)fmin(fabs(p->turn[0]) * 10.0, 4.0);
    x[10] = f == 0 && s == 0;
    x[11] = f > 0 && s == 0;
    x[12] = f < 0 && s == 0;
    x[13] = f == 0 && s != 0;
    x[14] = f != 0 && s != 0;
    x[15] = seen ? 2.0f * changes / seen : 0;
    x[16] = (float)fmin(held / 500.0, 2.0);
    x[17] = (float)fmin(p->holdBefore / 500.0, 2.0);
    x[18] = p->holdBefore > 0 && held > p->holdBefore;
    x[19] = !r->obs.legs.run;
    x[20] = r->obs.legs.crouch;
    x[21] = RP_AnimPenalty(r->key, r->obs.legs.dir) > 0;
    x[22] = r->obs.legs.cls == RPL_IDLE;
    x[23] = seen < 4;
    x[24] = (float)fmin(fabs(p->turn[1]) * 10.0, 4.0);
    x[25] = (float)fmin(fabs(p->turn[1] - p->turn[0]) * 10.0, 4.0);
    x[26] = (float)fmax(0.0, fmin(p->late / 30.0, 2.0));
    x[27] = (float)fmax(0.0, fmin(-p->late / 30.0, 2.0));
    // Added: the walls around, and which way they turn and strafe already
    for (int i = 0; i < RP_RAYS; i++) {
        const float wall = r->obs.wall[i];

        x[RP_SIDED + i]           = wall;
        x[RP_SIDED + RP_RAYS + i] = fmaxf(0, 1 - (1 - wall) * RP_RAY_REACH / RP_WALL_NEAR);
    }
    x[46] = (float)fmax(-4.0, fmin(p->turn[0] * 10.0, 4.0));
    x[47] = (float)fmax(-4.0, fmin(p->turn[1] * 10.0, 4.0));
    x[48] = s > 0 ? -1.0f : s < 0 ? 1.0f : 0.0f;
    x[49] = f < 0 ? -x[48] : 0.0f;
    x[50] = RP_SteadyTurn(p);

    // moves that are the same here are run once
    for (int m = 0; m < RPM_COUNT; m++) {
        p->sameAs[m]   = m;
        p->state[m][0] = p->state[m][1] = 0;
        p->state[m][2] = r->obs.velocity[0];
        p->state[m][3] = r->obs.velocity[1];
    }
    if (r->key == RP_KEY_NONE) {
        p->sameAs[RPM_STOP] = p->sameAs[RPM_LEFT] = p->sameAs[RPM_RIGHT] = RPM_KEEP;
    }
    if (p->turn[0] == 0) {
        p->sameAs[RPM_STRAIGHT] = p->sameAs[RPM_TURN] = RPM_KEEP;
        if (p->turn[1] == 0) {
            p->sameAs[RPM_SWEEP] = RPM_KEEP;
        }
    }
    if (!s) {
        p->sameAs[RPM_FLIP] = RPM_KEEP;
    }
    if (!f || !s) {
        p->sameAs[RPM_DROP] = RPM_KEEP;
    }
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
        // teleport, which forgets the player's speed and keys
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
    if (prev) {
        // Added: their own run speed, as their even movement shows it
        if (prev->obs.weapon != obs->weapon) {
            if (p->ownSpeed > 0) {
                p->ownSpeedBefore = p->ownSpeed;
            }
            p->ownSpeed = p->ownWalk = 0;
        }
        // (not over a frame that ran none of their commands: the same speed again)
        // (and in water as deep as then)
        if (obs->trTime != prev->obs.trTime && obs->water == prev->obs.water
            && fabsf(obs->velocity[0] - prev->obs.velocity[0]) < 0.5f
            && fabsf(obs->velocity[1] - prev->obs.velocity[1]) < 0.5f
            && fabs(RP_Wrap180((double)obs->yaw - (double)prev->obs.yaw)) < 0.5) {
            const float along[3] = {obs->velocity[0], obs->velocity[1], obs->level ? 0 : obs->velocity[2]};
            const float run = RP_EvenRunSpeed(along, obs->yaw, &obs->legs, obs->water, srv->oldCmdScale, 0);

            if (run > 0 && !obs->legs.run) {
                p->ownWalk = run;
            } else if (run > 0) {
                if (p->ownSpeed > 0 && fabsf(run - p->ownSpeed) > 2) {
                    p->ownSpeedBefore = p->ownSpeed;
                }
                p->ownSpeed = run;
            }
        }
    }
    const float own = obs->legs.cls == RPL_MOVE && !obs->legs.run && p->ownWalk > 0 ? p->ownWalk : p->ownSpeed;
    cur->W   = RP_WishSpeed(obs, own > 0 ? (int)(own + 0.5f) : obs->runSpeed);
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
    RP_Infer(p, srv);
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

    p->pathValid = 0;
    if (cur->key >= 0 && !cur->air) {
        RP_StartMoves(p, srv->frameMsec);
    }
}

/*
==================
Where they will be

Added: the share of each move, by a small network of one hidden layer, fitted on
recorded matches: 807,000 snapshots of 133 matches on stock 1.11 and OpenMoHAA
servers, for the smallest distance between where a player is drawn and where the
server had them, with little change from one snapshot to the next. On matches it
was not fitted on, at 30 to 250 ms of ping, it draws players nearer to where the
server has them than the blend of three before did, less far behind, and each
snapshot moves them less.
(Changed: it is told of the walls around them too, CG_RP_Walls, and has the two
moves of turning off. Nobody runs on into a wall, and a corner is seen before the
turn: that is as much again nearer as all the rest of the fit was, also on a map
it was not fitted on)
==================
*/

// the facts from RP_SIDED on have a side: this one's of the same scene turned over,
// left for right
static float RP_Turned(const float x[RP_FACTS], int i)
{
    if (i >= RP_SIDED + 2 * RP_RAYS) {
        return -x[i];
    }
    i -= RP_SIDED;
    return x[RP_SIDED + (i < RP_RAYS ? 0 : RP_RAYS) + RP_RAYS - 1 - i % RP_RAYS];
}

// what the network makes of the facts but the time (1 and 2), which is all that
// changes from one step of the path to the next: once a snapshot
static void RP_AddFacts(rpPlayer_t *p)
{
    const float *x = p->facts;

    memset(p->hidden, 0, sizeof(p->hidden));
    memset(p->side, 0, sizeof(p->side));
    // twice, for the scene as it is and turned over, so that both sides are the same
    for (int i = 0; i < RP_SIDED; i++) {
        if (x[i] == 0 || i == 1 || i == 2) {
            continue;
        }
        for (int j = 0; j < RP_FIT_HIDDEN; j++) {
            p->hidden[0][j] += x[i] * rpFitIn[i][j];
        }
        for (int m = 0; m < RPM_COUNT; m++) {
            p->side[0][m] += x[i] * rpFitDirect[i][m];
        }
    }
    memcpy(p->hidden[1], p->hidden[0], sizeof(p->hidden[0]));
    memcpy(p->side[1], p->side[0], sizeof(p->side[0]));
    for (int k = 0; k < 2; k++) {
        for (int i = RP_SIDED; i < RP_FACTS; i++) {
            const float fact = k ? RP_Turned(x, i) : x[i];

            if (fact == 0) {
                continue;
            }
            for (int j = 0; j < RP_FIT_HIDDEN; j++) {
                p->hidden[k][j] += fact * rpFitIn[i][j];
            }
            for (int m = 0; m < RPM_COUNT; m++) {
                p->side[k][m] += fact * rpFitDirect[i][m];
            }
        }
    }
    p->factsAdded = 1;
}

// the shares at t ms after the newest record
static void RP_Shares(rpPlayer_t *p, double t, float share[RPM_COUNT])
{
    // (further ahead than they were fitted for, as at the end of that)
    const float late = (float)(fmin(t, RP_SHARES_FAR) / 100.0), later = late * late;
    float       side[2][RPM_COUNT];
    float       most, sum = 0;

    static_assert(RP_HIDDEN == RP_FIT_HIDDEN, "remote_predict_fit.h has another size");
    if (!p->factsAdded) {
        RP_AddFacts(p);
    }
    for (int k = 0; k < 2; k++) {
        for (int m = 0; m < RPM_COUNT; m++) {
            side[k][m] = p->side[k][m] + late * rpFitDirect[1][m] + later * rpFitDirect[2][m];
        }
        for (int j = 0; j < RP_FIT_HIDDEN; j++) {
            const float in = p->hidden[k][j] + late * rpFitIn[1][j] + later * rpFitIn[2][j];
            const float h  = in / (1.0f + fabsf(in));

            for (int m = 0; m < RPM_COUNT; m++) {
                side[k][m] += h * rpFitOut[j][m];
            }
        }
    }
    for (int m = 0; m < RPM_COUNT; m++) {
        const int other = m == RPM_LEFT ? RPM_RIGHT : m == RPM_RIGHT ? RPM_LEFT : m;

        share[m] = 0.5f * (side[0][m] + side[1][other]);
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

// runs the moves on by one step, to the time t after the newest record
static void RP_StepMoves(rpPlayer_t *p, double t)
{
    static const float taus[6] = {0, (float)RP_YAW_TAU, (float)RP_TURN_TAU, (float)RP_SWEEP_TAU, (float)RP_VEER_TAU, (float)RP_VEER_TAU};
    const rpRecord_t *r = RP_AtC(p, 0);
    const int         f = rpKeys[r->key][0], s = rpKeys[r->key][1];
    float             facing[6][4]; // with no turn, with each of the three, and turning off
    int               known = 0;

    for (int m = 0; m < RPM_COUNT; m++) {
        const int turn = m == RPM_STRAIGHT ? 0 : m == RPM_TURN ? 2 : m == RPM_SWEEP ? 3 : m == RPM_LEFT ? 4 : m == RPM_RIGHT ? 5 : 1;
        const int key  = m == RPM_STOP ? RP_KEY_NONE : m == RPM_FLIP ? RP_KeyIndex(f, -s) : m == RPM_DROP ? RP_KeyIndex(f, 0) : r->key;

        if (p->sameAs[m] != m || m == RPM_COAST) {
            continue;
        }
        if (!(known & (1 << turn))) {
            const double omega = turn == 4 ? RP_VEER : turn == 5 ? -RP_VEER : p->turn[turn == 3], tau = taus[turn];

            RP_Facing(RP_ShortYaw(r->obs.yaw + (turn && omega ? omega * tau * (1.0 - exp(-t / tau)) : 0.0)), facing[turn]);
            known |= 1 << turn;
        }
        RP_PmoveFacing(p->state[m], RP_PATH_STEP, rpKeys[key][0], rpKeys[key][1], facing[turn], r->W, r->obs.water, p->oldCmdScale);
    }
}

// makes the path hold the steps from first to last. Only what a frame needs is
// run: a snapshot's frames ask for one step more every RP_PATH_STEP ms
static void RP_Reach(rpPlayer_t *p, int first, int last)
{
    const rpRecord_t *r = RP_AtC(p, 0);

    if (p->lastStep >= 0 && first < p->firstStep) {
        // earlier than before (the lead fell): from the start again
        for (int m = 0; m < RPM_COUNT; m++) {
            p->state[m][0] = p->state[m][1] = 0;
            p->state[m][2] = r->obs.velocity[0];
            p->state[m][3] = r->obs.velocity[1];
        }
        p->lastStep = -1;
    }
    if (p->lastStep < 0 || first > p->lastStep + 1) {
        p->firstStep = first; // (the steps between are run but not weighed)
    }
    for (int i = p->lastStep + 1; i <= last; i++) {
        const double t = i * RP_PATH_STEP;
        float        share[RPM_COUNT];

        if (i && p->evenTurn == 0) {
            RP_StepMoves(p, t);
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
            continue;
        }
        RP_Shares(p, t, share);
        p->path[i][0] = p->path[i][1] = 0;
        for (int m = 0; m < RPM_COUNT; m++) {
            const float *at = p->state[p->sameAs[m]];

            p->path[i][0] += share[m] * (m == RPM_COAST ? (float)(r->obs.velocity[0] * (t / 1000.0)) : at[0]);
            p->path[i][1] += share[m] * (m == RPM_COAST ? (float)(r->obs.velocity[1] * (t / 1000.0)) : at[1]);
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
    const double        whole   = RP_EvenFor(p) >= RP_PUSH_DWELL ? fmax(-RP_PUSH_FULL, fmin(late, RP_PUSH_FULL)) : 0;

    return part[p->lateFor] * (whole + 0.5 * (late - whole));
}

// Added: how much earlier a run is taken to end (ms), by the lead (the ping and some 90 ms).
// Some stop before the shot, and nobody can know until the snapshot with the stop is here:
// until then they are drawn past it, by as much more as they are less far behind on the
// run. This much, and at 150 to 250 ms of ping no run of 0.35 to 4 s is drawn further past
// its end than before the prediction learned to run on, and running on they are still less
// far behind than then. The same for everybody, and the same all through a snapshot: a part
// of the way instead drew them slower within each and made them jump with the next
double RP_Spare(const rpPlayer_t *p, double lead)
{
    const rpRecord_t *r      = RP_AtC(p, 0);
    const int         strafe = r && r->key >= 0 && rpKeys[r->key][1];
    const double      over   = fmin(1.1, (lead - (strafe ? RP_SHARES_FAR : 230.0)) / 100.0);

    // (who slides along a wall was never behind: they are drawn on as fast as they are;
    // and who strafes already has RPM_FLIP and RPM_DROP growing up to RP_SHARES_FAR)
    if (!r || r->air || over <= 0 || RP_Slides(p)) {
        return 0;
    }
    return over * (RP_SPARE + RP_SPARE_EARLY * fmin(1.0, fmax(0.0, (10 - r->dwell) / 8.0)))
         + (!strafe ? RP_SPARE_FAR * fmin(20.0, fmax(0.0, lead - 327.5)) : 0.0);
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
    h = lead + push;
    if (p->spare > 0) {
        h -= p->spare;
    }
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

float RP_PredictYaw(const rpPlayer_t *p, float horizonMsec, float *speed)
{
    int               at;
    const rpRecord_t *r = RP_AtC(p, 0), *q = RP_MovedBefore(p, 0, &at);
    double            turn = 0, left;

    *speed = 0;
    if (!r) {
        return 0;
    }
    if (q && r->obs.trTime > q->obs.trTime && r->obs.trTime - q->obs.trTime <= RP_MAX_INTERVAL) {
        turn = RP_Wrap180((double)r->obs.yaw - (double)q->obs.yaw) / (r->obs.trTime - q->obs.trTime);
    }
    left   = exp(-fmax(0.0, horizonMsec) / RP_FACE_TAU);
    *speed = (float)(turn * left);
    return (float)(r->obs.yaw + turn * RP_FACE_TAU * (1.0 - left));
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

    if (weaponModel < 0 || weaponModel >= 1024) {
        return;
    }
    // Changed: only from a run straight ahead (RP_EvenRunSpeed says why), crouched
    // too, and with no weapon in the hands. Not from a walk, whose speed is its own
    run = legs->run ? RP_EvenRunSpeed(velocity, yaw, legs, 0, srv->oldCmdScale, 1) : 0;
    if (run > 0) {
        l->runSpeed[weaponModel][l->runCount[weaponModel] % 8] = (int)(run + 0.5f);
        l->runCount[weaponModel]++;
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
    int v[8];
    int n;

    if (weaponModel < 0 || weaponModel >= 1024 || !l->runCount[weaponModel]) {
        return 0;
    }
    n = l->runCount[weaponModel] < 8 ? l->runCount[weaponModel] : 8;
    memcpy(v, l->runSpeed[weaponModel], sizeof(int) * n);
    for (int i = 1; i < n; i++) {
        int x = v[i], j = i - 1;
        while (j >= 0 && v[j] > x) {
            v[j + 1] = v[j];
            j--;
        }
        v[j + 1] = x;
    }
    return v[n / 2];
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
static float RP_FilterClickLead(const rpClickLead_t *l)
{
    int   n = l->count;
    float median = RP_Median(l->mean, n);
    float sum = 0, weight = 0;

    // commands that were held up (a hitch, lost packets) are not what the next ones are
    for (int i = 0; i < n; i++) {
        if (fabsf(l->mean[i] - median) <= 60) {
            sum += l->mean[i] * l->weight[i];
            weight += l->weight[i];
        }
    }
    return weight > 0 ? sum / weight : -1;
}

void RP_ClickAck(rpClickLead_t *l, int serverTime, int commandTime)
{
    float sum = 0, weight = 0;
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
        }
        l->tail = (l->tail + 1) % RP_CLICKS;
    }
    if (weight > 0) {
        l->mean[l->next]   = sum / weight;
        l->weight[l->next] = weight;
        l->next            = (l->next + 1) % 64;
        if (l->count < 64) {
            l->count++;
        }
        if (l->count >= 4) {
            l->filtered = RP_FilterClickLead(l);
        }
    }
}

float RP_ClickMean(const rpClickLead_t *l)
{
    return l->count < 4 ? -1 : l->filtered;
}
