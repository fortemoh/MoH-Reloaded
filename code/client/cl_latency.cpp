/*
===========================================================================
Copyright (C) 2026 the OpenMoHAA Metal port contributors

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
// cl_latency.cpp -- cl_latencyStats: how long mouse input takes to reach the screen.
//
// Every frame whose usercmd took in new mouse movement (CL_MouseMove) is followed through these times:
//   event    AppKit NSEvent.timestamp or GCMouse handler execution (neither measures physical actuation)
//   pump     start of the first and last contributing pumps, plus the drain time for raw motion
//   commit   CPU time just before scene submission, after any uploads
//   GPU done scene command buffer end, including the final pass only on an immediate present.
//            A late final pass has separate commit and GPU times.
//   present  when the first frame at or after it was shown on screen (Core Animation's presentedTime: the
//            display swap that starts showing it). A frame that skipped its present (no drawable ready) or was
//            replaced before the compositor took it shows its input only with a later frame, so that frame's
//            present time counts: the moment the input really became visible.
// And by time on screen: the age of the newest mouse event in the image on screen (since the event or handler timestamp), sampled
// every 10 us from one present to the next while newer input exists (the mouse moves): what a continuous movement
// looks like on the display. Unlike the per-frame times it includes how long each image stays up, so it shows what
// presenting more often gains.
// GL1 can't report these times; there the probe ends when EndFrame returns (after glFinish and SwapBuffers),
// a lower bound. All times are microseconds on the mach_absolute_time clock (Core Animation's host time).
// Percentiles come from 10 us histograms: printed every cl_latencyStatsFrames input frames, and for the whole
// run when the probe is turned off or the client shuts down. cl_latencyStats 2 also prints every frame the
// renderer reports, with its raw times (to check them against Instruments' display trace). The probe only reads
// clocks: frame pacing and usercmd timing don't change.

#include "client.h"
#include <time.h>

#define LAT_BIN_USEC	10
#define LAT_BINS		4000		// 0..40 ms; the last bin also takes everything longer
#define LAT_STALE_USEC	1000000		// longer waits are loads or restarts, not latency: not sampled
#define LAT_RING		256			// power of two

enum {
	LAT_EVENT_PUMP,		// newest event -> pump
	LAT_OLDEST_PUMP,	// oldest event -> first pump
	LAT_RAW_DRAIN,		// newest raw handler -> drain
	LAT_FIRST_PRESENT,	// first contributing pump -> present
	LAT_PUMP_COMMIT,	// pump -> commit
	LAT_PUMP_GPU,		// last pump -> scene GPU done
	LAT_PUMP_LATE_GPU,	// last pump -> separate final pass done
	LAT_PUMP_PRESENT,	// pump -> present (GL1: EndFrame return)
	LAT_EVENT_PRESENT,	// newest event -> present (GL1: EndFrame return)
	LAT_EVENT_SCREEN,	// the newest event's age on screen, by time (10 us samples; not GL1)
	LAT_PRESENT_GAP,	// between distinct positive presentation timestamps, including frames without input
	LAT_NUM
};

typedef struct {
	unsigned int	count;
	unsigned int	bins[LAT_BINS];
} latHistogram_t;

typedef struct {
	latHistogram_t	hist[LAT_NUM];
	int				frames;			// frames with mouse input
	int				shownOwn;		// ... whose input became visible with their own frame
	int				shownLater;		// ... with a later frame
	int				skipped, noTimestamp;	// input frames without a final pass or a positive presentation time
	int				lost;			// the renderer never reported the frame
	int				stale;			// their input waited too long to be shown (loads, restarts)
	int				reports, late;	// all renderer reports and those with a separate final pass
	int				distinct;		// several callbacks can report the same presentation time
	long long		firstPresent, lastPresent;
	int				presented;		// frames (with or without input) that were presented
	int				neverShown;		// ... without a usable timestamp
	int				pumps, rawPumps, appKitPumps, merged;
	int				afterPump, invalidPresent;
} latStats_t;

typedef struct {
	int			tag;
	long long	firstPump, pump;			// 0 = no input
	long long	rawDrain;
	int			pumps, rawPumps, appKitPumps;
	long long	eventOldest, eventNewest;	// 0 = unknown
} latInput_t;

static cvar_t		*cl_latencyStats;
static cvar_t		*cl_latencyStatsFrames;

static qboolean		lat_on;
static qboolean		lat_rendererTimes;		// the renderer reports commit, GPU and present times
static long long	lat_started;			// ignore outstanding reports from a previous run
static long long	lat_pump;				// when the current event pump started
static latInput_t	lat_pending;			// input in cl.mouseDx, not yet in a usercmd
static latInput_t	lat_frame;				// input in this frame's usercmd
static int			lat_endFrameTag;		// tag of the frame in EndFrame, 0 = no input
static int			lat_nextTag;
static latInput_t	lat_tagged[LAT_RING];	// tagged frames waiting for the renderer's report, by tag
static latInput_t	lat_waiting[LAT_RING];	// reported frames waiting for a frame that is shown
static int			lat_numWaiting;
static latStats_t	lat_window, lat_total;
static long long	lat_screenSince;		// the last present, 0 = none yet
static long long	lat_screenEvent;		// the newest event in the image on screen since then
static long long	lat_newestEvent;		// the newest event used by a mouse move

/*
==================
CL_LatencyClock
==================
*/
static long long CL_LatencyClock( void ) {
#ifdef __APPLE__
	// the clock of NSEvent timestamps and Core Animation's presentedTime
	return (long long)( clock_gettime_nsec_np( CLOCK_UPTIME_RAW ) / 1000 );
#else
	struct timespec ts;

	clock_gettime( CLOCK_MONOTONIC, &ts );
	return (long long)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
#endif
}

