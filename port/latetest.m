// Exercise the real late-present queue and acquisition thread without a window or GPU.
// The layer can withhold a drawable indefinitely, return nil, or race a cancellation.
#import "../code/renderer_metal/tr_mtl.m"
#include <assert.h>
#include <unistd.h>

refimport_t ri;
static _Atomic int enqueued, committed, presented, requests;
static dispatch_semaphore_t releaseDrawable;
static cvar_t stats, late;
static int wakes, pendingAtWake, failFetches;

@interface TestCommand : NSObject
@property(copy) NSString *label;
@end
@implementation TestCommand {
    _Atomic int commits;
}
- (void)enqueue { enqueued++; }
- (void)commit { assert(++commits == 1); committed++; }
- (id)renderCommandEncoderWithDescriptor:(id)pass { return nil; }
- (void)presentDrawable:(id)drawable { presented++; }
@end

@interface TestQueue : NSObject
@end
@implementation TestQueue
- (id)commandBuffer { return [TestCommand new]; }
- (id)commandBufferWithUnretainedReferences {
    // Check the queue before the wake blit is submitted.
    assert(enqueued - committed == pendingAtWake);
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
            pendingAtWake = 1;
            mb_lastSubmit = 0;
            mbWakeGPU();
            assert(wakes == cycle * 2 + 1);
            dispatch_semaphore_signal(releaseDrawable);
            waitFor(&requests, ++next);
            MB_CancelLatePresent();
            assert(mb_statTracked == shown + 1); // snapshot, even if toggled while waiting
            assert(committed == enqueued);

            // Miss the deadline. The next frame must get the drawable.
            mb_frameInterval = mb_lateMargin + 1;
            assert(MB_PostLatePresent(0));
            dispatch_semaphore_signal(releaseDrawable);
            while (!MB_TakeDrawable()) sched_yield();
            waitFor(&requests, ++next);
            assert(committed == enqueued - 1);
            pendingAtWake = 0;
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
            assert(committed == enqueued && !mb_lateCmd && !mb_lateScene);
        }
        printf("%d enqueued, %d committed, %d presented\n", enqueued, committed, presented);
    }
}
