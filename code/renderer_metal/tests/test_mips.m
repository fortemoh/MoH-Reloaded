// SPDX-License-Identifier: GPL-2.0-or-later
// Use the backend itself so changes to its allocation, sampler or in-flight replacement path are exercised.
#include "../tr_mtl.m"
#include <assert.h>

static void logMetal(int level, const char *fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    vfprintf(stderr, fmt, args);
    va_end(args);
}

refimport_t ri = {.Printf = logMetal};
static byte pixels[4096];

static void checkSamplerCache(void)
{
    // Two mip filters, four wrap pairs, five anisotropy settings and eight LOD clamps.
    // Keep only borrowed pointers across the pool drain, just as the texture records do.
    enum { count = 2 * 4 * 5 * 8 };
    void *saved[count];
    for (int pass = 0; pass < 2; ++pass) {
        @autoreleasepool {
            int index = 0;
            for (int mode = 0; mode < 8; ++mode) {
                mbTexture_t t = {
                    .minFilter = (mode & 1) ? MB_LINEAR_MIPMAP_LINEAR : MB_LINEAR_MIPMAP_NEAREST,
                    .magFilter = MB_LINEAR,
                    .wrapS = (mode & 2) ? MB_CLAMP_TO_EDGE : MB_REPEAT,
                    .wrapT = (mode & 4) ? MB_CLAMP_TO_EDGE : MB_REPEAT,
                };
                for (int aniso = 1; aniso <= 16; aniso *= 2) {
                    t.anisotropy = aniso;
                    for (int levels = 1; levels <= 8; ++levels) {
                        t.definedLevels = levels;
                        t.samplerDirty = qtrue;
                        MB_UpdateSampler(&t);
                        assert(t.sampler && !t.samplerDirty);
                        if (pass) assert(t.sampler == saved[index]);
                        else saved[index] = t.sampler;
                        ++index;
                    }
                }
            }
            assert(index == count && mb_samplers.count == count);
        }
    }
    puts("Metal sampler cache: 320 keys and repeat lookups passed");
}

static void checkPipelines(void)
{
    // Use the actual embedded library and an offscreen layer. Neither startup nor TAA needs a query shader.
    mb_layer = [CAMetalLayer layer];
    mb_layer.device = mb_device;
    mb_layer.pixelFormat = MTLPixelFormatBGRA8Unorm;
    assert(MB_CreatePipelines());
    assert(![mb_library.functionNames containsObject:@"mb_query_vs"]);
    const uint32_t key = (MTLColorWriteMaskRed | MTLColorWriteMaskGreen | MTLColorWriteMaskBlue) << 12 | 1 | MB_PIPE_TEMPORAL;
    const int solidTex0 = (key & 7) | (MB_PipelineSolid(key) ? 8 : 0);
    MB_DeferTemporalKey(key);
    mbPrecachePipeline(1, qfalse, qfalse, 0, 0, qfalse);
    assert(mb_numDeferred == 1 && !mb_stageTemporalFS[solidTex0] && !mb_stageTemporalVS);
    assert(MB_TemporalPipelines() && MB_TaaPipeline());
    MB_PrecacheDeferred();
    MB_PrecacheWaitAll();
    assert(!mb_numDeferred && mb_stageTemporalFS[solidTex0] && mb_pipelines[MB_PipelineSlot(key)].object);
    assert(!mb_statPipelinesAtDraw);
    puts("Metal startup and temporal pipelines passed");
}

static void checkLevel(int level, int w, int h, int row, int size, const byte *expected)
{
    byte actual[sizeof(pixels)];
    id<MTLTexture> tex = MB_OBJ(MB_BoundTexture()->texture);
    assert(tex && size >= 0 && (size_t)size <= sizeof(actual));
    [tex getBytes:actual bytesPerRow:row fromRegion:MTLRegionMake2D(0, 0, w, h) mipmapLevel:level];
    assert(!memcmp(expected, actual, size));
}

static void chain(int fmt, int w, int h, int block)
{
    mbTexture_t *t = MB_BoundTexture();
    int levels = 1;
    for (int n = MAX(w, h); n > 1; n /= 2) levels++;
    const int baseWidth = w, baseHeight = h;
    void *base = NULL;
    for (int i = 0; i < levels; ++i) {
        const int row = block ? block * ((w + 3) / 4) : w * 4;
        const int size = row * (block ? (h + 3) / 4 : h);
        memset(pixels, i + 1, size);
        if (block) {
            if (i) {
                mbCompressedTexImage2D(0, i, fmt, w, h, 0, size - 1, pixels);
                assert(t->definedLevels == i);
            }
            mbCompressedTexImage2D(0, i, fmt, w, h, 0, size, pixels);
        } else {
            mbTexImage2D(i, fmt, w, h, MB_RGBA, pixels, qtrue);
        }
        if (!i) base = t->texture;
        assert(base && base == t->texture && t->levels == levels);
        assert(t->definedLevels == i + 1 && t->samplerDirty);
        MB_UpdateSampler(t);
        assert(t->sampler && !t->samplerDirty);
        checkLevel(i, w, h, row, size, pixels);
        w = MAX(w / 2, 1);
        h = MAX(h / 2, 1);
    }
    const int baseRow = block ? block * ((baseWidth + 3) / 4) : baseWidth * 4;
    memset(pixels, 1, sizeof(pixels));
    checkLevel(0, baseWidth, baseHeight, baseRow, baseRow * (block ? (baseHeight + 3) / 4 : baseHeight), pixels);
}

