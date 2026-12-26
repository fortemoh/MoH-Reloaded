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

// Every multiplayer tick must advance a player by one server frame at their
// usual command delay, splitting commands on the tick, continuing through
// short gaps, and releasing keys past 250 ms.

#include "../g_playermove.h"

#include <cstdio>
#include <initializer_list>

static int failures;

#define CHECK(cond)                                                         \
    do {                                                                    \
        if (!(cond)) {                                                      \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            failures++;                                                     \
        }                                                                   \
    } while (0)

static usercmd_t MakeCmd(int serverTime, signed char fwd, signed char right, signed char up, unsigned short buttons)
{
    usercmd_t cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.serverTime  = serverTime;
    cmd.forwardmove = fwd;
    cmd.rightmove   = right;
    cmd.upmove      = up;
    cmd.buttons     = buttons;
    return cmd;
}

static int TotalStepMsec(const usercmd_t *steps, int n, int startTime)
{
    int total = 0;
    int prev  = startTime;

    for (int i = 0; i < n; i++) {
        if (steps[i].serverTime < prev) {
            return -1;
        }
        total += steps[i].serverTime - prev;
        prev = steps[i].serverTime;
    }
    return total;
}

int main()
{
    playerMoveClock_t c;
    usercmd_t         steps[PLAYERMOVE_MAX_STEPS];
    usercmd_t         preview[PLAYERMOVE_CMD_CAP];
    int               start = 0, clock = 0, n = 0;
    qboolean          released = qfalse;

    // 1. Steady stream with command splitting across 50 ms ticks, each command keeping its own run button
    PlayerMove_Reset(&c, 1000, qtrue);
    CHECK(!PlayerMove_AcceptCmd(&c, 1000));
    CHECK(!PlayerMove_AcceptCmd(&c, 980));

    // Seed 20 updates: 16 at 140 ms delay, 4 at 170 ms -> 4-of-5 target delay is 140 ms
    int svs = 1200;
    for (int i = 0; i < 20; i++) {
        int       d   = (i % 5 == 4) ? 170 : 140;
        usercmd_t cmd = MakeCmd(svs - d, 127, 0, 0, BUTTON_RUN);
        CHECK(PlayerMove_AcceptCmd(&c, cmd.serverTime));
        PlayerMove_PushCmd(&c, &cmd);
        PlayerMove_UpdateDelay(&c, svs, qfalse);
        svs += 50;
    }
    CHECK(c.hasDelay == qtrue);
    CHECK(c.heldDelay == 140);

    // Next tick at svs = 2200 -> clock = 2060, window [2010, 2060].
    // Feed walk up to 2035 and run up to 2075 (straddling 2060).
    {
        usercmd_t c1 = MakeCmd(2035, 127, 0, 0, 0);
        usercmd_t c2 = MakeCmd(2075, 127, 0, 0, BUTTON_RUN);
        PlayerMove_PushCmd(&c, &c1);
        PlayerMove_PushCmd(&c, &c2);
        PlayerMove_UpdateDelay(&c, 2200, qfalse); // delay = 125, within 20 ms hysteresis -> stays 140
        CHECK(c.heldDelay == 140);

        n = PlayerMove_BuildTickSteps(&c, 2200, 50, steps, &start, &clock, &released);
        CHECK(start == 2010 && clock == 2060);
        CHECK(n == 2 && !released);
        CHECK(steps[0].serverTime == 2035 && (steps[0].buttons & BUTTON_RUN) == 0);
        CHECK(steps[1].serverTime == 2060 && (steps[1].buttons & BUTTON_RUN) != 0);
        CHECK(TotalStepMsec(steps, n, start) == 50);

        // Waiting portion (2060..2075, 15 ms) is available for the eye preview
        int pn = PlayerMove_BuildPreviewSteps(&c, clock, 50, preview);
        CHECK(pn == 1 && preview[0].serverTime == 2075);
        CHECK(PlayerMove_TrTime(&c, 2200, clock) == 2100);
    }

    // Next tick at svs = 2250 with NO packets arriving (50 ms gap):
    // Runs the waiting [2060, 2075] slice first, then continues [2075, 2110] with last keys.
    n = PlayerMove_BuildTickSteps(&c, 2250, 50, steps, &start, &clock, &released);
    CHECK(start == 2060 && clock == 2110);
    CHECK(n == 2 && !released);
    CHECK(steps[0].serverTime == 2075 && steps[0].forwardmove == 127);
    CHECK(steps[1].serverTime == 2110 && steps[1].forwardmove == 127);
    CHECK(TotalStepMsec(steps, n, start) == 50);

    // 2. Gap crossing 250 ms past lastCmdTime (2075 -> hold until 2325):
    // At svs = 2450 -> clock = 2310 (235 ms past 2075): still holds keys
    c.told = c.clock;
    n      = PlayerMove_BuildTickSteps(&c, 2450, 50, steps, &start, &clock, &released);
    CHECK(TotalStepMsec(steps, n, start) == 50 && !released);
    CHECK(steps[n - 1].forwardmove == 127);

    // At svs = 2500 -> clock = 2360, window [2310, 2360] crosses 2325:
    // 15 ms with keys, 35 ms with keys released (crouch upmove < 0 preserved if crouching)
    c.lastCmd.upmove = -127;
    n                = PlayerMove_BuildTickSteps(&c, 2500, 50, steps, &start, &clock, &released);
    CHECK(start == 2310 && clock == 2360);
    CHECK(n == 2 && released == qtrue);
    CHECK(steps[0].serverTime == 2325 && steps[0].forwardmove == 127);
    CHECK(steps[1].serverTime == 2360 && steps[1].forwardmove == 0 && steps[1].upmove == -127);
    CHECK(TotalStepMsec(steps, n, start) == 50);
    CHECK(PlayerMove_TrTime(&c, 2500, clock) == 2400);

    // 3. Late burst arriving after the gap is accepted for buttons/aim, but never moves the player extra
    {
        usercmd_t late1 = MakeCmd(2200, -127, 0, 127, 1);
        usercmd_t late2 = MakeCmd(2350, -127, 0, 0, 0);
        usercmd_t onTime = MakeCmd(2410, 127, 0, 0, BUTTON_RUN);
        CHECK(PlayerMove_AcceptCmd(&c, late1.serverTime));
        PlayerMove_PushCmd(&c, &late1);
        PlayerMove_PushCmd(&c, &late2);
        PlayerMove_PushCmd(&c, &onTime);
        PlayerMove_UpdateDelay(&c, 2550, qfalse);

        n = PlayerMove_BuildTickSteps(&c, 2550, 50, steps, &start, &clock, &released);
        CHECK(start == 2360 && clock == 2410);
        CHECK(n == 1 && steps[0].serverTime == 2410 && steps[0].forwardmove == 127);
        CHECK(TotalStepMsec(steps, n, start) == 50);
    }

    // 4. Changing delay (both rising > 20 ms and falling > 20 ms) still steps 50 ms per tick
    svs = 2600;
    for (int i = 0; i < 20; i++) {
        usercmd_t cmd = MakeCmd(svs - 210, 127, 0, 0, BUTTON_RUN);
        PlayerMove_PushCmd(&c, &cmd);
        PlayerMove_UpdateDelay(&c, svs, qfalse);
        n = PlayerMove_BuildTickSteps(&c, svs, 50, steps, &start, &clock, &released);
        CHECK(TotalStepMsec(steps, n, start) == 50);
        svs += 50;
    }
    CHECK(c.heldDelay == 210);

    for (int i = 0; i < 20; i++) {
        usercmd_t cmd = MakeCmd(svs - 70, 127, 0, 0, BUTTON_RUN);
        PlayerMove_PushCmd(&c, &cmd);
        PlayerMove_UpdateDelay(&c, svs, qfalse);
        n = PlayerMove_BuildTickSteps(&c, svs, 50, steps, &start, &clock, &released);
        CHECK(TotalStepMsec(steps, n, start) == 50);
        svs += 50;
    }
    CHECK(c.heldDelay == 70);
    // Low delay (< 100 ms) clamps trTime lead to heldDelay rather than 100 ms
    CHECK(PlayerMove_TrTime(&c, svs, svs - 70) == svs - 70);

    // 5. Standing still adopts small delay shifts (<= 20 ms) immediately
    {
        for (int i = 0; i < 20; i++) {
            usercmd_t cmd = MakeCmd(svs - 82, 0, 0, 0, 0);
            PlayerMove_PushCmd(&c, &cmd);
            PlayerMove_UpdateDelay(&c, svs, qtrue);
            svs += 50;
        }
        CHECK(c.heldDelay == 82);
    }

    // 6. Respawn keeps learned delay, rejects pre-spawn commands, and never steps before spawnTime
    PlayerMove_Reset(&c, 5000, qfalse);
    CHECK(c.hasDelay && c.heldDelay == 82);
    CHECK(!PlayerMove_AcceptCmd(&c, 4950));
    CHECK(!PlayerMove_AcceptCmd(&c, 5000));
    n = PlayerMove_BuildTickSteps(&c, 5050, 50, steps, &start, &clock, &released);
    CHECK(n == 0 && clock == 5000);
    n = PlayerMove_BuildTickSteps(&c, 5100, 50, steps, &start, &clock, &released);
    CHECK(start == 5000 && clock == 5018 && TotalStepMsec(steps, n, start) == 18);

    // 7. How much their connection swings, without one command far off, tells how late a command may be
    //    before they are told of the guess
    static const struct {
        int swing, outlier;
    } delays[] = {{0, 0}, {0, 100}, {12, 0}, {25, 0}, {60, 0}};
    for (const auto &delay : delays) {
        const int late = Q_max(20, Q_min(2 * (delay.swing - 10), 50));

        PlayerMove_Reset(&c, 1000, qtrue);
        svs = 1200;
        for (int i = 0; i < 40; i++, svs += 50) {
            const int d   = 140 - (i % 3 ? delay.swing : 0) + (i == 30 ? delay.outlier : 0);
            usercmd_t cmd = MakeCmd(svs - d, 127, 0, 0, BUTTON_RUN);
            PlayerMove_PushCmd(&c, &cmd);
            PlayerMove_UpdateDelay(&c, svs, qfalse);
        }
        int swing;
        CHECK(PlayerMove_TargetDelay(&c, &swing) == 140);
        CHECK(swing == delay.swing - 10);
        c.clock = c.told = c.lastCmdTime;
        CHECK(PlayerMove_ToldTime(&c, c.told + late) == c.told);
        CHECK(PlayerMove_ToldTime(&c, c.told + late + 1) == c.told + late + 1);
    }

    // 8. What was held back when a gap begins follows by halves, also once their keys are released, and a
    //    step ends there
    PlayerMove_Reset(&c, 1000, qtrue);
    c.hasDelay  = qtrue;
    c.heldDelay = 100;
    c.swing     = 25;
    {
        usercmd_t cmd = MakeCmd(5000, 127, 0, 0, BUTTON_RUN);
        PlayerMove_PushCmd(&c, &cmd);
    }
    PlayerMove_BuildTickSteps(&c, 5100, 50, steps, &start, &clock, &released);
    CHECK(clock == 5000 && c.told == 5000);
    for (int late : {48, 98, 148, 198, 248, 298}) {
        const int held = 48 >> (late / 50);
        n = PlayerMove_BuildTickSteps(&c, 5100 + late, 50, steps, &start, &clock, &released);
        CHECK(clock == 5000 + late && c.told == clock - held && TotalStepMsec(steps, n, start) == clock - start);
        CHECK(held == 48 || !held || (n > 1 && steps[n - 2].serverTime == c.told));
        CHECK(released == (late > PLAYERMOVE_HOLD_KEYS_MSEC));
    }

    // 9. A guess is run again with the commands it stood in for
    PlayerMove_Reset(&c, 1000, qtrue);
    c.hasDelay  = qtrue;
    c.heldDelay = 100;
    {
        usercmd_t cmd = MakeCmd(4980, 127, 0, 0, BUTTON_RUN);
        PlayerMove_PushCmd(&c, &cmd);
        PlayerMove_BuildTickSteps(&c, 5100, 50, steps, &start, &clock, &released);
        CHECK(clock == 5000 && c.told == 4980);
        cmd = MakeCmd(5030, 0, 127, 0, BUTTON_RUN);
        PlayerMove_PushCmd(&c, &cmd);
        const int guess = PlayerMove_ReplayMsec(&c, 5150, 50, c.told);
        CHECK(guess == 20);
        n = PlayerMove_BuildTickSteps(&c, 5150, 50 + guess, steps, &start, &clock, &released);
        CHECK(start == 4980 && clock == 5050 && TotalStepMsec(steps, n, start) == 70);
        CHECK(steps[0].forwardmove == 0 && steps[0].rightmove == 127);
    }

    // Moving the tick boundary in either direction must not pair a restored
    // state with commands from a different time.
    for (int delay : {130, 70}) {
        PlayerMove_Reset(&c, 1000, qtrue);
        c.hasDelay  = qtrue;
        c.heldDelay = delay;
        c.clock     = 5000;
        c.told      = 4970;
        usercmd_t cmd = MakeCmd(4970, 0, 127, 0, BUTTON_RUN);
        PlayerMove_PushCmd(&c, &cmd);
        cmd = MakeCmd(5150 - delay, 127, 0, 0, BUTTON_RUN);
        PlayerMove_PushCmd(&c, &cmd);
        const int guess = PlayerMove_ReplayMsec(&c, 5150, 50, c.told);
        n = PlayerMove_BuildTickSteps(&c, 5150, 50 + guess, steps, &start, &clock, &released);
        CHECK(!guess && start == 5100 - delay && clock == start + 50);
        CHECK(n == 1 && !steps[0].rightmove && steps[0].forwardmove == 127);
    }

    // 10. However their delay changes and whatever is run again, a tick never moves them on by more than a
    //     server frame
    PlayerMove_Reset(&c, 1000, qtrue);
    svs = 1200;
    for (unsigned i = 0, r = 1; i < 2000; i++, svs += 50) {
        const int saved = c.told;

        r = r * 1103515245 + 12345;
        if (r >> 16 & 3) {
            usercmd_t cmd = MakeCmd(svs - 40 - (int)(r >> 18) % 160, 127, 0, 0, BUTTON_RUN);
            if (PlayerMove_AcceptCmd(&c, cmd.serverTime)) {
                PlayerMove_PushCmd(&c, &cmd);
            }
        }
        PlayerMove_UpdateDelay(&c, svs, qfalse);
        if (c.hasDelay) {
            const int guess = PlayerMove_ReplayMsec(&c, svs, 50, saved);

            n = PlayerMove_BuildTickSteps(&c, svs, 50 + guess, steps, &start, &clock, &released);
            CHECK(!guess || start == saved);
            CHECK(n <= PLAYERMOVE_MAX_STEPS && TotalStepMsec(steps, n, start) == 50 + guess);
        }
    }

    // 11. Switch to direct input in the middle of a strafe. Run its remaining
    // slice and every later command, even beyond the usual one-frame preview.
    PlayerMove_Reset(&c, 1000, qtrue);
    c.hasDelay  = qtrue;
    c.heldDelay = 100;
    for (int t : {1980, 2030, 2070}) {
        usercmd_t cmd = MakeCmd(t, t == 2030 ? 0 : 127, t == 2030 ? 127 : 0, 0, BUTTON_RUN);
        PlayerMove_PushCmd(&c, &cmd);
    }
    n = PlayerMove_BuildTickSteps(&c, 2100, 50, steps, &start, &clock, &released);
    CHECK(n == 2 && steps[1].rightmove == 127 && clock == 2000);
    n = PlayerMove_Drain(&c, &clock, steps);
    CHECK(n == 2 && clock == 2070 && TotalStepMsec(steps, n, 2000) == 70);
    CHECK(steps[0].serverTime == 2030 && steps[0].rightmove == 127 && steps[1].forwardmove == 127);
    CHECK(!PlayerMove_Drain(&c, &clock, steps) && clock == 2070);

    if (failures) {
        fprintf(stderr, "%d failure(s)\n", failures);
        return 1;
    }
    return 0;
}
