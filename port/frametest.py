#!/usr/bin/env python3
"""Run Com_Frame's limiter with a virtual clock, including the real command guard."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
common = (root / "code/qcommon/common.c").read_text()
start = common.index("    minMsec = 1;", common.index("void Com_Frame( void ) {"))
end = common.index("#ifndef DEDICATED", common.index("com_renderFrame = deadlineUs", start))
client = (root / "code/client/cl_input.cpp").read_text()
grid = client.index("static int CL_CmdGrid(")
due = client.index("\n}", client.index("qboolean CL_CmdDueAfterDrift(", grid)) + 2
wait = common.index("static void Com_FrameWait(")
waitEnd = common.index("\n}", wait) + 2
program = r"""
#include <algorithm>
#include <cassert>
#include <cstdio>
#include <numeric>
#include "cl_hudtimer.h"
struct Cvar { int integer; };
Cvar zero, focus, minimized, cap, slow;
Cvar *com_timedemo=&zero, *com_dedicated=&zero, *com_unfocused=&focus, *com_minimized=&minimized;
Cvar *com_maxfps=&cap, *com_maxfpsUnfocused=&slow, *com_maxfpsMinimized=&slow;
long long clockUs, com_timedemoWaitUsec, command;
int commandMsec = 10;
int SV_FrameMsec() { return 0; }
int CL_CmdClock(long long *out) { *out = command; return commandMsec; }
long long Sys_Microseconds() { return clockUs; }
long long Com_Microseconds() { return clockUs; }
void Com_FrameWait(long long deadline, long long) { clockUs = std::max(clockUs, deadline); }

using qboolean = bool;
constexpr int CMD_MASK = 0;
struct { int cmdNumber; struct { int serverTime; } cmds[1]; } cl;
struct { bool demoplaying; } clc;
int cmd_interval, cmd_subStep, serverTime;
bool cmd_aimEyePending;
int CL_CmdServerTime() { return serverTime; }
""" + client[grid:due] + r"""

namespace poll {
Cvar server, busy, dedicated;
Cvar *com_sv_running=&server, *com_busyWait=&busy, *com_dedicated=&dedicated;
int now, calls, last, sends, jump;
int SV_SendQueuedPackets() { ++sends; return 10; }
long long Sys_Microseconds() {
    if (now == jump) now += 40;
    return now++;
}
void NET_SleepUs(long long us) {
    assert(us >= 0);
    ++calls;
    last = now;
    now += us;
}
""" + common[wait:waitEnd] + r"""
void test() {
    for (int mode = 0; mode < 4; ++mode) {
        server.integer = mode == 1;
        busy.integer = mode == 2;
        dedicated.integer = mode == 3;
        for (jump = 0; jump <= 33; ++jump) {
            now = calls = sends = 0;
            Com_FrameWait(32, 32);
            assert(calls && now > 32);
            assert(sends == (server.integer ? calls : 0));
            // A preemption between polls must not end the wait on a skipped check.
            if (jump < 32) assert(last >= 32 || last == jump);
#if defined(__APPLE__) && !defined(DEDICATED)
            if (!mode && jump == 33) {
                assert(calls <= 6 && last >= 32);
                continue;
            }
#endif
            if (jump == 33) assert(calls == 17);
        }
    }
    puts("Socket polling, clock jumps, local server, busy wait and dedicated mode passed");
}
}

struct Loop {
    long long nextFrameUs, frameStartUs, frameGuardUs;
    bool com_renderFrame;
    void tick(bool newlyDue = false, int workUs = 200) {
        int com_frameTime = clockUs / 1000, minMsec, maxfps, cmdMsec;
        long long periodUs, deadlineUs, nowUs, pollUs, renderUs, cmdUs, us, waitStartUsec;
        bool com_cmdClock;
        clockUs += workUs;
""" + common[start:end] + r"""
        assert(clockUs <= command || (newlyDue && clockUs == command + workUs));
        if (clockUs >= command) command += commandMsec * 1000;
    }
};

