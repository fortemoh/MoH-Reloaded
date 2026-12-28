/*
===========================================================================
Copyright (C) 1999-2005 Id Software, Inc.
Copyright (C) 2005 Stuart Dalton (badcdev@gmail.com)
Copyright (C) 2005-2006 Joerg Dietrich <dietrich_joerg@gmx.de>
Copyright (C) 2006 Thilo Schulz <arny@ats.s.bawue.de>

This file is part of Quake III Arena source code.

Quake III Arena source code is free software; you can redistribute it
and/or modify it under the terms of the GNU General Public License as
published by the Free Software Foundation; either version 2 of the License,
or (at your option) any later version.

Quake III Arena source code is distributed in the hope that it will be
useful, but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with Quake III Arena source code; if not, write to the Free Software
Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA  02110-1301  USA
===========================================================================
*/

// MP3 support is enabled by this define
#if USE_CODEC_MAD

// includes for the Q3 sound system
#include "client.h"
#include "snd_codec.h"
#include <limits.h>
#include <stddef.h>
#include <stdint.h>

// includes for the MP3 codec
#include "mad.h"

#define MP3_SAMPLE_WIDTH		2
#define MP3_PCMSAMPLES_PERSLICE		32

// buffer size used when reading through the mp3
#define MP3_DATA_BUFSIZ			128*1024

// undefine this if you don't want any dithering.
#define MP3_DITHERING

// Q3 MP3 codec
snd_codec_t mp3_codec =
{
    "mp3",
    S_MP3_CodecLoad,
    S_MP3_CodecOpenStream,
    S_MP3_CodecReadStream,
    S_MP3_CodecCloseStream,
    NULL
};

// structure used for info purposes
struct snd_codec_mp3_info
{
    byte encbuf[MP3_DATA_BUFSIZ];	// left over bytes not consumed
    // by the decoder.
    struct mad_stream madstream;	// uses encbuf as buffer.
    struct mad_frame madframe;	// control structures for libmad.
    struct mad_synth madsynth;

    byte* pcmbuf;			// buffer for not-used samples.
    int buflen;			// length of buffer data.
    int pcmbufsize;			// amount of allocated memory for
    // pcmbuf. This should have at least
    // the size of a decoded mp3 frame.	

    byte* dest;			// copy decoded data here.
    int destlen;			// amount of already copied data.
    int destsize;			// amount of bytes we must decode.
    qboolean error;			// sticky decode error flag so S_MP3_CodecLoad rejects truncated clips
};

/*************** MP3 utility functions ***************/

/*
=================
S_MP3_ReadData
=================
*/

/*
=================
S_MP3_FSReadChecked

Wraps FS_Read with signed & upper-bound checks so negative error returns
(e.g. (size_t)-1 or 32-bit wrapped (size_t)(unsigned int)-1 from unzReadCurrentFile)
can never underflow/wrap and trigger OOB buffer access.
=================
*/
static int S_MP3_FSReadChecked(void* buffer, size_t want, fileHandle_t f)
{
    size_t raw;

    if (want == 0)
        return 0;
    if (want > (size_t)INT_MAX)
        want = (size_t)INT_MAX;

    raw = FS_Read(buffer, want, f);
    if ((ptrdiff_t)raw < 0 || raw > want)
        return -1;

    return (int)raw;
}

// feed libmad with data
int S_MP3_ReadData(snd_stream_t* stream, struct mad_stream* madstream, byte* encbuf, unsigned long encbufsize)
{
    int retval;
    size_t leftover = 0;
    size_t want;

    if (!stream || !madstream || !encbuf || encbufsize == 0)
        return -1;

    if (madstream->next_frame && madstream->bufend >= madstream->next_frame)
    {
        leftover = (size_t)(madstream->bufend - madstream->next_frame);
        if (leftover > encbufsize)
            leftover = encbufsize;
        if (leftover > 0)
            memmove(encbuf, madstream->next_frame, leftover);
    }

    if (leftover >= encbufsize)
        return 0;

    want = encbufsize - leftover;

    // Fill the buffer right to the end (checked against negative/wrapped FS_Read error returns)
    retval = S_MP3_FSReadChecked(&encbuf[leftover], want, stream->file);

    if (retval < 0)
        return -1;

    if (retval == 0)
    {
        // EOF reached, that's ok.
        return 0;
    }

    mad_stream_buffer(madstream, encbuf, (unsigned long)((size_t)retval + leftover));

    return retval;
}

