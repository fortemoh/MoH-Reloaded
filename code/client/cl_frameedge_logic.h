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

// cl_frameedge_logic.h -- keeps our usercmds away from the edge of the
// server's frames, kept free of engine state so it can be unit-tested
// (tests/test_frameedge.cpp). CL_AdjustTimeDelta applies it.
//
// Each of the server's frames takes the newest usercmd it has. When ours
// come right at the edge of a frame, one is in time for it and the next one
// late: the age of the newest hops by a step, and the ping with it. Well
// before the edge it waits for the frame, and a shot with it. So we make them
// ahead of cl.serverTime, or behind it, by what takes them to a little before
// the edge. It is between when the last one went that was in time and the
// first one that was late.

#pragma once

#include <stdlib.h>

#define FRAMEEDGE_SPARE 7   // how long before the edge they go, in half ms
#define FRAMEEDGE_CLOSE 4   // and on a calm line, if they don't wait for a frame of ours
#define FRAMEEDGE_CALM  200 // updates without a surprise: 10 seconds
#define FRAMEEDGE_OLD   600 // and until what we know of the edge gets old

// times are cls.realtime less the update's serverTime, ms
typedef struct {
    int inTime; // when the last usercmd went that was in time
    int late;   // and the first one that was late
    int lead;   // how far ahead of cl.serverTime we make them
    int frame;  // how long our frames usually are
    int steady; // and for how many updates they have been
    int calm;   // for how many updates the edge has been where we thought
} frameEdge_t;

// For each update. step: from one usercmd to the next. frameMsec: our frame.
// move: how far cl.serverTime just moved. due: when it reached the newest
// usercmd's time that the update had. sent, missed: when that one went, and
// the first one that the update didn't have.
static inline void CL_LeaveFrameEdge(frameEdge_t *e, int step, int frameMsec, int move, int due, int sent, int missed)
{
    // Whole steps are the same place, so never far from the clock. Hardly ahead
    // of it: the server drops a usercmd that is ahead of its newest frame
    const int most = step / 5, least = -step;
    int       off, spare;

    // the clock moved: they stay, unless that takes them too far from it
    if (e->lead - move <= most && e->lead - move >= least) {
        e->lead -= move;
    }
    if (missed - sent >= 2 * step) {
        return; // a hitch, or they share packets (cl_maxpackets)
    }
    if (abs(sent - e->inTime) > 10 * step) {
        // the first update, or the server's time jumped
        e->inTime = sent;
        e->late   = missed;
        e->calm   = 0;
    }

    // What we know of the edge gets old: the clocks run apart. Sooner with
    // frames always a little longer than a step, as few of them come near it
    e->steady = abs(frameMsec - e->frame) <= 1 ? e->steady + 1 : 0;
    e->frame += (frameMsec > e->frame) - (frameMsec < e->frame);
    if (++e->calm % FRAMEEDGE_OLD == 0 || (e->steady % 4 == 3 && frameMsec > step && 2 * frameMsec < 3 * step)) {
        e->inTime--;
        e->late++;
    }

    // One went after the first late one and was in time (the line got
    // shorter), or before the last one in time and was late (it got longer,
    // or that one was lost). One update may be odd: closer by a quarter
    if (sent >= e->late) {
        e->late += 1 + (sent - e->late) / 4;
        e->calm = 0;
    } else if (sent > e->inTime) {
        e->inTime = sent;
    }
    if (missed <= e->inTime) {
        e->inTime -= 1 + (e->inTime - missed) / 4;
        e->calm = 0;
    } else if (missed < e->late) {
        e->late = missed;
    }

    // Due, a usercmd waits up to a frame until it goes. The last ones go a
    // little before the edge, or as long as they can and the first ones still
    // aren't early (with frames longer than a step only the newest are). The
    // edge is in the middle of the two, on a calm line right before the late
    // one, and there they can go closer. off: how far they are from there, twice
    due += e->frame - 1 - e->lead;
    spare = (e->frame > step ? e->frame : step) - e->frame + 1;
    off   = e->inTime + e->late - 2 * due - (spare < FRAMEEDGE_SPARE ? spare : FRAMEEDGE_SPARE);
    if (e->calm >= FRAMEEDGE_CALM) {
        const int closer = 2 * (e->late - due) - (e->frame > 1 ? FRAMEEDGE_SPARE : FRAMEEDGE_CLOSE);

        off = off > closer ? off : closer;
    }

    // to the nearest one, a little with each update, or some usercmds would go
    // together or late. With frames longer than a step they do anyway
    off = (off % (2 * step) + 3 * step) % (2 * step) - step;
    if (e->lead - off / 2 > most) {
        off += 2 * step;
    } else if (e->lead - off / 2 < least) {
        off -= 2 * step;
    }
    if (abs(off) >= 2) {
        e->lead -= e->frame > step ? off / 2 : off > 0 ? 1 : -1;
    }
}
