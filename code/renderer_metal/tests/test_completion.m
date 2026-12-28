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
@property int commits, polls, waits;
@property CFTimeInterval GPUStartTime, GPUEndTime;
@end

@implementation TestCommand
- (void)commit { self.commits++; }
- (void)waitUntilCompleted { self.waits++; }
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
@property int uniforms, temporal, culls, fills, biases;
@property float bias;
@end
@implementation TestEncoder
- (void)setCullMode:(MTLCullMode)mode { self.culls++; }
- (void)setTriangleFillMode:(MTLTriangleFillMode)mode { self.fills++; }
- (void)setDepthBias:(float)bias slopeScale:(float)slope clamp:(float)clamp {
    self.biases++;
    self.bias = bias;
}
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

static void checkRaster(void)
{
    TestEncoder *encoder = [TestEncoder new];
    mb_enc = (id)encoder;
    mbPolygonMode(MB_FRONT, MB_FILL);
    MB_InvalidateEncoderState();
    MB_ApplyRaster();
    assert(encoder.culls == 1 && encoder.fills == 1 && encoder.biases == 1);

    mb_dirty = 0;
    mbEnable(MB_CULL_FACE);
    MB_ApplyRaster();
    assert(encoder.culls == 2 && encoder.fills == 1 && encoder.biases == 1);

    mb_dirty = 0;
    mbPolygonOffset(1, 2);
    mbEnable(MB_POLYGON_OFFSET_FILL);
    MB_ApplyRaster();
    assert(encoder.culls == 2 && encoder.fills == 1 && encoder.biases == 2 && encoder.bias == 2);
    mb_dirty = 0;
    mbPolygonMode(MB_FRONT, MB_LINE);
    MB_ApplyRaster();
    assert(!encoder.bias);
    mb_dirty = 0;
    mbPolygonMode(MB_FRONT, MB_FILL);
    MB_ApplyRaster();
    assert(encoder.culls == 2 && encoder.fills == 3 && encoder.biases == 4 && encoder.bias == 2);

    mb_dirty = 0;
    mbEnable(MB_ALPHA_TEST);
    assert(mb_dirty == MB_DIRTY_PIPELINE);
    mbAlphaFunc(MB_GREATER, 0.5f);
    assert(mb_dirty & MB_DIRTY_FSUNIFORMS);
    mb_enc = nil;
    puts("Independent cull, fill, polygon offset and alpha state passed");
}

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


// A stand-in for a grown ring. Force allocation during a reused pass.
@interface TestRing : NSObject
@property (copy) NSString *label;
@end
@implementation TestRing
- (id)newBufferWithLength:(NSUInteger)size options:(MTLResourceOptions)options {
    assert(size <= 2048);
    return [TestRing new];
}
- (NSUInteger)length { return 2048; }
- (void *)contents { static byte bytes[2048]; return bytes; }
@end