/*
=================
S_MP3_Scanfile

to determine the samplecount, we apparently must get *all* headers :(
I basically used the xmms-mad plugin source to see how this stuff works.

returns a value < 0 on error.
=================
*/

int S_MP3_Scanfile(snd_stream_t* stream)
{
    struct mad_stream madstream;
    struct mad_header madheader;
    int retval;
    int samplecount;
    int64_t totalSamples = 0;
    int64_t totalSize = 0;
    int status = 0;
    byte encbuf[MP3_DATA_BUFSIZ];

    // error out on invalid input.
    if (!stream)
        return -1;

    mad_stream_init(&madstream);
    mad_header_init(&madheader);

    while (1)
    {
        retval = S_MP3_ReadData(stream, &madstream, encbuf, sizeof(encbuf));
        if (retval < 0)
        {
            status = -1;
            break;
        }
        else if (retval == 0)
            break;

        // Start decoding the headers.
        while (1)
        {
            if ((retval = mad_header_decode(&madheader, &madstream)) < 0)
            {
                if (madstream.error == MAD_ERROR_BUFLEN)
                {
                    // We need to read more data
                    break;
                }

                if (!MAD_RECOVERABLE(madstream.error))
                {
                    // unrecoverable error... we must bail out.
                    status = -1;
                    goto done;
                }

                mad_stream_skip(&madstream, madstream.skiplen);
                continue;
            }

            // we got a valid header.

            if (madheader.layer != MAD_LAYER_III)
            {
                // we don't support non-mp3s
                status = -1;
                goto done;
            }

            if (totalSamples == 0)
            {
                // This here is the very first frame. Set initial values now,
                // that we expect to stay constant throughout the whole mp3.
                int channels = MAD_NCHANNELS(&madheader);

                if (madheader.samplerate == 0 || madheader.samplerate > 768000 || (channels != 1 && channels != 2))
                {
                    status = -1;
                    goto done;
                }

                stream->info.rate = (int)madheader.samplerate;
                stream->info.width = MP3_SAMPLE_WIDTH;
                stream->info.channels = channels;
                stream->info.samples = 0;
                stream->info.size = 0;				// same here.
                stream->info.dataofs = 0;
                stream->info.dataalign = 0;
            }
            else
            {
                // Check whether something changed that shouldn't.

                if (stream->info.rate != (int)madheader.samplerate ||
                    stream->info.channels != MAD_NCHANNELS(&madheader))
                {
                    status = -1;
                    goto done;
                }
            }

            // Update the counters
            samplecount = MAD_NSBSAMPLES(&madheader) * MP3_PCMSAMPLES_PERSLICE;
            if (samplecount <= 0)
            {
                status = -1;
                goto done;
            }
            totalSamples += samplecount;
            totalSize += (int64_t)samplecount * stream->info.channels * MP3_SAMPLE_WIDTH;
            if (totalSamples > INT_MAX || totalSize > INT_MAX)
            {
                status = -1;
                goto done;
            }
        }
    }

    if (status == 0)
    {
        if (totalSamples <= 0 || totalSize <= 0)
        {
            status = -1;
        }
        else
        {
            stream->info.samples = (int)totalSamples;
            stream->info.size = (int)totalSize;
            // Reset the file pointer so we can do the real decoding.
            if (FS_Seek(stream->file, 0, FS_SEEK_SET) < 0)
                status = -1;
        }
    }

done:
    mad_header_finish(&madheader);
    mad_stream_finish(&madstream);
    return status;
}

/************************ dithering functions ***************************/

#ifdef MP3_DITHERING

// All dithering done here is taken from the GPL'ed xmms-mad plugin.

/* Copyright (C) 1997 Makoto Matsumoto and Takuji Nishimura.       */
/* Any feedback is very welcome. For any question, comments,       */
/* see http://www.math.keio.ac.jp/matumoto/emt.html or email       */
/* matumoto@math.keio.ac.jp                                        */

/* Period parameters */
#define MP3_DITH_N 624
#define MP3_DITH_M 397
#define MATRIX_A 0x9908b0df   /* constant vector a */
#define UPPER_MASK 0x80000000 /* most significant w-r bits */
#define LOWER_MASK 0x7fffffff /* least significant r bits */

