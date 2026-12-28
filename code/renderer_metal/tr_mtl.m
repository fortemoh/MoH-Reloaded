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
// tr_mtl.m -- Metal backend behind tr_mtl.h (Objective-C, ARC).
//
// Frame model: the scene is rendered into an offscreen color target + depth/stencil target, in one render
// pass per frame where possible. The command buffer and the pass begin lazily at the first draw or clear,
// wherever in the frame that happens (2D exports draw outside the render-command queue). mbEndFrame ends the
// pass, runs one fullscreen triangle that copies the scene into the drawable (gamma ramp applied in the
// shader), presents and commits. Only then does it wait for a free frame slot, so that wait falls before the
// engine's frame limiter and the next frame's input sampling: nothing waits for the GPU between input
// sampling and present.
//
// Drawables: in a composited window the WindowServer holds the layer's drawables until its next refresh, and
// nextDrawable blocked the frame for 1.3-1.9 ms (2-3 drawables, timedemo). A blocking present would cap the
// engine loop below com_maxfps and change usercmd timing, which GL1 (non-blocking swap) doesn't. So with vsync
// off a helper thread waits in nextDrawable and keeps one drawable ready: the frame takes it without waiting.
// When none is ready (direct to display: the last frame's flip is late, e.g. while the WindowServer is busy with
// another application's frame), the frame leaves its final pass to that thread, which presents it as soon as a
// drawable comes back, if it can still be on screen before the next frame (a late present, r_metalLatePresent);
// otherwise the frame skips its present. With vsync on (r_swapInterval 1) the next drawable is acquired at the end
// of the frame, blocking like GL1's swap.
//
// Waking the GPU: after ~1.5 ms without work the GPU powers down, and a commit then waits ~0.3-0.5 ms for it to
// start. The engine calls mbWakeGPU when a frame starts (right after its frame limiter), and a tiny command buffer
// has the GPU up when that frame commits, ~0.3-0.6 ms later (r_metalWakeGPU).
//
// GL state: the front end drives the GL1 fixed-function state model (tr_mtl.h). The setters only record
// state and set dirty bits; MB_PrepareDraw turns it into Metal state at draw time: a render pipeline from a
// cache keyed by blend factors, color mask, sampled texture units and alpha test (one generic stage shader plus
// optional specialized variants, tr_mtl_stage.metal), a depth/stencil state from a cache keyed by the depth/stencil
// bits, samplers cached by their GL parameters and stored in each texture, and per-draw uniforms. Nothing is looked
// up by string and nothing is allocated per draw or per frame in the steady state.
//
// Vertices: client arrays are read at draw time and copied as they are into the frame slot's shared buffer
// ring. Positions can be shared across one batch's passes. Colors and texture coordinates can change
// at the same addresses between passes and are copied per draw. Immediate mode (mbBegin/mbEnd) converts
// quads, polygons and line loops.
//
// Textures: names index a texture table. A write to a texture that no frame in flight uses goes straight
// to its memory (replaceRegion). A write to a texture that a frame in flight (or the frame being recorded)
// still reads gives the name a fresh texture: the old contents are copied on the GPU and the new data is
// blitted, in an upload command buffer committed right before the frame's. Draws recorded before the write
// keep the old texture, as in GL. Old textures are released, or reused for the next such write, only after
// the frames that used them have completed.

#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>
#import <QuartzCore/CAMetalDisplayLink.h>
#include <errno.h>
#include <mach/mach_time.h>
#include <os/lock.h>
#include <pthread.h>
#include <stdatomic.h>
#include <sys/event.h>
#include <unistd.h>

#include "../renderercommon/tr_common.h"
#include "tr_mtl.h"
#include "tr_mtl_metallib.h"

qboolean	mbMultitexture;

#define MB_MAX_FRAMES		4
#if defined(__aarch64__)
#define MB_DEFAULT_FRAMES	"4"
#else
#define MB_DEFAULT_FRAMES	"2"
#endif
#define MB_RING_SIZE		( 8 * 1024 * 1024 )		// per frame slot to start with; grows if a frame needs more
#define MB_RING_ALIGN		16
#define MB_MAX_UNITS		2
#define MB_MATRIX_STACK		16
#define MB_TEXTURE_POOL		16						// replaced in-use textures kept for reuse
#define MB_NAME_REUSE_MIN	1024					// freed texture names wait in a queue this long before reuse
#define MB_PIPELINE_SLOTS	1024					// power of two
#define MB_DS_SLOTS			128

// stream a value that ARC keeps in a void * (retained) back as an object
#define MB_OBJ( p )			( (__bridge id)( p ) )
#define MB_RELEASE( p )		do { if ( p ) { (void)(__bridge_transfer id)( p ); ( p ) = NULL; } } while ( 0 )

static id<MTLDevice>				mb_device;
static id<MTLCommandQueue>			mb_queue;
static id<MTLLibrary>				mb_library;
static id<MTLRenderPipelineState>	mb_finalPipeline;
static id<MTLRenderPipelineState>	mb_underlayPipeline;	// the last picture under a new scene (MB_Underlay)
static id<MTLFunction>				mb_stageVS;
static id<MTLFunction>				mb_stageFS[16];		// [texMask | alphaTest << 2 | solid << 3]
static id<MTLFunction>				mb_clearVS, mb_clearFS;
static CAMetalLayer					*mb_layer;
static id<MTLTexture>				mb_sceneColor;		// offscreen RGBA8, what the front end renders into
static id<MTLTexture>				mb_sceneColorOther;	// its other copy: the last scene kept while a new one is drawn, the temporal path's composite
static id<MTLTexture>				mb_sceneDepth;		// Depth32Float_Stencil8
static qboolean						mb_depthTiles;		// it is only in the GPU's tiles, no memory behind it (MB_DepthTarget)
static qboolean						mb_depthMemory;		// it needs the memory from the next pass on, for good
static id<MTLFence>					mb_sceneFence;		// without it: a scene's pixels after the last scene's
static qboolean						mb_sceneFenceArmed;	// a committed pass has updated mb_sceneFence
static qboolean						mb_sceneFenceUpdated;	// the current uncommitted command buffer updated mb_sceneFence
// The event is the fast path. Keep the actual submissions for timeout recovery and teardown.
static id<MTLCommandBuffer>			mb_submitted[MB_MAX_FRAMES];
static qboolean						mb_hadDrawable[MB_MAX_FRAMES];
static id<MTLCommandBuffer>			mb_submittedUploads[MB_MAX_FRAMES];
static id<MTLSharedEvent>			mb_frameEvent;		// the GPU signals each frame's serial when its work is done

// drawable acquisition (see the top of the file)
static qboolean						mb_vsync;
static qboolean						mb_windowed;		// composited window (qfalse: direct-to-display fullscreen)
static qboolean						mb_displayActive = qtrue;	// key, visible, unminimized, no modal dialog
static qboolean						mb_displayVisible = qtrue;	// visible and unminimized (separate from key focus)
static uint32_t						mb_displayID;		// current CGDirectDisplayID (0 if unknown)
static uint64_t						mb_refresh;			// mach time: the window's display refresh period (0 in fullscreen or unknown)
static uint64_t						mb_displayRefresh;	// mach time: current display's refresh period in any mode (0 if unknown)
static id<CAMetalDrawable>			mb_nextDrawable;	// vsync: acquired at the end of the previous frame
static CFTimeInterval				mb_nextDrawableTS;	// targetTimestamp of mb_nextDrawable when acquired from CAMetalDisplayLink

// vsync: the images on their way to the display (MB_ShortenQueue), all guarded by mb_vsyncLock
static pthread_mutex_t				mb_vsyncLock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t				mb_vsyncCond = PTHREAD_COND_INITIALIZER;
static int							mb_vsyncWindow;		// generation: callbacks from earlier windows/displays are ignored
static unsigned						mb_vsyncHanded;		// how many drawables presented in this generation
static unsigned						mb_vsyncDone;		// highest presentation sequence reported shown/dropped
static uint64_t						mb_vsyncLast;		// mach time: newest presentedTime seen in this generation
static uint64_t						mb_vsyncPeriod;		// mach time: shortest valid refresh interval observed
static uint64_t						mb_vsyncRough;		// mach time: deadline after a missed refresh / timeout
static uint64_t						mb_vsyncWork;		// mach time: smoothed frame start to GPU completion
static uint64_t						mb_vsyncDisplayRefresh;	// snapshot of mb_displayRefresh under mb_vsyncLock

// opt-in JIT vsync via CAMetalDisplayLink (r_metalLowLatencyVsync)
@class MBDisplayLinkDelegate;
static qboolean						mb_displayLinkOn;	// active for this window (vsync on + cvar + eligible mode)
static pthread_t					mb_dlThread;		// dedicated runloop thread hosting CAMetalDisplayLink
static qboolean						mb_dlThreadRunning;
static _Atomic qboolean				mb_dlQuit;
static _Atomic qboolean				mb_dlRateDirty;		// display Hz changed; update preferredFrameRateRange on dl thread
static _Atomic float				mb_displayHz = 60.0f;
static pthread_mutex_t				mb_dlLock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t				mb_dlCond = PTHREAD_COND_INITIALIZER;
static CFRunLoopRef					mb_dlRunLoop;		// guarded by mb_dlLock
static qboolean						mb_dlReady;			// dl thread finished init (guarded by mb_dlLock)
static qboolean						mb_dlStarted;		// CAMetalDisplayLink created successfully (guarded by mb_dlLock)
static qboolean						mb_dlVisible = qtrue;// snapshot of mb_displayVisible (guarded by mb_dlLock)
static MBDisplayLinkDelegate		*mb_dlDelegate;
static id<CAMetalDrawable>			mb_dlDrawable;		// latest update.drawable (guarded by mb_dlLock)
static CFTimeInterval				mb_dlTargetTS;		// latest update.targetTimestamp (guarded by mb_dlLock)
static _Atomic uint64_t				mb_dlGpuWork;		// mach time: commit-to-GPUEnd EMA for JIT lead estimate
static uint32_t						mb_statDlWaits;
static uint32_t						mb_statDlTimeouts;
static void MB_SyncDisplayLink( void );
static pthread_t					mb_acquireThread;	// no vsync: keeps mb_readyDrawable filled
static qboolean						mb_acquireThreadRunning;
static _Atomic qboolean				mb_acquireQuit;
static dispatch_semaphore_t			mb_acquireRequest;	// signaled when mb_readyDrawable was taken
static os_unfair_lock				mb_readyLock = OS_UNFAIR_LOCK_INIT;
static id<CAMetalDrawable>			mb_readyDrawable;	// guarded by mb_readyLock
static uint64_t						mb_readySince;		// guarded by mb_readyLock, zero once deferred
static qboolean						mb_viewMoved;		// new mouse view this render frame
static uint64_t						mb_viewEnd;			// last changed view since a direct drawable, render thread only

// what the final pass reads (tr_mtl_final.metal's MbFinal, the same layout): CPU-baked FP32 LUTs per channel
// (gamma + contrast, and pow(2.2) linear light when hasVibrance != 0; 3,088 bytes < 4 KB inline constant limit)
typedef struct {
	float		lutR[256];
	float		lutG[256];
	float		lutB[256];
	float		vibrance;
	uint32_t	hasVibrance;
	float		pad[2];
} mbFinal_t;

// late presents (vsync off): a frame that found no drawable ready leaves its final pass to the drawable thread, which
// encodes and presents it as soon as a drawable comes back, unless the next frame ends first (guarded by mb_readyLock)
static qboolean						mb_latePresent;		// r_metalLatePresent
static id<MTLCommandBuffer>			mb_lateCmd;			// unqueued until a drawable is claimed
static id<MTLCommandBuffer>			mb_spareLateCmd;	// render thread only, never enqueued or encoded
static id<MTLTexture>				mb_lateScene;
static mbFinal_t					mb_lateFinal;
static int							mb_lateStats;		// r_metalPresentStats when the frame was posted
static uint64_t						mb_lateLatency;		// the frame's cl_latencyStats record
static uint64_t						mb_lateDeadline;	// mach time: commit it by then, or leave the drawable to the next frame
static id<MTLCommandBuffer>			mb_busyFrames[2];	// two frames in a row, until the GPU's times for them are there
static uint64_t						mb_frameBusy;		// mach time: the GPU's work on a window's frame, smoothed
static uint64_t						mb_frameEnd;		// mach time: the last frame's end
static uint64_t						mb_frameInterval;	// mach time: the smoothed frame interval
static uint64_t						mb_lateMargin;		// mach time: drawable turnaround margin (2 ms)
static uint64_t						mb_msec;			// mach time: 1 ms
static uint64_t						mb_fsLateFloor;		// mach time: fullscreen late-offer floor at 400-500 fps (0.9 ms)
static uint64_t						mb_windowBusyMin;	// mach time: minimum GPU work for 2-slot window clamp (0.4 ms)
static uint64_t						mb_windowWaited;	// mach time: elapsed time indicating display/compositor hold (5 ms)
static uint64_t						mb_windowLateMax;	// mach time: max interval for uncapped window late suppression (5 ms)
static uint64_t						mb_spacingMinRefresh;	// mach time: 125 Hz refresh period (8 ms)
static uint64_t						mb_spacingMaxRefresh;	// mach time: 24 Hz refresh period (~41.7 ms)
static uint64_t						mb_vsyncRoughSpan;	// mach time: backoff after a skipped VSync refresh (500 ms)
static uint64_t						mb_vsyncHiddenSpan;	// mach time: backoff after a VSync wait timeout (1000 ms)
static uint64_t						mb_lastSubmit;		// mach time: the last frame (or wake-up) committed
static uint64_t						mb_wakeIdle;		// mach time: no wake-up within this of the last commit (1 ms)
static id<MTLBuffer>				mb_wakeBuffer;		// what the wake-up's blit writes
static void MB_CancelLatePresent( void );

// Frame timing reported by Com_Frame (mbSetFrameTiming) and GPU-bound pacing (MB_PaceQueue)
static int							mb_capPeriodUs;		// effective cap period from Com_Frame (0 = uncapped)
static uint64_t						mb_cmdDeadline;		// mach time: next decoupled cl_movefps usercmd tick (0 = none)
static uint64_t						mb_frameStart;		// mach time: frame start after Com_FrameWait
static uint64_t						mb_resumed;			// mach time: the last mbEndFrame returned (fallback if mbSetFrameTiming wasn't called)
static uint64_t						mb_cpuTime;			// mach time: frame start to commit, quick to rise and slow to fall
static int							mb_paceQueue = -1;	// its timer's kqueue
static uint64_t						mb_statPaced;

// The presents of a composited window, spaced (MB_PresentEarly)
static uint64_t						mb_lastPresent;		// mach time: the last present, guarded by mb_readyLock
static qboolean						mb_heldBack;		// this frame comes too soon after the last present: not shown, nor late

static cvar_t	*r_metalFramesInFlight;
static cvar_t	*r_metalPresentStats;
static cvar_t	*r_metalLatePresent;
static cvar_t	*r_metalPipelineCache;
static cvar_t	*r_metalWakeGPU;
static cvar_t	*r_metalLowLatencyVsync;
static cvar_t	*r_metalTimedemo;		// timedemo
static cvar_t	*r_metalMeasureOverdraw;	// r_measureOverdraw
static cvar_t	*r_contrast;
static cvar_t	*r_vibrance;

// The acquisition thread can finish a late pass after r_metalPresentStats changes.
static _Atomic int	mb_statTracked;	// presentations with a stats handler
static uint64_t		mb_statFrames, mb_statSkipped;			// frames, frames without a ready drawable
static uint64_t		mb_statHeldBack;						// frames deliberately spaced (MB_PresentEarly)
static _Atomic uint64_t	mb_statLate;						// of those skipped, presented late by the drawable thread
static uint64_t		mb_statDrawableWait, mb_statSlotWait;	// main thread mach ticks in nextDrawable / the frame slot wait
static uint64_t		mb_statDraws, mb_statPasses, mb_statClearQuads, mb_statOrphans, mb_statRingBytes;
// Retire the generation under mb_latencyLock before reading or resetting callback totals.
static uint64_t		mb_statsGeneration;
static int			mb_statShown;
static uint64_t		mb_statGPUTime, mb_statGPULatency, mb_statCompletion;	// ns: frame command buffer GPU start..end, commit..GPU start, commit..completed handler
static int				mb_statGPUFrames;
static int				mb_statWakes;			// mbWakeGPU's command buffers
static int			mb_statPipelines, mb_statRingGrowths;
static uint64_t		mb_statPipelineTime, mb_statPipelineMax;		// mach ticks creating pipelines (total, slowest)
static int			mb_statArchiveHits, mb_statArchiveLookups;	// all pipeline families, including fixed passes
static int			mb_statPipelinesAhead, mb_statPipelinesAtDraw;	// compiled on Metal's threads ahead of their first draw, created at it

// cl_latencyStats (mbLatencyTag/mbLatencyPoll): when each tagged frame was committed, finished on the GPU and
// shown. Records are polled in frame order; the command buffer's completed handler and the drawable's presented
// handler (Metal and Core Animation threads) fill in their times under mb_latencyLock. A record is reused only
// after it was polled, and a handler only writes the record whose sequence number it holds, so a late handler
// never touches another frame's record.
#define MB_LATENCY_FRAMES	256
#define MB_LATENCY_GIVEUP	1000000		// us after the commit: a handler that never ran counts as no time

#define MB_LAT_COMMIT		1			// mbLatencyFrame_t.pending: times still to come
#define MB_LAT_GPU			2
#define MB_LAT_PRESENT		4
#define MB_LAT_LATE_GPU		8

typedef struct {
	uint64_t	seq;					// 1-based
	int			pending;				// MB_LAT_* bits
	refLatency_t times;
} mbLatencyFrame_t;

static os_unfair_lock		mb_latencyLock = OS_UNFAIR_LOCK_INIT;
static mbLatencyFrame_t		mb_latency[MB_LATENCY_FRAMES];	// guarded by mb_latencyLock
static uint64_t				mb_latencyHead, mb_latencyTail;	// records made, records polled
static qboolean				mb_latencyTagged;				// mbLatencyTag was called for the frame being recorded
static int					mb_latencyTag;

static int		mb_framesInFlight;
static int		mb_width, mb_height;
static char		mb_rendererString[MAX_STRING_CHARS];

static mbFinal_t	mb_final;						// the final pass's FP32 LUT and grade
static uint8_t		mb_gammaRamp[256][3];			// raw hardware gamma table from mbSetGamma
static unsigned		mb_gammaGen = 1;				// bumped when mb_gammaRamp changes
static unsigned		mb_finalBuiltGen;				// mb_gammaGen last baked into mb_final
static float		mb_finalBuiltContrast = -1.0f;
static float		mb_finalBuiltVibrance = -1.0f;

/*
=============================================================

FRAME STATE

=============================================================
*/

static uint64_t				mb_frameSerial = 1;			// the frame being recorded
static int					mb_frameSlot;				// mb_frameSerial % mb_framesInFlight

// per-slot buffer ring (shared memory: the CPU writes, the GPU reads)
static id<MTLBuffer>		mb_ringBuffers[MB_MAX_FRAMES];
static id<MTLBuffer>		mb_ring;					// == mb_ringBuffers[mb_frameSlot]
static byte					*mb_ringBase;
static NSUInteger			mb_ringSize, mb_ringUsed;
static unsigned				mb_ringGeneration;			// bumped when a slot's buffer is replaced (offsets go stale)

static id<MTLCommandBuffer>			mb_cmd;				// this frame's command buffer, begun lazily
static id<MTLRenderCommandEncoder>	mb_enc;				// the scene pass, begun lazily
static id<MTLCommandBuffer>			mb_uploadCmd;		// texture copies for this frame, committed before mb_cmd
static id<MTLBlitCommandEncoder>	mb_uploadBlit;		// its open encoder, one or the other
static id<MTLComputeCommandEncoder>	mb_uploadCompute;

// what the next scene pass must do with its attachments
static unsigned		mb_pendingClear;					// MB_*_BUFFER_BIT folded into the pass load actions
static float		mb_pendingClearColor[4];
static double		mb_pendingClearDepth;
static int			mb_pendingClearStencil;
static qboolean		mb_sceneColorValid;					// the scene target holds an image (else clear it)
static qboolean		mb_worldView;						// this frame is drawing a view of the world (mbWorldView)
static qboolean		mb_framePassed;						// a pass already ran in this frame
static qboolean		mb_depthValid;						// depth was stored by an interrupted pass
static qboolean		mb_stencilValid;					// stencil was stored by an interrupted pass

// objects the GPU may still use, released once the frame event reaches their serial
typedef struct {
	void		*object;
	uint64_t	serial;
} mbRetired_t;

static mbRetired_t	*mb_retired;
static int			mb_numRetired, mb_maxRetired;

// Committed unretained command buffers kept until host completion (waitUntilCompleted after
// status >= Completed, ensuring MetalTools postCompletionHandlers released external references).
typedef struct {
	void		*cmd;		// id<MTLCommandBuffer>, retained until waitUntilCompleted finishes
	uint64_t	serial;
} mbPendingCmd_t;

static mbPendingCmd_t	*mb_pendingCmds;
static int				mb_numPendingCmds, mb_maxPendingCmds;

// Readbacks (mbReadPixelsAsync): a blit into a shared buffer at that point of the frame, handed to the callback
// once the command containing the copy has completed successfully.
#define MB_MAX_READBACKS	16

typedef struct {
	void				*buffer;		// id<MTLBuffer>, retained
	void				*command;		// retained until this exact blit completes or fails
	int					width, height;
	int					format;			// MB_RGB, MB_RGBA or MB_STENCIL_INDEX
	mbReadbackFunc_t	done;
	void				*arg;
} mbReadback_t;

static mbReadback_t	mb_readbacks[MB_MAX_READBACKS];
static int			mb_numReadbacks;
static byte			*mb_readbackPixels;					// the callback's pixels, converted from the buffer
static size_t		mb_readbackPixelsSize;

// the frame blurred (mbFrameBlur): its targets, a quarter of the scene target's size (rgba8: the image the menus draw)
// and the Gaussian's across pass's result (half-float, the same size), made at the first blur for that size
#define MB_BLUR_TARGETS		2
#define MB_BLUR_SIGMA		20.0f	// the Gaussian's sigma, pixels at 1080 lines (the Vulkan renderer's VK_BLUR_SIGMA)
static id<MTLRenderPipelineState>	mb_blurPipeline;		// the scene target averaged down to a quarter
static id<MTLRenderPipelineState>	mb_gaussPipelines[2];	// the Gaussian: across (into half-float), down (rgba8)
static id<MTLTexture>				mb_blurTargets[MB_BLUR_TARGETS];
static int							mb_blurWidth, mb_blurHeight;	// the scene target's size they were made for
static uint64_t						mb_blurSerial;					// the frame last blurred

// tr_mtl_blur.metal's MbGaussParams (precomputed hardware-bilinear paired taps)
#define MB_GAUSS_MAX_PAIRS	64

typedef struct {
	float		invSize[2];
	float		axis[2];
	int32_t		numPairs;
	float		w0;
	float		pad[2];
	float		offsets[MB_GAUSS_MAX_PAIRS];
	float		weights[MB_GAUSS_MAX_PAIRS];
} mbGaussParams_t;

// the Competitive HUD's radar picture (mbRadarImage): its texels made for a height on the GPU (tr_mtl_radar.metal)
typedef struct {
	uint32_t	cw, ch, texels;
	float		z, zOld;
	uint32_t	pad[3];
} mbRadarParams_t;

static id<MTLComputePipelineState>	mb_radarPipeline;		// a height's change: a thread a cell that can change
static id<MTLComputePipelineState>	mb_radarFullPipeline;	// the whole picture: a thread a texel
static struct {
	unsigned int	name;			// its texture's name, 0: none
	void			*buffer;		// id<MTLBuffer> over the UI's memory, retained (released: the memory given back)
	NSUInteger		floorsOffset, changingOffset;
	int				cw, ch, texels, numChanging;
	float			z;				// the height its texels are for
} mb_radar;

// The temporal path (mbTemporal*, tr_temporal.c, tr_mtl_temporal.metal; the idea from JayRewd's Vulkan renderer). Off,
// none of this exists: no target, no pipeline, no pass, and the scene pass and its pipelines are as without it. With
// the anti-aliasing or the motion blur (MB_TEMPORAL_VECTORS) a scene (the frame's views of the world) is drawn in
// passes with a second attachment, the motion vectors, by pipelines of their own (MB_PIPE_TEMPORAL), the projection
// jittered for the anti-aliasing only; when it ends (mbTemporalEndScene, before the 2D) the anti-aliasing blends it
// with the last frame's result into a history target, the motion blur makes each pixel's blur and its tiles' longest,
// and the frame goes on in the scene target's other copy, its first draw the composite (the result sharpened, blurred
// along the motion), the 2D drawn over it. The two copies trade places each scene, so the frame always ends in
// mb_sceneColor. The ambient occlusion (mbTemporalAo, tr_mtl_ao.metal) has targets of its own and needs neither the
// motion vectors nor the jitter: alone, the scene is drawn as without the path, its pass broken once in the main view
// for the occlusion. Neither does the depth of field (mbTemporalEndScene, MB_DofScene): alone, the scene is drawn as
// without the path, and at its end the pass is broken once, its result drawn over the scene where it blurs.
typedef struct {
	float		prevMvp[16];						// MbTemporalVSUniforms
	float		jitter[4];
} mbTemporalVSUniforms_t;

typedef struct {
	int32_t		rect[4];							// MbTaaUniforms / MbCompositeUniforms
	float		params[4];
	float		weights[12];
} mbTaaUniforms_t;

static qboolean						mb_temporalOn;			// an effect's targets exist (mbTemporalEnable): the depth target is readable
static int							mb_temporalEffects;		// those effects (MB_TEMPORAL_*)
static qboolean						mb_temporalPass;		// the anti-aliasing's scene is being drawn: its passes get the motion vectors
static qboolean						mb_temporalEnded;		// this frame's scene ended (one a frame)
static qboolean						mb_velocityValid;		// the motion vectors were stored by an interrupted pass
static qboolean						mb_sceneColorDiscard;	// the next pass's first draw covers the target (the composite)
static id<MTLTexture>				mb_velocity;			// RG16Float
static id<MTLTexture>				mb_taaHistory[2];		// RGB10A2Unorm, the anti-aliased scene of this and the last scene
static int							mb_taaCurrent;			// the history the last scene wrote
static uint64_t						mb_taaSerial;			// the frame it was written in
static id<MTLFunction>				mb_stageTemporalVS, mb_skinTemporalVS;
static id<MTLFunction>				mb_stageTemporalFS[16];
static id<MTLRenderPipelineState>	mb_taaPipeline;		// a tile kernel's
static id<MTLRenderPipelineState>	mb_taaFastPipeline;	// r_taaFastHistory: 1-tap bilinear history
static id<MTLRenderPipelineState>	mb_compositePipeline;
cvar_t	*r_taaFastHistory;
cvar_t	*r_motionBlurAdaptive;
cvar_t	*r_dofAdaptive;
static mbTemporalView_t				mb_temporalView;		// the scene's current view
static int							mb_temporalRect[4];		// the main view, target pixels from the top left
static float						mb_temporalJitterPixels[2];
static qboolean						mb_temporalHistory;		// the main view's camera has a last frame
static float						mb_temporalJitterClip[2];	// the current view's jitter in clip space per w
static float						mb_temporalPrevProj[16];
static float						mb_temporalObjectDelta[16];
static qboolean						mb_temporalObjectOn;
static mbTemporalVSUniforms_t		mb_tvsu;
static qboolean						mb_tvsuDirty;			// mb_tvsu changed since the encoder got it

// The ambient occlusion's (MB_TEMPORAL_AO): the view distances (level 0 at full size, R16F: the apply pass's, the main
// pass reads level 0 from the depth target itself; levels 1 to 4 a mipmapped R16F target of half the size, written
// through a view of each level), the grid's (R32F, a texel a 2x2 of pixels: its top left one's; this frame's and the
// last one's), one frame's visibility, its blend over frames (this frame's and the last one's), the first of two blurs
// and the last blur's result, which the apply pass upsamples
#define MB_AO_LEVELS		5
typedef struct {
	int32_t		rect[4];							// MbAoUniforms (tr_mtl_ao.metal)
	int32_t		ints[4];
	float		proj[4];
	float		depth[4];
	float		view[4];
	float		ao[4];
	float		ao2[4];
	float		fogColor[4];
	float		fogParams[4];
	float		reproject[16];
} mbAoUniforms_t;

static id<MTLTexture>				mb_aoDist;				// level 0
static id<MTLTexture>				mb_aoLevels;			// levels 1 to 4
static id<MTLTexture>				mb_aoLevelViews[MB_AO_LEVELS - 1];
static id<MTLTexture>				mb_aoGrid[2];			// R32F
static id<MTLTexture>				mb_aoRaw;				// R8
static id<MTLTexture>				mb_aoHistory[2];		// RG16F: the visibility, the frames blended
static id<MTLTexture>				mb_aoBlur;				// RG16F
static id<MTLTexture>				mb_aoResult;			// R16F
static int							mb_aoCurrent;			// the grid and history the last occlusion wrote
static uint64_t						mb_aoSerial;			// the frame it ran in
static id<MTLComputePipelineState>	mb_aoPrefilterPipeline, mb_aoMainPipelines[4], mb_aoTemporalPipeline, mb_aoDenoisePipeline;
static id<MTLRenderPipelineState>	mb_aoApplyPipelines[2];	// without, with the motion vectors' attachment

// The motion blur's (MB_TEMPORAL_MB): each pixel's blur (its half vector in pixels) and, apart, what the gather's samples
// read (its length and its view distance: half the bytes), the longest blur of each tile and of the 3x3 tiles around it
typedef struct {
	int32_t		rect[4];							// MbMotionUniforms (tr_mtl_temporal.metal)
	int32_t		tiles[4];
	float		proj[4];
	float		depth[4];
	float		params[4];
	float		reproject[16];
} mbMotionUniforms_t;

static id<MTLTexture>				mb_motionPixel;			// RG16F, made with r_motionBlurCamera under 1 (else the motion vectors say it)
static id<MTLTexture>				mb_motionSample;		// RG16F
static id<MTLTexture>				mb_motionTiles;			// RG16F, a texel a tile
static id<MTLTexture>				mb_motionNeighbor;		// RG16F
static int							mb_motionTile;			// a tile's side in pixels, the longest half blur
static int							mb_motionTilesX, mb_motionTilesY;
#define MB_MOTION_QUALITIES	3
static const int					mb_motionPairs[MB_MOTION_QUALITIES] = { 4, 6, 8 };	// the gather's, by r_motionBlurQuality (the Vulkan renderer's)
static id<MTLComputePipelineState>	mb_motionTilesPipelines[2], mb_motionNeighborPipeline;	// with r_motionBlurCamera 1, under 1
static id<MTLRenderPipelineState>	mb_compositeMotionPipelines[2][MB_MOTION_QUALITIES];
static id<MTLRenderPipelineState>	mb_compositeMotionAdaptivePipelines[2][MB_MOTION_QUALITIES];

// The depth of field's (MB_TEMPORAL_DOF): its focus (1 / F, 1x1), the half resolution's color and CoC, the largest CoC
// of each tile and of the 3x3 tiles around it, the half resolution's background and foreground, and the result
typedef struct {
	int32_t		rect[4];							// MbDofUniforms (tr_mtl_temporal.metal)
	int32_t		tiles[4];
	float		depth[4];
	float		lens[4];
	float		params[4];
} mbDofUniforms_t;

static id<MTLTexture>				mb_dofFocus;			// R32F, 1x1
static id<MTLTexture>				mb_dofHalf;				// RGBA16F, half the size
static id<MTLTexture>				mb_dofTiles;			// RG16F, a texel a tile
static id<MTLTexture>				mb_dofNeighbor;			// RG16F
static id<MTLTexture>				mb_dofFar, mb_dofNear;	// RGBA16F, half the size
static id<MTLTexture>				mb_dofResult;			// RGB10A2Unorm (the anti-aliasing's history's: its colors copied exactly), made with the motion blur
static id<MTLTexture>				mb_sceneDepthOther;		// a depth target for the rest of a frame, only in the GPU's tiles: the scene's stays readable (MB_LeaveDepth)
static qboolean						mb_depthLeft;			// the frame's passes have that one
static int							mb_dofTile;				// a tile's side in pixels (even): the largest CoC
static int							mb_dofTilesX, mb_dofTilesY;
static uint64_t						mb_dofSerial;			// the frame its focus was last written in
static qboolean						mb_dofScene;			// a scene without the motion vectors began: its depth of field is to come
static id<MTLComputePipelineState>	mb_dofFocusPipeline, mb_dofSetupPipeline, mb_dofNeighborPipeline;
#define MB_DOF_QUALITIES	3
static const int					mb_dofSamples[MB_DOF_QUALITIES] = { 16, 32, 48 };	// a gather's, by r_dofQuality (the Vulkan renderer's)
static id<MTLRenderPipelineState>	mb_dofGatherPipelines[MB_DOF_QUALITIES], mb_dofResultPipeline;
static id<MTLRenderPipelineState>	mb_dofGatherAdaptivePipelines[MB_DOF_QUALITIES];
static id<MTLRenderPipelineState>	mb_dofApplyPipelines[2];	// over the composite, over the scene as it was drawn
static qboolean						mb_motionPixelFailed;		// optional motion-pixel allocation failed for this size/enable
static qboolean						mb_dofResultFailed;			// optional dof-result allocation failed for this size/enable
static void MB_TemporalFreeTargets( void );
static void MB_TaaFreeTargets( void );
static void MB_AoFreeTargets( void );
static void MB_MotionFreeTargets( void );
static void MB_DofFreeTargets( void );
static void MB_TemporalTransformChanged( void );

static void MB_ProcessReadbacks( qboolean drain );
static void *MB_Pipeline( uint32_t key );
static void MB_PrecacheKey( uint32_t key );
static qboolean MB_PipelineWritesVelocity( uint32_t key );
static void MB_PrecacheWaitAll( void );
static void MB_PrecacheFinish( qboolean report );
static void MB_SkinUniforms( void );
static void *MB_DepthStencilState( uint64_t key );
static qboolean MB_DepthTarget( qboolean readable );
static id<MTLTexture> MB_NewDepth( MTLTextureUsage usage, MTLStorageMode storage, NSString *label );

/*
=============================================================

GL STATE

=============================================================
*/

enum {
	MB_DIRTY_VIEWPORT		= 1 << 0,
	MB_DIRTY_SCISSOR		= 1 << 1,
	MB_DIRTY_CULL			= 1 << 2,
	MB_DIRTY_DEPTHSTENCIL	= 1 << 3,
	MB_DIRTY_STENCILREF		= 1 << 4,
	MB_DIRTY_PIPELINE		= 1 << 5,
	MB_DIRTY_FSUNIFORMS		= 1 << 6,
	MB_DIRTY_TRANSFORM		= 1 << 7,		// mvp, eye z row, clip plane
	MB_DIRTY_FILL			= 1 << 8,
	MB_DIRTY_BIAS			= 1 << 9,
	MB_DIRTY_RASTER			= MB_DIRTY_CULL | MB_DIRTY_FILL | MB_DIRTY_BIAS,
	MB_DIRTY_ALL			= 0x3ff
};

static unsigned		mb_dirty = MB_DIRTY_ALL;

typedef struct {
	const byte		*pointer;
	int				stride;
} mbArray_t;

typedef struct {
	qboolean		enabled;				// MB_TEXTURE_2D
	unsigned int	texture;				// bound name
	uint32_t		env;					// MB_ENV_*
	mbArray_t		texCoords;
} mbUnit_t;

// texenv modes as the shader numbers them
#define MB_ENV_MODULATE		0
#define MB_ENV_REPLACE		1
#define MB_ENV_DECAL		2
#define MB_ENV_ADD			3
#define MB_ENV_COMBINE		4

#define MB_FS_FOG			1
#define MB_FS_RGB0			2

static qboolean		mb_blend;
static int			mb_srcBlend, mb_dstBlend;			// indices into mb_blendFactors
static qboolean		mb_depthTest;
static int			mb_depthFunc;
static qboolean		mb_depthWrite;
static double		mb_depthNear, mb_depthFar;
static float		mb_depthFloor;						// mbDepthFloor
static qboolean		mb_depthClamp;						// MB_DEPTH_CLAMP, applied with the full depth range only
static qboolean		mb_alphaTest;
static int			mb_alphaFunc;
static float		mb_alphaRef;
static qboolean		mb_cull;
static int			mb_cullFace;
static int			mb_fillMode;
static qboolean		mb_polygonOffset;
static float		mb_offsetFactor, mb_offsetUnits;
static unsigned		mb_colorMask;						// MTLColorWriteMask bits for rgb (alpha is never written)
static qboolean		mb_stencilTest;
static int			mb_stencilFunc, mb_stencilRef;
static unsigned		mb_stencilReadMask, mb_stencilWriteMask;
static int			mb_stencilFail, mb_stencilZFail, mb_stencilZPass;
static qboolean		mb_scissorTest;
static int			mb_viewport[4], mb_scissor[4];		// GL window coordinates
static qboolean		mb_scissorEmpty;
static qboolean		mb_fog;
static float		mb_fogColor[4], mb_fogStart, mb_fogEnd;
static qboolean		mb_clipPlaneOn;
static double		mb_clipPlaneEye[4];
static float		mb_clearColor[4];
static double		mb_clearDepth;
static int			mb_clearStencil;

static mbUnit_t		mb_units[MB_MAX_UNITS];
static int			mb_activeUnit;
static mbArray_t	mb_vertexArray, mb_colorArray;
static int			mb_positionCount, mb_indexCount;
static uint32_t		mb_positionOffset, mb_indexOffset;

static int			mb_matrixMode;
static float		mb_modelview[MB_MATRIX_STACK][16];
static float		mb_projection[MB_MATRIX_STACK][16];
static int			mb_modelviewDepth, mb_projectionDepth;

// what the shader gets (tr_mtl_stage.metal MbVSUniforms / MbFSUniforms)
typedef struct {
	float		mvp[16];
	float		clipPlane[4];
	float		eyeZ[4];
	float		color[4];
	float		texCoord[4];
	uint32_t	offset[4];
	uint32_t	stride[4];
	uint32_t	posSize;
	uint32_t	colorFloat;
	uint32_t	skin;
	uint32_t	pad;
} mbVSUniforms_t;

typedef struct {
	float		fogColor[4];
	float		fogEnd;
	float		fogScale;
	float		alphaRef;
	uint32_t	alphaFunc;
	uint32_t	env0;
	uint32_t	env1;
	uint32_t	flags;
	uint32_t	pad;
} mbFSUniforms_t;

static mbVSUniforms_t	mb_vsu;

// what mb_vsu's transform was computed from (MB_UpdateTransform)
static float		mb_vsuProjection[16], mb_vsuModelview[16];
static double		mb_vsuClipPlaneEye[4];
static qboolean		mb_vsuClipPlaneOn, mb_vsuTransformValid;

// what the current encoder has
static uint32_t		mb_encPipelineKey;
static void			*mb_encDepthStencil;
static qboolean		mb_encDepthClamp;					// MTLDepthClipModeClamp (a new encoder clips)
static mbVSUniforms_t	mb_encStaticVSU;
static mbFSUniforms_t	mb_encFSU;
static qboolean		mb_encFSUValid;
static qboolean		mb_fsuPending;						// they changed, but the pipeline doesn't read them
static void			*mb_encTexture[MB_MAX_UNITS], *mb_encSampler[MB_MAX_UNITS];
static __unsafe_unretained id<MTLBuffer>	mb_encStreams;
static uint32_t		mb_texMask;							// units sampled by the current draw
static uint32_t		mb_texFlags;						// MB_FS_RGB* of the current draw

// GPU skinning (mbSkin*, tr_mtl_stage.metal mb_skin_vs)
#define MB_SKIN_BUFFER_SIZE	( 4 * 1024 * 1024 )			// to start with; doubled when full
#define MB_SKIN_BUFFER_MAX	( 256 * 1024 * 1024 )
#define MB_SKIN_COPIES		64

typedef struct {
	uint32_t	firstVertex, numVertexes;
	uint32_t	surface, boneMap;
	uint32_t	bones, morphs;
	float		scale;
	uint32_t	pad;
} mbSkinJobUniforms_t;									// MbSkinJob

typedef struct {
	const void	*data;
	int			bytes;
	uint32_t	offset;
} mbSkinCopy_t;

static id<MTLFunction>		mb_skinVS;
static id<MTLBuffer>		mb_skinBuffer;				// the static data; replaced by a bigger copy when full
static NSUInteger			mb_skinUsed;
static __unsafe_unretained id<MTLBuffer>	mb_encSkin;		// what the encoder has at vertex buffer 2
static const mbSkinDraw_t	*mb_skinDraw;				// between mbSkinBegin and mbSkinEnd
static mbSkinCopy_t			mb_skinCopies[MB_SKIN_COPIES];	// the scene's bone and morph copies in the ring
static int					mb_numSkinCopies;
static uint64_t				mb_skinCopySerial;
static unsigned				mb_skinCopyGeneration, mb_skinCopyScene;

// static vertex data (mbStatic*: the world's faces)
#define MB_STATIC_BUFFER_SIZE	( 1024 * 1024 )			// to start with; doubled when full
#define MB_STATIC_BUFFER_MAX	( 256 * 1024 * 1024 )
static id<MTLBuffer>		mb_staticBuffer;			// replaced by a bigger copy when full
static NSUInteger			mb_staticUsed;
static qboolean				mb_staticArrays;			// array pointers are offsets into mb_staticBuffer

// static 16-bit model index data (mbIndex*: pTriangles and cached LOD-collapsed index lists)
#define MB_INDEX_BUFFER_SIZE	( 1024 * 1024 )			// to start with; doubled when full
#define MB_INDEX_BUFFER_MAX		( 64 * 1024 * 1024 )
static id<MTLBuffer>		mb_indexBuffer;				// replaced by a bigger copy when full
static NSUInteger			mb_indexUsed;
static const mbIndexSlice_t	*mb_meshSlices;				// active 16-bit mesh draw (mbDrawMeshSlices)
static int					mb_numMeshSlices;

/*
=============================================================

CACHES

=============================================================
*/

typedef struct {
	uint32_t	key;		// key + 1; 0 = empty
	void		*object;	// retained
} mbCacheSlot32_t;

typedef struct {
	uint64_t	key;		// key + 1; 0 = empty
	void		*object;	// retained
} mbCacheSlot64_t;

static mbCacheSlot32_t	mb_pipelines[MB_PIPELINE_SLOTS];
static int				mb_numPipelines;
static id<MTLRenderPipelineState> mb_fallbackPipeline;	// uncached fallback if mb_pipelines ever fills
static mbCacheSlot64_t	mb_depthStencils[MB_DS_SLOTS];
static int				mb_numDepthStencils;
// Texture records borrow these states. Keep them across cache growth and vid_restart.
static NSMutableDictionary<NSNumber *, id<MTLSamplerState>> *mb_samplers;

static const MTLBlendFactor mb_blendFactors[] = {
	MTLBlendFactorZero,
	MTLBlendFactorOne,
	MTLBlendFactorSourceColor,
	MTLBlendFactorOneMinusSourceColor,
	MTLBlendFactorSourceAlpha,
	MTLBlendFactorOneMinusSourceAlpha,
	MTLBlendFactorDestinationAlpha,
	MTLBlendFactorOneMinusDestinationAlpha,
	MTLBlendFactorDestinationColor,
	MTLBlendFactorOneMinusDestinationColor,
	MTLBlendFactorSourceAlphaSaturated,
};

/*
=============================================================

TEXTURES

=============================================================
*/

typedef struct {
	void			*texture;		// id<MTLTexture>, retained (or alias of ring[ringSlot] when ringCount > 0); NULL until the first image
	void			*sampler;		// id<MTLSamplerState>, owned by the sampler cache
	uint64_t		usedSerial;		// newest frame that sampled it
	uint64_t		blitSerial;		// newest frame whose upload command buffer writes it
	void			*ring[MB_MAX_FRAMES];		// lazily allocated per-texture ring for discard-semantics sub-uploads (dlights)
	uint64_t		ringSerial[MB_MAX_FRAMES];
	uint64_t		ringBlitSerial[MB_MAX_FRAMES];
	int				ringCount;		// 0 = single texture; >0 = ring slots (ring[0..ringCount-1] own the references)
	int				ringSlot;
	int				width, height;	// level 0
	int				levels;			// allocated mip levels
	int				definedLevels;	// levels with an image
	MTLPixelFormat	format;
	qboolean		rgbOnly;		// MB_RGB-like internal format: samples alpha 1, replace keeps the incoming alpha
	int				minFilter, magFilter, wrapS, wrapT, anisotropy;
	qboolean		samplerDirty;
	qboolean		gpuOnly;		// private, written by the GPU only (the radar's): a CPU image replaces it
	qboolean		optimized;		// laid out for the GPU since its last new texture (MB_OptimizeTextures)
	qboolean		immutable;		// static levels==1 texture safe for MB_OptimizeTextures (BSP lightmaps)
	qboolean		dynamic;		// sub-uploaded in play (excluded from MB_OptimizeTextures)
	qboolean		allocated;		// the name is in use
	int				nextFree;		// name queue
} mbTexture_t;

static mbTexture_t	*mb_textures;
static int			mb_maxTextures;
static unsigned int	mb_nextTextureName = 1;			// 0 is "no texture", as in GL
static int			mb_freeHead = -1, mb_freeTail = -1, mb_numFree;

typedef struct {
	void		*texture;		// retained
	uint64_t	serial;			// usable once completed
} mbPooled_t;

static mbPooled_t	mb_texturePool[MB_TEXTURE_POOL];
static int			mb_numPooled;

static byte			*mb_scratch;					// RGB -> RGBA conversion, mip copies
static size_t		mb_scratchSize;

/*
=============================================================

HELPERS

=============================================================
*/

static qboolean MB_Timedemo( void )
{
	return r_metalTimedemo && r_metalTimedemo->integer ? qtrue : qfalse;
}

static qboolean MB_WantPrivateDepth( void )
{
	return mb_depthMemory || ( r_metalMeasureOverdraw && r_metalMeasureOverdraw->integer ) ? qtrue : qfalse;
}

static void MB_CheckCmdError( id<MTLCommandBuffer> cmd )
{
	if ( cmd.status != MTLCommandBufferStatusError ) {
		return;
	}
	if ( !mb_depthMemory && cmd.error.code == MTLCommandBufferErrorMemoryless ) {
		mb_depthMemory = qtrue;		// a pass had too much geometry for memoryless depth
		ri.Printf( PRINT_WARNING, "Metal: %s\n", cmd.error.localizedDescription.UTF8String );
	}
	// A failed GPU command cannot be trusted as persistent color, temporal history, or fence producer.
	mb_sceneColorValid = qfalse;
	mb_sceneFenceArmed = qfalse;
	mb_taaSerial = mb_aoSerial = mb_dofSerial = 0;
}

static void MB_PrunePendingCmds( void )
{
	int i, kept;

	for ( i = kept = 0; i < mb_numPendingCmds; i++ ) {
		id<MTLCommandBuffer> cmd = MB_OBJ( mb_pendingCmds[i].cmd );

		if ( cmd.status >= MTLCommandBufferStatusCompleted ) {
			// Metal writes status >= Completed before running postCompletionHandlers
			// (which release unretained references under MTL_DEBUG_LAYER=1). Never remove
			// a terminal command until host completion synchronization has finished.
			[cmd waitUntilCompleted];
			MB_CheckCmdError( cmd );
			MB_RELEASE( mb_pendingCmds[i].cmd );
		} else {
			mb_pendingCmds[kept++] = mb_pendingCmds[i];
		}
	}
	mb_numPendingCmds = kept;
}

static void MB_TrackPendingCmd( id<MTLCommandBuffer> cmd, uint64_t serial )
{
	if ( !cmd ) {
		return;
	}
	if ( mb_numPendingCmds == mb_maxPendingCmds ) {
		int nextCap = mb_maxPendingCmds ? mb_maxPendingCmds * 2 : 16;
		mbPendingCmd_t *grown = nextCap > mb_maxPendingCmds ? realloc( mb_pendingCmds, (size_t)nextCap * sizeof( *grown ) ) : NULL;

		if ( !grown ) {
			ri.Error( ERR_FATAL, "Metal: out of memory tracking command buffers" );
		}
		mb_pendingCmds = grown;
		mb_maxPendingCmds = nextCap;
	}
	mb_pendingCmds[mb_numPendingCmds].cmd = (__bridge_retained void *)cmd;
	mb_pendingCmds[mb_numPendingCmds].serial = serial;
	mb_numPendingCmds++;
}

static void MB_Retire( id object )
{
	if ( !object ) {
		return;
	}
	if ( mb_numRetired == mb_maxRetired ) {
		int nextCap = mb_maxRetired ? mb_maxRetired * 2 : 256;
		mbRetired_t *grown = nextCap > mb_maxRetired ? realloc( mb_retired, (size_t)nextCap * sizeof( *grown ) ) : NULL;

		if ( !grown ) {
			ri.Error( ERR_FATAL, "Metal: out of memory retiring resources" );
		}
		mb_retired = grown;
		mb_maxRetired = nextCap;
	}
	mb_retired[mb_numRetired].object = (__bridge_retained void *)object;
	// If no command buffer is open for the current serial, the last command buffer that
	// could reference this resource belonged to mb_frameSerial - 1 (already committed).
	mb_retired[mb_numRetired].serial = ( mb_cmd || mb_uploadCmd ) ? mb_frameSerial
		: ( mb_frameSerial ? mb_frameSerial - 1 : 0 );
	mb_numRetired++;
}

static void MB_ReleaseRetired( uint64_t completed )
{
	uint64_t safe = completed;
	int i, kept;

	if ( ( mb_cmd || mb_uploadCmd ) && mb_frameSerial && mb_frameSerial - 1 < safe ) {
		safe = mb_frameSerial - 1;
	}
	MB_PrunePendingCmds();
	for ( i = 0; i < mb_numPendingCmds; i++ ) {
		uint64_t limit = mb_pendingCmds[i].serial ? mb_pendingCmds[i].serial - 1 : 0;

		if ( limit < safe ) {
			safe = limit;
		}
	}
	for ( i = kept = 0; i < mb_numRetired; i++ ) {
		if ( mb_retired[i].serial <= safe ) {
			MB_RELEASE( mb_retired[i].object );
		} else {
			mb_retired[kept++] = mb_retired[i];
		}
	}
	mb_numRetired = kept;
}

static byte *MB_Scratch( size_t size )
{
	if ( size > mb_scratchSize ) {
		mb_scratchSize = size + ( size >> 1 );
		mb_scratch = realloc( mb_scratch, mb_scratchSize );
	}
	return mb_scratch;
}

static void MB_Identity( float *m )
{
	memset( m, 0, 16 * sizeof( float ) );
	m[0] = m[5] = m[10] = m[15] = 1.0f;
}

// out = a * b (column-major, GL order); out may not alias a or b
static void MB_MultiplyMatrix( const float *a, const float *b, float *out )
{
	int c, r;

	for ( c = 0; c < 4; c++ ) {
		for ( r = 0; r < 4; r++ ) {
			out[c * 4 + r] = a[0 * 4 + r] * b[c * 4 + 0] + a[1 * 4 + r] * b[c * 4 + 1]
				+ a[2 * 4 + r] * b[c * 4 + 2] + a[3 * 4 + r] * b[c * 4 + 3];
		}
	}
}

// general 4x4 inverse (column-major); returns qfalse if singular
static qboolean MB_InvertMatrix( const float *m, double *inv )
{
	double det;
	int i;

	inv[0] = m[5]*m[10]*m[15] - m[5]*m[11]*m[14] - m[9]*m[6]*m[15] + m[9]*m[7]*m[14] + m[13]*m[6]*m[11] - m[13]*m[7]*m[10];
	inv[4] = -m[4]*m[10]*m[15] + m[4]*m[11]*m[14] + m[8]*m[6]*m[15] - m[8]*m[7]*m[14] - m[12]*m[6]*m[11] + m[12]*m[7]*m[10];
	inv[8] = m[4]*m[9]*m[15] - m[4]*m[11]*m[13] - m[8]*m[5]*m[15] + m[8]*m[7]*m[13] + m[12]*m[5]*m[11] - m[12]*m[7]*m[9];
	inv[12] = -m[4]*m[9]*m[14] + m[4]*m[10]*m[13] + m[8]*m[5]*m[14] - m[8]*m[6]*m[13] - m[12]*m[5]*m[10] + m[12]*m[6]*m[9];
	inv[1] = -m[1]*m[10]*m[15] + m[1]*m[11]*m[14] + m[9]*m[2]*m[15] - m[9]*m[3]*m[14] - m[13]*m[2]*m[11] + m[13]*m[3]*m[10];
	inv[5] = m[0]*m[10]*m[15] - m[0]*m[11]*m[14] - m[8]*m[2]*m[15] + m[8]*m[3]*m[14] + m[12]*m[2]*m[11] - m[12]*m[3]*m[10];
	inv[9] = -m[0]*m[9]*m[15] + m[0]*m[11]*m[13] + m[8]*m[1]*m[15] - m[8]*m[3]*m[13] - m[12]*m[1]*m[11] + m[12]*m[3]*m[9];
	inv[13] = m[0]*m[9]*m[14] - m[0]*m[10]*m[13] - m[8]*m[1]*m[14] + m[8]*m[2]*m[13] + m[12]*m[1]*m[10] - m[12]*m[2]*m[9];
	inv[2] = m[1]*m[6]*m[15] - m[1]*m[7]*m[14] - m[5]*m[2]*m[15] + m[5]*m[3]*m[14] + m[13]*m[2]*m[7] - m[13]*m[3]*m[6];
	inv[6] = -m[0]*m[6]*m[15] + m[0]*m[7]*m[14] + m[4]*m[2]*m[15] - m[4]*m[3]*m[14] - m[12]*m[2]*m[7] + m[12]*m[3]*m[6];
	inv[10] = m[0]*m[5]*m[15] - m[0]*m[7]*m[13] - m[4]*m[1]*m[15] + m[4]*m[3]*m[13] + m[12]*m[1]*m[7] - m[12]*m[3]*m[5];
	inv[14] = -m[0]*m[5]*m[14] + m[0]*m[6]*m[13] + m[4]*m[1]*m[14] - m[4]*m[2]*m[13] - m[12]*m[1]*m[6] + m[12]*m[2]*m[5];
	inv[3] = -m[1]*m[6]*m[11] + m[1]*m[7]*m[10] + m[5]*m[2]*m[11] - m[5]*m[3]*m[10] - m[9]*m[2]*m[7] + m[9]*m[3]*m[6];
	inv[7] = m[0]*m[6]*m[11] - m[0]*m[7]*m[10] - m[4]*m[2]*m[11] + m[4]*m[3]*m[10] + m[8]*m[2]*m[7] - m[8]*m[3]*m[6];
	inv[11] = -m[0]*m[5]*m[11] + m[0]*m[7]*m[9] + m[4]*m[1]*m[11] - m[4]*m[3]*m[9] - m[8]*m[1]*m[7] + m[8]*m[3]*m[5];
	inv[15] = m[0]*m[5]*m[10] - m[0]*m[6]*m[9] - m[4]*m[1]*m[10] + m[4]*m[2]*m[9] + m[8]*m[1]*m[6] - m[8]*m[2]*m[5];

	det = m[0] * inv[0] + m[1] * inv[4] + m[2] * inv[8] + m[3] * inv[12];
	if ( det == 0.0 ) {
		return qfalse;
	}
	det = 1.0 / det;
	for ( i = 0; i < 16; i++ ) {
		inv[i] *= det;
	}
	return qtrue;
}

static int MB_BlendIndex( int factor )
{
	switch ( factor ) {
	case MB_ZERO:					return 0;
	case MB_ONE:					return 1;
	case MB_SRC_COLOR:				return 2;
	case MB_ONE_MINUS_SRC_COLOR:	return 3;
	case MB_SRC_ALPHA:				return 4;
	case MB_ONE_MINUS_SRC_ALPHA:	return 5;
	case MB_DST_ALPHA:				return 6;
	case MB_ONE_MINUS_DST_ALPHA:	return 7;
	case MB_DST_COLOR:				return 8;
	case MB_ONE_MINUS_DST_COLOR:	return 9;
	case MB_SRC_ALPHA_SATURATE:		return 10;
	default:						return 1;
	}
}

static int MB_CompareIndex( int func )
{
	// MTLCompareFunction has GL's order (never, less, equal, lequal, greater, notequal, gequal, always)
	return ( func >= MB_NEVER && func <= MB_ALWAYS ) ? func - MB_NEVER : MTLCompareFunctionAlways;
}

static int MB_StencilOpIndex( int op )
{
	switch ( op ) {
	case MB_ZERO:		return MTLStencilOperationZero;
	case MB_REPLACE:	return MTLStencilOperationReplace;
	case MB_INCR:		return MTLStencilOperationIncrementClamp;
	case MB_DECR:		return MTLStencilOperationDecrementClamp;
	default:			return MTLStencilOperationKeep;
	}
}

/*
=============================================================

BUFFER RING AND COMMAND BUFFERS

=============================================================
*/

static void MB_SelectRing( int slot )
{
	mb_frameSlot = slot;
	mb_ring = mb_ringBuffers[slot];
	mb_ringBase = mb_ring.contents;
	mb_ringSize = mb_ring.length;
	mb_ringUsed = 0;
	mb_ringGeneration++;
	mb_positionCount = 0;
}

static id<MTLBuffer> MB_NewRingBuffer( NSUInteger size )
{
	id<MTLBuffer> buffer;

	@autoreleasepool {
		buffer = [mb_device newBufferWithLength:size
			options:MTLResourceStorageModeShared | MTLResourceHazardTrackingModeUntracked];
		if ( !buffer ) {
			ri.Error( ERR_FATAL, "Metal: cannot allocate %llu bytes for the frame ring", (unsigned long long)size );
		}
		buffer.label = @"frame ring";
	}
	return buffer;
}

/*
** MB_RingAlloc
**
** Space in this frame's ring. If the slot is full, it gets a bigger buffer (the old one is retired), which
** bumps mb_ringGeneration: offsets taken before belong to the old buffer.
*/
static byte *MB_RingAlloc( NSUInteger size, uint32_t *offset )
{
	NSUInteger start = ( mb_ringUsed + MB_RING_ALIGN - 1 ) & ~(NSUInteger)( MB_RING_ALIGN - 1 );

	if ( start + size > mb_ringSize ) {
		NSUInteger newSize = mb_ringSize * 2;

		while ( newSize < size * 2 ) {
			newSize *= 2;
		}
		MB_Retire( mb_ring );
		mb_ringBuffers[mb_frameSlot] = MB_NewRingBuffer( newSize );
		MB_SelectRing( mb_frameSlot );
		mb_statRingGrowths++;
		start = 0;
	}

	mb_ringUsed = start + size;
	mb_statRingBytes += size;
	*offset = (uint32_t)start;
	return mb_ringBase + start;
}

static void MB_BeginCommandBuffer( void )
{
	if ( !mb_cmd ) {
		@autoreleasepool {
			mb_cmd = [mb_queue commandBufferWithUnretainedReferences];
			if ( !mb_cmd ) {
				ri.Error( ERR_FATAL, "Metal: cannot allocate scene command buffer" );
			}
		}
	}
}

// the upload command buffer, its open encoder ended
static id<MTLCommandBuffer> MB_UploadCommands( void )
{
	if ( mb_uploadBlit ) {
		[mb_uploadBlit endEncoding];
		mb_uploadBlit = nil;
	}
	if ( mb_uploadCompute ) {
		[mb_uploadCompute endEncoding];
		mb_uploadCompute = nil;
	}
	if ( !mb_uploadCmd ) {
		@autoreleasepool {
			mb_uploadCmd = [mb_queue commandBufferWithUnretainedReferences];
			if ( !mb_uploadCmd ) {
				ri.Error( ERR_FATAL, "Metal: cannot allocate upload command buffer" );
			}
			mb_uploadCmd.label = @"texture uploads";
		}
	}
	return mb_uploadCmd;
}

static id<MTLBlitCommandEncoder> MB_UploadBlit( void )
{
	if ( !mb_uploadBlit ) {
		@autoreleasepool {
			mb_uploadBlit = [MB_UploadCommands() blitCommandEncoder];
		}
	}
	return mb_uploadBlit;
}

static id<MTLComputeCommandEncoder> MB_UploadCompute( void )
{
	if ( !mb_uploadCompute ) {
		@autoreleasepool {
			mb_uploadCompute = [MB_UploadCommands() computeCommandEncoder];
		}
	}
	return mb_uploadCompute;
}

// Claim or cancel the previous scene’s late pass before submitting this frame.
static void MB_CommitUploads( void )
{
	MB_CancelLatePresent();
	if ( mb_uploadCmd ) {
		MB_UploadCommands();	// (its encoder ended)
		[mb_uploadCmd commit];
		MB_TrackPendingCmd( mb_uploadCmd, mb_frameSerial );
		mb_submittedUploads[mb_frameSlot] = mb_uploadCmd;
		mb_uploadCmd = nil;
	}
}

static void MB_InvalidateEncoderState( void )
{
	int i;

	mb_encPipelineKey = 0xffffffff;
	mb_encDepthStencil = NULL;
	mb_encDepthClamp = qfalse;
	mb_encFSUValid = qfalse;
	mb_fsuPending = qfalse;
	mb_encStreams = nil;
	mb_encSkin = nil;
	mb_tvsuDirty = qtrue;
	for ( i = 0; i < MB_MAX_UNITS; i++ ) {
		mb_encTexture[i] = NULL;
		mb_encSampler[i] = NULL;
	}
	mb_dirty = MB_DIRTY_ALL;
}

static void MB_SwapScenes( void )
{
	id<MTLTexture> scene = mb_sceneColor;

	mb_sceneColor = mb_sceneColorOther;
	mb_sceneColorOther = scene;
}

/*
** mbWorldView
**
** A view of the world is about to be drawn: it covers the target, but for cracks between its surfaces or outside the map.
*/
void mbWorldView( void )
{
	mb_worldView = qtrue;
}

/*
** MB_Underlay
**
** A scene of the world begins in the target's other copy, with the last picture under it as its first draw. Loaded as the
** pass's content it cost the GPU more than most views at 4K; drawn, it is only read where nothing opaque comes over it
** (the GPU's hidden surface removal): what the scene leaves uncovered shows the last picture as ever.
*/
static void MB_Underlay( id<MTLTexture> last )
{
	[mb_enc setRenderPipelineState:mb_underlayPipeline];
	[mb_enc setDepthStencilState:MB_OBJ( MB_DepthStencilState( 0 ) )];
	[mb_enc setFragmentTexture:last atIndex:0];
	[mb_enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
	mb_statDraws++;
}

/*
** MB_BeginPass
**
** The scene pass, begun at the first draw or partial clear of the frame (or after an interruption). Full
** clears requested before it are folded into its load actions.
*/
static qboolean MB_BeginPass( void )
{
	MTLRenderPassDescriptor *pass;
	qboolean underlay = qfalse;
	qboolean wantPrivate;

	if ( mb_enc ) {
		return qtrue;
	}
	if ( !mb_sceneColor ) {
		return qfalse;
	}
	wantPrivate = MB_WantPrivateDepth();
	if ( ( !mb_temporalOn && wantPrivate != !mb_depthTiles )
		|| ( mb_sceneDepthOther && ( !mb_depthLeft || ( !mb_depthValid && !mb_stencilValid ) )
			&& wantPrivate != ( mb_sceneDepthOther.storageMode != MTLStorageModeMemoryless ) ) ) {
		@autoreleasepool {
			if ( !mb_temporalOn && wantPrivate != !mb_depthTiles ) {
				if ( !MB_DepthTarget( qfalse ) && mb_depthMemory && mb_depthTiles ) {
					return qfalse;
				}
			}
			if ( mb_sceneDepthOther && ( !mb_depthLeft || ( !mb_depthValid && !mb_stencilValid ) )
				&& wantPrivate != ( mb_sceneDepthOther.storageMode != MTLStorageModeMemoryless ) ) {
				id<MTLTexture> t = MB_NewDepth( MTLTextureUsageRenderTarget,
					wantPrivate ? MTLStorageModePrivate : MTLStorageModeMemoryless, @"scene depth (rest of the frame)" );

				if ( t ) {
					MB_Retire( mb_sceneDepthOther );
					mb_sceneDepthOther = t;
				}
			}
		}
	}

	MB_BeginCommandBuffer();

	@autoreleasepool {
		qboolean useUnderlay = qfalse;

		pass = [MTLRenderPassDescriptor renderPassDescriptor];

		if ( mb_worldView && !mb_framePassed && !mb_temporalEffects && mb_underlayPipeline && mb_sceneColorOther ) {
			MB_SwapScenes();
			useUnderlay = qtrue;
		}
		pass.colorAttachments[0].texture = mb_sceneColor;
		pass.colorAttachments[0].storeAction = MTLStoreActionStore;
		if ( mb_sceneColorDiscard ) {
			// the temporal path's composite covers the target first (MB_TemporalComposite)
			pass.colorAttachments[0].loadAction = MTLLoadActionDontCare;
		} else if ( mb_pendingClear & MB_COLOR_BUFFER_BIT ) {
			// alpha stays 1: the target behaves like GL1's 24-bit color buffer (destination alpha = 1)
			pass.colorAttachments[0].loadAction = MTLLoadActionClear;
			pass.colorAttachments[0].clearColor = MTLClearColorMake( mb_pendingClearColor[0], mb_pendingClearColor[1], mb_pendingClearColor[2], 1.0 );
		} else if ( !mb_sceneColorValid ) {
			pass.colorAttachments[0].loadAction = MTLLoadActionClear;
			pass.colorAttachments[0].clearColor = MTLClearColorMake( 0.0, 0.0, 0.0, 1.0 );
		} else if ( useUnderlay ) {
			pass.colorAttachments[0].loadAction = MTLLoadActionDontCare;
			underlay = qtrue;
		} else {
			pass.colorAttachments[0].loadAction = MTLLoadActionLoad;
		}

		// the temporal path's motion vectors: none where nothing that writes them is drawn
		if ( mb_temporalPass ) {
			pass.colorAttachments[1].texture = mb_velocity;
			pass.colorAttachments[1].storeAction = MTLStoreActionStore;
			pass.colorAttachments[1].loadAction = mb_velocityValid ? MTLLoadActionLoad : MTLLoadActionClear;
			pass.colorAttachments[1].clearColor = MTLClearColorMake( 0.0, 0.0, 0.0, 0.0 );
			mb_velocityValid = qtrue;
		}

		// depth/stencil: a new frame starts cleared (the front end always clears depth before 3D); stored only
		// when the pass is interrupted and the attachment has backing memory (MTLStoreActionUnknown: decided in MB_EndPass)
		pass.depthAttachment.texture = mb_depthLeft ? mb_sceneDepthOther : mb_sceneDepth;
		pass.depthAttachment.storeAction = MTLStoreActionUnknown;
		if ( ( mb_pendingClear & MB_DEPTH_BUFFER_BIT ) || !mb_depthValid ) {
			pass.depthAttachment.loadAction = MTLLoadActionClear;
			pass.depthAttachment.clearDepth = ( mb_pendingClear & MB_DEPTH_BUFFER_BIT ) ? mb_pendingClearDepth : 1.0;
		} else {
			pass.depthAttachment.loadAction = MTLLoadActionLoad;
		}

		pass.stencilAttachment.texture = pass.depthAttachment.texture;
		pass.stencilAttachment.storeAction = MTLStoreActionUnknown;
		if ( ( mb_pendingClear & MB_STENCIL_BUFFER_BIT ) || !mb_stencilValid ) {
			pass.stencilAttachment.loadAction = MTLLoadActionClear;
			pass.stencilAttachment.clearStencil = ( mb_pendingClear & MB_STENCIL_BUFFER_BIT ) ? ( mb_pendingClearStencil & 0xff ) : 0;
		} else {
			pass.stencilAttachment.loadAction = MTLLoadActionLoad;
		}

		mb_enc = [mb_cmd renderCommandEncoderWithDescriptor:pass];
		if ( !mb_depthLeft && mb_depthTiles && mb_sceneFence && ( mb_sceneFenceArmed || mb_sceneFenceUpdated ) ) {
			[mb_enc waitForFence:mb_sceneFence beforeStages:MTLRenderStageFragment];
		}
		if ( mb_temporalPass ) {
			mb_enc.label = @"temporal scene";
		}
	}

	mb_pendingClear = 0;
	mb_sceneColorValid = qtrue;
	mb_sceneColorDiscard = qfalse;
	mb_framePassed = qtrue;
	mb_statPasses++;

	[mb_enc setFrontFacingWinding:MTLWindingCounterClockwise];
	if ( underlay ) {
		MB_Underlay( mb_sceneColorOther );
	}
	MB_InvalidateEncoderState();
	return qtrue;
}

/*
** MB_EndPass
**
** keepDepth: the frame continues in another pass (readback or effects), so depth/stencil are stored whenever the
** active depth attachment has backing memory (private storage).
*/
static void MB_EndPass( qboolean keepDepth )
{
	id<MTLTexture> depth;

	if ( !mb_enc ) {
		return;
	}
	depth = mb_depthLeft ? mb_sceneDepthOther : mb_sceneDepth;
	if ( !depth || depth.storageMode == MTLStorageModeMemoryless ) {
		keepDepth = qfalse;
	}
	if ( !mb_depthLeft && mb_depthTiles && mb_sceneFence ) {
		[mb_enc updateFence:mb_sceneFence afterStages:MTLRenderStageFragment];
		mb_sceneFenceUpdated = qtrue;
	}
	[mb_enc setDepthStoreAction:keepDepth ? MTLStoreActionStore : MTLStoreActionDontCare];
	[mb_enc setStencilStoreAction:keepDepth ? MTLStoreActionStore : MTLStoreActionDontCare];
	[mb_enc endEncoding];
	mb_enc = nil;
	mb_depthValid = mb_stencilValid = keepDepth;
}

// Only used for explicit drains and a missing GPU signal. A timeout alone never
// releases storage. A permanently stalled queue cannot safely resume rendering.
static void MB_WaitSubmission( id<MTLCommandBuffer> cmd )
{
	if ( !cmd ) {
		return;
	}
	CFTimeInterval deadline = CACurrentMediaTime() + 4.0;
	while ( cmd.status < MTLCommandBufferStatusCompleted ) {
		if ( CACurrentMediaTime() >= deadline ) {
			ri.Error( ERR_FATAL, "Metal: stalled command buffer (status %lu)", (unsigned long)cmd.status );
		}
		[NSThread sleepForTimeInterval:0.001];
	}
	if ( cmd.status == MTLCommandBufferStatusError ) {
		ri.Printf( PRINT_WARNING, "Metal: command failed: %s\n", cmd.error.localizedDescription.UTF8String );
	}
}

// Called oldest first. A failed scene may never execute its signal. Only advance
// the event (including GPU waits on it) once both users of this ring slot retired.
static void MB_WaitFrame( uint64_t serial )
{
	if ( mb_frameEvent.signaledValue >= serial || [mb_frameEvent waitUntilSignaledValue:serial timeoutMS:2000] ) {
		return;
	}
	int slot = (int)( serial % mb_framesInFlight );
	if ( !mb_submitted[slot] ) {
		ri.Error( ERR_FATAL, "Metal: missing submission for frame %llu", (unsigned long long)serial );
	}
	ri.Printf( PRINT_WARNING, "Metal: frame %llu missed its signal after 2 s\n", (unsigned long long)serial );
	MB_WaitSubmission( mb_submittedUploads[slot] );
	MB_WaitSubmission( mb_submitted[slot] );
	if ( mb_frameEvent.signaledValue < serial ) {
		mb_frameEvent.signaledValue = serial;
	}
}

// Cached Mach timebase for host-tick / nanosecond / millisecond conversions.
static mach_timebase_info_data_t MB_Timebase( void )
{
	static dispatch_once_t once;
	static mach_timebase_info_data_t tb;

	dispatch_once( &once, ^{
		mach_timebase_info( &tb );
	} );
	return tb;
}

// The mach time of a duration in seconds (the CACurrentMediaTime clock)
static uint64_t MB_HostTicks( double seconds )
{
	mach_timebase_info_data_t tb = MB_Timebase();

	return seconds > 0.0 ? (uint64_t)( seconds * 1e9 * tb.denom / tb.numer ) : 0;
}

static uint64_t MB_TicksNs( uint64_t ticks )
{
	mach_timebase_info_data_t tb = MB_Timebase();

	return (uint64_t)( ( (__uint128_t)ticks * tb.numer ) / tb.denom );
}

static double MB_TicksMs( uint64_t ticks )
{
	mach_timebase_info_data_t tb = MB_Timebase();

	return (double)ticks * tb.numer / tb.denom / 1e6;
}

static void MB_InitTiming( void )
{
	if ( mb_msec ) {
		return;
	}
	mb_msec = MB_HostTicks( 0.001 );
	mb_lateMargin = mb_msec * 2;					// 2.0 ms
	mb_wakeIdle = mb_msec;							// 1.0 ms
	mb_fsLateFloor = mb_msec * 9 / 10;				// 0.9 ms
	mb_windowBusyMin = mb_msec * 2 / 5;				// 0.4 ms
	mb_windowWaited = mb_msec * 5;					// 5.0 ms
	mb_windowLateMax = mb_msec * 5;					// 5.0 ms
	mb_spacingMinRefresh = mb_msec * 8;				// 8.0 ms (125 Hz)
	mb_spacingMaxRefresh = MB_HostTicks( 1.0 / 24.0 );	// ~41.7 ms (24 Hz)
	mb_vsyncRoughSpan = mb_msec * 500;				// 500 ms
	mb_vsyncHiddenSpan = mb_msec * 1000;			// 1000 ms
}

static void MB_ResetVsyncState( uint64_t displayRefresh )
{
	pthread_mutex_lock( &mb_vsyncLock );
	mb_vsyncWindow++;
	mb_vsyncHanded = mb_vsyncDone = 0;
	mb_vsyncLast = mb_vsyncPeriod = mb_vsyncRough = mb_vsyncWork = 0;
	mb_vsyncDisplayRefresh = displayRefresh;
	pthread_cond_broadcast( &mb_vsyncCond );
	pthread_mutex_unlock( &mb_vsyncLock );
}

void mbSetVisible( qboolean visible )
{
	qboolean nextVisible = visible ? qtrue : qfalse;

	if ( nextVisible == mb_displayVisible ) {
		return;
	}
	mb_displayVisible = nextVisible;
	{
		__attribute__((objc_precise_lifetime)) id<CAMetalDrawable> dropped = nil;

		pthread_mutex_lock( &mb_dlLock );
		mb_dlVisible = nextVisible;
		if ( !nextVisible ) {
			dropped = mb_dlDrawable;
			mb_dlDrawable = nil;
			mb_dlTargetTS = 0.0;
			pthread_cond_signal( &mb_dlCond );
		}
		pthread_mutex_unlock( &mb_dlLock );
		(void)dropped;
	}
	if ( !nextVisible && mb_displayLinkOn ) {
		mb_nextDrawable = nil;
		mb_nextDrawableTS = 0.0;
	}
}

void mbSetDisplay( qboolean windowed, qboolean active, unsigned int displayID, double refreshSeconds )
{
	qboolean nextWindowed = windowed ? qtrue : qfalse;
	qboolean nextActive = active ? qtrue : qfalse;
	uint32_t nextDisplayID = (uint32_t)displayID;
	uint64_t nextDisplay = refreshSeconds > 0.0 && refreshSeconds <= 1.0 ? MB_HostTicks( refreshSeconds ) : 0;
	uint64_t nextRefresh = nextWindowed ? nextDisplay : 0;
	qboolean prevWindowed = mb_windowed;
	uint32_t prevDisplayID = mb_displayID;
	uint64_t prevDisplay = mb_displayRefresh;

	MB_InitTiming();
	mb_windowed = nextWindowed;
	mb_displayActive = nextActive;
	mb_displayID = nextDisplayID;
	mb_displayRefresh = nextDisplay;
	mb_refresh = nextRefresh;
	{
		float hz = ( refreshSeconds >= 1.0 / 500.0 && refreshSeconds <= 1.0 / 24.0 )
			? (float)( 1.0 / refreshSeconds ) : 60.0f;

		if ( hz != atomic_load_explicit( &mb_displayHz, memory_order_relaxed ) ) {
			CFRunLoopRef wakeLoop = NULL;

			atomic_store_explicit( &mb_displayHz, hz, memory_order_relaxed );
			atomic_store_explicit( &mb_dlRateDirty, qtrue, memory_order_release );
			pthread_mutex_lock( &mb_dlLock );
			if ( mb_dlRunLoop ) {
				wakeLoop = (CFRunLoopRef)CFRetain( mb_dlRunLoop );
			}
			pthread_mutex_unlock( &mb_dlLock );
			if ( wakeLoop ) {
				CFRunLoopWakeUp( wakeLoop );
				CFRelease( wakeLoop );
			}
		}
	}
	if ( prevWindowed != nextWindowed || prevDisplay != nextDisplay || prevDisplayID != nextDisplayID ) {
		MB_CancelLatePresent();
		os_unfair_lock_lock( &mb_readyLock );
		mb_lastPresent = 0;
		mb_readySince = 0;
		os_unfair_lock_unlock( &mb_readyLock );
		mb_busyFrames[0] = mb_busyFrames[1] = nil;
		mb_frameBusy = 0;
		mb_frameEnd = mb_frameInterval = mb_viewEnd = 0;
		mb_cpuTime = 0;
		mb_heldBack = qfalse;
		memset( mb_hadDrawable, 0, sizeof( mb_hadDrawable ) );
		MB_ResetVsyncState( nextDisplay );
		if ( mb_layer && mb_vsync ) {
			MB_SyncDisplayLink();
		}
	}
}

void mbSetFrameTiming( int capPeriodUs )
{
	MB_InitTiming();
	mb_capPeriodUs = capPeriodUs > 0 ? capPeriodUs : 0;
	mb_frameStart = mach_absolute_time();
	mb_cmdDeadline = 0;
}

void mbSetCmdDeadline( int nextCmdWaitUs )
{
	MB_InitTiming();
	if ( nextCmdWaitUs < 0 ) {
		mb_cmdDeadline = 1;		// overdue decoupled usercmd: skip discretionary waits
	} else if ( nextCmdWaitUs > 0 ) {
		mb_cmdDeadline = mach_absolute_time() + MB_HostTicks( nextCmdWaitUs * 1e-6 );
	} else {
		mb_cmdDeadline = 0;
	}
}

static uint64_t MB_CmdLimit( void )
{
	uint64_t guard = mb_msec / 4;

	return mb_cmdDeadline > guard ? mb_cmdDeadline - guard : 0;
}

// How long the GPU works on a window's frame. Not the frame interval, which
// grows with a short queue. The times come up to several frames after the
// frame's signal, so one pair of frames is followed at a time.
static void MB_MeasureBusy( void )
{
	if ( !mb_windowed || mb_framesInFlight != 4 ) {
		return;
	}
	if ( !mb_busyFrames[1] ) {
		mb_busyFrames[mb_busyFrames[0] ? 1 : 0] = mb_submitted[mb_frameSlot];
		return;
	}
	if ( mb_busyFrames[0].status < MTLCommandBufferStatusCompleted
		|| mb_busyFrames[1].status < MTLCommandBufferStatusCompleted ) {
		return;
	}
	if ( mb_busyFrames[0].status == MTLCommandBufferStatusCompleted
		&& mb_busyFrames[1].status == MTLCommandBufferStatusCompleted ) {
		uint64_t start = MB_HostTicks( mb_busyFrames[1].GPUStartTime );
		uint64_t end = MB_HostTicks( mb_busyFrames[1].GPUEndTime );
		uint64_t before = MB_HostTicks( mb_busyFrames[0].GPUEndTime );

		if ( start < before ) {
			start = before;		// the two overlapped
		}
		if ( start && end > start ) {
			uint64_t cur = mb_frameBusy;

			mb_frameBusy = cur ? cur - cur / 4 + ( end - start ) / 4 : end - start;
		}
	}
	mb_busyFrames[0] = mb_busyFrames[1] = nil;
}

// On short frames all four slots fit within one drawable turnaround.
// Above that, reserve the fourth for a drawable pass.
// Limit queued work to roughly one drawable turnaround when frames slow
// down, always keeping two slots available to overlap CPU and GPU work.
// Two are enough in fullscreen from a quarter of a millisecond on, and in
// a composited window from a twentieth of a refresh of GPU work on (at
// least 0.4 ms): a deeper queue only makes each frame's input older.
// Ring ownership stays fixed. Retire missed signals oldest first even
// when the limit drops by more than one frame.
static void MB_WaitNextSlot( uint64_t serial )
{
	int limit = mb_framesInFlight;
	uint64_t refresh = mb_refresh;

	if ( limit == 4 ) {
		qboolean tighten = qfalse;

		if ( !MB_Timedemo()
			&& ( mb_windowed ? mb_frameBusy > refresh / 20 && mb_frameBusy > mb_windowBusyMin
				: mb_frameInterval > mb_lateMargin / 8 ) ) {
			tighten = qtrue;
			if ( mb_cmdDeadline ) {
				uint64_t now = mach_absolute_time();
				uint64_t cmdLimit = MB_CmdLimit();
				uint64_t waitEst = mb_frameBusy ? mb_frameBusy : mb_frameInterval;

				if ( cmdLimit <= now || cmdLimit - now <= waitEst ) {
					tighten = qfalse;
				}
			}
		}
		if ( mb_frameInterval > mb_lateMargin / 2 || tighten ) {
			limit = 2;
		} else if ( mb_frameInterval > mb_lateMargin / 3
			|| ( serial >= 3 && ( !mb_frameInterval || mb_frameInterval > mb_lateMargin / 4 )
				&& !mb_hadDrawable[( serial - 2 ) % 4] ) ) {
			limit = 3;
		}
	}
	for ( int depth = mb_framesInFlight; depth >= limit; --depth ) {
		if ( serial >= (uint64_t)depth ) {
			MB_WaitFrame( serial + 1 - depth );
		}
	}
}

/*
** MB_PaceStart
**
** When the next frame should start so that it commits just before the GPU has finished the one just committed, 0: at
** once. start: when the GPU began that one; busy: how long a frame keeps the GPU; cpu: from a frame's start to its
** commit. A sixteenth of the GPU's time and a fifth of a millisecond are kept in hand: the GPU must not run dry.
*/
static uint64_t MB_PaceStart( uint64_t now, uint64_t start, uint64_t busy, uint64_t cpu, uint64_t msec )
{
	uint64_t early = cpu + busy / 16 + msec / 5;

	if ( busy <= early || busy > 50 * msec || start + busy - early <= now + msec / 10 ) {
		return 0;
	}
	return start + busy - early;
}

/*
** MB_PaceQueue
**
** With uncapped frames slower than a millisecond, a frame waited behind the one before it: started and its input read
** as soon as a slot was free, it was done two GPU frames later (four effects at 3840x2160: 24 ms, of 12 the frame
** itself needs). The wait goes before the input is read instead: the next frame starts when the GPU will soon have
** finished the frame just committed. As many frames a second, each half as old. Only in the adaptive four-slot uncapped
** path, clamped to the next decoupled usercmd deadline (cl_movefps). blocked: the slot wait ended with the previous
** frame's completion. Polls each millisecond whether the frame in flight finished early so cheap transitions don't stall.
*/
static void MB_PaceQueue( uint64_t serial, qboolean blocked )
{
	id<MTLCommandBuffer> last, before;
	uint64_t now, start, end, busy, target, msec = mb_msec;
	qboolean waited = qfalse;

	if ( mb_vsync || mb_framesInFlight != 4 || mb_capPeriodUs > 0 || mb_frameInterval <= msec + msec / 2
		|| serial < 4 || MB_Timedemo() ) {
		return;
	}
	last = mb_submitted[( serial - 2 ) & 3];
	before = mb_submitted[( serial - 3 ) & 3];
	if ( !last || !before || last.status != MTLCommandBufferStatusCompleted
		|| before.status != MTLCommandBufferStatusCompleted ) {
		return;
	}
	end = MB_HostTicks( last.GPUEndTime );
	start = MB_HostTicks( last.GPUStartTime );
	if ( start < MB_HostTicks( before.GPUEndTime ) ) {
		start = MB_HostTicks( before.GPUEndTime );		// the two overlapped
	}
	if ( !start || end <= start ) {
		return;
	}
	busy = end - start;
	if ( busy <= msec || busy <= mb_frameInterval / 2 ) {
		return;
	}
	now = mach_absolute_time();
	target = MB_PaceStart( now, blocked ? now : mb_lastSubmit, busy, mb_cpuTime, msec );
	if ( !target ) {
		return;
	}
	if ( mb_cmdDeadline ) {
		uint64_t limit = MB_CmdLimit();

		if ( limit <= now + msec / 10 ) {
			return;
		}
		if ( target > limit ) {
			target = limit;
		}
	}
	if ( mb_paceQueue == -1 ) {
		mb_paceQueue = kqueue();
	}
	while ( now < target && mb_frameEvent.signaledValue < serial ) {
		uint64_t until = target - now > msec ? now + msec : target;
		struct kevent64_s timer, event;

		// macOS delays an ordinary sleep by a fifth of its length; a critical timer comes ~25 us late (NET_SleepUs)
		EV_SET64( &timer, 0, EVFILT_TIMER, EV_ADD | EV_ONESHOT, NOTE_MACHTIME | NOTE_ABSOLUTE | NOTE_CRITICAL, until, 0, 0, 0 );
		if ( mb_paceQueue == -1 || kevent64( mb_paceQueue, &timer, 1, &event, 1, 0, NULL ) <= 0
			|| ( event.flags & EV_ERROR ) ) {
			mach_wait_until( until );
		}
		waited = qtrue;
		now = mach_absolute_time();
	}
	if ( waited ) {
		mb_statPaced++;
	}
}

// Flushes and shutdown can end with uploads alone, a partial scene, or just
// older frames. Drain in queue order, including any missing signals before
// an upload waiting on that event. Partial scenes do not advance the serial.
static void MB_DrainCommands( void )
{
	MB_CommitUploads();
	if ( mb_cmd ) {
		[mb_cmd commit];
		if ( mb_sceneFenceUpdated ) {
			mb_sceneFenceArmed = qtrue;
			mb_sceneFenceUpdated = qfalse;
		}
		MB_TrackPendingCmd( mb_cmd, mb_frameSerial );
		mb_submitted[mb_frameSlot] = mb_cmd;
		mb_cmd = nil;
	}
	for ( int age = mb_framesInFlight - 1; age >= 0; --age ) {
		if ( (uint64_t)age >= mb_frameSerial ) {
			continue;
		}
		uint64_t serial = mb_frameSerial - age;
		int slot = (int)( serial % mb_framesInFlight );
		if ( age && mb_submitted[slot] ) {
			MB_WaitFrame( serial );
		}
		MB_WaitSubmission( mb_submittedUploads[slot] );
		MB_WaitSubmission( mb_submitted[slot] );
		mb_submittedUploads[slot] = mb_submitted[slot] = nil;
	}
	for ( int i = 0; i < mb_numPendingCmds; i++ ) {
		id<MTLCommandBuffer> cmd = MB_OBJ( mb_pendingCmds[i].cmd );

		MB_WaitSubmission( cmd );
		[cmd waitUntilCompleted];
		MB_CheckCmdError( cmd );
		MB_RELEASE( mb_pendingCmds[i].cmd );
	}
	mb_numPendingCmds = 0;
	MB_ProcessReadbacks( qtrue );
}

/*
=============================================================

PIPELINE CACHE

=============================================================
*/

// Compiled pipelines are kept in an MTLBinaryArchive in ~/Library/Caches/<bundle ID>/metal/ (<fs_homepath>/metal/ when
// fs_homepath is given, as the port's tools do), next to the list of the pipeline keys used. The first mbInit of a run
// creates the listed pipelines from the archive: nothing is compiled, and no pipeline is first created in the middle of
// a match (with a warm system shader cache, the first pipeline of a run took 42.6 ms to create). A pipeline the archive
// lacks is compiled as before. When a run compiled any, both files are written at mbShutdown (vid_restart, quit), never
// during play, the archive as a new one holding every pipeline the process created: an archive read from a file, with
// pipelines added, fails to serialize for some sets of pipelines ("expecting 'fragment' stage in pipeline no. N",
// macOS 26), and after a failure it writes only what was added after it (session 27). The file names carry a hash of
// the embedded metallib, the GPU, the OS version and the cache version, so a new build, GPU or OS starts a new cache;
// the other files are deleted.
#define MB_CACHE_MAGIC		0x4350424d		// "MBPC"
#define MB_CACHE_VERSION	2				// 1 added to the archive it read, which lost most of its pipelines

static id<MTLBinaryArchive>		mb_archive;			// the archive read at startup (lookups only)
static NSMutableArray			*mb_archiveDescs;	// descriptors of the pipelines created, for the next archive written
static qboolean					mb_archiveDirty;	// a pipeline was compiled since the archive was read or written
static NSString					*mb_archivePath, *mb_keysPath;
static uint32_t					mb_cacheKeys[MB_PIPELINE_SLOTS];	// stage/clear pipeline keys created in this process
static int						mb_numCacheKeys;
static uint32_t					mb_cachedSpecialKeys[MB_PIPELINE_SLOTS];	// disk-cached special keys queued at startup
static int						mb_numCachedSpecials;	// the special ones among those the cache listed at the start
static qboolean					mb_keysDirty;			// a pipeline key not already on disk was created
static qboolean					mb_prewarming;			// inside MB_PrewarmPipelines
static qboolean					mb_cacheOpened;
static void MB_InBackground( dispatch_block_t work );
static qboolean MB_ValidPipelineKey( uint32_t key );
static uint32_t MB_PipelineSlot( uint32_t key );

// Pipelines compiling on Metal's threads (MB_PrecacheKey): the completion handler writes a slot's pipeline, error and
// end time, then signals its semaphore; the main thread reads them after waiting on it (MB_PrecacheComplete).
#define MB_PRECACHE_SLOTS	64

static uint32_t						mb_precacheKeys[MB_PRECACHE_SLOTS];
static MTLRenderPipelineDescriptor	*mb_precacheDescs[MB_PRECACHE_SLOTS];
static dispatch_semaphore_t			mb_precacheDone[MB_PRECACHE_SLOTS];	// nil: the slot is complete
static id<MTLRenderPipelineState>	mb_precacheResults[MB_PRECACHE_SLOTS];
static NSError						*mb_precacheErrors[MB_PRECACHE_SLOTS];
static uint64_t						mb_precacheSubmit[MB_PRECACHE_SLOTS], mb_precacheEnd[MB_PRECACHE_SLOTS];	// mach time
static int							mb_numPrecache;
static int							mb_precacheCompiled;	// since the last MB_PrecacheFinish
static uint64_t						mb_precacheSlowest;		// mach ticks from submission to the end, since then

/*
** MB_ArchivePipeline
**
** The pipeline from the archive, nil if it doesn't hold it. Either way the descriptor is kept for the next archive.
*/
static id<MTLRenderPipelineState> MB_ArchivePipeline( MTLRenderPipelineDescriptor *desc )
{
	id<MTLRenderPipelineState> pipeline;

	if ( !mb_archive ) {
		return nil;
	}
	mb_statArchiveLookups++;
	desc.binaryArchives = @[ mb_archive ];
	pipeline = [mb_device newRenderPipelineStateWithDescriptor:desc options:MTLPipelineOptionFailOnBinaryArchiveMiss
		reflection:nil error:nil];
	desc.binaryArchives = nil;
	[mb_archiveDescs addObject:desc];
	if ( pipeline ) {
		mb_statArchiveHits++;
	} else {
		mb_archiveDirty = qtrue;
	}
	return pipeline;
}

/*
** MB_NewRenderPipeline
**
** From the archive if it holds the pipeline, else compiled.
*/
static id<MTLRenderPipelineState> MB_NewRenderPipeline( MTLRenderPipelineDescriptor *desc, NSError **error )
{
	id<MTLRenderPipelineState> pipeline = MB_ArchivePipeline( desc );

	if ( !pipeline ) {
		pipeline = [mb_device newRenderPipelineStateWithDescriptor:desc error:error];
		if ( !pipeline ) {
			[mb_archiveDescs removeObjectIdenticalTo:desc];
		}
	}
	return pipeline;
}

/*
** MB_CacheHash
**
** FNV-1a over the metallib, the GPU's name, the OS version and the cache version.
*/
static uint32_t MB_CacheHash( void )
{
	const char *strings[2];
	uint32_t hash = 2166136261u;
	const char *c;
	unsigned int i;

	for ( i = 0; i < tr_mtl_metallib_len; i++ ) {
		hash = ( hash ^ tr_mtl_metallib[i] ) * 16777619u;
	}
	strings[0] = mb_device.name.UTF8String;
	strings[1] = [NSProcessInfo processInfo].operatingSystemVersionString.UTF8String;
	for ( i = 0; i < 2; i++ ) {
		for ( c = strings[i]; c && *c; c++ ) {
			hash = ( hash ^ (byte)*c ) * 16777619u;
		}
	}
	return ( hash ^ MB_CACHE_VERSION ) * 16777619u;
}

/*
** MB_OpenPipelineCache
**
** Once per process, before the first pipeline is created.
*/
static void MB_OpenPipelineCache( void )
{
	NSFileManager *fm = [NSFileManager defaultManager];
	MTLBinaryArchiveDescriptor *desc;
	NSString *dir, *prefix, *name, *bundleId;
	NSError *error = nil;
	cvar_t *home;
	const char *userHome;

	if ( mb_cacheOpened ) {
		return;
	}
	mb_cacheOpened = qtrue;

	if ( !r_metalPipelineCache->integer ) {
		return;
	}

	@autoreleasepool {
		// fs_homepath is empty unless given at launch: a player's run keeps the cache in ~/Library/Caches (regenerated
		// if macOS clears it, never synced, not in the game folder), from $HOME as the engine's homes are (sys_unix.c)
		home = ri.Cvar_Get( "fs_homepath", "", 0 );
		if ( home->string[0] ) {
			dir = [NSString stringWithUTF8String:home->string];
		} else {
			userHome = getenv( "HOME" );
			bundleId = [NSBundle mainBundle].bundleIdentifier;
			if ( !userHome || !userHome[0] ) {
				return;
			}
			if ( !bundleId || !bundleId.length ) {
				// Launched as a standalone CLI binary outside a .app bundle: keep MTLBinaryArchive active.
				bundleId = @"com.openmohaa.reloaded";
			}
			dir = [[NSString stringWithUTF8String:userHome] stringByAppendingFormat:@"/Library/Caches/%@", bundleId];
		}
		dir = [dir stringByAppendingPathComponent:@"metal"];
		if ( ![fm createDirectoryAtPath:dir withIntermediateDirectories:YES attributes:nil error:&error] ) {
			ri.Printf( PRINT_WARNING, "Metal: no pipeline cache: %s\n", error.localizedDescription.UTF8String );
			return;
		}
		prefix = [NSString stringWithFormat:@"pipelines-%08x.", MB_CacheHash()];
		mb_archivePath = [dir stringByAppendingPathComponent:[prefix stringByAppendingString:@"bin"]];
		mb_keysPath = [dir stringByAppendingPathComponent:[prefix stringByAppendingString:@"keys"]];

		// the caches of other builds, GPUs or OS versions (skip in-flight temp files and recently active siblings)
		NSDate *nowDate = [NSDate date];
		for ( name in [fm contentsOfDirectoryAtPath:dir error:nil] ) {
			if ( [name hasPrefix:@"pipelines-"] && ![name hasPrefix:prefix]
				&& [name rangeOfString:@".tmp"].location == NSNotFound ) {
				NSString *fullPath = [dir stringByAppendingPathComponent:name];
				NSDictionary *attrs = [fm attributesOfItemAtPath:fullPath error:nil];
				NSDate *mtime = attrs[NSFileModificationDate];

				if ( !mtime || [nowDate timeIntervalSinceDate:mtime] > 3600.0 ) {
					[fm removeItemAtPath:fullPath error:nil];
				}
			}
		}

		desc = [MTLBinaryArchiveDescriptor new];
		if ( [fm fileExistsAtPath:mb_archivePath] ) {
			desc.url = [NSURL fileURLWithPath:mb_archivePath];
		}
		mb_archive = [mb_device newBinaryArchiveWithDescriptor:desc error:&error];
		if ( !mb_archive && desc.url ) {
			ri.Printf( PRINT_WARNING, "Metal: pipeline cache unreadable, starting a new one: %s\n", error.localizedDescription.UTF8String );
			[fm removeItemAtPath:mb_keysPath error:nil];
			desc.url = nil;
			mb_archive = [mb_device newBinaryArchiveWithDescriptor:desc error:&error];
		}
		if ( !mb_archive ) {
			ri.Printf( PRINT_WARNING, "Metal: no pipeline cache: %s\n", error.localizedDescription.UTF8String );
			return;
		}
		mb_archive.label = @"pipeline cache";
		mb_archiveDescs = [NSMutableArray new];
	}
}

// Disk keys that need the optional vertex functions come first. Keep them
// across cache rewrites even if this process never enables motion vectors.
static uint32_t mb_deferredKeys[MB_PIPELINE_SLOTS];
static int mb_numDeferred, mb_diskDeferred;

static void MB_DeferTemporalKey( uint32_t key )
{
	for ( int i = 0; i < mb_numDeferred; ++i ) {
		if ( mb_deferredKeys[i] == key ) {
			return;
		}
	}
	if ( mb_numDeferred < MB_PIPELINE_SLOTS ) {
		mb_deferredKeys[mb_numDeferred++] = key;
	}
}

static void MB_PrecacheDeferred( void )
{
	for ( int i = 0; i < mb_numDeferred; ++i ) {
		MB_PrecacheKey( mb_deferredKeys[i] );
	}
	mb_numDeferred = mb_diskDeferred = 0;
}

/*
** MB_PrewarmPipelines
**
** Creates the pipelines the cache lists (once per process, after the shader library is loaded): those in the archive
** at once, the others compiled in parallel on Metal's threads; the special ones in the background, the game's start
** doesn't wait for them.
*/
static void MB_PrewarmPipelines( void )
{
	static qboolean done;
	uint32_t header[3], key;
	uint64_t t0;
	FILE *f;
	int i, nkeys, count, cached;

	if ( done || !mb_archive ) {
		return;
	}
	done = qtrue;

	f = fopen( mb_keysPath.fileSystemRepresentation, "rb" );
	if ( !f ) {
		return;
	}
	t0 = mach_absolute_time();
	count = mb_numCacheKeys;
	cached = mb_statArchiveHits;
	mb_prewarming = qtrue;
	if ( fread( header, sizeof( header ), 1, f ) == 1 && header[0] == MB_CACHE_MAGIC && header[1] == MB_CACHE_VERSION ) {
		const int prewarmLimit = MB_PIPELINE_SLOTS * 3 / 4;

		nkeys = header[2] < MB_PIPELINE_SLOTS ? (int)header[2] : MB_PIPELINE_SLOTS;
		for ( i = 0; i < nkeys && fread( &key, sizeof( key ), 1, f ) == 1; i++ ) {
			if ( !MB_ValidPipelineKey( key ) ) {
				continue;
			}
			if ( MB_PipelineWritesVelocity( key ) ) {
				MB_DeferTemporalKey( key );
			} else if ( mb_numPipelines + mb_numPrecache < prewarmLimit ) {
				MB_PrecacheKey( key );
			}
		}
	}
	mb_diskDeferred = mb_numDeferred;
	fclose( f );
	MB_PrecacheFinish( qfalse );
	mb_prewarming = qfalse;

	ri.Printf( PRINT_ALL, "Metal: %d pipelines created up front (%d from the pipeline cache) in %.1f ms, %d more in the background\n",
		mb_numCacheKeys - count, mb_statArchiveHits - cached,
		MB_TicksMs( mach_absolute_time() - t0 ), mb_numCachedSpecials );
}

/*
** MB_SavePipelineCache
**
** When a pipeline was compiled since the archive was read or written, writes a new archive with every pipeline created
** (to a temporary file, then renamed over the old one, which the archive read at startup may still have mapped; a
** failure leaves the old one); and the keys file when the list grew. A key the archive lacks is compiled up front by
** the next run, never in play, so the keys are written even when the archive isn't.
*/
static void MB_SavePipelineCache( void )
{
	id<MTLBinaryArchive> archive;
	MTLRenderPipelineDescriptor *desc;
	NSString *tmp;
	NSError *error = nil;
	uint32_t header[3];
	uint32_t outKeys[MB_PIPELINE_SLOTS];
	int outCount, i;
	FILE *f;

	if ( !mb_archive || ( !mb_archiveDirty && !mb_keysDirty ) ) {
		return;
	}

	@autoreleasepool {
		if ( mb_archiveDirty ) {
			archive = [mb_device newBinaryArchiveWithDescriptor:[MTLBinaryArchiveDescriptor new] error:&error];
			for ( desc in mb_archiveDescs ) {
				if ( archive && ![archive addRenderPipelineFunctionsWithDescriptor:desc error:&error] ) {
					ri.Printf( PRINT_WARNING, "Metal: pipeline cache: %s\n", error.localizedDescription.UTF8String );
				}
			}

			tmp = [NSString stringWithFormat:@"%@.tmp.%d", mb_archivePath, (int)getpid()];
			error = nil;
			if ( archive && [archive serializeToURL:[NSURL fileURLWithPath:tmp] error:&error]
				&& !rename( tmp.fileSystemRepresentation, mb_archivePath.fileSystemRepresentation ) ) {
				mb_archiveDirty = qfalse;
			} else {
				ri.Printf( PRINT_ALL, "Metal: pipeline cache not written: %s\n", error ? error.localizedDescription.UTF8String : strerror( errno ) );
				unlink( tmp.fileSystemRepresentation );
			}
		}

		if ( mb_keysDirty ) {
			outCount = 0;
			for ( i = 0; i < mb_numCacheKeys && outCount < MB_PIPELINE_SLOTS; i++ ) {
				outKeys[outCount++] = mb_cacheKeys[i];
			}
			for ( i = 0; i < mb_diskDeferred && outCount < MB_PIPELINE_SLOTS; i++ ) {
				outKeys[outCount++] = mb_deferredKeys[i];
			}
			// Preserve disk-cached specials cancelled before background compilation finished.
			for ( i = 0; i < mb_numCachedSpecials && outCount < MB_PIPELINE_SLOTS; i++ ) {
				uint32_t k = mb_cachedSpecialKeys[i];

				if ( mb_pipelines[MB_PipelineSlot( k )].key != k + 1 ) {
					outKeys[outCount++] = k;
				}
			}

			tmp = [NSString stringWithFormat:@"%@.tmp.%d", mb_keysPath, (int)getpid()];
			f = fopen( tmp.fileSystemRepresentation, "wb" );
			if ( !f ) {
				ri.Printf( PRINT_WARNING, "Metal: pipeline keys not written: %s\n", strerror( errno ) );
				return;
			}
			header[0] = MB_CACHE_MAGIC;
			header[1] = MB_CACHE_VERSION;
			header[2] = (uint32_t)outCount;
			qboolean ok = fwrite( header, sizeof( header ), 1, f ) == 1
				&& ( outCount == 0 || fwrite( outKeys, sizeof( outKeys[0] ), (size_t)outCount, f ) == (size_t)outCount );
			if ( fclose( f ) != 0 ) {
				ok = qfalse;
			}
			if ( ok && rename( tmp.fileSystemRepresentation, mb_keysPath.fileSystemRepresentation ) == 0 ) {
				mb_keysDirty = qfalse;
			} else {
				ri.Printf( PRINT_WARNING, "Metal: pipeline keys not written: %s\n", strerror( errno ) );
				unlink( tmp.fileSystemRepresentation );
			}
		}
	}
}

/*
=============================================================

PIPELINES, DEPTH/STENCIL STATES, SAMPLERS

=============================================================
*/

// key bits: 0-1 texture units, 2 alpha test, 3 blend, 4-7 src factor, 8-11 dst factor, 12-15 color write
// mask (MTLColorWriteMask >> 0, alpha never set), 16 clear pipeline, 17 skinning vertex shader, 18 the temporal
// path's scene pass (its second attachment, the motion vectors: written by the draws that write color without
// blending, with the temporal shaders), 19-30 the modes a special pipeline's fragment shader is made for
// (mb_fixedModes: MB_SpecialKey), 31 it is a special one
#define MB_PIPE_CLEAR		( 1u << 16 )
#define MB_PIPE_SKIN		( 1u << 17 )
#define MB_PIPE_TEMPORAL	( 1u << 18 )
#define MB_PIPE_MODES_SHIFT	19
#define MB_PIPE_MODES		0xfffu
#define MB_PIPE_FOG			( 1u << 28 )
#define MB_PIPE_SPECIAL		( 1u << 31 )

/*
** MB_PipelineSolid
**
** A draw without blending over all three colors. The target's alpha is always 1 and was left out of the color mask, which
** made every draw look translucent to the GPU (what is under it had to be drawn for its alpha): no hidden surface
** removal. Such a draw writes the 1 as well instead (mb_solid in tr_mtl_stage.metal), and what it covers isn't drawn.
*/
static qboolean MB_PipelineSolid( uint32_t key )
{
	return !( key & ( 1u << 3 ) ) && ( ( key >> 12 ) & 15 ) == ( MTLColorWriteMaskRed | MTLColorWriteMaskGreen | MTLColorWriteMaskBlue );
}

// Of a pipeline key's fragment shader. A special key's is made on the special pipelines' queue too: nothing of it is kept.
static id<MTLFunction> MB_StageFragmentFunction( uint32_t key, qboolean temporal )
{
	uint32_t texMask = key & 3;
	qboolean alphaTest = ( key >> 2 ) & 1;
	bool solid = MB_PipelineSolid( key );
	int index = ( key & 7 ) | ( solid ? 8 : 0 );
	__strong id<MTLFunction> *functions = temporal ? mb_stageTemporalFS : mb_stageFS;

	if ( key & MB_PIPE_SPECIAL ) {
		MTLFunctionConstantValues *values = [MTLFunctionConstantValues new];
		uint32_t modes = ( key >> MB_PIPE_MODES_SHIFT ) & MB_PIPE_MODES;
		bool discard = alphaTest ? true : false;

		[values setConstantValue:&texMask type:MTLDataTypeUInt atIndex:0];
		[values setConstantValue:&discard type:MTLDataTypeBool atIndex:1];
		[values setConstantValue:&modes type:MTLDataTypeUInt atIndex:2];
		[values setConstantValue:&solid type:MTLDataTypeBool atIndex:3];
		return [mb_library newFunctionWithName:temporal ? @"mb_stage_temporal_fs" : @"mb_stage_fs" constantValues:values error:nil];
	}

	if ( !functions[index] ) {
		MTLFunctionConstantValues *values = [MTLFunctionConstantValues new];
		uint32_t mask = texMask;
		bool discard = alphaTest ? true : false;
		NSError *error = nil;

		[values setConstantValue:&mask type:MTLDataTypeUInt atIndex:0];
		[values setConstantValue:&discard type:MTLDataTypeBool atIndex:1];
		[values setConstantValue:&solid type:MTLDataTypeBool atIndex:3];
		functions[index] = [mb_library newFunctionWithName:temporal ? @"mb_stage_temporal_fs" : @"mb_stage_fs"
			constantValues:values error:&error];
		if ( !functions[index] ) {
			ri.Printf( PRINT_WARNING, "Metal: stage shader variant %d%s failed: %s\n", index, temporal ? " (temporal)" : "",
				error.localizedDescription.UTF8String );
		}
	}
	return functions[index];
}

static qboolean MB_PipelineWritesVelocity( uint32_t key )
{
	return ( key & MB_PIPE_TEMPORAL ) && !( key & ( MB_PIPE_CLEAR | ( 1u << 3 ) ) ) && ( ( key >> 12 ) & 15 );
}

static uint32_t MB_PipelineKey( void )
{
	uint32_t key = mb_texMask;

	if ( mb_alphaTest && mb_alphaFunc != MB_ALWAYS ) {
		key |= 1u << 2;
	}
	if ( mb_blend ) {
		key |= ( 1u << 3 ) | ( (uint32_t)mb_srcBlend << 4 ) | ( (uint32_t)mb_dstBlend << 8 );
	}
	key |= mb_colorMask << 12;
	if ( mb_skinDraw ) {
		key |= MB_PIPE_SKIN;
	}
	if ( mb_temporalPass ) {
		key |= MB_PIPE_TEMPORAL;
	}
	return key;
}

static qboolean MB_ValidPipelineKey( uint32_t key )
{
	const uint32_t numBlend = (uint32_t)( sizeof( mb_blendFactors ) / sizeof( mb_blendFactors[0] ) );
	uint32_t colorMask = ( key >> 12 ) & 15;

	if ( colorMask & MTLColorWriteMaskAlpha ) {
		return qfalse;
	}
	if ( key & MB_PIPE_CLEAR ) {
		return ( key & ~( MB_PIPE_CLEAR | MB_PIPE_TEMPORAL | ( 15u << 12 ) ) ) == 0 ? qtrue : qfalse;
	}
	if ( key & ( 1u << 3 ) ) {
		if ( ( ( key >> 4 ) & 15 ) >= numBlend || ( ( key >> 8 ) & 15 ) >= numBlend ) {
			return qfalse;
		}
	} else if ( key & ( 0xffu << 4 ) ) {
		return qfalse;
	}
	if ( key & MB_PIPE_SPECIAL ) {
		uint32_t modes = ( key >> MB_PIPE_MODES_SHIFT ) & MB_PIPE_MODES;

		if ( ( modes & 7 ) > MB_ENV_COMBINE || ( ( modes >> 3 ) & 7 ) > MB_ENV_COMBINE ) {
			return qfalse;
		}
	} else if ( ( key >> MB_PIPE_MODES_SHIFT ) & MB_PIPE_MODES ) {
		return qfalse;
	}
	return qtrue;
}

/*
** MB_PipelineDescriptor
**
** The descriptor of a stage/clear pipeline key, nil if invalid or its functions failed.
*/
static MTLRenderPipelineDescriptor *MB_PipelineDescriptor( uint32_t key )
{
	MTLRenderPipelineDescriptor *desc;
	MTLRenderPipelineColorAttachmentDescriptor *color;

	if ( !MB_ValidPipelineKey( key ) ) {
		return nil;
	}
	desc = [MTLRenderPipelineDescriptor new];
	color = desc.colorAttachments[0];

	if ( key & MB_PIPE_CLEAR ) {
		desc.label = @"clear";
		desc.vertexFunction = mb_clearVS;
		desc.fragmentFunction = mb_clearFS;
	} else if ( MB_PipelineWritesVelocity( key ) ) {
		desc.label = ( key & MB_PIPE_SKIN ) ? @"skin (temporal)" : @"stage (temporal)";
		desc.vertexFunction = ( key & MB_PIPE_SKIN ) ? mb_skinTemporalVS : mb_stageTemporalVS;
		desc.fragmentFunction = MB_StageFragmentFunction( key, qtrue );
		if ( !desc.vertexFunction || !desc.fragmentFunction ) {
			return nil;
		}
	} else {
		desc.label = ( key & MB_PIPE_SKIN ) ? @"skin" : @"stage";
		desc.vertexFunction = ( key & MB_PIPE_SKIN ) ? mb_skinVS : mb_stageVS;
		desc.fragmentFunction = MB_StageFragmentFunction( key, qfalse );
		if ( !desc.vertexFunction || !desc.fragmentFunction ) {
			return nil;
		}
	}
	if ( key & MB_PIPE_TEMPORAL ) {
		desc.colorAttachments[1].pixelFormat = MTLPixelFormatRG16Float;
		desc.colorAttachments[1].writeMask = MB_PipelineWritesVelocity( key )
			? MTLColorWriteMaskRed | MTLColorWriteMaskGreen : MTLColorWriteMaskNone;
	}

	color.pixelFormat = MTLPixelFormatRGBA8Unorm;
	color.writeMask = MB_PipelineSolid( key ) ? MTLColorWriteMaskAll : ( key >> 12 ) & 15;
	if ( !( key & MB_PIPE_CLEAR ) && ( key & ( 1u << 3 ) ) ) {
		color.blendingEnabled = YES;
		color.sourceRGBBlendFactor = color.sourceAlphaBlendFactor = mb_blendFactors[( key >> 4 ) & 15];
		color.destinationRGBBlendFactor = color.destinationAlphaBlendFactor = mb_blendFactors[( key >> 8 ) & 15];
		color.rgbBlendOperation = color.alphaBlendOperation = MTLBlendOperationAdd;
	}
	desc.depthAttachmentPixelFormat = MTLPixelFormatDepth32Float_Stencil8;
	desc.stencilAttachmentPixelFormat = MTLPixelFormatDepth32Float_Stencil8;
	return desc;
}

// main-thread time spent creating pipelines (r_metalPresentStats)
static void MB_PipelineTime( uint64_t ticks )
{
	mb_statPipelineTime += ticks;
	if ( ticks > mb_statPipelineMax ) {
		mb_statPipelineMax = ticks;
	}
}

// the key's slot in mb_pipelines, or the empty slot it goes into
static uint32_t MB_PipelineSlot( uint32_t key )
{
	uint32_t i = ( ( key * 2654435761u ) >> 22 ) & ( MB_PIPELINE_SLOTS - 1 );
	int n;

	for ( n = 0; n < MB_PIPELINE_SLOTS; n++, i = ( i + 1 ) & ( MB_PIPELINE_SLOTS - 1 ) ) {
		if ( !mb_pipelines[i].key || mb_pipelines[i].key == key + 1 ) {
			return i;
		}
	}
	return i;
}

static qboolean MB_SetPipeline( uint32_t key, id<MTLRenderPipelineState> pipeline, qboolean fromCache )
{
	uint32_t i = MB_PipelineSlot( key );

	if ( mb_pipelines[i].key == key + 1 ) {
		return qtrue;
	}
	if ( mb_pipelines[i].key || mb_numPipelines >= MB_PIPELINE_SLOTS - 1 ) {
		return qfalse;
	}
	mb_pipelines[i].object = (__bridge_retained void *)pipeline;
	mb_pipelines[i].key = key + 1;
	mb_numPipelines++;
	mb_statPipelines++;
	if ( mb_numCacheKeys < MB_PIPELINE_SLOTS ) {
		mb_cacheKeys[mb_numCacheKeys++] = key;		// for the pipeline cache
	}
	if ( !fromCache ) {
		mb_keysDirty = qtrue;
	}
	return qtrue;
}

static qboolean MB_AskSpecial( uint32_t key, qboolean cached );

/*
** MB_PrecacheKey
**
** Creates a key's pipeline ahead of its first draw: from the archive at once, else compiled on Metal's threads; a special
** one (the pipeline cache's) in the background.
*/
static void MB_PrecacheKey( uint32_t key )
{
	MTLRenderPipelineDescriptor *desc;
	id<MTLRenderPipelineState> pipeline;
	dispatch_semaphore_t done;
	uint64_t t0;
	uint32_t slot;
	int i, n;

	slot = MB_PipelineSlot( key );
	if ( mb_pipelines[slot].key == key + 1 ) {
		return;
	}
	if ( key & MB_PIPE_SPECIAL ) {
		if ( MB_AskSpecial( key, qtrue ) && mb_numCachedSpecials < MB_PIPELINE_SLOTS ) {
			mb_cachedSpecialKeys[mb_numCachedSpecials++] = key;
		}
		return;
	}
	for ( i = 0; i < mb_numPrecache; i++ ) {
		if ( mb_precacheKeys[i] == key && mb_precacheDone[i] ) {
			return;
		}
	}
	if ( mb_numPrecache == MB_PRECACHE_SLOTS ) {
		MB_PrecacheWaitAll();
	}

	@autoreleasepool {
		t0 = mach_absolute_time();
		desc = MB_PipelineDescriptor( key );
		if ( !desc ) {
			return;
		}
		pipeline = MB_ArchivePipeline( desc );
		if ( pipeline ) {
			MB_PipelineTime( mach_absolute_time() - t0 );
			if ( !MB_SetPipeline( key, pipeline, mb_prewarming ) ) {
				[mb_archiveDescs removeObjectIdenticalTo:desc];
			}
			return;
		}

		n = mb_numPrecache++;
		mb_precacheSubmit[n] = t0;
		mb_precacheKeys[n] = key;
		mb_precacheDescs[n] = desc;
		done = mb_precacheDone[n] = dispatch_semaphore_create( 0 );
		[mb_device newRenderPipelineStateWithDescriptor:desc completionHandler:^( id<MTLRenderPipelineState> result, NSError *error ) {
			mb_precacheResults[n] = result;
			mb_precacheErrors[n] = error;
			mb_precacheEnd[n] = mach_absolute_time();
			dispatch_semaphore_signal( done );
		}];
		MB_PipelineTime( mach_absolute_time() - t0 );	// what the main thread spent on it
	}
}

/*
** MB_PrecacheComplete
**
** Waits for a slot's compile and installs its pipeline.
*/
static void MB_PrecacheComplete( int n )
{
	dispatch_semaphore_wait( mb_precacheDone[n], DISPATCH_TIME_FOREVER );
	if ( mb_precacheResults[n] ) {
		if ( MB_SetPipeline( mb_precacheKeys[n], mb_precacheResults[n], mb_prewarming ) ) {
			mb_statPipelinesAhead++;
			mb_precacheCompiled++;
			if ( mb_precacheEnd[n] - mb_precacheSubmit[n] > mb_precacheSlowest ) {
				mb_precacheSlowest = mb_precacheEnd[n] - mb_precacheSubmit[n];
			}
		} else {
			[mb_archiveDescs removeObjectIdenticalTo:mb_precacheDescs[n]];
		}
	} else {
		ri.Printf( PRINT_WARNING, "Metal: pipeline 0x%x failed: %s\n", mb_precacheKeys[n],
			mb_precacheErrors[n].localizedDescription.UTF8String );
		[mb_archiveDescs removeObjectIdenticalTo:mb_precacheDescs[n]];
	}
	mb_precacheDone[n] = nil;
	mb_precacheDescs[n] = nil;
	mb_precacheResults[n] = nil;
	mb_precacheErrors[n] = nil;
}

static void MB_PrecacheWaitAll( void )
{
	int i;

	for ( i = 0; i < mb_numPrecache; i++ ) {
		if ( mb_precacheDone[i] ) {
			MB_PrecacheComplete( i );
		}
	}
	mb_numPrecache = 0;
}

/*
** MB_PrecacheFinish
**
** Waits for every pipeline still compiling; report: prints what was compiled since the last call.
*/
static void MB_PrecacheFinish( qboolean report )
{
	uint64_t t0 = mach_absolute_time();

	MB_PrecacheWaitAll();
	if ( report && mb_precacheCompiled ) {
		ri.Printf( PRINT_ALL, "Metal: %d pipelines compiled ahead of their first draw (the slowest in %.1f ms; %.1f ms waited for at the end)\n",
			mb_precacheCompiled, MB_TicksMs( mb_precacheSlowest ), MB_TicksMs( mach_absolute_time() - t0 ) );
	}
	mb_precacheCompiled = 0;
	mb_precacheSlowest = 0;
}

/*
** mbPrecachePipeline
**
** The pipeline MB_PipelineKey gives for that state with the color mask on, for units 0..numUnits-1 bound (none: 0,
** an untextured draw).
*/
void mbPrecachePipeline( int numUnits, qboolean alphaTest, qboolean blend, int sfactor, int dfactor, qboolean skin )
{
	uint32_t key = numUnits <= 0 ? 0 : ( numUnits > 1 && mbMultitexture ) ? 3 : 1;

	if ( !mb_library || ( skin && !mb_skinVS ) ) {
		return;
	}
	if ( alphaTest ) {
		key |= 1u << 2;
	}
	if ( blend ) {
		key |= ( 1u << 3 ) | ( (uint32_t)MB_BlendIndex( sfactor ) << 4 ) | ( (uint32_t)MB_BlendIndex( dfactor ) << 8 );
	}
	key |= (uint32_t)( MTLColorWriteMaskRed | MTLColorWriteMaskGreen | MTLColorWriteMaskBlue ) << 12;
	if ( skin ) {
		key |= MB_PIPE_SKIN;
	}
	MB_PrecacheKey( key );
	if ( mb_temporalEffects & MB_TEMPORAL_VECTORS ) {
		MB_PrecacheKey( key | MB_PIPE_TEMPORAL );	// its scene's variant
	} else {
		MB_DeferTemporalKey( key | MB_PIPE_TEMPORAL );
	}
}

/*
** MB_OptimizeTextures
**
** The world's and the models' images as the GPU reads them best (Metal's own layout and lossless compression, the same
** texels): 2 to 4% off a frame's GPU time at 3840x1884, for ~5 ms of it once a level. Those with mipmaps only: the
** others (lightmaps, the UI's) can get new texels in play, which a texture laid out for the GPU takes more slowly.
** Committed and waited for here so the ~5 ms blit completes behind the load screen rather than stalling the first frame.
*/
static void MB_OptimizeTextures( void )
{
	int optimizedTo = 0;
	int i;

	@autoreleasepool {
		for ( i = 0; i < mb_maxTextures; i++ ) {
			mbTexture_t *t = &mb_textures[i];

			if ( t->allocated && t->texture && ( t->levels > 1 || t->immutable ) && t->definedLevels == t->levels
				&& !t->optimized && !t->gpuOnly && !t->dynamic && t->ringCount == 0 ) {
				id<MTLBlitCommandEncoder> blit = MB_UploadBlit();

				if ( !blit ) {
					break;
				}
				[blit optimizeContentsForGPUAccess:MB_OBJ( t->texture )];
				optimizedTo = i + 1;
			}
		}
		if ( optimizedTo > 0 && mb_uploadCmd ) {
			id<MTLCommandBuffer> cmd = MB_UploadCommands();

			mb_uploadCmd = nil;
			[cmd commit];
			MB_WaitSubmission( cmd );
			[cmd waitUntilCompleted];
			if ( cmd.status == MTLCommandBufferStatusCompleted ) {
				for ( i = 0; i < optimizedTo; i++ ) {
					mbTexture_t *t = &mb_textures[i];

					if ( t->allocated && t->texture && ( t->levels > 1 || t->immutable ) && t->definedLevels == t->levels
						&& !t->optimized && !t->gpuOnly && !t->dynamic && t->ringCount == 0 ) {
						t->optimized = qtrue;
					}
				}
			}
		}
	}
}

/*
** mbPrecacheFinish
*/
void mbPrecacheFinish( void )
{
	MB_PrecacheFinish( qtrue );
	MB_OptimizeTextures();
}

/*
** MB_Pipeline
**
** The pipeline of a key: created at its first draw if nothing created it ahead (waited for if it is compiling).
*/
static void *MB_Pipeline( uint32_t key )
{
	uint32_t i = MB_PipelineSlot( key );
	id<MTLRenderPipelineState> pipeline;
	MTLRenderPipelineDescriptor *desc;
	NSError *error = nil;
	uint64_t t0;
	int n;

	if ( mb_pipelines[i].key == key + 1 ) {
		return mb_pipelines[i].object;
	}

	for ( n = 0; n < mb_numPrecache; n++ ) {
		if ( mb_precacheKeys[n] == key && mb_precacheDone[n] ) {
			MB_PrecacheComplete( n );
			i = MB_PipelineSlot( key );
			if ( mb_pipelines[i].key == key + 1 ) {
				return mb_pipelines[i].object;
			}
			break;
		}
	}

	@autoreleasepool {
		t0 = mach_absolute_time();
		desc = MB_PipelineDescriptor( key );
		pipeline = desc ? MB_NewRenderPipeline( desc, &error ) : nil;
		t0 = mach_absolute_time() - t0;
		if ( !pipeline ) {
			if ( desc ) {
				ri.Printf( PRINT_WARNING, "Metal: pipeline 0x%x failed: %s\n", key, error.localizedDescription.UTF8String );
			}
			return NULL;
		}
		MB_PipelineTime( t0 );
		mb_statPipelinesAtDraw++;
		ri.Printf( PRINT_DEVELOPER, "Metal: pipeline 0x%x created at its first draw in %.2f ms\n", key, MB_TicksMs( t0 ) );
		if ( !MB_SetPipeline( key, pipeline, qfalse ) ) {
			[mb_archiveDescs removeObjectIdenticalTo:desc];
			ri.Printf( PRINT_WARNING, "Metal: pipeline cache table full (0x%x)\n", key );
			if ( mb_fallbackPipeline ) {
				MB_Retire( mb_fallbackPipeline );
			}
			mb_fallbackPipeline = pipeline;
			return (__bridge void *)pipeline;
		}
	}
	return mb_pipelines[MB_PipelineSlot( key )].object;
}

/*
** Special pipelines
**
** The general pipelines pick the texenv modes, the alpha function and fog for every pixel, from the uniforms. A special
** one has them fixed: at 3840x1884 a frame of mohdm5 takes the GPU 1.0 ms with them, not 2.0. Any combination a draw asks
** for is made on a queue of its own, so nothing waits: the general pipeline draws until it is there, the same picture
** but for a last bit here and there. The pipeline cache keeps both kinds, the next run makes them as it starts.
*/
typedef struct {
	uint32_t	key;
	void		*pipeline;	// retained, NULL: failed
	void		*desc;		// retained
	qboolean	compiled;	// the archive lacked it
	qboolean	cached;		// listed in the keys file at startup
} mbSpecial_t;

static dispatch_queue_t		mb_specialQueue;
static os_unfair_lock		mb_specialLock = OS_UNFAIR_LOCK_INIT;
static mbSpecial_t			mb_specials[MB_PIPELINE_SLOTS];		// made, not yet installed; guarded by mb_specialLock
static _Atomic int			mb_numSpecials;
static uint32_t				mb_specialAsked[MB_PIPELINE_SLOTS];	// key + 1, as mb_pipelines
static int					mb_numSpecialsAsked;
static _Atomic qboolean		mb_specialQuit;
static int					mb_statSpecials;

// Work that nothing waits for, one after the other
static void MB_InBackground( dispatch_block_t work )
{
	if ( !mb_specialQueue ) {
		mb_specialQueue = dispatch_queue_create( "openmohaa.pipelines",
			dispatch_queue_attr_make_with_qos_class( DISPATCH_QUEUE_SERIAL, QOS_CLASS_UTILITY, 0 ) );
	}
	dispatch_async( mb_specialQueue, work );
}

static uint32_t MB_SpecialKey( uint32_t key )
{
	uint32_t modes = 0;
	int u;

	for ( u = 0; u < MB_MAX_UNITS; u++ ) {
		if ( !( key & ( 1u << u ) ) ) {
			continue;
		}
		modes |= (uint32_t)mb_units[u].env << ( 3 * u );
		if ( ( mb_units[u].env == MB_ENV_REPLACE || ( u == 1 && ( key & ( 1u << 2 ) ) ) )
			&& ( mb_texFlags & ( MB_FS_RGB0 << u ) ) ) {
			modes |= 1u << ( 10 + u );		// replace and unit 1's alpha-test early discard look at it
		}
	}
	if ( key & ( 1u << 2 ) ) {
		modes |= (uint32_t)MB_CompareIndex( mb_alphaFunc ) << 6;
	}
	if ( mb_fog ) {
		modes |= 1u << 9;
	}
	return key | modes << MB_PIPE_MODES_SHIFT | MB_PIPE_SPECIAL;
}

// On mb_specialQueue; cached: one of the cache's (preserved in the keys file if cancelled on shutdown)
static void MB_MakeSpecial( uint32_t key, qboolean cached )
{
	MTLRenderPipelineDescriptor *desc;
	id<MTLRenderPipelineState> pipeline = nil;
	mbSpecial_t *special;
	qboolean compiled = qfalse;

	if ( mb_specialQuit ) {
		return;
	}
	@autoreleasepool {
		desc = MB_PipelineDescriptor( key );
		if ( desc && mb_archive ) {
			desc.binaryArchives = @[ mb_archive ];
			pipeline = [mb_device newRenderPipelineStateWithDescriptor:desc options:MTLPipelineOptionFailOnBinaryArchiveMiss
				reflection:nil error:nil];
			desc.binaryArchives = nil;
		}
		if ( desc && !pipeline && !mb_specialQuit ) {
			pipeline = [mb_device newRenderPipelineStateWithDescriptor:desc error:nil];
			compiled = qtrue;
		}
		os_unfair_lock_lock( &mb_specialLock );
		if ( mb_numSpecials < MB_PIPELINE_SLOTS ) {
			special = &mb_specials[mb_numSpecials];
			special->key = key;
			special->pipeline = (__bridge_retained void *)pipeline;
			special->desc = (__bridge_retained void *)desc;
			special->compiled = compiled;
			special->cached = cached;
			mb_numSpecials++;
		}
		os_unfair_lock_unlock( &mb_specialLock );
	}
}

/*
** MB_InstallSpecials
**
** At a frame's end: install up to maxInstall finished special pipelines without holding mb_specialLock
** across table/archive bookkeeping.
*/
static void MB_InstallSpecials( int maxInstall )
{
	mbSpecial_t batch[16];
	int total = 0;

	while ( mb_numSpecials && total < maxInstall ) {
		int count, i;

		os_unfair_lock_lock( &mb_specialLock );
		count = mb_numSpecials;
		if ( count > maxInstall - total ) {
			count = maxInstall - total;
		}
		if ( count > (int)( sizeof( batch ) / sizeof( batch[0] ) ) ) {
			count = (int)( sizeof( batch ) / sizeof( batch[0] ) );
		}
		if ( count > 0 ) {
			memcpy( batch, mb_specials, (size_t)count * sizeof( batch[0] ) );
			mb_numSpecials -= count;
			if ( mb_numSpecials > 0 ) {
				memmove( mb_specials, mb_specials + count, (size_t)mb_numSpecials * sizeof( batch[0] ) );
			}
		}
		os_unfair_lock_unlock( &mb_specialLock );
		if ( !count ) {
			break;
		}
		total += count;
		for ( i = 0; i < count; i++ ) {
			id<MTLRenderPipelineState> pipeline = (__bridge_transfer id<MTLRenderPipelineState>)batch[i].pipeline;
			MTLRenderPipelineDescriptor *desc = (__bridge_transfer MTLRenderPipelineDescriptor *)batch[i].desc;
			uint32_t slot = MB_PipelineSlot( batch[i].key );

			if ( !pipeline || mb_pipelines[slot].key == batch[i].key + 1
				|| mb_numPipelines >= MB_PIPELINE_SLOTS * 3 / 4
				|| !MB_SetPipeline( batch[i].key, pipeline, batch[i].cached ) ) {
				continue;		// failed or table headroom reached: the general one stays
			}
			if ( mb_archive ) {
				[mb_archiveDescs addObject:desc];
				mb_statArchiveLookups++;
				if ( batch[i].compiled ) {
					mb_archiveDirty = qtrue;
				} else {
					mb_statArchiveHits++;
				}
			}
			mb_statSpecials++;
		}
	}
}

// It is made in the background, once. Returns qtrue when queued.
static qboolean MB_AskSpecial( uint32_t key, qboolean cached )
{
	uint32_t i = ( ( key * 2654435761u ) >> 22 ) & ( MB_PIPELINE_SLOTS - 1 );
	int n;

	if ( mb_numSpecialsAsked >= MB_PIPELINE_SLOTS / 4
		|| mb_numPipelines + mb_numSpecialsAsked >= MB_PIPELINE_SLOTS * 3 / 4 ) {
		return qfalse;		// keep ample headroom in mb_pipelines for general pipelines
	}
	for ( n = 0; n < MB_PIPELINE_SLOTS; n++, i = ( i + 1 ) & ( MB_PIPELINE_SLOTS - 1 ) ) {
		if ( !mb_specialAsked[i] ) {
			break;
		}
		if ( mb_specialAsked[i] == key + 1 ) {
			return qfalse;
		}
	}
	if ( n == MB_PIPELINE_SLOTS ) {
		return qfalse;
	}
	mb_numSpecialsAsked++;
	mb_specialAsked[i] = key + 1;
	MB_InBackground( ^{
		MB_MakeSpecial( key, cached );
	} );
	return qtrue;
}

/*
** MB_SpecialPipeline
**
** The special pipeline of a key, NULL while it isn't there.
*/
static void *MB_SpecialPipeline( uint32_t key )
{
	uint32_t i = MB_PipelineSlot( key );

	if ( mb_pipelines[i].key == key + 1 ) {
		return mb_pipelines[i].object;
	}
	MB_AskSpecial( key, qfalse );
	return NULL;
}

/*
** MB_FinishSpecials
**
** At shutdown: the one being made ends, unstarted ones are skipped so shutdown doesn't stall.
*/
static void MB_FinishSpecials( void )
{
	if ( !mb_specialQueue ) {
		return;
	}
	mb_specialQuit = qtrue;
	dispatch_sync( mb_specialQueue, ^{
	} );
	mb_specialQuit = qfalse;
	MB_InstallSpecials( MB_PIPELINE_SLOTS );
	memset( mb_specialAsked, 0, sizeof( mb_specialAsked ) );
	mb_numSpecialsAsked = 0;
}

// key bits: 0 depth test, 1-3 depth func, 4 depth write, 5 stencil test, 6-8 stencil func, 9-11 fail op,
// 12-14 zfail op, 15-17 zpass op, 18-25 read mask, 26-33 write mask
static uint64_t MB_DepthStencilKey( void )
{
	uint64_t key = 0;

	if ( mb_depthTest ) {
		key |= 1 | ( (uint64_t)MB_CompareIndex( mb_depthFunc ) << 1 ) | ( mb_depthWrite ? 1u << 4 : 0 );
	}
	if ( mb_stencilTest ) {
		key |= ( 1u << 5 ) | ( (uint64_t)MB_CompareIndex( mb_stencilFunc ) << 6 )
			| ( (uint64_t)MB_StencilOpIndex( mb_stencilFail ) << 9 )
			| ( (uint64_t)MB_StencilOpIndex( mb_stencilZFail ) << 12 )
			| ( (uint64_t)MB_StencilOpIndex( mb_stencilZPass ) << 15 )
			| ( (uint64_t)( mb_stencilReadMask & 0xff ) << 18 )
			| ( (uint64_t)( mb_stencilWriteMask & 0xff ) << 26 );
	}
	return key;
}

static void *MB_DepthStencilState( uint64_t key )
{
	uint32_t i = (uint32_t)( ( key * 0x9E3779B97F4A7C15ull ) >> 57 ) & ( MB_DS_SLOTS - 1 );
	MTLDepthStencilDescriptor *desc;
	id<MTLDepthStencilState> state;
	int n;

	for ( n = 0; n < MB_DS_SLOTS; n++, i = ( i + 1 ) & ( MB_DS_SLOTS - 1 ) ) {
		if ( !mb_depthStencils[i].key ) {
			break;
		}
		if ( mb_depthStencils[i].key == key + 1 ) {
			return mb_depthStencils[i].object;
		}
	}
	if ( n == MB_DS_SLOTS || mb_numDepthStencils >= MB_DS_SLOTS - 1 ) {
		ri.Error( ERR_FATAL, "Metal: depth/stencil state cache full" );
	}

	@autoreleasepool {
		desc = [MTLDepthStencilDescriptor new];
		if ( key & 1 ) {
			desc.depthCompareFunction = (MTLCompareFunction)( ( key >> 1 ) & 7 );
			desc.depthWriteEnabled = ( key >> 4 ) & 1;
		} else {
			// GL: without the depth test nothing is written to depth either
			desc.depthCompareFunction = MTLCompareFunctionAlways;
			desc.depthWriteEnabled = NO;
		}
		if ( key & ( 1u << 5 ) ) {
			MTLStencilDescriptor *stencil = [MTLStencilDescriptor new];

			stencil.stencilCompareFunction = (MTLCompareFunction)( ( key >> 6 ) & 7 );
			stencil.stencilFailureOperation = (MTLStencilOperation)( ( key >> 9 ) & 7 );
			stencil.depthFailureOperation = (MTLStencilOperation)( ( key >> 12 ) & 7 );
			stencil.depthStencilPassOperation = (MTLStencilOperation)( ( key >> 15 ) & 7 );
			stencil.readMask = ( key >> 18 ) & 0xff;
			stencil.writeMask = ( key >> 26 ) & 0xff;
			desc.frontFaceStencil = stencil;
			desc.backFaceStencil = stencil;
		}
		state = [mb_device newDepthStencilStateWithDescriptor:desc];
	}

	mb_depthStencils[i].key = key + 1;
	mb_depthStencils[i].object = (__bridge_retained void *)state;
	mb_numDepthStencils++;
	return mb_depthStencils[i].object;
}

static int MB_FilterIndex( int filter )
{
	switch ( filter ) {
	case MB_NEAREST:				return 0;
	case MB_LINEAR:					return 1;
	case MB_NEAREST_MIPMAP_NEAREST:	return 2;
	case MB_LINEAR_MIPMAP_NEAREST:	return 3;
	case MB_NEAREST_MIPMAP_LINEAR:	return 4;
	case MB_LINEAR_MIPMAP_LINEAR:	return 5;
	default:						return 1;
	}
}

static void *MB_Sampler( uint32_t key )
{
	NSNumber *cacheKey = @( key );
	id<MTLSamplerState> state = mb_samplers[cacheKey];
	MTLSamplerDescriptor *desc;
	int min;

	if ( state ) {
		return (__bridge void *)state;
	}
	if ( !mb_samplers ) {
		mb_samplers = [NSMutableDictionary new];
	}

	@autoreleasepool {
		desc = [MTLSamplerDescriptor new];
		min = key & 7;
		desc.minFilter = ( min & 1 ) ? MTLSamplerMinMagFilterLinear : MTLSamplerMinMagFilterNearest;
		desc.mipFilter = min < 2 ? MTLSamplerMipFilterNotMipmapped : ( min < 4 ? MTLSamplerMipFilterNearest : MTLSamplerMipFilterLinear );
		desc.magFilter = ( key & 8 ) ? MTLSamplerMinMagFilterLinear : MTLSamplerMinMagFilterNearest;
		desc.sAddressMode = ( key & 16 ) ? MTLSamplerAddressModeClampToEdge : MTLSamplerAddressModeRepeat;
		desc.tAddressMode = ( key & 32 ) ? MTLSamplerAddressModeClampToEdge : MTLSamplerAddressModeRepeat;
		desc.maxAnisotropy = ( ( key >> 6 ) & 31 ) ? ( ( key >> 6 ) & 31 ) : 1;
		desc.lodMinClamp = 0.0f;
		desc.lodMaxClamp = (float)( ( key >> 11 ) & 31 );
		state = [mb_device newSamplerStateWithDescriptor:desc];
	}
	mb_samplers[cacheKey] = state;
	return (__bridge void *)state;
}

static void MB_UpdateSampler( mbTexture_t *t )
{
	uint32_t key;
	int aniso = t->anisotropy < 1 ? 1 : ( t->anisotropy > 16 ? 16 : t->anisotropy );
	int maxLod = t->definedLevels > 1 ? t->definedLevels - 1 : 0;

	key = MB_FilterIndex( t->minFilter )
		| ( t->magFilter == MB_NEAREST ? 0 : 8 )
		| ( t->wrapS == MB_REPEAT ? 0 : 16 )
		| ( t->wrapT == MB_REPEAT ? 0 : 32 )
		| ( aniso << 6 )
		| ( maxLod << 11 );
	t->sampler = MB_Sampler( key );
	t->samplerDirty = qfalse;
}

/*
=============================================================

DEVICE, WINDOW AND FRAME

=============================================================
*/

static id<MTLTexture> MB_NewDepth( MTLTextureUsage usage, MTLStorageMode storage, NSString *label )
{
	MTLTextureDescriptor *desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatDepth32Float_Stencil8
		width:mb_width height:mb_height mipmapped:NO];
	id<MTLTexture> t;

	desc.usage = usage;
	desc.storageMode = storage;
	t = [mb_device newTextureWithDescriptor:desc];
	t.label = label;
	return t;
}

/*
** MB_DepthTarget
**
** The depth target made, or made again: readable by the effects (the temporal path on) or not (as without it). The old one
** goes once the frames that use it are done; a new frame clears depth first anyway.
** Without the effects a frame's depth and stencil are cleared as its pass begins and dropped at its end: they stay in the
** GPU's tiles, with no memory behind them (5 bytes a pixel, 36 MB at 4K). Two things need it: overdraw's count
** (MB_ReadbackStart), and a pass with more geometry than the GPU can hold at once, which fails without (mbEndFrame).
** A fence keeps consecutive scenes' fragment stages ordered without a backing store.
*/
static qboolean MB_DepthTarget( qboolean readable )
{
	qboolean tiles = !readable && !MB_WantPrivateDepth();
	id<MTLTexture> t;

	if ( tiles && !mb_sceneFence ) {
		mb_sceneFence = [mb_device newFence];
		if ( mb_sceneFence ) {
			mb_sceneFence.label = @"scenes";
			mb_sceneFenceArmed = mb_sceneFenceUpdated = qfalse;
		} else {
			mb_depthMemory = qtrue;
			tiles = qfalse;		// without a fence, keep private depth backing for good
		}
	}
	t = MB_NewDepth( MTLTextureUsageRenderTarget | ( readable ? MTLTextureUsageShaderRead : 0 ),
		tiles ? MTLStorageModeMemoryless : MTLStorageModePrivate, @"scene depth" );
	if ( !t ) {
		return qfalse;
	}
	if ( mb_sceneDepth ) {
		MB_Retire( mb_sceneDepth );
	}
	mb_sceneDepth = t;
	mb_depthTiles = tiles;
	mb_depthValid = mb_stencilValid = qfalse;
	return qtrue;
}

/*
** MB_CreateSceneTargets
*/
static qboolean MB_CreateSceneTargets( int width, int height )
{
	@autoreleasepool {
		MTLTextureDescriptor *desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
			width:width height:height mipmapped:NO];

		desc.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
		desc.storageMode = MTLStorageModePrivate;
		mb_sceneColor = [mb_device newTextureWithDescriptor:desc];
		if ( !mb_sceneColor ) {
			return qfalse;
		}
		mb_sceneColor.label = @"scene color";
		mb_sceneColorOther = [mb_device newTextureWithDescriptor:desc];
		if ( mb_sceneColorOther ) {
			mb_sceneColorOther.label = @"scene color (other)";
		}

		mb_width = width;
		mb_height = height;
		if ( !MB_DepthTarget( qfalse ) ) {
			mb_sceneColor = mb_sceneColorOther = nil;
			return qfalse;
		}
	}
	mb_sceneColorValid = qfalse;
	mb_worldView = mb_framePassed = qfalse;
	mb_depthValid = mb_stencilValid = mb_depthLeft = qfalse;
	return qtrue;
}

/*
** MB_CreatePipelines
*/
static qboolean MB_CreatePipelines( void )
{
	NSError *error = nil;
	dispatch_data_t data;
	MTLRenderPipelineDescriptor *desc;

	if ( !mb_library ) {
		data = dispatch_data_create( tr_mtl_metallib, tr_mtl_metallib_len, NULL, DISPATCH_DATA_DESTRUCTOR_DEFAULT );
		mb_library = [mb_device newLibraryWithData:data error:&error];
		if ( !mb_library ) {
			ri.Printf( PRINT_ALL, "mbInit: embedded metallib failed to load: %s\n", error.localizedDescription.UTF8String );
			return qfalse;
		}
		mb_stageVS = [mb_library newFunctionWithName:@"mb_stage_vs"];
		mb_clearVS = [mb_library newFunctionWithName:@"mb_clear_vs"];
		mb_clearFS = [mb_library newFunctionWithName:@"mb_clear_fs"];
		if ( !mb_stageVS || !mb_clearVS || !mb_clearFS ) {
			ri.Printf( PRINT_ALL, "mbInit: the embedded metallib lacks the stage shaders\n" );
			mb_library = nil;
			return qfalse;
		}
		mb_skinVS = [mb_library newFunctionWithName:@"mb_skin_vs"];	// GPU skinning is off without it
	}

	if ( !mb_finalPipeline ) {
		// the layer's pixel format never changes
		desc = [MTLRenderPipelineDescriptor new];
		desc.label = @"final";
		desc.vertexFunction = [mb_library newFunctionWithName:@"mb_final_vs"];
		desc.fragmentFunction = [mb_library newFunctionWithName:@"mb_final_fs"];
		desc.colorAttachments[0].pixelFormat = mb_layer.pixelFormat;
		mb_finalPipeline = MB_NewRenderPipeline( desc, &error );
		if ( !mb_finalPipeline ) {
			ri.Printf( PRINT_ALL, "mbInit: final pipeline failed: %s\n", error.localizedDescription.UTF8String );
			return qfalse;
		}
	}

	if ( !mb_underlayPipeline ) {
		// the last picture as a scene's first draw (every scene loads it if this fails)
		desc = [MTLRenderPipelineDescriptor new];
		desc.label = @"underlay";
		desc.vertexFunction = [mb_library newFunctionWithName:@"mb_final_vs"];
		desc.fragmentFunction = [mb_library newFunctionWithName:@"mb_underlay_fs"];
		desc.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm;
		desc.depthAttachmentPixelFormat = MTLPixelFormatDepth32Float_Stencil8;
		desc.stencilAttachmentPixelFormat = MTLPixelFormatDepth32Float_Stencil8;
		mb_underlayPipeline = desc.fragmentFunction ? MB_NewRenderPipeline( desc, &error ) : nil;
		if ( !mb_underlayPipeline ) {
			ri.Printf( PRINT_WARNING, "Metal: underlay pipeline failed: %s\n", error ? error.localizedDescription.UTF8String : "no function" );
		}
	}

	if ( !mb_blurPipeline ) {
		// the frame blurred (the Reloaded menus then show the game dimmed, not blurred, if this fails); made here, not
		// at the menu's first frame
		desc = [MTLRenderPipelineDescriptor new];
		desc.label = @"frame blur";
		desc.vertexFunction = [mb_library newFunctionWithName:@"mb_blur_vs"];
		desc.fragmentFunction = [mb_library newFunctionWithName:@"mb_blur_fs"];
		desc.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm;
		mb_blurPipeline = MB_NewRenderPipeline( desc, &error );
		if ( !mb_blurPipeline ) {
			ri.Printf( PRINT_WARNING, "Metal: frame blur pipeline failed: %s\n", error.localizedDescription.UTF8String );
		}
	}

	if ( !mb_gaussPipelines[0] || !mb_gaussPipelines[1] ) {
		// the blur's Gaussian, across into a half-float target and down back into the quarter (without both, no blur
		// either)
		static const MTLPixelFormat formats[2] = { MTLPixelFormatRGBA16Float, MTLPixelFormatRGBA8Unorm };
		int j;

		for ( j = 0; j < 2; j++ ) {
			desc = [MTLRenderPipelineDescriptor new];
			desc.label = j ? @"frame blur down" : @"frame blur across";
			desc.vertexFunction = [mb_library newFunctionWithName:@"mb_blur_vs"];
			desc.fragmentFunction = [mb_library newFunctionWithName:@"mb_gauss_fs"];
			desc.colorAttachments[0].pixelFormat = formats[j];
			mb_gaussPipelines[j] = MB_NewRenderPipeline( desc, &error );
			if ( !mb_gaussPipelines[j] ) {
				ri.Printf( PRINT_WARNING, "Metal: frame blur pipeline failed: %s\n", error.localizedDescription.UTF8String );
				mb_gaussPipelines[0] = mb_gaussPipelines[1] = nil;
				break;
			}
		}
	}

	if ( !mb_radarPipeline || !mb_radarFullPipeline ) {
		// the radar's picture for a height (the UI then makes it itself if this fails)
		id<MTLFunction> cells = [mb_library newFunctionWithName:@"mb_radar_cs"], full = [mb_library newFunctionWithName:@"mb_radar_full_cs"];

		mb_radarPipeline = cells ? [mb_device newComputePipelineStateWithFunction:cells error:&error] : nil;
		mb_radarFullPipeline = mb_radarPipeline && full ? [mb_device newComputePipelineStateWithFunction:full error:&error] : nil;
		if ( !mb_radarFullPipeline ) {
			mb_radarPipeline = nil;
			ri.Printf( PRINT_WARNING, "Metal: radar pipelines failed: %s\n", cells && full ? error.localizedDescription.UTF8String : "no function" );
		}
	}

	return qtrue;
}

/*
** MB_ResetState
**
** GL's initial context state (a new window is a new context for the front end).
*/
static void MB_ResetState( void )
{
	int i;

	mb_blend = qfalse;
	mb_srcBlend = MB_BlendIndex( MB_ONE );
	mb_dstBlend = MB_BlendIndex( MB_ZERO );
	mb_depthTest = qfalse;
	mb_depthFunc = MB_LESS;
	mb_depthWrite = qtrue;
	mb_depthNear = 0.0;
	mb_depthFar = 1.0;
	mb_depthFloor = 0.0f;
	mb_depthClamp = qfalse;
	mb_alphaTest = qfalse;
	mb_alphaFunc = MB_ALWAYS;
	mb_alphaRef = 0.0f;
	mb_cull = qfalse;
	mb_cullFace = MB_BACK;
	mb_fillMode = MB_FILL;
	mb_polygonOffset = qfalse;
	mb_offsetFactor = mb_offsetUnits = 0.0f;
	mb_colorMask = MTLColorWriteMaskRed | MTLColorWriteMaskGreen | MTLColorWriteMaskBlue;
	mb_stencilTest = qfalse;
	mb_stencilFunc = MB_ALWAYS;
	mb_stencilRef = 0;
	mb_stencilReadMask = mb_stencilWriteMask = ~0u;
	mb_stencilFail = mb_stencilZFail = mb_stencilZPass = MB_KEEP;
	mb_scissorTest = qfalse;
	mb_viewport[0] = mb_viewport[1] = mb_scissor[0] = mb_scissor[1] = 0;
	mb_viewport[2] = mb_scissor[2] = mb_width;
	mb_viewport[3] = mb_scissor[3] = mb_height;
	mb_fog = qfalse;
	mb_fogColor[0] = mb_fogColor[1] = mb_fogColor[2] = mb_fogColor[3] = 0.0f;
	mb_fogStart = 0.0f;
	mb_fogEnd = 1.0f;
	mb_clipPlaneOn = qfalse;
	mb_clearColor[0] = mb_clearColor[1] = mb_clearColor[2] = mb_clearColor[3] = 0.0f;
	mb_clearDepth = 1.0;
	mb_clearStencil = 0;

	memset( mb_units, 0, sizeof( mb_units ) );
	for ( i = 0; i < MB_MAX_UNITS; i++ ) {
		mb_units[i].env = MB_ENV_MODULATE;
	}
	mb_activeUnit = 0;
	memset( &mb_vertexArray, 0, sizeof( mb_vertexArray ) );
	memset( &mb_colorArray, 0, sizeof( mb_colorArray ) );
	mb_positionCount = 0;

	mb_matrixMode = MB_MODELVIEW;
	mb_modelviewDepth = mb_projectionDepth = 0;
	MB_Identity( mb_modelview[0] );
	MB_Identity( mb_projection[0] );

	memset( &mb_vsu, 0, sizeof( mb_vsu ) );
	mb_vsu.color[0] = mb_vsu.color[1] = mb_vsu.color[2] = mb_vsu.color[3] = 1.0f;
	mb_vsuTransformValid = qfalse;

	mb_pendingClear = 0;
	mb_dirty = MB_DIRTY_ALL;
}

static void MB_LatencyTime( uint64_t seq, int which, CFTimeInterval t, uint64_t drawableID );
static void MB_LatencyNotPresented( uint64_t seq );
static void MB_LatencyLateCommit( uint64_t seq );

/*
** MB_UpdateFinal
**
** Rebakes the CPU FP32 per-channel final-grade LUT only when gamma, contrast or vibrance changes.
** When vibrance != 1.0, bakes pow(2.2) into the LUT so the fragment shader runs 3x pow() instead of 6x
** while keeping full FP32 precision near black (avoiding FP16 subnormal banding).
*/
static void MB_UpdateFinal( float contrast, float vibrance )
{
	qboolean hasContrast = contrast != 1.0f;
	qboolean hasVibrance = vibrance != 1.0f;
	int i;

	if ( mb_finalBuiltGen == mb_gammaGen && mb_finalBuiltContrast == contrast && mb_finalBuiltVibrance == vibrance ) {
		return;
	}

	for ( i = 0; i < 256; i++ ) {
		float r = (float)mb_gammaRamp[i][0] / 255.0f;
		float g = (float)mb_gammaRamp[i][1] / 255.0f;
		float b = (float)mb_gammaRamp[i][2] / 255.0f;

		if ( hasContrast ) {
			r = fmaxf( ( r - 0.5f ) * contrast + 0.5f, 0.0f );
			g = fmaxf( ( g - 0.5f ) * contrast + 0.5f, 0.0f );
			b = fmaxf( ( b - 0.5f ) * contrast + 0.5f, 0.0f );
		}
		if ( hasVibrance ) {
			r = powf( r, 2.2f );
			g = powf( g, 2.2f );
			b = powf( b, 2.2f );
		}
		mb_final.lutR[i] = r;
		mb_final.lutG[i] = g;
		mb_final.lutB[i] = b;
	}
	mb_final.vibrance = vibrance;
	mb_final.hasVibrance = hasVibrance ? 1u : 0u;
	mb_final.pad[0] = mb_final.pad[1] = 0.0f;
	mb_finalBuiltGen = mb_gammaGen;
	mb_finalBuiltContrast = contrast;
	mb_finalBuiltVibrance = vibrance;
}

/*
** MB_EncodeFinal
**
** The final pass: the scene through the gamma ramp and the grade into the drawable, with the presented handlers.
** Encoded into the frame's command buffer, or into a late present's on the drawable thread.
*/
static void MB_EncodeFinal( id<MTLCommandBuffer> cmd, id<CAMetalDrawable> drawable, id<MTLTexture> scene,
	const mbFinal_t *fin, uint64_t latency, int stats )
{
	MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
	id<MTLRenderCommandEncoder> enc;

	pass.colorAttachments[0].texture = drawable.texture;
	pass.colorAttachments[0].loadAction = MTLLoadActionDontCare;
	pass.colorAttachments[0].storeAction = MTLStoreActionStore;
	enc = [cmd renderCommandEncoderWithDescriptor:pass];
	[enc setRenderPipelineState:mb_finalPipeline];
	[enc setFragmentTexture:scene atIndex:0];
	[enc setFragmentBytes:fin length:sizeof( *fin ) atIndex:0];
	[enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
	[enc endEncoding];
	if ( stats ) {
		mb_statTracked++;
	}
	if ( stats || latency ) {
		uint64_t generation = mb_statsGeneration;

		[drawable addPresentedHandler:^( id<MTLDrawable> shown ) {
			CFTimeInterval time = shown.presentedTime;

			if ( stats && time > 0.0 ) {
				os_unfair_lock_lock( &mb_latencyLock );
				if ( generation == mb_statsGeneration ) {
					mb_statShown++;
				}
				os_unfair_lock_unlock( &mb_latencyLock );
			}
			if ( latency ) {
				MB_LatencyTime( latency, MB_LAT_PRESENT, time, shown.drawableID );
			}
		}];
	}
}

/*
** MB_PresentLate
**
** A late present gets its drawable: encode the frame's final pass and present (the command buffer runs right after
** the frame's own, before anything the next frame commits).
*/
static void MB_PresentLate( id<MTLCommandBuffer> cmd, id<CAMetalDrawable> drawable, id<MTLTexture> scene,
	const mbFinal_t *fin, uint64_t latency, int stats )
{
	MB_EncodeFinal( cmd, drawable, scene, fin, latency, stats );
	[cmd presentDrawable:drawable];
	if ( latency ) {
		[cmd addCompletedHandler:^( id<MTLCommandBuffer> buffer ) {
			MB_LatencyTime( latency, MB_LAT_LATE_GPU, buffer.GPUEndTime, 0 );
		}];
		MB_LatencyLateCommit( latency );
	}
	[cmd commit];
	mb_statLate++;
}

// A composited window on a 24..125 Hz display (8..41.7 ms refresh) needs ~1/4-refresh
// spacing when uncapped so WindowServer's 2-drawable queue doesn't saturate and latch to VBlank.
static qboolean MB_SpacedWindow( void )
{
	return mb_windowed && mb_refresh >= mb_spacingMinRefresh && mb_refresh <= mb_spacingMaxRefresh;
}

// No drawable for 5 ms + GPU work since the last present: display/compositor held that image.
static qboolean MB_Waited( uint64_t now )
{
	uint64_t last;

	os_unfair_lock_lock( &mb_readyLock );
	last = mb_lastPresent;
	os_unfair_lock_unlock( &mb_readyLock );
	return last && now > last && now - last > mb_windowWaited + mb_frameBusy;
}

/*
** MB_PresentEarly
**
** Too soon after the last present in an uncapped 24..125 Hz composited 2-drawable window: skip this
** frame so a fresher one takes the drawable without saturating WindowServer's 2-drawable queue (which
** otherwise latches to VBlank and doubles input age). Disabled for capped play, timedemo, 3+ drawables,
** or frames slower than 0.30 of a refresh.
*/
static qboolean MB_PresentEarly( void )
{
	uint64_t refresh = mb_refresh, now, last, since;

	if ( !MB_SpacedWindow() || mb_capPeriodUs > 0 || MB_Timedemo()
		|| ( mb_layer && mb_layer.maximumDrawableCount > 2 )
		|| mb_frameInterval >= refresh * 30 / 100 ) {
		return qfalse;
	}
	os_unfair_lock_lock( &mb_readyLock );
	last = mb_lastPresent;
	os_unfair_lock_unlock( &mb_readyLock );
	if ( !last ) {
		return qfalse;
	}
	now = mach_absolute_time();
	if ( now <= last ) {
		return qtrue;		// MB_AcquireThread just stamped a late present concurrently
	}
	since = now - last;
	return since < refresh * 26 / 100 || since + mb_frameInterval / 2 < refresh * 28 / 100;
}

// Four frames fit in half a drawable turnaround. At this rate the next
// scene can carry fresher input before the display needs the image.
static qboolean MB_FastPresent( void )
{
	return ( !mb_windowed || MB_Timedemo() ) && mb_latePresent && mb_framesInFlight == 4 && mb_frameInterval
		&& mb_frameInterval <= mb_lateMargin / 8;
}

// Even when the current scene has no new movement, a previous mouse
// update may still need its first drawable. Give it the next opportunity
// for a quarter of the usual drawable turnaround.
static qboolean MB_RecentView( void )
{
	return mb_viewEnd && mb_frameEnd - mb_viewEnd < mb_lateMargin / 4;
}

/*
** MB_LateWindow
**
** A frame found no drawable ready: how long its final pass may wait for one, 0 when it won't be shown.
** In a composited window, uncapped fast frames (< half a refresh and < 5 ms) skip late presents so they
** don't pile up behind WindowServer, except right after a present that waited (> 5 ms + GPU work). In
** fullscreen, a 0.9 ms floor keeps 400-500 fps caps from dropping every second image.
*/
static uint64_t MB_LateWindow( void )
{
	uint64_t refresh = mb_refresh;

	if ( !mb_latePresent || mb_heldBack || ( MB_FastPresent() && !MB_RecentView() ) ) {
		return 0;
	}
	if ( !MB_Timedemo() ) {
		if ( mb_windowed && refresh && MB_Waited( mach_absolute_time() ) && mb_frameInterval < refresh / 2 ) {
			return mb_frameInterval;
		}
		if ( mb_windowed && !mb_capPeriodUs && ( !refresh || mb_frameInterval < refresh / 2 )
			&& mb_frameInterval < mb_windowLateMax ) {
			return 0;
		}
	}
	if ( mb_frameInterval > mb_lateMargin ) {
		// Leave time for the drawable to return before the next slow frame.
		// In fullscreen at least 0.9 ms unless the display is holding drawables:
		// at a cap of 400 to 500 a direct swap returns a tenth or two late, while
		// a VBlank-latched swap is fresher on the next frame.
		uint64_t window = mb_frameInterval - mb_lateMargin;

		return !MB_Timedemo() && !mb_windowed && window < mb_fsLateFloor && !MB_Waited( mach_absolute_time() )
			? mb_fsLateFloor : window;
	}
	if ( !MB_Timedemo() && !mb_windowed && mb_capPeriodUs >= 2000 && !MB_Waited( mach_absolute_time() ) ) {
		// com_maxfps 500 sits right on mb_lateMargin (2.0 ms) with EMA truncation slightly below it
		return mb_fsLateFloor;
	}
	// A short frame can miss a drawable by less than one scene interval.
	// Only offer a recently skipped scene when the previous one also missed.
	if ( mb_framesInFlight != 4 || !mb_frameInterval || mb_frameInterval > mb_lateMargin / 3
		|| mb_hadDrawable[( mb_frameSerial - 1 ) % 4] ) {
		return 0;
	}
	// Give recent movement a brief chance to catch the returning
	// drawable. A newer mouse sample cancels the offer immediately.
	return MB_FastPresent() ? mb_frameInterval / 3 : mb_frameInterval;
}

/*
** MB_PostLatePresent
**
** The frame just committed found no drawable ready: leave its final pass to the drawable thread for so long.
*/
static qboolean MB_PostLatePresent( uint64_t latency, uint64_t window )
{
	id<MTLCommandBuffer> cmd;
	id<CAMetalDrawable> drawable;

	// Most short-frame offers expire. Reuse a cancelled, untouched buffer
	// instead of submitting an empty command for every missed drawable.
	cmd = mb_spareLateCmd;
	mb_spareLateCmd = nil;
	if ( !cmd ) {
		cmd = [mb_queue commandBuffer];
		cmd.label = @"late present";
	}
	if ( !cmd ) {
		return qfalse;		// keep any new drawable for the next frame
	}

	os_unfair_lock_lock( &mb_readyLock );
	drawable = mb_readyDrawable;
	if ( drawable ) {
		uint64_t now = mach_absolute_time();

		if ( now > mb_frameEnd + window ) {
			// Deadline already elapsed while committing: keep drawable ready for the next frame.
			os_unfair_lock_unlock( &mb_readyLock );
			mb_spareLateCmd = cmd;
			return qfalse;
		}
		mb_readyDrawable = nil;
		mb_lastPresent = now;
	} else {
		mb_lateCmd = cmd;
		mb_lateScene = mb_sceneColor;
		mb_lateFinal = mb_final;
		mb_lateLatency = latency;
		mb_lateStats = r_metalPresentStats->integer;
		mb_lateDeadline = mb_frameEnd + window;
	}
	os_unfair_lock_unlock( &mb_readyLock );

	if ( drawable ) {
		// It came while the frame was being committed. We still own the queue.
		[cmd enqueue];
		dispatch_semaphore_signal( mb_acquireRequest );
		MB_PresentLate( cmd, drawable, mb_sceneColor, &mb_final, latency, r_metalPresentStats->integer );
	}
	return qtrue;
}

/*
** MB_CancelLatePresent
**
** Before anything else is committed: a late present still waiting for its drawable gives way to the newer frame.
*/
static void MB_CancelLatePresent( void )
{
	id<MTLCommandBuffer> cmd;
	uint64_t latency;

	// Only the render thread writes the deadline. The acquisition thread
	// may already have claimed the command, so take it under the lock.
	if ( !mb_lateDeadline ) {
		return;
	}
	os_unfair_lock_lock( &mb_readyLock );
	mb_lateDeadline = 0;
	cmd = mb_lateCmd;
	latency = mb_lateLatency;
	mb_lateCmd = nil;
	mb_lateScene = nil;
	os_unfair_lock_unlock( &mb_readyLock );

	if ( cmd ) {
		mb_spareLateCmd = cmd;
		if ( latency ) {
			MB_LatencyNotPresented( latency );
		}
	}
}

// A new view is on its way. Leave the next drawable for that view
// if the worker has not yet claimed the previous fast frame.
// Slow frames may still need their late pass during a long wait.
void mbViewInput( void )
{
	mb_viewMoved = qtrue;
	if ( mb_lateDeadline && mb_frameInterval <= mb_lateMargin / 3 ) {
		MB_CancelLatePresent();
	}
}

/*
** MB_AcquireThread
**
** Waits in nextDrawable so the frame never has to (vsync off), and runs late presents.
*/
static void *MB_AcquireThread( void *arg )
{
	CAMetalLayer *layer = mb_layer;	// the render thread joins us before releasing the layer
	qboolean fetch = qfalse;	// fetch again without waiting for a new request

	pthread_setname_np( "openmohaa drawables" );

	while ( 1 ) {
		if ( !fetch ) {
			dispatch_semaphore_wait( mb_acquireRequest, DISPATCH_TIME_FOREVER );
		}
		fetch = qfalse;
		if ( mb_acquireQuit ) {
			break;
		}

		@autoreleasepool {
			id<CAMetalDrawable> drawable = [layer nextDrawable];

			if ( !drawable ) {
				// A layer can fail immediately as well as time out. Retry without spinning.
				[NSThread sleepForTimeInterval:0.001];
				fetch = qtrue;
				continue;
			}

			id<MTLCommandBuffer> lateCmd;
			id<MTLTexture> lateScene = nil;
			mbFinal_t lateFinal;
			uint64_t lateLatency = 0;
			int lateStats = 0;

			os_unfair_lock_lock( &mb_readyLock );
			lateCmd = mb_lateCmd;
			if ( lateCmd && mach_absolute_time() > mb_lateDeadline ) {
				lateCmd = nil;		// too late: the next frame takes the drawable (and cancels the late present)
			}
			if ( lateCmd ) {
				// The render thread cancels under this same lock before it
				// submits uploads or another scene. Reserve our place first.
				[lateCmd enqueue];
				lateScene = mb_lateScene;
				lateFinal = mb_lateFinal;
				lateLatency = mb_lateLatency;
				lateStats = mb_lateStats;
				mb_lateCmd = nil;
				mb_lateScene = nil;
				mb_lastPresent = mach_absolute_time();
			} else {
				mb_readyDrawable = drawable;
				mb_readySince = mach_absolute_time();
			}
			os_unfair_lock_unlock( &mb_readyLock );

			if ( lateCmd ) {
				MB_PresentLate( lateCmd, drawable, lateScene, &lateFinal, lateLatency, lateStats );
				fetch = qtrue;
			}
		}
	}

	return NULL;
}

@interface MBDisplayLinkDelegate : NSObject <CAMetalDisplayLinkDelegate>
@end

@implementation MBDisplayLinkDelegate
- (void)metalDisplayLink:(CAMetalDisplayLink *)link needsUpdate:(CAMetalDisplayLinkUpdate *)update
{
	__attribute__((objc_precise_lifetime)) id<CAMetalDrawable> replaced = nil;

	(void)link;
	pthread_mutex_lock( &mb_dlLock );
	if ( mb_dlVisible ) {
		replaced = mb_dlDrawable;
		mb_dlDrawable = update.drawable;
		mb_dlTargetTS = update.targetTimestamp;
		pthread_cond_signal( &mb_dlCond );
	}
	pthread_mutex_unlock( &mb_dlLock );
	(void)replaced;
}
@end

/*
** MB_DisplayLinkThread
**
** Runs CAMetalDisplayLink on a dedicated user-interactive CFRunLoop so updates arrive at hardware
** vsync precision without requiring the engine main loop to spin CoreFoundation.
*/
static void *MB_DisplayLinkThread( void *arg )
{
	CAMetalLayer *layer = mb_layer;

	(void)arg;
	pthread_setname_np( "openmohaa displaylink" );
	@autoreleasepool {
		CFRunLoopRef rl = CFRunLoopGetCurrent();
		CAMetalDisplayLink *link = [[CAMetalDisplayLink alloc] initWithMetalLayer:layer];

		if ( !link ) {
			pthread_mutex_lock( &mb_dlLock );
			mb_dlStarted = qfalse;
			mb_dlReady = qtrue;
			pthread_cond_signal( &mb_dlCond );
			pthread_mutex_unlock( &mb_dlLock );
			return NULL;
		}
		// Clear rate-dirty with acq_rel before reading mb_displayHz and publishing mb_dlRunLoop
		// so any concurrent refresh-rate change arriving during startup is never erased.
		(void)atomic_exchange_explicit( &mb_dlRateDirty, qfalse, memory_order_acq_rel );
		float hz = atomic_load_explicit( &mb_displayHz, memory_order_acquire );

		if ( hz < 24.0f || hz > 500.0f ) {
			hz = 60.0f;
		}
		link.delegate = mb_dlDelegate;
		link.preferredFrameLatency = 1.0f;
		link.preferredFrameRateRange = CAFrameRateRangeMake( hz, hz, hz );
		[link addToRunLoop:[NSRunLoop currentRunLoop] forMode:NSRunLoopCommonModes];

		pthread_mutex_lock( &mb_dlLock );
		mb_dlRunLoop = rl;
		mb_dlStarted = qtrue;
		mb_dlReady = qtrue;
		pthread_cond_signal( &mb_dlCond );
		pthread_mutex_unlock( &mb_dlLock );

		while ( !atomic_load_explicit( &mb_dlQuit, memory_order_acquire ) ) {
			@autoreleasepool {
				if ( atomic_exchange_explicit( &mb_dlRateDirty, qfalse, memory_order_acq_rel ) ) {
					float newHz = atomic_load_explicit( &mb_displayHz, memory_order_relaxed );

					if ( newHz >= 24.0f && newHz <= 500.0f ) {
						link.preferredFrameRateRange = CAFrameRateRangeMake( newHz, newHz, newHz );
					}
				}
				CFRunLoopRunInMode( kCFRunLoopDefaultMode, 0.05, true );
			}
		}

		pthread_mutex_lock( &mb_dlLock );
		mb_dlRunLoop = NULL;
		pthread_mutex_unlock( &mb_dlLock );
		[link invalidate];
		link = nil;
	}
	return NULL;
}

static void MB_StopDisplayLink( void )
{
	__attribute__((objc_precise_lifetime)) id<CAMetalDrawable> dropped = nil;

	if ( mb_dlThreadRunning ) {
		CFRunLoopRef rl = NULL;

		atomic_store_explicit( &mb_dlQuit, qtrue, memory_order_release );
		pthread_mutex_lock( &mb_dlLock );
		if ( mb_dlRunLoop ) {
			rl = (CFRunLoopRef)CFRetain( mb_dlRunLoop );
		}
		pthread_mutex_unlock( &mb_dlLock );
		if ( rl ) {
			CFRunLoopPerformBlock( rl, kCFRunLoopCommonModes, ^{
				CFRunLoopStop( CFRunLoopGetCurrent() );
			} );
			CFRunLoopWakeUp( rl );
			CFRelease( rl );
		}
		pthread_join( mb_dlThread, NULL );
		mb_dlThreadRunning = qfalse;
	}
	mb_displayLinkOn = qfalse;
	pthread_mutex_lock( &mb_dlLock );
	dropped = mb_dlDrawable;
	mb_dlDrawable = nil;
	mb_dlTargetTS = 0.0;
	mb_dlReady = qfalse;
	mb_dlStarted = qfalse;
	pthread_mutex_unlock( &mb_dlLock );
	(void)dropped;
	mb_dlDelegate = nil;
}

static void MB_StartDisplayLink( void )
{
	pthread_attr_t attr;
	int err;

	if ( mb_displayLinkOn || !mb_layer ) {
		return;
	}
	if ( @available( macOS 14.0, * ) ) {
		atomic_store_explicit( &mb_dlQuit, qfalse, memory_order_relaxed );
		atomic_store_explicit( &mb_dlGpuWork, 0, memory_order_relaxed );
		mb_dlDelegate = [[MBDisplayLinkDelegate alloc] init];
		pthread_mutex_lock( &mb_dlLock );
		mb_dlDrawable = nil;
		mb_dlTargetTS = 0.0;
		mb_dlReady = qfalse;
		mb_dlStarted = qfalse;
		mb_dlVisible = mb_displayVisible;
		pthread_mutex_unlock( &mb_dlLock );

		pthread_attr_init( &attr );
		pthread_attr_set_qos_class_np( &attr, QOS_CLASS_USER_INTERACTIVE, 0 );
		err = pthread_create( &mb_dlThread, &attr, MB_DisplayLinkThread, NULL );
		pthread_attr_destroy( &attr );
		if ( !err ) {
			qboolean started;

			pthread_mutex_lock( &mb_dlLock );
			while ( !mb_dlReady ) {
				pthread_cond_wait( &mb_dlCond, &mb_dlLock );
			}
			started = mb_dlStarted;
			pthread_mutex_unlock( &mb_dlLock );
			if ( started ) {
				mb_dlThreadRunning = qtrue;
				mb_displayLinkOn = qtrue;
			} else {
				pthread_join( mb_dlThread, NULL );
				ri.Printf( PRINT_WARNING, "mbInit: CAMetalDisplayLink unavailable for layer, falling back to stock vsync\n" );
				mb_dlDelegate = nil;
			}
		} else {
			ri.Printf( PRINT_WARNING, "mbInit: can't start CAMetalDisplayLink thread (%d), falling back to stock vsync\n", err );
			mb_dlDelegate = nil;
		}
	}
}

static void MB_SyncDisplayLink( void )
{
	int dlMode = r_metalLowLatencyVsync ? r_metalLowLatencyVsync->integer : 0;
	// Mode 1: fullscreen direct-to-display only (!mb_windowed); mode 2 forces all modes.
	qboolean want = mb_vsync && dlMode > 0 && ( dlMode >= 2 || !mb_windowed ) ? qtrue : qfalse;

	if ( want && !mb_displayLinkOn ) {
		mb_nextDrawable = nil;
		mb_nextDrawableTS = 0.0;
		MB_StartDisplayLink();
	} else if ( !want && mb_displayLinkOn ) {
		MB_StopDisplayLink();
		mb_nextDrawable = nil;
		mb_nextDrawableTS = 0.0;
	}
}

/*
** MB_SleepUntilTick
**
** High-precision absolute wake matching MB_PaceQueue's critical kqueue timer.
*/
static void MB_SleepUntilTick( uint64_t target )
{
	uint64_t now = mach_absolute_time();

	if ( target <= now ) {
		return;
	}
	if ( mb_paceQueue == -1 ) {
		mb_paceQueue = kqueue();
	}
	struct kevent64_s timer, event;

	EV_SET64( &timer, 0, EVFILT_TIMER, EV_ADD | EV_ONESHOT, NOTE_MACHTIME | NOTE_ABSOLUTE | NOTE_CRITICAL, target, 0, 0, 0 );
	if ( mb_paceQueue == -1 || kevent64( mb_paceQueue, &timer, 1, &event, 1, 0, NULL ) <= 0 || ( event.flags & EV_ERROR ) ) {
		mach_wait_until( target );
	}
}

/*
** MB_DisplayLinkWait
**
** Claims the next non-expired CAMetalDisplayLinkUpdate drawable (clamped against mb_cmdDeadline
** so decoupled usercmds are never delayed) and sleeps until just before targetTimestamp minus
** the smoothed CPU + GPU work estimate and a 1.5 ms safety margin.
*/
static void MB_DisplayLinkWait( void )
{
	id<CAMetalDrawable> drawable = nil;
	CFTimeInterval targetTS = 0.0;
	uint64_t now = mach_absolute_time();
	uint64_t waitEnd = now + 50 * mb_msec;
	qboolean cmdCapped = qfalse;

	if ( !mb_displayVisible || !mb_displayLinkOn ) {
		mb_nextDrawable = nil;
		mb_nextDrawableTS = 0.0;
		return;
	}
	if ( mb_cmdDeadline ) {
		uint64_t cmdLimit = MB_CmdLimit();

		if ( cmdLimit < waitEnd ) {
			waitEnd = cmdLimit;
			cmdCapped = qtrue;
		}
	}

	for ( ;; ) {
		__attribute__((objc_precise_lifetime)) id<CAMetalDrawable> expired = nil;

		pthread_mutex_lock( &mb_dlLock );
		for ( ;; ) {
			now = mach_absolute_time();
			if ( mb_dlVisible && mb_dlDrawable ) {
				if ( mb_dlTargetTS > 0.0 && MB_HostTicks( mb_dlTargetTS ) <= now ) {
					// Discard already-expired update (release strictly outside lock).
					expired = mb_dlDrawable;
					mb_dlDrawable = nil;
					mb_dlTargetTS = 0.0;
					break;
				} else {
					drawable = mb_dlDrawable;
					targetTS = mb_dlTargetTS;
					mb_dlDrawable = nil;
					mb_dlTargetTS = 0.0;
					break;
				}
			}
			if ( !mb_dlVisible || now >= waitEnd ) {
				break;
			}
			{
				uint64_t remNs = MB_TicksNs( waitEnd - now );
				struct timespec rel;

				if ( !remNs ) {
					remNs = 1;
				}
				rel.tv_sec = (time_t)( remNs / 1000000000ull );
				rel.tv_nsec = (long)( remNs % 1000000000ull );
				pthread_cond_timedwait_relative_np( &mb_dlCond, &mb_dlLock, &rel );
			}
		}
		pthread_mutex_unlock( &mb_dlLock );
		if ( expired ) {
			expired = nil;
			continue;
		}
		break;
	}

	if ( !drawable ) {
		if ( mb_displayVisible && !cmdCapped ) {
			mb_statDlTimeouts++;
		}
		// Never call [mb_layer nextDrawable] while CAMetalDisplayLink is attached: skip present cleanly.
		mb_nextDrawable = nil;
		mb_nextDrawableTS = 0.0;
		return;
	}

	mb_nextDrawable = drawable;
	mb_nextDrawableTS = targetTS;
	mb_statDlWaits++;
	if ( MB_Timedemo() ) {
		return;
	}

	uint64_t targetTick = MB_HostTicks( targetTS );
	now = mach_absolute_time();
	float hz = atomic_load_explicit( &mb_displayHz, memory_order_relaxed );
	uint64_t period = MB_HostTicks( ( hz >= 24.0f && hz <= 500.0f ) ? ( 1.0 / (double)hz ) : ( 1.0 / 60.0 ) );

	if ( targetTick > now && period && targetTick - now < period * 2 ) {
		uint64_t cpuEst = mb_cpuTime ? mb_cpuTime : mb_msec;
		uint64_t gpuEst = atomic_load_explicit( &mb_dlGpuWork, memory_order_relaxed );
		uint64_t safety = mb_msec + mb_msec / 2;	// 1.5 ms margin
		uint64_t lead, wakeAt;

		if ( !gpuEst ) {
			gpuEst = 2 * mb_msec;
		}
		if ( cpuEst > period / 2 ) {
			cpuEst = period / 2;
		}
		lead = cpuEst + gpuEst + safety;
		if ( lead > period ) {
			lead = period;
		}
		if ( targetTick > now + lead ) {
			wakeAt = targetTick - lead;
			if ( mb_cmdDeadline ) {
				uint64_t cmdLimit = MB_CmdLimit();

				if ( cmdLimit <= now ) {
					return;
				}
				if ( cmdLimit < wakeAt ) {
					wakeAt = cmdLimit;
				}
			}
			MB_SleepUntilTick( wakeAt );
		}
	}
}

static void MB_TrackDisplayLinkGpuWork( void )
{
	uint64_t commitTick = mach_absolute_time();

	[mb_cmd addCompletedHandler:^( id<MTLCommandBuffer> buffer ) {
		uint64_t end;

		if ( buffer.status != MTLCommandBufferStatusCompleted ) {
			return;
		}
		end = MB_HostTicks( buffer.GPUEndTime );
		if ( end ) {
			uint64_t gpuStart = MB_HostTicks( buffer.GPUStartTime );
			uint64_t gpuDur = ( gpuStart && end > gpuStart ) ? ( end - gpuStart ) : 0;
			uint64_t subDur = ( commitTick && end > commitTick ) ? ( end - commitTick ) : gpuDur;
			uint64_t est = subDur > gpuDur ? subDur : gpuDur;

			if ( est ) {
				uint64_t prev = atomic_load_explicit( &mb_dlGpuWork, memory_order_relaxed );
				uint64_t next = !prev ? est : ( est > prev ? prev + ( est - prev ) / 2 : prev - ( prev - est ) / 16 );

				atomic_store_explicit( &mb_dlGpuWork, next, memory_order_relaxed );
			}
		}
	}];
}

/*
** MB_StartDrawableAcquisition
*/
static qboolean MB_StartDrawableAcquisition( void )
{
	pthread_attr_t attr;
	int err;

	mb_vsync = mb_layer.displaySyncEnabled ? qtrue : qfalse;
	mb_displayLinkOn = qfalse;
	mb_latePresent = !mb_vsync && r_metalLatePresent->integer ? qtrue : qfalse;
	MB_InitTiming();
	mb_frameEnd = mb_frameInterval = mb_viewEnd = 0;
	mb_frameBusy = mb_frameStart = mb_resumed = mb_cpuTime = mb_cmdDeadline = 0;
	os_unfair_lock_lock( &mb_readyLock );
	mb_lastPresent = 0;
	mb_readySince = 0;
	os_unfair_lock_unlock( &mb_readyLock );
	mb_heldBack = mb_viewMoved = qfalse;
	MB_ResetVsyncState( mb_displayRefresh );
	atomic_store_explicit( &mb_dlGpuWork, 0, memory_order_relaxed );
	mb_statDlWaits = mb_statDlTimeouts = 0;
	if ( mb_vsync ) {
		MB_SyncDisplayLink();
		return qtrue;
	}

	mb_acquireQuit = qfalse;
	mb_acquireRequest = dispatch_semaphore_create( 0 );

	pthread_attr_init( &attr );
	pthread_attr_set_qos_class_np( &attr, QOS_CLASS_USER_INTERACTIVE, 0 );
	err = pthread_create( &mb_acquireThread, &attr, MB_AcquireThread, NULL );
	pthread_attr_destroy( &attr );
	if ( err ) {
		ri.Printf( PRINT_ALL, "mbInit: can't start the drawable thread (%d)\n", err );
		mb_acquireRequest = nil;
		return qfalse;
	}
	mb_acquireThreadRunning = qtrue;

	dispatch_semaphore_signal( mb_acquireRequest );	// fetch the first drawable
	return qtrue;
}

/*
** MB_StopDrawableAcquisition
*/
static void MB_StopDrawableAcquisition( void )
{
	MB_StopDisplayLink();
	if ( mb_acquireThreadRunning ) {
		mb_acquireQuit = qtrue;
		dispatch_semaphore_signal( mb_acquireRequest );
		pthread_join( mb_acquireThread, NULL );
		mb_acquireThreadRunning = qfalse;
	}
	mb_acquireRequest = nil;
	mb_readyDrawable = nil;
	mb_nextDrawable = nil;
	mb_nextDrawableTS = 0.0;
	MB_CancelLatePresent();
	mb_spareLateCmd = nil;
}

/*
** MB_TakeDrawable
**
** The drawable for this frame's final pass, or nil (vsync off and none ready: skip the present).
*/
static id<CAMetalDrawable> MB_TakeDrawable( void )
{
	id<CAMetalDrawable> drawable;
	CFTimeInterval targetTS;
	uint64_t t0;

	if ( mb_vsync ) {
		qboolean expired = qfalse;
		drawable = mb_nextDrawable;
		targetTS = mb_nextDrawableTS;
		mb_nextDrawable = nil;
		mb_nextDrawableTS = 0.0;
		if ( mb_displayLinkOn && drawable && targetTS > 0.0 && MB_HostTicks( targetTS ) <= mach_absolute_time() ) {
			// Prefetched update expired during frame-cap wait or slow frame; drop and acquire a fresh one.
			drawable = nil;
			targetTS = 0.0;
			expired = qtrue;
		}
		// Acquire immediately on the first frame or whenever a prefetched display-link
		// drawable expired (e.g. low com_maxfps or slow frame) so presentation never stalls.
		// If a prior prefetch timed out (non-expired nil), retry after submission instead of
		// blocking twice on the same frame.
		if ( ( !mb_statFrames || expired ) && !drawable ) {
			t0 = mach_absolute_time();
			if ( mb_displayLinkOn ) {
				MB_DisplayLinkWait();
				drawable = mb_nextDrawable;
				mb_nextDrawable = nil;
				mb_nextDrawableTS = 0.0;
			} else {
				drawable = [mb_layer nextDrawable];
			}
			mb_statDrawableWait += mach_absolute_time() - t0;
		}
		return drawable;
	}

	if ( mb_viewMoved ) {
		mb_viewEnd = mb_frameEnd;
	}
	mb_heldBack = MB_PresentEarly();
	if ( mb_heldBack ) {
		return nil;
	}
	os_unfair_lock_lock( &mb_readyLock );
	// Leave a just-returned drawable for one more input sample at most.
	// Never defer a fresh mouse view, or hold the lock across frames.
	if ( mb_readyDrawable && mb_readySince && MB_FastPresent() && !MB_RecentView()
		&& mach_absolute_time() - mb_readySince < mb_frameInterval / 3 ) {
		mb_readySince = 0;
		os_unfair_lock_unlock( &mb_readyLock );
		return nil;
	}
	drawable = mb_readyDrawable;
	mb_readyDrawable = nil;
	if ( drawable ) {
		mb_lastPresent = mach_absolute_time();
	}
	os_unfair_lock_unlock( &mb_readyLock );

	if ( drawable ) {
		mb_viewEnd = 0;
		dispatch_semaphore_signal( mb_acquireRequest );	// fetch the next one
	}
	return drawable;
}

// A drawable is about to be handed over with fullscreen 3-drawable vsync: count it until it is shown.
static void MB_WatchVsync( id<CAMetalDrawable> drawable )
{
	uint64_t start = mb_frameStart ? mb_frameStart : mb_resumed;
	unsigned n;
	int window;

	MB_InitTiming();
	pthread_mutex_lock( &mb_vsyncLock );
	n = ++mb_vsyncHanded;
	window = mb_vsyncWindow;
	pthread_mutex_unlock( &mb_vsyncLock );

	[drawable addPresentedHandler:^( id<MTLDrawable> shown ) {
		uint64_t time = MB_HostTicks( shown.presentedTime );

		pthread_mutex_lock( &mb_vsyncLock );
		if ( window == mb_vsyncWindow ) {
			if ( time ) {
				uint64_t prev = mb_vsyncLast;

				if ( prev && time > prev ) {
					uint64_t gap = time - prev;
					uint64_t disp = mb_vsyncDisplayRefresh;
					uint64_t minGap = disp * 3 / 4 > mb_msec ? disp * 3 / 4 : mb_msec;

					if ( gap > minGap && ( !mb_vsyncPeriod || gap < mb_vsyncPeriod ) ) {
						mb_vsyncPeriod = gap;
					} else if ( mb_vsyncPeriod && gap > mb_vsyncPeriod * 3 / 2 ) {
						mb_vsyncRough = time + mb_vsyncRoughSpan;
					}
				}
				if ( time > prev ) {
					mb_vsyncLast = time;
				}
			}
			if ( (int)( n - mb_vsyncDone ) > 0 ) {
				mb_vsyncDone = n;
			}
			pthread_cond_broadcast( &mb_vsyncCond );
		}
		pthread_mutex_unlock( &mb_vsyncLock );
	}];
	if ( start ) {
		[mb_cmd addCompletedHandler:^( id<MTLCommandBuffer> buffer ) {
			uint64_t end = MB_HostTicks( buffer.GPUEndTime );
			uint64_t work = end > start ? end - start : 0;

			pthread_mutex_lock( &mb_vsyncLock );
			if ( window == mb_vsyncWindow ) {
				uint64_t before = mb_vsyncWork;

				mb_vsyncWork = work > before ? work : before - ( before - work ) / 16;
			}
			pthread_mutex_unlock( &mb_vsyncLock );
		}];
	}
}

/*
** MB_ShortenQueue
**
** With fullscreen vsync and 3 drawables, a brief hitch can leave two images permanently queued
** ahead of display scanout. Wait until at most one presented image remains in flight whenever
** GPU work fits comfortably within 1.5 refreshes and no refresh was skipped in the last 0.5 s.
*/
static void MB_ShortenQueue( void )
{
	uint64_t period, now, limit, deadline, cmdLimit = 0;
	qboolean cmdCapped = qfalse;

	if ( MB_Timedemo() || mb_layer.maximumDrawableCount < 3 || mb_windowed || !mb_displayActive ) {
		return;
	}
	MB_InitTiming();
	pthread_mutex_lock( &mb_vsyncLock );
	period = mb_vsyncPeriod;
	now = mach_absolute_time();
	if ( !period || mb_vsyncWork > period * 3 / 2 || now < mb_vsyncRough
		|| (int)( mb_vsyncHanded - mb_vsyncDone ) <= 1 ) {
		pthread_mutex_unlock( &mb_vsyncLock );
		return;
	}
	limit = period * 3;
	if ( limit > 50 * mb_msec ) {
		limit = 50 * mb_msec;
	}
	deadline = now + limit;
	if ( mb_cmdDeadline ) {
		cmdLimit = MB_CmdLimit();
		if ( cmdLimit <= now ) {
			pthread_mutex_unlock( &mb_vsyncLock );
			return;
		}
		if ( cmdLimit < deadline ) {
			deadline = cmdLimit;
			cmdCapped = qtrue;
		}
	}
	while ( (int)( mb_vsyncHanded - mb_vsyncDone ) > 1 ) {
		uint64_t remNs;
		struct timespec ts;

		now = mach_absolute_time();
		if ( now >= deadline ) {
			if ( !cmdCapped ) {
				mb_vsyncRough = now + mb_vsyncHiddenSpan;	// hidden window or display stall: back off for 1 s
			}
			break;
		}
		remNs = MB_TicksNs( deadline - now );
		ts.tv_sec = (time_t)( remNs / 1000000000ull );
		ts.tv_nsec = (long)( remNs % 1000000000ull );
		if ( pthread_cond_timedwait_relative_np( &mb_vsyncCond, &mb_vsyncLock, &ts ) == ETIMEDOUT ) {
			if ( !cmdCapped ) {
				mb_vsyncRough = mach_absolute_time() + mb_vsyncHiddenSpan;
			}
			break;
		}
	}
	pthread_mutex_unlock( &mb_vsyncLock );
}

/*
** MB_WakeCommit
**
** A tiny command buffer that gets the GPU going (mbWakeGPU).
*/
static void MB_WakeCommit( void )
{
	@autoreleasepool {
		id<MTLCommandBuffer> cmd = [mb_queue commandBufferWithUnretainedReferences];
		id<MTLBlitCommandEncoder> blit = [cmd blitCommandEncoder];

		[blit fillBuffer:mb_wakeBuffer range:NSMakeRange( 0, 4 ) value:0];
		[blit endEncoding];
		[cmd commit];
	}
}

static qboolean MB_InitFrameEvent( void )
{
	if ( !mb_frameEvent ) {
		mb_frameEvent = [mb_device newSharedEvent];
		if ( !mb_frameEvent ) {
			ri.Printf( PRINT_WARNING, "Metal: cannot create frame completion event\n" );
			return qfalse;
		}
		mb_frameEvent.label = @"frames";
	}
	return qtrue;
}

/*
** mbInit
**
** Called by MTLimp_Init once the window and its CAMetalLayer exist and glConfig.vidWidth/vidHeight hold
** the drawable size in pixels. The device, queue, shader library and state caches live for the whole
** process (vid_restart keeps them).
*/
qboolean mbInit( void *metalLayer )
{
	int i;

	r_metalFramesInFlight = ri.Cvar_Get( "r_metalFramesInFlight", MB_DEFAULT_FRAMES, CVAR_ARCHIVE | CVAR_LATCH );
	r_metalPresentStats = ri.Cvar_Get( "r_metalPresentStats", "0", 0 );
	r_metalLatePresent = ri.Cvar_Get( "r_metalLatePresent", "1", CVAR_LATCH );
	r_metalPipelineCache = ri.Cvar_Get( "r_metalPipelineCache", "1", CVAR_ARCHIVE | CVAR_LATCH );
	r_metalWakeGPU = ri.Cvar_Get( "r_metalWakeGPU", "1", 0 );
	r_metalLowLatencyVsync = ri.Cvar_Get( "r_metalLowLatencyVsync", "0", CVAR_ARCHIVE | CVAR_LATCH );
	ri.Cvar_SetDescription( r_metalLowLatencyVsync, "with vsync (r_swapInterval 1), use CAMetalDisplayLink JIT pacing before scanout (0: off, 1: fullscreen direct-to-display, 2: all modes)" );
	ri.Cvar_CheckRange( r_metalLowLatencyVsync, 0, 2, qtrue );
	r_metalTimedemo = ri.Cvar_Get( "timedemo", "0", 0 );
	r_metalMeasureOverdraw = ri.Cvar_Get( "r_measureOverdraw", "0", CVAR_CHEAT );
	// vulkan-reloaded's (its vk_output.c): the whole picture's grade (the 3D view, the HUD and the menus), live, in the
	// final pass every frame has anyway
	r_contrast = ri.Cvar_Get( "r_contrast", "1", CVAR_ARCHIVE );
	ri.Cvar_SetDescription( r_contrast, "contrast of the whole picture around mid gray, 1 none, 0.5 to 2" );
	ri.Cvar_CheckRange( r_contrast, 0.5f, 2.0f, qfalse );
	r_vibrance = ri.Cvar_Get( "r_vibrance", "1", CVAR_ARCHIVE );
	ri.Cvar_SetDescription( r_vibrance, "colour saturation of the whole picture (the 3D view, the HUD and the menus), as a graphics driver's Digital Vibrance or Saturation: 1 none, 0 grey, up to 2" );
	ri.Cvar_CheckRange( r_vibrance, 0.0f, 2.0f, qfalse );

	if ( !mb_device ) {
		mb_device = MTLCreateSystemDefaultDevice();
		if ( !mb_device ) {
			ri.Printf( PRINT_ALL, "mbInit: no Metal device\n" );
			return qfalse;
		}
		mb_queue = [mb_device newCommandQueue];
		mb_queue.label = @"openmohaa";
		mb_wakeBuffer = [mb_device newBufferWithLength:16 options:MTLResourceStorageModePrivate];
		MB_InBackground( ^{
			MB_WakeCommit();	// the first one costs ~0.5 ms or more on the CPU (the driver's first blit): here, not in play
		} );
		Com_sprintf( mb_rendererString, sizeof( mb_rendererString ), "%s (Metal)", mb_device.name.UTF8String );
	}

	mb_layer = (__bridge CAMetalLayer *)metalLayer;
	mb_layer.device = mb_device;
	mb_layer.pixelFormat = MTLPixelFormatBGRA8Unorm;	// not sRGB: Q3 math is gamma-space
	mb_layer.framebufferOnly = YES;

	MB_OpenPipelineCache();
	if ( !MB_CreatePipelines() || !MB_CreateSceneTargets( glConfig.vidWidth, glConfig.vidHeight ) ) {
		mbShutdown();
		return qfalse;
	}
	MB_PrewarmPipelines();

	for ( i = 0; i < 256; i++ ) {
		mb_gammaRamp[i][0] = mb_gammaRamp[i][1] = mb_gammaRamp[i][2] = (uint8_t)i;
	}
	mb_gammaGen++;
	mb_finalBuiltGen = 0;
	MB_UpdateFinal( 1.0f, 1.0f );

	// Frames in flight: mbEndFrame waits, right after committing a frame, until the GPU has finished the frame
	// whose ring slot the next one reuses (never between input sampling and encoding).
	mb_framesInFlight = Com_Clamp( 1, mb_layer.displaySyncEnabled ? 3 : MB_MAX_FRAMES, r_metalFramesInFlight->integer );
	memset( mb_hadDrawable, 0, sizeof( mb_hadDrawable ) );
	if ( !MB_InitFrameEvent() ) {
		mbShutdown();
		return qfalse;
	}

	for ( i = 0; i < mb_framesInFlight; i++ ) {
		mb_ringBuffers[i] = MB_NewRingBuffer( MB_RING_SIZE );
	}
	MB_SelectRing( (int)( mb_frameSerial % mb_framesInFlight ) );

	MB_ResetState();

	if ( !MB_StartDrawableAcquisition() ) {
		mbShutdown();
		return qfalse;
	}

	r_taaFastHistory = ri.Cvar_Get( "r_taaFastHistory", "0", CVAR_ARCHIVE );
	ri.Cvar_SetDescription( r_taaFastHistory, "with r_taa 1: 1 uses 1-tap bilinear history sampling (keeps FP32 variance clip box); 0 stock 5-tap Catmull-Rom" );
	ri.Cvar_CheckRange( r_taaFastHistory, 0, 1, qtrue );
	r_motionBlurAdaptive = ri.Cvar_Get( "r_motionBlurAdaptive", "0", CVAR_ARCHIVE );
	ri.Cvar_SetDescription( r_motionBlurAdaptive, "with r_motionBlur 1: 1 uses tile-uniform adaptive tap pairs (2/4/6 & 2/4/8 by tile velocity); 0 stock fixed pairs" );
	ri.Cvar_CheckRange( r_motionBlurAdaptive, 0, 1, qtrue );
	r_dofAdaptive = ri.Cvar_Get( "r_dofAdaptive", "0", CVAR_ARCHIVE );
	ri.Cvar_SetDescription( r_dofAdaptive, "with r_dof 1: 1 uses adaptive FP16 disc gather (8/16/32 & 8/16/48 by CoC radius); 0 stock fixed FP32 gather" );
	ri.Cvar_CheckRange( r_dofAdaptive, 0, 1, qtrue );

	ri.Printf( PRINT_ALL, "Metal: %s, %dx%d, %d frames in flight, %d drawables, vsync %s\n",
		mb_rendererString, mb_width, mb_height, mb_framesInFlight, (int)mb_layer.maximumDrawableCount,
		mb_layer.displaySyncEnabled ? ( mb_displayLinkOn ? "on (CAMetalDisplayLink JIT)" : "on" ) : "off" );

	return qtrue;
}

/*
** mbShutdown
*/
void mbShutdown( void )
{
	int i;

	// finish background work (including MB_WakeCommit on mb_specialQueue) before draining the GPU queue
	MB_EndPass( qfalse );
	MB_PrecacheWaitAll();
	MB_FinishSpecials();
	MB_DrainCommands();
	mb_busyFrames[0] = mb_busyFrames[1] = nil;
	if ( mb_paceQueue != -1 ) {
		close( mb_paceQueue );
		mb_paceQueue = -1;
	}

	MB_SavePipelineCache();
	MB_StopDrawableAcquisition();
	MB_ResetVsyncState( 0 );		// late callbacks from this window can no longer touch its state

	// drop the latency records of this window's frames (their presented handlers may never run)
	os_unfair_lock_lock( &mb_latencyLock );
	mb_latencyTail = mb_latencyHead;
	mb_statsGeneration++;	// late callbacks from this layer can no longer change the totals
	os_unfair_lock_unlock( &mb_latencyLock );
	mb_latencyTagged = qfalse;

	if ( mb_statFrames && r_metalPresentStats->integer ) {
		uint64_t late = mb_statLate;

		ri.Printf( PRINT_ALL, "Metal: %llu frames, %llu presented (%llu with no drawable ready at the end of the frame, %llu held back for spacing, %llu "
			"presented late), %d tracked, %d timestamped so far; per frame: %.3f ms waiting for a drawable, %.3f ms waiting for a frame slot\n",
			(unsigned long long)mb_statFrames,
			(unsigned long long)( mb_statFrames - mb_statSkipped - mb_statHeldBack + late ),
			(unsigned long long)mb_statSkipped, (unsigned long long)mb_statHeldBack, (unsigned long long)late,
			(int)mb_statTracked, mb_statShown,
			MB_TicksMs( mb_statDrawableWait ) / mb_statFrames,
			MB_TicksMs( mb_statSlotWait ) / mb_statFrames );
		ri.Printf( PRINT_ALL, "Metal: per frame %.1f draws, %.2f passes, %.2f clear quads, %.1f KB ring; "
			"%d stage/clear pipelines (%d compiled ahead, %d created at first draw, %d special; %.2f ms on the main thread, "
			"slowest %.2f ms), %d/%d archive hits (all pipeline families), %llu texture copies (in use), %d ring growths\n",
			(double)mb_statDraws / mb_statFrames, (double)mb_statPasses / mb_statFrames,
			(double)mb_statClearQuads / mb_statFrames, (double)mb_statRingBytes / mb_statFrames / 1024.0,
			mb_statPipelines, mb_statPipelinesAhead, mb_statPipelinesAtDraw, mb_statSpecials,
			MB_TicksMs( mb_statPipelineTime ), MB_TicksMs( mb_statPipelineMax ),
			mb_statArchiveHits, mb_statArchiveLookups, (unsigned long long)mb_statOrphans, mb_statRingGrowths );
		if ( mb_statGPUFrames ) {
			ri.Printf( PRINT_ALL, "Metal: scene buffer (excludes late final pass): %.3f ms GPU time; from commit: %.3f ms to GPU start, %.3f ms to completion (%d frames)\n",
				(double)mb_statGPUTime / 1e6 / mb_statGPUFrames, (double)mb_statGPULatency / 1e6 / mb_statGPUFrames,
				(double)mb_statCompletion / 1e6 / mb_statGPUFrames, mb_statGPUFrames );
		}
		ri.Printf( PRINT_ALL, "Metal: %d GPU wake-ups before a frame (r_metalWakeGPU), %llu frames paced for the GPU's end\n",
			mb_statWakes, (unsigned long long)mb_statPaced );
		if ( mb_statDlWaits || mb_statDlTimeouts ) {
			ri.Printf( PRINT_ALL, "Metal: CAMetalDisplayLink JIT vsync: %u paced frames, %u timeouts\n",
				mb_statDlWaits, mb_statDlTimeouts );
		}
		ri.Printf( PRINT_ALL, "Metal: %.1f MB allocated on the device, the temporal path %s%s%s%s%s\n",
			(double)mb_device.currentAllocatedSize / ( 1024.0 * 1024.0 ), mb_temporalOn ? "on:" : "off",
			( mb_temporalEffects & MB_TEMPORAL_TAA ) ? " taa" : "", ( mb_temporalEffects & MB_TEMPORAL_AO ) ? " ao" : "",
			( mb_temporalEffects & MB_TEMPORAL_MB ) ? " motion blur" : "", ( mb_temporalEffects & MB_TEMPORAL_DOF ) ? " dof" : "" );
	}
	mb_statFrames = mb_statSkipped = mb_statHeldBack = 0;
	mb_statLate = 0;
	mb_statPaced = 0;
	mb_statTracked = mb_statShown = 0;
	mb_statDrawableWait = mb_statSlotWait = 0;
	mb_statDraws = mb_statPasses = mb_statClearQuads = mb_statOrphans = mb_statRingBytes = 0;
	mb_statGPUTime = mb_statGPULatency = mb_statCompletion = 0;
	mb_statGPUFrames = 0;
	mb_statWakes = 0;
	mb_statDlWaits = mb_statDlTimeouts = 0;
	mb_statRingGrowths = 0;

	mb_staticBuffer = nil;
	mb_staticUsed = 0;
	mb_staticArrays = qfalse;
	mb_indexBuffer = nil;
	mb_indexUsed = 0;

	// everything has completed: release the deferred objects and the textures
	MB_ReleaseRetired( UINT64_MAX );
	for ( i = 0; i < mb_numPooled; i++ ) {
		MB_RELEASE( mb_texturePool[i].texture );
	}
	mb_numPooled = 0;
	for ( i = 0; i < mb_maxTextures; i++ ) {
		if ( mb_textures[i].ringCount > 0 ) {
			int j;

			for ( j = 0; j < mb_textures[i].ringCount; j++ ) {
				MB_RELEASE( mb_textures[i].ring[j] );
			}
			mb_textures[i].texture = NULL;
		} else {
			MB_RELEASE( mb_textures[i].texture );
		}
	}
	MB_RELEASE( mb_radar.buffer );	// (the UI's memory given back)
	memset( &mb_radar, 0, sizeof( mb_radar ) );
	free( mb_textures );
	mb_textures = NULL;
	mb_maxTextures = 0;
	mb_nextTextureName = 1;
	mb_freeHead = mb_freeTail = -1;
	mb_numFree = 0;
	free( mb_scratch );
	mb_scratch = NULL;
	mb_scratchSize = 0;

	for ( i = 0; i < MB_MAX_FRAMES; i++ ) {
		mb_ringBuffers[i] = nil;
	}
	mb_ring = nil;
	mb_ringBase = NULL;
	mb_ringSize = mb_ringUsed = 0;
	mb_encStreams = nil;

	mb_sceneColor = mb_sceneColorOther = nil;
	mb_sceneDepth = nil;
	mb_sceneFence = nil;
	mb_fallbackPipeline = nil;
	mb_sceneFenceArmed = mb_sceneFenceUpdated = qfalse;
	mb_depthTiles = mb_depthMemory = mb_depthLeft = qfalse;
	MB_TemporalFreeTargets();
	MB_TaaFreeTargets();
	MB_AoFreeTargets();
	MB_MotionFreeTargets();
	MB_DofFreeTargets();
	MB_ReleaseRetired( UINT64_MAX );
	mb_temporalOn = mb_temporalPass = mb_temporalEnded = mb_dofScene = qfalse;
	mb_temporalEffects = 0;
	mb_temporalObjectOn = qfalse;
	for ( i = 0; i < MB_BLUR_TARGETS; i++ ) {
		mb_blurTargets[i] = nil;
	}
	mb_blurWidth = mb_blurHeight = 0;
	mb_layer = nil;
	mb_width = mb_height = 0;
}

const char *mbRendererString( void )
{
	return mb_rendererString;
}

int mbMaxTextureSize( void )
{
	return 16384;	// every Apple GPU family supported by macOS 26
}

/*
** mbSetGamma
*/
void mbSetGamma( const unsigned char red[256], const unsigned char green[256], const unsigned char blue[256] )
{
	int i;

	for ( i = 0; i < 256; i++ ) {
		mb_gammaRamp[i][0] = red[i];
		mb_gammaRamp[i][1] = green[i];
		mb_gammaRamp[i][2] = blue[i];
	}
	mb_gammaGen++;
}

/*
** MB_LatencyUsec
**
** Microseconds on the mach_absolute_time clock, the one presentedTime and NSEvent timestamps use.
*/
static long long MB_LatencyUsec( void )
{
	return (long long)( clock_gettime_nsec_np( CLOCK_UPTIME_RAW ) / 1000 );
}

/*
** MB_LatencyBegin
**
** Starts the record of the frame being ended; returns its sequence number, 0 when the ring is full.
*/
static uint64_t MB_LatencyBegin( int tag )
{
	mbLatencyFrame_t *f;
	uint64_t seq = 0;

	os_unfair_lock_lock( &mb_latencyLock );
	if ( mb_latencyHead - mb_latencyTail < MB_LATENCY_FRAMES ) {
		f = &mb_latency[mb_latencyHead % MB_LATENCY_FRAMES];
		seq = ++mb_latencyHead;
		f->seq = seq;
		f->times = (refLatency_t){ .tag = tag };
		f->pending = MB_LAT_COMMIT | MB_LAT_GPU | MB_LAT_PRESENT;
	}
	os_unfair_lock_unlock( &mb_latencyLock );

	return seq;
}

/*
** MB_LatencyTime
**
** Fills in one of a record's times (host time in seconds, the CACurrentMediaTime clock; 0 = none).
*/
static void MB_LatencyTime( uint64_t seq, int which, CFTimeInterval t, uint64_t drawableID )
{
	mbLatencyFrame_t *f = &mb_latency[( seq - 1 ) % MB_LATENCY_FRAMES];

	os_unfair_lock_lock( &mb_latencyLock );
	if ( f->seq == seq && ( f->pending & which ) ) {
		if ( which == MB_LAT_GPU ) {
			f->times.gpuDoneUsec = (long long)( t * 1e6 );
		} else if ( which == MB_LAT_LATE_GPU ) {
			f->times.lateGpuDoneUsec = (long long)( t * 1e6 );
		} else {
			f->times.drawableID = drawableID;
			f->times.presentUsec = t > 0.0 ? (long long)( t * 1e6 ) : -1;	// 0: Core Animation says never shown
		}
		f->pending &= ~which;
	}
	os_unfair_lock_unlock( &mb_latencyLock );
}

// The pending presentation keeps this record alive until the final pass is submitted.
// A cancelled job never reaches here and has no second GPU completion to wait for.
static void MB_LatencyLateCommit( uint64_t seq )
{
	mbLatencyFrame_t *f = &mb_latency[( seq - 1 ) % MB_LATENCY_FRAMES];

	os_unfair_lock_lock( &mb_latencyLock );
	if ( f->seq == seq && ( f->pending & MB_LAT_PRESENT ) ) {
		f->pending |= MB_LAT_LATE_GPU;
		f->times.lateCommitUsec = MB_LatencyUsec();
	}
	os_unfair_lock_unlock( &mb_latencyLock );
}

/*
** MB_LatencyNotPresented
**
** A late present gave way to a newer frame: this frame was never presented.
*/
static void MB_LatencyNotPresented( uint64_t seq )
{
	mbLatencyFrame_t *f = &mb_latency[( seq - 1 ) % MB_LATENCY_FRAMES];

	os_unfair_lock_lock( &mb_latencyLock );
	if ( f->seq == seq ) {
		f->pending &= ~MB_LAT_PRESENT;	// presentUsec stays 0
	}
	os_unfair_lock_unlock( &mb_latencyLock );
}

/*
** MB_LatencyCommitted
*/
static void MB_LatencyCommitted( uint64_t seq, long long committed, qboolean presented )
{
	mbLatencyFrame_t *f = &mb_latency[( seq - 1 ) % MB_LATENCY_FRAMES];

	os_unfair_lock_lock( &mb_latencyLock );
	if ( f->seq == seq ) {
		f->times.commitUsec = committed;
		f->pending &= ~MB_LAT_COMMIT;
		if ( !presented ) {
			f->pending &= ~MB_LAT_PRESENT;	// no drawable was ready: presentUsec stays 0
		}
	}
	os_unfair_lock_unlock( &mb_latencyLock );
}

/*
** mbLatencyTag
**
** Called by the client before EndFrame: record the frame under this tag.
*/
void mbLatencyTag( int tag )
{
	mb_latencyTagged = qtrue;
	mb_latencyTag = tag;
}

/*
** mbLatencyPoll
**
** The oldest recorded frame, once its commit, GPU and present times are in.
*/
qboolean mbLatencyPoll( refLatency_t *times )
{
	mbLatencyFrame_t *f;
	qboolean ready = qfalse;

	os_unfair_lock_lock( &mb_latencyLock );
	if ( mb_latencyTail < mb_latencyHead ) {
		f = &mb_latency[mb_latencyTail % MB_LATENCY_FRAMES];
		if ( !( f->pending & MB_LAT_COMMIT ) && f->pending && MB_LatencyUsec() - f->times.commitUsec > MB_LATENCY_GIVEUP ) {
			if ( f->pending & MB_LAT_PRESENT ) {
				f->times.presentUsec = -2;	// its presented handler never ran
			}
			f->pending = 0;
		}
		if ( !f->pending ) {
			*times = f->times;
			mb_latencyTail++;
			ready = qtrue;
		}
	}
	os_unfair_lock_unlock( &mb_latencyLock );

	return ready;
}

// Diagnostics only. Take one timestamp after uploads and handler registration,
// immediately before the scene commit. A late handoff can submit another buffer.
static long long MB_CommitTimedScene( uint64_t latency, qboolean stats )
{
	uint64_t generation = mb_statsGeneration;
	__block CFTimeInterval committed;

	[mb_cmd addCompletedHandler:^( id<MTLCommandBuffer> buffer ) {
		CFTimeInterval end = buffer.GPUEndTime;

		if ( stats ) {
			CFTimeInterval start = buffer.GPUStartTime;

			if ( end >= start && start >= committed ) {
				CFTimeInterval now = CACurrentMediaTime();

				os_unfair_lock_lock( &mb_latencyLock );
				if ( generation == mb_statsGeneration ) {
					mb_statGPUTime += (uint64_t)( ( end - start ) * 1e9 );
					mb_statGPULatency += (uint64_t)( ( start - committed ) * 1e9 );
					mb_statCompletion += (uint64_t)( ( now - committed ) * 1e9 );
					mb_statGPUFrames++;
				}
				os_unfair_lock_unlock( &mb_latencyLock );
			}
		}
		if ( latency ) {
			MB_LatencyTime( latency, MB_LAT_GPU, end, 0 );
		}
	}];
	committed = CACurrentMediaTime();
	[mb_cmd commit];
	return (long long)( committed * 1e6 );
}

/*
** mbEndFrame
*/
void mbEndFrame( void )
{
	uint64_t serial = mb_frameSerial;
	uint64_t latency = 0;		// this frame's cl_latencyStats record

	if ( mb_latencyTagged ) {
		mb_latencyTagged = qfalse;
		if ( mb_layer ) {
			latency = MB_LatencyBegin( mb_latencyTag );
		}
	}

	if ( !mb_layer ) {
		return;
	}

	@autoreleasepool {
		id<CAMetalDrawable> drawable;
		uint64_t late;		// how long it may still be presented late

		// end the scene pass (or run one for clears that nothing drew after, or to initialize the target)
		if ( mb_pendingClear || !mb_sceneColorValid ) {
			MB_BeginPass();
		}
		if ( mb_latePresent || mb_framesInFlight == 4 || mb_windowed ) {
			// Smoothed interval for late presentation, the four-slot queue and a window's spaced presents.
			uint64_t now = mach_absolute_time();

			if ( mb_frameEnd ) {
				int64_t delta = (int64_t)( now - mb_frameEnd ) - (int64_t)mb_frameInterval;

				mb_frameInterval = mb_frameInterval ? (uint64_t)( (int64_t)mb_frameInterval + delta / 8 ) : now - mb_frameEnd;
			}
			mb_frameEnd = now;
		}
		drawable = MB_TakeDrawable();
		late = drawable ? 0 : MB_LateWindow();
		MB_EndPass( qfalse );
		mb_worldView = mb_framePassed = qfalse;
		MB_BeginCommandBuffer();
		if ( mb_temporalPass || mb_temporalEnded || mb_dofScene ) {
			// the next frame's scene (one the front end didn't end is shown without its effects)
			mb_temporalPass = mb_temporalEnded = mb_dofScene = qfalse;
			mb_temporalObjectOn = qfalse;
			mb_dirty |= MB_DIRTY_PIPELINE;
			MB_TemporalTransformChanged();
		}

		// final pass into the drawable, if one is ready; the grade as it is now (a late present keeps a copy)
		MB_UpdateFinal( Com_Clamp( 0.5f, 2.0f, r_contrast->value ), Com_Clamp( 0.0f, 2.0f, r_vibrance->value ) );
		mb_viewMoved = qfalse;
		mb_hadDrawable[mb_frameSlot] = drawable != nil;
		mb_statFrames++;
		if ( !drawable ) {
			if ( mb_heldBack ) {
				mb_statHeldBack++;
			} else {
				mb_statSkipped++;
			}
		}
		if ( drawable ) {
			MB_EncodeFinal( mb_cmd, drawable, mb_sceneColor, &mb_final, latency, r_metalPresentStats->integer );
		}

		// Frame completion is read from this event, not from a completed handler: handlers arrived ~1.3 ms after
		// the GPU had finished (and, with a present in the command buffer, only at the display's next refresh
		// while the screen was locked), so the frames-in-flight wait followed the notification, not the GPU.
		[mb_cmd encodeSignalEvent:mb_frameEvent value:serial];
		if ( drawable ) {
			// The scene buffer uses unretained references. After a layer change
			// Core Animation can drop the drawable before this buffer retires.
			// Hold just its attachment through completion, never the drawable.
			id<MTLTexture> target = drawable.texture;
			[mb_cmd addCompletedHandler:^( id<MTLCommandBuffer> buffer ) {
				(void)target;
			}];
			if ( mb_displayLinkOn ) {
				MB_TrackDisplayLinkGpuWork();
			} else if ( mb_vsync && !mb_windowed && mb_layer.maximumDrawableCount >= 3 && !MB_Timedemo() ) {
				MB_WatchVsync( drawable );
			}
			[mb_cmd presentDrawable:drawable];
		}

		MB_CommitUploads();
		long long committed = 0;
		qboolean stats = r_metalPresentStats->integer != 0;

		if ( stats || latency ) {
			committed = MB_CommitTimedScene( latency, stats );
		} else {
			[mb_cmd commit];
		}
		if ( mb_sceneFenceUpdated ) {
			mb_sceneFenceArmed = qtrue;
			mb_sceneFenceUpdated = qfalse;
		}
		MB_TrackPendingCmd( mb_cmd, serial );
		mb_lastSubmit = mach_absolute_time();
		{
			uint64_t frameBegin = mb_frameStart ? mb_frameStart : mb_resumed;

			if ( frameBegin && mb_lastSubmit > frameBegin ) {
				uint64_t cpu = mb_lastSubmit - frameBegin;

				mb_cpuTime = cpu > mb_cpuTime ? cpu : mb_cpuTime - ( mb_cpuTime - cpu ) / 8;
			}
		}
		if ( late && !MB_PostLatePresent( latency, late ) ) {
			late = 0;
		}
		if ( latency ) {
			MB_LatencyCommitted( latency, committed, drawable != nil || late );
		}
		mb_submitted[mb_frameSlot] = mb_cmd;
		mb_cmd = nil;
	}

	// Wait for the next frame's ring slot (and with vsync for its drawable) now, at the end of this frame: the
	// waits happen before the engine's frame limiter and input sampling, never between input sampling and present.
	{
		uint64_t t0, t1;

		MB_MeasureBusy();
		t0 = mach_absolute_time();
		MB_WaitNextSlot( serial );
		t1 = mach_absolute_time();
		MB_PaceQueue( serial, t1 - t0 > mb_lateMargin / 100 );
		mb_frameStart = 0;
		t1 = mach_absolute_time();
		mb_statSlotWait += t1 - t0;

		if ( mb_vsync ) {
			if ( mb_displayLinkOn ) {
				MB_DisplayLinkWait();
			} else {
				MB_ShortenQueue();
				@autoreleasepool {
					mb_nextDrawable = [mb_layer nextDrawable];
				}
			}
			mb_statDrawableWait += mach_absolute_time() - t1;
		}
		mb_cmdDeadline = 0;
	}

	// Hand finished readbacks to their callbacks before the next frame's input sampling.
	{
		mb_frameSerial++;
		mb_depthValid = mb_stencilValid = mb_depthLeft = qfalse;		// a new frame starts with depth/stencil cleared, even after a readback
		MB_SelectRing( (int)( mb_frameSerial % mb_framesInFlight ) );
		if ( mb_numRetired ) {
			MB_ReleaseRetired( mb_frameEvent.signaledValue );
		} else {
			MB_PrunePendingCmds();
		}
		MB_ProcessReadbacks( qfalse );
		MB_InstallSpecials( 8 );
	}
	mb_resumed = mach_absolute_time();
}

/*
** mbWakeGPU
**
** Called by the engine when a frame starts, right after its frame limiter's wait and before the input is sampled. The
** GPU powers down after ~1.5 ms without work, and the next commit then waits ~0.3-0.5 ms for it to come back: at 250
** fps every frame did (commit to GPU start ~0.6 ms in play, against ~0.1 ms with the GPU awake). A tiny command buffer
** now has it up when the frame commits, ~0.3-0.6 ms later (a wake-up 0.4-0.8 ms ahead of the commit works best; from
** ~1.4 ms ahead the GPU starts to doze again). Nothing waits for it, and it runs before the frame's work in the queue.
** Skipped when something was committed within the last millisecond (at ~1000 fps the GPU never sleeps).
*/
void mbWakeGPU( void )
{
	uint64_t now;

	if ( !mb_layer || !r_metalWakeGPU->integer ) {
		return;
	}

	now = mach_absolute_time();
	if ( now - mb_lastSubmit < mb_wakeIdle ) {
		return;
	}

	// Drop a stale offer before the wake blit. A live offer has no queue slot yet.
	if ( mb_lateDeadline && now > mb_lateDeadline ) {
		MB_CancelLatePresent();
	}
	MB_WakeCommit();
	mb_lastSubmit = now;
	mb_statWakes++;
}

/*
=============================================================

STATE

=============================================================
*/

static void MB_SetCap( int cap, qboolean on )
{
	switch ( cap ) {
	case MB_BLEND:
		if ( mb_blend != on ) {
			mb_blend = on;
			mb_dirty |= MB_DIRTY_PIPELINE;
		}
		break;
	case MB_DEPTH_TEST:
		if ( mb_depthTest != on ) {
			mb_depthTest = on;
			mb_dirty |= MB_DIRTY_DEPTHSTENCIL;
		}
		break;
	case MB_ALPHA_TEST:
		if ( mb_alphaTest != on ) {
			mb_alphaTest = on;
			mb_dirty |= MB_DIRTY_PIPELINE;
		}
		break;
	case MB_CULL_FACE:
		if ( mb_cull != on ) {
			mb_cull = on;
			mb_dirty |= MB_DIRTY_CULL;
		}
		break;
	case MB_POLYGON_OFFSET_FILL:
		if ( mb_polygonOffset != on ) {
			mb_polygonOffset = on;
			mb_dirty |= MB_DIRTY_BIAS;
		}
		break;
	case MB_STENCIL_TEST:
		if ( mb_stencilTest != on ) {
			mb_stencilTest = on;
			mb_dirty |= MB_DIRTY_DEPTHSTENCIL;
		}
		break;
	case MB_SCISSOR_TEST:
		if ( mb_scissorTest != on ) {
			mb_scissorTest = on;
			mb_dirty |= MB_DIRTY_SCISSOR;
		}
		break;
	case MB_FOG:
		if ( mb_fog != on ) {
			mb_fog = on;
			mb_dirty |= MB_DIRTY_FSUNIFORMS;
		}
		break;
	case MB_DEPTH_CLAMP:
		mb_depthClamp = on;		// resolved per draw (MB_PrepareDraw)
		break;
	case MB_CLIP_PLANE0:
		if ( mb_clipPlaneOn != on ) {
			mb_clipPlaneOn = on;
			mb_dirty |= MB_DIRTY_TRANSFORM;
		}
		break;
	case MB_TEXTURE_2D:
		mb_units[mb_activeUnit].enabled = on;	// resolved per draw
		break;
	default:
		break;
	}
}

void mbEnable( int cap )
{
	MB_SetCap( cap, qtrue );
}

void mbDisable( int cap )
{
	MB_SetCap( cap, qfalse );
}

void mbBlendFunc( int sfactor, int dfactor )
{
	int src = MB_BlendIndex( sfactor );
	int dst = MB_BlendIndex( dfactor );

	if ( src != mb_srcBlend || dst != mb_dstBlend ) {
		mb_srcBlend = src;
		mb_dstBlend = dst;
		mb_dirty |= MB_DIRTY_PIPELINE;
	}
}

void mbDepthFunc( int func )
{
	if ( mb_depthFunc != func ) {
		mb_depthFunc = func;
		mb_dirty |= MB_DIRTY_DEPTHSTENCIL;
	}
}

void mbDepthMask( qboolean flag )
{
	flag = flag ? qtrue : qfalse;
	if ( mb_depthWrite != flag ) {
		mb_depthWrite = flag;
		mb_dirty |= MB_DIRTY_DEPTHSTENCIL;
	}
}

void mbDepthRange( double zNear, double zFar )
{
	if ( mb_depthNear != zNear || mb_depthFar != zFar ) {
		mb_depthNear = zNear;
		mb_depthFar = zFar;
		mb_dirty |= MB_DIRTY_VIEWPORT;
	}
}

void mbDepthFloor( float floor )
{
	if ( mb_depthFloor != floor ) {
		mb_depthFloor = floor;
		mb_dirty |= MB_DIRTY_VIEWPORT;
	}
}

void mbAlphaFunc( int func, float ref )
{
	if ( mb_alphaFunc != func || mb_alphaRef != ref ) {
		if ( ( mb_alphaFunc == MB_ALWAYS ) != ( func == MB_ALWAYS ) ) {
			mb_dirty |= MB_DIRTY_PIPELINE;
		}
		mb_alphaFunc = func;
		mb_alphaRef = ref;
		mb_dirty |= MB_DIRTY_FSUNIFORMS;
	}
}

void mbCullFace( int mode )
{
	if ( mb_cullFace != mode ) {
		mb_cullFace = mode;
		mb_dirty |= MB_DIRTY_CULL;
	}
}

void mbPolygonMode( int face, int mode )
{
	if ( mb_fillMode != mode ) {
		mb_fillMode = mode;
		mb_dirty |= MB_DIRTY_FILL | MB_DIRTY_BIAS;
	}
}

void mbPolygonOffset( float factor, float units )
{
	if ( mb_offsetFactor != factor || mb_offsetUnits != units ) {
		mb_offsetFactor = factor;
		mb_offsetUnits = units;
		mb_dirty |= MB_DIRTY_BIAS;
	}
}

void mbColorMask( qboolean red, qboolean green, qboolean blue, qboolean alpha )
{
	unsigned mask = ( red ? MTLColorWriteMaskRed : 0 ) | ( green ? MTLColorWriteMaskGreen : 0 ) | ( blue ? MTLColorWriteMaskBlue : 0 );

	if ( mb_colorMask != mask ) {
		mb_colorMask = mask;
		mb_dirty |= MB_DIRTY_PIPELINE;
	}
}

void mbStencilFunc( int func, int ref, unsigned int mask )
{
	if ( mb_stencilFunc != func || mb_stencilReadMask != mask ) {
		mb_stencilFunc = func;
		mb_stencilReadMask = mask;
		mb_dirty |= MB_DIRTY_DEPTHSTENCIL;
	}
	if ( mb_stencilRef != ref ) {
		mb_stencilRef = ref;
		mb_dirty |= MB_DIRTY_STENCILREF;
	}
}

void mbStencilOp( int fail, int zfail, int zpass )
{
	if ( mb_stencilFail != fail || mb_stencilZFail != zfail || mb_stencilZPass != zpass ) {
		mb_stencilFail = fail;
		mb_stencilZFail = zfail;
		mb_stencilZPass = zpass;
		mb_dirty |= MB_DIRTY_DEPTHSTENCIL;
	}
}

void mbStencilMask( unsigned int mask )
{
	if ( mb_stencilWriteMask != mask ) {
		mb_stencilWriteMask = mask;
		mb_dirty |= MB_DIRTY_DEPTHSTENCIL;
	}
}

void mbFogf( int pname, float param )
{
	float *value;

	switch ( pname ) {
	case MB_FOG_START:
		value = &mb_fogStart;
		break;
	case MB_FOG_END:
		value = &mb_fogEnd;
		break;
	default:
		return;
	}
	if ( memcmp( value, &param, sizeof( param ) ) ) {
		*value = param;
		mb_dirty |= MB_DIRTY_FSUNIFORMS;
	}
}

void mbFogfv( int pname, const float *params )
{
	if ( pname == MB_FOG_COLOR ) {
		if ( memcmp( mb_fogColor, params, sizeof( mb_fogColor ) ) ) {
			memcpy( mb_fogColor, params, sizeof( mb_fogColor ) );
			mb_dirty |= MB_DIRTY_FSUNIFORMS;
		}
	} else {
		mbFogf( pname, params[0] );
	}
}

void mbClipPlane( int plane, const double *equation )
{
	const float *m = mb_modelview[mb_modelviewDepth];
	double inv[16];
	int j;

	// GL stores the plane in eye space: equation * inverse(modelview at the time of the call)
	if ( !MB_InvertMatrix( m, inv ) ) {
		return;
	}
	for ( j = 0; j < 4; j++ ) {
		mb_clipPlaneEye[j] = equation[0] * inv[j * 4 + 0] + equation[1] * inv[j * 4 + 1]
			+ equation[2] * inv[j * 4 + 2] + equation[3] * inv[j * 4 + 3];
	}
	mb_dirty |= MB_DIRTY_TRANSFORM;
}

void mbViewport( int x, int y, int width, int height )
{
	if ( mb_viewport[0] != x || mb_viewport[1] != y || mb_viewport[2] != width || mb_viewport[3] != height ) {
		mb_viewport[0] = x;
		mb_viewport[1] = y;
		mb_viewport[2] = width;
		mb_viewport[3] = height;
		mb_dirty |= MB_DIRTY_VIEWPORT;
	}
}

void mbScissor( int x, int y, int width, int height )
{
	if ( mb_scissor[0] != x || mb_scissor[1] != y || mb_scissor[2] != width || mb_scissor[3] != height ) {
		mb_scissor[0] = x;
		mb_scissor[1] = y;
		mb_scissor[2] = width;
		mb_scissor[3] = height;
		mb_dirty |= MB_DIRTY_SCISSOR;
	}
}

/*
=============================================================

MATRICES

=============================================================
*/

static float *MB_CurrentMatrix( void )
{
	return mb_matrixMode == MB_PROJECTION ? mb_projection[mb_projectionDepth] : mb_modelview[mb_modelviewDepth];
}

void mbMatrixMode( int mode )
{
	mb_matrixMode = mode;
}

void mbLoadMatrixf( const float *m )
{
	memcpy( MB_CurrentMatrix(), m, 16 * sizeof( float ) );
	mb_dirty |= MB_DIRTY_TRANSFORM;
}

void mbLoadIdentity( void )
{
	MB_Identity( MB_CurrentMatrix() );
	mb_dirty |= MB_DIRTY_TRANSFORM;
}

static void MB_MultiplyCurrent( const float *m )
{
	float *current = MB_CurrentMatrix();
	float result[16];

	MB_MultiplyMatrix( current, m, result );
	memcpy( current, result, sizeof( result ) );
	mb_dirty |= MB_DIRTY_TRANSFORM;
}

void mbOrtho( double left, double right, double bottom, double top, double zNear, double zFar )
{
	float m[16];

	memset( m, 0, sizeof( m ) );
	m[0] = (float)( 2.0 / ( right - left ) );
	m[5] = (float)( 2.0 / ( top - bottom ) );
	m[10] = (float)( -2.0 / ( zFar - zNear ) );
	m[12] = (float)( -( right + left ) / ( right - left ) );
	m[13] = (float)( -( top + bottom ) / ( top - bottom ) );
	m[14] = (float)( -( zFar + zNear ) / ( zFar - zNear ) );
	m[15] = 1.0f;
	MB_MultiplyCurrent( m );
}

void mbTranslatef( float x, float y, float z )
{
	float m[16];

	MB_Identity( m );
	m[12] = x;
	m[13] = y;
	m[14] = z;
	MB_MultiplyCurrent( m );
}

void mbPushMatrix( void )
{
	if ( mb_matrixMode == MB_PROJECTION ) {
		if ( mb_projectionDepth < MB_MATRIX_STACK - 1 ) {
			memcpy( mb_projection[mb_projectionDepth + 1], mb_projection[mb_projectionDepth], 16 * sizeof( float ) );
			mb_projectionDepth++;
		}
	} else if ( mb_modelviewDepth < MB_MATRIX_STACK - 1 ) {
		memcpy( mb_modelview[mb_modelviewDepth + 1], mb_modelview[mb_modelviewDepth], 16 * sizeof( float ) );
		mb_modelviewDepth++;
	}
}

void mbPopMatrix( void )
{
	if ( mb_matrixMode == MB_PROJECTION ) {
		if ( mb_projectionDepth > 0 ) {
			mb_projectionDepth--;
		}
	} else if ( mb_modelviewDepth > 0 ) {
		mb_modelviewDepth--;
	}
	mb_dirty |= MB_DIRTY_TRANSFORM;
}

/*
** MB_TemporalTransform
**
** In a temporal scene: the draw's last frame's transform (the last frame's projection times the object's or the
** camera's motion times this modelview) for its motion vectors, and the jitter added to this frame's (clip x and y
** move by the jitter times w: the same sub-pixel offset whatever the depth).
*/
static void MB_TemporalTransform( const float *mv )
{
	float prevModelview[16];
	int c;

	MB_MultiplyMatrix( mb_temporalObjectOn ? mb_temporalObjectDelta : mb_temporalView.cameraDelta, mv, prevModelview );
	MB_MultiplyMatrix( mb_temporalPrevProj, prevModelview, mb_tvsu.prevMvp );
	for ( c = 0; c < 4; c++ ) {
		mb_vsu.mvp[c * 4 + 0] += mb_temporalJitterClip[0] * mb_vsu.mvp[c * 4 + 3];
		mb_vsu.mvp[c * 4 + 1] += mb_temporalJitterClip[1] * mb_vsu.mvp[c * 4 + 3];
	}
	mb_tvsu.jitter[0] = mb_temporalJitterClip[0];
	mb_tvsu.jitter[1] = mb_temporalJitterClip[1];
	mb_tvsuDirty = qtrue;
}

/*
** MB_UpdateTransform
**
** mvp = projection * modelview; the shader takes GL clip z [-w, w] to Metal's [0, w] after the multiply.
** Folding the remap into the matrix rounds depth differently from GL1 on Apple's GL, so z-fighting where
** models touch the world came out differently (the fixed views: 281 pixels -> 1 on a model standing on a floor).
** The clip plane goes to object space so the shader needs one dot product.
*/
static void MB_UpdateTransform( void )
{
	const float *mv = mb_modelview[mb_modelviewDepth];
	int c;

	// the 2D window and the entities reload the matrices they already have: nothing to recompute then
	if ( mb_vsuTransformValid && mb_vsuClipPlaneOn == mb_clipPlaneOn
		&& !memcmp( mb_vsuModelview, mv, sizeof( mb_vsuModelview ) )
		&& !memcmp( mb_vsuProjection, mb_projection[mb_projectionDepth], sizeof( mb_vsuProjection ) )
		&& ( !mb_clipPlaneOn || !memcmp( mb_vsuClipPlaneEye, mb_clipPlaneEye, sizeof( mb_vsuClipPlaneEye ) ) ) ) {
		return;
	}
	memcpy( mb_vsuModelview, mv, sizeof( mb_vsuModelview ) );
	memcpy( mb_vsuProjection, mb_projection[mb_projectionDepth], sizeof( mb_vsuProjection ) );
	memcpy( mb_vsuClipPlaneEye, mb_clipPlaneEye, sizeof( mb_vsuClipPlaneEye ) );
	mb_vsuClipPlaneOn = mb_clipPlaneOn;
	mb_vsuTransformValid = qtrue;

	MB_MultiplyMatrix( mb_projection[mb_projectionDepth], mv, mb_vsu.mvp );
	if ( mb_temporalPass ) {
		MB_TemporalTransform( mv );
	}

	mb_vsu.eyeZ[0] = mv[2];
	mb_vsu.eyeZ[1] = mv[6];
	mb_vsu.eyeZ[2] = mv[10];
	mb_vsu.eyeZ[3] = mv[14];

	if ( mb_clipPlaneOn ) {
		for ( c = 0; c < 4; c++ ) {
			mb_vsu.clipPlane[c] = (float)( mb_clipPlaneEye[0] * mv[c * 4 + 0] + mb_clipPlaneEye[1] * mv[c * 4 + 1]
				+ mb_clipPlaneEye[2] * mv[c * 4 + 2] + mb_clipPlaneEye[3] * mv[c * 4 + 3] );
		}
	} else {
		mb_vsu.clipPlane[0] = mb_vsu.clipPlane[1] = mb_vsu.clipPlane[2] = 0.0f;
		mb_vsu.clipPlane[3] = 1.0f;
	}
}

/*
=============================================================

DRAW STATE

=============================================================
*/

static mbTexture_t *MB_TextureForName( unsigned int name )
{
	if ( !name || name >= (unsigned int)mb_maxTextures || !mb_textures[name].allocated ) {
		return NULL;
	}
	return &mb_textures[name];
}

static void MB_ApplyScissor( void )
{
	int x0, y0, x1, y1;

	if ( mb_scissorTest ) {
		// GL's origin is bottom-left, Metal's top-left
		x0 = mb_scissor[0];
		y0 = mb_height - ( mb_scissor[1] + mb_scissor[3] );
		x1 = x0 + mb_scissor[2];
		y1 = y0 + mb_scissor[3];
		if ( x0 < 0 ) x0 = 0;
		if ( y0 < 0 ) y0 = 0;
		if ( x1 > mb_width ) x1 = mb_width;
		if ( y1 > mb_height ) y1 = mb_height;
	} else {
		x0 = y0 = 0;
		x1 = mb_width;
		y1 = mb_height;
	}

	mb_scissorEmpty = ( x1 <= x0 || y1 <= y0 ) ? qtrue : qfalse;
	if ( !mb_scissorEmpty ) {
		[mb_enc setScissorRect:(MTLScissorRect){ (NSUInteger)x0, (NSUInteger)y0, (NSUInteger)( x1 - x0 ), (NSUInteger)( y1 - y0 ) }];
	}
}

static void MB_ApplyViewport( double zNear, double zFar )
{
	[mb_enc setViewport:(MTLViewport){ mb_viewport[0], mb_height - ( mb_viewport[1] + mb_viewport[3] ),
		mb_viewport[2], mb_viewport[3], zNear, zFar }];
}

static void MB_ApplyRaster( void )
{
	if ( mb_dirty & MB_DIRTY_CULL ) {
		MTLCullMode cull = MTLCullModeNone;
		if ( mb_cull ) {
			cull = mb_cullFace == MB_FRONT ? MTLCullModeFront : MTLCullModeBack;
		}
		[mb_enc setCullMode:cull];
	}
	if ( mb_dirty & MB_DIRTY_FILL ) {
		[mb_enc setTriangleFillMode:mb_fillMode == MB_LINE ? MTLTriangleFillModeLines : MTLTriangleFillModeFill];
	}
	if ( mb_dirty & MB_DIRTY_BIAS ) {
		if ( mb_polygonOffset && mb_fillMode != MB_LINE ) {
			[mb_enc setDepthBias:mb_offsetUnits slopeScale:mb_offsetFactor clamp:0.0f];
		} else {
			[mb_enc setDepthBias:0.0f slopeScale:0.0f clamp:0.0f];
		}
	}
}

/*
** MB_PrepareDraw
**
** Applies the GL state to the encoder before a draw: viewport, scissor, raster and depth/stencil state,
** the sampled textures, the pipeline and the fragment uniforms. Returns qfalse if nothing can be drawn.
** The caller copies the vertices afterwards, then calls MB_Draw*.
*/
static qboolean MB_PrepareDraw( void )
{
	uint32_t texMask = 0, texFlags = 0;
	int u, numUnits;

	if ( !MB_BeginPass() ) {
		return qfalse;
	}

	if ( mb_dirty & MB_DIRTY_SCISSOR ) {
		MB_ApplyScissor();
	}
	if ( mb_scissorEmpty ) {
		return qfalse;
	}
	if ( mb_dirty & MB_DIRTY_VIEWPORT ) {
		MB_ApplyViewport( mb_depthNear == 0.0 && mb_depthFar == 1.0 ? mb_depthFloor : mb_depthNear, mb_depthFar );
	}
	if ( mb_dirty & MB_DIRTY_RASTER ) {
		MB_ApplyRaster();
	}
	if ( mb_depthClamp || mb_encDepthClamp ) {
		// clamped only with the full depth range, as r_depthClamp asks (the view weapon's and the sky's clip)
		qboolean clamp = mb_depthClamp && mb_depthNear == 0.0 && mb_depthFar == 1.0;

		if ( clamp != mb_encDepthClamp ) {
			[mb_enc setDepthClipMode:clamp ? MTLDepthClipModeClamp : MTLDepthClipModeClip];
			mb_encDepthClamp = clamp;
		}
	}
	if ( mb_dirty & MB_DIRTY_STENCILREF ) {
		[mb_enc setStencilReferenceValue:(uint32_t)mb_stencilRef & 0xff];
	}
	if ( mb_dirty & MB_DIRTY_DEPTHSTENCIL ) {
		void *state = MB_DepthStencilState( MB_DepthStencilKey() );

		if ( state != mb_encDepthStencil ) {
			[mb_enc setDepthStencilState:MB_OBJ( state )];
			mb_encDepthStencil = state;
		}
	}

	// textures: a unit samples if texturing is enabled on it and its name has an image (GL: an incomplete
	// texture disables the unit)
	numUnits = mbMultitexture ? MB_MAX_UNITS : 1;
	for ( u = 0; u < numUnits; u++ ) {
		mbTexture_t *t;

		if ( !mb_units[u].enabled ) {
			continue;
		}
		t = MB_TextureForName( mb_units[u].texture );
		if ( !t || !t->texture ) {
			continue;
		}

		if ( t->samplerDirty ) {
			MB_UpdateSampler( t );
		}
		if ( mb_encTexture[u] != t->texture ) {
			[mb_enc setFragmentTexture:MB_OBJ( t->texture ) atIndex:u];
			mb_encTexture[u] = t->texture;
		}
		if ( mb_encSampler[u] != t->sampler ) {
			[mb_enc setFragmentSamplerState:MB_OBJ( t->sampler ) atIndex:u];
			mb_encSampler[u] = t->sampler;
		}
		t->usedSerial = mb_frameSerial;
		if ( t->ringCount > 0 ) {
			t->ringSerial[t->ringSlot] = mb_frameSerial;
		}

		texMask |= 1u << u;
		if ( t->rgbOnly ) {
			texFlags |= MB_FS_RGB0 << u;
		}
	}
	if ( texMask != mb_texMask ) {
		mb_texMask = texMask;
		mb_dirty |= MB_DIRTY_PIPELINE;
	}
	if ( texFlags != mb_texFlags ) {
		mb_texFlags = texFlags;
		mb_dirty |= MB_DIRTY_FSUNIFORMS;
	}

	if ( mb_dirty & ( MB_DIRTY_PIPELINE | MB_DIRTY_FSUNIFORMS ) ) {
		uint32_t key = MB_PipelineKey(), special = MB_SpecialKey( key );

		if ( special != mb_encPipelineKey ) {
			void *pipeline = MB_SpecialPipeline( special );

			if ( pipeline ) {
				key = special;
			}
			if ( key != mb_encPipelineKey ) {
				if ( !pipeline ) {
					pipeline = MB_Pipeline( key );
				}
				if ( !pipeline ) {
					return qfalse;
				}
				[mb_enc setRenderPipelineState:MB_OBJ( pipeline )];
				mb_encPipelineKey = key;
			}
		}
	}

	if ( ( mb_encPipelineKey & MB_PIPE_SPECIAL ) && !( mb_encPipelineKey & ( ( 1u << 2 ) | MB_PIPE_FOG ) ) ) {
		// a special pipeline without alpha test and fog reads none of them
		if ( mb_dirty & MB_DIRTY_FSUNIFORMS ) {
			mb_fsuPending = qtrue;
		}
	} else if ( ( mb_dirty & MB_DIRTY_FSUNIFORMS ) || mb_fsuPending ) {
		mbFSUniforms_t fsu;
		float range = mb_fogEnd - mb_fogStart;

		memcpy( fsu.fogColor, mb_fogColor, sizeof( fsu.fogColor ) );
		fsu.fogEnd = mb_fogEnd;
		fsu.fogScale = range != 0.0f ? 1.0f / range : 1e30f;
		fsu.alphaRef = mb_alphaRef;
		fsu.alphaFunc = MB_CompareIndex( mb_alphaFunc );
		fsu.env0 = mb_units[0].env;
		fsu.env1 = mb_units[1].env;
		fsu.flags = mb_texFlags | ( mb_fog ? MB_FS_FOG : 0 );
		fsu.pad = 0;
		if ( !mb_encFSUValid || memcmp( &mb_encFSU, &fsu, sizeof( fsu ) ) ) {
			[mb_enc setFragmentBytes:&fsu length:sizeof( fsu ) atIndex:0];
			mb_encFSU = fsu;
			mb_encFSUValid = qtrue;
		}
		mb_fsuPending = qfalse;
	}

	if ( mb_dirty & MB_DIRTY_TRANSFORM ) {
		MB_UpdateTransform();
	}

	mb_dirty = 0;
	return qtrue;
}

// after the vertices were copied (the ring may have grown since MB_PrepareDraw); streams: the buffer the
// stream offsets point into (the ring, or the static buffer)
// The caller owns the selected ring or static buffer throughout this call.
static void MB_BindVertices( __unsafe_unretained id<MTLBuffer> streams )
{
	// Static world draws often share the entire vertex layout and transform.
	// Ring offsets change on every allocation, so leave those draws uncached.
	if ( streams != mb_staticBuffer || mb_encStreams != streams || memcmp( &mb_encStaticVSU, &mb_vsu, sizeof( mb_vsu ) ) ) {
		[mb_enc setVertexBytes:&mb_vsu length:sizeof( mb_vsu ) atIndex:1];
		if ( streams == mb_staticBuffer ) {
			mb_encStaticVSU = mb_vsu;
		}
	}
	if ( mb_encStreams != streams ) {
		[mb_enc setVertexBuffer:streams offset:0 atIndex:0];
		mb_encStreams = streams;
	}
	if ( mb_skinDraw && mb_encSkin != mb_skinBuffer ) {
		[mb_enc setVertexBuffer:mb_skinBuffer offset:0 atIndex:2];
		mb_encSkin = mb_skinBuffer;
	}
	if ( mb_temporalPass && mb_tvsuDirty ) {
		[mb_enc setVertexBytes:&mb_tvsu length:sizeof( mb_tvsu ) atIndex:3];
		mb_tvsuDirty = qfalse;
	}
	mb_statDraws++;
}

/*
=============================================================

CLEARS

=============================================================
*/

void mbClearColor( float red, float green, float blue, float alpha )
{
	mb_clearColor[0] = red;
	mb_clearColor[1] = green;
	mb_clearColor[2] = blue;
	mb_clearColor[3] = alpha;
}

void mbClearDepth( double depth )
{
	mb_clearDepth = depth;
}

void mbClearStencil( int s )
{
	mb_clearStencil = s;
}

/*
** MB_ClearQuad
**
** A clear inside the pass: one triangle over the viewport-independent scissor rectangle, writing the clear
** values through the color/depth/stencil write masks (as glClear does).
*/
static void MB_ClearQuad( unsigned int mask )
{
	uint32_t key;
	uint64_t dsKey;
	void *pipeline, *state;
	float depth = (float)mb_clearDepth;
	float color[4];

	if ( !MB_BeginPass() ) {
		return;
	}
	if ( mb_dirty & MB_DIRTY_SCISSOR ) {
		MB_ApplyScissor();
		mb_dirty &= ~MB_DIRTY_SCISSOR;
	}
	if ( mb_scissorEmpty ) {
		return;
	}

	key = MB_PIPE_CLEAR | ( ( mask & MB_COLOR_BUFFER_BIT ) ? mb_colorMask << 12 : 0 ) | ( mb_temporalPass ? MB_PIPE_TEMPORAL : 0 );
	pipeline = MB_Pipeline( key );
	if ( !pipeline ) {
		return;
	}

	// depth always passes; stencil always passes and replaces
	dsKey = 1 | ( (uint64_t)MTLCompareFunctionAlways << 1 ) | ( ( mask & MB_DEPTH_BUFFER_BIT ) ? 1u << 4 : 0 );
	if ( mask & MB_STENCIL_BUFFER_BIT ) {
		dsKey |= ( 1u << 5 ) | ( (uint64_t)MTLCompareFunctionAlways << 6 )
			| ( (uint64_t)MTLStencilOperationReplace << 9 )
			| ( (uint64_t)MTLStencilOperationReplace << 12 )
			| ( (uint64_t)MTLStencilOperationReplace << 15 )
			| ( (uint64_t)0xff << 18 )
			| ( (uint64_t)( mb_stencilWriteMask & 0xff ) << 26 );
	}
	state = MB_DepthStencilState( dsKey );

	[mb_enc setViewport:(MTLViewport){ 0, 0, mb_width, mb_height, 0, 1 }];

	color[0] = mb_clearColor[0];
	color[1] = mb_clearColor[1];
	color[2] = mb_clearColor[2];
	color[3] = 1.0f;

	[mb_enc setRenderPipelineState:MB_OBJ( pipeline )];
	[mb_enc setDepthStencilState:MB_OBJ( state )];
	[mb_enc setStencilReferenceValue:(uint32_t)mb_clearStencil & 0xff];
	[mb_enc setCullMode:MTLCullModeNone];
	[mb_enc setTriangleFillMode:MTLTriangleFillModeFill];
	[mb_enc setDepthBias:0.0f slopeScale:0.0f clamp:0.0f];
	[mb_enc setVertexBytes:&depth length:sizeof( depth ) atIndex:1];
	[mb_enc setFragmentBytes:color length:sizeof( color ) atIndex:0];
	[mb_enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
	mb_statClearQuads++;
	mb_encStreams = nil; // depth replaced the vertex uniforms at index 1

	// the draw state must be set again
	mb_encPipelineKey = 0xffffffff;
	mb_encDepthStencil = NULL;
	mb_encFSUValid = qfalse;
	mb_fsuPending = qfalse;
	mb_dirty |= MB_DIRTY_VIEWPORT | MB_DIRTY_RASTER | MB_DIRTY_DEPTHSTENCIL | MB_DIRTY_STENCILREF
		| MB_DIRTY_PIPELINE | MB_DIRTY_FSUNIFORMS;
}

void mbClear( unsigned int mask )
{
	qboolean full;

	mask &= MB_COLOR_BUFFER_BIT | MB_DEPTH_BUFFER_BIT | MB_STENCIL_BUFFER_BIT;
	// the write masks apply to clears
	if ( !mb_colorMask ) {
		mask &= ~MB_COLOR_BUFFER_BIT;
	}
	if ( !mb_depthWrite ) {
		mask &= ~MB_DEPTH_BUFFER_BIT;
	}
	if ( !( mb_stencilWriteMask & 0xff ) ) {
		mask &= ~MB_STENCIL_BUFFER_BIT;
	}
	if ( !mask || !mb_sceneColor ) {
		return;
	}

	// before the pass begins, a clear of the whole target becomes its load action
	full = !mb_scissorTest || ( mb_scissor[0] <= 0 && mb_scissor[1] <= 0
		&& mb_scissor[0] + mb_scissor[2] >= mb_width && mb_scissor[1] + mb_scissor[3] >= mb_height );
	if ( !mb_enc && full
		&& ( !( mask & MB_COLOR_BUFFER_BIT ) || mb_colorMask == ( MTLColorWriteMaskRed | MTLColorWriteMaskGreen | MTLColorWriteMaskBlue ) )
		&& ( !( mask & MB_STENCIL_BUFFER_BIT ) || ( mb_stencilWriteMask & 0xff ) == 0xff ) ) {
		if ( mask & MB_COLOR_BUFFER_BIT ) {
			memcpy( mb_pendingClearColor, mb_clearColor, sizeof( mb_pendingClearColor ) );
		}
		if ( mask & MB_DEPTH_BUFFER_BIT ) {
			mb_pendingClearDepth = mb_clearDepth;
		}
		if ( mask & MB_STENCIL_BUFFER_BIT ) {
			mb_pendingClearStencil = mb_clearStencil;
		}
		mb_pendingClear |= mask;
		return;
	}

	MB_ClearQuad( mask );
}

/*
=============================================================

TEXTURES

=============================================================
*/

static int MB_FullMipCount( int width, int height )
{
	int size = width > height ? width : height;
	int levels = 1;

	while ( size > 1 ) {
		size >>= 1;
		levels++;
	}
	return levels;
}

static id<MTLTexture> MB_NewTexture( MTLPixelFormat format, int width, int height, int levels, qboolean rgbOnly )
{
	MTLTextureDescriptor *desc;
	id<MTLTexture> texture;

	@autoreleasepool {
		desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:format width:width height:height mipmapped:NO];
		desc.mipmapLevelCount = levels;
		desc.usage = MTLTextureUsageShaderRead;
		desc.storageMode = MTLStorageModeShared;
		if ( format == MTLPixelFormatR8Unorm ) {
			desc.swizzle = MTLTextureSwizzleChannelsMake( MTLTextureSwizzleZero, MTLTextureSwizzleZero, MTLTextureSwizzleZero, MTLTextureSwizzleRed );
		} else if ( rgbOnly ) {
			desc.swizzle = MTLTextureSwizzleChannelsMake( MTLTextureSwizzleRed, MTLTextureSwizzleGreen, MTLTextureSwizzleBlue, MTLTextureSwizzleOne );
		}
		texture = [mb_device newTextureWithDescriptor:desc];
	}
	return texture;
}

static qboolean MB_SameTexture( id<MTLTexture> a, id<MTLTexture> b )
{
	MTLTextureSwizzleChannels sa = a.swizzle, sb = b.swizzle;

	return a.width == b.width && a.height == b.height && a.mipmapLevelCount == b.mipmapLevelCount
		&& a.pixelFormat == b.pixelFormat && sa.alpha == sb.alpha && a.storageMode == b.storageMode;
}

static void MB_ReleaseTextureStorage( mbTexture_t *t )
{
	int i;

	if ( t->ringCount > 0 ) {
		for ( i = 0; i < t->ringCount; i++ ) {
			if ( t->ring[i] ) {
				MB_Retire( (__bridge_transfer id)t->ring[i] );
				t->ring[i] = NULL;
			}
			t->ringSerial[i] = 0;
			t->ringBlitSerial[i] = 0;
		}
		t->ringCount = 0;
		t->ringSlot = 0;
		t->texture = NULL;
	} else if ( t->texture ) {
		MB_Retire( (__bridge_transfer id)t->texture );
		t->texture = NULL;
	}
}

/*
** MB_ReplaceTexture
**
** The name's texture is still read by a frame in flight (or by this frame): give the name a new texture
** (reused from the pool when one is free). copy: the new texture starts with the old contents (GPU copy).
** Returns qfalse if allocation fails (leaving the existing texture intact).
*/
static qboolean MB_ReplaceTexture( mbTexture_t *t, qboolean copy, uint64_t completed )
{
	void *oldPtr = t->ringCount > 0 ? t->ring[t->ringSlot] : t->texture;
	id<MTLTexture> old = MB_OBJ( oldPtr );
	id<MTLTexture> fresh = nil;
	int i;

	if ( !old ) {
		return qfalse;
	}

	for ( i = 0; i < mb_numPooled; i++ ) {
		if ( mb_texturePool[i].serial <= completed && MB_SameTexture( MB_OBJ( mb_texturePool[i].texture ), old ) ) {
			fresh = (__bridge_transfer id<MTLTexture>)mb_texturePool[i].texture;
			mb_texturePool[i] = mb_texturePool[--mb_numPooled];
			break;
		}
	}
	if ( !fresh ) {
		fresh = MB_NewTexture( old.pixelFormat, (int)old.width, (int)old.height, (int)old.mipmapLevelCount, t->rgbOnly );
	}
	if ( !fresh ) {
		return qfalse;
	}

	// Transfer ownership of old now that fresh succeeded.
	old = (__bridge_transfer id<MTLTexture>)oldPtr;

	t->blitSerial = 0;
	if ( copy ) {
		[MB_UploadBlit() copyFromTexture:old toTexture:fresh];
		t->blitSerial = mb_frameSerial;
	}

	// Never recycle a GPU-optimized texture into mb_texturePool (subsequent CPU writes would stall).
	if ( t->optimized ) {
		MB_Retire( old );
	} else {
		// keep the old one for the next replacement once its frames are done
		if ( mb_numPooled == MB_TEXTURE_POOL ) {
			MB_Retire( (__bridge_transfer id)mb_texturePool[0].texture );
			mb_texturePool[0] = mb_texturePool[--mb_numPooled];
		}
		mb_texturePool[mb_numPooled].texture = (__bridge_retained void *)old;
		mb_texturePool[mb_numPooled].serial = mb_frameSerial;
		mb_numPooled++;
	}

	if ( t->ringCount > 0 ) {
		t->ring[t->ringSlot] = (__bridge_retained void *)fresh;
		t->ringSerial[t->ringSlot] = 0;
		t->ringBlitSerial[t->ringSlot] = t->blitSerial;
		t->texture = t->ring[t->ringSlot];
	} else {
		t->texture = (__bridge_retained void *)fresh;
	}
	t->usedSerial = 0;
	t->immutable = qfalse;
	t->optimized = qfalse;
	mb_statOrphans++;
	return qtrue;
}

/*
** MB_WriteTexture
**
** Writes one region of one level. fullImage: the write covers the whole texture (one level, all of it),
** so a replaced texture needs no copy of the old contents.
*/
static void MB_WriteTexture( mbTexture_t *t, int level, int x, int y, int width, int height,
	const void *bytes, NSUInteger bytesPerRow, NSUInteger byteCount, qboolean fullImage )
{
	uint64_t completed = t->usedSerial || t->blitSerial ? mb_frameEvent.signaledValue : 0;
	__unsafe_unretained id<MTLTexture> texture;

	if ( t->usedSerial > completed || t->optimized ) {
		if ( !MB_ReplaceTexture( t, !fullImage, completed ) ) {
			return;
		}
	}
	texture = MB_OBJ( t->texture );

	if ( t->blitSerial > completed ) {
		// GPU copies into this texture are pending: write after them, on the GPU
		uint32_t offset;
		byte *staging = MB_RingAlloc( byteCount, &offset );

		memcpy( staging, bytes, byteCount );
		[MB_UploadBlit() copyFromBuffer:mb_ring sourceOffset:offset sourceBytesPerRow:bytesPerRow
			sourceBytesPerImage:byteCount sourceSize:MTLSizeMake( width, height, 1 )
			toTexture:texture destinationSlice:0 destinationLevel:level destinationOrigin:MTLOriginMake( x, y, 0 )];
		t->blitSerial = mb_frameSerial;
		if ( t->ringCount > 0 ) {
			t->ringBlitSerial[t->ringSlot] = mb_frameSerial;
		}
	} else {
		[texture replaceRegion:MTLRegionMake2D( x, y, width, height ) mipmapLevel:level withBytes:bytes bytesPerRow:bytesPerRow];
	}
}

static qboolean MB_IsCompressed( MTLPixelFormat format )
{
	return format == MTLPixelFormatBC1_RGBA || format == MTLPixelFormatBC2_RGBA || format == MTLPixelFormatBC3_RGBA;
}

static NSUInteger MB_LevelBytesPerRow( MTLPixelFormat format, int width )
{
	if ( MB_IsCompressed( format ) ) {
		return (NSUInteger)( ( width + 3 ) / 4 ) * ( format == MTLPixelFormatBC1_RGBA ? 8 : 16 );
	}
	return (NSUInteger)width * ( format == MTLPixelFormatR8Unorm ? 1 : 4 );
}

static NSUInteger MB_LevelBytes( MTLPixelFormat format, int width, int height )
{
	if ( MB_IsCompressed( format ) ) {
		return MB_LevelBytesPerRow( format, width ) * ( ( height + 3 ) / 4 );
	}
	return MB_LevelBytesPerRow( format, width ) * height;
}

/*
** MB_PixelFormat
**
** Internal formats as GL1 uploads them: everything uncompressed is RGBA8 (the 16-bit request formats of
** r_texturebits 16 are stored at 32 bits); RGB-like formats sample alpha 1 through a swizzle.
*/
static MTLPixelFormat MB_PixelFormat( int internalformat, qboolean *rgbOnly )
{
	*rgbOnly = qfalse;
	switch ( internalformat ) {
	case MB_ALPHA8:
		return MTLPixelFormatR8Unorm;
	case 3:
	case MB_RGB:
	case MB_RGB5:
	case MB_RGB8:
	case MB_RGB4_S3TC:
		*rgbOnly = qtrue;
		return MTLPixelFormatRGBA8Unorm;
	case MB_COMPRESSED_RGB_S3TC_DXT1_EXT:
		*rgbOnly = qtrue;
		return MTLPixelFormatBC1_RGBA;
	case MB_COMPRESSED_RGBA_S3TC_DXT1_EXT:
		return MTLPixelFormatBC1_RGBA;
	case MB_COMPRESSED_RGBA_S3TC_DXT3_EXT:
		return MTLPixelFormatBC2_RGBA;
	case MB_COMPRESSED_RGBA_S3TC_DXT5_EXT:
		return MTLPixelFormatBC3_RGBA;
	default:
		return MTLPixelFormatRGBA8Unorm;
	}
}

/*
** MB_UnpackRGBA
**
** Client pixels as tightly packed RGBA8 rows (GL's default unpack alignment of 4 for 3-byte formats).
*/
static const void *MB_UnpackRGBA( int width, int height, int format, const void *pixels )
{
	const byte *src;
	byte *dst, *out;
	size_t srcRow;
	int x, y;

	if ( format != MB_RGB && format != MB_BGR ) {
		return pixels;
	}

	srcRow = ( (size_t)width * 3 + 3 ) & ~(size_t)3;
	out = dst = MB_Scratch( (size_t)width * height * 4 );
	for ( y = 0; y < height; y++ ) {
		src = (const byte *)pixels + y * srcRow;
		for ( x = 0; x < width; x++, src += 3, dst += 4 ) {
			if ( format == MB_BGR ) {
				dst[0] = src[2];
				dst[1] = src[1];
				dst[2] = src[0];
			} else {
				dst[0] = src[0];
				dst[1] = src[1];
				dst[2] = src[2];
			}
			dst[3] = 255;
		}
	}
	return out;
}

/*
** MB_BoundTexture
*/
static mbTexture_t *MB_BoundTexture( void )
{
	return MB_TextureForName( mb_units[mb_activeUnit].texture );
}

/*
=============================================================

THE RADAR'S PICTURE

The Competitive HUD's radar (RE_RegisterRadar2D, cl_uicomp.cpp): a texture the GPU writes from each cell's floors
(the UI's memory, read in place: no copy), its texels for one height. A storey's change then costs a dispatch in the
upload command buffer (the cells that can change, their texels that do), not a picture made and uploaded. Written in
place: the frames that still draw it finish first (an event wait); a draw of this frame recorded before the change
shows the new texels (the radar draws after it).

=============================================================
*/

// the radar no longer has this texture (a CPU image, a delete): its memory goes back once its frames are done
static void MB_RadarForget( mbTexture_t *t )
{
	if ( mb_radar.name && t == &mb_textures[mb_radar.name] ) {
		if ( mb_radar.buffer ) {
			MB_Retire( (__bridge_transfer id)mb_radar.buffer );
			mb_radar.buffer = NULL;
		}
		mb_radar.name = 0;
	}
}

// its texels for height z: all of them (full: a thread a texel), else those of the cells that can change that do (a
// thread a cell; the list the UI made). On obj_team2's floors and a match's heights, a warm GPU, the edges smoothed
// (session 96): 6.3 us a change and the whole picture 48 us at 1920x1080 (2 texels a cell), 6.6 and 102 at 2560x1440 (3)
static void MB_RadarPaint( float z, qboolean full )
{
	mbTexture_t *t = &mb_textures[mb_radar.name];
	const uint64_t completed = mb_frameEvent.signaledValue;
	const uint64_t drawn = t->usedSerial < mb_frameSerial ? t->usedSerial : mb_frameSerial - 1;	// (this frame's own: before it)
	mbRadarParams_t params = { (uint32_t)mb_radar.cw, (uint32_t)mb_radar.ch, (uint32_t)mb_radar.texels, z, mb_radar.z, { 0, 0, 0 } };
	id<MTLComputeCommandEncoder> enc;
	id<MTLBuffer> buffer = MB_OBJ( mb_radar.buffer );

	mb_radar.z = z;
	if ( !full && !mb_radar.numChanging ) {
		return;
	}
	if ( drawn > completed ) {
		[MB_UploadCommands() encodeWaitForEvent:mb_frameEvent value:drawn];
	}
	enc = MB_UploadCompute();
	[enc setComputePipelineState:full ? mb_radarFullPipeline : mb_radarPipeline];
	[enc setBuffer:buffer offset:0 atIndex:0];
	[enc setBuffer:buffer offset:mb_radar.floorsOffset atIndex:1];
	[enc setBuffer:buffer offset:mb_radar.changingOffset atIndex:2];
	[enc setBytes:&params length:sizeof( params ) atIndex:3];
	[enc setTexture:MB_OBJ( t->texture ) atIndex:0];
	if ( full ) {
		[enc dispatchThreads:MTLSizeMake( t->width, t->height, 1 ) threadsPerThreadgroup:MTLSizeMake( 16, 4, 1 )];
	} else {
		[enc dispatchThreads:MTLSizeMake( mb_radar.numChanging, 1, 1 ) threadsPerThreadgroup:MTLSizeMake( 64, 1, 1 )];
	}
	t->blitSerial = mb_frameSerial;
}

qboolean mbRadarImage( int cw, int ch, int texels, void *memory, int bytes, void ( *release )( void *memory ),
	int floorsOffset, int changingOffset, int numChanging, float z )
{
	mbTexture_t *t = MB_BoundTexture();
	const int width = cw * texels, height = ch * texels;
	id<MTLBuffer> buffer = nil;

	if ( t && mb_radarPipeline && cw > 0 && ch > 0 && texels > 0 && width <= mbMaxTextureSize() && height <= mbMaxTextureSize() ) {
		@autoreleasepool {
			buffer = [mb_device newBufferWithBytesNoCopy:memory length:(NSUInteger)bytes options:MTLResourceStorageModeShared
				deallocator:^( void *pointer, NSUInteger length ) { release( pointer ); }];
		}
	}
	if ( !buffer ) {
		release( memory );
		return qfalse;
	}

	// the texture: the radar's own at this size kept (painted over), else a new one (the old one lives until its
	// frames are done)
	if ( !t->gpuOnly || t->width != width || t->height != height ) {
		MTLTextureDescriptor *desc;
		id<MTLTexture> picture;

		@autoreleasepool {
			desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:width height:height mipmapped:NO];
			desc.usage = MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite;
			desc.storageMode = MTLStorageModePrivate;
			picture = [mb_device newTextureWithDescriptor:desc];
		}
		if ( !picture ) {
			return qfalse;	// (the buffer, released here, gives the memory back)
		}
		MB_ReleaseTextureStorage( t );
		t->texture = (__bridge_retained void *)picture;
		t->width = width;
		t->height = height;
		t->format = MTLPixelFormatRGBA8Unorm;
		t->rgbOnly = qfalse;
		t->levels = t->definedLevels = 1;
		t->usedSerial = t->blitSerial = 0;
		t->samplerDirty = qtrue;
		t->gpuOnly = qtrue;
		t->optimized = qfalse;
		t->immutable = qfalse;
		t->dynamic = qfalse;
	}

	if ( mb_radar.name ) {
		MB_RadarForget( &mb_textures[mb_radar.name] );	// (an older floor list's memory)
	}
	mb_radar.name = (unsigned int)( t - mb_textures );
	mb_radar.buffer = (__bridge_retained void *)buffer;
	mb_radar.floorsOffset = (NSUInteger)floorsOffset;
	mb_radar.changingOffset = (NSUInteger)changingOffset;
	mb_radar.cw = cw;
	mb_radar.ch = ch;
	mb_radar.texels = texels;
	mb_radar.numChanging = numChanging;
	MB_RadarPaint( z, qtrue );
	return qtrue;
}

void mbRadarHeight( unsigned int texture, float z )
{
	if ( texture && texture == mb_radar.name && z != mb_radar.z ) {
		MB_RadarPaint( z, qfalse );
	}
}

/*
** MB_DefineLevel
**
** Makes sure the bound texture has a level of this size and format (glTexImage2D semantics). Returns the
** texture to write, or NULL.
*/
static mbTexture_t *MB_DefineLevel( int level, MTLPixelFormat format, qboolean rgbOnly, int width, int height, qboolean mipmapped )
{
	mbTexture_t *t = MB_BoundTexture();

	if ( !t || width <= 0 || height <= 0 || level < 0 ) {
		return NULL;
	}

	if ( level == 0 ) {
		// Allocate the chain once. Only defined levels are visible to the sampler.
		int levels = mipmapped ? MB_FullMipCount( width, height ) : 1;
		if ( !t->texture || t->width != width || t->height != height || t->levels != levels
			|| t->format != format || t->rgbOnly != rgbOnly || t->gpuOnly || t->ringCount > 0 ) {
			// a new image: a new texture (the old one lives until its frames are done)
			MB_RadarForget( t );
			t->gpuOnly = qfalse;
			MB_ReleaseTextureStorage( t );
			t->texture = (__bridge_retained void *)MB_NewTexture( format, width, height, levels, rgbOnly );
			if ( !t->texture ) {
				return NULL;
			}
			t->width = width;
			t->height = height;
			t->format = format;
			t->rgbOnly = rgbOnly;
			t->levels = levels;
			t->definedLevels = 1;
			t->usedSerial = t->blitSerial = 0;
			t->samplerDirty = qtrue;
			t->optimized = qfalse;
			t->dynamic = qfalse;
		}
		t->immutable = qfalse;
		return t;
	}

	// Both uploaders supply a contiguous prefix. Never expose a gap to the sampler.
	if ( !t->texture || level >= t->levels || level > t->definedLevels || format != t->format || t->gpuOnly
		|| width != ( t->width >> level ? t->width >> level : 1 ) || height != ( t->height >> level ? t->height >> level : 1 ) ) {
		return NULL;	// not a mip level of the current image
	}
	if ( level == t->definedLevels ) {
		t->definedLevels = level + 1;
		t->samplerDirty = qtrue;
	}
	return t;
}

void mbGenTextures( int n, unsigned int *textures )
{
	int i;

	for ( i = 0; i < n; i++ ) {
		unsigned int name;
		mbTexture_t *t;

		if ( mb_numFree > MB_NAME_REUSE_MIN ) {
			name = (unsigned int)mb_freeHead;
			mb_freeHead = mb_textures[name].nextFree;
			if ( mb_freeHead < 0 ) {
				mb_freeTail = -1;
			}
			mb_numFree--;
		} else {
			name = mb_nextTextureName++;
			if ( name >= (unsigned int)mb_maxTextures ) {
				int oldMax = mb_maxTextures;

				mb_maxTextures = mb_maxTextures ? mb_maxTextures * 2 : 4096;
				mb_textures = realloc( mb_textures, mb_maxTextures * sizeof( *mb_textures ) );
				memset( mb_textures + oldMax, 0, ( mb_maxTextures - oldMax ) * sizeof( *mb_textures ) );
			}
		}

		t = &mb_textures[name];
		memset( t, 0, sizeof( *t ) );
		t->allocated = qtrue;
		// GL's defaults
		t->minFilter = MB_NEAREST_MIPMAP_LINEAR;
		t->magFilter = MB_LINEAR;
		t->wrapS = t->wrapT = MB_REPEAT;
		t->anisotropy = 1;
		t->samplerDirty = qtrue;
		t->nextFree = -1;
		textures[i] = name;
	}
}

void mbDeleteTextures( int n, const unsigned int *textures )
{
	int i;

	for ( i = 0; i < n; i++ ) {
		mbTexture_t *t = MB_TextureForName( textures[i] );

		if ( !t ) {
			continue;
		}
		MB_RadarForget( t );
		t->gpuOnly = qfalse;
		MB_ReleaseTextureStorage( t );
		t->allocated = qfalse;

		// The name waits in a queue before reuse, so a stale name in the front end's bind cache rarely meets a
		// new image. Units keep the name bound: GL would unbind it, but a reused name then resolves to the new
		// image instead of to nothing.
		t->nextFree = -1;
		if ( mb_freeTail >= 0 ) {
			mb_textures[mb_freeTail].nextFree = (int)textures[i];
		} else {
			mb_freeHead = (int)textures[i];
		}
		mb_freeTail = (int)textures[i];
		mb_numFree++;
	}
}

void mbSelectTexture( int unit )
{
	mb_activeUnit = unit;
}

void mbBindTexture( int target, unsigned int texture )
{
	mb_units[mb_activeUnit].texture = texture;		// resolved per draw
}

void mbTexEnv( int mode )
{
	uint32_t env;

	switch ( mode ) {
	case MB_MODULATE:	env = MB_ENV_MODULATE; break;
	case MB_REPLACE:	env = MB_ENV_REPLACE; break;
	case MB_DECAL:		env = MB_ENV_DECAL; break;
	case MB_ADD:		env = MB_ENV_ADD; break;
	case MB_COMBINE:	env = MB_ENV_COMBINE; break;
	default:
		// MB_COMBINE4_NV (GLS_MULTITEXTURE_ENV): Apple's GL had no NV_texture_env_combine4, so GL1's
		// glTexEnv call failed with an invalid-enum error there and the unit kept its previous mode. Same here.
		return;
	}
	if ( mb_units[mb_activeUnit].env != env ) {
		mb_units[mb_activeUnit].env = env;
		mb_dirty |= MB_DIRTY_FSUNIFORMS;
	}
}

static void MB_TexParameter( int pname, int param )
{
	mbTexture_t *t = MB_BoundTexture();

	if ( !t ) {
		return;
	}
	switch ( pname ) {
	case MB_TEXTURE_MIN_FILTER:
		t->samplerDirty |= t->minFilter != param;
		t->minFilter = param;
		break;
	case MB_TEXTURE_MAG_FILTER:
		t->samplerDirty |= t->magFilter != param;
		t->magFilter = param;
		break;
	case MB_TEXTURE_WRAP_S:
		t->samplerDirty |= t->wrapS != param;
		t->wrapS = param;
		break;
	case MB_TEXTURE_WRAP_T:
		t->samplerDirty |= t->wrapT != param;
		t->wrapT = param;
		break;
	case MB_TEXTURE_MAX_ANISOTROPY_EXT:
		t->samplerDirty |= t->anisotropy != param;
		t->anisotropy = param;
		break;
	default:
		break;
	}
}

void mbTexParameterf( int target, int pname, float param )
{
	MB_TexParameter( pname, (int)param );
}

void mbTexParameteri( int target, int pname, int param )
{
	MB_TexParameter( pname, param );
}

void mbTexImage2D( int level, int internalformat, int width, int height, int format, const void *pixels, qboolean mipmapped )
{
	qboolean rgbOnly;
	MTLPixelFormat storage = MB_PixelFormat( internalformat, &rgbOnly );
	mbTexture_t *t;

	if ( !pixels || MB_IsCompressed( storage ) ) {
		return;
	}
	t = MB_DefineLevel( level, storage, rgbOnly, width, height, mipmapped );
	if ( !t ) {
		return;
	}
	if ( t->format != MTLPixelFormatR8Unorm ) {
		pixels = MB_UnpackRGBA( width, height, format, pixels );
	}
	NSUInteger row = MB_LevelBytesPerRow( t->format, width );
	MB_WriteTexture( t, level, 0, 0, width, height, pixels, row, row * height, t->levels == 1 );
}

void mbTexSubImage2D( int target, int level, int xoffset, int yoffset, int width, int height, int format, int type, const void *pixels )
{
	mbTexture_t *t = MB_BoundTexture();
	int w, h;

	if ( !t || !t->texture || !pixels || level < 0 || level >= t->definedLevels || MB_IsCompressed( t->format ) || width <= 0 || height <= 0
		|| t->gpuOnly ) {
		return;
	}
	w = t->width >> level ? t->width >> level : 1;
	h = t->height >> level ? t->height >> level : 1;
	if ( xoffset < 0 || yoffset < 0 || xoffset > w || yoffset > h || width > w - xoffset || height > h - yoffset ) {
		return;
	}
	pixels = MB_UnpackRGBA( width, height, format, pixels );
	t->dynamic = qtrue;
	t->immutable = qfalse;
	// Leave t->optimized set until MB_WriteTexture replaces an optimized texture safely.
	MB_WriteTexture( t, level, xoffset, yoffset, width, height, pixels, (NSUInteger)width * 4, (NSUInteger)width * height * 4,
		t->levels == 1 && xoffset == 0 && yoffset == 0 && width == w && height == h );
}

void mbSetTextureImmutable( unsigned int texture )
{
	mbTexture_t *t = MB_TextureForName( texture );

	if ( t && t->texture && !t->dynamic && !t->gpuOnly ) {
		t->immutable = qtrue;
	}
}

/*
** mbTexSubImage2DDiscard
**
** Discard-semantics sub-image upload (R_UploadDlights): cycles a lazily-allocated per-texture ring of
** mb_framesInFlight shared MTLTextures and writes directly via replaceRegion: on Apple Silicon unified
** memory without GPU-to-GPU copies, upload command buffers, or texture orphaning.
*/
void mbTexSubImage2DDiscard( int target, int level, int xoffset, int yoffset, int width, int height, int format, int type, const void *pixels )
{
	mbTexture_t *t = MB_BoundTexture();
	int w, h, slots, i, chosen = -1;
	uint64_t completed;
	NSUInteger bytesPerRow;

	if ( !t || !t->texture || !pixels || level != 0 || t->levels != 1 || MB_IsCompressed( t->format )
		|| width <= 0 || height <= 0 || t->gpuOnly || ( (__bridge id<MTLTexture>)t->texture ).storageMode != MTLStorageModeShared ) {
		return;
	}
	w = t->width;
	h = t->height;
	if ( xoffset < 0 || yoffset < 0 || xoffset > w || yoffset > h || width > w - xoffset || height > h - yoffset ) {
		return;
	}
	if ( t->format != MTLPixelFormatR8Unorm ) {
		pixels = MB_UnpackRGBA( width, height, format, pixels );
	}
	bytesPerRow = MB_LevelBytesPerRow( t->format, width );
	completed = mb_frameEvent ? mb_frameEvent.signaledValue : 0;

	t->dynamic = qtrue;
	t->immutable = qfalse;
	if ( t->ringCount == 0 ) {
		slots = mb_framesInFlight < 2 ? 2 : ( mb_framesInFlight > MB_MAX_FRAMES ? MB_MAX_FRAMES : mb_framesInFlight );
		for ( i = 0; i < MB_MAX_FRAMES; i++ ) {
			t->ring[i] = NULL;
			t->ringSerial[i] = 0;
			t->ringBlitSerial[i] = 0;
		}
		if ( t->optimized ) {
			// Avoid CPU replaceRegion: into a GPU-optimized texture; start ring[0] fresh.
			id<MTLTexture> fresh = MB_NewTexture( t->format, t->width, t->height, 1, t->rgbOnly );
			if ( !fresh ) {
				return;
			}
			MB_Retire( (__bridge_transfer id)t->texture );
			t->ring[0] = (__bridge_retained void *)fresh;
			t->ringSerial[0] = 0;
			t->ringBlitSerial[0] = 0;
			t->blitSerial = 0;
			t->usedSerial = 0;
			t->optimized = qfalse;
		} else {
			t->ring[0] = t->texture;
			t->ringSerial[0] = t->usedSerial;
			t->ringBlitSerial[0] = t->blitSerial;
		}
		t->ringCount = slots;
		t->ringSlot = 0;
		t->texture = t->ring[0];
	}

	if ( t->ringSerial[t->ringSlot] <= completed && t->ringBlitSerial[t->ringSlot] <= completed ) {
		chosen = t->ringSlot;
	} else {
		for ( i = 1; i < t->ringCount; i++ ) {
			int cand = ( t->ringSlot + i ) % t->ringCount;

			if ( !t->ring[cand] ) {
				id<MTLTexture> fresh = MB_NewTexture( t->format, t->width, t->height, 1, t->rgbOnly );
				if ( !fresh ) {
					break;
				}
				t->ring[cand] = (__bridge_retained void *)fresh;
				t->ringSerial[cand] = 0;
				t->ringBlitSerial[cand] = 0;
				chosen = cand;
				break;
			}
			if ( t->ringSerial[cand] <= completed && t->ringBlitSerial[cand] <= completed ) {
				chosen = cand;
				break;
			}
		}
	}

	if ( chosen >= 0 ) {
		t->ringSlot = chosen;
		t->texture = t->ring[chosen];
		// Stamp ringSerial on upload so a second discard upload within the same frame
		// (multi-view / portal / mirror) selects a different ring slot instead of overwriting in-flight texels.
		t->ringSerial[chosen] = mb_frameSerial;
		t->ringBlitSerial[chosen] = 0;
		t->usedSerial = mb_frameSerial;
		t->blitSerial = 0;
		t->optimized = qfalse;
		[MB_OBJ( t->texture ) replaceRegion:MTLRegionMake2D( xoffset, yoffset, width, height )
			mipmapLevel:0 withBytes:pixels bytesPerRow:bytesPerRow];
		return;
	}

	// All ring slots are still in flight (more than mb_framesInFlight uploads to the same page in one frame).
	if ( !MB_ReplaceTexture( t, qfalse, completed ) ) {
		return;
	}
	t->ringSerial[t->ringSlot] = mb_frameSerial;
	t->ringBlitSerial[t->ringSlot] = 0;
	t->usedSerial = mb_frameSerial;
	[MB_OBJ( t->texture ) replaceRegion:MTLRegionMake2D( xoffset, yoffset, width, height )
		mipmapLevel:0 withBytes:pixels bytesPerRow:bytesPerRow];
}

void mbCompressedTexImage2D( int target, int level, int internalformat, int width, int height, int border, int imageSize, const void *data )
{
	qboolean rgbOnly;
	MTLPixelFormat storage = MB_PixelFormat( internalformat, &rgbOnly );
	mbTexture_t *t;
	NSUInteger bytes;

	if ( !data || !MB_IsCompressed( storage ) || width <= 0 || height <= 0 || imageSize <= 0 ) {
		return;
	}
	bytes = MB_LevelBytes( storage, width, height );
	if ( (NSUInteger)imageSize < bytes ) {
		return;
	}
	// Reserve the chain up front. Only contiguous uploaded levels are exposed to the sampler.
	t = MB_DefineLevel( level, storage, rgbOnly, width, height, qtrue );
	if ( !t ) {
		return;
	}
	MB_WriteTexture( t, level, 0, 0, width, height, data, MB_LevelBytesPerRow( t->format, width ), bytes, t->levels == 1 );
}

/*
=============================================================

CLIENT ARRAYS AND INDEXED DRAWS

=============================================================
*/

void mbStageArrays( const void *colors, int colorStride, const void *st, int stStride )
{
	mb_colorArray = (mbArray_t){ colors, colorStride ? colorStride : 4 };
	mb_units[0].texCoords = (mbArray_t){ st, stStride ? stStride : 8 };
}

void mbBatchArrays( const void *xyz, int stride, const void *colors, int colorStride, const void *st, int stStride )
{
	// A new batch may reuse the same address with different positions and indices.
	mb_positionCount = 0;
	mb_vertexArray = (mbArray_t){ xyz, stride };
	mbStageArrays( colors, colorStride, st, stStride );
}

void mbSecondaryTexCoords( const void *st, int stride )
{
	mb_units[1].enabled = st != NULL;
	mb_units[1].texCoords = (mbArray_t){ st, stride ? stride : 8 };
}

static void MB_IndexedArrays( const mbArray_t *arrays[4], const mbSkinDraw_t *skin )
{
	// Skinning computes positions, base UVs and (with lights) colors.
	arrays[0] = skin ? NULL : &mb_vertexArray;
	arrays[1] = mb_colorArray.pointer && !( skin && skin->numLights >= 0 ) ? &mb_colorArray : NULL;
	arrays[2] = ( mb_texMask & 1 ) && mb_units[0].texCoords.pointer && !skin ? &mb_units[0].texCoords : NULL;
	arrays[3] = ( mb_texMask & 2 ) && mb_units[1].texCoords.pointer ? &mb_units[1].texCoords : NULL;
	mb_vsu.posSize = 3;
	mb_vsu.colorFloat = 0;
}

/*
** MB_StreamArrays
**
** Stream the draw into one ring buffer and return its index offset. Stages can share the
** batch indices with the positions. Projected lights supply a scratch list that changes in place.
*/
static uint32_t MB_StreamArrays( int numVertexes, int count, const unsigned int *indices, qboolean batchIndices )
{
	static const int elementBytes[4] = { 12, 4, 8, 8 };
	const mbArray_t *arrays[4];
	NSUInteger offsets[4], bytes[4];
	qboolean reusePositions, reuseIndices;
	NSUInteger indexBytes;
	NSUInteger total;
	byte *base;
	uint32_t baseOffset;
	unsigned generation;
	int i;

	if ( indices ) {
		indexBytes = (NSUInteger)count * sizeof(*indices);
	} else {
		indexBytes = 0;
		for ( i = 0; i < mb_numMeshSlices; i++ ) {
			if ( mb_meshSlices[i].offset < 0 || !mb_indexBuffer ) {
				indexBytes += ( (NSUInteger)mb_meshSlices[i].count * sizeof(uint16_t) + 3 ) & ~(NSUInteger)3;
			}
		}
	}

	MB_IndexedArrays( arrays, mb_skinDraw );

	for ( ;; ) {
		// A ring change invalidates the saved position range in MB_SelectRing.
		reusePositions = arrays[0] && mb_positionCount == numVertexes;
		reuseIndices = ( !indices && indexBytes == 0 ) || ( reusePositions && batchIndices && mb_indexCount == count );
		total = 0;
		for ( i = reusePositions ? 1 : 0; i < 4; i++ ) {
			const mbArray_t *a = arrays[i];
			bytes[i] = 0;
			if ( !a ) {
				continue;
			}
			// Lightmapped geometry interleaves the two float2 UVs. Include
			// the final lightmap pair in the first copy and share its stride.
			if ( i == 3 && bytes[2] && a->stride == 16 && arrays[2]->stride == 16
				&& a->pointer == arrays[2]->pointer + 8 ) {
				offsets[3] = offsets[2] + 8;
				// The ring rounds the first UV stream (16*n - 8) up to the full pair.
				_Static_assert( MB_RING_ALIGN % 16 == 0, "UV pairs require 16-byte alignment" );
				bytes[2] += 8;
				continue;
			}
			offsets[i] = total;
			bytes[i] = (NSUInteger)( numVertexes - 1 ) * a->stride + elementBytes[i];
			total += ( bytes[i] + MB_RING_ALIGN - 1 ) & ~(NSUInteger)( MB_RING_ALIGN - 1 );
		}
		generation = mb_ringGeneration;
		const NSUInteger allocBytes = total + ( reuseIndices ? 0 : indexBytes );
		if ( allocBytes ) {
			base = MB_RingAlloc( allocBytes, &baseOffset );
			if ( !reusePositions || generation == mb_ringGeneration ) {
				break;
			}
			// The ring grew. Allocate space for positions in the new buffer too.
		} else {
			base = NULL;
			baseOffset = 0;
			break;
		}
	}

	if ( reusePositions ) {
		mb_vsu.offset[0] = mb_positionOffset;
		mb_vsu.stride[0] = arrays[0]->stride;
	} else if ( arrays[0] ) {
		mb_positionOffset = baseOffset; // positions are the first stream
		mb_positionCount = numVertexes;
	}
	for ( i = reusePositions ? 1 : 0; i < 4; i++ ) {
		const mbArray_t *a = arrays[i];

		if ( !a ) {
			mb_vsu.stride[i] = 0;
			continue;
		}
		if ( bytes[i] ) memcpy( base + offsets[i], a->pointer, bytes[i] );
		mb_vsu.offset[i] = baseOffset + (uint32_t)offsets[i];
		mb_vsu.stride[i] = a->stride;
	}

	if ( reuseIndices ) {
		if ( !indices && !reusePositions && arrays[0] ) {
			mb_indexCount = 0;
		}
		return indices ? mb_indexOffset : 0;
	}
	if ( !indices ) {
		NSUInteger pos = 0;
		for ( i = 0; i < mb_numMeshSlices; i++ ) {
			if ( mb_meshSlices[i].offset < 0 || !mb_indexBuffer ) {
				const NSUInteger sliceBytes = (NSUInteger)mb_meshSlices[i].count * sizeof(uint16_t);
				memcpy( base + total + pos, mb_meshSlices[i].indices, sliceBytes );
				pos += ( sliceBytes + 3 ) & ~(NSUInteger)3;
			}
		}
		if ( !reusePositions && arrays[0] ) {
			mb_indexCount = 0;
		}
		return baseOffset + (uint32_t)total;
	}
	memcpy( base + total, indices, indexBytes );
	mb_indexCount = batchIndices && arrays[0] ? count : 0;
	mb_indexOffset = baseOffset + (uint32_t)total;
	return mb_indexOffset;
}

static void MB_EmitMeshSlices( int numSlices, const mbIndexSlice_t *slices, uint32_t fallbackRingOffset )
{
	NSUInteger pos = 0;
	int i;

	for ( i = 0; i < numSlices; i++ ) {
		const mbIndexSlice_t *sl = &slices[i];
		__unsafe_unretained id<MTLBuffer> buf;
		NSUInteger off;

		if ( sl->offset >= 0 && mb_indexBuffer ) {
			buf = mb_indexBuffer;
			off = (NSUInteger)sl->offset;
		} else {
			const NSUInteger sliceBytes = (NSUInteger)sl->count * sizeof(uint16_t);
			buf = mb_ring;
			off = (NSUInteger)fallbackRingOffset + pos;
			pos += ( sliceBytes + 3 ) & ~(NSUInteger)3;
		}
		if ( sl->baseVertex ) {
			[mb_enc drawIndexedPrimitives:MTLPrimitiveTypeTriangle indexCount:sl->count indexType:MTLIndexTypeUInt16
				indexBuffer:buf indexBufferOffset:off instanceCount:1 baseVertex:sl->baseVertex baseInstance:0];
		} else {
			[mb_enc drawIndexedPrimitives:MTLPrimitiveTypeTriangle indexCount:sl->count indexType:MTLIndexTypeUInt16
				indexBuffer:buf indexBufferOffset:off];
		}
	}
	if ( numSlices > 1 ) {
		mb_statDraws += (uint64_t)( numSlices - 1 );
	}
}

/*
** MB_DrawStaticElements
**
** mbDrawTriangles with the arrays in the static buffer (world faces): only the 32-bit indices are copied.
*/
static void MB_DrawStaticElements( int count, const unsigned int *indices )
{
	const mbArray_t *arrays[4];
	uint32_t indexOffset;
	int i;

	MB_IndexedArrays( arrays, NULL );
	for ( i = 0; i < 4; i++ ) {
		if ( arrays[i] ) {
			mb_vsu.offset[i] = (uint32_t)(uintptr_t)arrays[i]->pointer;
			mb_vsu.stride[i] = arrays[i]->stride;
		} else {
			mb_vsu.stride[i] = 0;
		}
	}

	const NSUInteger bytes = (NSUInteger)count * sizeof(uint32_t);
	uint32_t *out = (uint32_t *)MB_RingAlloc( bytes, &indexOffset );
	memcpy( out, indices, bytes );

	MB_BindVertices( mb_staticBuffer );
	[mb_enc drawIndexedPrimitives:MTLPrimitiveTypeTriangle indexCount:count indexType:MTLIndexTypeUInt32
		indexBuffer:mb_ring indexBufferOffset:indexOffset];
}

void mbDrawMeshSlices( int numVertexes, int numSlices, const mbIndexSlice_t *slices )
{
	if ( numSlices <= 0 || numVertexes <= 0 || !mb_vertexArray.pointer ) {
		return;
	}
	if ( mb_staticArrays ) {
		const mbArray_t *arrays[4];
		NSUInteger fallbackBytes = 0;
		uint32_t ringOffset = 0;
		int i;

		if ( !MB_PrepareDraw() ) {
			return;
		}
		MB_IndexedArrays( arrays, NULL );
		for ( i = 0; i < 4; i++ ) {
			if ( arrays[i] ) {
				mb_vsu.offset[i] = (uint32_t)(uintptr_t)arrays[i]->pointer;
				mb_vsu.stride[i] = arrays[i]->stride;
			} else {
				mb_vsu.stride[i] = 0;
			}
		}
		for ( i = 0; i < numSlices; i++ ) {
			if ( slices[i].offset < 0 || !mb_indexBuffer ) {
				fallbackBytes += ( (NSUInteger)slices[i].count * sizeof(uint16_t) + 3 ) & ~(NSUInteger)3;
			}
		}
		if ( fallbackBytes ) {
			byte *out = MB_RingAlloc( fallbackBytes, &ringOffset );
			NSUInteger pos = 0;
			for ( i = 0; i < numSlices; i++ ) {
				if ( slices[i].offset < 0 || !mb_indexBuffer ) {
					const NSUInteger sliceBytes = (NSUInteger)slices[i].count * sizeof(uint16_t);
					memcpy( out + pos, slices[i].indices, sliceBytes );
					pos += ( sliceBytes + 3 ) & ~(NSUInteger)3;
				}
			}
		}
		MB_BindVertices( mb_staticBuffer );
		MB_EmitMeshSlices( numSlices, slices, ringOffset );
		return;
	}

	mb_meshSlices = slices;
	mb_numMeshSlices = numSlices;
	mbDrawTriangles( numVertexes, 0, NULL, qfalse );
	mb_meshSlices = NULL;
	mb_numMeshSlices = 0;
}

void mbDrawTriangles( int numVertexes, int count, const unsigned int *indices, qboolean batchIndices )
{
	uint32_t indexOffset;

	if ( ( indices ? count <= 0 : mb_numMeshSlices <= 0 ) || numVertexes <= 0 || !mb_vertexArray.pointer ) {
		return;
	}
	if ( !MB_PrepareDraw() ) {
		return;
	}
	if ( mb_staticArrays ) {
		MB_DrawStaticElements( count, indices );
		return;
	}

	for ( ;; ) {
		unsigned generation = mb_ringGeneration;

		if ( mb_skinDraw ) {
			MB_SkinUniforms();
		}
		indexOffset = MB_StreamArrays( numVertexes, count, indices, batchIndices );
		if ( !mb_skinDraw || generation == mb_ringGeneration ) {
			break;
		}
		// the ring grew after the skinning uniforms were copied: copy them again
	}

	MB_BindVertices( mb_ring );
	if ( !indices ) {
		MB_EmitMeshSlices( mb_numMeshSlices, mb_meshSlices, indexOffset );
		return;
	}
	[mb_enc drawIndexedPrimitives:MTLPrimitiveTypeTriangle indexCount:count indexType:MTLIndexTypeUInt32
		indexBuffer:mb_ring indexBufferOffset:indexOffset];
}

/*
=============================================================

STATIC VERTEX DATA

=============================================================
*/

void *mbStaticAlloc( size_t bytes, int *offset )
{
	// offset 0 stays unused: an array pointer of 0 would read as no array
	NSUInteger start = ( ( mb_staticUsed ? mb_staticUsed : 16 ) + 15 ) & ~(NSUInteger)15;

	*offset = 0;
	if ( !mb_device || !bytes || bytes > MB_STATIC_BUFFER_MAX ) {
		return NULL;
	}
	if ( !mb_staticBuffer || start + bytes > mb_staticBuffer.length ) {
		NSUInteger size = mb_staticBuffer ? mb_staticBuffer.length * 2 : MB_STATIC_BUFFER_SIZE;
		id<MTLBuffer> buffer;

		while ( size < start + bytes ) {
			size *= 2;
		}
		if ( size > MB_STATIC_BUFFER_MAX ) {
			return NULL;
		}
		// Metal autoreleases some of its buffers on the way, and a level's load has no pool of its own: without this one
		// every level's stayed until the game quit
		@autoreleasepool {
			buffer = [mb_device newBufferWithLength:size options:MTLResourceStorageModeShared | MTLResourceHazardTrackingModeUntracked];
			if ( !buffer ) {
				return NULL;
			}
			buffer.label = @"static vertex data";
			if ( mb_staticBuffer ) {
				// draws already recorded keep the old buffer until their frames are done
				memcpy( buffer.contents, mb_staticBuffer.contents, mb_staticUsed );
				MB_Retire( mb_staticBuffer );
			}
			mb_staticBuffer = buffer;
		}
	}

	mb_staticUsed = start + bytes;
	*offset = (int)start;
	return (byte *)mb_staticBuffer.contents + start;
}

int mbStaticData( const void *data, int bytes )
{
	int offset;
	void *dst = mbStaticAlloc( bytes, &offset );
	if ( !dst ) {
		return -1;
	}
	memcpy( dst, data, bytes );
	return offset;
}

void mbStaticReset( void )
{
	MB_Retire( mb_staticBuffer );
	mb_staticBuffer = nil;
	mb_staticUsed = 0;
	mb_staticArrays = qfalse;
}

qboolean mbStaticArrays( qboolean on )
{
	if ( on && !mb_staticBuffer ) {
		return qfalse;
	}
	mb_staticArrays = on ? qtrue : qfalse;
	return qtrue;
}

/*
=============================================================

STATIC 16-BIT MODEL INDEX DATA

=============================================================
*/

int mbIndexStatic( const short *indices, int count )
{
	const NSUInteger bytes = (NSUInteger)count * sizeof(uint16_t);
	const NSUInteger start = ( mb_indexUsed + 3 ) & ~(NSUInteger)3;

	if ( !mb_device || !indices || count <= 0 || bytes > MB_INDEX_BUFFER_MAX ) {
		return -1;
	}
	if ( !mb_indexBuffer || start + bytes > mb_indexBuffer.length ) {
		NSUInteger size = mb_indexBuffer ? mb_indexBuffer.length * 2 : MB_INDEX_BUFFER_SIZE;
		id<MTLBuffer> buffer;

		while ( size < start + bytes ) {
			size *= 2;
		}
		if ( size > MB_INDEX_BUFFER_MAX ) {
			return -1;
		}
		@autoreleasepool {	// as in mbStaticAlloc
			buffer = [mb_device newBufferWithLength:size options:MTLResourceStorageModeShared | MTLResourceHazardTrackingModeUntracked];
			if ( !buffer ) {
				return -1;
			}
			buffer.label = @"static model indexes";
			if ( mb_indexBuffer ) {
				// draws already recorded keep the old buffer until their frames are done
				memcpy( buffer.contents, mb_indexBuffer.contents, mb_indexUsed );
				MB_Retire( mb_indexBuffer );
			}
			mb_indexBuffer = buffer;
		}
	}

	memcpy( (byte *)mb_indexBuffer.contents + start, indices, bytes );
	mb_indexUsed = start + bytes;
	return (int)start;
}

void mbIndexReset( void )
{
	MB_Retire( mb_indexBuffer );
	mb_indexBuffer = nil;
	mb_indexUsed = 0;
}

/*
=============================================================

GPU SKINNING

=============================================================
*/

int mbSkinStatic( const void *data, int bytes )
{
	NSUInteger start = ( mb_skinUsed + 15 ) & ~(NSUInteger)15;

	if ( !mb_device || !mb_skinVS || bytes <= 0 || ( bytes & 3 ) ) {
		return -1;
	}
	if ( !mb_skinBuffer || start + bytes > mb_skinBuffer.length ) {
		NSUInteger size = mb_skinBuffer ? mb_skinBuffer.length * 2 : MB_SKIN_BUFFER_SIZE;
		id<MTLBuffer> buffer;

		while ( size < start + bytes ) {
			size *= 2;
		}
		if ( size > MB_SKIN_BUFFER_MAX ) {
			return -1;
		}
		@autoreleasepool {	// as in mbStaticAlloc
			buffer = [mb_device newBufferWithLength:size options:MTLResourceStorageModeShared | MTLResourceHazardTrackingModeUntracked];
			if ( !buffer ) {
				return -1;
			}
			buffer.label = @"skinning data";
			if ( mb_skinBuffer ) {
				// draws already recorded keep the old buffer until their frames are done
				memcpy( buffer.contents, mb_skinBuffer.contents, mb_skinUsed );
				MB_Retire( mb_skinBuffer );
			}
			mb_skinBuffer = buffer;
		}
	}

	memcpy( (byte *)mb_skinBuffer.contents + start, data, (size_t)bytes );
	mb_skinUsed = start + (NSUInteger)bytes;
	return (int)( start / 4 );
}

void mbSkinReset( void )
{
	MB_Retire( mb_skinBuffer );
	mb_skinBuffer = nil;
	mb_skinUsed = 0;
}

qboolean mbSkinBegin( const mbSkinDraw_t *draw )
{
	if ( !mb_skinBuffer || !mb_skinVS || draw->numJobs < 1 || draw->numJobs > MB_SKIN_MAX_JOBS
		|| draw->numLights < -1 || draw->numLights > MB_SKIN_MAX_LIGHTS ) {
		return qfalse;
	}
	mb_skinDraw = draw;
	mb_dirty |= MB_DIRTY_PIPELINE;
	return qtrue;
}

void mbSkinEnd( void )
{
	mb_skinDraw = NULL;
	mb_dirty |= MB_DIRTY_PIPELINE;
}

// the scene's copy of a skinning input in the ring
static uint32_t MB_SkinCopy( const void *data, int bytes )
{
	uint32_t offset;
	int i;

	for ( i = 0; i < mb_numSkinCopies; i++ ) {
		if ( mb_skinCopies[i].data == data && mb_skinCopies[i].bytes == bytes ) {
			return mb_skinCopies[i].offset;
		}
	}
	memcpy( MB_RingAlloc( (NSUInteger)bytes, &offset ), data, (size_t)bytes );
	if ( mb_numSkinCopies < MB_SKIN_COPIES ) {
		mb_skinCopies[mb_numSkinCopies].data = data;
		mb_skinCopies[mb_numSkinCopies].bytes = bytes;
		mb_skinCopies[mb_numSkinCopies].offset = offset;
		mb_numSkinCopies++;
	}
	return offset;
}

/*
** MB_SkinUniforms
**
** The draw's MbSkinUniforms in the ring: the header, the jobs, the lights. The bones and morph weights are
** copied once per scene.
*/
static void MB_SkinUniforms( void )
{
	const mbSkinDraw_t *draw = mb_skinDraw;
	int numLights = draw->numLights > 0 ? draw->numLights : 0;
	NSUInteger lightBytes = (NSUInteger)numLights * 60;	// reallightinfo_t
	mbSkinJobUniforms_t *jobs;
	uint32_t *header;
	uint32_t offset;
	int i;

	for ( ;; ) {
		unsigned generation;

		if ( mb_skinCopySerial != mb_frameSerial || mb_skinCopyGeneration != mb_ringGeneration || mb_skinCopyScene != draw->scene ) {
			mb_numSkinCopies = 0;
			mb_skinCopySerial = mb_frameSerial;
			mb_skinCopyGeneration = mb_ringGeneration;
			mb_skinCopyScene = draw->scene;
		}
		generation = mb_ringGeneration;

		header = (uint32_t *)MB_RingAlloc( 16 + sizeof( *jobs ) * (NSUInteger)draw->numJobs + lightBytes, &offset );
		header[0] = (uint32_t)draw->numJobs;
		header[1] = (uint32_t)draw->numLights;
		memcpy( &header[2], draw->ambient, 4 );
		header[3] = 0;

		jobs = (mbSkinJobUniforms_t *)( header + 4 );
		for ( i = 0; i < draw->numJobs; i++ ) {
			const mbSkinJob_t *job = &draw->jobs[i];

			jobs[i].firstVertex = (uint32_t)job->firstVertex;
			jobs[i].numVertexes = (uint32_t)job->numVertexes;
			jobs[i].surface = (uint32_t)job->surface;
			jobs[i].boneMap = job->boneMap >= 0 ? (uint32_t)job->boneMap : 0xffffffffu;
			jobs[i].bones = MB_SkinCopy( job->bones, job->numBones * 64 );		// skelBoneCache_t
			jobs[i].morphs = job->morphs ? MB_SkinCopy( job->morphs, job->numMorphs * 4 ) : 0xffffffffu;
			jobs[i].scale = job->scale;
			jobs[i].pad = 0;
		}
		if ( lightBytes ) {
			memcpy( jobs + draw->numJobs, draw->lights, lightBytes );
		}

		if ( generation == mb_ringGeneration ) {
			break;
		}
		// the ring grew: everything copied before is in the old buffer
	}
	mb_vsu.skin = offset;
}

/*
=============================================================

IMMEDIATE MODE

=============================================================
*/

typedef struct {
	float	xyz[4];
	float	color[4];
	float	st[MB_MAX_UNITS][2];
} mbImmVertex_t;

static mbImmVertex_t	*mb_imm;
static int				mb_immCount, mb_immMax;
static int				mb_immMode;
static qboolean			mb_inBegin;

void mbBegin( int mode )
{
	mb_immMode = mode;
	mb_immCount = 0;
	mb_inBegin = qtrue;
}

static void MB_ImmVertex( float x, float y, float z )
{
	mbImmVertex_t *v;

	if ( !mb_inBegin ) {
		return;
	}
	if ( mb_immCount == mb_immMax ) {
		mb_immMax = mb_immMax ? mb_immMax * 2 : 4096;
		mb_imm = realloc( mb_imm, mb_immMax * sizeof( *mb_imm ) );
	}
	v = &mb_imm[mb_immCount++];
	v->xyz[0] = x;
	v->xyz[1] = y;
	v->xyz[2] = z;
	v->xyz[3] = 1.0f;
	memcpy( v->color, mb_vsu.color, sizeof( v->color ) );
	v->st[0][0] = mb_vsu.texCoord[0];
	v->st[0][1] = mb_vsu.texCoord[1];
	v->st[1][0] = mb_vsu.texCoord[2];
	v->st[1][1] = mb_vsu.texCoord[3];
}

void mbEnd( void )
{
	MTLPrimitiveType prim;
	int n = mb_immCount;
	int numIndexes = 0;
	uint32_t offset, *idx;
	byte *base;
	int i;

	if ( !mb_inBegin ) {
		return;
	}
	mb_inBegin = qfalse;

	switch ( mb_immMode ) {
	case MB_POINTS:
		return;		// unused, and Metal points need a point size output
	case MB_LINES:
		prim = MTLPrimitiveTypeLine;
		n &= ~1;
		break;
	case MB_LINE_STRIP:
		prim = MTLPrimitiveTypeLineStrip;
		break;
	case MB_LINE_LOOP:
		prim = MTLPrimitiveTypeLineStrip;
		numIndexes = n > 1 ? n + 1 : 0;
		break;
	case MB_TRIANGLES:
		prim = MTLPrimitiveTypeTriangle;
		n -= n % 3;
		break;
	case MB_TRIANGLE_STRIP:
		prim = MTLPrimitiveTypeTriangleStrip;
		break;
	case MB_QUADS:
		prim = MTLPrimitiveTypeTriangle;
		numIndexes = ( n / 4 ) * 6;
		break;
	default:	// MB_TRIANGLE_FAN, MB_POLYGON
		prim = MTLPrimitiveTypeTriangle;
		numIndexes = n > 2 ? ( n - 2 ) * 3 : 0;
		break;
	}
	if ( n < 2 || ( prim != MTLPrimitiveTypeLine && prim != MTLPrimitiveTypeLineStrip && n < 3 ) ) {
		return;
	}
	if ( numIndexes == 0 && ( mb_immMode == MB_QUADS || mb_immMode == MB_LINE_LOOP || mb_immMode == MB_POLYGON || mb_immMode == MB_TRIANGLE_FAN ) ) {
		return;
	}

	if ( !MB_PrepareDraw() ) {
		return;
	}

	base = MB_RingAlloc( (NSUInteger)n * sizeof( mbImmVertex_t ) + (NSUInteger)numIndexes * 4, &offset );
	memcpy( base, mb_imm, (size_t)n * sizeof( mbImmVertex_t ) );
	idx = (uint32_t *)( base + (size_t)n * sizeof( mbImmVertex_t ) );

	switch ( mb_immMode ) {
	case MB_LINE_LOOP:
		for ( i = 0; i < n; i++ ) {
			idx[i] = i;
		}
		idx[n] = 0;
		break;
	case MB_QUADS:
		for ( i = 0; i + 3 < n; i += 4, idx += 6 ) {
			idx[0] = i;
			idx[1] = i + 1;
			idx[2] = i + 2;
			idx[3] = i;
			idx[4] = i + 2;
			idx[5] = i + 3;
		}
		break;
	case MB_POLYGON:
	case MB_TRIANGLE_FAN:
		for ( i = 1; i + 1 < n; i++, idx += 3 ) {
			idx[0] = 0;
			idx[1] = i;
			idx[2] = i + 1;
		}
		break;
	default:
		break;
	}

	// streams: everything from the immediate vertices, colors as floats
	mb_vsu.offset[0] = offset + offsetof( mbImmVertex_t, xyz );
	mb_vsu.offset[1] = offset + offsetof( mbImmVertex_t, color );
	mb_vsu.offset[2] = offset + offsetof( mbImmVertex_t, st[0] );
	mb_vsu.offset[3] = offset + offsetof( mbImmVertex_t, st[1] );
	mb_vsu.stride[0] = mb_vsu.stride[1] = sizeof( mbImmVertex_t );
	mb_vsu.stride[2] = ( mb_texMask & 1 ) ? sizeof( mbImmVertex_t ) : 0;
	mb_vsu.stride[3] = ( mb_texMask & 2 ) ? sizeof( mbImmVertex_t ) : 0;
	mb_vsu.posSize = 4;
	mb_vsu.colorFloat = 1;

	MB_BindVertices( mb_ring );
	if ( numIndexes ) {
		[mb_enc drawIndexedPrimitives:prim indexCount:numIndexes indexType:MTLIndexTypeUInt32
			indexBuffer:mb_ring indexBufferOffset:offset + (NSUInteger)n * sizeof( mbImmVertex_t )];
	} else {
		[mb_enc drawPrimitives:prim vertexStart:0 vertexCount:n];
	}
}

/*
** mbArrayElement
**
** One vertex from the client arrays inside mbBegin/mbEnd (r_primitives 1); updates the current values like GL.
*/
void mbArrayElement( int i )
{
	const float *p;
	int u;

	if ( !mb_inBegin || !mb_vertexArray.pointer ) {
		return;
	}
	if ( mb_colorArray.pointer ) {
		mbColor4ubv( mb_colorArray.pointer + (size_t)i * mb_colorArray.stride );
	}
	for ( u = 0; u < MB_MAX_UNITS; u++ ) {
		const mbArray_t *a = &mb_units[u].texCoords;

		if ( a->pointer ) {
			p = (const float *)( a->pointer + (size_t)i * a->stride );
			mb_vsu.texCoord[u * 2 + 0] = p[0];
			mb_vsu.texCoord[u * 2 + 1] = p[1];
		}
	}
	p = (const float *)( mb_vertexArray.pointer + (size_t)i * mb_vertexArray.stride );
	MB_ImmVertex( p[0], p[1], p[2] );
}

void mbVertex2f( float x, float y )
{
	MB_ImmVertex( x, y, 0.0f );
}

void mbVertex3f( float x, float y, float z )
{
	MB_ImmVertex( x, y, z );
}

void mbVertex3fv( const float *v )
{
	MB_ImmVertex( v[0], v[1], v[2] );
}

void mbTexCoord2f( float s, float t )
{
	mb_vsu.texCoord[mb_activeUnit * 2 + 0] = s;
	mb_vsu.texCoord[mb_activeUnit * 2 + 1] = t;
}

void mbTexCoord2fv( const float *v )
{
	mbTexCoord2f( v[0], v[1] );
}

void mbMultiTexCoord2f( int unit, float s, float t )
{
	mb_vsu.texCoord[unit * 2 + 0] = s;
	mb_vsu.texCoord[unit * 2 + 1] = t;
}

void mbColor3f( float red, float green, float blue )
{
	mbColor4f( red, green, blue, 1.0f );
}

void mbColor4f( float red, float green, float blue, float alpha )
{
	mb_vsu.color[0] = red;
	mb_vsu.color[1] = green;
	mb_vsu.color[2] = blue;
	mb_vsu.color[3] = alpha;
}

void mbColor4ubv( const byte *v )
{
	mbColor4f( v[0] * ( 1.0f / 255.0f ), v[1] * ( 1.0f / 255.0f ), v[2] * ( 1.0f / 255.0f ), v[3] * ( 1.0f / 255.0f ) );
}

/*
=============================================================

READBACK

=============================================================
*/

/*
** MB_ReadbackStart
**
** Makes the scene target hold everything recorded so far and ends the pass, so a blit can read it. The frame
** continues in a new pass that loads color and depth/stencil.
*/
static qboolean MB_ReadbackStart( int format )
{
	if ( !mb_sceneColor ) {
		return qfalse;
	}
	if ( format == MB_STENCIL_INDEX ) {
		if ( mb_depthLeft ) {
			if ( !mb_sceneDepthOther || mb_sceneDepthOther.storageMode == MTLStorageModeMemoryless ) {
				return qfalse;
			}
		} else if ( mb_depthTiles ) {
			mb_depthMemory = qtrue;
			if ( !mb_framePassed && !mb_enc ) {
				if ( !MB_DepthTarget( qfalse ) ) {
					return qfalse;
				}
			} else {
				return qfalse;		// pass already ran with memoryless depth; private backing starts next frame
			}
		}
	}
	if ( mb_pendingClear || ( format == MB_STENCIL_INDEX ? !mb_stencilValid : !mb_sceneColorValid ) ) {
		MB_BeginPass();		// apply the clears (or define the contents) before reading
	}
	MB_EndPass( qtrue );
	MB_BeginCommandBuffer();
	return qtrue;
}

/*
** mbReadPixelsAsync
**
** GL1 reads back with glReadPixels, which waits for the GPU. Here the copy is a blit in this frame's command
** buffer, and the callback runs once the frame has completed (MB_ProcessReadbacks).
*/
qboolean mbReadPixelsAsync( int x, int y, int width, int height, int format, mbReadbackFunc_t done, void *arg )
{
	mbReadback_t *r;
	NSUInteger bpp = format == MB_STENCIL_INDEX ? 1 : 4;

	if ( ( format != MB_RGB && format != MB_RGBA && format != MB_STENCIL_INDEX ) || width <= 0 || height <= 0
		|| x < 0 || y < 0 || x + width > mb_width || y + height > mb_height ) {
		return qfalse;
	}
	if ( mb_numReadbacks == MB_MAX_READBACKS ) {
		ri.Printf( PRINT_WARNING, "Metal: too many readbacks in flight\n" );
		return qfalse;
	}
	if ( !MB_ReadbackStart( format ) ) {
		return qfalse;
	}

	@autoreleasepool {
		id<MTLBuffer> buffer = [mb_device newBufferWithLength:(NSUInteger)width * height * bpp
			options:MTLResourceStorageModeShared];
		id<MTLBlitCommandEncoder> blit;

		if ( !buffer ) {
			return qfalse;
		}
		buffer.label = @"readback";

		// GL rows are bottom-up, Metal rows top-down (flipped when the pixels are handed out)
		blit = [mb_cmd blitCommandEncoder];
		if ( !blit ) {
			return qfalse;
		}
		[blit copyFromTexture:format == MB_STENCIL_INDEX ? ( mb_depthLeft ? mb_sceneDepthOther : mb_sceneDepth ) : mb_sceneColor
			sourceSlice:0 sourceLevel:0
			sourceOrigin:MTLOriginMake( x, mb_height - y - height, 0 ) sourceSize:MTLSizeMake( width, height, 1 )
			toBuffer:buffer destinationOffset:0 destinationBytesPerRow:width * bpp destinationBytesPerImage:width * height * bpp
			options:format == MB_STENCIL_INDEX ? MTLBlitOptionStencilFromDepthStencil : MTLBlitOptionNone];
		[blit endEncoding];

		r = &mb_readbacks[mb_numReadbacks++];
		r->buffer = (__bridge_retained void *)buffer;
	}
	r->command = (__bridge_retained void *)mb_cmd;
	r->width = width;
	r->height = height;
	r->format = format;
	r->done = done;
	r->arg = arg;
	return qtrue;
}

/*
** MB_DeliverReadback
**
** The pixels as GL returns them (rows bottom row first, tightly packed), then the callback.
*/
static void MB_DeliverReadback( mbReadback_t *r )
{
	id<MTLBuffer> buffer = (__bridge_transfer id<MTLBuffer>)r->buffer;
	int srcBpp = r->format == MB_STENCIL_INDEX ? 1 : 4;
	int dstBpp = r->format == MB_RGB ? 3 : srcBpp;
	size_t size = (size_t)r->width * r->height * dstBpp;
	const byte *src;
	byte *dst;
	int row, col;

	id<MTLCommandBuffer> cmd = (__bridge_transfer id<MTLCommandBuffer>)r->command;
	[cmd waitUntilCompleted];	// already status >= Completed; ensures MetalTools postCompletionHandlers released r->buffer
	if ( cmd.status != MTLCommandBufferStatusCompleted ) {
		r->done( NULL, 0, 0, r->arg );
		return;
	}
	if ( size > mb_readbackPixelsSize ) {
		free( mb_readbackPixels );
		mb_readbackPixels = malloc( size );
		mb_readbackPixelsSize = mb_readbackPixels ? size : 0;
		if ( !mb_readbackPixels ) {
			r->done( NULL, 0, 0, r->arg );
			return;
		}
	}

	dst = mb_readbackPixels;
	for ( row = 0; row < r->height; row++ ) {
		src = (const byte *)buffer.contents + (size_t)( r->height - 1 - row ) * r->width * srcBpp;
		if ( dstBpp == srcBpp ) {
			memcpy( dst, src, (size_t)r->width * srcBpp );
			dst += (size_t)r->width * srcBpp;
			continue;
		}
		for ( col = 0; col < r->width; col++, src += 4, dst += 3 ) {
			dst[0] = src[0];
			dst[1] = src[1];
			dst[2] = src[2];
		}
	}

	r->done( mb_readbackPixels, r->width, r->height, r->arg );
}

/*
** MB_ProcessReadbacks
**
** Hands the readbacks of completed frames to their callbacks, oldest first.
*/
static void MB_ProcessReadbacks( qboolean drain )
{
	mbReadback_t ready[MB_MAX_READBACKS];
	int i, numReady;

	// A higher event value can skip a failed command. Check each readback's
	// exact command buffer; MB_DeliverReadback runs waitUntilCompleted once terminal.
	for ( numReady = 0; numReady < mb_numReadbacks; numReady++ ) {
		id<MTLCommandBuffer> cmd = MB_OBJ( mb_readbacks[numReady].command );
		if ( drain ) {
			MB_WaitSubmission( cmd );
		} else if ( cmd.status < MTLCommandBufferStatusCompleted ) {
			break;
		}
		ready[numReady] = mb_readbacks[numReady];
	}
	if ( !numReady ) {
		return;
	}
	mb_numReadbacks -= numReady;
	memmove( mb_readbacks, mb_readbacks + numReady, mb_numReadbacks * sizeof( mb_readbacks[0] ) );

	// after the list is updated: a callback may start a readback of its own
	for ( i = 0; i < numReady; i++ ) {
		MB_DeliverReadback( &ready[i] );
	}
}

/*
** mbFlushReadbacks
**
** Submits what this frame recorded so far, waits for it and for the frames in flight, and runs the callbacks
** of every pending readback (vid_restart, map changes and quit).
*/
void mbFlushReadbacks( void )
{
	if ( !mb_numReadbacks ) {
		return;
	}
	if ( mb_pendingClear ) {
		MB_BeginPass();
	}
	MB_EndPass( qtrue );
	MB_DrainCommands();
}

/*
=============================================================

THE TEMPORAL PATH

=============================================================
*/

#define MB_TAA_GROUP				16		// the anti-aliasing's tiles: 16x16 pixels (tr_mtl_temporal.metal)
#define MB_TAA_TILE					( MB_TAA_GROUP + 2 )	// with the ring around them
#define MB_TAA_COLORS				( ( MB_TAA_TILE * MB_TAA_TILE * 6 + 15 ) & ~15 )	// its threadgroup memory: packed_half3s
#define MB_TAA_DEPTHS				( ( MB_TAA_TILE * MB_TAA_TILE * 4 + 15 ) & ~15 )	// and floats
#define MB_MOTION_GROUP				16		// the motion blur's tiles pass's: 16x16 threads a tile
#define MB_MOTION_NEIGHBOR_GROUP	8		// its neighbour pass's: 8x8 tiles
#define MB_DOF_GROUP				8		// the depth of field's: 8x8 threads (tr_mtl_temporal.metal)

// a render-target texture, drawn into and read (the GPU compresses it, unlike compute-written targets)
static id<MTLTexture> MB_TemporalTarget( MTLPixelFormat format, int width, int height, NSString *label )
{
	MTLTextureDescriptor *desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:format
		width:width height:height mipmapped:NO];
	id<MTLTexture> t;

	desc.usage = MTLTextureUsageShaderRead | MTLTextureUsageRenderTarget;
	desc.storageMode = MTLStorageModePrivate;
	t = [mb_device newTextureWithDescriptor:desc];
	t.label = label;
	return t;
}

/*
** MB_TemporalPipelines
**
** The motion vectors' scene's shaders and pipelines (the anti-aliasing's and the motion blur's: the temporal stage
** shaders and the composite), made at their first use (none while neither was ever on).
*/
static qboolean MB_TemporalPipelines( void )
{
	MTLRenderPipelineDescriptor *desc;
	NSError *error = nil;

	if ( !mb_stageTemporalVS ) {
		mb_stageTemporalVS = [mb_library newFunctionWithName:@"mb_stage_temporal_vs"];
	}
	if ( !mb_skinTemporalVS && mb_skinVS ) {
		mb_skinTemporalVS = [mb_library newFunctionWithName:@"mb_skin_temporal_vs"];
	}
	if ( !mb_stageTemporalVS || ( mb_skinVS && !mb_skinTemporalVS ) ) {
		ri.Printf( PRINT_WARNING, "Metal: the embedded metallib lacks the temporal stage shaders\n" );
		return qfalse;
	}

	if ( !mb_compositePipeline ) {
		// the first draw of a scene pass after the temporal one (MB_TemporalResolve)
		desc = [MTLRenderPipelineDescriptor new];
		desc.label = @"temporal composite";
		desc.vertexFunction = [mb_library newFunctionWithName:@"mb_temporal_vs"];
		desc.fragmentFunction = [mb_library newFunctionWithName:@"mb_composite_fs"];
		desc.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm;
		desc.depthAttachmentPixelFormat = MTLPixelFormatDepth32Float_Stencil8;
		desc.stencilAttachmentPixelFormat = MTLPixelFormatDepth32Float_Stencil8;
		mb_compositePipeline = MB_NewRenderPipeline( desc, &error );
	}
	if ( !mb_compositePipeline ) {
		ri.Printf( PRINT_WARNING, "Metal: the temporal path's pipelines failed: %s\n", error.localizedDescription.UTF8String );
		return qfalse;
	}
	return qtrue;
}

// the anti-aliasing's pipeline (tr_mtl_temporal.metal mb_taa_ts), made at its first use
static qboolean MB_TaaPipeline( void )
{
	NSError *error = nil;

	if ( !mb_taaPipeline ) {
		id<MTLFunction> taa = [mb_library newFunctionWithName:@"mb_taa_ts"];

		if ( taa ) {
			MTLTileRenderPipelineDescriptor *desc = [MTLTileRenderPipelineDescriptor new];

			desc.label = @"taa";
			desc.tileFunction = taa;
			desc.colorAttachments[0].pixelFormat = MTLPixelFormatRGB10A2Unorm;
			desc.threadgroupSizeMatchesTileSize = YES;
			mb_taaPipeline = [mb_device newRenderPipelineStateWithTileDescriptor:desc options:MTLPipelineOptionNone
				reflection:nil error:&error];
		}
		if ( mb_taaPipeline && mb_taaPipeline.maxTotalThreadsPerThreadgroup < MB_TAA_GROUP * MB_TAA_GROUP ) {
			mb_taaPipeline = nil;
		}
		if ( !mb_taaPipeline ) {
			ri.Printf( PRINT_WARNING, "Metal: the anti-aliasing's pipeline failed: %s\n",
				error ? error.localizedDescription.UTF8String : "not in the metallib, or its threadgroups too large" );
			return qfalse;
		}
	}
	return qtrue;
}

// Opt-in 1-tap bilinear history TAA tile pipeline (r_taaFastHistory 1), compiled lazily on first use.
static id<MTLRenderPipelineState> MB_TaaFastPipeline( void )
{
	static qboolean tried;

	if ( !mb_taaFastPipeline && !tried && mb_library ) {
		NSError *error = nil;
		id<MTLFunction> taa = [mb_library newFunctionWithName:@"mb_taa_fast_ts"];

		tried = qtrue;
		if ( taa ) {
			MTLTileRenderPipelineDescriptor *desc = [MTLTileRenderPipelineDescriptor new];

			desc.label = @"taa (fast history)";
			desc.tileFunction = taa;
			desc.colorAttachments[0].pixelFormat = MTLPixelFormatRGB10A2Unorm;
			desc.threadgroupSizeMatchesTileSize = YES;
			mb_taaFastPipeline = [mb_device newRenderPipelineStateWithTileDescriptor:desc options:MTLPipelineOptionNone
				reflection:nil error:&error];
		}
		if ( mb_taaFastPipeline && mb_taaFastPipeline.maxTotalThreadsPerThreadgroup < MB_TAA_GROUP * MB_TAA_GROUP ) {
			mb_taaFastPipeline = nil;
		}
		if ( !mb_taaFastPipeline ) {
			ri.Printf( PRINT_WARNING, "Metal: fast-history TAA pipeline failed: %s\n",
				error ? error.localizedDescription.UTF8String : "not in the metallib" );
		}
	}
	return mb_taaFastPipeline ? mb_taaFastPipeline : mb_taaPipeline;
}

/*
** MB_TaaPass
**
** The anti-aliasing (tr_mtl_temporal.metal mb_taa_ts) from the scene target and the last history into this scene's: a
** pass without a draw, a threadgroup a tile.
*/
static void MB_TaaPass( id<MTLTexture> scene, id<MTLTexture> last, id<MTLTexture> history, const mbTaaUniforms_t *u )
{
	MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
	id<MTLRenderCommandEncoder> enc;

	pass.colorAttachments[0].texture = history;
	pass.colorAttachments[0].loadAction = MTLLoadActionDontCare;	// (outside the main view it holds nothing)
	pass.colorAttachments[0].storeAction = MTLStoreActionStore;
	pass.tileWidth = pass.tileHeight = MB_TAA_GROUP;
	pass.threadgroupMemoryLength = MB_TAA_COLORS + MB_TAA_DEPTHS;
	enc = [mb_cmd renderCommandEncoderWithDescriptor:pass];
	enc.label = @"taa";
	[enc setRenderPipelineState:( r_taaFastHistory && r_taaFastHistory->integer ) ? MB_TaaFastPipeline() : mb_taaPipeline];
	[enc setTileTexture:scene atIndex:0];
	[enc setTileTexture:mb_velocity atIndex:1];
	[enc setTileTexture:mb_sceneDepth atIndex:2];
	[enc setTileTexture:last atIndex:3];
	[enc setTileBytes:u length:sizeof( *u ) atIndex:0];
	[enc setThreadgroupMemoryLength:MB_TAA_COLORS offset:0 atIndex:0];
	[enc setThreadgroupMemoryLength:MB_TAA_DEPTHS offset:MB_TAA_COLORS atIndex:1];
	[enc dispatchThreadsPerTile:MTLSizeMake( MB_TAA_GROUP, MB_TAA_GROUP, 1 )];
	[enc endEncoding];
	mb_statPasses++;
}

// the motion vectors' scene's target
static void MB_TemporalFreeTargets( void )
{
	MB_Retire( mb_velocity );
	mb_velocity = nil;
}

// The scene target's other copy: a frame without the effects is drawn into it, or the composite of the motion vectors'
// effects. The others leave it alone, so with only them on it goes.
static qboolean MB_SceneOther( qboolean needed )
{
	if ( !needed ) {
		MB_Retire( mb_sceneColorOther );
		mb_sceneColorOther = nil;
	} else if ( !mb_sceneColorOther ) {
		mb_sceneColorOther = MB_TemporalTarget( MTLPixelFormatRGBA8Unorm, mb_width, mb_height, @"scene color (other)" );
	}
	return mb_sceneColorOther != nil;
}

static void MB_TaaFreeTargets( void )
{
	MB_Retire( mb_taaHistory[0] );
	MB_Retire( mb_taaHistory[1] );
	mb_taaHistory[0] = mb_taaHistory[1] = nil;
}

/*
** MB_AoPipelines
**
** The ambient occlusion's pipelines (tr_mtl_ao.metal), made at its first use: the main pass's for each r_aoQuality
** (its slices and steps a side as function constants: the loops unroll, a slice's reads go out together).
*/
static const int mb_aoQuality[4][2] = { { 1, 2 }, { 2, 2 }, { 3, 3 }, { 9, 3 } };	// XeGTAO's low to ultra

static qboolean MB_AoPipelines( void )
{
	static NSString *const kernels[3] = { @"mb_ao_prefilter_cs", @"mb_ao_temporal_cs", @"mb_ao_denoise_cs" };
	__strong id<MTLComputePipelineState> *pipelines[3] = { &mb_aoPrefilterPipeline, &mb_aoTemporalPipeline, &mb_aoDenoisePipeline };
	NSError *error = nil;
	int i;

	for ( i = 0; i < 3; i++ ) {
		if ( !*pipelines[i] ) {
			id<MTLFunction> f = [mb_library newFunctionWithName:kernels[i]];

			*pipelines[i] = f ? [mb_device newComputePipelineStateWithFunction:f error:&error] : nil;
			if ( !*pipelines[i] ) {
				ri.Printf( PRINT_WARNING, "Metal: the ambient occlusion's %s failed: %s\n", kernels[i].UTF8String,
					error ? error.localizedDescription.UTF8String : "not in the metallib" );
				return qfalse;
			}
		}
	}
	for ( i = 0; i < 4; i++ ) {
		if ( !mb_aoMainPipelines[i] ) {
			MTLFunctionConstantValues *values = [MTLFunctionConstantValues new];
			id<MTLFunction> f;

			[values setConstantValue:&mb_aoQuality[i][0] type:MTLDataTypeInt atIndex:0];
			[values setConstantValue:&mb_aoQuality[i][1] type:MTLDataTypeInt atIndex:1];
			f = [mb_library newFunctionWithName:@"mb_ao_main_cs" constantValues:values error:&error];
			mb_aoMainPipelines[i] = f ? [mb_device newComputePipelineStateWithFunction:f error:&error] : nil;
			if ( !mb_aoMainPipelines[i] ) {
				ri.Printf( PRINT_WARNING, "Metal: the ambient occlusion's main pass failed: %s\n",
					error ? error.localizedDescription.UTF8String : "not in the metallib" );
				return qfalse;
			}
		}
	}
	// its pipelines need their threadgroups whole (8x8 prefilter with SIMD width >= 16, 16x16 temporal and denoise)
	if ( mb_aoTemporalPipeline.maxTotalThreadsPerThreadgroup < 256 || mb_aoDenoisePipeline.maxTotalThreadsPerThreadgroup < 256
		|| mb_aoPrefilterPipeline.maxTotalThreadsPerThreadgroup < 64 || mb_aoPrefilterPipeline.threadExecutionWidth < 16 ) {
		ri.Printf( PRINT_WARNING, "Metal: the ambient occlusion's threadgroups are too large for this GPU\n" );
		return qfalse;
	}
	for ( i = 0; i < 2; i++ ) {
		if ( !mb_aoApplyPipelines[i] ) {
			// in the scene pass after the occlusion, its first draw: dst * a + rgb into the color only
			MTLRenderPipelineDescriptor *desc = [MTLRenderPipelineDescriptor new];
			MTLRenderPipelineColorAttachmentDescriptor *color = desc.colorAttachments[0];

			desc.label = i ? @"ao apply (temporal)" : @"ao apply";
			desc.vertexFunction = [mb_library newFunctionWithName:@"mb_temporal_vs"];
			desc.fragmentFunction = [mb_library newFunctionWithName:@"mb_ao_apply_fs"];
			color.pixelFormat = MTLPixelFormatRGBA8Unorm;
			color.writeMask = MTLColorWriteMaskRed | MTLColorWriteMaskGreen | MTLColorWriteMaskBlue;
			color.blendingEnabled = YES;
			color.sourceRGBBlendFactor = color.sourceAlphaBlendFactor = MTLBlendFactorOne;
			color.destinationRGBBlendFactor = color.destinationAlphaBlendFactor = MTLBlendFactorSourceAlpha;
			color.rgbBlendOperation = color.alphaBlendOperation = MTLBlendOperationAdd;
			if ( i ) {
				desc.colorAttachments[1].pixelFormat = MTLPixelFormatRG16Float;
				desc.colorAttachments[1].writeMask = MTLColorWriteMaskNone;
			}
			desc.depthAttachmentPixelFormat = MTLPixelFormatDepth32Float_Stencil8;
			desc.stencilAttachmentPixelFormat = MTLPixelFormatDepth32Float_Stencil8;
			mb_aoApplyPipelines[i] = desc.fragmentFunction ? MB_NewRenderPipeline( desc, &error ) : nil;
			if ( !mb_aoApplyPipelines[i] ) {
				ri.Printf( PRINT_WARNING, "Metal: the ambient occlusion's apply pass failed: %s\n",
					error ? error.localizedDescription.UTF8String : "not in the metallib" );
				return qfalse;
			}
		}
	}
	return qtrue;
}

static void MB_AoFreeTargets( void )
{
	int i;

	MB_Retire( mb_aoDist );
	MB_Retire( mb_aoLevels );
	for ( i = 0; i < MB_AO_LEVELS - 1; i++ ) {
		MB_Retire( mb_aoLevelViews[i] );
		mb_aoLevelViews[i] = nil;
	}
	MB_Retire( mb_aoGrid[0] );
	MB_Retire( mb_aoGrid[1] );
	MB_Retire( mb_aoRaw );
	MB_Retire( mb_aoHistory[0] );
	MB_Retire( mb_aoHistory[1] );
	MB_Retire( mb_aoBlur );
	MB_Retire( mb_aoResult );
	mb_aoDist = mb_aoLevels = mb_aoRaw = mb_aoBlur = mb_aoResult = nil;
	mb_aoGrid[0] = mb_aoGrid[1] = mb_aoHistory[0] = mb_aoHistory[1] = nil;
}

// a target of the occlusion's, written by its compute passes and read
static id<MTLTexture> MB_AoTarget( MTLPixelFormat format, int width, int height, int levels, NSString *label )
{
	MTLTextureDescriptor *desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:format
		width:width > 1 ? width : 1 height:height > 1 ? height : 1 mipmapped:NO];
	id<MTLTexture> t;

	desc.mipmapLevelCount = levels;
	desc.usage = MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite;
	desc.storageMode = MTLStorageModePrivate;
	t = [mb_device newTextureWithDescriptor:desc];
	t.label = label;
	return t;
}

/*
** MB_AoTargets
**
** At 1920x1080: the view distances 4.1 + 1.4 MB, the grids 2 x 2.1, one frame's visibility 0.5, the histories 2 x
** 2.1, the blurs 2.1 + 1.0: ~17 MB.
*/
static qboolean MB_AoTargets( void )
{
	int gw = ( mb_width + 1 ) >> 1, gh = ( mb_height + 1 ) >> 1;
	int lw = mb_width >> 1 > 1 ? mb_width >> 1 : 1, lh = mb_height >> 1 > 1 ? mb_height >> 1 : 1;
	int i;

	mb_aoDist = MB_AoTarget( MTLPixelFormatR16Float, mb_width, mb_height, 1, @"ao distances" );
	mb_aoLevels = MB_AoTarget( MTLPixelFormatR16Float, lw, lh, MB_AO_LEVELS - 1, @"ao distance levels" );
	mb_aoGrid[0] = MB_AoTarget( MTLPixelFormatR32Float, gw, gh, 1, @"ao grid 0" );
	mb_aoGrid[1] = MB_AoTarget( MTLPixelFormatR32Float, gw, gh, 1, @"ao grid 1" );
	mb_aoRaw = MB_AoTarget( MTLPixelFormatR8Unorm, gw, gh, 1, @"ao raw" );
	mb_aoHistory[0] = MB_AoTarget( MTLPixelFormatRG16Float, gw, gh, 1, @"ao history 0" );
	mb_aoHistory[1] = MB_AoTarget( MTLPixelFormatRG16Float, gw, gh, 1, @"ao history 1" );
	mb_aoBlur = MB_AoTarget( MTLPixelFormatRG16Float, gw, gh, 1, @"ao blur" );
	mb_aoResult = MB_AoTarget( MTLPixelFormatR16Float, gw, gh, 1, @"ao result" );
	if ( !mb_aoDist || !mb_aoLevels || !mb_aoGrid[0] || !mb_aoGrid[1] || !mb_aoRaw || !mb_aoHistory[0] || !mb_aoHistory[1]
		|| !mb_aoBlur || !mb_aoResult ) {
		MB_AoFreeTargets();
		return qfalse;
	}
	for ( i = 0; i < MB_AO_LEVELS - 1; i++ ) {
		mb_aoLevelViews[i] = [mb_aoLevels newTextureViewWithPixelFormat:MTLPixelFormatR16Float textureType:MTLTextureType2D
			levels:NSMakeRange( i, 1 ) slices:NSMakeRange( 0, 1 )];
		if ( !mb_aoLevelViews[i] ) {
			MB_AoFreeTargets();
			return qfalse;
		}
	}
	mb_aoSerial = 0;
	return qtrue;
}

/*
** MB_MotionPipelines
**
** The motion blur's pipelines (tr_mtl_temporal.metal), made at its first use: its two compute passes and the composite
** that gathers along the blur, for each r_motionBlurQuality (its pairs a function constant: the loop unrolls) and for
** r_motionBlurCamera 1 and under 1.
*/
static qboolean MB_MotionPipelines( void )
{
	NSError *error = nil;
	int camera, i;

	if ( !mb_motionNeighborPipeline ) {
		id<MTLFunction> f = [mb_library newFunctionWithName:@"mb_motion_neighbor_cs"];

		mb_motionNeighborPipeline = f ? [mb_device newComputePipelineStateWithFunction:f error:&error] : nil;
	}
	for ( camera = 0; camera < 2; camera++ ) {
		MTLFunctionConstantValues *values = [MTLFunctionConstantValues new];
		const bool under = camera != 0;

		[values setConstantValue:&under type:MTLDataTypeBool atIndex:1];
		for ( i = 0; i < MB_MOTION_QUALITIES; i++ ) {
			[values setConstantValue:&mb_motionPairs[i] type:MTLDataTypeInt atIndex:0];
			if ( !mb_motionTilesPipelines[camera] ) {
				id<MTLFunction> f = [mb_library newFunctionWithName:@"mb_motion_tiles_cs" constantValues:values error:&error];

				mb_motionTilesPipelines[camera] = f ? [mb_device newComputePipelineStateWithFunction:f error:&error] : nil;
			}
			if ( !mb_compositeMotionPipelines[camera][i] ) {
				// the composite (MB_TemporalResolve) blurred along the motion
				MTLRenderPipelineDescriptor *desc = [MTLRenderPipelineDescriptor new];

				desc.label = @"temporal composite (motion blur)";
				desc.vertexFunction = [mb_library newFunctionWithName:@"mb_temporal_vs"];
				desc.fragmentFunction = [mb_library newFunctionWithName:@"mb_composite_motion_fs" constantValues:values error:&error];
				desc.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm;
				desc.depthAttachmentPixelFormat = MTLPixelFormatDepth32Float_Stencil8;
				desc.stencilAttachmentPixelFormat = MTLPixelFormatDepth32Float_Stencil8;
				mb_compositeMotionPipelines[camera][i] = desc.fragmentFunction ? MB_NewRenderPipeline( desc, &error ) : nil;
			}
			if ( !mb_motionNeighborPipeline || !mb_motionTilesPipelines[camera] || !mb_compositeMotionPipelines[camera][i] ) {
				ri.Printf( PRINT_WARNING, "Metal: the motion blur's pipelines failed: %s\n",
					error ? error.localizedDescription.UTF8String : "not in the metallib" );
				return qfalse;
			}
		}
		// its threadgroups must be whole (16x16, the neighbour pass 8x8)
		if ( mb_motionTilesPipelines[camera].maxTotalThreadsPerThreadgroup < MB_MOTION_GROUP * MB_MOTION_GROUP
			|| mb_motionNeighborPipeline.maxTotalThreadsPerThreadgroup < MB_MOTION_NEIGHBOR_GROUP * MB_MOTION_NEIGHBOR_GROUP ) {
			ri.Printf( PRINT_WARNING, "Metal: the motion blur's threadgroups are too large for this GPU\n" );
			return qfalse;
		}
	}
	return qtrue;
}

// Opt-in adaptive motion blur composite pipeline (r_motionBlurAdaptive 1), compiled lazily on first use.
static id<MTLRenderPipelineState> MB_MotionAdaptivePipeline( int camera, int quality )
{
	static qboolean tried[2][MB_MOTION_QUALITIES];

	if ( !mb_compositeMotionAdaptivePipelines[camera][quality] && !tried[camera][quality] && mb_library && mb_sceneColor ) {
		MTLFunctionConstantValues *values = [MTLFunctionConstantValues new];
		MTLRenderPipelineDescriptor *desc = [MTLRenderPipelineDescriptor new];
		const bool under = camera != 0;
		const bool adaptive = true;
		NSError *error = nil;

		tried[camera][quality] = qtrue;
		[values setConstantValue:&mb_motionPairs[quality] type:MTLDataTypeInt atIndex:0];
		[values setConstantValue:&under type:MTLDataTypeBool atIndex:1];
		[values setConstantValue:&adaptive type:MTLDataTypeBool atIndex:3];
		desc.label = @"temporal composite (motion blur adaptive)";
		desc.vertexFunction = [mb_library newFunctionWithName:@"mb_temporal_vs"];
		desc.fragmentFunction = [mb_library newFunctionWithName:@"mb_composite_motion_fs" constantValues:values error:&error];
		desc.colorAttachments[0].pixelFormat = mb_sceneColor.pixelFormat;
		desc.depthAttachmentPixelFormat = MTLPixelFormatDepth32Float_Stencil8;
		desc.stencilAttachmentPixelFormat = MTLPixelFormatDepth32Float_Stencil8;
		mb_compositeMotionAdaptivePipelines[camera][quality] = desc.fragmentFunction ? MB_NewRenderPipeline( desc, &error ) : nil;
		if ( !mb_compositeMotionAdaptivePipelines[camera][quality] ) {
			ri.Printf( PRINT_WARNING, "Metal: adaptive motion blur pipeline failed: %s\n",
				error ? error.localizedDescription.UTF8String : "not in the metallib" );
		}
	}
	return mb_compositeMotionAdaptivePipelines[camera][quality]
		? mb_compositeMotionAdaptivePipelines[camera][quality]
		: mb_compositeMotionPipelines[camera][quality];
}

static void MB_MotionFreeTargets( void )
{
	MB_Retire( mb_motionPixel );
	MB_Retire( mb_motionSample );
	MB_Retire( mb_motionTiles );
	MB_Retire( mb_motionNeighbor );
	mb_motionPixel = mb_motionSample = mb_motionTiles = mb_motionNeighbor = nil;
	mb_motionPixelFailed = qfalse;
}

/*
** MB_MotionTargets
**
** A tile's side is the longest half blur, a share of the height, so that the blur looks the same at any resolution (27
** pixels at 1080, 36 at 1440, 54 at 2160; the Vulkan renderer's). At 1920x1080: what the samples read 8.3 MB, the
** tiles 2 x 11 KB, and with r_motionBlurCamera under 1 each pixel's blur (MB_TemporalResolve), 8.3.
*/
static qboolean MB_MotionTargets( void )
{
	cvar_t *cam = ri.Cvar_Get ? ri.Cvar_Get( "r_motionBlurCamera", "1", 0 ) : NULL;

	mb_motionTile = ( mb_height + 20 ) / 40 > 16 ? ( mb_height + 20 ) / 40 : 16;
	mb_motionTilesX = ( mb_width + mb_motionTile - 1 ) / mb_motionTile;
	mb_motionTilesY = ( mb_height + mb_motionTile - 1 ) / mb_motionTile;
	mb_motionSample = MB_AoTarget( MTLPixelFormatRG16Float, mb_width, mb_height, 1, @"motion blur samples" );
	mb_motionTiles = MB_AoTarget( MTLPixelFormatRG16Float, mb_motionTilesX, mb_motionTilesY, 1, @"motion blur tiles" );
	mb_motionNeighbor = MB_AoTarget( MTLPixelFormatRG16Float, mb_motionTilesX, mb_motionTilesY, 1, @"motion blur neighbours" );
	if ( !mb_motionSample || !mb_motionTiles || !mb_motionNeighbor ) {
		MB_MotionFreeTargets();
		return qfalse;
	}
	mb_motionPixelFailed = qfalse;
	if ( cam && cam->value < 1.0f ) {
		mb_motionPixel = MB_AoTarget( MTLPixelFormatRG16Float, mb_width, mb_height, 1, @"motion blur pixels" );
		if ( !mb_motionPixel ) {
			mb_motionPixelFailed = qtrue;
			ri.Printf( PRINT_WARNING, "Metal: no memory for motion blur camera-share target\n" );
		}
	}
	return qtrue;
}

/*
** MB_DofPipelines
**
** The depth of field's pipelines (tr_mtl_temporal.metal), made at its first use: its three compute passes, the gathers'
** draw and the draws of its result (into its own target for the motion blur, over the scene without).
*/
static qboolean MB_DofPipelines( void )
{
	static NSString *const kernels[3] = { @"mb_dof_focus_cs", @"mb_dof_setup_cs", @"mb_dof_neighbor_cs" };
	static NSString *const draws[MB_DOF_QUALITIES + 3] = { @"mb_dof_gather_fs", @"mb_dof_gather_fs", @"mb_dof_gather_fs",
		@"mb_dof_result_fs", @"mb_dof_apply_fs", @"mb_dof_apply_scene_fs" };
	__strong id<MTLComputePipelineState> *pipelines[3] = { &mb_dofFocusPipeline, &mb_dofSetupPipeline, &mb_dofNeighborPipeline };
	__strong id<MTLRenderPipelineState> *drawPipelines[MB_DOF_QUALITIES + 3] = { &mb_dofGatherPipelines[0],
		&mb_dofGatherPipelines[1], &mb_dofGatherPipelines[2], &mb_dofResultPipeline, &mb_dofApplyPipelines[0],
		&mb_dofApplyPipelines[1] };
	NSError *error = nil;
	int i;

	for ( i = 0; i < 3; i++ ) {
		if ( !*pipelines[i] ) {
			id<MTLFunction> f = [mb_library newFunctionWithName:kernels[i]];

			*pipelines[i] = f ? [mb_device newComputePipelineStateWithFunction:f error:&error] : nil;
			if ( !*pipelines[i] ) {
				ri.Printf( PRINT_WARNING, "Metal: the depth of field's %s failed: %s\n", kernels[i].UTF8String,
					error ? error.localizedDescription.UTF8String : "not in the metallib" );
				return qfalse;
			}
		}
		// its threadgroups must be whole (8x8)
		if ( ( *pipelines[i] ).maxTotalThreadsPerThreadgroup < MB_DOF_GROUP * MB_DOF_GROUP ) {
			ri.Printf( PRINT_WARNING, "Metal: the depth of field's threadgroups are too large for this GPU\n" );
			return qfalse;
		}
	}
	for ( i = 0; i < MB_DOF_QUALITIES + 3; i++ ) {
		if ( !*drawPipelines[i] ) {
			MTLRenderPipelineDescriptor *desc = [MTLRenderPipelineDescriptor new];

			desc.label = draws[i];
			desc.vertexFunction = [mb_library newFunctionWithName:@"mb_temporal_vs"];
			if ( i < MB_DOF_QUALITIES ) {
				// (its samples a function constant, as the ambient occlusion's: the loops unroll)
				MTLFunctionConstantValues *values = [MTLFunctionConstantValues new];

				[values setConstantValue:&mb_dofSamples[i] type:MTLDataTypeInt atIndex:2];
				desc.fragmentFunction = [mb_library newFunctionWithName:draws[i] constantValues:values error:&error];
				desc.colorAttachments[0].pixelFormat = desc.colorAttachments[1].pixelFormat = MTLPixelFormatRGBA16Float;
			} else if ( i == MB_DOF_QUALITIES ) {
				desc.fragmentFunction = [mb_library newFunctionWithName:draws[i]];
				desc.colorAttachments[0].pixelFormat = MTLPixelFormatRGB10A2Unorm;
			} else {
				desc.fragmentFunction = [mb_library newFunctionWithName:draws[i]];
				// in the scene's pass, where it changed the scene, into the color only (MB_DofApply)
				desc.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm;
				desc.colorAttachments[0].writeMask = MTLColorWriteMaskRed | MTLColorWriteMaskGreen | MTLColorWriteMaskBlue;
				desc.depthAttachmentPixelFormat = MTLPixelFormatDepth32Float_Stencil8;
				desc.stencilAttachmentPixelFormat = MTLPixelFormatDepth32Float_Stencil8;
			}
			*drawPipelines[i] = desc.fragmentFunction ? MB_NewRenderPipeline( desc, &error ) : nil;
			if ( !*drawPipelines[i] ) {
				ri.Printf( PRINT_WARNING, "Metal: the depth of field's %s failed: %s\n", draws[i].UTF8String,
					error ? error.localizedDescription.UTF8String : "not in the metallib" );
				return qfalse;
			}
		}
	}
	return qtrue;
}

// Opt-in adaptive FP16 DoF gather pipeline (r_dofAdaptive 1), compiled lazily on first use.
static id<MTLRenderPipelineState> MB_DofAdaptivePipeline( int quality )
{
	static qboolean tried[MB_DOF_QUALITIES];

	if ( !mb_dofGatherAdaptivePipelines[quality] && !tried[quality] && mb_library ) {
		MTLFunctionConstantValues *values = [MTLFunctionConstantValues new];
		MTLRenderPipelineDescriptor *desc = [MTLRenderPipelineDescriptor new];
		NSError *error = nil;

		tried[quality] = qtrue;
		[values setConstantValue:&mb_dofSamples[quality] type:MTLDataTypeInt atIndex:2];
		desc.label = @"mb_dof_gather_adaptive_fs";
		desc.vertexFunction = [mb_library newFunctionWithName:@"mb_temporal_vs"];
		desc.fragmentFunction = [mb_library newFunctionWithName:@"mb_dof_gather_adaptive_fs" constantValues:values error:&error];
		desc.colorAttachments[0].pixelFormat = desc.colorAttachments[1].pixelFormat = MTLPixelFormatRGBA16Float;
		mb_dofGatherAdaptivePipelines[quality] = desc.fragmentFunction ? MB_NewRenderPipeline( desc, &error ) : nil;
		if ( !mb_dofGatherAdaptivePipelines[quality] ) {
			ri.Printf( PRINT_WARNING, "Metal: adaptive DoF gather pipeline failed: %s\n",
				error ? error.localizedDescription.UTF8String : "not in the metallib" );
		}
	}
	return mb_dofGatherAdaptivePipelines[quality]
		? mb_dofGatherAdaptivePipelines[quality]
		: mb_dofGatherPipelines[quality];
}

static void MB_DofFreeTargets( void )
{
	MB_Retire( mb_dofFocus );
	MB_Retire( mb_dofHalf );
	MB_Retire( mb_dofTiles );
	MB_Retire( mb_dofNeighbor );
	MB_Retire( mb_dofFar );
	MB_Retire( mb_dofNear );
	MB_Retire( mb_dofResult );
	MB_Retire( mb_sceneDepthOther );
	mb_dofFocus = mb_dofHalf = mb_dofTiles = mb_dofNeighbor = mb_dofFar = mb_dofNear = mb_dofResult = nil;
	mb_sceneDepthOther = nil;
	mb_depthLeft = qfalse;
	mb_dofResultFailed = qfalse;
}

/*
** MB_DofTargets
**
** A tile's side is the largest CoC, a share of the height, so that the blur looks the same at any resolution (54
** pixels at 1080, 72 at 1440, 108 at 2160; the Vulkan renderer's), and even (its half resolution texels whole). At
** 1920x1080: the half resolution's color and CoC, background and foreground 3 x 4.1 MB, the tiles 2 x 3 KB: ~12 MB
** (the depth target's other copy is memoryless unless private backing is needed), and with motion blur the result
** (MB_TemporalResolve), 8.3 MB.
*/
static qboolean MB_DofTargets( void )
{
	int hw = ( mb_width + 1 ) / 2, hh = ( mb_height + 1 ) / 2, side;

	mb_dofTile = ( ( mb_height + 10 ) / 20 > 16 ? ( mb_height + 10 ) / 20 : 16 ) & ~1;
	side = mb_dofTile / 2;
	mb_dofTilesX = ( hw + side - 1 ) / side;
	mb_dofTilesY = ( hh + side - 1 ) / side;
	mb_dofFocus = MB_AoTarget( MTLPixelFormatR32Float, 1, 1, 1, @"dof focus" );
	mb_dofHalf = MB_AoTarget( MTLPixelFormatRGBA16Float, hw, hh, 1, @"dof half" );
	mb_dofTiles = MB_AoTarget( MTLPixelFormatRG16Float, mb_dofTilesX, mb_dofTilesY, 1, @"dof tiles" );
	mb_dofNeighbor = MB_AoTarget( MTLPixelFormatRG16Float, mb_dofTilesX, mb_dofTilesY, 1, @"dof neighbours" );
	mb_dofFar = MB_TemporalTarget( MTLPixelFormatRGBA16Float, hw, hh, @"dof background" );
	mb_dofNear = MB_TemporalTarget( MTLPixelFormatRGBA16Float, hw, hh, @"dof foreground" );
	mb_sceneDepthOther = MB_NewDepth( MTLTextureUsageRenderTarget,
		MB_WantPrivateDepth() ? MTLStorageModePrivate : MTLStorageModeMemoryless, @"scene depth (rest of the frame)" );
	if ( !mb_dofFocus || !mb_dofHalf || !mb_dofTiles || !mb_dofNeighbor || !mb_dofFar || !mb_dofNear || !mb_sceneDepthOther ) {
		MB_DofFreeTargets();
		return qfalse;
	}
	mb_dofSerial = 0;
	mb_dofResultFailed = qfalse;
	return qtrue;
}

/*
** mbTemporalEnable
**
** Between frames: the effects asked for get their targets, the others' are freed. The motion vectors' scene's (with
** the anti-aliasing or the motion blur): the motion vectors (at 1920x1080 8 MB; the scene target's other copy is shared
** with world underlay); the anti-aliasing's: the two histories (2 x 8 MB); the ambient occlusion's (MB_AoTargets, ~17 MB);
** the motion blur's (MB_MotionTargets, ~8 MB); the depth of field's (MB_DofTargets, ~12 MB); with any, the depth target
** made readable, without, memoryless. Returns the effects on.
*/
int mbTemporalEnable( int effects )
{
	int add, drop;

	effects &= MB_TEMPORAL_TAA | MB_TEMPORAL_AO | MB_TEMPORAL_MB | MB_TEMPORAL_DOF;
	if ( effects == mb_temporalEffects || mb_enc || mb_temporalPass || !mb_sceneColor ) {
		return mb_temporalEffects;
	}
	add = effects & ~mb_temporalEffects;
	drop = mb_temporalEffects & ~effects;

	@autoreleasepool {
		if ( drop & MB_TEMPORAL_TAA ) {
			MB_TaaFreeTargets();
		}
		if ( drop & MB_TEMPORAL_AO ) {
			MB_AoFreeTargets();
		}
		if ( drop & MB_TEMPORAL_MB ) {
			MB_MotionFreeTargets();
		}
		if ( drop & MB_TEMPORAL_DOF ) {
			MB_DofFreeTargets();
		}
		mb_temporalEffects &= ~drop;
		if ( add && !mb_temporalOn ) {
			if ( !MB_DepthTarget( qtrue ) ) {
				ri.Printf( PRINT_WARNING, "Metal: no memory for the temporal path's depth target\n" );
				add = 0;
			} else {
				mb_temporalOn = qtrue;
			}
		}
		if ( ( add & MB_TEMPORAL_VECTORS ) && !mb_velocity ) {
			mb_velocity = MB_TemporalTarget( MTLPixelFormatRG16Float, mb_width, mb_height, @"motion vectors" );
			if ( !MB_TemporalPipelines() || !mb_velocity || !MB_SceneOther( qtrue ) ) {
				MB_TemporalFreeTargets();
				ri.Printf( PRINT_WARNING, "Metal: no memory or pipelines for the motion vectors\n" );
				add &= ~MB_TEMPORAL_VECTORS;
			}
		}
		if ( add & MB_TEMPORAL_TAA ) {
			mb_taaHistory[0] = MB_TemporalTarget( MTLPixelFormatRGB10A2Unorm, mb_width, mb_height, @"taa history 0" );
			mb_taaHistory[1] = MB_TemporalTarget( MTLPixelFormatRGB10A2Unorm, mb_width, mb_height, @"taa history 1" );
			if ( !MB_TaaPipeline() || !mb_taaHistory[0] || !mb_taaHistory[1] ) {
				MB_TaaFreeTargets();
				ri.Printf( PRINT_WARNING, "Metal: no memory or pipelines for the anti-aliasing\n" );
			} else {
				if ( r_taaFastHistory && r_taaFastHistory->integer ) {
					(void)MB_TaaFastPipeline();
				}
				mb_taaSerial = 0;
				mb_temporalEffects |= MB_TEMPORAL_TAA;
			}
		}
		if ( add & MB_TEMPORAL_MB ) {
			if ( !MB_MotionPipelines() || !MB_MotionTargets() ) {
				ri.Printf( PRINT_WARNING, "Metal: no memory or pipelines for the motion blur\n" );
			} else {
				if ( r_motionBlurAdaptive && r_motionBlurAdaptive->integer ) {
					int c, q;
					for ( c = 0; c < 2; c++ ) {
						for ( q = 0; q < MB_MOTION_QUALITIES; q++ ) {
							(void)MB_MotionAdaptivePipeline( c, q );
						}
					}
				}
				mb_temporalEffects |= MB_TEMPORAL_MB;
			}
		}
		if ( add & MB_TEMPORAL_AO ) {
			if ( !MB_AoPipelines() || !MB_AoTargets() ) {
				ri.Printf( PRINT_WARNING, "Metal: no memory or pipelines for the ambient occlusion\n" );
			} else {
				mb_temporalEffects |= MB_TEMPORAL_AO;
			}
		}
		if ( add & MB_TEMPORAL_DOF ) {
			if ( !MB_DofPipelines() || !MB_DofTargets() ) {
				ri.Printf( PRINT_WARNING, "Metal: no memory or pipelines for the depth of field\n" );
			} else {
				if ( r_dofAdaptive && r_dofAdaptive->integer ) {
					int q;
					for ( q = 0; q < MB_DOF_QUALITIES; q++ ) {
						(void)MB_DofAdaptivePipeline( q );
					}
				}
				mb_temporalEffects |= MB_TEMPORAL_DOF;
			}
		}
		if ( ( mb_temporalEffects & ( MB_TEMPORAL_MB | MB_TEMPORAL_DOF ) ) == ( MB_TEMPORAL_MB | MB_TEMPORAL_DOF ) ) {
			if ( !mb_dofResult && !mb_dofResultFailed ) {
				mb_dofResult = MB_TemporalTarget( MTLPixelFormatRGB10A2Unorm, mb_width, mb_height, @"dof result" );
				if ( !mb_dofResult ) {
					mb_dofResultFailed = qtrue;
					ri.Printf( PRINT_WARNING, "Metal: no memory for depth of field result target\n" );
				}
			}
		} else if ( mb_dofResult ) {
			MB_Retire( mb_dofResult );
			mb_dofResult = nil;
			mb_dofResultFailed = qfalse;
		}
		if ( ( add & MB_TEMPORAL_VECTORS ) && ( mb_temporalEffects & MB_TEMPORAL_VECTORS ) ) {
			MB_PrecacheDeferred();	// async, as for registration while the vectors are on
		}
		if ( !( mb_temporalEffects & MB_TEMPORAL_VECTORS ) && mb_velocity ) {
			MB_TemporalFreeTargets();	// no effect left (or made) that draws the scene with the motion vectors
		}
		if ( !mb_temporalEffects && mb_temporalOn ) {
			MB_DepthTarget( qfalse );	// (if that fails the readable one stays, at no cost)
			mb_temporalOn = qfalse;
		}
		MB_SceneOther( !mb_temporalEffects || ( mb_temporalEffects & MB_TEMPORAL_VECTORS ) );	// (without it a frame loads the last picture)
	}
	ri.Printf( PRINT_DEVELOPER, "Metal: the temporal path %s%s%s%s%s\n", mb_temporalOn ? "on:" : "off",
		( mb_temporalEffects & MB_TEMPORAL_TAA ) ? " taa" : "", ( mb_temporalEffects & MB_TEMPORAL_AO ) ? " ao" : "",
		( mb_temporalEffects & MB_TEMPORAL_MB ) ? " motion blur" : "", ( mb_temporalEffects & MB_TEMPORAL_DOF ) ? " dof" : "" );
	return mb_temporalEffects;
}

// the transform must be computed again (MB_TemporalTransform)
static void MB_TemporalTransformChanged( void )
{
	mb_vsuTransformValid = qfalse;
	mb_dirty |= MB_DIRTY_TRANSFORM;
}

// the main view's rectangle in target pixels (from the top left), its jitter and whether its camera has a last frame
static void MB_TemporalViewRect( const mbTemporalView_t *view )
{
	int x0 = Com_Clamp( 0, mb_width, view->viewport[0] );
	int y0 = Com_Clamp( 0, mb_height, mb_height - ( view->viewport[1] + view->viewport[3] ) );
	int x1 = Com_Clamp( 0, mb_width, view->viewport[0] + view->viewport[2] );
	int y1 = Com_Clamp( 0, mb_height, mb_height - view->viewport[1] );

	mb_temporalRect[0] = x0;
	mb_temporalRect[1] = y0;
	mb_temporalRect[2] = x1 - x0;
	mb_temporalRect[3] = y1 - y0;
	mb_temporalJitterPixels[0] = view->jitter[0];
	mb_temporalJitterPixels[1] = view->jitter[1];
	mb_temporalHistory = view->history;
}

/*
** mbTemporalBeginView
*/
void mbTemporalBeginView( const mbTemporalView_t *view )
{
	if ( !mb_temporalOn || mb_temporalEnded || view->viewport[2] <= 0 || view->viewport[3] <= 0 ) {
		return;
	}
	if ( !( mb_temporalEffects & MB_TEMPORAL_VECTORS ) ) {
		// the occlusion or the depth of field without the motion vectors: the main view's rectangle (mbTemporalAo,
		// MB_DofScene); the scene is drawn as without the path
		if ( view->primary ) {
			MB_TemporalViewRect( view );
		}
		if ( mb_temporalEffects & MB_TEMPORAL_DOF ) {
			mb_dofScene = qtrue;
		}
		return;
	}
	if ( !mb_temporalPass ) {
		// the scene's passes have the motion vectors: a pass begun without them ends here
		if ( mb_enc ) {
			MB_EndPass( qtrue );
		}
		mb_temporalPass = qtrue;
		mb_velocityValid = qfalse;
		mb_dirty |= MB_DIRTY_PIPELINE;
	}
	mb_temporalView = *view;
	mb_temporalJitterClip[0] = 2.0f * view->jitter[0] / view->viewport[2];
	mb_temporalJitterClip[1] = -2.0f * view->jitter[1] / view->viewport[3];
	if ( view->primary ) {
		MB_TemporalViewRect( view );
	}
	memcpy( mb_temporalPrevProj, mb_projection[mb_projectionDepth], sizeof( mb_temporalPrevProj ) );
	mb_temporalObjectOn = qfalse;
	MB_TemporalTransformChanged();
}

void mbTemporalPrevProjection( const float *m )
{
	if ( !mb_temporalPass ) {
		return;
	}
	memcpy( mb_temporalPrevProj, m, sizeof( mb_temporalPrevProj ) );
	MB_TemporalTransformChanged();
}

void mbTemporalObject( const float *m )
{
	if ( !mb_temporalPass || ( !m && !mb_temporalObjectOn ) ) {
		return;
	}
	mb_temporalObjectOn = m != NULL;
	if ( m ) {
		memcpy( mb_temporalObjectDelta, m, sizeof( mb_temporalObjectDelta ) );
	}
	MB_TemporalTransformChanged();
}

/*
** MB_MotionUniforms
**
** The motion blur's passes' and its composite's uniforms (MbMotionUniforms): the main view, the tiles, its projection
** and depth ranges (the view distances), the exposure and the camera's motion (r_motionBlurCamera's share of it).
*/
static void MB_MotionUniforms( const mbTemporalEffects_t *effects, mbMotionUniforms_t *m )
{
	const int *rect = mb_temporalRect;

	memset( m, 0, sizeof( *m ) );
	memcpy( m->rect, rect, sizeof( m->rect ) );
	m->tiles[0] = mb_motionTilesX;
	m->tiles[1] = mb_motionTilesY;
	m->tiles[2] = mb_motionTile;
	m->proj[0] = effects->projection[0];
	m->proj[1] = effects->projection[5];
	m->proj[2] = effects->projection[8];
	m->proj[3] = effects->projection[9];
	m->depth[0] = effects->projection[10];
	m->depth[1] = effects->projection[14];
	m->depth[2] = mb_depthFloor;
	m->depth[3] = effects->zFar > 1.0f && effects->zFar < 60000.0f ? effects->zFar : 60000.0f;
	m->params[0] = effects->halfExposure;
	m->params[1] = effects->cameraShare;
	m->params[2] = 2.0f * mb_temporalJitterPixels[0] / rect[2];
	m->params[3] = -2.0f * mb_temporalJitterPixels[1] / rect[3];
	memcpy( m->reproject, effects->reproject, sizeof( m->reproject ) );
}

/*
** MB_DofUniforms
**
** The depth of field's passes' and its blend's uniforms (MbDofUniforms): the main view, the tiles,
** the projection's depth range (the view distances), the lens (its scale in pixels times units: the front
** end's times the main view's height), the focus (fixed, or eased by the step), the focus area (2% of the view's height
** each side of its center), r_temporalShow 6 and whether the focus has a last value (written in the last frame).
*/
static void MB_DofUniforms( const mbTemporalEffects_t *effects, qboolean show, mbDofUniforms_t *d )
{
	const int *rect = mb_temporalRect;

	memset( d, 0, sizeof( *d ) );
	memcpy( d->rect, rect, sizeof( d->rect ) );
	d->tiles[0] = mb_dofTilesX;
	d->tiles[1] = mb_dofTilesY;
	d->tiles[2] = mb_dofTile;
	d->depth[0] = effects->projection[10];
	d->depth[1] = effects->projection[14];
	d->depth[2] = mb_depthFloor;
	d->depth[3] = effects->zFar > 1.0f && effects->zFar < 60000.0f ? effects->zFar : 60000.0f;
	d->lens[0] = effects->dofLens * rect[3];
	d->lens[1] = (float)mb_dofTile;
	d->lens[2] = effects->dofFocus;
	d->lens[3] = effects->dofStep;
	d->params[0] = 0.02f * rect[3];
	d->params[1] = show ? 1.0f : 0.0f;
	d->params[3] = mb_dofSerial && mb_dofSerial + 1 == mb_frameSerial ? 0.0f : 1.0f;
}

/*
** MB_DofPasses
**
** The depth of field's compute passes (tr_mtl_temporal.metal), from the depth target and the sharp scene (the
** anti-aliasing's result, or the scene target): the focus (one threadgroup), each tile's half resolution texels and
** largest CoC (a threadgroup a tile: at 1920x1080 36x20 tiles of 54x54 pixels), the 3x3 tiles' largest (the encoder's
** dispatches run in order). Its draws follow: MB_DofGather, then MB_DofApply.
*/
static void MB_DofPasses( id<MTLComputeCommandEncoder> enc, id<MTLTexture> sharp, const mbDofUniforms_t *d )
{
	MTLSize group = MTLSizeMake( MB_DOF_GROUP, MB_DOF_GROUP, 1 );

	[enc setBytes:d length:sizeof( *d ) atIndex:0];
	[enc setComputePipelineState:mb_dofFocusPipeline];
	[enc setTexture:mb_sceneDepth atIndex:0];
	[enc setTexture:mb_dofFocus atIndex:1];
	[enc dispatchThreadgroups:MTLSizeMake( 1, 1, 1 ) threadsPerThreadgroup:group];

	[enc setComputePipelineState:mb_dofSetupPipeline];
	[enc setTexture:sharp atIndex:1];
	[enc setTexture:mb_dofFocus atIndex:2];
	[enc setTexture:mb_dofHalf atIndex:3];
	[enc setTexture:mb_dofTiles atIndex:4];
	[enc dispatchThreadgroups:MTLSizeMake( mb_dofTilesX, mb_dofTilesY, 1 ) threadsPerThreadgroup:group];

	[enc setComputePipelineState:mb_dofNeighborPipeline];
	[enc setTexture:mb_dofTiles atIndex:0];
	[enc setTexture:mb_dofNeighbor atIndex:1];
	[enc dispatchThreadgroups:MTLSizeMake( ( mb_dofTilesX + MB_DOF_GROUP - 1 ) / MB_DOF_GROUP,
		( mb_dofTilesY + MB_DOF_GROUP - 1 ) / MB_DOF_GROUP, 1 ) threadsPerThreadgroup:group];
	mb_dofSerial = mb_frameSerial;
}

// what the depth of field's last draws read: the depth target, the sharp scene (nil: the target they draw into), the
// focus, the tiles' largest CoC, the background and the foreground
static void MB_DofBind( id<MTLRenderCommandEncoder> enc, id<MTLTexture> depth, id<MTLTexture> sharp, const mbDofUniforms_t *d )
{
	[enc setFragmentTexture:depth atIndex:0];
	if ( sharp ) {
		[enc setFragmentTexture:sharp atIndex:1];
	}
	[enc setFragmentTexture:mb_dofFocus atIndex:2];
	[enc setFragmentTexture:mb_dofNeighbor atIndex:3];
	[enc setFragmentTexture:mb_dofFar atIndex:4];
	[enc setFragmentTexture:mb_dofNear atIndex:5];
	[enc setFragmentBytes:d length:sizeof( *d ) atIndex:0];
}

/*
** MB_DofGather
**
** After MB_DofPasses: the gathers over the half resolution, a pass of one draw into the background's and the
** foreground's targets; then with the motion blur (result) the depth of field's result over the main view in a pass
** of its own, for the motion blur's composite.
*/
static void MB_DofGather( id<MTLTexture> sharp, const mbDofUniforms_t *d, int quality, qboolean result )
{
	MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
	id<MTLRenderCommandEncoder> enc;
	int i;

	quality = (int)Com_Clamp( 0, MB_DOF_QUALITIES - 1, quality );

	pass.colorAttachments[0].texture = mb_dofFar;
	pass.colorAttachments[1].texture = mb_dofNear;
	for ( i = 0; i < 2; i++ ) {
		pass.colorAttachments[i].loadAction = MTLLoadActionDontCare;
		pass.colorAttachments[i].storeAction = MTLStoreActionStore;
	}
	enc = [mb_cmd renderCommandEncoderWithDescriptor:pass];
	enc.label = @"dof gather";
	[enc setRenderPipelineState:( r_dofAdaptive && r_dofAdaptive->integer ) ? MB_DofAdaptivePipeline( quality ) : mb_dofGatherPipelines[quality]];
	[enc setFragmentTexture:mb_dofHalf atIndex:0];
	[enc setFragmentTexture:mb_dofNeighbor atIndex:1];
	[enc setFragmentBytes:d length:sizeof( *d ) atIndex:0];
	[enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
	[enc endEncoding];
	mb_statPasses++;

	if ( result ) {
		pass = [MTLRenderPassDescriptor renderPassDescriptor];
		pass.colorAttachments[0].texture = mb_dofResult;
		pass.colorAttachments[0].loadAction = MTLLoadActionDontCare;
		pass.colorAttachments[0].storeAction = MTLStoreActionStore;
		enc = [mb_cmd renderCommandEncoderWithDescriptor:pass];
		enc.label = @"dof result";
		[enc setRenderPipelineState:mb_dofResultPipeline];
		[enc setScissorRect:(MTLScissorRect){ (NSUInteger)d->rect[0], (NSUInteger)d->rect[1], (NSUInteger)d->rect[2], (NSUInteger)d->rect[3] }];
		MB_DofBind( enc, mb_sceneDepth, sharp, d );
		[enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
		[enc endEncoding];
		mb_statPasses++;
	}
}

// the scene's depth stays readable while the frame goes on: its passes get another target, which starts with
// depth cleared (and world stencil blitted over when overdraw measurement is active so 2D HUD accumulates on top)
static id<MTLTexture> MB_LeaveDepth( void )
{
	qboolean copyStencil = mb_stencilValid && mb_sceneDepth && mb_sceneDepthOther && MB_WantPrivateDepth();

	mb_depthLeft = qtrue;
	mb_depthValid = qfalse;
	mb_stencilValid = qfalse;
	if ( copyStencil ) {
		@autoreleasepool {
			if ( mb_sceneDepthOther.storageMode == MTLStorageModeMemoryless ) {
				id<MTLTexture> t = MB_NewDepth( MTLTextureUsageRenderTarget, MTLStorageModePrivate,
					@"scene depth (rest of the frame)" );

				if ( t ) {
					MB_Retire( mb_sceneDepthOther );
					mb_sceneDepthOther = t;
				}
			}
			if ( mb_sceneDepthOther.storageMode != MTLStorageModeMemoryless ) {
				id<MTLBlitCommandEncoder> blit = [mb_cmd blitCommandEncoder];

				if ( blit ) {
					[blit copyFromTexture:mb_sceneDepth sourceSlice:0 sourceLevel:0
						sourceOrigin:MTLOriginMake( 0, 0, 0 ) sourceSize:MTLSizeMake( mb_width, mb_height, 1 )
						toTexture:mb_sceneDepthOther destinationSlice:0 destinationLevel:0
						destinationOrigin:MTLOriginMake( 0, 0, 0 )];
					[blit endEncoding];
					mb_stencilValid = qtrue;
				}
			}
		}
	}
	return mb_sceneDepth;
}

/*
** MB_DofApply
**
** In the pass the frame goes on in (the scene target, after the composite or as it was drawn): the depth of field where
** it changes a pixel, in the tiles a blur reaches, the scissor the main view. depth: the scene's (MB_LeaveDepth);
** sharp: the anti-aliasing's result, or nil for what the target holds.
*/
static void MB_DofApply( id<MTLTexture> depth, id<MTLTexture> sharp, const mbDofUniforms_t *d )
{
	[mb_enc setRenderPipelineState:mb_dofApplyPipelines[sharp ? 0 : 1]];
	[mb_enc setDepthStencilState:MB_OBJ( MB_DepthStencilState( 0 ) )];
	[mb_enc setViewport:(MTLViewport){ 0.0, 0.0, mb_width, mb_height, 0.0, 1.0 }];
	[mb_enc setScissorRect:(MTLScissorRect){ (NSUInteger)d->rect[0], (NSUInteger)d->rect[1], (NSUInteger)d->rect[2], (NSUInteger)d->rect[3] }];
	[mb_enc setCullMode:MTLCullModeNone];
	[mb_enc setTriangleFillMode:MTLTriangleFillModeFill];
	[mb_enc setDepthBias:0.0f slopeScale:0.0f clamp:0.0f];
	MB_DofBind( mb_enc, depth, sharp, d );
	[mb_enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
	mb_statDraws++;
}

/*
** MB_TemporalResolve
**
** The anti-aliasing (MB_TaaPass) from the scene target into this scene's history, the depth of
** field's passes (MB_DofPasses) from its result or the scene, the motion blur's passes (each pixel's blur and the tiles'
** longest, mb_motion_tiles_cs and mb_motion_neighbor_cs: at 1920x1080 2,880 threadgroups of 16x16 threads, a tile of
** 27x27 pixels each), then the pass the frame goes on in, in the scene target's other copy, its first draw the
** composite (the anti-aliased result sharpened, or the scene as drawn; with the motion blur gathered along its tiles,
** from the depth of field's result when it is on); without the motion blur the depth of field drawn next.
*/
static void MB_TemporalResolve( const mbTemporalEffects_t *effects )
{
	id<MTLTexture> scene = mb_sceneColor;
	qboolean taa = effects->taa && ( mb_temporalEffects & MB_TEMPORAL_TAA );
	qboolean blur = effects->motionBlur && ( mb_temporalEffects & MB_TEMPORAL_MB ) && effects->halfExposure > 0.0f;
	int show = effects->show;
	qboolean dof = effects->dof && ( mb_temporalEffects & MB_TEMPORAL_DOF ) && ( show == 0 || show == 6 );
	// with the motion blur its composite reads the depth of field's result (its gather's samples too), drawn everywhere
	qboolean dofComposite = dof && blur && show != 6;
	id<MTLTexture> depth = nil;
	int camera = blur && effects->cameraShare < 1.0f;
	int cur = mb_taaCurrent ^ 1;
	mbTaaUniforms_t u;
	mbMotionUniforms_t m;
	mbDofUniforms_t d;
	float sum;
	int x, y;

	if ( mb_temporalRect[2] <= 0 || mb_temporalRect[3] <= 0 ) {
		return;
	}
	if ( camera && mb_motionPixelFailed ) {
		camera = 0;
	}
	if ( dofComposite && mb_dofResultFailed ) {
		dof = dofComposite = qfalse;
	}
	if ( ( camera && !mb_motionPixel ) || ( dofComposite && !mb_dofResult ) ) {
		@autoreleasepool {
			if ( camera && !mb_motionPixel ) {
				mb_motionPixel = MB_AoTarget( MTLPixelFormatRG16Float, mb_width, mb_height, 1, @"motion blur pixels" );
				if ( !mb_motionPixel ) {
					mb_motionPixelFailed = qtrue;
					ri.Printf( PRINT_WARNING, "Metal: no memory for motion blur camera-share target\n" );
					camera = 0;		// the camera's motion whole
				}
			}
			if ( dofComposite && !mb_dofResult ) {
				mb_dofResult = MB_TemporalTarget( MTLPixelFormatRGB10A2Unorm, mb_width, mb_height, @"dof result" );
				if ( !mb_dofResult ) {
					mb_dofResultFailed = qtrue;
					ri.Printf( PRINT_WARNING, "Metal: no memory for depth of field result target\n" );
					dof = dofComposite = qfalse;
				}
			}
		}
	}
	MB_BeginCommandBuffer();

	memset( &u, 0, sizeof( u ) );
	memcpy( u.rect, mb_temporalRect, sizeof( u.rect ) );
	u.params[0] = effects->taaFeedback;
	u.params[1] = mb_temporalHistory && mb_taaSerial && mb_taaSerial + 1 == mb_frameSerial ? 1.0f : 0.0f;
	u.params[2] = 1.0f / mb_width;
	u.params[3] = 1.0f / mb_height;
	// this frame's color at a pixel's center: each pixel of the 3x3 sampled the scene at its center minus the
	// jitter; weighted by that sample's distance to the center (a Gaussian), the same weights for every pixel
	for ( y = 0, sum = 0.0f; y < 3; y++ ) {
		for ( x = 0; x < 3; x++ ) {
			float ox = x - 1 - mb_temporalJitterPixels[0];
			float oy = y - 1 - mb_temporalJitterPixels[1];

			u.weights[y * 3 + x] = expf( -2.29f * ( ox * ox + oy * oy ) );
			sum += u.weights[y * 3 + x];
		}
	}
	for ( x = 0; x < 9; x++ ) {
		u.weights[x] /= sum;
	}

	if ( blur ) {
		MB_MotionUniforms( effects, &m );
	}
	if ( dof ) {
		MB_DofUniforms( effects, show == 6, &d );
	}

	if ( taa ) {
		@autoreleasepool {
			MB_TaaPass( scene, mb_taaHistory[cur ^ 1], mb_taaHistory[cur], &u );
		}
	}
	if ( blur || dof ) {
		@autoreleasepool {
			id<MTLComputeCommandEncoder> enc = [mb_cmd computeCommandEncoder];

			enc.label = !dof ? @"motion blur" : blur ? @"dof, motion blur" : @"dof";
			if ( dof ) {
				MB_DofPasses( enc, taa ? mb_taaHistory[cur] : scene, &d );
			}
			if ( blur ) {
				// a threadgroup a tile over the target (the tiles start at its corner; outside the main view no blur),
				// then a thread a tile (the encoder's dispatches run in order)
				[enc setComputePipelineState:mb_motionTilesPipelines[camera]];
				[enc setTexture:mb_sceneDepth atIndex:0];
				[enc setTexture:mb_velocity atIndex:1];
				if ( camera ) {
					[enc setTexture:mb_motionPixel atIndex:2];
				}
				[enc setTexture:mb_motionSample atIndex:3];
				[enc setTexture:mb_motionTiles atIndex:4];
				[enc setBytes:&m length:sizeof( m ) atIndex:0];
				[enc dispatchThreadgroups:MTLSizeMake( mb_motionTilesX, mb_motionTilesY, 1 )
					threadsPerThreadgroup:MTLSizeMake( MB_MOTION_GROUP, MB_MOTION_GROUP, 1 )];
				[enc setComputePipelineState:mb_motionNeighborPipeline];
				[enc setTexture:mb_motionTiles atIndex:0];
				[enc setTexture:mb_motionNeighbor atIndex:1];
				[enc dispatchThreadgroups:MTLSizeMake( ( mb_motionTilesX + MB_MOTION_NEIGHBOR_GROUP - 1 ) / MB_MOTION_NEIGHBOR_GROUP,
					( mb_motionTilesY + MB_MOTION_NEIGHBOR_GROUP - 1 ) / MB_MOTION_NEIGHBOR_GROUP, 1 )
					threadsPerThreadgroup:MTLSizeMake( MB_MOTION_NEIGHBOR_GROUP, MB_MOTION_NEIGHBOR_GROUP, 1 )];
			}
			[enc endEncoding];
			mb_statPasses++;
			if ( dof ) {
				MB_DofGather( taa ? mb_taaHistory[cur] : scene, &d, effects->dofQuality, dofComposite );
			}
		}
	}
	if ( taa ) {
		mb_taaCurrent = cur;
		mb_taaSerial = mb_frameSerial;
	}

	// the frame goes on in the other copy (the copies trade places), the composite covering it first
	mb_sceneColor = mb_sceneColorOther;
	mb_sceneColorOther = scene;
	mb_sceneColorDiscard = qtrue;
	mb_depthValid = qfalse;
	if ( dof && !dofComposite ) {
		depth = MB_LeaveDepth();
	}
	if ( !MB_BeginPass() ) {
		return;
	}

	mb_enc.label = @"temporal composite, then 2D";
	u.params[0] = taa ? effects->taaSharpen : 0.0f;
	u.params[1] = (float)( show == 6 ? 0 : show );		// (the depth of field's own: its result drawn next)
	u.params[2] = effects->showScale;
	u.params[3] = 0.0f;
	int blurQuality = (int)Com_Clamp( 0, MB_MOTION_QUALITIES - 1, effects->blurQuality );

	[mb_enc setRenderPipelineState:blur
		? ( ( r_motionBlurAdaptive && r_motionBlurAdaptive->integer )
			? MB_MotionAdaptivePipeline( camera, blurQuality )
			: mb_compositeMotionPipelines[camera][blurQuality] )
		: mb_compositePipeline];
	[mb_enc setDepthStencilState:MB_OBJ( MB_DepthStencilState( 0 ) )];
	[mb_enc setViewport:(MTLViewport){ 0.0, 0.0, mb_width, mb_height, 0.0, 1.0 }];
	[mb_enc setScissorRect:(MTLScissorRect){ 0, 0, (NSUInteger)mb_width, (NSUInteger)mb_height }];
	[mb_enc setCullMode:MTLCullModeNone];
	[mb_enc setTriangleFillMode:MTLTriangleFillModeFill];
	[mb_enc setDepthBias:0.0f slopeScale:0.0f clamp:0.0f];
	[mb_enc setFragmentTexture:dofComposite ? mb_dofResult : taa ? mb_taaHistory[cur] : scene atIndex:0];
	[mb_enc setFragmentTexture:scene atIndex:1];
	[mb_enc setFragmentTexture:mb_velocity atIndex:2];
	[mb_enc setFragmentBytes:&u length:32 atIndex:0];	// MbCompositeUniforms: rect, params
	if ( blur ) {
		if ( camera ) {
			[mb_enc setFragmentTexture:mb_motionPixel atIndex:3];
		}
		[mb_enc setFragmentTexture:mb_motionNeighbor atIndex:4];
		[mb_enc setFragmentTexture:mb_motionSample atIndex:5];
		[mb_enc setFragmentBytes:&m length:sizeof( m ) atIndex:1];
	}
	[mb_enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
	mb_statDraws++;
	if ( dof && !dofComposite ) {
		MB_DofApply( depth, taa ? mb_taaHistory[cur] : scene, &d );
	}

	// the draw state must be set again
	MB_InvalidateEncoderState();
}

/*
** MB_DofScene
**
** The depth of field of a scene drawn without the motion vectors (the depth of field alone, or with the ambient
** occlusion): the scene pass ends with depth stored (and stencil when r_measureOverdraw is on), the depth of field's
** passes run from the scene target, and the frame goes on in it in a new pass that loads it (depth cleared, stencil
** preserved when measuring overdraw), its first draw the depth of field where it blurs (MB_DofApply). Nothing when the
** main view wasn't drawn (or another effect's r_temporalShow is on).
*/
static void MB_DofScene( const mbTemporalEffects_t *effects )
{
	int show = effects ? effects->show : 0;
	id<MTLTexture> depth;
	mbDofUniforms_t d;

	if ( !effects || !effects->dof || !( mb_temporalEffects & MB_TEMPORAL_DOF ) || ( show != 0 && show != 6 )
		|| mb_temporalRect[2] <= 0 || mb_temporalRect[3] <= 0 || !mb_sceneColor ) {
		return;
	}
	if ( mb_pendingClear ) {
		MB_BeginPass();		// the scene's clears
	}
	if ( !mb_enc && !mb_depthValid ) {
		return;		// nothing drawn: no depth to read
	}
	if ( mb_enc ) {
		qboolean keepStencil = r_metalMeasureOverdraw && r_metalMeasureOverdraw->integer ? qtrue : qfalse;

		[mb_enc setDepthStoreAction:MTLStoreActionStore];
		[mb_enc setStencilStoreAction:keepStencil ? MTLStoreActionStore : MTLStoreActionDontCare];
		[mb_enc endEncoding];
		mb_enc = nil;
		mb_stencilValid = keepStencil;
	}
	mb_depthValid = qfalse;
	mb_temporalEnded = qtrue;
	MB_BeginCommandBuffer();

	MB_DofUniforms( effects, show == 6, &d );
	@autoreleasepool {
		id<MTLComputeCommandEncoder> enc = [mb_cmd computeCommandEncoder];

		enc.label = @"dof";
		MB_DofPasses( enc, mb_sceneColor, &d );
		[enc endEncoding];
		mb_statPasses++;
		MB_DofGather( nil, &d, effects->dofQuality, qfalse );
	}

	depth = MB_LeaveDepth();
	if ( !MB_BeginPass() ) {
		return;
	}
	mb_enc.label = @"dof, then 2D";
	MB_DofApply( depth, nil, &d );

	// the draw state must be set again
	MB_InvalidateEncoderState();
}

/*
** mbTemporalEndScene
**
** The scene pass ends with depth and the motion vectors stored (and stencil when r_measureOverdraw is on), the effects
** run, and the frame goes on in a new pass with depth cleared (stencil preserved when measuring overdraw; as after
** mbFrameBlur: a 3D view drawn after this clears them first, and a 2D draw passes the depth test against a cleared
** depth buffer as against any).
*/
void mbTemporalEndScene( const mbTemporalEffects_t *effects )
{
	qboolean drawn;

	if ( !mb_temporalPass ) {
		if ( mb_dofScene ) {
			mb_dofScene = qfalse;
			MB_DofScene( effects );		// the scene without the motion vectors
		}
		return;
	}
	if ( mb_pendingClear ) {
		MB_BeginPass();		// the scene's clears
	}
	drawn = mb_velocityValid;
	if ( mb_enc ) {
		qboolean keepStencil = r_metalMeasureOverdraw && r_metalMeasureOverdraw->integer ? qtrue : qfalse;

		[mb_enc setDepthStoreAction:MTLStoreActionStore];
		[mb_enc setStencilStoreAction:keepStencil ? MTLStoreActionStore : MTLStoreActionDontCare];
		[mb_enc endEncoding];
		mb_enc = nil;
		mb_stencilValid = keepStencil;
	}
	mb_depthValid = qfalse;
	mb_temporalPass = qfalse;
	mb_temporalEnded = qtrue;
	mb_temporalObjectOn = qfalse;
	mb_dirty |= MB_DIRTY_PIPELINE;
	MB_TemporalTransformChanged();

	if ( drawn && effects && ( effects->taa || ( mb_temporalEffects & ( MB_TEMPORAL_MB | MB_TEMPORAL_DOF ) ) ) ) {
		MB_TemporalResolve( effects );
	}
}

/*
** mbTemporalAo
**
** The ambient occlusion (tr_mtl_ao.metal; the ideas from JayRewd's Vulkan renderer: its gtao_main.comp, ao_prefilter,
** ao_temporal, ao_denoise and ao_apply, as Intel's XeGTAO does it): in the main view after its opaque surfaces, once a
** frame. The scene pass ends with color, depth, stencil (and the motion vectors) stored; one compute encoder makes the
** view distances and their levels (the prefilter), the noisy occlusion of a half-size grid (the main pass), blends it
** with the last frames' and blurs it within the depth's edges (the temporal pass, a second blur after it at quality 3
** and without history); then the scene goes on in a new pass that loads them all, its first draw the result upsampled
** to the pixels and blended into the color (mb_ao_apply_fs: dst * a + the fog's share), the scissor the main view.
** At 1920x1080, quality 2, ~0.9 ms of GPU a frame (session 111: the break 0.01, the prefilter 0.12, the main pass 0.5,
** the temporal pass 0.13, the apply pass 0.16; quality 0 ~0.6). Without the anti-aliasing the scene is drawn as
** without the path: the occlusion's history moves with the camera (a moving model's own motion isn't known, the
** depth match and the clamp to this frame's 3x3 keep it from smearing); with it, by the motion vectors.
*/
void mbTemporalAo( const mbTemporalAo_t *ao )
{
	const int *rect = mb_temporalRect;
	int cur = mb_aoCurrent ^ 1;
	int q = ao->quality < 0 ? 0 : ao->quality > 3 ? 3 : ao->quality;
	int gx0, gy0, gw, gh;
	qboolean history, twoBlurs, velocity;
	mbAoUniforms_t u;

	if ( !( mb_temporalEffects & MB_TEMPORAL_AO ) || mb_temporalEnded || mb_aoSerial == mb_frameSerial
		|| rect[2] <= 0 || rect[3] <= 0 || !mb_sceneColor ) {
		return;
	}
	if ( mb_pendingClear ) {
		MB_BeginPass();		// the scene's clears
	}
	if ( !mb_enc && !mb_depthValid ) {
		return;		// nothing drawn: no depth to read
	}
	// everything stored: the scene goes on after the occlusion
	MB_EndPass( qtrue );
	MB_BeginCommandBuffer();
	velocity = mb_temporalPass && mb_velocity;

	history = mb_aoSerial && mb_aoSerial + 1 == mb_frameSerial && ao->history && ao->frames > 1;
	twoBlurs = q == 3 || !history;
	memset( &u, 0, sizeof( u ) );
	memcpy( u.rect, rect, sizeof( u.rect ) );
	u.ints[0] = mb_aoQuality[q][0];
	u.ints[1] = mb_aoQuality[q][1];
	// the noise moves with the frames only when they are blended
	u.ints[2] = ao->frames > 1 ? (int)( mb_frameSerial & 63 ) : 0;
	u.ints[3] = twoBlurs ? 0 : 1;		// MB_AO_PASS_HISTORY_TO_BLUR, MB_AO_PASS_HISTORY_TO_RESULT
	u.proj[0] = ao->projection[0];
	u.proj[1] = ao->projection[5];
	u.proj[2] = ao->projection[8];
	u.proj[3] = ao->projection[9];
	u.depth[0] = ao->projection[10];
	u.depth[1] = ao->projection[14];
	u.depth[2] = mb_depthFloor;
	u.depth[3] = ao->zFar > 1.0f && ao->zFar < 60000.0f ? ao->zFar : 60000.0f;
	u.view[0] = 2.0f * mb_temporalJitterPixels[0] / rect[2];
	u.view[1] = -2.0f * mb_temporalJitterPixels[1] / rect[3];
	u.view[2] = history ? 1.0f : 0.0f;
	u.view[3] = velocity ? 1.0f : 0.0f;
	u.ao[0] = ao->radius;
	u.ao[1] = ao->falloff;
	u.ao[2] = ao->thickness;
	u.ao[3] = ao->strength;
	u.ao2[0] = ao->multiBounce;
	u.ao2[1] = 1.0f / mb_width;
	u.ao2[2] = (float)ao->frames;
	u.ao2[3] = 1.2f;		// XeGTAO's DenoiseBlurBeta
	if ( ao->fog ) {
		// f = ( end - d ) / ( end - start ), as the draws' (tr_mtl_stage.metal)
		float range = ao->fogEnd - ao->fogStart;
		float scale = range != 0.0f ? -1.0f / range : -1e30f;

		u.fogParams[0] = scale;
		u.fogParams[1] = -ao->fogEnd * scale;
		u.fogColor[0] = Com_Clamp( 0.0f, 1.0f, ao->fogColor[0] );
		u.fogColor[1] = Com_Clamp( 0.0f, 1.0f, ao->fogColor[1] );
		u.fogColor[2] = Com_Clamp( 0.0f, 1.0f, ao->fogColor[2] );
		u.fogColor[3] = 1.0f;
	}
	u.fogParams[2] = ao->show ? 1.0f : 0.0f;
	u.fogParams[3] = 1.0f / mb_height;
	memcpy( u.reproject, ao->reproject, sizeof( u.reproject ) );

	// the grid's texels of the main view (a texel a 2x2 of pixels)
	gx0 = rect[0] >> 1;
	gy0 = rect[1] >> 1;
	gw = ( ( rect[0] + rect[2] - 1 ) >> 1 ) - gx0 + 1;
	gh = ( ( rect[1] + rect[3] - 1 ) >> 1 ) - gy0 + 1;

	@autoreleasepool {
		id<MTLComputeCommandEncoder> enc = [mb_cmd computeCommandEncoder];
		int i;

		enc.label = @"ao";
		[enc setBytes:&u length:sizeof( u ) atIndex:0];

		// the view distances of the whole target (its levels line up with it): 16x16 pixels a threadgroup, 2x2 a thread
		[enc setComputePipelineState:mb_aoPrefilterPipeline];
		[enc setTexture:mb_sceneDepth atIndex:0];
		[enc setTexture:mb_aoDist atIndex:1];
		for ( i = 0; i < MB_AO_LEVELS - 1; i++ ) {
			[enc setTexture:mb_aoLevelViews[i] atIndex:2 + i];
		}
		[enc setTexture:mb_aoGrid[cur] atIndex:6];
		[enc dispatchThreadgroups:MTLSizeMake( ( mb_width + 15 ) / 16, ( mb_height + 15 ) / 16, 1 )
			threadsPerThreadgroup:MTLSizeMake( 8, 8, 1 )];

		// the occlusion of the grid's texels, 8x8 a threadgroup
		[enc setComputePipelineState:mb_aoMainPipelines[q]];
		[enc setTexture:mb_sceneDepth atIndex:0];
		[enc setTexture:mb_aoLevels atIndex:1];
		[enc setTexture:mb_aoRaw atIndex:2];
		[enc dispatchThreadgroups:MTLSizeMake( ( gw + 7 ) / 8, ( gh + 7 ) / 8, 1 ) threadsPerThreadgroup:MTLSizeMake( 8, 8, 1 )];

		// blended over frames and blurred, 16x16 texels a threadgroup: into the result, or into the first blur's target
		// for a second blur
		[enc setComputePipelineState:mb_aoTemporalPipeline];
		[enc setTexture:mb_aoRaw atIndex:0];
		[enc setTexture:mb_aoGrid[cur] atIndex:1];
		[enc setTexture:mb_aoGrid[cur ^ 1] atIndex:2];
		[enc setTexture:mb_aoHistory[cur ^ 1] atIndex:3];
		[enc setTexture:mb_aoHistory[cur] atIndex:4];
		[enc setTexture:twoBlurs ? mb_aoBlur : mb_aoResult atIndex:5];
		[enc setTexture:velocity ? mb_velocity : mb_aoGrid[cur] atIndex:6];		// (read only with the motion vectors)
		[enc dispatchThreadgroups:MTLSizeMake( ( gw + 15 ) / 16, ( gh + 15 ) / 16, 1 ) threadsPerThreadgroup:MTLSizeMake( 16, 16, 1 )];
		if ( twoBlurs ) {
			u.ints[3] = 2;		// MB_AO_PASS_BLUR_TO_RESULT
			[enc setBytes:&u length:sizeof( u ) atIndex:0];
			[enc setComputePipelineState:mb_aoDenoisePipeline];
			[enc setTexture:mb_aoBlur atIndex:0];
			[enc setTexture:mb_aoGrid[cur] atIndex:1];
			[enc setTexture:mb_aoResult atIndex:2];
			[enc dispatchThreadgroups:MTLSizeMake( ( gw + 15 ) / 16, ( gh + 15 ) / 16, 1 ) threadsPerThreadgroup:MTLSizeMake( 16, 16, 1 )];
		}
		[enc endEncoding];
		mb_statPasses++;
	}
	mb_aoCurrent = cur;
	mb_aoSerial = mb_frameSerial;

	// the scene goes on, the result blended first over the main view
	if ( !MB_BeginPass() ) {
		return;
	}
	mb_enc.label = @"scene after ao";
	[mb_enc setRenderPipelineState:mb_aoApplyPipelines[mb_temporalPass ? 1 : 0]];
	[mb_enc setDepthStencilState:MB_OBJ( MB_DepthStencilState( 0 ) )];
	[mb_enc setViewport:(MTLViewport){ 0.0, 0.0, mb_width, mb_height, 0.0, 1.0 }];
	[mb_enc setScissorRect:(MTLScissorRect){ (NSUInteger)rect[0], (NSUInteger)rect[1], (NSUInteger)rect[2], (NSUInteger)rect[3] }];
	[mb_enc setCullMode:MTLCullModeNone];
	[mb_enc setTriangleFillMode:MTLTriangleFillModeFill];
	[mb_enc setDepthBias:0.0f slopeScale:0.0f clamp:0.0f];
	[mb_enc setFragmentTexture:mb_aoDist atIndex:0];
	[mb_enc setFragmentTexture:mb_aoGrid[cur] atIndex:1];
	[mb_enc setFragmentTexture:mb_aoResult atIndex:2];
	[mb_enc setFragmentBytes:&u length:sizeof( u ) atIndex:0];
	[mb_enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
	mb_statDraws++;

	// the draw state must be set again
	MB_InvalidateEncoderState();
}

/*
=============================================================

FRAME BLUR

=============================================================
*/

/*
** MB_BlurTarget
*/
static id<MTLTexture> MB_BlurTarget( int width, int height, MTLPixelFormat format, MTLStorageMode storage )
{
	MTLTextureDescriptor *desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:format
		width:width > 1 ? width : 1 height:height > 1 ? height : 1 mipmapped:NO];

	desc.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
	desc.storageMode = storage;
	return [mb_device newTextureWithDescriptor:desc];
}

/*
** MB_BlurPass
**
** dst covered by pipeline's one triangle (tr_mtl_blur.metal) reading src, with params: mb_blur_fs's four bilinear
** taps spread either side of each texel's place, or a pass of mb_gauss_fs's Gaussian.
*/
static void MB_BlurPass( id<MTLRenderPipelineState> pipeline, id<MTLTexture> src, id<MTLTexture> dst, const void *params,
	NSUInteger length )
{
	MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
	id<MTLRenderCommandEncoder> enc;

	pass.colorAttachments[0].texture = dst;
	pass.colorAttachments[0].loadAction = MTLLoadActionDontCare;
	pass.colorAttachments[0].storeAction = MTLStoreActionStore;
	enc = [mb_cmd renderCommandEncoderWithDescriptor:pass];
	[enc setRenderPipelineState:pipeline];
	[enc setFragmentTexture:src atIndex:0];
	[enc setFragmentBytes:params length:length atIndex:0];
	[enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
	[enc endEncoding];
	mb_statPasses++;
}

/*
** mbFrameBlur
**
** The Reloaded menus' backdrop, as the Vulkan renderer's (vk_blur.c): the scene target averaged over blocks of 4x4
** texels into a quarter of its size (the Vulkan renderer's two halvings), a Gaussian there (MB_BLUR_SIGMA pixels at
** 1080 lines, in proportion to the target's height; three sigmas each side), across into a half-float target and down
** back into the quarter, the texture the menus draw stretched over the screen. (Before, a box 32 texels wide stepped
** back up with tents; the Vulkan renderer's box pyramid showed its grid as steps on bright edges, and both now blur
** alike.) Three passes, each over a 16th of the screen's texels, while the image is drawn; nothing otherwise. The
** image is the first pass's target, written again by the last: its memory (with the half-float target, ~1.6 MB at
** 1920x1080, ~6.2 at 3840x2160) stays for the next time, at no cost per frame while the menus are closed.
**
** The scene pass ends without storing depth and stencil: a 3D view drawn after this clears them first, and a 2D
** draw passes the depth test against a cleared depth buffer as against any.
*/
static void MB_BuildGaussBilinear( mbGaussParams_t *out, int w, int h, float sigma, int radius )
{
	double k, wsum = 1.0;
	double wraw[MB_GAUSS_MAX_PAIRS * 2 + 1];
	int i, np = 0;

	if ( sigma < 0.5f ) {
		sigma = 0.5f;
	}
	if ( radius < 1 ) {
		radius = 1;
	}
	if ( radius > MB_GAUSS_MAX_PAIRS * 2 ) {
		radius = MB_GAUSS_MAX_PAIRS * 2;
	}
	memset( out, 0, sizeof( *out ) );
	out->invSize[0] = 1.0f / (float)( w > 1 ? w : 1 );
	out->invSize[1] = 1.0f / (float)( h > 1 ? h : 1 );

	k = -0.5 / ( (double)sigma * (double)sigma );
	wraw[0] = 1.0;
	for ( i = 1; i <= radius; i++ ) {
		wraw[i] = exp( (double)( i * i ) * k );
		wsum += 2.0 * wraw[i];
	}
	out->w0 = (float)( wraw[0] / wsum );
	for ( i = 1; i <= radius; i += 2 ) {
		if ( i + 1 <= radius ) {
			double wa = wraw[i], wb = wraw[i + 1];
			double wp = wa + wb;

			out->offsets[np] = (float)( (double)i + wb / wp );
			out->weights[np] = (float)( wp / wsum );
		} else {
			out->offsets[np] = (float)i;
			out->weights[np] = (float)( wraw[i] / wsum );
		}
		np++;
	}
	out->numPairs = np;
}

void mbFrameBlur( unsigned int texture )
{
	static const MTLPixelFormat formats[MB_BLUR_TARGETS] = { MTLPixelFormatRGBA8Unorm, MTLPixelFormatRGBA16Float };
	mbTexture_t *t = MB_TextureForName( texture );
	id<MTLTexture> image;
	mbGaussParams_t gauss;
	float spread[2], sigma;
	int i, radius;

	if ( !t || !t->texture || !mb_blurPipeline || !mb_gaussPipelines[0] || !mb_gaussPipelines[1] || !mb_sceneColor
		|| mb_blurSerial == mb_frameSerial
		|| ( !mb_sceneColorValid && !mb_pendingClear ) ) {
		return;
	}

	@autoreleasepool {
		if ( mb_blurWidth != mb_width || mb_blurHeight != mb_height ) {
			for ( i = 0; i < MB_BLUR_TARGETS; i++ ) {
				// (the image shared, as uploads are: one more would write it as any)
				mb_blurTargets[i] = MB_BlurTarget( mb_width >> 2, mb_height >> 2, formats[i],
					i ? MTLStorageModePrivate : MTLStorageModeShared );
				if ( !mb_blurTargets[i] ) {
					mb_blurWidth = mb_blurHeight = 0;
					return;
				}
			}
			mb_blurWidth = mb_width;
			mb_blurHeight = mb_height;
		}

		// the name's texture is the image (the front end's upload, then an image of an older size, go once their
		// frames are done); sampled as before, by its texture coordinates, whatever its size
		image = mb_blurTargets[0];
		if ( t->texture != (__bridge void *)image ) {
			MB_ReleaseTextureStorage( t );
			t->texture = (__bridge_retained void *)image;
			t->width = (int)image.width;
			t->height = (int)image.height;
			t->format = MTLPixelFormatRGBA8Unorm;
			t->levels = t->definedLevels = 1;
			t->samplerDirty = qtrue;
			t->blitSerial = 0;
			t->usedSerial = 0;
			t->optimized = qfalse;
			t->immutable = qfalse;
			t->dynamic = qfalse;
		}

		if ( mb_pendingClear ) {
			MB_BeginPass();		// apply the clears before reading
		}
		MB_EndPass( qfalse );
		MB_BeginCommandBuffer();

		// a quarter: four bilinear taps a texel of the scene target either side, the average of each 4x4 block
		spread[0] = 1.0f / mb_sceneColor.width;
		spread[1] = 1.0f / mb_sceneColor.height;
		MB_BlurPass( mb_blurPipeline, mb_sceneColor, image, spread, sizeof( spread ) );

		// the Gaussian: precomputed bilinear paired taps across into the half-float target, down back into the image
		sigma = MB_BLUR_SIGMA / 4.0f * mb_height / 1080.0f;
		radius = (int)ceilf( 3.0f * sigma );
		MB_BuildGaussBilinear( &gauss, (int)image.width, (int)image.height, sigma, radius );
		gauss.axis[0] = 1.0f;
		gauss.axis[1] = 0.0f;
		MB_BlurPass( mb_gaussPipelines[0], image, mb_blurTargets[1], &gauss, sizeof( gauss ) );
		gauss.axis[0] = 0.0f;
		gauss.axis[1] = 1.0f;
		MB_BlurPass( mb_gaussPipelines[1], mb_blurTargets[1], image, &gauss, sizeof( gauss ) );
	}
	mb_blurSerial = mb_frameSerial;
}