static void checkStreams(void)
{
    byte ring[2048];
    float positions[3][4] = {{0}, {0, 0, 7}};
    float uv[3][4] = {{1, 2, 3, 4}, {5, 6, 7, 8}, {9, 10, 11, 12}};
    float alternate[3][4] = {0};
    unsigned int list[] = {0, 1, 2, 2, 1, 0};
    uint32_t indices;
    mb_ringBase = ring;
    mb_ringSize = sizeof(ring);
    mb_ringUsed = 0;
    mb_texMask = 3;
    // The previous immediate draw used float4 positions and colors.
    mb_vsu.posSize = 4;
    mb_vsu.colorFloat = 1;
    mbBatchArrays(positions, 16, NULL, 0, uv, 16);
    mbSecondaryTexCoords(uv[0] + 2, 16);
    assert(mb_units[1].enabled);
    indices = MB_StreamArrays(3, 3, list, qtrue);
    assert(!memcmp(ring + indices, list, 12));
    assert(mb_vsu.posSize == 3 && !mb_vsu.colorFloat && !mb_vsu.stride[1]);
    assert(indices == 96 && mb_vsu.offset[2] == 48 && mb_vsu.offset[3] == 56);
    assert(!memcmp(ring + 48, uv, sizeof(uv)));

    // Subsequent stages reuse positions, but rewrite colors and UVs in place.
    byte colors[12] = {0};
    mbStageArrays(colors, 0, uv, 16);
    for (int i = 1; i <= 2; ++i) {
        colors[11] = i;
        uv[2][3] = 24 + i;
        indices = MB_StreamArrays(3, 3, list, qtrue);
        assert(indices == 96 && mb_ringUsed == (NSUInteger)(112 + i * 64));
        assert(mb_vsu.offset[0] == 0 && mb_vsu.stride[0] == 16);
        assert(!memcmp(ring + mb_vsu.offset[1], colors, sizeof(colors)));
        assert(!memcmp(ring + mb_vsu.offset[2], uv, sizeof(uv)));
        assert(mb_vsu.offset[3] == mb_vsu.offset[2] + 8);
    }
    // Strip fallback reads the same indexed attributes into an immediate vertex.
    colors[4] = 255;
    mbBegin(MB_TRIANGLE_STRIP);
    mbArrayElement(1);
    assert(mb_immCount == 1 && mb_imm[0].xyz[2] == 7 && mb_imm[0].color[0] == 1);
    assert(!memcmp(mb_imm[0].st, uv[1], sizeof(uv[1])));
    mbEnd();
    free(mb_imm);
    mb_imm = NULL;
    mb_immCount = mb_immMax = 0;

    mbSecondaryTexCoords(alternate, 16);
    indices = MB_StreamArrays(3, 3, list, qtrue);
    assert(mb_vsu.offset[3] == mb_vsu.offset[2] + 48);
    assert(!memcmp(ring + mb_vsu.offset[3], alternate, 40));

    // Projected lights reuse one scratch pointer even when the triangles differ.
    mbSecondaryTexCoords(NULL, 0);
    assert(!mb_units[1].enabled);
    mbStageArrays(colors, 0, uv, 0);
    unsigned int scratch[3] = {1, 2, 0};
    uint32_t light = MB_StreamArrays(3, 3, scratch, qfalse);
    assert(mb_vsu.offset[0] == 0 && mb_vsu.stride[1] == 4);
    assert(mb_vsu.stride[2] == 8 && !mb_vsu.stride[3]);
    assert(light != indices && !memcmp(ring + light, scratch, 12));
    scratch[1] = 0;
    uint32_t next = MB_StreamArrays(3, 3, scratch, qfalse);
    assert(next != light && !memcmp(ring + next, scratch, 12));
    indices = MB_StreamArrays(3, 6, list, qtrue);
    assert(!memcmp(ring + indices, list, sizeof(list)));
    assert(MB_StreamArrays(3, 3, list, qtrue) != indices);

    // Same address on a new batch must be read again, even across static draws.
    list[0] = 2;
    positions[2][2] = 42;
    mb_staticArrays = qtrue;
    mbBatchArrays((void *)16, 16, NULL, 0, NULL, 0);
    const mbArray_t *arrays[4];
    MB_IndexedArrays(arrays, NULL);
    assert(arrays[0]->pointer == (void *)16 && !arrays[1] && !arrays[2] && !arrays[3]);
    mb_staticArrays = qfalse;
    mbBatchArrays(positions, 16, colors, 0, uv, 16);
    indices = MB_StreamArrays(3, 3, list, qtrue);
    assert(!memcmp(ring + indices, list, 12));
    assert(mb_vsu.offset[0] && !memcmp(ring + mb_vsu.offset[0], positions, 44));
    uint32_t previous = mb_vsu.offset[0];
    positions[0][0] = 17;
    mbBatchArrays(positions, 16, colors, 0, uv, 16);
    indices = MB_StreamArrays(3, 3, list, qtrue);
    assert(mb_vsu.offset[0] != previous && !memcmp(ring + mb_vsu.offset[0], positions, 44));

    mbSkinDraw_t skin = {0};
    mb_skinDraw = &skin;
    uint32_t skinned = MB_StreamArrays(3, 3, list, qtrue);
    assert(!mb_vsu.stride[0] && !mb_vsu.stride[1] && !mb_vsu.stride[2]);
    skin.numLights = -1;
    assert(MB_StreamArrays(3, 3, list, qtrue) != skinned);
    assert(mb_vsu.stride[1] == 4);
    mb_skinDraw = NULL;

    // Switching the ring between passes invalidates the saved range.
    MB_SelectRing(0);
    mb_ringBase = ring;
    mb_ringSize = sizeof(ring);
    indices = MB_StreamArrays(3, 3, list, qtrue);
    assert(!mb_vsu.offset[0] && !memcmp(ring, positions, 44));
    assert(!memcmp(ring + indices, list, 12));
    assert(MB_StreamArrays(3, 3, list, qtrue) == indices);
    mb_device = (id)[TestRing new];
    mb_ringSize = mb_ringUsed;
    unsigned generation = mb_ringGeneration;
    indices = MB_StreamArrays(3, 3, list, qtrue);
    assert(mb_ringGeneration != generation && !memcmp(mb_ringBase + indices, list, 12));
    assert(!memcmp(mb_ringBase + mb_vsu.offset[0], positions, 44));
    mb_ringBuffers[0] = mb_ring = nil;
    mb_device = nil;
    mb_vertexArray = mb_colorArray = (mbArray_t){0};
    mb_units[0].texCoords = mb_units[1].texCoords = (mbArray_t){0};
    mb_texMask = mb_ringSize = mb_ringUsed = mb_positionCount = 0;
    mb_ringBase = NULL;
    puts("Shared batch positions and indices, fresh lighting, colors and UVs, ring growth and static arrays passed");
}