/* Tempering parameters */
#define TEMPERING_MASK_B 0x9d2c5680
#define TEMPERING_MASK_C 0xefc60000
#define TEMPERING_SHIFT_U(y)  (y >> 11)
#define TEMPERING_SHIFT_S(y)  (y << 7)
#define TEMPERING_SHIFT_T(y)  (y << 15)
#define TEMPERING_SHIFT_L(y)  (y >> 18)

static unsigned long mt[MP3_DITH_N]; /* the array for the state vector  */
static int mti = MP3_DITH_N + 1; /* mti==MP3_DITH_N+1 means mt[MP3_DITH_N] is not initialized */

/* initializing the array with a NONZERO seed */
void sgenrand(unsigned long seed)
{
    /* setting initial seeds to mt[MP3_DITH_N] using         */
    /* the generator Line 25 of Table 1 in          */
    /* [KNUTH 1981, The Art of Computer Programming */
    /*    Vol. 2 (2nd Ed.), pp102]                  */
    mt[0] = seed & 0xffffffff;
    for (mti = 1; mti < MP3_DITH_N; mti++)
        mt[mti] = (69069 * mt[mti - 1]) & 0xffffffff;
}

unsigned long genrand(void)
{
    unsigned long y;
    static unsigned long mag01[2] = { 0x0, MATRIX_A };
    /* mag01[x] = x * MATRIX_A  for x=0,1 */

    if (mti >= MP3_DITH_N) { /* generate MP3_DITH_N words at one time */
        int kk;

        if (mti == MP3_DITH_N + 1)   /* if sgenrand() has not been called, */
            sgenrand(4357); /* a default initial seed is used   */

        for (kk = 0; kk < MP3_DITH_N - MP3_DITH_M; kk++) {
            y = (mt[kk] & UPPER_MASK) | (mt[kk + 1] & LOWER_MASK);
            mt[kk] = mt[kk + MP3_DITH_M] ^ (y >> 1) ^ mag01[y & 0x1];
        }
        for (; kk < MP3_DITH_N - 1; kk++) {
            y = (mt[kk] & UPPER_MASK) | (mt[kk + 1] & LOWER_MASK);
            mt[kk] = mt[kk + (MP3_DITH_M - MP3_DITH_N)] ^ (y >> 1) ^ mag01[y & 0x1];
        }
        y = (mt[MP3_DITH_N - 1] & UPPER_MASK) | (mt[0] & LOWER_MASK);
        mt[MP3_DITH_N - 1] = mt[MP3_DITH_M - 1] ^ (y >> 1) ^ mag01[y & 0x1];

        mti = 0;
    }

    y = mt[mti++];
    y ^= TEMPERING_SHIFT_U(y);
    y ^= TEMPERING_SHIFT_S(y) & TEMPERING_MASK_B;
    y ^= TEMPERING_SHIFT_T(y) & TEMPERING_MASK_C;
    y ^= TEMPERING_SHIFT_L(y);

    return y;
}

long triangular_dither_noise(int nbits) {
    // parameter nbits : the peak-to-peak amplitude desired (in bits)
    //  use with nbits set to    2 + nber of bits to be trimmed.
    // (because triangular is made from two uniformly distributed processes,
    // it starts at 2 bits peak-to-peak amplitude)
    // see The Theory of Dithered Quantization by Robert Alexander Wannamaker
    // for complete proof of why that's optimal

    long v = (long)(genrand() >> 1) - (long)(genrand() >> 1); // in ]-2^31, 2^31[
    long P = 1L << (32 - nbits); // the power of 2
    v /= P;
    // now v in ]-2^(nbits-1), 2^(nbits-1) [

    return v;
}

#endif // MP3_DITHERING

/************************ decoder functions ***************************/

/*
=================
S_MP3_Scale

Converts the signal to 16 bit LE-PCM data and does dithering.

- borrowed from xmms-mad plugin source.
=================
*/

/*
 * xmms-mad - mp3 plugin for xmms
 * Copyright (C) 2001-2002 Sam Clegg
 */

signed int S_MP3_Scale(mad_fixed_t sample)
{
    int n_bits_to_loose = MAD_F_FRACBITS + 1 - 16;
    int64_t scaled = sample;

    // round
    scaled += (1LL << (n_bits_to_loose - 1));

#ifdef MP3_DITHERING
    scaled += triangular_dither_noise(n_bits_to_loose + 1);
#endif

    /* clip */
    if (scaled >= MAD_F_ONE)
        scaled = MAD_F_ONE - 1;
    else if (scaled < -MAD_F_ONE)
        scaled = -MAD_F_ONE;

    /* quantize */
    return (signed int)(scaled >> n_bits_to_loose);
}



