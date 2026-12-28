// Exercise the real late-present queue and acquisition thread without a window or GPU.
// The layer can withhold a drawable indefinitely, return nil, or race a cancellation.
#import "../code/renderer_metal/tr_mtl.m"
#include <assert.h>
#include <unistd.h>

refimport_t ri;
float Com_Clamp(float min, float max, float value) {
    return value < min ? min : value > max ? max : value;
}
static _Atomic int enqueued, committed, presented, requests, created;
static dispatch_semaphore_t releaseDrawable;
static cvar_t stats, late;
static int wakes, failFetches;

@interface TestCommand : NSObject
@property(copy) NSString *label;
@end
@implementation TestCommand {
    _Atomic int commits, queued;
}
- (void)enqueue { assert(++queued == 1); enqueued++; }
- (void)commit { assert(queued == 1 && ++commits == 1); committed++; }
- (void)waitUntilCompleted {}
- (MTLCommandBufferStatus)status { return MTLCommandBufferStatusCompleted; }
- (id)renderCommandEncoderWithDescriptor:(id)pass { return nil; }
- (void)presentDrawable:(id)drawable { presented++; }
@end

@interface TestQueue : NSObject
@end
@implementation TestQueue
- (id)commandBuffer { created++; return [TestCommand new]; }
- (id)commandBufferWithUnretainedReferences {
    // Check the queue before the wake blit is submitted.
    assert(enqueued == committed);
    ++wakes;
    return nil;
}
@end

@interface TestLayer : NSObject
@end
@implementation TestLayer
- (BOOL)displaySyncEnabled { return NO; }
- (NSUInteger)maximumDrawableCount { return 2; }
- (id)texture { return nil; }
- (void)addPresentedHandler:(id)block {}
- (id)nextDrawable {
    requests++;
    if (failFetches) {
        failFetches--;
        return nil;
    }
    while (!mb_acquireQuit) {
        if (!dispatch_semaphore_wait(releaseDrawable, dispatch_time(DISPATCH_TIME_NOW, 1000000))) {
            return self;
        }
    }
    return nil;
}
@end

static void waitFor(_Atomic int *counter, int value) {
    for (int n = 0; *counter < value; n++) {
        assert(n < 50000);
        usleep(10);
    }
}

// Retain the two diagnostic handlers until the test chooses to deliver them.
@interface DeferredFrame : NSObject
@property(copy) MTLDrawablePresentedHandler shown;
@property(copy) MTLCommandBufferHandler done;
@property CFTimeInterval presentedTime, GPUStartTime, GPUEndTime;
@end
@implementation DeferredFrame
- (id)texture { return nil; }
- (void)addPresentedHandler:(MTLDrawablePresentedHandler)handler { self.shown = handler; }
- (void)addCompletedHandler:(MTLCommandBufferHandler)handler { self.done = handler; }
- (void)commit {}
@end

static void checkStatsRestart(void) {
    DeferredFrame *frame = [DeferredFrame new];
    TestCommand *cmd = [TestCommand new];
    for (int current = 0; current <= 1; current++) {
        mb_cmd = (id)frame;
        MB_EncodeFinal((id)cmd, (id)frame, nil, &mb_final, 0, 1);
        MB_CommitTimedScene(0, qtrue);
        mb_cmd = nil;
        frame.GPUStartTime = CACurrentMediaTime();
        frame.GPUEndTime = frame.presentedTime = frame.GPUStartTime + .0001;
        if (!current) mb_statsGeneration++; // restart before the first pair of callbacks
        frame.shown((id)frame);
        frame.done((id)frame);
        assert(mb_statGPUFrames == current && mb_statShown == current);
    }
}

static qboolean postLate(void) {
    uint64_t window = MB_LateWindow();
    return window && MB_PostLatePresent(0, window);
}

// The scene's passes: which copy they draw into, what they load and store, the underlay, and fence ordering.
@interface TestBlit : NSObject
@end
static id blitSource, blitCopySrc, blitCopyDst;
@implementation TestBlit
- (void)copyFromTexture:(id)texture sourceSlice:(NSUInteger)slice sourceLevel:(NSUInteger)level sourceOrigin:(MTLOrigin)origin sourceSize:(MTLSize)size
    toBuffer:(id)buffer destinationOffset:(NSUInteger)offset destinationBytesPerRow:(NSUInteger)row destinationBytesPerImage:(NSUInteger)image options:(MTLBlitOption)options {
    (void)slice; (void)level; (void)origin; (void)size; (void)buffer; (void)offset; (void)row; (void)image; (void)options;
    blitSource = texture;
}
- (void)copyFromTexture:(id)sourceTexture sourceSlice:(NSUInteger)sourceSlice sourceLevel:(NSUInteger)sourceLevel
    sourceOrigin:(MTLOrigin)sourceOrigin sourceSize:(MTLSize)sourceSize
    toTexture:(id)destinationTexture destinationSlice:(NSUInteger)destinationSlice destinationLevel:(NSUInteger)destinationLevel
    destinationOrigin:(MTLOrigin)destinationOrigin {
    (void)sourceSlice; (void)sourceLevel; (void)sourceOrigin; (void)sourceSize;
    (void)destinationSlice; (void)destinationLevel; (void)destinationOrigin;
    blitCopySrc = sourceTexture;
    blitCopyDst = destinationTexture;
}
- (void)endEncoding {}
@end

@interface TestPass : NSObject
@property(copy) NSString *label;
@end
static MTLRenderPassColorAttachmentDescriptor *passColor;
static MTLStoreAction passStored, passDepthStored, passStencilStored;
static id passDepth;
static MTLLoadAction passDepthLoaded, passStencilLoaded;
static int passWaits, passUpdates;
static id passUnder, passTexture;
@implementation TestPass
- (id)renderCommandEncoderWithDescriptor:(MTLRenderPassDescriptor *)pass {
    passColor = [pass.colorAttachments[0] copy];
    passStored = passColor.storeAction;
    passUnder = passTexture = nil;
    passWaits = passUpdates = 0;
    passDepth = pass.depthAttachment.texture;
    passDepthLoaded = pass.depthAttachment.loadAction;
    passStencilLoaded = pass.stencilAttachment.loadAction;
    assert(pass.stencilAttachment.texture == passDepth);
    return self;
}
- (void)setFrontFacingWinding:(MTLWinding)winding { (void)winding; }
- (void)setRenderPipelineState:(id)state { assert(state == mb_underlayPipeline); }
- (void)setDepthStencilState:(id)state { assert(state); }
- (void)setFragmentTexture:(id)texture atIndex:(NSUInteger)index { (void)index; passTexture = texture; }
- (void)drawPrimitives:(MTLPrimitiveType)type vertexStart:(NSUInteger)start vertexCount:(NSUInteger)count {
    (void)type; (void)start; (void)count;
    passUnder = passTexture;
}
- (void)setDepthStoreAction:(MTLStoreAction)action { passDepthStored = action; }
- (void)waitForFence:(id)fence beforeStages:(MTLRenderStages)stages { assert(fence == mb_sceneFence && stages == MTLRenderStageFragment); ++passWaits; }
- (void)updateFence:(id)fence afterStages:(MTLRenderStages)stages { assert(fence == mb_sceneFence && stages == MTLRenderStageFragment); ++passUpdates; }
- (void)setStencilStoreAction:(MTLStoreAction)action { passStencilStored = action; }
- (id)blitCommandEncoder { return [TestBlit new]; }
- (void)endEncoding { assert(passStored != MTLStoreActionUnknown && passUpdates == (!mb_depthLeft && mb_depthTiles)); }
@end