static void checkSlotWaits(void)
{
    TestCommand *cmd = [TestCommand new];
    cmd.state = MTLCommandBufferStatusCompleted;
    // Exercise all slot limits, including fullscreen (> 250 us -> 2), 120 Hz window (busy > 416 us -> 2),
    // 320 Hz window (busy > 400 us -> 2, NOT fullscreen's 250 us!), and timedemo (keeps 4 slots under 1 ms).
    static const int intervals[] = {0, 166, 250, 251, 499, 500, 501, 600, 666, 667, 1000, 1001, 2000, 0, 1100};
    static const int limits[] = {4, 4, 4, 4, 4, 4, 4, 4, 4, 3, 3, 2, 2, 4, 2};
    static const int busy[] = {0, 100, 400, 401, 416, 417, 900};
    cvar_t timedemo = {.integer = 0};
    r_metalTimedemo = &timedemo;
    mb_lateMargin = 2000;
    mb_windowBusyMin = 400;
    for (int n = 1; n <= 7; ++n) {
        mb_windowed = (n == 5 || n == 6) ? qtrue : qfalse;
        mb_refresh = n == 5 ? 8333 : n == 6 ? 3125 : 0;
        timedemo.integer = n == 7 ? 1 : 0;
        mb_framesInFlight = MIN(n, 4);
        TestEvent *event = [TestEvent new];
        mb_frameEvent = (id)event;
        uint64_t expected = 0;
        for (uint64_t serial = 1; serial <= 40; ++serial) {
            int slot = serial % mb_framesInFlight;
            mb_submitted[slot] = (id)cmd;
            unsigned sample = (serial - 1) % ARRAY_LEN(intervals);
            mb_frameInterval = intervals[sample];
            mb_frameBusy = busy[serial % ARRAY_LEN(busy)];
            mb_hadDrawable[slot] = (serial % 3 == 1);
            MB_WaitNextSlot(serial);
            unsigned limit = n == 4 ? (intervals[sample] > 250 ? 2 : 4) : n > 4 ? limits[sample] : n;
            if ((n == 5 || n == 6) && mb_frameBusy > (n == 5 ? 416 : 400))
                limit = 2;
            if (n >= 4 && limit == 4 && serial >= 3 && serial % 3 != 0 && (!intervals[sample] || intervals[sample] > 500))
                limit = 3;
            if (serial >= limit && serial + 1 - limit > expected)
                expected = serial + 1 - limit;
            assert(event.signaledValue == expected);
            assert((uint64_t)event.waits == expected); // no skipped failures
        }
        for (int i = 0; i < mb_framesInFlight; ++i)
            mb_submitted[i] = nil;
    }
    // Overdue or imminent cl_movefps deadline suppresses the new 0.25..1.0 ms slot tightening,
    // while keeping mandatory ring ownership (depth 4) and base > 1 ms waits intact.
    MB_InitTiming();
    TestEvent *cmdEv = [TestEvent new];
    mb_frameEvent = (id)cmdEv;
    mb_framesInFlight = 4;
    mb_windowed = qfalse;
    mb_refresh = 0;
    timedemo.integer = 0;
    mb_lateMargin = 2000;
    for (int i = 0; i < 4; ++i) {
        mb_submitted[i] = (id)cmd;
        mb_hadDrawable[i] = qtrue;
    }
    mb_frameInterval = 400; // in new 250..1000 us fullscreen tightening range
    mbSetCmdDeadline(-1);
    MB_WaitNextSlot(5); // mandatory depth 4 -> waits for serial 2 only (NOT 4)
    assert(cmdEv.signaledValue == 2);
    mb_frameInterval = 1100; // base > 1000 us range still keeps limit = 2
    MB_WaitNextSlot(5);
    assert(cmdEv.signaledValue == 4);
    mbSetCmdDeadline(0);
    for (int i = 0; i < 4; ++i)
        mb_submitted[i] = nil;

    mb_frameInterval = mb_frameBusy = mb_lateMargin = mb_windowBusyMin = mb_refresh = 0;
    mb_windowed = qfalse;
    r_metalTimedemo = NULL;
    mb_frameEvent = nil;
    puts("Ring reuse and ordered signal recovery at depths one through four passed");
}

