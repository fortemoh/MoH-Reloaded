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

// Unit tests for keeping our usercmds a little before the edge of the server's
// frames (cl_frameedge_logic.h), on a small copy of the line: the client's
// clock and usercmds, the server's frames, and the updates back

#include "../cl_frameedge_logic.h"

#include <stdio.h>
#include <stdlib.h>

#define STEP    10
#define FRAME   50
#define PACKETS 64
#define UPDATES 1200 // a minute

static int g_failures;

static void expect(bool ok, const char *message, double fps, double up, double got)
{
    if (!ok) {
        fprintf(stderr, "FAIL: %s (%.0f fps, %.1f ms to the server: %.1f)\n", message, fps, up, got);
        g_failures++;
    }
}

struct line_t {
    double fps;
    double up;                // ms to the server
    double down   = 10.3;     // and back
    int    start  = 100003;   // the server's time, between two usercmds' times
    int    loss   = 0;        // % of our packets
    double longer = 0;        // ms, half of it each way, from a quarter of the time on
    double spike  = 0;        // ms, the same for every other 6 s
    bool   on     = true;     // or the usercmds right by cl.serverTime
};

struct result_t {
    int hops     = 0; // of the newest usercmd's age
    int lateHops = 0; // in the second half
    int lead     = 0; // the most they are ahead of cl.serverTime, or behind it
    int jump     = 0; // the most they move in one update, once the clock has settled
    int early    = 0; // and how many the server drops then: they are ahead of its newest frame
    int uneven   = 0; // and how many go together or two steps after the last one
    double wait  = 0; // for the server's frame, the newest one's, ms on average in the second half
};

static result_t play(line_t l)
{
    struct {
        int    time, sent;
        double at;
    } packets[PACKETS];

    frameEdge_t e = {0, 0, 0, 0, 0, 0};
    result_t    r;
    int         newest[4] = {0, 0, 0, 0}; // what each of the last frames took: their updates are on the way
    double      waited[4] = {0, 0, 0, 0};
    int         i, last, n = 0, updates = 0, frame = 0, realtime = 0, lastAge = 0;
    int         delta        = l.start - (int)l.down; // cl.serverTimeDelta at the first update
    int         drift        = 0;                     // cl.timeDrift
    bool        extrapolated = false, spiked = false;
    double      now          = 0;

    srand(1);
    last = delta - delta % STEP;
    while (updates < UPDATES) {
        const int was = realtime;

        now += 1000 / l.fps;
        realtime = (int)now;
        if (updates > UPDATES / 4) {
            l.up += l.longer / 2;
            l.down += l.longer / 2;
            l.longer = 0;
        }
        if (spiked != (updates / 120 % 2 == 1)) {
            spiked = !spiked;
            l.up += spiked ? l.spike / 2 : -l.spike / 2;
            l.down += spiked ? l.spike / 2 : -l.spike / 2;
        }

        // the server's frames up to now
        for (; frame * FRAME <= now; frame++) {
            newest[frame % 4] = 0;
            for (i = n > PACKETS ? n - PACKETS : 0; i < n; i++) {
                if (packets[i % PACKETS].at <= frame * FRAME) {
                    newest[frame % 4] = packets[i % PACKETS].time;
                    waited[frame % 4] = frame * FRAME - packets[i % PACKETS].at;
                }
            }
        }

        // the newest update that is here
        if (updates * FRAME + l.down <= now) {
            const int serverTime = l.start + updates * FRAME;
            const int time       = newest[updates % 4];
            const int age        = time ? serverTime - time : 0;
            const int made       = delta + e.lead;
            int       sent = 0, missed = was + STEP, move, moved;

            for (i = n - 1; i >= 0 && i > n - PACKETS; i--) {
                sent = packets[i % PACKETS].sent;
                if (packets[i % PACKETS].time <= time) {
                    break;
                }
                missed = sent;
            }
            // CL_AdjustTimeDelta
            drift += extrapolated ? -2 : 1;
            extrapolated = false;
            move         = drift < -2 ? drift + 2 : drift > 2 ? drift - 2 : 0;
            drift -= move;
            delta += move;
            if (time && l.on) {
                CL_LeaveFrameEdge(
                    &e, STEP, realtime - was, move, time - delta - serverTime, sent - serverTime, missed - serverTime
                );
            }
            if (lastAge && age != lastAge) {
                r.hops++;
                r.lateHops += updates > UPDATES / 2;
            }
            r.wait += updates >= UPDATES / 2 ? waited[updates % 4] / (UPDATES / 2) : 0;
            if (abs(e.lead) > r.lead) {
                r.lead = abs(e.lead);
            }
            // (a whole step is the same place)
            moved = abs(delta + e.lead - made) % STEP;
            moved = moved > STEP / 2 ? STEP - moved : moved;
            if (updates > 40 && moved > r.jump) {
                r.jump = moved;
            }
            lastAge = age;
            updates++;
        }

        // CL_SetCGameTime
        if (realtime + delta + drift >= l.start + (updates - 1) * FRAME - 5) {
            extrapolated = true;
        }
        // our usercmds, each in its own packet; a lost one's comes with the next (cl_packetdup)
        for (; realtime + delta + e.lead - last >= STEP; n++) {
            const int gap = n ? realtime - packets[(n - 1) % PACKETS].sent : STEP;

            r.uneven += updates > 40 && (gap < STEP / 2 || gap > STEP * 3 / 2);
            last += STEP;
            packets[n % PACKETS].time = last;
            packets[n % PACKETS].sent = realtime;
            packets[n % PACKETS].at   = rand() % 100 < l.loss ? 1e30 : now + l.up;
            if (last > l.start + (int)((now + l.up) / FRAME) * FRAME) {
                packets[n % PACKETS].at = 1e30;
                r.early += updates > 40;
            }
        }
    }
    return r;
}