/*
==================
CL_LatencySample
==================
*/
static void CL_LatencySample( int metric, long long usec ) {
	int bin;

	if ( usec < 0 ) {
		return;		// a handler may run between pump start and the raw drain
	}
	bin = (int)( usec / LAT_BIN_USEC );
	if ( bin >= LAT_BINS ) {
		bin = LAT_BINS - 1;
	}
	lat_window.hist[metric].bins[bin]++;
	lat_window.hist[metric].count++;
	lat_total.hist[metric].bins[bin]++;
	lat_total.hist[metric].count++;
}

#define LAT_ADD( field, n ) ( lat_window.field += (n), lat_total.field += (n) )
#define LAT_COUNT( field ) LAT_ADD( field, 1 )

/*
==================
CL_LatencyInput

An input frame's own times are known (GL1: 'done' = EndFrame returned).
==================
*/
static void CL_LatencyInput( const latInput_t *in, long long commit, long long gpuDone,
							 long long lateGpuDone, long long done ) {
	LAT_ADD( pumps, in->pumps );
	LAT_ADD( rawPumps, in->rawPumps );
	LAT_ADD( appKitPumps, in->appKitPumps );
	if ( in->pumps > 1 ) {
		LAT_COUNT( merged );
	}
	if ( in->eventNewest ) {
		CL_LatencySample( LAT_EVENT_PUMP, in->pump - in->eventNewest );
		if ( in->eventNewest > in->pump ) {
			LAT_COUNT( afterPump );
		}
		if ( in->rawDrain ) {
			CL_LatencySample( LAT_RAW_DRAIN, in->rawDrain - in->eventNewest );
		}
	}
	if ( in->eventOldest ) {
		CL_LatencySample( LAT_OLDEST_PUMP, in->firstPump - in->eventOldest );
	}
	if ( commit ) {
		CL_LatencySample( LAT_PUMP_COMMIT, commit - in->pump );
	}
	if ( gpuDone && gpuDone >= commit ) {
		CL_LatencySample( LAT_PUMP_GPU, gpuDone - in->pump );
	}
	if ( lateGpuDone ) {
		CL_LatencySample( LAT_PUMP_LATE_GPU, lateGpuDone - in->pump );
	}
	if ( done ) {
		CL_LatencySample( LAT_PUMP_PRESENT, done - in->pump );
		if ( in->eventNewest ) {
			CL_LatencySample( LAT_EVENT_PRESENT, done - in->eventNewest );
		}
	}
	LAT_COUNT( frames );
}

/*
==================
CL_LatencyShown

An input frame's input became visible at 'shown'.
==================
*/
static void CL_LatencyShown( const latInput_t *in, long long shown, qboolean own ) {
	if ( shown < in->pump || shown < in->eventNewest || shown - in->firstPump > LAT_STALE_USEC ) {
		LAT_COUNT( stale );
		return;
	}

	CL_LatencySample( LAT_FIRST_PRESENT, shown - in->firstPump );
	CL_LatencySample( LAT_PUMP_PRESENT, shown - in->pump );
	if ( in->eventNewest ) {
		CL_LatencySample( LAT_EVENT_PRESENT, shown - in->eventNewest );
	}
	if ( own ) {
		LAT_COUNT( shownOwn );
	} else {
		LAT_COUNT( shownLater );
	}
}