enum { CLEARED = 1, LOADED = 2, STORED = 4 };

static int scenePass(qboolean world, qboolean more) {
    if (world) mbWorldView();
    assert(MB_BeginPass());
    MB_EndPass(more);
    if (!more) mb_worldView = mb_framePassed = qfalse;
    assert(!passUnder || (passColor.loadAction == MTLLoadActionDontCare && passUnder != passColor.texture));
    assert(passUnder || passColor.loadAction != MTLLoadActionDontCare);
    return (passColor.loadAction == MTLLoadActionClear ? CLEARED : 0) | (passColor.loadAction == MTLLoadActionLoad ? LOADED : 0)
        | (passStored == MTLStoreActionStore ? STORED : 0);
}

static void noPixels(byte *pixels, int width, int height, void *arg) {
    (void)pixels; (void)width; (void)height; (void)arg;
}

static void checkScenes(void) {
    MTLTextureDescriptor *desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:4 height:4 mipmapped:NO];
    desc.usage = MTLTextureUsageRenderTarget;
    mb_device = MTLCreateSystemDefaultDevice();
    const id<MTLTexture> a = [mb_device newTextureWithDescriptor:desc], b = [mb_device newTextureWithDescriptor:desc];
    if (!a || !b) {
        puts("No Metal device: the scene's copies not checked");
        return;
    }
    cvar_t overdraw = { .integer = 0 };
    r_metalMeasureOverdraw = &overdraw;
    mb_width = mb_height = 4;
    mb_cmd = (id)[TestPass new];
    mb_sceneColor = a;
    mb_sceneColorOther = b;
    // without its pipeline every scene loads the last picture
    mb_sceneColorValid = qtrue;
    assert(scenePass(qtrue, qfalse) == (LOADED | STORED) && passColor.texture == a && mb_sceneColor == a);
    mb_underlayPipeline = (id)[NSObject new];
    mb_sceneColorValid = qfalse;
    // First frame clears and stores persistently (no unseen-scene rollback).
    assert(scenePass(qtrue, qfalse) == (CLEARED | STORED) && passColor.texture == b && mb_sceneColor == b && mb_sceneColorValid);
    // Every world pass renders into the other copy with underlay and promotes persistently.
    assert(scenePass(qtrue, qfalse) == STORED && passColor.texture == a && passUnder == b && mb_sceneColor == a && mb_sceneColorValid);
    assert(scenePass(qtrue, qfalse) == STORED && passColor.texture == b && passUnder == a && mb_sceneColor == b && mb_sceneColorValid);
    // A frame without a world view continues in the current scene target.
    assert(scenePass(qfalse, qfalse) == (LOADED | STORED) && passColor.texture == b && mb_sceneColor == b);
    // Interrupted pass continues in the same copy even if a second world view follows.
    assert(scenePass(qtrue, qtrue) == STORED && passUnder == b && mb_sceneColor == a);
    assert(scenePass(qtrue, qfalse) == (LOADED | STORED) && passColor.texture == a && mb_sceneColor == a && mb_sceneColorOther == b);
    // Explicit color clear discards previous contents.
    mb_pendingClear = MB_COLOR_BUFFER_BIT;
    assert(scenePass(qtrue, qfalse) == (CLEARED | STORED) && !mb_pendingClear && mb_sceneColor == b);
    // Temporal effects own their scene transitions.
    mb_temporalEffects = MB_TEMPORAL_AO;
    assert(scenePass(qtrue, qfalse) == (LOADED | STORED) && passColor.texture == b && mb_sceneColor == b);
    mb_temporalEffects = 0;

    // Memoryless depth (isolated fresh-fence test): first pass does NOT wait on an un-updated fence; second pass waits.
    mb_sceneDepth = nil;
    mb_sceneFence = nil;
    mb_sceneFenceArmed = mb_sceneFenceUpdated = qfalse;
    mb_depthTiles = mb_depthMemory = qfalse;
    assert(MB_DepthTarget(qfalse) && mb_depthTiles && mb_sceneDepth.storageMode == MTLStorageModeMemoryless);
    assert(mb_sceneFence && !mb_sceneFenceArmed && !mb_sceneFenceUpdated);
    scenePass(qtrue, qtrue);
    assert(passWaits == 0 && passUpdates == 1 && mb_sceneFenceUpdated);
    assert(passDepth == mb_sceneDepth && passDepthLoaded == MTLLoadActionClear && passDepthStored == MTLStoreActionDontCare && !mb_depthValid);
    scenePass(qfalse, qfalse);
    assert(passWaits == 1 && passUpdates == 1);

    // B7: Enabling r_measureOverdraw selects private depth BEFORE frame 1 starts, succeeds on frame 1,
    // and returns to memoryless depth once disabled.
    overdraw.integer = 1;
    mb_framePassed = qfalse;
    assert(scenePass(qtrue, qtrue) == STORED);
    assert(!mb_depthTiles && passWaits == 0 && passUpdates == 0 && passDepth == mb_sceneDepth
        && mb_sceneDepth.storageMode == MTLStorageModePrivate && passDepthStored == MTLStoreActionStore
        && passStencilStored == MTLStoreActionStore && mb_depthValid && mb_stencilValid);
    assert(mbReadPixelsAsync(0, 0, 4, 4, MB_STENCIL_INDEX, noPixels, NULL) && blitSource == mb_sceneDepth && mb_numReadbacks == 1);
    while (mb_numReadbacks) {
        mbReadback_t *r = &mb_readbacks[--mb_numReadbacks];
        CFRelease(r->buffer);
        CFRelease(r->command);
    }
    mb_worldView = mb_framePassed = qfalse;
    mb_depthValid = mb_stencilValid = qfalse;
    overdraw.integer = 0;
    scenePass(qfalse, qfalse);
    assert(mb_depthTiles && mb_sceneDepth.storageMode == MTLStorageModeMemoryless);

    // B7 + DoF: readable depth + memoryless mb_sceneDepthOther normally (no stencil blit).
    mb_temporalOn = qtrue;
    assert(MB_DepthTarget(qtrue) && !mb_depthTiles && mb_sceneDepth.storageMode == MTLStorageModePrivate && (mb_sceneDepth.usage & MTLTextureUsageShaderRead));
    mb_sceneDepthOther = MB_NewDepth(MTLTextureUsageRenderTarget, MTLStorageModeMemoryless, @"rest");
    scenePass(qfalse, qtrue);
    assert(passDepthStored == MTLStoreActionStore && mb_depthValid);
    blitCopySrc = blitCopyDst = nil;
    const id<MTLTexture> depth = MB_LeaveDepth();
    assert(depth == mb_sceneDepth && !mb_depthValid && !mb_stencilValid && !blitCopySrc && !blitCopyDst);
    for (int i = 0; i < 2; ++i) {
        scenePass(qfalse, qtrue);
        assert(passDepth == mb_sceneDepthOther && passDepthLoaded == MTLLoadActionClear
            && passStencilLoaded == MTLLoadActionClear && passDepthStored == MTLStoreActionDontCare && !mb_depthValid);
    }
    // Overdraw with DoF: MB_LeaveDepth promotes mb_sceneDepthOther to private, blits world stencil from mb_sceneDepth
    // to mb_sceneDepthOther so 2D HUD accumulates on top, and stencil readback reads mb_sceneDepthOther.
    overdraw.integer = 1;
    mb_temporalPass = qtrue;
    mb_depthLeft = qfalse;
    assert(MB_BeginPass());
    mbTemporalEndScene(NULL);
    assert(passStencilStored == MTLStoreActionStore && mb_stencilValid && !mb_depthValid);
    blitCopySrc = blitCopyDst = nil;
    MB_LeaveDepth();
    assert(mb_sceneDepthOther.storageMode == MTLStorageModePrivate && blitCopySrc == mb_sceneDepth
        && blitCopyDst == mb_sceneDepthOther && mb_stencilValid && !mb_depthValid);
    assert(MB_BeginPass() && passDepth == mb_sceneDepthOther && passDepthLoaded == MTLLoadActionClear
        && passStencilLoaded == MTLLoadActionLoad);
    blitSource = nil;
    assert(mbReadPixelsAsync(0, 0, 4, 4, MB_STENCIL_INDEX, noPixels, NULL) && blitSource == mb_sceneDepthOther && mb_numReadbacks == 1);
    assert(passDepthStored == MTLStoreActionStore && passStencilStored == MTLStoreActionStore);
    while (mb_numReadbacks) {
        mbReadback_t *r = &mb_readbacks[--mb_numReadbacks];
        CFRelease(r->buffer);
        CFRelease(r->command);
    }
    mb_depthLeft = mb_temporalOn = mb_temporalEnded = qfalse;
    overdraw.integer = 0;
    blitSource = blitCopySrc = blitCopyDst = nil;
    // The scene's other copy is optional: without it, world passes fall back to MTLLoadActionLoad.
    assert(!MB_SceneOther(qfalse) && !mb_sceneColorOther);
    mb_worldView = qtrue;
    assert(MB_BeginPass() && passColor.texture == mb_sceneColor && passColor.loadAction == MTLLoadActionLoad);
    MB_EndPass(qfalse);
    mb_worldView = mb_framePassed = qfalse;
    assert(MB_SceneOther(qtrue) && mb_sceneColorOther);

    mb_sceneDepth = mb_sceneDepthOther = nil;
    mb_sceneFence = nil;
    mb_sceneFenceArmed = mb_sceneFenceUpdated = qfalse;
    mb_width = mb_height = 0;
    mb_cmd = nil;
    mb_device = nil;
    mb_underlayPipeline = nil;
    mb_sceneColor = mb_sceneColorOther = nil;
    mb_sceneColorValid = mb_depthValid = mb_stencilValid = qfalse;
    r_metalMeasureOverdraw = NULL;
    puts("The scene's copies and overdraw stencil preservation passed");
}