static result_t play_without(line_t l)
{
    l.on = false;
    return play(l);
}

// steady frame rates that are enough for every usercmd to go in its own step
static void test_lines(double fps, int *jagged)
{
    double wait = 0, waitWithout = 0;

    for (int i = 0; i < 40; i++) {
        const line_t line = {fps, 10 + i * .25}; // every place in the step
        line_t       lossy = line, old = line;
        result_t     r = play(line), without = play_without(line);

        *jagged += without.lateHops > UPDATES / 10;
        wait += r.wait / 40;
        waitWithout += without.wait / 40;
        // (what it knows of the edge gets old, and it looks again: one late)
        expect(r.lateHops <= 2, "the age still hops", fps, line.up, r.lateHops);
        expect(r.lead <= STEP, "too far from cl.serverTime", fps, line.up, r.lead);
        expect(r.jump <= 1, "it jumps", fps, line.up, r.jump);
        expect(r.uneven <= without.uneven, "usercmds go together or late", fps, line.up, r.uneven);
        expect(!r.early, "the server drops usercmds", fps, line.up, r.early);

        // the line gets longer or shorter in the game
        for (int k = -12; k <= 12; k += 3) {
            line_t changed = line;

            changed.longer = k;
            r              = play(changed);
            expect(r.lateHops <= UPDATES / 150, "it hops after the line changed", fps, line.up, k);
            expect(r.jump <= 4, "it jumps when the line changes", fps, line.up, k);
        }
        // a lost packet looks late too, but it doesn't take us to the edge
        lossy.loss = 2;
        expect(
            play(lossy).hops <= play_without(lossy).hops + UPDATES / 20, "loss took it to the edge", fps, line.up, 0
        );
        // a server that has been up for three weeks
        old.start = 1814400003;
        expect(play(old).lateHops <= 2, "it hops on an old server", fps, line.up, 0);
    }
    // Close to the edge a usercmd hardly waits for the server's frame. Our
    // longer frames can't bring them as close
    expect(wait < (fps < 250 ? waitWithout * 1.5 : fps < 500 ? waitWithout : waitWithout * .75), "they wait long", fps, 0, wait);
}

// the age's hops on many lines, with it and without
static void count_hops(double fps, double spike, int *with, int *without)
{
    *with = *without = 0;
    for (int i = 0; i < 80; i++) {
        line_t   line = {fps, 10 + i * .14};
        result_t r;

        line.spike = spike ? spike + i * 1.3 : 0;
        r          = play(line);
        expect(r.lead <= STEP, "lag spikes add up", fps, line.up, r.lead);
        *with += r.hops;
        *without += play_without(line).hops;
    }
}