// Count all renderer reports independently of mouse input. A timestamp is
// compositor feedback, not a count of full monitor refreshes.
static void CL_LatencyDelivery( latStats_t *s, long long present, long long lateCommit ) {
	s->reports++;
	if ( lateCommit ) {
		s->late++;
	}
	if ( !present ) {
		return;
	}
	s->presented++;
	if ( present < 0 ) {
		s->neverShown++;
	} else if ( present != s->lastPresent ) {
		if ( !s->distinct ) {
			s->firstPresent = present;
		}
		s->lastPresent = present;
		s->distinct++;
	}
}

/*
==================
CL_LatencyPercentile

In ms (the middle of the 10 us bin); -1 when it falls into the last bin.
==================
*/
static float CL_LatencyPercentile( const latHistogram_t *h, float p ) {
	unsigned int rank, sum;
	int i;

	rank = (unsigned int)ceil( p * h->count );
	if ( rank < 1 ) {
		rank = 1;
	}

	sum = 0;
	for ( i = 0; i < LAT_BINS - 1; i++ ) {
		sum += h->bins[i];
		if ( sum >= rank ) {
			return ( i + 0.5f ) * LAT_BIN_USEC / 1000.0f;
		}
	}
	return -1;
}

/*
==================
CL_LatencyPrint
==================
*/
static void CL_LatencyPrint( const latStats_t *s, const char *what ) {
	static const char *labels[2][LAT_NUM] = {
		{ "newest event -> last pump", "oldest event -> first pump", "raw handler -> drain", NULL, NULL, NULL, NULL,
		  "last pump -> EndFrame return", "newest event -> EndFrame return", NULL },
		{ "newest event -> last pump", "oldest event -> first pump", "raw handler -> drain", "first pump -> present",
		  "last pump -> scene commit", "last pump -> scene GPU end", "last pump -> late final GPU end",
		  "last pump -> present", "newest event -> present", "input age on screen (by time)", "presentation gap" }
	};
	static const float p[3] = { 0.50f, 0.95f, 0.99f };
	qboolean presentTimes = qtrue;
	int i, j;

	if ( lat_rendererTimes && ( !s->presented || s->neverShown * 2 > s->presented || s->invalidPresent ) ) {
		// seen in fullscreen with vsync off, where Instruments shows those frames on the display
		Com_Printf( "cl_latencyStats, %s: %d frames with mouse input; %d lost. %d of %d presents without a usable time "
			"(%d missing or out of order), present metrics suppressed\n",
			what, s->frames, s->lost, s->neverShown, s->presented, s->invalidPresent );
		presentTimes = qfalse;
	} else if ( lat_rendererTimes ) {
		Com_Printf( "cl_latencyStats, %s: %d frames with mouse input, %d shown by their own frame, %d by a later one; %d lost, %d stale\n",
			what, s->frames, s->shownOwn, s->shownLater, s->lost, s->stale );
		Com_Printf( "  input frames without a final pass %d, submitted without a presentation timestamp %d\n",
			s->skipped, s->noTimestamp );
	} else {
		Com_Printf( "cl_latencyStats, %s: %d frames with mouse input. The renderer reports no GPU or present times: "
			"lower bounds, ending when EndFrame returned (GL1: after glFinish and SwapBuffers)\n",
			what, s->frames );
	}
	if ( lat_rendererTimes ) {
		Com_Printf( "  delivery: %d reports, %d skipped, %d late, %d without a usable time, %d distinct times",
			s->reports, s->reports - s->presented, s->late, s->neverShown, s->distinct );
		if ( presentTimes && s->lastPresent > s->firstPresent ) {
			Com_Printf( " (%.1f/s)", 1e6 * ( s->distinct - 1 ) / ( s->lastPresent - s->firstPresent ) );
		}
		Com_Printf( "\n" );
	}
	Com_Printf( "  %d pumps (%d with AppKit event time, %d with GCMouse handler time), %d merged frames, "
		"%d newest events after pump start (negative deltas omitted)\n",
		s->pumps, s->appKitPumps, s->rawPumps, s->merged, s->afterPump );
	Com_Printf( "  %-32s %7s %7s %7s %9s\n", "ms", "p50", "p95", "p99", "samples" );

	for ( i = 0; i < LAT_NUM; i++ ) {
		const char *label = labels[lat_rendererTimes ? 1 : 0][i];

		if ( !label || !s->hist[i].count ) {
			continue;
		}
		if ( !presentTimes && ( i == LAT_FIRST_PRESENT || i == LAT_PUMP_PRESENT || i == LAT_EVENT_PRESENT || i == LAT_EVENT_SCREEN || i == LAT_PRESENT_GAP ) ) {
			continue;
		}

		Com_Printf( "  %-32s", label );
		for ( j = 0; j < 3; j++ ) {
			float ms = CL_LatencyPercentile( &s->hist[i], p[j] );

			if ( ms < 0 ) {
				Com_Printf( " %7s", ">40" );
			} else {
				Com_Printf( " %7.2f", ms );
			}
		}
		Com_Printf( " %9u\n", s->hist[i].count );
	}
}

