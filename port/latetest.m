// Exercise the real late-present queue and acquisition thread without a window or GPU.
// The layer can withhold a drawable indefinitely, return nil, or race a cancellation.
#import "../code/renderer_metal/tr_mtl.m"
#include <assert.h>
#include <unistd.h>

refimport_t ri;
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

static void checkUnavailable(void) {
    // Without a late command, keep a drawable that arrived during scene commit.
    mb_latePresent = qtrue;
    mb_frameInterval = UINT64_MAX / 2;
    mb_readyDrawable = (id)mb_layer;
    assert(!mb_queue && !MB_PostLatePresent(0));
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
        assert(!MB_PostLatePresent(0));
    }
    mb_framesInFlight = 4;
    mb_latePresent = qfalse;
    assert(!MB_PostLatePresent(0));
    mb_latePresent = qtrue;
    mb_frameInterval = 601;
    assert(!MB_PostLatePresent(0));
    mb_frameInterval = 600;
    mb_hadDrawable[3] = qtrue;
    assert(!MB_PostLatePresent(0));
    mb_hadDrawable[3] = qfalse;
    assert(MB_PostLatePresent(0));
    assert(mb_lateDeadline == mb_frameEnd + 600);
    MB_CancelLatePresent();
    assert(!mb_lateCmd && !mb_lateDeadline && committed == enqueued);
    assert(mb_spareLateCmd && created == 1 && enqueued == 0);
    // At and below a quarter millisecond the next scene gets the drawable.
    mb_frameInterval = 225;
    assert(MB_FastPresent() && !MB_PostLatePresent(0));
    mb_frameInterval = 224;
    assert(MB_FastPresent() && !MB_PostLatePresent(0));
    const uint64_t intervals[] = { 226, 600 };
    for (int i = 0; i < 2; ++i) {
        mb_frameInterval = intervals[i];
        assert(!MB_FastPresent() && MB_PostLatePresent(0));
        assert(mb_lateDeadline == mb_frameEnd + intervals[i]);
        mbViewInput();
        assert(mb_spareLateCmd && created == 1 && !mb_lateDeadline && !mb_lateCmd);
        mbViewInput(); // nothing left to claim
        assert(!enqueued && !committed);
    }
    for (int i = 0; i < 1000; ++i) {
        assert(MB_PostLatePresent(0));
        MB_CancelLatePresent();
    }
    assert(created == 1 && !enqueued && !committed);
    mb_readyDrawable = (id)mb_layer;
    mb_acquireRequest = dispatch_semaphore_create(0);
    assert(MB_PostLatePresent(0));
    assert(!mb_readyDrawable && !mb_spareLateCmd);
    assert(created == 1 && enqueued == 1 && committed == 1 && presented == 1);
    // Use a long synthetic interval so scheduler jitter cannot expire the test.
    mb_lateMargin = 8000000000ull;
    mb_frameInterval = mb_lateMargin / 8;
    mb_frameEnd = mach_absolute_time();
    mbViewInput();
    assert(!MB_TakeDrawable() && MB_RecentView());
    assert(MB_PostLatePresent(0));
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
    assert(!MB_RecentView() && !MB_PostLatePresent(0));
    mb_readyDrawable = (id)mb_layer;
    mb_readySince = mach_absolute_time();
    assert(!MB_TakeDrawable() && mb_readyDrawable && !mb_readySince);
    assert(!MB_PostLatePresent(0));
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
        checkUnavailable();
        mb_queue = (id)[TestQueue new];
        checkShortFrames();
        for (int cycle = 0; cycle < 20; cycle++) {
            int next = requests + 1, shown = mb_statTracked;
            releaseDrawable = dispatch_semaphore_create(0);
            assert(MB_StartDrawableAcquisition());
            waitFor(&requests, next);
            assert(!MB_PostLatePresent(0)); // no interval yet
            mb_frameInterval = UINT64_MAX / 2;
            stats.integer = 1;
            assert(MB_PostLatePresent(0));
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
            assert(MB_PostLatePresent(0));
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
            assert(MB_PostLatePresent(0));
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
                assert(MB_PostLatePresent(0));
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
            assert(MB_PostLatePresent(0)); // hidden window, shutdown cancels pending work
            MB_StopDrawableAcquisition();
            assert(committed == enqueued && !mb_lateCmd && !mb_lateScene && !mb_spareLateCmd);
        }
        assert(committed == presented && enqueued == committed);
        printf("%d enqueued, %d committed, %d presented\n", enqueued, committed, presented);
    }
}
