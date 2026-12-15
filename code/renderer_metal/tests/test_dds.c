// SPDX-License-Identifier: GPL-2.0-or-later
#include "../tr_image.c"
#include <assert.h>

refimport_t ri;
glconfig_t glConfig;
static struct {
    char magic[4];
    ddsHeader_t header;
    byte pixels[256];
} file;
static int length, pos, uploads, offset, first, block;

static long openDDS(const char *path, fileHandle_t *handle, qboolean unique, qboolean quiet)
{
    *handle = 1;
    pos = 0;
    return length;
}

static size_t readDDS(void *out, size_t bytes, fileHandle_t handle)
{
    assert(handle == 1 && pos + bytes <= length);
    memcpy(out, (byte *)&file + pos, bytes);
    pos += bytes;
    return bytes;
}

static void closeDDS(fileHandle_t handle) { assert(handle == 1); }
static void *allocate(int size) { return malloc(size); }
void mbTexParameterf(int target, int pname, float param) {}

void mbCompressedTexImage2D(int target, int level, int format, int w, int h, int border, int size, const void *data)
{
    int mip = level + first;
    assert(level == uploads++);
    assert(w == Q_max(1, (int)file.header.width >> mip));
    assert(h == Q_max(1, (int)file.header.height >> mip));
    assert(size == block * ((w + 3) / 4) * ((h + 3) / 4));
    assert(!memcmp(data, file.pixels + offset, size));
    offset += size;
}

static void check(const char *codec, int w, int h, int count, int skip, int wantMips)
{
    int width, height, fmt = 0, levels = 0;
    byte *pixels = NULL;
    qboolean alpha = qfalse;
    file.header = (ddsHeader_t){.headerSize = 124, .width = w, .height = h, .numMips = count};
    memcpy(&file.header.fourCC, codec, 4);
    block = codec[3] == '1' ? 8 : 16;
    first = Q_min(skip, Q_max(1, count) - 1);
    length = 128;
    for (int i = 0; i < Q_max(1, count); i++) {
        if (i == first) offset = length - 128;
        length += block * ((w + 3) / 4) * ((h + 3) / 4);
        w = Q_max(1, w / 2);
        h = Q_max(1, h / 2);
    }
    LoadDDS("test", &pixels, &width, &height, &alpha, &fmt, &wantMips, &levels);
    assert(pixels && pos == length && levels == Q_max(1, count));
    assert(alpha == (block == 16));
    int uploadW, uploadH, used, start = offset;
    uploads = 0;
    UploadCompressed(pixels, width, height, wantMips, levels, skip, fmt, &fmt, &uploadW, &uploadH, &used);
    assert(uploads == (wantMips ? levels - first : 1));
    assert(uploadW == Q_max(1, width >> first) && uploadH == Q_max(1, height >> first));
    assert(used == offset - start);
    free(pixels);
}

int main(void)
{
    ri.FS_OpenFile = openDDS;
    ri.FS_Read = readDDS;
    ri.FS_CloseFile = closeDDS;
    ri.Malloc = allocate;
    ri.Free = free;
    glConfig.maxTextureSize = 16384;
    memcpy(file.magic, "DDS ", 4);
    for (int i = 0; i < sizeof(file.pixels); ++i) file.pixels[i] = i;
    check("DXT1", 8, 8, 0, 0, 1);
    check("DXT1", 8, 8, 4, 0, 1);
    check("DXT2", 8, 8, 4, 1, 0);
    check("DXT3", 16, 4, 5, 2, 1);
    check("DXT4", 1, 16, 3, 5, 1);
    check("DXT5", 8, 8, 2, 0, 1);
    puts("DDS single, partial, full, rectangular and skipped mip uploads passed");
}