/*
==================
CL_LatencyReset
==================
*/
static void CL_LatencyReset( void ) {
	lat_started = CL_LatencyClock();
	lat_pump = 0;
	lat_pending = {};
	lat_frame = {};
	lat_endFrameTag = 0;
	Com_Memset( lat_tagged, 0, sizeof( lat_tagged ) );
	lat_numWaiting = 0;
	lat_screenSince = lat_screenEvent = lat_newestEvent = 0;
	Com_Memset( &lat_window, 0, sizeof( lat_window ) );
	Com_Memset( &lat_total, 0, sizeof( lat_total ) );
}

/*
==================
CL_LatencyStop

Prints the whole run.
==================
*/
static void CL_LatencyStop( void ) {
	if ( lat_window.frames && lat_window.frames != lat_total.frames ) {
		CL_LatencyPrint( &lat_window, va( "last %d", lat_window.frames ) );
	}
	int pending = 0;
	for ( int i = 0; i < LAT_RING; ++i ) {
		pending += lat_tagged[i].tag != 0;
	}
	if ( lat_total.frames || lat_total.reports || pending ) {
		CL_LatencyPrint( &lat_total, "whole run" );
		if ( pending || lat_numWaiting ) {
			Com_Printf( "  pending input frames: %d awaiting a renderer report, %d awaiting presentation\n",
				pending, lat_numWaiting );
		}
	} else {
		Com_Printf( "cl_latencyStats: no frames with mouse input\n" );
	}

#ifdef __APPLE__
	Sys_MouseEventMonitor( qfalse );
#endif
	CL_LatencyReset();
	lat_on = qfalse;
}

/*
==================
CL_LatencyInit
==================
*/
void CL_LatencyInit( void ) {
	cl_latencyStats = Cvar_Get( "cl_latencyStats", "0", CVAR_TEMP );
	cl_latencyStatsFrames = Cvar_Get( "cl_latencyStatsFrames", "1000", CVAR_TEMP );
}

/*
==================
CL_LatencyShutdown
==================
*/
void CL_LatencyShutdown( void ) {
	if ( lat_on ) {
		CL_LatencyStop();
	}
}

/*
==================
CL_LatencyPump

IN_ProcessEvents is about to pump the events: this frame's input sample.
==================
*/
void CL_LatencyPump( void ) {
	if ( !lat_on ) {
		return;
	}

	lat_pump = CL_LatencyClock();
#ifdef __APPLE__
	// drop events dispatched outside the input pump
	Sys_TakeMouseEventTimes( NULL, NULL, NULL );
#endif
}

/*
==================
CL_LatencyMouseEvent

A mouse delta went into cl.mouseDx.
==================
*/
void CL_LatencyMouseEvent( void ) {
	long long oldest = 0, newest = 0, drain = 0;

	if ( !lat_on || !lat_pump || lat_pending.pump == lat_pump ) {
		return;		// the probe is off, or this pump was seen already
	}

#ifdef __APPLE__
	Sys_TakeMouseEventTimes( &oldest, &newest, &drain );
#endif
	if ( !lat_pending.pump ) {
		lat_pending.firstPump = lat_pump;
	}
	lat_pending.pumps++;
	if ( drain ) {
		lat_pending.rawPumps++;
	} else if ( newest ) {
		lat_pending.appKitPumps++;
	}
	if ( oldest && ( !lat_pending.eventOldest || oldest < lat_pending.eventOldest ) ) {
		lat_pending.eventOldest = oldest;
	}
	if ( newest && newest >= lat_pending.eventNewest ) {
		lat_pending.eventNewest = newest;
		lat_pending.rawDrain = drain;
	}
	lat_pending.pump = lat_pump;
}

