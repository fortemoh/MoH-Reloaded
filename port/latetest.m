// Exercise the real late-present queue and acquisition thread without a window or GPU.
// The layer can withhold a drawable indefinitely, return nil, or race a cancellation.
#import "../code/renderer_metal/tr_mtl.m"
#include <assert.h>
#include <unistd.h>

refimport_t ri;
static _Atomic int enqueued, committed, presented, requests;
static dispatch_semaphore_t releaseDrawable;
static cvar_t stats, late;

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
@end

@interface TestLayer : NSObject
@end
@implementation TestLayer
- (BOOL)displaySyncEnabled { return NO; }
- (id)texture { return nil; }
- (void)addPresentedHandler:(id)block {}
- (id)nextDrawable {
    requests++;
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

int main(void) {
    @autoreleasepool {
        mb_queue = (id)[TestQueue new];
        mb_layer = (id)[TestLayer new];
        r_metalPresentStats = &stats;
        r_metalLatePresent = &late;
        late.integer = 1;
        for (int cycle = 0; cycle < 20; cycle++) {
            int next = requests + 1, shown = mb_statPresented;
            releaseDrawable = dispatch_semaphore_create(0);
            assert(MB_StartDrawableAcquisition());
            waitFor(&requests, next);
            assert(!MB_PostLatePresent(0)); // no interval yet
            mb_frameInterval = UINT64_MAX / 2;
            stats.integer = 1;
            assert(MB_PostLatePresent(0));
            stats.integer = 0;
            dispatch_semaphore_signal(releaseDrawable);
            waitFor(&requests, ++next);
            MB_CancelLatePresent();
            assert(mb_statPresented == shown + 1); // snapshot, even if toggled while waiting
            assert(committed == enqueued);

            // Miss the deadline. The next frame must get the drawable.
            mb_frameInterval = mb_lateMargin + 1;
            assert(MB_PostLatePresent(0));
            dispatch_semaphore_signal(releaseDrawable);
            while (!MB_TakeDrawable()) sched_yield();
            waitFor(&requests, ++next);
            assert(committed == enqueued - 1);
            MB_CancelLatePresent();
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