int main(void)
{
    static const double rates[] = {125, 144, 166.7, 200, 250, 500, 1000};
    int                 i, with, without, jagged = 0;

    for (double fps : rates) {
        test_lines(fps, &jagged);
    }
    expect(jagged > 40, "no line was jagged without it: the test tests nothing", 0, 0, jagged);

    // frames a little longer than a step, 4.5 to the server's: every other
    // usercmd is late on half of the lines without it
    count_hops(90, 0, &with, &without);
    expect(with < without * .3, "every other usercmd is late", 90, 0, with);
    // frames of 16 ms don't fit anywhere: no worse than without it
    count_hops(62.5, 0, &with, &without);
    expect(with <= without * 1.05, "it is worse than without it", 62.5, 0, with);
    // the age is even again after lag spikes
    count_hops(90, 7, &with, &without);
    expect(with < without * .3, "it is uneven after lag spikes", 90, 0, with);
    count_hops(125, 7, &with, &without);
    expect(with < without * .35, "it is uneven after lag spikes", 125, 0, with);
    // an update comes back before the next usercmd has gone, and our time is
    // close to the server's
    for (i = 0; i < 40; i++) {
        line_t   line = {i % 2 ? 125. : 1000., .5 + i * .1};
        result_t r;

        line.down = .8;
        r         = play(line);
        expect(r.lateHops <= 2, "it hops on a short line", line.fps, line.up, r.lateHops);
        expect(!r.early, "the server drops usercmds on a short line", line.fps, line.up, r.early);
    }

    {
        // the first update tells where the edge is, whichever of us has run
        // longer
        frameEdge_t older = {0, 0, 0, 0, 0, 0}, newer = {0, 0, 0, 0, 0, 0};

        CL_LeaveFrameEdge(&older, STEP, 1, 0, 90000, 90000, 90010);
        CL_LeaveFrameEdge(&newer, STEP, 1, 0, -90000, -90000, -89990);
        expect(older.inTime == 90000 && newer.inTime == -90000, "it doesn't know the edge", 0, 0, older.inTime);
    }
    {
        // a little before the edge they rest, on a calm line a little before
        // the first late one
        frameEdge_t e = {-97, -90, 0, 1, 0, 0}, calm = {-97, -90, 0, 1, 0, FRAMEEDGE_CALM};

        for (i = 0; i < 3; i++) {
            CL_LeaveFrameEdge(&e, STEP, 1, 0, -97, -97, -90);
            expect(!e.lead, "it doesn't rest", 0, 0, e.lead);
            CL_LeaveFrameEdge(&calm, STEP, 1, 0, -92, -97, -90);
            expect(!calm.lead, "it doesn't rest on a calm line", 0, 0, calm.lead);
        }
    }
    {
        // the clock moves: they stay, but never far from it, and hardly ahead
        // (usercmds that share packets, so that nothing else moves them)
        frameEdge_t e = {-100, -90, 0, 1, 0, 0};

        CL_LeaveFrameEdge(&e, STEP, 1, 3, -100, -100, -60);
        expect(e.lead == -3, "they moved with the clock", 0, 0, e.lead);
        for (i = 0; i < 80; i++) {
            CL_LeaveFrameEdge(&e, STEP, 1, i < 40 ? 2 : -2, -100, -100, -60);
            expect(e.lead >= -STEP && e.lead <= STEP / 5, "they stayed far from the clock", 0, 0, e.lead);
        }
    }
    {
        // What frames always a little longer than a step told of the edge gets
        // old, also when they go back and forth by a millisecond. Not when
        // they change more, nor when they are too long to fit at all
        frameEdge_t slow = {-100, -90, 0, 11, 0, 0}, slower = {-100, -90, 0, 16, 0, 0}, swings = {-100, -90, 0, 9, 0, 0};
        int         most = -99, least = 99;

        for (i = 0; i < 400; i++) {
            CL_LeaveFrameEdge(&slow, STEP, 11 + i % 2, 0, -84, -105, -86);
            CL_LeaveFrameEdge(&slower, STEP, 16, 0, -84, -105, -86);
            CL_LeaveFrameEdge(&swings, STEP, i % 12 < 4 ? 14 : 6, 0, -84, -105, -86);
            if (i > 40) {
                most  = swings.lead > most ? swings.lead : most;
                least = swings.lead < least ? swings.lead : least;
            }
        }
        expect(slow.inTime <= -105 && slow.late >= -86, "it is sure of an old edge", 0, 0, slow.inTime);
        expect(slower.inTime == -100 && slower.late == -90, "it forgets the edge", 0, 0, slower.inTime);
        expect(swings.inTime == -100 && swings.late == -90, "it forgets the edge", 0, 0, swings.inTime);
        // the place goes by their usual length, not by the last one's
        expect(most - least <= STEP / 2, "it follows every frame", 0, 0, most - least);
    }

    if (!g_failures) {
        printf("frame edge: all tests passed\n");
    }
    return g_failures ? 1 : 0;
}
