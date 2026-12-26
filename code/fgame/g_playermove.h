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

// g_playermove.h: step each multiplayer player by one server frame per tick at
// their own usual command delay, so players with an uneven connection move
// evenly for everyone else. Kept pure so a unit test can check it, and for the
// client, which works the delay out too (CG_LearnMoveDelay).

#pragma once

#include "../qcommon/q_shared.h"

#include <string.h>

#define PLAYERMOVE_DELAY_SAMPLES    20
#define PLAYERMOVE_DELAY_HYSTERESIS 20
#define PLAYERMOVE_CMD_MSEC         10
#define PLAYERMOVE_HOLD_KEYS_MSEC   250
#define PLAYERMOVE_NEWEST_MIN       20
#define PLAYERMOVE_NEWEST_MAX       50
#define PLAYERMOVE_SMOOTH_LEAD_MSEC 100
#define PLAYERMOVE_CMD_CAP          128
#define PLAYERMOVE_MAX_STEPS        (PLAYERMOVE_CMD_CAP + 3)

typedef struct {
    int       spawnTime;
    int       lastCmdTime;
    int       heldDelay;
    int       swing; // of the delay (PlayerMove_TargetDelay)
    int       clock; // the time the last tick took them to
    int       told;  // and the time their client is told of (PlayerMove_ToldTime)
    qboolean  hasDelay;
    qboolean  hasUpdate;
    int       delayHead;
    int       delayCount;
    int       delays[PLAYERMOVE_DELAY_SAMPLES];
    int       cmdHead;
    int       cmdCount;
    usercmd_t cmds[PLAYERMOVE_CMD_CAP];
    usercmd_t lastCmd;
} playerMoveClock_t;

static inline void PlayerMove_Reset(playerMoveClock_t *c, int spawnTime, qboolean forgetDelay)
{
    if (forgetDelay) {
        memset(c, 0, sizeof(*c));
    } else {
        c->hasUpdate = qfalse;
        c->cmdHead   = 0;
        c->cmdCount  = 0;
        memset(&c->lastCmd, 0, sizeof(c->lastCmd));
    }
    c->spawnTime   = spawnTime;
    c->lastCmdTime = spawnTime;
}

static inline qboolean PlayerMove_AcceptCmd(const playerMoveClock_t *c, int serverTime)
{
    return (serverTime > c->spawnTime && serverTime > c->lastCmdTime) ? qtrue : qfalse;
}

static inline void PlayerMove_ClearWaiting(playerMoveClock_t *c, const usercmd_t *cmd)
{
    c->lastCmdTime = cmd->serverTime;
    c->clock       = cmd->serverTime;
    c->told        = cmd->serverTime;
    c->lastCmd     = *cmd;
    c->hasUpdate   = qtrue;
    c->cmdHead     = 0;
    c->cmdCount    = 0;
}

static inline void PlayerMove_PushCmd(playerMoveClock_t *c, const usercmd_t *cmd)
{
    c->cmds[c->cmdHead] = *cmd;
    c->cmdHead          = (c->cmdHead + 1) % PLAYERMOVE_CMD_CAP;
    if (c->cmdCount < PLAYERMOVE_CMD_CAP) {
        c->cmdCount++;
    }
    c->lastCmdTime = cmd->serverTime;
    c->lastCmd     = *cmd;
    c->hasUpdate   = qtrue;
}

static inline void PlayerMove_ReleaseKeys(usercmd_t *cmd)
{
    cmd->forwardmove = 0;
    cmd->rightmove   = 0;
    if (cmd->upmove > 0) {
        cmd->upmove = 0;
    }
    cmd->buttons &= BUTTON_TALK;
}