@interface TestThree : NSObject
@end
@implementation TestThree
- (NSUInteger)maximumDrawableCount { return 3; }
@end

static void checkSpacing(void) {
    const uint64_t second = MB_HostTicks(1.0);
    cvar_t demo = { 0 };
    CAMetalLayer *savedLayer = mb_layer;
    r_metalTimedemo = &demo;
    MB_InitTiming();
    // mbSetDisplay records true refresh for ALL composited windows, while spacing applies only in 24..125 Hz.
    const double rates[] = { 15, 24, 60, 120, 125, 144, 240, 320 };
    for (size_t i = 0; i < ARRAY_LEN(rates); ++i) {
        mbSetDisplay(qtrue, qtrue, 1, 1.0 / rates[i]);
        assert(mb_windowed && mb_displayActive && mb_refresh > 0);
        assert(MB_SpacedWindow() == (i >= 1 && i <= 4));
    }
    // R17: switching between two different displays with the same 120 Hz refresh resets presentation state,
    // while toggling active alone preserves it.
    mbSetDisplay(qtrue, qtrue, 1, 1.0 / 120);
    mb_frameBusy = 1234;
    mb_frameInterval = 5678;
    mbSetDisplay(qtrue, qfalse, 1, 1.0 / 120);
    assert(!mb_displayActive && mb_frameBusy == 1234 && mb_frameInterval == 5678);
    mbSetDisplay(qtrue, qtrue, 2, 1.0 / 120);
    assert(mb_displayID == 2 && mb_displayActive && !mb_frameBusy && !mb_frameInterval);
    mbSetDisplay(qfalse, qtrue, 2, 1.0 / 120);
    assert(!mb_windowed && !mb_refresh && !MB_SpacedWindow());

    // 1/4-refresh spacing in an uncapped 2-drawable 24..125 Hz window: { hundredths since last present, hundredths a frame, early }
    mb_windowed = qtrue;
    mb_refresh = 100 * second;
    mb_spacingMinRefresh = 8 * second;
    mb_spacingMaxRefresh = 200 * second;
    mb_latePresent = qtrue;
    mb_framesInFlight = 4;
    mb_capPeriodUs = 0;
    const int cases[][3] = { { 10, 16, 1 }, { 25, 20, 1 }, { 27, 20, 0 }, { 29, 16, 0 }, { 25, 28, 1 }, { 1, 31, 0 } };
    for (size_t i = 0; i < ARRAY_LEN(cases); ++i) {
        mb_frameInterval = cases[i][1] * second;
        mb_lastPresent = mach_absolute_time() - cases[i][0] * second;
        assert(MB_PresentEarly() == cases[i][2]);
        mb_readyDrawable = (id)mb_layer;
        mb_acquireRequest = dispatch_semaphore_create(0);
        id<CAMetalDrawable> taken = MB_TakeDrawable();
        assert((!taken) == cases[i][2] && (!mb_readyDrawable) == (!cases[i][2]));
        if (cases[i][2]) {
            assert(!postLate());
        }
        assert(cases[i][2] || mach_absolute_time() - mb_lastPresent < second);
        mb_readyDrawable = nil;
    }
    // B5 exclusions: capped play, timedemo, and 3-drawable layers bypass windowed spacing.
    mb_frameInterval = 16 * second;
    mb_lastPresent = mach_absolute_time() - 10 * second;
    assert(MB_PresentEarly());
    mb_capPeriodUs = 2000;
    assert(!MB_PresentEarly());
    mb_capPeriodUs = 0;
    demo.integer = 1;
    assert(!MB_PresentEarly());
    demo.integer = 0;
    mb_layer = (id)[TestThree new];
    assert(!MB_PresentEarly());
    mb_layer = savedLayer;
    // concurrent late present (mb_lastPresent >= now) must treat as early (no unsigned underflow); last == 0 never holds back
    mb_lastPresent = 0;
    assert(!MB_PresentEarly());
    mb_lastPresent = mach_absolute_time() + second;
    assert(MB_PresentEarly());

    mb_msec = 0;
    MB_InitTiming();
    // uncapped window late presents only from 5 ms or half a refresh on; real caps always allow late offers
    static const int lateCases[][3] = { { 60, 4900, 0 }, { 60, 5100, 1 }, { 60, 8000, 1 }, { 120, 4100, 0 }, { 120, 4200, 1 }, { 320, 1500, 0 }, { 320, 2083, 1 } };
    for (size_t i = 0; i < ARRAY_LEN(lateCases); ++i) {
        mb_windowed = qtrue;
        mb_refresh = second / lateCases[i][0];
        mb_frameEnd = mach_absolute_time();
        mb_frameInterval = second / 1000000 * lateCases[i][1];
        mb_capPeriodUs = 0;
        mb_lastPresent = mach_absolute_time();
        assert(postLate() == lateCases[i][2] && (!mb_lateDeadline) == (!lateCases[i][2]));
        MB_CancelLatePresent();
        if (lateCases[i][1] > 2000) {
            mb_capPeriodUs = lateCases[i][1];
            assert(postLate() && mb_lateDeadline);
            MB_CancelLatePresent();
        }
    }
    mb_capPeriodUs = 0;
    mb_spareLateCmd = nil;
    created = 0;
    mb_windowed = qtrue;
    mb_frameInterval = 1;
    assert(!MB_FastPresent());
    demo.integer = 1;
    assert(MB_FastPresent()); // timedemo preserves windowed fast-present eligibility
    demo.integer = 0;
    mbSetDisplay(qfalse, qtrue, 0, 0);
    mb_frameInterval = 1;
    assert(MB_FastPresent() && !MB_PresentEarly());
    mb_acquireRequest = nil;
    mb_frameInterval = mb_lastPresent = 0;
    mb_heldBack = qfalse;
    r_metalTimedemo = NULL;
    puts("Spaced presents of a composited window passed");
}