/*
==================
CL_LatencyMouseMove

The mouse movement in cl.mouseDx went into the usercmd and the view angles.
==================
*/
void CL_LatencyMouseMove( void ) {
	if ( !lat_pending.pump ) {
		return;
	}

	if ( lat_frame.pump ) {
		lat_pending.firstPump = lat_frame.firstPump;
		lat_pending.pumps += lat_frame.pumps;
		lat_pending.rawPumps += lat_frame.rawPumps;
		lat_pending.appKitPumps += lat_frame.appKitPumps;
		if ( lat_frame.eventOldest && ( !lat_pending.eventOldest || lat_frame.eventOldest < lat_pending.eventOldest ) ) {
			lat_pending.eventOldest = lat_frame.eventOldest;
		}
		if ( lat_frame.eventNewest > lat_pending.eventNewest ) {
			lat_pending.eventNewest = lat_frame.eventNewest;
			lat_pending.rawDrain = lat_frame.rawDrain;
		}
	}
	if ( lat_pending.eventNewest > lat_newestEvent ) {
		lat_newestEvent = lat_pending.eventNewest;
	}
	lat_frame = lat_pending;
	lat_pending = {};
}

/*
==================
CL_LatencyBeforeEndFrame
==================
*/
void CL_LatencyBeforeEndFrame( void ) {
	qboolean rendererTimes;

	if ( !cl_latencyStats ) {
		return;
	}

	if ( !!cl_latencyStats->integer != lat_on ) {
		if ( lat_on ) {
			CL_LatencyStop();
		} else {
			CL_LatencyReset();
#ifdef __APPLE__
			Sys_MouseEventMonitor( qtrue );
#endif
			lat_rendererTimes = re.LatencyTag && re.LatencyPoll;
			lat_on = qtrue;
			Com_Printf( "cl_latencyStats settings: com_maxfps %d cl_movefps %d m_filter %d in_mouse %d in_mouseRaw %d\n",
				Cvar_VariableIntegerValue( "com_maxfps" ), cl_movefps->integer, m_filter->integer,
				Cvar_VariableIntegerValue( "in_mouse" ), Cvar_VariableIntegerValue( "in_mouseRaw" ) );
		}
	}

	if ( !lat_on ) {
		return;
	}

	rendererTimes = re.LatencyTag && re.LatencyPoll;
	if ( rendererTimes != lat_rendererTimes ) {
		// another renderer: its numbers mean something else
		if ( lat_total.frames ) {
			CL_LatencyPrint( &lat_total, "until the renderer changed" );
		}
		CL_LatencyReset();
		lat_rendererTimes = rendererTimes;
	}

	// Opposing events can sum to zero without reaching CL_LatencyMouseMove.
	// Keep any sample the next command or smoothing pass can still use.
	if ( lat_pending.pump && !cl.mouseDx[0] && !cl.mouseDx[1] && !cl.mouseDy[0] && !cl.mouseDy[1] ) {
		lat_pending = {};
	}

	lat_endFrameTag = 0;
	if ( lat_frame.pump ) {
		latInput_t *in;

		if ( ++lat_nextTag <= 0 ) {
			lat_nextTag = 1;
		}
		in = &lat_tagged[lat_nextTag & ( LAT_RING - 1 )];
		if ( in->tag ) {
			LAT_COUNT( lost );	// the renderer never reported it
		}
		*in = lat_frame;
		in->tag = lat_nextTag;
		lat_endFrameTag = lat_nextTag;
		if ( cl_latencyStats->integer == 2 ) {
			Com_Printf( "cl_latencyStats input: tag %d firstPump %lld lastPump %lld pumps %d oldest %lld newest %lld rawDrain %lld\n",
				in->tag, in->firstPump, in->pump, in->pumps, in->eventOldest, in->eventNewest, in->rawDrain );
		}
		lat_frame = {};
	}

	if ( lat_rendererTimes ) {
		re.LatencyTag( lat_endFrameTag );
	}
}