// The delay 4 of 5 ticks' newest commands stay under, and how much it swings: the longest less the
// shortest, without one outlier at each end and what two commands are apart anyway
static inline int PlayerMove_TargetDelay(const playerMoveClock_t *c, int *outSwing)
{
    int sorted[PLAYERMOVE_DELAY_SAMPLES];
    int i, j, idx, cut;

    *outSwing = 0;
    if (c->delayCount <= 0) {
        return 0;
    }

    for (i = 0; i < c->delayCount; i++) {
        int v = c->delays[i];
        for (j = i - 1; j >= 0 && sorted[j] > v; j--) {
            sorted[j + 1] = sorted[j];
        }
        sorted[j + 1] = v;
    }

    cut       = c->delayCount / PLAYERMOVE_DELAY_SAMPLES;
    *outSwing = sorted[c->delayCount - 1 - cut] - sorted[cut] - PLAYERMOVE_CMD_MSEC;

    idx = (c->delayCount * 4 + 4) / 5 - 1;
    if (idx < 0) {
        idx = 0;
    } else if (idx >= c->delayCount) {
        idx = c->delayCount - 1;
    }
    return sorted[idx];
}

static inline void PlayerMove_UpdateDelay(playerMoveClock_t *c, int svsTime, qboolean standingStill)
{
    int delay, target, diff;

    if (!c->hasUpdate) {
        return;
    }
    c->hasUpdate = qfalse;

    delay = svsTime - c->lastCmdTime;
    if (delay < 0) {
        delay = 0;
    } else if (delay > 1000) {
        delay = 1000;
    }

    c->delays[c->delayHead] = delay;
    c->delayHead            = (c->delayHead + 1) % PLAYERMOVE_DELAY_SAMPLES;
    if (c->delayCount < PLAYERMOVE_DELAY_SAMPLES) {
        c->delayCount++;
    }

    target = PlayerMove_TargetDelay(c, &c->swing);
    diff   = target - c->heldDelay;
    if (diff < 0) {
        diff = -diff;
    }

    if (!c->hasDelay || standingStill || diff > PLAYERMOVE_DELAY_HYSTERESIS) {
        c->heldDelay = target;
        c->hasDelay  = qtrue;
    }
}

// How far a tick's move is told to the player themselves: to their newest command, which they can
// run on from, not to what was guessed after it. Once that command is later than they come all the
// time on this connection, by twice what their delay swings but 20 to 50 ms, it is a gap,
// and they are told of the guess too. What was held back of it until then follows by halves, or it
// would all reach their view at once.
static inline int PlayerMove_ToldTime(const playerMoveClock_t *c, int clock)
{
    const int late = Q_max(PLAYERMOVE_NEWEST_MIN, Q_min(2 * c->swing, PLAYERMOVE_NEWEST_MAX));

    if (clock - c->lastCmdTime <= late) {
        return c->lastCmdTime;
    }
    return Q_max(c->lastCmdTime, clock - Q_max(0, c->clock - c->told) / 2);
}

// A rewind adds the old guess to the frame. It can only start at the saved state
// if the new frame starts where the old one ended, even when the delay changes.
static inline int PlayerMove_ReplayMsec(const playerMoveClock_t *c, int svsTime, int frameMsec, int savedTime)
{
    if (!savedTime || savedTime >= c->clock || savedTime >= c->lastCmdTime
        || svsTime - c->heldDelay - frameMsec != c->clock) {
        return 0;
    }
    return c->clock - savedTime;
}