@interface TestShown : NSObject
@property double presentedTime;
@end
@implementation TestShown
@end
static MTLDrawablePresentedHandler shownHandler;
@interface TestWatched : NSObject
@end
@implementation TestWatched
- (void)addPresentedHandler:(MTLDrawablePresentedHandler)handler { shownHandler = [handler copy]; }
@end

static double tickSeconds(uint64_t ticks) {
    return (double)MB_TicksNs(ticks) / 1e9;
}

static double shorten(void) {
    const double start = CACurrentMediaTime();
    MB_ShortenQueue();
    return CACurrentMediaTime() - start;
}

static void checkVsync(void) {
    const uint64_t second = MB_HostTicks(1);
    cvar_t demo = { 0 };
    CAMetalLayer *layer = mb_layer;
    MTLDrawablePresentedHandler handlers[4];
    TestShown *image = [TestShown new];
    r_metalTimedemo = &demo;
    MB_InitTiming();
    mb_layer = (id)[TestThree new];
    mb_windowed = qfalse;
    mb_refresh = 0;
    mb_frameStart = mb_resumed = 0;
    MB_ResetVsyncState(0);
    assert(shorten() < .01);
    const uint64_t t = mach_absolute_time() - 4 * second;
    static const int at[] = { 0, 20, 30, 40 };
    for (size_t i = 0; i < ARRAY_LEN(at); ++i) {
        MB_WatchVsync((id)[TestWatched new]);
        assert(mb_vsyncHanded - mb_vsyncDone == 1);
        image.presentedTime = tickSeconds(t + at[i] * second / 1000);
        shownHandler((id)image);
        assert(mb_vsyncHanded == mb_vsyncDone);
        if (i == 0) assert(!mb_vsyncPeriod && !mb_vsyncRough);
    }
    assert(llabs((int64_t)(mb_vsyncPeriod - second / 100)) < 3 && !mb_vsyncRough);
    for (int i = 0; i < 3; ++i) {
        MB_WatchVsync((id)[TestWatched new]);
        handlers[i] = shownHandler;
    }
    // Single deadline = min(50 ms, 3 * period) = 30 ms for 10 ms period.
    const double timedOut = shorten();
    assert(mb_vsyncHanded - mb_vsyncDone == 3 && timedOut > .025 && timedOut < .15);
    assert(mb_vsyncRough > mach_absolute_time() + second / 2 && shorten() < .01);
    mb_vsyncRough = 0;
    mb_vsyncWork = mb_vsyncPeriod * 3 / 2 + 1;
    assert(shorten() < .01);
    mb_vsyncWork = 0;
    // timedemo, inactive/hidden windows, and any composited window (including 320 Hz) skip fullscreen VSync shortening.
    demo.integer = 1;
    assert(shorten() < .01);
    demo.integer = 0;
    mb_displayActive = qfalse;
    assert(shorten() < .01);
    mb_displayActive = qtrue;
    mb_windowed = qtrue;
    mb_refresh = second / 320;
    assert(shorten() < .01);
    mb_windowed = qfalse;
    mb_refresh = 0;
    // Overdue or imminent cl_movefps deadline clamps MB_ShortenQueue without triggering 1 s hidden-window backoff.
    mbSetCmdDeadline(-1);
    assert(shorten() < .01 && !mb_vsyncRough);
    mbSetCmdDeadline(6000);
    const double cmdClamped = shorten();
    assert(cmdClamped > .003 && cmdClamped < .025 && !mb_vsyncRough);
    mbSetCmdDeadline(0);
    MTLDrawablePresentedHandler first = handlers[0], next = handlers[1];
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 10 * NSEC_PER_MSEC), dispatch_get_global_queue(0, 0), ^{
        first((id)[TestShown new]);
        TestShown *nextShown = [TestShown new];
        nextShown.presentedTime = tickSeconds(t + 60 * second / 1000);
        next((id)nextShown);
    });
    const double waited = shorten();
    assert(waited > .005 && waited < .15 && mb_vsyncHanded - mb_vsyncDone == 1);
    assert(mb_vsyncRough == MB_HostTicks(tickSeconds(t + 60 * second / 1000)) + second / 2);
    MB_WatchVsync((id)[TestWatched new]);
    shownHandler((id)[TestShown new]);
    assert(mb_vsyncHanded == mb_vsyncDone);

    // Out-of-order callbacks with non-zero timestamps must not regress mb_vsyncDone OR mb_vsyncLast (R3).
    MB_WatchVsync((id)[TestWatched new]);
    MTLDrawablePresentedHandler earlier = shownHandler;
    MB_WatchVsync((id)[TestWatched new]);
    MTLDrawablePresentedHandler later = shownHandler;
    TestShown *laterImg = [TestShown new], *earlierImg = [TestShown new];
    laterImg.presentedTime = tickSeconds(t + 100 * second / 1000);
    earlierImg.presentedTime = tickSeconds(t + 90 * second / 1000);
    later((id)laterImg);
    unsigned afterLaterDone = mb_vsyncDone;
    uint64_t afterLaterLast = mb_vsyncLast;
    earlier((id)earlierImg);
    assert(mb_vsyncDone == afterLaterDone && mb_vsyncLast == afterLaterLast);

    // B6/R2 TSan stress: real concurrent MB_ShortenQueue waiter + callbacks + alternating display IDs 1 & 2.
    dispatch_group_t grp = dispatch_group_create();
    for (int i = 0; i < 64; ++i) {
        if (i % 16 == 0) {
            mbSetDisplay(qfalse, qtrue, (unsigned)((i >> 4) & 1) + 1, 1.0 / 120);
            // Seed a short valid period so MB_ShortenQueue actually enters cond_timedwait during concurrent callbacks.
            MB_WatchVsync((id)[TestWatched new]);
            TestShown *s0 = [TestShown new], *s1 = [TestShown new];
            s0.presentedTime = tickSeconds(t + (200 + i * 10) * second / 1000);
            shownHandler((id)s0);
            MB_WatchVsync((id)[TestWatched new]);
            s1.presentedTime = tickSeconds(t + (200 + i * 10 + 8) * second / 1000);
            shownHandler((id)s1);
        }
        MB_WatchVsync((id)[TestWatched new]);
        MTLDrawablePresentedHandler cb0 = shownHandler;
        MB_WatchVsync((id)[TestWatched new]);
        MTLDrawablePresentedHandler cb1 = shownHandler;
        double ts0 = tickSeconds(t + (200 + i * 10 + 9) * second / 1000);
        double ts1 = tickSeconds(t + (200 + i * 10 + 10) * second / 1000);
        dispatch_group_async(grp, dispatch_get_global_queue(0, 0), ^{
            usleep(500);
            TestShown *a = [TestShown new], *b = [TestShown new];
            a.presentedTime = ts0;
            b.presentedTime = ts1;
            cb0((id)a);
            cb1((id)b);
        });
        MB_ShortenQueue();
    }
    dispatch_group_wait(grp, DISPATCH_TIME_FOREVER);
    // Display change resets VSync state cleanly and ignores stale callbacks from previous generations.
    mbSetDisplay(qfalse, qtrue, 3, 1.0 / 60);
    assert(!mb_vsyncPeriod && !mb_vsyncRough && !mb_vsyncLast && !mb_vsyncHanded && !mb_vsyncDone);
    handlers[2]((id)image);
    assert(!mb_vsyncDone && !mb_vsyncLast);
    mbSetDisplay(qfalse, qtrue, 0, 0);
    r_metalTimedemo = NULL;
    mb_layer = layer;
    puts("The short queue of vsync in fullscreen passed");
}