int main(void)
{
    @autoreleasepool {
        mb_device = MTLCreateSystemDefaultDevice();
        assert(mb_device);
        checkSamplerCache();
        checkPipelines();
        mb_queue = [mb_device newCommandQueue];
        mb_frameEvent = [mb_device newSharedEvent];
        mb_framesInFlight = 1;
        mb_ringBuffers[0] = MB_NewRingBuffer(4096);
        MB_SelectRing(0);
        unsigned name;
        mbGenTextures(1, &name);
        mbBindTexture(MB_TEXTURE_2D, name);
        mbTexture_t *t = MB_BoundTexture();
        chain(MB_RGBA8, 1, 16, 0);
        chain(MB_RGB8, 16, 1, 0);
        chain(MB_RGBA8, 1, 1, 0);
        chain(MB_COMPRESSED_RGB_S3TC_DXT1_EXT, 16, 8, 8);
        chain(MB_COMPRESSED_RGBA_S3TC_DXT1_EXT, 16, 8, 8);
        chain(MB_COMPRESSED_RGBA_S3TC_DXT3_EXT, 8, 16, 16);
        chain(MB_COMPRESSED_RGBA_S3TC_DXT5_EXT, 8, 8, 16);

        // Missing and out-of-order levels must not relax the sampler clamp.
        mbTexImage2D(0, MB_RGBA8, 8, 8, MB_RGBA, pixels, qtrue);
        MB_UpdateSampler(t);
        void *sampler = t->sampler;
        mbTexImage2D(2, MB_RGBA8, 2, 2, MB_RGBA, pixels, qtrue);
        mbTexImage2D(1, MB_RGBA8, 4, 4, MB_RGBA, NULL, qtrue);
        mbTexImage2D(1, MB_RGBA8, 4, 3, MB_RGBA, pixels, qtrue);
        assert(t->definedLevels == 1 && !t->samplerDirty);
        mbTexImage2D(1, MB_RGBA8, 4, 4, MB_RGBA, pixels, qtrue);
        MB_UpdateSampler(t);
        assert(t->definedLevels == 2 && t->sampler != sampler);
        void *base = t->texture;
        mbTexImage2D(0, MB_RGBA8, 8, 8, MB_RGBA, pixels, qtrue);
        assert(t->texture == base && t->definedLevels == 2);

        // Same-size change to a dynamic texture, movie updates, RGB-only ghost writes and a size change.
        mbTexImage2D(0, MB_RGBA8, 8, 8, MB_RGBA, pixels, qfalse);
        assert(t->texture != base && t->levels == 1 && t->definedLevels == 1);
        mbTexImage2D(0, MB_RGB8, 8, 8, MB_RGBA, pixels, qfalse);
        base = t->texture;
        memset(pixels, 42, sizeof(pixels));
        mbTexImage2D(0, 3, 8, 8, MB_RGBA, pixels, qfalse);
        assert(t->texture == base && t->rgbOnly);
        checkLevel(0, 8, 8, 32, 256, pixels);
        t->usedSerial = mb_frameSerial;
        memset(pixels, 17, sizeof(pixels));
        mbTexSubImage2D(0, 0, 0, 0, 8, 8, MB_RGBA, MB_UNSIGNED_BYTE, pixels);
        assert(t->texture != base && !t->blitSerial);
        checkLevel(0, 8, 8, 32, 256, pixels);

        // A partial write while the old texture is in use must preserve surrounding pixels via a GPU blit.
        t->usedSerial = mb_frameSerial;
        memset(pixels + 32, 73, 4);
        mbTexSubImage2D(0, 0, 0, 1, 1, 1, MB_RGBA, MB_UNSIGNED_BYTE, pixels + 32);
        assert(t->blitSerial == mb_frameSerial);
        MB_DrainCommands();
        checkLevel(0, 8, 8, 32, 256, pixels);
        const byte bgr[] = {1, 2, 3, 0, 4, 5, 6, 0};
        const byte rgba[] = {3, 2, 1, 255, 6, 5, 4, 255};
        mbTexImage2D(0, MB_RGB, 1, 2, MB_BGR, bgr, qfalse);
        checkLevel(0, 1, 2, 4, 8, rgba);
        mbTexImage2D(0, MB_ALPHA8, 16, 4, MB_RGBA, pixels, qfalse);
        assert(t->levels == 1 && t->format == MTLPixelFormatR8Unorm);
        checkLevel(0, 16, 4, 16, 64, pixels);
        mbDeleteTextures(1, &name);
        MB_DrainCommands();
        MB_ReleaseRetired(UINT64_MAX);
        assert(!mb_numRetired && !mb_numPendingCmds);
        puts("mips: RGBA, RGB, alpha, BC1-3, partial chains and dynamic updates passed");
    }
}