/*
=================
S_MP3_PCMCopy

Copy and convert pcm data until bytecount bytes have been written.
return the position in pcm->samples.
indicate the amount of actually written bytes in wrotecnt.
=================
*/

int S_MP3_PCMCopy(byte* buf, struct mad_pcm* pcm, int bufofs,
    int sampleofs, int bytecount, int* wrotecnt)
{
    int written = 0;
    signed int sample;
    int framesize = pcm->channels * MP3_SAMPLE_WIDTH;

    // add new pcm data.
    while (framesize > 0 && written + framesize <= bytecount && sampleofs < pcm->length)
    {
        sample = S_MP3_Scale(pcm->samples[0][sampleofs]);

#ifdef Q3_BIG_ENDIAN
        // output to 16 bit big endian PCM
        buf[bufofs++] = (sample >> 8) & 0xff;
        buf[bufofs++] = sample & 0xff;
#else
        // output to 16 bit little endian PCM
        buf[bufofs++] = sample & 0xff;
        buf[bufofs++] = (sample >> 8) & 0xff;
#endif

        if (pcm->channels == 2)
        {
            sample = S_MP3_Scale(pcm->samples[1][sampleofs]);

#ifdef Q3_BIG_ENDIAN
            buf[bufofs++] = (sample >> 8) & 0xff;
            buf[bufofs++] = sample & 0xff;
#else
            buf[bufofs++] = sample & 0xff;
            buf[bufofs++] = (sample >> 8) & 0xff;
#endif
        }

        sampleofs++;
        written += framesize;
    }

    if (wrotecnt)
        *wrotecnt = written;

    return sampleofs;
}


/*
=================
S_MP3_Decode
=================
*/

// gets executed for every decoded frame.
int S_MP3_Decode(snd_stream_t* stream)
{
    struct snd_codec_mp3_info* mp3info;
    struct mad_stream* madstream;
    struct mad_frame* madframe;
    struct mad_synth* madsynth;
    struct mad_pcm* pcm;
    int cursize;
    int samplecount;
    int needcount;
    int wrote;
    int retval;

    if (!stream || !stream->ptr)
        return -1;

    mp3info = stream->ptr;
    madstream = &mp3info->madstream;
    madframe = &mp3info->madframe;

    for (;;)
    {
        if (!mad_frame_decode(madframe, madstream))
            break;

        if (madstream->error == MAD_ERROR_BUFLEN)
        {
            // we need more data. Read another chunk.
            retval = S_MP3_ReadData(stream, madstream, mp3info->encbuf, sizeof(mp3info->encbuf));
            if (retval <= 0)
                return retval;
        }
        else if (MAD_RECOVERABLE(madstream->error))
        {
            mad_stream_skip(madstream, madstream->skiplen);
        }
        else
        {
            return -1;
        }
    }

    // check whether this really is an mp3
    if (madframe->header.layer != MAD_LAYER_III)
        return -1;

    // generate pcm data
    madsynth = &mp3info->madsynth;
    mad_synth_frame(madsynth, madframe);

    pcm = &madsynth->pcm;

    // perform a few checks to see whether something changed that shouldn't.

    if (stream->info.rate != (int)pcm->samplerate ||
        stream->info.channels != pcm->channels ||
        (pcm->channels != 1 && pcm->channels != 2))
    {
        return -1;
    }
    // see whether we have got enough data now.
    cursize = pcm->length * pcm->channels * MP3_SAMPLE_WIDTH;
    needcount = mp3info->destsize - mp3info->destlen;

    // Copy exactly as many samples as required.
    samplecount = S_MP3_PCMCopy(mp3info->dest, pcm,
        mp3info->destlen, 0, needcount, &wrote);
    mp3info->destlen += wrote;

    if (samplecount < pcm->length)
    {
        // Not all samples got copied. Copy the rest into the pcm buffer.
        if (mp3info->pcmbuf && mp3info->pcmbufsize > mp3info->buflen)
        {
            samplecount = S_MP3_PCMCopy(mp3info->pcmbuf, pcm,
                mp3info->buflen,
                samplecount,
                mp3info->pcmbufsize - mp3info->buflen,
                &wrote);
            mp3info->buflen += wrote;
        }

        if (samplecount < pcm->length)
        {
            // The pcm buffer was not large enough. Make it bigger.
            int newsize;
            byte* newbuf;

            if (cursize <= 0 || mp3info->buflen < 0 || mp3info->buflen > INT_MAX - cursize)
                return -1;
            newsize = mp3info->buflen + cursize;

            newbuf = Z_Malloc(newsize);
            if (!newbuf)
                return -1;

            if (mp3info->pcmbuf)
            {
                memcpy(newbuf, mp3info->pcmbuf, mp3info->buflen);
                Z_Free(mp3info->pcmbuf);
            }

            mp3info->pcmbuf = newbuf;
            mp3info->pcmbufsize = newsize;

            samplecount = S_MP3_PCMCopy(mp3info->pcmbuf, pcm,
                mp3info->buflen,
                samplecount,
                mp3info->pcmbufsize - mp3info->buflen,
                &wrote);
            mp3info->buflen += wrote;
        }

        // we're definitely done.
        retval = 0;
    }
    else if (mp3info->destlen >= mp3info->destsize)
        retval = 0;
    else
        retval = 1;

    return retval;
}