static void checkLateWindow(void) {
    // { windowed, refreshes/s, capPeriodUs, us a frame, expected late window us }
    // Fullscreen covers com_maxfps 500 (1995..2000 us) smoothly with 900 us; 320 Hz window @ cap 480 (2083 us) gets 83 us!
    static const int cases[][5] = {
        { 0, 0, 2000, 1995, 900 }, { 0, 0, 2000, 2000, 900 }, { 0, 0, 2084, 2083, 900 },
        { 0, 0, 0, 2900, 900 }, { 0, 0, 0, 3500, 1500 }, { 0, 0, 0, 8000, 6000 },
        { 1, 60, 2084, 2083, 83 }, { 1, 120, 2084, 2083, 83 }, { 1, 320, 2000, 2000, 0 },
        { 1, 320, 2084, 2083, 83 }, { 1, 320, 0, 3500, 1500 },
    };
    cvar_t demo = { 0 };
    r_metalTimedemo = &demo;
    mb_msec = 1000;
    mb_lateMargin = 2000;
    mb_fsLateFloor = 900;
    mb_windowWaited = 5000;
    mb_windowLateMax = 5000;
    mb_latePresent = qtrue;
    mb_framesInFlight = 4;
    mb_heldBack = qfalse;
    mb_lastPresent = UINT64_MAX;
    for (size_t i = 0; i < ARRAY_LEN(cases); ++i) {
        mb_windowed = cases[i][0] ? qtrue : qfalse;
        mb_refresh = cases[i][1] ? 1000000 / cases[i][1] : 0;
        mb_capPeriodUs = cases[i][2];
        mb_frameInterval = cases[i][3];
        assert(MB_LateWindow() == (uint64_t)cases[i][4]);
        mb_heldBack = qtrue;
        assert(!MB_LateWindow());
        mb_heldBack = qfalse;
    }
    // R9: timedemo bypasses new fullscreen floor and uncapped window suppression.
    demo.integer = 1;
    mb_windowed = qfalse;
    mb_capPeriodUs = 2000;
    mb_frameInterval = 2000;
    assert(MB_LateWindow() == 0);
    mb_frameInterval = 2083;
    assert(MB_LateWindow() == 83);
    demo.integer = 0;

    // MB_Waited threshold: 5 ms + mb_frameBusy; when VBlank-latched in fullscreen, drop the 0.9 ms floor
    mb_frameBusy = 300;
    mb_lastPresent = 1000;
    assert(!MB_Waited(500) && !MB_Waited(6300) && MB_Waited(6301));
    mb_windowed = qfalse;
    mb_refresh = 0;
    mb_frameBusy = 0;
    mb_capPeriodUs = 2000;
    mb_lastPresent = 1; // mach_absolute_time() - 1 >> 5 ms
    mb_frameInterval = 2000;
    assert(MB_LateWindow() == 0);
    mb_frameInterval = 2083;
    assert(MB_LateWindow() == 83);
    mb_lastPresent = 0;
    assert(!MB_Waited(10000));

    // R6: MB_PostLatePresent rechecks deadline before consuming a drawable that arrived during commit.
    mb_frameEnd = mach_absolute_time() - 10000;
    mb_readyDrawable = (id)mb_layer;
    assert(!MB_PostLatePresent(0, 100));
    assert(mb_readyDrawable == (id)mb_layer && mb_spareLateCmd != nil);
    mb_readyDrawable = nil;
    mb_spareLateCmd = nil;
    created = 0;

    mb_capPeriodUs = 0;
    mb_frameBusy = mb_lastPresent = mb_frameEnd = 0;
    mb_latePresent = mb_windowed = qfalse;
    mb_refresh = mb_frameInterval = 0;
    mb_msec = 0;
    MB_InitTiming();
    r_metalTimedemo = NULL;
    puts("How long a frame may be late passed");
}

@interface TestPacedCmd : NSObject
@property MTLCommandBufferStatus status;
@property CFTimeInterval GPUStartTime, GPUEndTime;
@end
@implementation TestPacedCmd
@end

@interface TestPacedEvent : NSObject
@property uint64_t signaledValue;
@end
@implementation TestPacedEvent
@end