static inline int PlayerMove_BuildTickSteps(
    playerMoveClock_t *c,
    int                svsTime,
    int                frameMsec,
    usercmd_t          outSteps[PLAYERMOVE_MAX_STEPS],
    int               *outStartTime,
    int               *outClock,
    qboolean          *outReleasedKeys
)
{
    int clock, start, curTime, oldest, n, k, holdUntil;

    *outReleasedKeys = qfalse;
    if (!c->hasDelay || frameMsec <= 0) {
        *outStartTime = c->spawnTime;
        *outClock     = c->spawnTime;
        return 0;
    }

    clock    = svsTime - c->heldDelay;
    c->told  = PlayerMove_ToldTime(c, clock);
    c->clock = clock;
    if (clock <= c->spawnTime) {
        *outStartTime = c->spawnTime;
        *outClock     = c->spawnTime;
        return 0;
    }

    start = clock - frameMsec;
    if (start < c->spawnTime) {
        start = c->spawnTime;
    }

    *outStartTime = start;
    *outClock     = clock;

    curTime = start;
    n       = 0;
    oldest  = (c->cmdHead - c->cmdCount + PLAYERMOVE_CMD_CAP) % PLAYERMOVE_CMD_CAP;

    for (k = 0; k < c->cmdCount; k++) {
        const usercmd_t *src = &c->cmds[(oldest + k) % PLAYERMOVE_CMD_CAP];
        usercmd_t        step;

        if (src->serverTime <= curTime) {
            continue;
        }
        step = *src;
        if (step.serverTime > clock) {
            step.serverTime = clock;
        }
        outSteps[n++] = step;
        curTime       = step.serverTime;
        if (curTime >= clock) {
            break;
        }
    }

    holdUntil = (c->lastCmdTime > c->spawnTime) ? (c->lastCmdTime + PLAYERMOVE_HOLD_KEYS_MSEC) : c->spawnTime;
    while (curTime < clock) {
        usercmd_t guess = c->lastCmd;

        guess.serverTime = clock;
        if (curTime < holdUntil) {
            guess.serverTime = Q_min(guess.serverTime, holdUntil);
        } else {
            PlayerMove_ReleaseKeys(&guess);
            *outReleasedKeys = qtrue;
        }
        if (curTime < c->told) {
            guess.serverTime = Q_min(guess.serverTime, c->told);
        }
        outSteps[n++] = guess;
        curTime       = guess.serverTime;
    }

    return n;
}

static inline int PlayerMove_BuildPreviewSteps(
    const playerMoveClock_t *c,
    int                      clock,
    int                      maxAheadMsec,
    usercmd_t                outSteps[PLAYERMOVE_CMD_CAP]
)
{
    int endTime, curTime, oldest, n, k;

    if (!c->hasDelay || maxAheadMsec <= 0 || c->lastCmdTime <= clock) {
        return 0;
    }

    endTime = clock + maxAheadMsec;
    curTime = clock;
    n       = 0;
    oldest  = (c->cmdHead - c->cmdCount + PLAYERMOVE_CMD_CAP) % PLAYERMOVE_CMD_CAP;

    for (k = 0; k < c->cmdCount; k++) {
        const usercmd_t *src = &c->cmds[(oldest + k) % PLAYERMOVE_CMD_CAP];
        usercmd_t        step;

        if (src->serverTime <= curTime) {
            continue;
        }
        step = *src;
        if (step.serverTime > endTime) {
            step.serverTime = endTime;
        }
        outSteps[n++] = step;
        curTime       = step.serverTime;
        if (curTime >= endTime) {
            break;
        }
    }

    return n;
}

// On the last clock tick, run the entire unplayed tail before accepting direct input.
// The network layer has already accepted these commands and will skip duplicates.
static inline int PlayerMove_Drain(const playerMoveClock_t *c, int *clock, usercmd_t steps[PLAYERMOVE_CMD_CAP])
{
    const int n = PlayerMove_BuildPreviewSteps(c, *clock, c->lastCmdTime - *clock, steps);
    if (n) {
        *clock = steps[n - 1].serverTime;
    }
    return n;
}

// Only the owner's outgoing copy follows the acknowledged command. Keep ground
// contact on the server tick so an early landing cannot look like a crouch.
static inline void PlayerMove_Report(playerState_t *ps, const playerState_t *move)
{
    ps->commandTime = move->commandTime;
    ps->fLeanAngle  = move->fLeanAngle;
    ps->feetfalling = move->feetfalling;
    VectorCopy(move->origin, ps->origin);
    VectorCopy(move->velocity, ps->velocity);
    if (ps->groundEntityNum != ENTITYNUM_NONE && move->groundEntityNum != ENTITYNUM_NONE) {
        ps->speed = move->speed;
    }
}

static inline int PlayerMove_TrTime(const playerMoveClock_t *c, int svsTime, int fallbackCommandTime)
{
    int lead;

    if (!c->hasDelay) {
        return fallbackCommandTime;
    }
    lead = c->heldDelay < PLAYERMOVE_SMOOTH_LEAD_MSEC ? c->heldDelay : PLAYERMOVE_SMOOTH_LEAD_MSEC;
    if (lead < 0) {
        lead = 0;
    }
    return svsTime - lead;
}
