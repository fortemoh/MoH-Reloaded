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
// late: the age of the newest hops by a step, and the ping with it. So we
// make them ahead of cl.serverTime, or behind it, by what takes them as far
// from the edge as they can be. It is between when the last one went that
// was in time and the first one that was late.

#pragma once

#include <stdlib.h>

// times are cls.realtime less the update's serverTime, ms
typedef struct {
    int inTime; // when the last usercmd went that was in time
    int late;   // and the first one that was late
    int lead;   // how far ahead of cl.serverTime we make them
    int frame;  // how long our frames usually are
    int steady; // and for how many updates they have been
} frameEdge_t;

// For each update. step: from one usercmd to the next. frameMsec: our frame.
// move: how far cl.serverTime just moved. due: when it reached the newest
// usercmd's time that the update had. sent, missed: when that one went, and
// the first one that the update didn't have.
static inline void CL_LeaveFrameEdge(frameEdge_t *e, int step, int frameMsec, int move, int due, int sent, int missed)
{
    int off;

    // The clock moved: they stay. Whole steps are the same place, so always the
    // one near the clock: the server drops a usercmd that is ahead of its newest
    // frame, as ours far ahead of the clock are on a short line
    e->lead -= move;
    if (abs(e->lead) > step * 3 / 4) {
        e->lead += e->lead > 0 ? -step : step;
    }
    if (missed - sent >= 2 * step) {
        return; // a hitch, or they share packets (cl_maxpackets)
    }
    if (abs(sent - e->inTime) > 10 * step) {
        // the first update, or the server's time jumped
        e->inTime = sent;
        e->late   = missed;
    }

    // Always a little longer than a step, few of our frames come near the
    // edge: what we know of it gets old
    e->steady = abs(frameMsec - e->frame) <= 1 ? e->steady + 1 : 0;
    e->frame += (frameMsec > e->frame) - (frameMsec < e->frame);
    if (e->steady % 4 == 3 && frameMsec > step && 2 * frameMsec < 3 * step) {
        e->inTime--;
        e->late++;
    }

    // One went after the first late one and was in time (the line got
    // shorter), or before the last one in time and was late (it got longer,
    // or that one was lost). One update may be odd: closer by a quarter
    if (sent >= e->late) {
        e->late += 1 + (sent - e->late) / 4;
    } else if (sent > e->inTime) {
        e->inTime = sent;
    }
    if (missed <= e->inTime) {
        e->inTime -= 1 + (e->inTime - missed) / 4;
    } else if (missed < e->late) {
        e->late = missed;
    }

    // Due, a usercmd waits up to a frame until it goes: the edge belongs in
    // the middle of what is left of the step (nothing, with frames longer
    // than one: then only the newest are early). off: how far it is from
    // there, twice, to the nearest one
    due -= e->lead;
    off = (e->inTime - due) + (e->late - due) - ((e->frame > step ? e->frame : step) + e->frame - 1);
    off = (off % (2 * step) + 3 * step) % (2 * step) - step;
    if (abs(off) >= 2) {
        e->lead += off < 0 ? 1 : -1;
    }
}