int main() {
    poll::test();
    // An isolated hitch should not hold an uncapped client for an extra
    // frame after the work returns to normal. Keep the next command on time.
    for (int cost : {120, 170, 250, 375}) {
        cap.integer = 0;
        command = 1008000;
        clockUs = command - 3 * cost;
        Loop loop{clockUs, clockUs, 950, true};
        loop.tick(false, cost);
        assert(clockUs == command - 2 * cost);
        assert(loop.frameGuardUs >= cost && loop.frameGuardUs <= cost + cost / 8);
        loop.tick(false, cost);
        if (clockUs < 1008000) loop.tick(false, cost);
        assert(clockUs == 1008000 && command == 1018000);
    }
    puts("Uncapped command alignment after a single slow frame passed");

    // With one draw left, share the spare time across the two intervals.
    // The command must still come on its original tick, including odd slack.
    for (int cost : {120, 170, 350, 650, 1000}) {
        for (int slack = 0; slack <= cost; ++slack) {
            cap.integer = 0;
            const long long due = command = 1008000;
            clockUs = due - 2 * cost - slack;
            Loop loop{clockUs, clockUs, cost, true};
            loop.tick(false, cost);
            const int share = slack < cost ? slack / 2 : 0;
            assert(loop.com_renderFrame && clockUs == due - cost - slack + share);
            loop.tick(false, cost);
            if (slack == cost) loop.tick(false, cost);
            assert(clockUs == due && command == due + 10000);
        }
    }
    // A changed workload must not push back sampling before the next draw.
    for (int prior : {0, 150, 550}) {
        cap.integer = 0;
        command = 1008000;
        clockUs = command - 950;
        Loop loop{clockUs, clockUs, prior, true};
        loop.tick(false, 350);
        assert(clockUs == command - 600);
    }
    puts("Uncapped waits, guard thresholds and command deadlines passed");

    for (int fps : {125, 50, 25}) {
        cap.integer = fps;
        Loop loop{1000000, 1000000, 0, true};
        clockUs = 1000000;
        command = clockUs + 10000;
        HudTimer message;
        message.Start(1000, 4000);
        int draws = 0, moves = 0;
        while (clockUs < 2000000) {
            loop.tick();
            if (loop.com_renderFrame) {
                ++draws;
                assert(message.Remaining(clockUs / 1000) == 5000 - clockUs / 1000);
            } else ++moves;
        }
        assert(draws == fps && moves == (fps == 125 ? 75 : 100 - fps));
        assert(command == 2010000 && message.Remaining(2000) == 3000);
        printf("%d draws, %d command-only, 1000 ms elapsed\n", draws, moves);
    }

    // A +1 correction after the send check can bring either grid point due.
    // Defer that draw and verify the next tick does both jobs at the same cap.
    cl.cmds[0].serverTime = 1000;
    for (int fps : {0, 50, 125, 480}) for (int step : {8, 9, 10, 11}) {
        for (int split : {0, step / 2, step - step / 2}) {
            cmd_interval = step;
            cmd_subStep = split;
            serverTime = 1000 + (split ? split : step) - 1;
            assert(!CL_CmdDueAfterDrift());
            ++serverTime;
            assert(CL_CmdDueAfterDrift());
            cap.integer = fps;
            clockUs = command = 1000000;
            Loop pending{clockUs, clockUs, 0, false};
            pending.tick(true);
            assert(pending.com_renderFrame && clockUs == 1000200 && command == 1010000);
            cmd_aimEyePending = true;
            assert(!CL_CmdDueAfterDrift());
            cmd_aimEyePending = false;
            cmd_interval = 0;
            assert(!CL_CmdDueAfterDrift());
        }
    }
    puts("48 drift, sub-grid, pending-click and cap combinations passed");

    int cases = 0;
    for (int background : {10, 30}) for (int fps : {125, 480, 0}) for (bool mini : {false, true}) {
        const int period = fps ? (1000000 + fps - 1) / fps : 0;
        const int old = (1000000 + background - 1) / background;
        for (int phase = 1000; phase < old; phase += 1000) {
            cap.integer = fps;
            slow.integer = background;
            focus.integer = !mini;
            minimized.integer = mini;
            clockUs = 1000000;
            command = clockUs + phase;
            Loop loop{clockUs, clockUs, 0, true};
            loop.tick();
            assert(!loop.com_renderFrame && clockUs == 1000000 + phase);
            focus.integer = minimized.integer = 0;
            const long long regained = clockUs;
            do { loop.tick(); } while (!loop.com_renderFrame);
            assert(clockUs <= regained + 200 + period + 1000);
            // Neither a burst nor a skipped command after resuming.
            const auto first = clockUs;
            do { loop.tick(); } while (!loop.com_renderFrame);
            assert(clockUs - first >= period - 1000);
            assert(command == regained + 10000 * (1 + (clockUs - regained) / 10000));
            ++cases;
        }
    }
    printf("%d focus/restore transitions passed\n", cases);

    // Sweep a full alignment cycle at 480 FPS. Heavier draws must still
    // wait for a nearby command instead of running past its deadline.
    cap.integer = 480;
    constexpr int frameUs = 2084;
    for (int step : {8, 10}) {
        commandMsec = step;
        const int interval = step * 1000;
        const int cycle = std::lcm(frameUs, interval);
        clockUs = 1000000;
        command = clockUs + interval;
        const auto end = clockUs + cycle;
        Loop loop{clockUs, clockUs, 0, true};
        int draws = 0;
        while (clockUs < end) {
            loop.tick(false, loop.com_renderFrame ? 750 : 90);
            if (loop.com_renderFrame) ++draws;
        }
        assert(clockUs == end && command == end + interval);
        assert(draws == cycle / frameUs);
        printf("480 FPS, %d Hz: %d draws, %d on-time commands\n", 1000 / step, draws, cycle / interval);
    }
}
"""
with tempfile.TemporaryDirectory() as tmp:
    binary = Path(tmp) / "frame"
    subprocess.run(["clang++", "-std=c++17", "-O2", "-I", str(root / "code/client"),
                    "-x", "c++", "-", "-o", str(binary)], input=program, text=True, check=True)
    subprocess.run([binary], check=True)