static TestCommand *timedFrame(double start, double end)
{
    TestCommand *cmd = [TestCommand new];
    cmd.state = MTLCommandBufferStatusCommitted;
    cmd.GPUStartTime = start;
    cmd.GPUEndTime = end;
    return cmd;
}

static void checkBusy(void)
{
    uint64_t ms = MB_HostTicks(0.001);
    mb_framesInFlight = 4;
    mb_frameSlot = 0;
    mb_windowed = qfalse;
    mb_refresh = 0;
    TestCommand *first = timedFrame(1, 1.001);
    first.state = MTLCommandBufferStatusCompleted;
    mb_submitted[0] = (id)first;
    MB_MeasureBusy();
    assert(!mb_busyFrames[0]); // only a window's
    mb_windowed = qtrue;
    mb_refresh = 3 * ms; // works on >125 Hz windows too
    // the second starts while the first still runs: its own part is 2 ms
    TestCommand *second = timedFrame(1.0005, 1.003);
    MB_MeasureBusy();
    mb_submitted[0] = (id)second;
    MB_MeasureBusy();
    mb_submitted[0] = (id)timedFrame(2, 3);
    MB_MeasureBusy();
    assert(!mb_frameBusy && mb_busyFrames[1] == (id)second); // its times aren't there yet
    second.state = MTLCommandBufferStatusCompleted;
    MB_MeasureBusy();
    assert(llabs((int64_t)(mb_frameBusy - 2 * ms)) < (int64_t)(ms / 100) && !mb_busyFrames[0] && !mb_busyFrames[1]);
    // Error status must discard the pair even if GPUStartTime/GPUEndTime are non-zero (either slot).
    TestCommand *good = timedFrame(1.010, 1.016);
    good.state = MTLCommandBufferStatusCompleted;
    TestCommand *bad = timedFrame(1.020, 1.030);
    bad.state = MTLCommandBufferStatusError;
    mb_submitted[0] = (id)good;
    MB_MeasureBusy();
    mb_submitted[0] = (id)bad;
    MB_MeasureBusy();
    MB_MeasureBusy();
    assert(llabs((int64_t)(mb_frameBusy - 2 * ms)) < (int64_t)(ms / 100) && !mb_busyFrames[0] && !mb_busyFrames[1]);
    mb_submitted[0] = (id)bad;
    MB_MeasureBusy();
    mb_submitted[0] = (id)good;
    MB_MeasureBusy();
    MB_MeasureBusy();
    assert(llabs((int64_t)(mb_frameBusy - 2 * ms)) < (int64_t)(ms / 100) && !mb_busyFrames[0] && !mb_busyFrames[1]);
    // apart: the wait between them doesn't count, and a quarter of the change is taken
    TestCommand *a = timedFrame(1.010, 1.016);
    a.state = MTLCommandBufferStatusCompleted;
    TestCommand *b = timedFrame(1.020, 1.026);
    b.state = MTLCommandBufferStatusCompleted;
    mb_submitted[0] = (id)a;
    MB_MeasureBusy();
    mb_submitted[0] = (id)b;
    MB_MeasureBusy();
    MB_MeasureBusy();
    assert(llabs((int64_t)(mb_frameBusy - 3 * ms)) < (int64_t)(ms / 100));
    mb_submitted[0] = nil;
    mb_frameBusy = mb_refresh = 0;
    mb_windowed = qfalse;
    puts("A window's GPU time per frame, overlapped, apart and failed passed");
}