/*************** Callback functions for quake3 ***************/

/*
=================
S_MP3_CodecOpenStream
=================
*/

snd_stream_t* S_MP3_CodecOpenStream(const char* filename)
{
    snd_stream_t* stream;
    struct snd_codec_mp3_info* mp3info;

    // Open the stream
    stream = S_CodecUtilOpen(filename, &mp3_codec);
    if (!stream)
        return NULL;
    if (stream->length <= 0)
    {
        // an empty file: closed (its handle and the stream given back)
        S_CodecUtilClose(&stream);
        return NULL;
    }

    // Run full hardened whole-stream scan (validates constant rate/channels/layer and exact sample count).
    if (S_MP3_Scanfile(stream) < 0)
    {
        S_CodecUtilClose(&stream);
        return NULL;
    }

    if (FS_Seek(stream->file, 0, FS_SEEK_SET) < 0)
    {
        S_CodecUtilClose(&stream);
        return NULL;
    }

    // Initialize the mp3 info structure.
    mp3info = Z_Malloc(sizeof(*mp3info));
    if (!mp3info)
    {
        S_CodecUtilClose(&stream);
        return NULL;
    }

    stream->ptr = mp3info;

    // initialize the libmad control structures.
    mad_stream_init(&mp3info->madstream);
    mad_frame_init(&mp3info->madframe);
    mad_synth_init(&mp3info->madsynth);

    if (S_MP3_ReadData(stream, &mp3info->madstream, mp3info->encbuf, sizeof(mp3info->encbuf)) <= 0)
    {
        S_MP3_CodecCloseStream(stream);
        return NULL;
    }

    return stream;
}

/*
=================
S_MP3_CodecCloseStream
=================
*/

// free all memory we allocated.
void S_MP3_CodecCloseStream(snd_stream_t* stream)
{
    struct snd_codec_mp3_info* mp3info;

    if (!stream)
        return;

    // free all data in our mp3info tree

    if (stream->ptr)
    {
        mp3info = stream->ptr;

        if (mp3info->pcmbuf)
            Z_Free(mp3info->pcmbuf);

        mad_synth_finish(&mp3info->madsynth);
        mad_frame_finish(&mp3info->madframe);
        mad_stream_finish(&mp3info->madstream);

        Z_Free(stream->ptr);
    }

    S_CodecUtilClose(&stream);
}

/*
=================
S_MP3_CodecReadStream
=================
*/
int S_MP3_CodecReadStream(snd_stream_t* stream, int bytes, void* buffer)
{
    struct snd_codec_mp3_info* mp3info;
    int framesize;
    int retval;

    if (!stream || !stream->ptr || !buffer || bytes <= 0)
        return 0;

    mp3info = stream->ptr;

    // Make sure we get complete frames all the way through.
    framesize = stream->info.channels * (int)stream->info.width;
    if (framesize <= 0)
        return 0;
    bytes -= bytes % framesize;
    if (bytes <= 0)
        return 0;

    if (mp3info->buflen)
    {
        if (bytes < mp3info->buflen)
        {
            // we still have enough bytes in our decoded pcm buffer
            memcpy(buffer, mp3info->pcmbuf, bytes);

            // remove the portion from our buffer.
            mp3info->buflen -= bytes;
            memmove(mp3info->pcmbuf, &mp3info->pcmbuf[bytes], mp3info->buflen);
            return bytes;
        }
        else
        {
            // copy over the samples we already have.
            memcpy(buffer, mp3info->pcmbuf, mp3info->buflen);
            mp3info->destlen = mp3info->buflen;
            mp3info->buflen = 0;
        }
    }
    else
        mp3info->destlen = 0;

    mp3info->dest = buffer;
    mp3info->destsize = bytes;

    do
    {
        retval = S_MP3_Decode(stream);
    } while (retval > 0);

    // if there was an error return nothing and latch sticky error for S_MP3_CodecLoad.
    if (retval < 0)
    {
        mp3info->error = qtrue;
        return 0;
    }

    return mp3info->destlen;
}

