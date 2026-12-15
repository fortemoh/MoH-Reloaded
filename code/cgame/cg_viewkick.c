/*
===========================================================================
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

// cg_viewkick.c: the weapon's view kick on the server's clock
//
// the server aims with the eye angles of the last packet it ran. Stock adds
// the kick when the shot is drawn, so those angles carry it a round trip late.
// Learn each weapon's timing from clip changes. Keep confirmed kicks on the
// server's clock and predict the rest on a copy for the next packet.

#include "cg_local.h"
#include "cg_viewkick.h"

#define VK_DELAY    12    // ms, calibrated in a local game at 125 packets/s
#define VK_STEP     8     // ms, limit each decay step as the rate falls with the kick
#define VK_AGES     40    // distinct commands, about 2 s at 20 Hz
#define VK_MIN_AGES 10    // let the age range settle before predicting
#define VK_LATE     10    // ms, allow one late packet beyond the observed range
#define VK_HELD     250   // ms, longer gaps need a new press
#define VK_MEAN     0.25f // weight of a new gap, to follow rate changes within a burst
#define VK_ROUND    0.1f  // tolerate a mean still approaching a whole frame from above
#define VK_LAG      2     // frames, ignore shots too late to attribute to a press
#define VK_MISSED   2     // allow one extra frame for an uneven rate
#define VK_PHANTOMS 3     // repeated misses suggest the rate changed
#define VK_GUESSES  3     // bound the work when a press spans several possible frames
#define VK_RESET    1000  // ms, discard stale snapshots after a long pause
#define VK_FRAME    50    // ms, assume 20 Hz if sv_fps is missing

typedef struct {
    float kick[2]; // pitch, yaw
    int   time;
    int   seed;    // copied with the kick so guesses replay the same draws
    float recenter, minDecay, maxDecay;
} vkKick_t;

typedef struct {
    vkParams_t p;
    float      cadence;        // running mean of held gaps in ms
    int        readyGap;       // shortest gap between shots, taps included
    short      heldGap;        // the mean rounded to server frames
    short      longest;        // longest held gap seen
    short      lagMin, lagMax; // range from a ready press to its shot
    byte       haveLag;
    byte       phantoms;       // missed since the last matching gap
} vkWeapon_t;

typedef struct { int start, down, release, up; } vkRun_t; // press and release

static cvar_t    *cg_viewkickPrediction;
static cvar_t    *vk_movefps; // cl_movefps, the client's
static vkWeapon_t s_weapons[MAX_WEAPONS];
static int        s_frameMsec; // server
static vkKick_t   s_drawn;     // stock timing

static struct {
    vkKick_t    kick;   // confirmed shots
    vkKick_t    before; // last stock kick, then state before the last shot
    int         time, cmdTime; // newest snapshot and the last command it ran
    int         sorted[VK_AGES];
    int         ages[VK_AGES];
    int         numAges;
    int         midAge, maxAge;
    int         clip;
    vkWeapon_t *weapon;
    int         lastShot;
    int         latest;  // latest cmd time
    byte        backup;  // history size
    byte        ready;
    byte        early;   // possibly one frame early
    byte        exact;   // one shot, no snapshot lost
    int         since;   // last held shot or new press
    int         missed;  // frames overdue while held
    int         command; // first pending weapon command
    int         due;     // next predicted shot
    int         cmdNum;  // latest usercmd
    int         prior;   // release before run
    vkRun_t     run;     // up survives a press
    int         sent;    // frame that first sent the press
    float       draw[2]; // predicted part of the rendered view
    int         fired;   // last fire time
} vk;

void CG_ViewKick_RegisterCvars(void)
{
    cg_viewkickPrediction = cgi.Cvar_Get("cg_viewkickPrediction", "1", CVAR_ARCHIVE);
    vk_movefps            = cgi.Cvar_Get("cl_movefps", "100", 0);
}

// reset timing on startup or frame length change
void CG_ViewKick_Configure(int init)
{
    const int fps   = atoi(Info_ValueForKey(CG_ConfigString(CS_SERVERINFO), "sv_fps"));
    const int frame = fps > 0 ? 1000 / Q_min(fps, 1000) : VK_FRAME;

    if (init) s_drawn = (vkKick_t){0};
    else if (frame == s_frameMsec) return;
    s_frameMsec = frame;
    memset(s_weapons, 0, sizeof(s_weapons));
    vk.time = 0;
}

// an extra step on either axis clears the earlier -0
static void VK_Step(vkKick_t *k, int msec, int step)
{
    const float  pitch = k->kick[0];
    int          first = msec;
    const double full  = k->minDecay * step / 1000.0;

    for (int i = 0; i < 2; i++) {
        const float a    = k->kick[i];
        float       v    = a;
        int         left = msec;

        if (!(floatint_t){.f = a}.i) continue;
        do {
            const float rate = Q_bound(-k->maxDecay, v * k->recenter, k->maxDecay);

            if (fabsf(rate) < k->minDecay) {
                // negative kick stays at minimum speed to zero
                if (rate <= 0 && v < 0) {
                    for (; left > step && v < 0; left -= step) v += full;
                    if (v >= 0) break;
                }
                const double minimum = left < step ? k->minDecay * left / 1000.0 : full;
                v -= rate > 0 ? minimum : -minimum;
            } else {
                v -= rate * Q_min(left, step) / 1000.0;
            }
        } while ((left -= step) > 0 && (a > 0 ? v > 0 : v < 0));
        if (a > 0 ? v < 0 : v > 0) v = 0;
        k->kick[i] = v;

        if (!i) first = left;
        else if (first != left && pitch && a) k->kick[left > first] = 0;
    }
}

static void VK_Decay(vkKick_t *k, int time)
{
    if (time > k->time) {
        if (k->kick[0] || k->kick[1]) VK_Step(k, time - k->time, VK_STEP);
        k->time = time;
    }
}

// only server-timed kicks decay here
static void VK_Add(vkKick_t *k, const vkParams_t *p, int time)
{
    int *seed = k == &s_drawn ? NULL : &k->seed; // replay speculative draws

    if (seed) VK_Decay(k, time + VK_DELAY);

    for (int i = 0; i < 2; i++) {
        const float u = seed ? Q_random(seed) : random();
        const float v = p->min[i] + u * (p->max[i] - p->min[i]);
        k->kick[i] += i && p->pattern == 'V' ? k->kick[0] * v : v;
        if (p->pattern != 'T' && p->pattern != 'V') break;
    }

    if (fabsf(k->kick[0]) >= p->scatterPitchMax) {
        const qboolean high = k->kick[0] >= p->scatterPitchMax;
        const double   x    = (seed ? Q_random(seed) : random()) - 0.5;
        const double   y    = (seed ? Q_random(seed) : random()) - 0.5;
        k->kick[0] += x * (high ? -0.5 : 0.5);
        k->kick[1] += y * (high ? 7.0 : 0.5);
    }

    k->kick[0] = k->kick[0] > p->pitchMax ? p->pitchMax : Q_max(-p->pitchMax, k->kick[0]);
    k->kick[1] = k->kick[1] > p->yawMax ? p->yawMax : Q_max(-p->yawMax, k->kick[1]);

    k->recenter = p->recenter;
    k->minDecay = p->minDecay;
    k->maxDecay = p->maxDecay;
}

static qboolean VK_Fire(const usercmd_t *cmd)
{
    return (cmd->buttons & (BUTTON_ATTACKLEFT | BUTTON_ATTACKRIGHT)) == BUTTON_ATTACKLEFT;
}

typedef struct { int first, press; } vkHold_t;

// a release proves a new press
static vkHold_t VK_Hold(const vkRun_t *run, int cutoff, int to)
{
    usercmd_t cmd;
    vkHold_t  h = {0};
    int       n = run->start;

    // probe for a smaller buffer
    if (!vk.backup && n && vk.cmdNum > CMD_BACKUP / 2) {
        vk.backup = cgi.GetUserCmd(vk.cmdNum - CMD_BACKUP / 2, &cmd) ? CMD_BACKUP : CMD_BACKUP / 2;
    }
    const int oldest = vk.backup ? Q_max(0, vk.cmdNum - vk.backup + 1) : 0;
    if (!n) n = run->release ? run->release : vk.cmdNum;
    else if (n < oldest) n = oldest + 1;
    else {
        const int up = n == vk.run.start ? vk.prior : run->up;
        if (run->down <= to) h.first = run->down;
        if (up && up <= to && (vk.backup || !h.first))
            return (vkHold_t){h.first, h.first > cutoff && n > oldest ? h.first : 0};
    }
    while ((!h.first || h.first > cutoff) && n > oldest && cgi.GetUserCmd(--n, &cmd)) {
        if (cmd.serverTime > to) continue;
        if (!VK_Fire(&cmd)) return (vkHold_t){h.first, h.first};
        h.first = cmd.serverTime;
    }
    return h;
}

// timing for the item in hand
static vkWeapon_t *VK_Weapon(const playerState_t *ps)
{
    const int item = ps->activeItems[ITEM_WEAPON];

    return item > 0 && item < MAX_WEAPONS ? &s_weapons[item] : NULL;
}

// only the local multiplayer view
static inline qboolean VK_Active(const playerState_t *ps)
{
    return cg_viewkickPrediction->integer && cgs.gametype != GT_SINGLE_PLAYER && !cg.demoPlayback
        && ps->clientNum == cg.clientNum && !(ps->pm_flags & (PMF_SPECTATING | PMF_INTERMISSION))
        && ps->stats[STAT_HEALTH] > 0;
}

// shift between ranks
static void VK_Age(int age)
{
    const int slot = vk.numAges++ % VK_AGES;
    const int n    = Q_min(vk.numAges, VK_AGES);
    const int old  = vk.ages[slot];
    int       a    = 0, b = VK_AGES;

    if (vk.numAges > VK_AGES && old == age) return;
    for (int j = 0; j < VK_AGES; j++) {
        a += vk.sorted[j] < old;
        b -= vk.sorted[j] > age;
    }
    if (vk.numAges <= VK_AGES) a = slot;
    b -= (age >= old) + (age >= 0 ? VK_AGES - n : 0);
    const int lo = Q_min(a, b);
    memmove(vk.sorted + lo + (a > b), vk.sorted + lo + (a < b), abs(a - b) * sizeof(int));
    vk.sorted[b] = vk.ages[slot] = age;
    vk.midAge = vk.sorted[n / 2];
    vk.maxAge = vk.sorted[n - 1];
}

static void VK_ReadSnapshot(const snapshot_t *snap, const vkRun_t *seen)
{
    // skip repeated commands
    if (snap->ps.commandTime != vk.cmdTime) VK_Age(snap->serverTime - snap->ps.commandTime);

    const playerState_t *ps    = &snap->ps;
    const int            time  = snap->serverTime;
    const int            msec  = time - vk.time;
    const int            clip  = ps->stats[STAT_CLIPAMMO];
    const vkHold_t       run   = seen->release && seen->up <= ps->commandTime
        ? (vkHold_t){0} : VK_Hold(seen, vk.cmdTime, ps->commandTime);
    const qboolean       held  = run.first && run.first <= vk.cmdTime;
    const qboolean       whole = msec == s_frameMsec; // no snapshot lost
    vkWeapon_t          *w     = VK_Weapon(ps);
    const int            anim  = ps->iViewModelAnim;
    const qboolean       ready = w && !(ps->pm_flags & (PMF_FROZEN | PMF_TURRET))
        && (anim == VM_ANIM_IDLE || anim == VM_ANIM_FIRE || (anim >= VM_ANIM_IDLE_0 && anim <= VM_ANIM_IDLE_2));
    int                  shots = 0;

    if (w != vk.weapon) {
        // a different item starts a new shot history
        vk.lastShot = vk.exact = vk.since = vk.early = 0;
        vk.before   = (vkKick_t){0};
    } else if (w && clip < vk.clip && vk.clip - clip <= 1 + msec / s_frameMsec) {
        // reject larger drops, e.g. a swap for another of the same kind
        shots = vk.clip - clip;
    }
    if (run.press > vk.cmdTime) {
        // a press during a reload says nothing about the gun's lag
        vk.since = whole && w == vk.weapon && vk.ready && ready && vk.clip > 0 ? time : 0;
    } else if (!held && vk.since == vk.lastShot) {
        // fire let go after the shot
        vk.since = 0;
    }

    if (shots) {
        const qboolean exact = shots == 1 && whole;
        const qboolean stock = !w->readyGap;
        const int      apart = Q_max(w->heldGap, w->readyGap);
        const int      due   = vk.due + (shots - 1) * apart;

        // an uneven mean need not be a gap the server ever uses
        const int at = vk.due ? Q_min(Q_max(due, vk.lastShot + w->longest), time) : time;

        if (exact) {
            // learn timing only from shots whose frame is known
            const int gap = time - vk.lastShot;
            const int lag = time - vk.since;

            if (vk.exact && w->p.pitchMax) {
                w->readyGap = w->readyGap ? Q_min(w->readyGap, gap) : gap;
                if (vk.since == vk.lastShot && gap <= VK_HELD) {
                    // fire held since the last shot
                    if (gap == w->heldGap) w->phantoms = 0;
                    w->longest = Q_max(w->longest, gap);
                    w->cadence = w->cadence ? w->cadence + VK_MEAN * (gap - w->cadence) : gap;
                    w->heldGap = (int)ceilf((w->cadence - VK_ROUND * s_frameMsec) / s_frameMsec) * s_frameMsec;
                }
            }
            if (vk.since > vk.lastShot && vk.since - vk.lastShot >= w->readyGap && lag <= VK_LAG * s_frameMsec) {
                // time from a ready press to its shot
                w->lagMin  = w->haveLag ? Q_min(w->lagMin, lag) : lag;
                w->lagMax  = w->haveLag ? Q_max(w->lagMax, lag) : lag;
                w->haveLag = qtrue;
            }
        }
        if (w->readyGap && stock) {
            // move the preceding kick to the shot clock before composing the view
            vk.before.time = vk.lastShot + VK_DELAY;
            vk.before.seed = vk.kick.seed;
            vk.kick        = vk.before;
            s_drawn        = (vkKick_t){0};
        }
        if (vk.lastShot && !vk.exact && w->heldGap && at - vk.lastShot < w->readyGap) {
            // the next shot puts the missing one at least one ready gap earlier
            vk.kick = vk.before;
            VK_Add(&vk.kick, &w->p, at - w->readyGap);
        }

        // a press may fit either frame. If the next snapshot that
        // could settle it is missing too, advance both histories.
        const qboolean lost   = !whole && shots == 1 && at == time;
        const qboolean repeat = vk.early && lost && held && at - vk.lastShot == apart;

        vk.early = repeat || (lost && run.press > vk.cmdTime && w->haveLag && w->heldGap > s_frameMsec
            && w->longest == w->readyGap && run.press + vk.sorted[0] + w->lagMin <= time - s_frameMsec
            && time - s_frameMsec - vk.lastShot >= w->readyGap);
        for (int i = shots - 1; i >= 0 && w->readyGap; i--) {
            if (repeat) {
                VK_Add(&vk.before, &w->p, vk.lastShot - s_frameMsec);
            } else {
                vk.before = vk.kick;
            }
            VK_Add(&vk.kick, &w->p, at - i * apart);
        }
        vk.lastShot = at;
        vk.exact    = exact;
        vk.since    = exact ? time : 0;
    } else if (vk.early && (!held || time + s_frameMsec >= vk.lastShot + w->heldGap)) {
        vk.early = qfalse;
    }

    if (shots || !held || !vk.ready || !ready || !clip || !w->heldGap) {
        vk.missed = 0;
    } else if (time - vk.lastShot >= w->heldGap) {
        if (++vk.missed == VK_MISSED) w->phantoms++;
        // an estimated shot time can make a repeat look overdue
        if (w->phantoms >= VK_PHANTOMS + !vk.exact) {
            // start over with the same viewkick parameters
            *w        = (vkWeapon_t){.p = w->p};
            vk.before = (vkKick_t){0};
        }
    }
    if (vk.command && vk.cmdTime >= vk.command
        && (w != vk.weapon || shots || (ready && ps->iViewModelAnim != VM_ANIM_FIRE))) {
        // a switch can wait until the current fire animation ends
        vk.command = 0;
    }

    VK_Decay(&vk.kick, time);
    vk.time    = time;
    vk.cmdTime = ps->commandTime;
    vk.weapon  = w;
    vk.clip    = clip;
    vk.ready   = ready;
    vk.due     = 0;
}

// a long frame can retire an entire snapshot between renders
void CG_ViewKick_Transition(const snapshot_t *snap)
{
    if (!vk.time || snap->serverTime == vk.time) return;
    if (snap->serverTime < vk.time || (int64_t)snap->serverTime - vk.time > VK_RESET
        || (snap->ps.pm_flags & PMF_RESPAWNED) || !VK_Active(&snap->ps)) {
        vk.time = 0;
        return;
    }
    VK_ReadSnapshot(snap, &vk.run);
}

// try latest first. Prefer the earliest next shot, then median age.
static int VK_Predict(vkKick_t *best, int now, int view)
{
    const vkWeapon_t *w       = vk.weapon;
    const int         fm      = s_frameMsec;
    const int         frame   = vk.time + fm;
    const int         heldGap = w->heldGap;
    const int         end     = vk.run.release ? vk.run.up + vk.sorted[0] : now + VK_HELD;
    const int         early   = vk.lastShot + heldGap - fm + VK_DELAY;
    const float       pitch   = -w->p.max[0] * 1000;
    // keep the age check if the earliest repeat could reach the view before we predict it
    const int         known   = w->longest == w->readyGap && !vk.run.release
        && (!vk.early || view <= early || now > early)
        && pitch > (heldGap + (w->phantoms ? VK_LATE : 0)) * w->p.minDecay ? vk.cmdTime : INT_MIN;
    int               chosen  = view;
    int               soonest = INT_MAX, doubt = vk.early, likely = 0, first = 0;

    for (int shift = 0; frame < end && shift <= Q_min(doubt, VK_GUESSES); shift++) {
        vkKick_t  guess;
        vkKick_t *k        = shift ? &guess : best; // first guess in place
        int       target   = view;
        int       next     = INT_MAX;               // its first shot at or after now
        int       lastShot = vk.lastShot;
        int       press    = vk.cmdTime;
        int       clip     = vk.clip;

        if (shift == 1 && vk.early) {
            lastShot -= fm;
            *k = vk.before;
            VK_Add(k, &w->p, lastShot);
        } else if (shift) {
            *k = vk.kick;
        }
        for (int time = frame; time < end && clip > 0; time += fm) {
            // require fire throughout the possible command ages
            const int      sure      = Q_max(time - vk.maxAge - VK_LATE, known);
            const int      late      = time + w->lagMax;
            const qboolean repeat    = heldGap && time - lastShot == heldGap;
            const qboolean needPress = !repeat && (!heldGap || late - lastShot <= heldGap);
            int            at        = time;

            if ((!repeat && !w->haveLag) || late - lastShot < w->readyGap) continue;
            // stop at the previous press when only a new one can fire
            const int cutoff = repeat ? sure : (needPress ? press : 0);
            const vkHold_t hold = VK_Hold(&vk.run, cutoff, time - vk.sorted[0]);

            if (!hold.first || hold.first > sure || (needPress && !hold.press)) continue;
            if (!repeat) {
                // a new press can run in any frame between soon and late
                int soon = time;

                while (soon - fm > vk.time && hold.press && hold.press <= soon - fm - vk.sorted[0]) soon -= fm;
                soon += w->lagMin;
                if (soon - lastShot < w->readyGap) continue;
                if (late - soon >= fm && !shift) {
                    if (!doubt) {
                        // prefer the median for the first uncertain press
                        const int run = vk.time + (hold.press + vk.midAge - vk.time + fm - 1) / fm * fm;

                        likely = (late - Q_max(run + w->lagMin, soon)) / fm;
                    }
                    doubt = Q_max(doubt, (late - soon) / fm);
                }
                at = late - shift * fm;
                if (at < soon) at = late;
                press = hold.press;
            }
            // the server may have acted on the weapon command
            if (at == INT_MAX || (vk.command && at >= (int64_t)vk.command + vk.sorted[0])) break;
            // use the first guess for a lost shot
            if (!shift && !first) first = at;
            if ((int64_t)at + VK_DELAY < now) {
                VK_Add(k, &w->p, at);
            } else if (known != INT_MIN && pitch <= (heldGap + fm) * w->p.minDecay) {
                const qboolean bounded = sure == known;

                if (at == frame) {
                    if (bounded && at >= now) {
                        target = Q_bound(view - fm, at + (vk.exact ? fm / 2 : VK_LATE), view);
                    }
                    // at constant decay, balance a frame of recovery against one more repeat
                    if (view - at > VK_STEP && view - at <= fm / 2 && repeat && heldGap == 2 * fm
                        && fabsf(k->kick[0]) * w->p.recenter <= w->p.minDecay) {
                        const int split = (int)((heldGap + fm - pitch / w->p.minDecay) * 0.5f);

                        // keep a full step and less than half a degree of estimated error
                        if (split >= VK_STEP && (fm - split) * w->p.minDecay < 500) {
                            target = Q_min(target, at + split);
                        }
                    }
                } else if (view <= at) {
                    if (bounded && lastShot == frame && now > frame + VK_DELAY
                        && view - k->time >= fm && at - view <= heldGap / 2
                        && pitch > (heldGap + VK_DELAY) * w->p.minDecay
                        && -k->kick[0] * 1000 <= (at - k->time + fm) * w->p.minDecay) {
                        // a predicted kick can linger until the next repeat after a long frame
                        target = Q_max(view, at - fm + VK_LATE);
                    }
                } else if (at >= now && at - frame == fm && fm > VK_LATE && vk.time - vk.cmdTime < vk.sorted[0] + fm) {
                    // fit the command and overlap before the next kick
                    const qboolean recent = vk.latest + vk.sorted[0] <= frame && vk.exact && !w->phantoms
                        && vk.time - vk.lastShot <= fm && vk.midAge < vk.sorted[0] + fm
                        && pitch <= (heldGap + fm - VK_DELAY) * w->p.minDecay;

                    if (recent || (bounded && view - at <= fm)) {
                        target = Q_bound(view - fm, at + fm - VK_LATE, view);
                    }
                }
            }
            if (at >= now) {
                next = at;
                break;
            }
            lastShot = at;
            clip--;
        }
        if (!shift || (shift == likely ? next <= soonest : next < soonest)) {
            if (shift) *best = guess;
            chosen  = target;
            soonest = next;
        }
    }
    vk.due = first;
    return chosen;
}

void CG_ViewKick_Frame(float out[2])
{
    const snapshot_t *snap    = cg.nextSnap ? cg.nextSnap : cg.snap;
    const qboolean    active  = VK_Active(&snap->ps) && (snap == cg.snap || VK_Active(&cg.snap->ps));
    usercmd_t         cmd;

    if (active) {
        const int current = cgi.GetCurrentCmdNumber();
        const int elapsed = snap->serverTime - vk.time;
        int       command = 0;

        if (!vk.time || elapsed < 0 || elapsed > VK_RESET || (elapsed && (snap->ps.pm_flags & PMF_RESPAWNED))) {
            memset(&vk, 0, sizeof(vk));
            vk.kick.seed = rand();
            vk.cmdNum    = current - 1;
        }
        // only input the server saw
        vkRun_t seen = vk.run;
        for (int n = Q_max(vk.cmdNum, current - CMD_BACKUP); n < current;) {
            if (!cgi.GetUserCmd(++n, &cmd)) continue;
            if (GetWeaponCommand(cmd.buttons, WEAPON_COMMAND_MAX_VER6)
                && (!command || cmd.serverTime < command)) command = cmd.serverTime;
            if (cmd.serverTime < vk.latest) vk.run = (vkRun_t){0};
            vk.latest = cmd.serverTime;
            if (VK_Fire(&cmd)) {
                if (vk.run.release || !vk.run.start) {
                    vk.sent  = cg.time;
                    vk.prior = vk.run.up;
                    vk.run   = (vkRun_t){n, vk.latest, 0, vk.run.up};
                }
                vk.fired = Q_max(vk.fired, vk.latest);
            } else if (!vk.run.release) {
                vk.run.release = n;
                vk.run.up = vk.latest;
            }
            if (vk.latest <= snap->ps.commandTime) seen = vk.run;
        }
        vk.cmdNum = current;
        if (!vk.time || elapsed) VK_ReadSnapshot(snap, &seen);
        if (command && (!vk.command || command < vk.command)) vk.command = command;
    }

    memcpy(out, s_drawn.kick, sizeof(s_drawn.kick));
    if ((s_drawn.kick[0] || s_drawn.kick[1]) && cg.snap->ps.stats[STAT_HEALTH] > 0) VK_Step(&s_drawn, cg.frametime, cg.frametime);

    if (!active) {
        vk.time = 0;
        return;
    }

    const qboolean predict = vk.fired >= vk.cmdTime && vk.ready && vk.weapon->readyGap && vk.clip > 0
        && vk.missed < VK_MISSED && vk.numAges >= VK_MIN_AGES;
    if (!predict && !vk.kick.kick[0] && !vk.kick.kick[1]) return;

    // gate at minimum age, decay to the median
    const int rate = vk_movefps->integer;
    const int step = rate > 0 ? 1000 / Q_bound(85, rate, 125) : 0;
    const int span = Q_max(step, cg.time + cg.frametime - vk.latest);
    int       view = vk.latest + (step ? span - span % step : cg.frametime) + vk.midAge;
    vkKick_t  k    = vk.kick;

    if (predict) view = VK_Predict(&k, vk.latest + Q_max(step, 1) + vk.sorted[0], view);
    VK_Decay(&k, view);
    memcpy(vk.draw, k.kick, sizeof(vk.draw));
    out[0] += k.kick[0];
    out[1] += k.kick[1];
}

// first server frame that could run a new command
static int64_t VK_FrameAt(int64_t time)
{
    const int fm = s_frameMsec;

    return vk.time + Q_max(1, (time - vk.time + fm - 1) / fm) * fm;
}

// the packet goes out before its render. Replace only the predicted kick.
void CG_ViewKick_Eyes(float eye[2])
{
    const vkWeapon_t *w  = vk.weapon;
    int64_t           at = vk.due;
    usercmd_t         cmd;

    if ((!at && !vk.kick.kick[0] && !vk.kick.kick[1]) || !vk.time || !vk.ready || !w->readyGap
        || vk.clip <= 0 || vk.command || vk.numAges < VK_MIN_AGES || !cg.snap || !VK_Active(&cg.snap->ps)
        || cg.renderingThirdPerson || (cg.predicted_player_state.pm_flags & PMF_CAMERA_VIEW)) return;
    // keep the view if an uneven repeat fits anywhere in the age range
    if (w->longest > w->readyGap && (int64_t)vk.maxAge - vk.sorted[0] >= w->heldGap) return;

    // the UI also reads the angles, without a new command
    const int current = cgi.GetCurrentCmdNumber();
    if (current <= vk.cmdNum || !cgi.GetUserCmd(current, &cmd) || !VK_Fire(&cmd)
        || GetWeaponCommand(cmd.buttons, WEAPON_COMMAND_MAX_VER6) || cmd.serverTime < vk.latest) return;

    const int64_t now   = (int64_t)cmd.serverTime + vk.sorted[0] - VK_LATE;
    const int64_t ready = (int64_t)vk.lastShot + w->readyGap;
    vkKick_t      k     = vk.kick;

    if (now - vk.time > VK_RESET || now > INT_MAX - VK_DELAY) return;
    if (!at || !w->heldGap) {
        at = Q_max(ready, VK_FrameAt(now));
    } else {
        if (vk.run.down > vk.cmdTime && !vk.run.release) {
            // batched commands already include part of the press delay
            const int     lag   = (int64_t)vk.sent - vk.run.down >= s_frameMsec / 2 ? VK_LATE / 2 : VK_LATE;
            const int64_t press = VK_FrameAt(Q_min((int64_t)vk.sent + vk.sorted[0] + lag, now));

            at = Q_max(ready, press + w->lagMin);
        } else if (vk.run.down <= vk.cmdTime && ready > vk.time) {
            at = ready;
        }
        // ignore changes smaller than one late frame in the running mean
        const int gap = w->cadence - w->readyGap < s_frameMsec * VK_MEAN ? w->readyGap : w->heldGap;
        for (int clip = vk.clip; at < now; at += gap) {
            if (--clip <= 0) return;
            VK_Add(&k, &w->p, (int)at);
        }
    }
    if (at > INT_MAX) return;
    VK_Decay(&k, (int)at);
    eye[0] += k.kick[0] - vk.draw[0];
    eye[1] += k.kick[1] - vk.draw[1];
}

void CG_ViewKick_Event(const vkParams_t *p)
{
    vkWeapon_t *w = VK_Active(&cg.snap->ps) ? VK_Weapon(&cg.snap->ps) : NULL;

    if (w) {
        w->p = *p;
        if (w->readyGap) return;
    }
    VK_Add(&s_drawn, p, 0);
    if (w && w == vk.weapon) vk.before = s_drawn;
}
