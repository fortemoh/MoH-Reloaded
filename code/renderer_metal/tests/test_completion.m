// SPDX-License-Identifier: GPL-2.0-or-later
// Controlled command states. No real window, GPU, or two-second wait.
#import "../tr_mtl.m"
#include <assert.h>

static void logWarning(int level, const char *fmt, ...) {}
static Q_NO_RETURN void allocationFailed(int level, const char *fmt, ...)
{
    assert(level == ERR_FATAL && strstr(fmt, "frame ring"));
    @throw [NSException exceptionWithName:@"NoRing" reason:nil userInfo:nil];
}
refimport_t ri = {.Printf = logWarning, .Error = allocationFailed};

@interface TestCommand : NSObject
@property MTLCommandBufferStatus state;
@property int commits, polls;
@end

@implementation TestCommand
- (void)commit { self.commits++; }
- (MTLCommandBufferStatus)status {
    self.polls++;
    if (self.polls > 3 && self.state == MTLCommandBufferStatusScheduled)
        self.state = MTLCommandBufferStatusCompleted;
    return self.state;
}
- (NSError *)error { return [NSError errorWithDomain:@"test" code:1 userInfo:nil]; }
- (void *)contents {
    static byte rgba[] = {1, 2, 3, 4};
    assert(self.state == MTLCommandBufferStatusCompleted);
    return rgba;
}
@end

@interface TestEvent : NSObject
@property uint64_t signaledValue;
@property int waits;
@end

@implementation TestEvent
- (BOOL)waitUntilSignaledValue:(uint64_t)value timeoutMS:(uint64_t)ms {
    assert(ms == 2000);
    self.waits++;
    return NO;
}
@end

static int copies, failures;
static void delivered(byte *pixels, int w, int h, void *arg)
{
    if (pixels) {
        assert(w == 1 && h == 1 && !memcmp(pixels, "\1\2\3", 3));
        ++copies;
    } else {
        ++failures;
    }
}

static void queueCopy(TestCommand *cmd)
{
    mb_readbacks[mb_numReadbacks++] = (mbReadback_t){
        .command = (__bridge_retained void *)cmd, .buffer = (__bridge_retained void *)cmd,
        .width = 1, .height = 1, .format = MB_RGB, .done = delivered
    };
}

// The encoder keeps index 1 until a different draw or a clear replaces it.
@interface TestEncoder : NSObject
@property int uniforms, temporal;
@end
@implementation TestEncoder
- (void)setVertexBuffer:(id)buffer offset:(NSUInteger)offset atIndex:(NSUInteger)index {}
- (void)setVertexBytes:(const void *)bytes length:(NSUInteger)length atIndex:(NSUInteger)index {
    if (index == 1) {
        assert(length == sizeof(mb_vsu) && !memcmp(bytes, &mb_vsu, length));
        self.uniforms++;
    } else {
        assert(index == 3 && length == sizeof(mb_tvsu));
        self.temporal++;
    }
}
@end

static void checkVertexBindings(void)
{
    TestEncoder *encoder = [TestEncoder new];
    id<MTLBuffer> ring = (id)[NSObject new];
    mb_enc = (id)encoder;
    mb_staticBuffer = (id)[NSObject new];
    MB_InvalidateEncoderState();
    MB_BindVertices(mb_staticBuffer);
    mb_temporalPass = qtrue;
    MB_BindVertices(mb_staticBuffer);
    assert(encoder.uniforms == 1 && encoder.temporal == 1);
    mb_vsu.mvp[0] = 1;
    MB_BindVertices(mb_staticBuffer);
    mb_vsu.offset[2] = 16;
    MB_BindVertices(mb_staticBuffer);
    assert(encoder.uniforms == 3 && encoder.temporal == 1);
    MB_BindVertices(ring);
    MB_BindVertices(ring);
    MB_BindVertices(mb_staticBuffer);
    assert(encoder.uniforms == 6);
    MB_InvalidateEncoderState();
    MB_BindVertices(mb_staticBuffer);
    assert(encoder.uniforms == 7 && encoder.temporal == 2);
    mb_encStreams = nil;
    mb_staticBuffer = nil;
    mb_enc = nil;
    mb_temporalPass = qfalse;
    puts("Static, ring, temporal and new encoder bindings passed");
}


int main(void)
{
    @autoreleasepool {
        checkVertexBindings();
        @try {
            MB_NewRingBuffer(4096); // no device, must stop before a zero-length ring can be selected
            assert(0);
        } @catch (NSException *error) {
            assert([error.name isEqualToString:@"NoRing"]);
        }
        assert(!MB_InitFrameEvent()); // no device, allocation fails
        TestEvent *event = [TestEvent new];
        mb_frameEvent = (id)event;
        mb_framesInFlight = 2;
        mb_frameSlot = 0;
        mb_frameSerial = 2;

        TestCommand *copy = [TestCommand new];
        copy.state = MTLCommandBufferStatusScheduled;
        mb_submitted[1] = (id)copy;
        queueCopy(copy);
        MB_ProcessReadbacks(qfalse);
        assert(!copies && !failures && !event.waits);
        MB_DrainCommands();
        assert(copies == 1 && !failures && event.waits == 1 && event.signaledValue == 1);

        TestCommand *failed = [TestCommand new];
        failed.state = MTLCommandBufferStatusError;
        mb_submitted[0] = (id)failed;
        queueCopy(failed);
        MB_WaitFrame(2);
        assert(event.signaledValue == 2);
        MB_WaitFrame(2);
        assert(event.waits == 2);
        MB_ProcessReadbacks(qfalse);
        assert(copies == 1 && failures == 1 && !mb_numReadbacks);

        TestCommand *upload = [TestCommand new];
        upload.state = MTLCommandBufferStatusScheduled;
        mb_uploadCmd = (id)upload;
        MB_DrainCommands();
        assert(upload.commits == 1 && upload.state == MTLCommandBufferStatusCompleted);
        assert(!mb_submittedUploads[0]);
        puts("Event failure, delayed readback, failed final signal and upload-only drain passed");
    }
}