/*
=====================================================================
S_MP3_CodecLoad

We handle S_MP3_CodecLoad as a special case of the streaming functions
where we read the whole stream at once.
======================================================================
*/
void* S_MP3_CodecLoad(const char* filename, snd_info_t* info)
{
    snd_stream_t* stream;
    struct snd_codec_mp3_info* mp3info;
    byte* pcmbuffer;
    int64_t maxInitial;
    int64_t maxTotal;
    int64_t cap64;
    int capacity;
    int total = 0;
    int got;
    int frameBytes;

    // check if input is valid
    if (!filename || !info)
        return NULL;

    stream = S_MP3_CodecOpenStream(filename);
    if (!stream)
        return NULL;
    mp3info = stream->ptr;

    if (stream->info.channels <= 0 || stream->info.channels > 2 || stream->info.rate <= 0)
    {
        S_MP3_CodecCloseStream(stream);
        return NULL;
    }

    // copy over the info
    info->rate = stream->info.rate;
    info->width = stream->info.width;
    info->channels = stream->info.channels;
    info->dataofs = stream->info.dataofs;
    info->dataalign = 0;

    frameBytes = info->channels * (int)info->width;
    if (frameBytes <= 0)
    {
        S_MP3_CodecCloseStream(stream);
        return NULL;
    }

    // Cap initial allocation independently (2 MiB max) and grow boundedly as PCM bytes decode.
    maxInitial = (int64_t)stream->length * 64;
    if (maxInitial < 65536)
        maxInitial = 65536;
    if (maxInitial > 2 * 1024 * 1024)
        maxInitial = 2 * 1024 * 1024;

    maxTotal = (int64_t)stream->length * 128;
    if (maxTotal < 256 * 1024)
        maxTotal = 256 * 1024;
    if (maxTotal > INT_MAX)
        maxTotal = INT_MAX;

    cap64 = stream->info.size > 0 ? (int64_t)stream->info.size : 65536;
    if (cap64 > maxInitial)
        cap64 = maxInitial;
    if (cap64 < 65536)
        cap64 = 65536;
    capacity = (int)cap64;

    pcmbuffer = Hunk_AllocateTempMemory(capacity);
    if (!pcmbuffer)
    {
        S_MP3_CodecCloseStream(stream);
        return NULL;
    }

    while (total < (int)maxTotal)
    {
        int space = capacity - total;
        if (space < 32768 && capacity < (int)maxTotal)
        {
            int64_t grownCap;
            byte* grown;

            grownCap = (int64_t)capacity * 2;
            if (grownCap > maxTotal)
                grownCap = maxTotal;
            if (grownCap <= capacity)
                break;

            grown = Hunk_AllocateTempMemory((int)grownCap);
            if (!grown)
            {
                Hunk_FreeTempMemory(pcmbuffer);
                S_MP3_CodecCloseStream(stream);
                return NULL;
            }
            if (total > 0)
                memcpy(grown, pcmbuffer, (size_t)total);
            Hunk_FreeTempMemory(pcmbuffer);
            pcmbuffer = grown;
            capacity = (int)grownCap;
            space = capacity - total;
        }

        if (space > (int)maxTotal - total)
            space = (int)maxTotal - total;

        got = S_MP3_CodecReadStream(stream, space, pcmbuffer + total);
        if (got <= 0)
            break;
        total += got;
    }

    if (mp3info && mp3info->error)
    {
        Hunk_FreeTempMemory(pcmbuffer);
        S_MP3_CodecCloseStream(stream);
        return NULL;
    }

    info->size = total;
    info->samples = total / frameBytes;

    if (info->size <= 0)
    {
        // we didn't read anything at all. darn.
        Hunk_FreeTempMemory(pcmbuffer);
        pcmbuffer = NULL;
    }

    S_MP3_CodecCloseStream(stream);

    return pcmbuffer;
}

#endif
