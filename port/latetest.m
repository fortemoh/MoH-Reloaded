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
    mb_frameInterval = mb_lateMargin = mb_frameEnd = 0;
    puts("Short-frame presentation eligibility and cancellation passed");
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
        checkShortFrames();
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