static void checkPacing(void) {
    static const uint64_t cases[][5] = {
        { 100000, 100000, 12000, 400, 100000 + 12000 - 400 - 750 - 200 },
        { 104000, 100000, 12000, 400, 100000 + 12000 - 400 - 750 - 200 },
        { 110560, 100000, 12000, 400, 0 },
        { 120000, 100000, 12000, 400, 0 },
        { 100000, 100000, 1200, 1000, 0 },
        { 100000, 100000, 60000, 400, 0 },
        { 100000, 100000, 0, 400, 0 },
    };
    for (size_t i = 0; i < ARRAY_LEN(cases); ++i)
        assert(MB_PaceStart(cases[i][0], cases[i][1], cases[i][2], cases[i][3], 1000) == cases[i][4]);

    // B3/B4: MB_PaceQueue skips capped play, skips timedemo, actually paces when allowed,
    // clamps to sub-grid cl_movefps deadlines (4 ms), skips overdue deadlines (-1), and wakes early if GPU finishes.
    MB_InitTiming();
    cvar_t demo = { 0 };
    r_metalTimedemo = &demo;
    TestPacedEvent *ev = [TestPacedEvent new];
    TestPacedCmd *prev = [TestPacedCmd new], *last = [TestPacedCmd new];
    prev.status = last.status = MTLCommandBufferStatusCompleted;
    prev.GPUStartTime = 1.000; prev.GPUEndTime = 1.010;
    last.GPUStartTime = 1.010; last.GPUEndTime = 1.022; // 12 ms GPU work
    mb_frameEvent = (id)ev;
    mb_framesInFlight = 4;
    mb_vsync = qfalse;
    mb_frameInterval = 12 * mb_msec;
    mb_cpuTime = mb_msec;
    mb_submitted[1] = (id)prev; // (4 - 3) & 3
    mb_submitted[2] = (id)last; // (4 - 2) & 3
    uint64_t pacedBefore = mb_statPaced;

    mb_capPeriodUs = 4000; // capped: must NOT pace
    MB_PaceQueue(4, qtrue);
    assert(mb_statPaced == pacedBefore);
    mb_capPeriodUs = 0;

    demo.integer = 1; // timedemo: must NOT pace
    MB_PaceQueue(4, qtrue);
    assert(mb_statPaced == pacedBefore);
    demo.integer = 0;

    // 1000 fps stock-mode frame (1.05 ms interval) or non-GPU-bound slow frame (0.5 ms GPU in 12 ms frame): must NOT pace.
    mb_frameInterval = mb_msec + mb_msec / 20;
    MB_PaceQueue(4, qtrue);
    assert(mb_statPaced == pacedBefore);
    mb_frameInterval = 12 * mb_msec;
    last.GPUEndTime = 1.0105; // 0.5 ms GPU work
    MB_PaceQueue(4, qtrue);
    assert(mb_statPaced == pacedBefore);
    last.GPUEndTime = 1.022;

    // Overdue cl_movefps deadline (-1 -> mb_cmdDeadline == 1): must skip immediately.
    mbSetCmdDeadline(-1);
    assert(mb_cmdDeadline == 1);
    double t0 = CACurrentMediaTime();
    MB_PaceQueue(4, qtrue);
    assert(mb_statPaced == pacedBefore && CACurrentMediaTime() - t0 < .002);

    // Imminent cl_movefps deadline (100 us away): must NOT sleep past it.
    mbSetCmdDeadline(100);
    MB_PaceQueue(4, qtrue);
    assert(mb_statPaced == pacedBefore);

    // Sub-grid fire/jump cl_movefps deadline (4 ms away while GPU wants ~10 ms): wakes near 3.75 ms.
    mbSetCmdDeadline(4000);
    t0 = CACurrentMediaTime();
    MB_PaceQueue(4, qtrue);
    double subWait = CACurrentMediaTime() - t0;
    assert(mb_statPaced == pacedBefore + 1 && subWait > .0025 && subWait < .0075);
    mbSetCmdDeadline(0);

    // Positive pacing wait with no command deadline (~10 ms target): sleeps ~10 ms and increments mb_statPaced.
    t0 = CACurrentMediaTime();
    MB_PaceQueue(4, qtrue);
    double fullWait = CACurrentMediaTime() - t0;
    assert(mb_statPaced == pacedBefore + 2 && fullWait > .007 && fullWait < .025);

    // Early GPU completion wakes MB_PaceQueue within ~1-2 ms instead of sleeping the full 10 ms.
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 3 * NSEC_PER_MSEC), dispatch_get_global_queue(0, 0), ^{
        ev.signaledValue = 4;
    });
    t0 = CACurrentMediaTime();
    MB_PaceQueue(4, qtrue);
    double earlyWake = CACurrentMediaTime() - t0;
    assert(mb_statPaced == pacedBefore + 3 && earlyWake > .002 && earlyWake < .007);
    ev.signaledValue = 0;

    mb_submitted[1] = mb_submitted[2] = nil;
    mb_frameEvent = nil;
    mb_frameInterval = mb_cpuTime = 0;
    r_metalTimedemo = NULL;
    puts("Frame starts paced to the GPU passed");
}

static void checkUnavailable(void) {
    // Without a late command, keep a drawable that arrived during scene commit.
    mb_latePresent = qtrue;
    mb_frameInterval = UINT64_MAX / 2;
    mb_readyDrawable = (id)mb_layer;
    assert(!mb_queue && !postLate());
    assert(mb_readyDrawable && !mb_lateCmd);
    mb_readyDrawable = nil;

    // First-frame acquisition can fail. A missing prefetch on the next frame
    // must not cause a duplicate blocking request before submission.
    mb_vsync = qtrue;
    failFetches = 2;
    assert(!MB_TakeDrawable() && requests == 1);
    mb_statFrames = 1;
    assert(!MB_TakeDrawable() && requests == 1);
    mb_statFrames = 0;

    // The worker retries immediate failures and recovers without a new request.
    failFetches = 3;
    releaseDrawable = dispatch_semaphore_create(0);
    int next = requests + failFetches + 1;
    assert(MB_StartDrawableAcquisition());
    waitFor(&requests, next);
    dispatch_semaphore_signal(releaseDrawable);
    for (int n = 0; !MB_TakeDrawable(); n++) {
        assert(n < 50000);
        usleep(10);
    }
    MB_StopDrawableAcquisition();
    puts("Unavailable drawable, missing late command and stale statistics checks passed");
}