// A late poll can see motion that happened after the presentation it reports.
// Start at the first 10 us tick with a newer event actually waiting.
static long long CL_LatencyFirstScreenSample( long long present ) {
	long long first = present;
	auto consider = [&]( const latInput_t &in ) {
		long long event = in.eventOldest > lat_screenEvent ? in.eventOldest : in.eventNewest;
		if ( event > lat_screenEvent && event < first ) {
			first = event;
		}
	};

	consider( lat_pending );
	for ( int i = 0; i < lat_numWaiting; i++ ) {
		consider( lat_waiting[i] );
	}
	// Reports arrive in order. Only the most recent tags are still outstanding.
	for ( int i = 0; i < LAT_RING; i++ ) {
		const latInput_t &in = lat_tagged[( lat_nextTag - i ) & ( LAT_RING - 1 )];
		if ( !in.tag ) {
			break;
		}
		consider( in );
	}
	if ( first <= lat_screenSince ) {
		return lat_screenSince;
	}
	return lat_screenSince + ( first - lat_screenSince + LAT_BIN_USEC - 1 ) / LAT_BIN_USEC * LAT_BIN_USEC;
}

/*
==================
CL_LatencyAfterEndFrame
==================
*/
void CL_LatencyAfterEndFrame( void ) {
	int i;
	refLatency_t times;

	if ( !lat_on ) {
		return;
	}

	if ( !lat_rendererTimes ) {
		if ( lat_endFrameTag ) {
			latInput_t *in = &lat_tagged[lat_endFrameTag & ( LAT_RING - 1 )];

			CL_LatencyInput( in, 0, 0, 0, CL_LatencyClock() );
			in->tag = 0;
		}
	} else {
		// finished frames, in frame order
		while ( re.LatencyPoll( &times ) ) {
			int tag = times.tag;
			long long present = times.presentUsec;

			if ( times.commitUsec < lat_started ) {
				continue;
			}
			if ( present == -2 || ( present > 0 && ( present < times.commitUsec
				|| present < times.lateCommitUsec || present < lat_screenSince ) ) ) {
				LAT_COUNT( invalidPresent );
				present = -2;
			}
			if ( cl_latencyStats->integer == 2 ) {
				Com_Printf( "cl_latencyStats frame: tag %d commit %lld gpu %lld present %lld lateCommit %lld lateGpu %lld drawable %llu\n",
					tag, times.commitUsec, times.gpuDoneUsec, present, times.lateCommitUsec, times.lateGpuDoneUsec, times.drawableID );
			}
			if ( tag ) {
				latInput_t *in = &lat_tagged[tag & ( LAT_RING - 1 )];

				if ( in->tag == tag ) {
					if ( !present ) {
						LAT_COUNT( skipped );
					} else if ( present == -1 ) {
						LAT_COUNT( noTimestamp );
					}
					CL_LatencyInput( in, times.commitUsec, times.gpuDoneUsec,
						times.lateGpuDoneUsec >= times.lateCommitUsec ? times.lateGpuDoneUsec : 0, 0 );
					if ( lat_numWaiting < LAT_RING ) {
						lat_waiting[lat_numWaiting++] = *in;
					} else {
						LAT_COUNT( stale );	// nothing was shown for LAT_RING frames
					}
					in->tag = 0;
				}
			}

			CL_LatencyDelivery( &lat_window, present, times.lateCommitUsec );
			CL_LatencyDelivery( &lat_total, present, times.lateCommitUsec );
			if ( present > 0 ) {
				if ( lat_screenSince && present > lat_screenSince ) {
					CL_LatencySample( LAT_PRESENT_GAP, present - lat_screenSince );
				}
				// the image before this one was on screen until now, with its newest event's age growing
				// (not after the movement stopped: then nothing newer is missing from it)
				if ( lat_screenSince && lat_screenEvent
					&& ( lat_newestEvent > lat_screenEvent || lat_pending.eventNewest > lat_screenEvent )
					&& present - lat_screenEvent <= LAT_STALE_USEC ) {
					long long t;

					for ( t = CL_LatencyFirstScreenSample( present ); t < present; t += LAT_BIN_USEC ) {
						CL_LatencySample( LAT_EVENT_SCREEN, t - lat_screenEvent );
					}
				}
				lat_screenSince = present;

				// this frame shows the input of every frame still waiting
				for ( i = 0; i < lat_numWaiting; i++ ) {
					CL_LatencyShown( &lat_waiting[i], present, tag && lat_waiting[i].tag == tag );
					if ( lat_waiting[i].eventNewest > lat_screenEvent ) {
						lat_screenEvent = lat_waiting[i].eventNewest;
					}
				}
				lat_numWaiting = 0;
			}
		}
	}
	lat_endFrameTag = 0;

	if ( lat_window.frames >= cl_latencyStatsFrames->integer && cl_latencyStatsFrames->integer > 0 ) {
		CL_LatencyPrint( &lat_window, va( "last %d", lat_window.frames ) );
		Com_Memset( &lat_window, 0, sizeof( lat_window ) );
	}
}
