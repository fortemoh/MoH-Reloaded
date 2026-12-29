/*
===========================================================================
Copyright (C) 2026 the OpenMoHAA team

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

// Huff_offsetTransmitCode must write exactly the bits Huff_offsetTransmit
// writes, including the stop at maxoffset.

#include "../q_shared.h"
#include "../qcommon.h"

#include <cstdio>
#include <cstring>

static unsigned int rngState = 12345u;

static unsigned int Rand()
{
    rngState = rngState * 1103515245u + 12345u;
    return rngState >> 8;
}

static huffman_t       huffs;
static huff_t         &tree = huffs.compressor;
static huffCodeTable_t table;

static void BuildTree(int skew)
{
    // Same setup MSG_initHuffman uses for the message compressor
    Huff_Init(&huffs);

    for (int ch = 0; ch < 256; ch++) {
        int count = 1 + (int)(Rand() % (skew ? (ch < 8 ? 20000 : 3) : 2000));

        for (int j = 0; j < count; j++) {
            Huff_addRef(&tree, (byte)ch);
        }
    }

    Huff_BuildCodeTable(&tree, &table);
}

// Compare every prefix, alignment and short tail, including prefixes for
// which a full symbol does not fit. Rebuilding the table must clear old slots.
static int CheckReads()
{
    for (int start = 0; start < 8; ++start) {
        for (unsigned i = 0; i < (1u << HUFF_PREFIX_BITS); ++i) {
            unsigned value = (Rand() << (start + HUFF_PREFIX_BITS)) | (i << start);
            byte buf[4] = {(byte)value, (byte)(value >> 8), (byte)(value >> 16), (byte)(value >> 24)};
            for (int left = -1; left <= 24; ++left) {
                int a = start, b = start, first, second;
                Huff_offsetReceive(tree.tree, &first, buf, &a, start + left);
                Huff_offsetReceiveCode(&table, tree.tree, &second, buf, &b, start + left);
                if (a != b || first != second) {
                    printf("FAIL read at %d prefix %u with %d bits left\n", start, i, left);
                    return 1;
                }
            }
        }
    }
    return 0;
}

static int RunTrials(int trials)
{
    byte bufA[2048];
    byte bufB[2048];

    for (int t = 0; t < trials; t++) {
        int offsetA, offsetB;
        int maxoffset;
        int symbols = 1 + (int)(Rand() % 64);

        for (size_t i = 0; i < sizeof(bufA); i++) {
            bufA[i] = bufB[i] = (byte)Rand();
        }

        offsetA = offsetB = (int)(Rand() % 4000);
        // Include limits inside, at and just past the written range
        maxoffset = offsetA + (int)(Rand() % 400) - 8;
        if (maxoffset < 0) {
            maxoffset = 0;
        }

        for (int s = 0; s < symbols; s++) {
            int ch = (int)(Rand() % 256);

            Huff_offsetTransmit(&tree, ch, bufA, &offsetA, maxoffset);
            Huff_offsetTransmitCode(&table, &tree, ch, bufB, &offsetB, maxoffset);

            if (offsetA != offsetB) {
                printf("FAIL trial %d symbol %d: offset %d vs %d\n", t, ch, offsetA, offsetB);
                return 1;
            }
        }

        if (memcmp(bufA, bufB, sizeof(bufA))) {
            printf("FAIL trial %d: buffers differ\n", t);
            return 1;
        }
    }

    return 0;
}

// Huff_putBits must leave the buffer and offset exactly as n Huff_putBit calls.
static int TestPutBits(int trials)
{
    byte bufA[512];
    byte bufB[512];

    for (int t = 0; t < trials; t++) {
        int offsetA, offsetB;

        for (size_t i = 0; i < sizeof(bufA); i++) {
            bufA[i] = bufB[i] = (byte)Rand();
        }
        offsetA = offsetB = (int)(Rand() % 2000);

        for (int s = 0; s < 32; s++) {
            int          n     = 1 + (int)(Rand() % 32);
            unsigned int value = Rand() ^ (Rand() << 16);

            if (n < 32) {
                value &= (1u << n) - 1;
            }
            for (int k = 0; k < n; k++) {
                Huff_putBit((int)((value >> k) & 1), bufA, &offsetA);
            }
            Huff_putBits(value, n, bufB, &offsetB);

            if (offsetA != offsetB) {
                printf("FAIL putBits trial %d: offset %d vs %d\n", t, offsetA, offsetB);
                return 1;
            }
        }

        if (memcmp(bufA, bufB, sizeof(bufA))) {
            printf("FAIL putBits trial %d: buffers differ\n", t);
            return 1;
        }
    }

    return 0;
}

#if defined(__GNUC__) || defined(__clang__)
__attribute__((noinline))
#elif defined(_MSC_VER)
__declspec(noinline)
#endif
static void PoisonStack(byte fill)
{
    volatile byte scrub[65536 + 4096];
    for (size_t i = 0; i < sizeof(scrub); i++) {
        scrub[i] = fill;
    }
}

static int TestHuffCompress()
{
    // Verify byte-aligned output zeroes its trailing padding byte and capacity exhaustion fails explicitly.
    byte storage[256];
    byte orig[128];

    for (size_t len = 1; len <= 32; len++) {
        for (size_t i = 0; i < len; i++) {
            orig[i] = (byte)(i * 7 + 3);
        }
        memset(storage, 0xAA, sizeof(storage));
        memcpy(storage + 12, orig, len);

        msg_t mbuf;
        memset(&mbuf, 0, sizeof(mbuf));
        mbuf.data    = storage;
        mbuf.maxsize = (int)sizeof(storage);
        mbuf.cursize = (int)(12 + len);

        PoisonStack(0xAA);
        if (!Huff_Compress(&mbuf, 12)) {
            printf("FAIL Huff_Compress unexpectedly failed for len=%zu\n", len);
            return 1;
        }
        if (mbuf.cursize <= 14 || mbuf.cursize > mbuf.maxsize) {
            printf("FAIL Huff_Compress invalid cursize=%zu for len=%zu\n", mbuf.cursize, len);
            return 1;
        }

        // Roundtrip with a second fresh buffer and opposite stack poison to ensure deterministic zeroed padding
        byte storage2[256];
        memset(storage2, 0x55, sizeof(storage2));
        memcpy(storage2 + 12, orig, len);

        msg_t mbuf2;
        memset(&mbuf2, 0, sizeof(mbuf2));
        mbuf2.data    = storage2;
        mbuf2.maxsize = (int)sizeof(storage2);
        mbuf2.cursize = (int)(12 + len);

        PoisonStack(0x55);
        if (!Huff_Compress(&mbuf2, 12) || mbuf.cursize != mbuf2.cursize
            || memcmp(storage + 12, storage2 + 12, (size_t)(mbuf.cursize - 12)) != 0) {
            printf("FAIL Huff_Compress output depended on uninitialized buffer contents (len=%zu)\n", len);
            return 1;
        }

        Huff_Decompress(&mbuf, 12);
        if (mbuf.cursize != 12 + len || memcmp(storage + 12, orig, len) != 0) {
            printf("FAIL Huff_Decompress roundtrip mismatch for len=%zu\n", len);
            return 1;
        }
    }

    // Tight maxsize must fail explicitly rather than transmitting truncated compressed output.
    {
        byte  smallBuf[16];
        msg_t mbuf;
        memset(&mbuf, 0, sizeof(mbuf));
        memset(smallBuf, 0xCC, sizeof(smallBuf));
        for (int i = 0; i < 4; i++) {
            smallBuf[12 + i] = (byte)(0x80 + i);
        }
        mbuf.data    = smallBuf;
        mbuf.maxsize = 15; // only 3 bytes available after offset 12, too small for 4-byte payload + 2-byte header
        mbuf.cursize = 16;
        if (Huff_Compress(&mbuf, 12)) {
            printf("FAIL Huff_Compress succeeded despite capacity exhaustion\n");
            return 1;
        }
        // maxsize <= offset must also fail cleanly without bypassing the clamp
        mbuf.maxsize = 12;
        if (Huff_Compress(&mbuf, 12)) {
            printf("FAIL Huff_Compress succeeded with maxsize == offset\n");
            return 1;
        }
        mbuf.maxsize = 8;
        if (Huff_Compress(&mbuf, 12)) {
            printf("FAIL Huff_Compress succeeded with maxsize < offset\n");
            return 1;
        }
    }

    return 0;
}

int main()
{
    int tabled = 0;

    if (TestPutBits(20000) || TestHuffCompress()) {
        return 1;
    }

    for (int round = 0; round < 8; round++) {
        BuildTree(round & 1);

        for (int ch = 0; ch < 256; ch++) {
            tabled += table.length[ch] >= 0;
        }

        if (CheckReads() || RunTrials(20000)) {
            return 1;
        }
    }

    if (!tabled) {
        printf("FAIL: no symbol used the table\n");
        return 1;
    }

    printf("huffman table matches tree walk (%d tabled symbols)\n", tabled);
    return 0;
}