static void checkShortFrames(void) {
    mb_frameSerial = 4;
    mb_frameEnd = mach_absolute_time();
    mb_lateMargin = 1800;
    mb_frameInterval = 600;
    mb_latePresent = qtrue;
    for (int n = 1; n < 4; ++n) {
        mb_framesInFlight = n;
        assert(!postLate());
    }
    mb_framesInFlight = 4;
    mb_latePresent = qfalse;
    assert(!postLate());
    mb_latePresent = qtrue;
    mb_frameInterval = 601;
    assert(!postLate());
    mb_frameInterval = 600;
    mb_hadDrawable[3] = qtrue;
    assert(!postLate());
    mb_hadDrawable[3] = qfalse;
    assert(postLate());
    assert(mb_lateDeadline == mb_frameEnd + 600);
    MB_CancelLatePresent();
    assert(!mb_lateCmd && !mb_lateDeadline && committed == enqueued);
    assert(mb_spareLateCmd && created == 1 && enqueued == 0);
    // At and below a quarter millisecond the next scene gets the drawable.
    mb_frameInterval = 225;
    assert(MB_FastPresent() && !postLate());
    mb_frameInterval = 224;
    assert(MB_FastPresent() && !postLate());
    const uint64_t intervals[] = { 226, 600 };
    for (int i = 0; i < 2; ++i) {
        mb_frameInterval = intervals[i];
        assert(!MB_FastPresent() && postLate());
        assert(mb_lateDeadline == mb_frameEnd + intervals[i]);
        mbViewInput();
        assert(mb_spareLateCmd && created == 1 && !mb_lateDeadline && !mb_lateCmd);
        mbViewInput(); // nothing left to claim
        assert(!enqueued && !committed);
    }
    for (int i = 0; i < 1000; ++i) {
        assert(postLate());
        MB_CancelLatePresent();
    }
    assert(created == 1 && !enqueued && !committed);
    mb_frameEnd = mach_absolute_time();
    mb_readyDrawable = (id)mb_layer;
    mb_acquireRequest = dispatch_semaphore_create(0);
    assert(postLate());
    assert(!mb_readyDrawable && !mb_spareLateCmd);
    assert(created == 1 && enqueued == 1 && committed == 1 && presented == 1);
    // Use a long synthetic interval so scheduler jitter cannot expire the test.
    mb_lateMargin = 8000000000ull;
    mb_frameInterval = mb_lateMargin / 8;
    mb_frameEnd = mach_absolute_time();
    mbViewInput();
    assert(!MB_TakeDrawable() && MB_RecentView());
    assert(postLate());
    assert(mb_lateDeadline == mb_frameEnd + mb_frameInterval / 3);
    mbViewInput();
    assert(!mb_lateDeadline && !mb_lateCmd && mb_spareLateCmd);
    assert(committed == enqueued && enqueued == 1);

    // A miss must not erase the input on the next frame without motion.
    mb_viewMoved = qfalse;
    mb_frameEnd += mb_frameInterval;
    mb_readyDrawable = (id)mb_layer;
    mb_readySince = mach_absolute_time();
    assert(MB_TakeDrawable() && !mb_readyDrawable && !MB_RecentView());

    // Expired motion must not prevent the normal one-frame deferral.
    mbViewInput();
    assert(!MB_TakeDrawable() && MB_RecentView());
    mb_viewMoved = qfalse;
    mb_frameEnd += mb_lateMargin / 4 - 1;
    assert(MB_RecentView());
    mb_frameEnd++;
    assert(!MB_RecentView() && !postLate());
    mb_readyDrawable = (id)mb_layer;
    mb_readySince = mach_absolute_time();
    assert(!MB_TakeDrawable() && mb_readyDrawable && !mb_readySince);
    assert(!postLate());
    assert(MB_TakeDrawable() && !mb_readyDrawable);
    mb_readyDrawable = (id)mb_layer;
    mb_readySince = mach_absolute_time();
    mbViewInput();
    assert(MB_TakeDrawable() && !mb_readyDrawable);
    mb_viewMoved = qfalse;
    mb_readyDrawable = (id)mb_layer;
    mb_readySince = mach_absolute_time() - mb_frameInterval;
    assert(MB_TakeDrawable() && !mb_readyDrawable);
    mb_framesInFlight = 2;
    mb_readyDrawable = (id)mb_layer;
    mb_readySince = mach_absolute_time();
    assert(MB_TakeDrawable() && !mb_readyDrawable);
    mb_framesInFlight = 4;
    mb_latePresent = qfalse;
    mb_readyDrawable = (id)mb_layer;
    mb_readySince = mach_absolute_time();
    assert(MB_TakeDrawable() && !mb_readyDrawable);
    mb_latePresent = qtrue;
    mb_acquireRequest = nil;
    mb_framesInFlight = 2;
    mb_frameSerial = 1;
    mb_frameInterval = mb_frameEnd = 0;
    mb_msec = 0;
    MB_InitTiming();
    puts("Short-frame presentation eligibility and cancellation passed");
}

@interface TestDLUpdate : NSObject
@property(strong) id drawable;
@property CFTimeInterval targetTimestamp;
@end
@implementation TestDLUpdate
@end

static void checkDisplayLink(void) {
    MBDisplayLinkDelegate *delegate = [[MBDisplayLinkDelegate alloc] init];
    CAMetalDisplayLink *fakeLink = (CAMetalDisplayLink *)[NSObject new];
    id fakeDrawable = [NSObject new];
    cvar_t dlCvar = { .integer = 1 };
    int reqBefore = requests;

    MB_InitTiming();
    r_metalLowLatencyVsync = &dlCvar;
    mb_vsync = qtrue;
    mb_windowed = qfalse;
    mb_displayActive = qtrue;
    mb_displayVisible = qtrue;
    pthread_mutex_lock( &mb_dlLock );
    mb_dlVisible = qtrue;
    mb_dlDrawable = nil;
    mb_dlTargetTS = 0.0;
    pthread_mutex_unlock( &mb_dlLock );
    mb_displayLinkOn = qtrue;
    mb_nextDrawable = nil;
    mb_nextDrawableTS = 0.0;
    mb_statDlWaits = 0;
    mb_statDlTimeouts = 0;

    // 1. Pre-filled updates claimed over many frames must not leak wakeups or busy-spin later.
    for (int i = 0; i < 64; i++) {
        TestDLUpdate *upd = [TestDLUpdate new];
        upd.drawable = fakeDrawable;
        upd.targetTimestamp = CACurrentMediaTime() + 0.001;
        [delegate metalDisplayLink:fakeLink needsUpdate:(id)upd];
        MB_DisplayLinkWait();
        assert(mb_nextDrawable == fakeDrawable);
        mb_nextDrawable = nil;
        mb_nextDrawableTS = 0.0;
    }
    assert(mb_statDlWaits == 64 && mb_statDlTimeouts == 0 && requests == reqBefore);

    // 2. Background thread delivery with future targetTimestamp wakes MB_DisplayLinkWait and sleeps JIT.
    dispatch_queue_t q = dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0);
    dispatch_async(q, ^{
        usleep(2000);
        TestDLUpdate *upd = [TestDLUpdate new];
        upd.drawable = fakeDrawable;
        upd.targetTimestamp = CACurrentMediaTime() + 0.012;
        [delegate metalDisplayLink:fakeLink needsUpdate:(id)upd];
    });
    uint64_t t0 = mach_absolute_time();
    MB_DisplayLinkWait();
    uint64_t elapsedMs = (mach_absolute_time() - t0) / mb_msec;
    assert(mb_nextDrawable == fakeDrawable && mb_statDlWaits == 65 && mb_statDlTimeouts == 0);
    assert(elapsedMs >= 5 && elapsedMs < 40);
    mb_nextDrawable = nil;
    mb_nextDrawableTS = 0.0;

    // 3. Expired targetTimestamp is discarded; MB_TakeDrawable drops expired prefetched drawables
    // and reacquires a fresh display-link update so low com_maxfps / slow frames never freeze output.
    {
        TestDLUpdate *upd = [TestDLUpdate new];
        upd.drawable = fakeDrawable;
        upd.targetTimestamp = CACurrentMediaTime() - 0.005;
        [delegate metalDisplayLink:fakeLink needsUpdate:(id)upd];
        mbSetCmdDeadline(1); // overdue: must not block waiting for a new update
        MB_DisplayLinkWait();
        assert(mb_nextDrawable == nil && mb_statDlTimeouts == 0 && requests == reqBefore);
        mb_cmdDeadline = 0;
    }
    {
        id<CAMetalDrawable> freshDrawable = (id)[NSObject new];
        TestDLUpdate *upd = [TestDLUpdate new];
        upd.drawable = freshDrawable;
        upd.targetTimestamp = CACurrentMediaTime() + 0.050;
        [delegate metalDisplayLink:fakeLink needsUpdate:(id)upd];
        mb_nextDrawable = fakeDrawable;
        mb_nextDrawableTS = CACurrentMediaTime() - 0.005;
        mb_statFrames = 1;
        assert(MB_TakeDrawable() == freshDrawable && mb_nextDrawable == nil && mb_nextDrawableTS == 0.0);
        // When expired and overdue with no replacement queued, drops cleanly without blocking.
        mb_nextDrawable = fakeDrawable;
        mb_nextDrawableTS = CACurrentMediaTime() - 0.005;
        mbSetCmdDeadline(-1);
        assert(MB_TakeDrawable() == nil && mb_nextDrawable == nil && mb_nextDrawableTS == 0.0);
        mb_cmdDeadline = 0;
        mb_statFrames = 0;
    }

    // 4. Overdue usercmd deadline clamps MB_DisplayLinkWait without counting a DisplayLink timeout.
    mbSetCmdDeadline(-1);
    t0 = mach_absolute_time();
    MB_DisplayLinkWait();
    elapsedMs = (mach_absolute_time() - t0) / mb_msec;
    assert(mb_nextDrawable == nil && elapsedMs < 10 && mb_statDlTimeouts == 0 && requests == reqBefore);
    mb_cmdDeadline = 0;

    // 5. Timeout while CAMetalDisplayLink is attached must NOT call [mb_layer nextDrawable].
    t0 = mach_absolute_time();
    MB_DisplayLinkWait();
    elapsedMs = (mach_absolute_time() - t0) / mb_msec;
    assert(mb_nextDrawable == nil && mb_statDlTimeouts == 1 && requests == reqBefore);
    assert(elapsedMs >= 40 && elapsedMs < 200);

    // 6. Visible-but-unfocused window keeps receiving DisplayLink drawables (unlike occluded/minimized).
    mbSetVisible(qtrue);
    mbSetDisplay(qfalse, qfalse, 0, 1.0 / 60.0);
    {
        TestDLUpdate *upd = [TestDLUpdate new];
        upd.drawable = fakeDrawable;
        upd.targetTimestamp = CACurrentMediaTime() + 0.001;
        [delegate metalDisplayLink:fakeLink needsUpdate:(id)upd];
        MB_DisplayLinkWait();
        assert(mb_nextDrawable == fakeDrawable);
        mb_nextDrawable = nil;
        mb_nextDrawableTS = 0.0;
    }

    // 7. Becoming occluded/minimized drops any buffered drawable and short-circuits immediately.
    {
        TestDLUpdate *upd = [TestDLUpdate new];
        upd.drawable = fakeDrawable;
        upd.targetTimestamp = CACurrentMediaTime() + 0.010;
        [delegate metalDisplayLink:fakeLink needsUpdate:(id)upd];
    }
    mbSetVisible(qfalse);
    t0 = mach_absolute_time();
    MB_DisplayLinkWait();
    elapsedMs = (mach_absolute_time() - t0) / mb_msec;
    assert(mb_nextDrawable == nil && elapsedMs < 10 && requests == reqBefore && mb_statDlTimeouts == 1);

    // Restore clean state for subsequent tests.
    mb_displayLinkOn = qfalse;
    mb_vsync = qfalse;
    r_metalLowLatencyVsync = NULL;
    mbSetVisible(qtrue);
    mbSetDisplay(qfalse, qtrue, 0, 0.0);
    puts("CAMetalDisplayLink handoff, deadline clamp, focus/occlusion and timeout contract passed");
}