static int retiredDeallocs;
@interface TestRetired : NSObject
@end
@implementation TestRetired
- (void)dealloc { retiredDeallocs++; }
@end

static void checkRetire(void)
{
    // Case 1: prev still running when next tracks; retired object waits for prev host completion.
    TestCommand *prev = [TestCommand new], *next = [TestCommand new];
    prev.state = MTLCommandBufferStatusCommitted; // host completion not yet done
    next.state = MTLCommandBufferStatusCompleted;
    mb_frameSerial = 10;
    MB_TrackPendingCmd((id)prev, 10);
    mb_frameSerial = 11;
    @autoreleasepool {
        MB_Retire([TestRetired new]);
    }
    MB_TrackPendingCmd((id)next, 11);
    MB_ReleaseRetired(11); // GPU event reached 11, but prev (serial 10) has not completed on host
    assert(retiredDeallocs == 0 && mb_numRetired == 1 && prev.waits == 0 && next.waits == 1);
    prev.state = MTLCommandBufferStatusCompleted;
    MB_ReleaseRetired(11);
    assert(retiredDeallocs == 1 && mb_numRetired == 0 && prev.waits == 1 && mb_numPendingCmds == 0);

    // Case 2 (adversarial B1): prev reaches Completed BEFORE MB_TrackPendingCmd(next) runs.
    // MB_TrackPendingCmd must NEVER drop prev without waitUntilCompleted.
    TestCommand *fastPrev = [TestCommand new], *fastNext = [TestCommand new];
    fastPrev.state = MTLCommandBufferStatusCompleted;
    fastNext.state = MTLCommandBufferStatusCommitted;
    mb_frameSerial = 15;
    MB_TrackPendingCmd((id)fastPrev, 15);
    mb_frameSerial = 16;
    @autoreleasepool {
        MB_Retire([TestRetired new]);
    }
    MB_TrackPendingCmd((id)fastNext, 16);
    assert(fastPrev.waits == 0 && mb_numPendingCmds == 2 && retiredDeallocs == 1);
    MB_ReleaseRetired(15);
    assert(fastPrev.waits == 1 && retiredDeallocs == 2 && mb_numRetired == 0 && mb_numPendingCmds == 1);
    fastNext.state = MTLCommandBufferStatusCompleted;
    MB_PrunePendingCmds();
    assert(fastNext.waits == 1 && mb_numPendingCmds == 0);

    // Case 3: Errored command still runs waitUntilCompleted before release and invalidates scene/temporal state.
    TestCommand *errCmd = [TestCommand new];
    errCmd.state = MTLCommandBufferStatusError;
    mb_sceneColorValid = qtrue;
    mb_sceneFenceArmed = qtrue;
    mb_taaSerial = mb_aoSerial = mb_dofSerial = 17;
    mb_frameSerial = 17;
    MB_TrackPendingCmd((id)errCmd, 17);
    mb_frameSerial = 18;
    @autoreleasepool {
        MB_Retire([TestRetired new]);
    }
    MB_ReleaseRetired(18);
    assert(errCmd.waits == 1 && retiredDeallocs == 3 && !mb_numRetired && !mb_numPendingCmds);
    assert(!mb_sceneColorValid && !mb_sceneFenceArmed && !mb_taaSerial && !mb_aoSerial && !mb_dofSerial);

    // Case 4: Upload command sharing its scene's serial (upload finishes before scene commits).
    TestCommand *up = [TestCommand new], *scene = [TestCommand new];
    up.state = MTLCommandBufferStatusCompleted;
    scene.state = MTLCommandBufferStatusCommitted;
    mb_frameSerial = 20;
    MB_TrackPendingCmd((id)up, 20);
    @autoreleasepool {
        mb_cmd = (id)scene;
        MB_Retire([TestRetired new]);
        mb_cmd = nil;
    }
    MB_TrackPendingCmd((id)scene, 20);
    assert(up.waits == 0 && mb_numPendingCmds == 2);
    MB_ReleaseRetired(20);
    assert(up.waits == 1 && scene.waits == 0 && retiredDeallocs == 3 && mb_numRetired == 1 && mb_numPendingCmds == 1);
    scene.state = MTLCommandBufferStatusCompleted;
    MB_ReleaseRetired(20);
    assert(scene.waits == 1 && retiredDeallocs == 4 && mb_numRetired == 0 && mb_numPendingCmds == 0);

    mb_frameSerial = 1;
    puts("Host-completion-safe retirement of unretained resources passed");
}