int main(void) {
    @autoreleasepool {
        mb_layer = (id)[TestLayer new];
        r_metalPresentStats = &stats;
        r_metalLatePresent = &late;
        late.integer = 1;
        r_metalWakeGPU = &late;
        checkStatsRestart();
        checkScenes();
        checkUnavailable();
        mb_queue = (id)[TestQueue new];
        checkSpacing();
        checkVsync();
        checkLateWindow();
        checkPacing();
        checkShortFrames();
        checkDisplayLink();
        for (int cycle = 0; cycle < 20; cycle++) {
            int next = requests + 1, shown = mb_statTracked;
            releaseDrawable = dispatch_semaphore_create(0);
            assert(MB_StartDrawableAcquisition());
            waitFor(&requests, next);
            assert(!postLate()); // no interval yet
            mb_frameInterval = UINT64_MAX / 2;
            stats.integer = 1;
            assert(postLate());
            stats.integer = 0;
            // A live reservation can still present. Leave it to the drawable thread.
            mbViewInput(); // a slow frame retains its offer
            assert(mb_lateCmd && committed == enqueued);
            mb_lastSubmit = 0;
            mbWakeGPU();
            assert(wakes == cycle * 2 + 1);
            dispatch_semaphore_signal(releaseDrawable);
            waitFor(&requests, ++next);
            MB_CancelLatePresent();
            assert(mb_statTracked == shown + 1); // snapshot, even if toggled while waiting
            assert(committed == enqueued);

            // A short offer is already claimed. Stretch the clock in this
            // test so the deadline cannot race the synthetic drawable.
            const uint64_t margin = mb_lateMargin;
            mb_lateMargin = 1ull << 40;
            mb_frameInterval = mb_lateMargin / 4;
            mb_frameEnd = mach_absolute_time();
            mb_framesInFlight = 4;
            int before = presented;
            assert(postLate());
            dispatch_semaphore_signal(releaseDrawable);
            waitFor(&requests, ++next);
            assert(mb_lateDeadline && !mb_lateCmd && !mb_lateScene);
            mbViewInput();
            assert(!mb_lateDeadline && !mb_spareLateCmd && presented == before + 1);
            assert(enqueued == committed && committed == presented);
            mb_framesInFlight = 2;
            mb_lateMargin = margin;
            mb_frameEnd = 0;

            // Miss the deadline. The next frame must get the drawable.
            mb_frameInterval = mb_lateMargin + 1;
            assert(postLate());
            dispatch_semaphore_signal(releaseDrawable);
            while (!MB_TakeDrawable()) sched_yield();
            waitFor(&requests, ++next);
            assert(committed == enqueued);
            assert(!mb_spareLateCmd);
            mb_lastSubmit = 0;
            mbWakeGPU();
            assert(wakes == cycle * 2 + 2 && committed == enqueued);
            MB_CancelLatePresent(); // subsequent frame submission must be a no-op
            mb_frameInterval = UINT64_MAX / 2;

            for (int i = 0; i < 250; i++) {
                assert(postLate());
                dispatch_semaphore_signal(releaseDrawable);
                if (i & 1) sched_yield();
                MB_CancelLatePresent();
                // If cancelled, take the drawable to start the next fetch.
                while (requests < next + 1) {
                    if (MB_TakeDrawable()) break;
                    sched_yield();
                }
                waitFor(&requests, ++next);
                assert(committed == enqueued);
            }
            assert(postLate()); // hidden window, shutdown cancels pending work
            MB_StopDrawableAcquisition();
            assert(committed == enqueued && !mb_lateCmd && !mb_lateScene && !mb_spareLateCmd);
        }
        assert(committed == presented && enqueued == committed);
        printf("%d enqueued, %d committed, %d presented\n", enqueued, committed, presented);
    }
}