@interface TestStubFunction : NSObject
@property MTLFunctionType functionType;
@end
@implementation TestStubFunction
@end

@interface TestStubTexture : NSObject
@property MTLStorageMode storageMode;
@property(copy) NSString *label;
@end
@implementation TestStubTexture
@end

@interface TestFallbackDevice : NSObject
@property int texturesCreated, pipelinesCreated;
@end
@implementation TestFallbackDevice
- (id)newFence { return nil; }
- (id)newTextureWithDescriptor:(MTLTextureDescriptor *)desc {
    self.texturesCreated++;
    TestStubTexture *t = [TestStubTexture new];
    t.storageMode = desc.storageMode;
    return t;
}
- (id)newRenderPipelineStateWithDescriptor:(MTLRenderPipelineDescriptor *)desc error:(NSError **)error {
    (void)desc; (void)error;
    self.pipelinesCreated++;
    return [TestRetired new];
}
@end

static void checkPipelineCacheSafety(void)
{
    // R13: validate disk-cached pipeline keys before indexing blend factors or shaders.
    const uint32_t rgbMask = (MTLColorWriteMaskRed | MTLColorWriteMaskGreen | MTLColorWriteMaskBlue) << 12;
    assert(MB_ValidPipelineKey(rgbMask | 1));
    assert(MB_ValidPipelineKey(rgbMask | 1 | (1u << 3) | (4u << 4) | (5u << 8)));
    assert(MB_ValidPipelineKey(MB_PIPE_CLEAR | rgbMask | MB_PIPE_TEMPORAL));
    assert(MB_ValidPipelineKey(rgbMask | 3 | MB_PIPE_SPECIAL | ((uint32_t)MB_ENV_COMBINE << MB_PIPE_MODES_SHIFT)));

    // Invalid blend factors (11..15), blend factors without blend bit, alpha write mask, bad modes, extra clear bits.
    assert(!MB_ValidPipelineKey(rgbMask | (1u << 3) | (11u << 4) | (1u << 8)));
    assert(!MB_ValidPipelineKey(rgbMask | (1u << 3) | (1u << 4) | (15u << 8)));
    assert(!MB_ValidPipelineKey(rgbMask | (1u << 4)));
    assert(!MB_ValidPipelineKey((MTLColorWriteMaskAlpha << 12) | 1));
    assert(!MB_ValidPipelineKey(rgbMask | 1 | (1u << MB_PIPE_MODES_SHIFT)));
    assert(!MB_ValidPipelineKey(rgbMask | 1 | MB_PIPE_SPECIAL | (5u << MB_PIPE_MODES_SHIFT)));
    assert(!MB_ValidPipelineKey(rgbMask | 1 | MB_PIPE_SPECIAL | ((5u << 3) << MB_PIPE_MODES_SHIFT)));
    assert(!MB_ValidPipelineKey(MB_PIPE_CLEAR | MB_PIPE_SPECIAL));
    assert(!MB_ValidPipelineKey(0xffffffffu));

    // R12: MB_AskSpecial reserves pipeline-table headroom for general pipelines.
    mb_numPipelines = MB_PIPELINE_SLOTS * 3 / 4 - 1;
    mb_numSpecialsAsked = 1;
    assert(!MB_AskSpecial(rgbMask | 1 | MB_PIPE_SPECIAL, qfalse));
    mb_numPipelines = 0;
    mb_numSpecialsAsked = 0;

    // Table-full fallback: MB_Pipeline still returns a functional retained pipeline and retires the prior fallback.
    TestFallbackDevice *dev = [TestFallbackDevice new];
    TestStubFunction *vs = [TestStubFunction new], *fs = [TestStubFunction new];
    vs.functionType = MTLFunctionTypeVertex;
    fs.functionType = MTLFunctionTypeFragment;
    mb_device = (id)dev;
    mb_clearVS = (id)vs;
    mb_clearFS = (id)fs;
    mb_numPipelines = MB_PIPELINE_SLOTS - 1;
    int beforeDeallocs = retiredDeallocs;
    void *p1 = MB_Pipeline(MB_PIPE_CLEAR | rgbMask);
    assert(p1 != NULL && mb_fallbackPipeline != nil && dev.pipelinesCreated == 1);
    void *p2 = MB_Pipeline(MB_PIPE_CLEAR | rgbMask);
    assert(p2 != NULL && p2 != p1 && mb_fallbackPipeline != nil && dev.pipelinesCreated == 2 && mb_numRetired == 1);
    mb_fallbackPipeline = nil;
    MB_ReleaseRetired(UINT64_MAX);
    assert(retiredDeallocs == beforeDeallocs + 2 && !mb_numRetired);
    mb_numPipelines = 0;
    mb_clearVS = mb_clearFS = nil;

    // Fence allocation failure persists private depth fallback so subsequent passes do not reallocate.
    mb_width = mb_height = 4;
    mb_depthMemory = mb_depthTiles = qfalse;
    mb_sceneFence = nil;
    mb_sceneDepth = nil;
    assert(MB_DepthTarget(qfalse));
    assert(!mb_depthTiles && mb_depthMemory && MB_WantPrivateDepth() && mb_sceneDepth.storageMode == MTLStorageModePrivate);
    mb_sceneDepth = nil;
    mb_depthMemory = qfalse;
    mb_width = mb_height = 0;
    mb_device = nil;
    puts("Pipeline key validation, table-full fallback, and fence-fallback persistence passed");
}

int main(void)
{
    @autoreleasepool {
        checkVertexBindings();
        checkRaster();
        checkStreams();
        checkSlotWaits();
        checkBusy();
        checkRetire();
        checkPipelineCacheSafety();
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
