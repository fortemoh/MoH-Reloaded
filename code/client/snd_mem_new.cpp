/*
===========================================================================
Copyright (C) 2024 the OpenMoHAA team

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

#include "snd_local.h"
#include "cl_ui.h"
#include <limits.h>
#include <stdint.h>

byte *data_p;
byte *iff_end;
byte *last_chunk;
byte *iff_data;
int   iff_chunk_len;

/*
==============
GetLittleShort
==============
*/
short int GetLittleShort()
{
    union {
        short value;
        byte  bytes[2];
    } val;

#ifdef Q3_LITTLE_ENDIAN
    val.bytes[0] = data_p[0];
    val.bytes[1] = data_p[1];
#else
    val.bytes[0] = data_p[1];
    val.bytes[1] = data_p[0];
#endif

    data_p += sizeof(short);
    return val.value;
}

/*
==============
GetLittleLong
==============
*/
int GetLittleLong()
{
    union {
        int  value;
        byte bytes[4];
    } val;

#ifdef Q3_LITTLE_ENDIAN
    val.bytes[0] = data_p[0];
    val.bytes[1] = data_p[1];
    val.bytes[2] = data_p[2];
    val.bytes[3] = data_p[3];
#else
    val.bytes[0] = data_p[3];
    val.bytes[1] = data_p[2];
    val.bytes[2] = data_p[1];
    val.bytes[3] = data_p[0];
#endif

    data_p += sizeof(int);
    return val.value;
}

/*
==============
SetLittleShort
==============
*/
void SetLittleShort(int i)
{
    union {
        short value;
        byte  bytes[2];
    } val;

    val.value = i;

#ifdef Q3_LITTLE_ENDIAN
    data_p[0] = val.bytes[0];
    data_p[1] = val.bytes[1];
#else
    data_p[0] = val.bytes[1];
    data_p[1] = val.bytes[0];
#endif

    data_p += sizeof(short);
}

/*
==============
SetLittleLong
==============
*/
void SetLittleLong(int i)
{
    union {
        int  value;
        byte bytes[4];
    } val;

    val.value = i;

#ifdef Q3_LITTLE_ENDIAN
    data_p[0] = val.bytes[0];
    data_p[1] = val.bytes[1];
    data_p[2] = val.bytes[2];
    data_p[3] = val.bytes[3];
#else
    data_p[0] = val.bytes[3];
    data_p[1] = val.bytes[2];
    data_p[2] = val.bytes[1];
    data_p[3] = val.bytes[0];
#endif

    data_p += sizeof(int);
}

/*
==============
FindNextChunk
==============
*/
void FindNextChunk(const char *name)
{
    int value;

    while (1) {
        data_p = last_chunk;

        if (!last_chunk || !iff_end || iff_end - last_chunk < 8) {
            break;
        }

        data_p = last_chunk + 4;
        value  = GetLittleLong();

        iff_chunk_len = value;
        if (value < 0) {
            break;
        }

        data_p -= 8;
        {
            const size_t padded = ((size_t)value + 1u) & ~1u;
            const size_t avail  = (size_t)(iff_end - data_p);
            last_chunk          = (padded > avail || 8u + padded > avail) ? iff_end : data_p + 8u + padded;
        }
        if (!strncmp((const char *)data_p, name, 4u)) {
            return;
        }
    }

    data_p = NULL;
}

/*
==============
FindChunk
==============
*/
void FindChunk(const char *name)
{
    last_chunk = iff_data;
    FindNextChunk(name);
}

/*
==============
GetWavinfo
==============
*/
wavinfo_t GetWavinfo(const char *name, byte *wav, int wavlength)
{
    wavinfo_t info;
    int       samples;
    int       bytealign;
    int       bits;
    int       rate;

    memset(&info, 0, sizeof(wavinfo_t));

    if (!wav || wavlength < 12) {
        return info;
    }

    iff_data = wav;
    iff_end  = &wav[wavlength];
    FindChunk("RIFF");

    if (!data_p || iff_end - data_p < 12 || strncmp((const char *)data_p + 8, "WAVE", 4u)) {
        Com_Printf("Missing RIFF/WAVE chunks\n");
        return info;
    }

    iff_data = data_p + 12;
    FindChunk("fmt ");
    if (!data_p || iff_chunk_len < 16 || iff_end - data_p < 24) {
        Com_Printf("Missing fmt chunk\n");
        return info;
    }

    data_p += 8;

    info.format   = (unsigned short)GetLittleShort();
    info.channels = (unsigned short)GetLittleShort();
    rate          = GetLittleLong();
    data_p += 4;
    bytealign = (unsigned short)GetLittleShort();
    bits      = (unsigned short)GetLittleShort();

    if ((info.format != 1 && info.format != 17) || (info.channels != 1 && info.channels != 2) || rate <= 0
        || rate > 768000) {
        Com_Printf("Microsoft PCM format only\n");
        memset(&info, 0, sizeof(wavinfo_t));
        return info;
    }

    info.rate  = (float)rate;
    info.width = (float)bits / 8.f;

    if (info.format == 17) {
        if (bits != 4 || bytealign < 4 * info.channels || (bytealign % (4 * info.channels)) != 0) {
            memset(&info, 0, sizeof(wavinfo_t));
            return info;
        }

        FindChunk("data");
        if (!data_p || iff_end - data_p < 8) {
            Com_Printf("Missing data chunk\n");
            memset(&info, 0, sizeof(wavinfo_t));
            return info;
        }

        data_p += 4;
        iff_chunk_len = GetLittleLong();
        if (iff_chunk_len < 0) {
            memset(&info, 0, sizeof(wavinfo_t));
            return info;
        }
        // Added in the Metal port
        //  Not past the end of the file (a cut file's data chunk claims more)
        if (iff_chunk_len > iff_end - data_p) {
            iff_chunk_len = (int)(iff_end - data_p);
        }
        if (iff_chunk_len <= 0) {
            memset(&info, 0, sizeof(wavinfo_t));
            return info;
        }

        samples        = (int)((int64_t)iff_chunk_len * bits / 8);
        info.samples   = samples;
        info.dataofs   = (int)(data_p - wav);
        info.datasize  = iff_chunk_len - bytealign + info.dataofs;
        info.dataalign = (bytealign / info.channels - 4) / 4 * 8 + 1;
        if (info.dataalign <= 1) {
            memset(&info, 0, sizeof(wavinfo_t));
            return info;
        }
    } else {
        if (bits != 8 && bits != 16) {
            memset(&info, 0, sizeof(wavinfo_t));
            return info;
        }

        FindChunk("data");
        if (!data_p || iff_end - data_p < 8) {
            Com_Printf("Missing data chunk\n");
            memset(&info, 0, sizeof(wavinfo_t));
            return info;
        }

        data_p += 4;
        iff_chunk_len = GetLittleLong();
        if (iff_chunk_len < 0) {
            memset(&info, 0, sizeof(wavinfo_t));
            return info;
        }
        // Added in the Metal port
        //  Not past the end of the file (a cut file's data chunk claims more)
        if (iff_chunk_len > iff_end - data_p) {
            iff_chunk_len = (int)(iff_end - data_p);
        }
        if (iff_chunk_len <= 0) {
            memset(&info, 0, sizeof(wavinfo_t));
            return info;
        }
        samples = iff_chunk_len / (bits / 8);
        if (samples <= 0) {
            memset(&info, 0, sizeof(wavinfo_t));
            return info;
        }

        info.samples   = samples;
        info.dataofs   = (int)(data_p - wav);
        info.datasize  = iff_chunk_len;
        info.dataalign = 1;
    }

    return info;
}

/*
==============
DownSampleWav
==============
*/
qboolean DownSampleWav(wavinfo_t *info, byte *wav, int wavlength, int newkhz, byte **newdata)
{
    int   newdatasize;
    byte *datap;
    int   i;
    int   ii;
    int   error;
    int   width;
    int   oldsamples;
    int   oldrate;

    if (!info || !wav || !newdata || newkhz <= 0) {
        return 0;
    }

    if (info->channels != 1) {
        Com_DPrintf("Could not downsample WAV file. Stereo WAVs not supported!\n");
        return 0;
    }

    if (info->format != 1 || info->dataofs <= 0 || info->dataofs > wavlength || info->samples <= 0) {
        Com_DPrintf("Could not downsample WAV file. Not PCM format!\n");
        return 0;
    }

    width = (int)info->width;
    if ((width != 1 && width != 2) || (int64_t)info->samples * width > (int64_t)(wavlength - info->dataofs)) {
        return 0;
    }

    if (info->rate <= newkhz) {
        return 0;
    }

    newdatasize = 0;
    datap       = &wav[info->dataofs];
    error       = 0;
    for (i = 0; i < info->samples; i++) {
        error += newkhz;
        while (error > info->rate) {
            error -= info->rate;
            if (newdatasize > INT_MAX - info->dataofs - width) {
                return 0;
            }
            newdatasize += width;
        }
    }
    if (newdatasize <= 0) {
        return 0;
    }

    oldsamples = info->samples;
    oldrate    = (int)info->rate;
    const int newsamples = newdatasize / width;
    newdatasize += info->dataofs;

    *newdata = (byte *)Z_TagMalloc(newdatasize, TAG_SOUND);
    if (!*newdata) {
        return 0;
    }
    memcpy(*newdata, wav, info->dataofs);

    iff_data = *newdata;
    iff_end  = *newdata + newdatasize;
    FindChunk("RIFF");

    if (!data_p || iff_end - data_p < 12 || strncmp((const char *)data_p + 8, "WAVE", 4u)) {
        Com_DPrintf("Missing RIFF/WAVE chunks\n");
        Z_Free(*newdata);
        *newdata = NULL;
        return 0;
    }

    iff_data = data_p + 12;
    FindChunk("fmt ");
    if (!data_p || iff_end - data_p < 16) {
        Com_DPrintf("Missing fmt chunk\n");
        Z_Free(*newdata);
        *newdata = NULL;
        return 0;
    }

    data_p += 12;
    SetLittleLong(newkhz);

    FindChunk("data");
    if (!data_p || iff_end - data_p < 8) {
        Com_DPrintf("Missing data chunk\n");
        Z_Free(*newdata);
        *newdata = NULL;
        return 0;
    }

    data_p += 4;
    SetLittleLong(newsamples * width);

    error = 0;
    for (i = 0; i < oldsamples; i++) {
        error += newkhz;
        while (error > oldrate) {
            error -= oldrate;
            for (ii = 0; ii < width; ii++) {
                data_p[ii] = datap[ii];
            }

            data_p += width;
        }

        datap += width;
    }

    assert(iff_end - data_p == 0);

    info->samples = newsamples;
    info->rate    = (float)newkhz;

    return newdatasize;
}

/*
==============
DownSampleWav_MILES
==============
*/
int DownSampleWav_MILES(wavinfo_t *info, byte *wav, int wavlength, int newkhz, byte **newdata)
{
    // Fallback to software downsampling
    return DownSampleWav(info, wav, wavlength, newkhz, newdata);
}

/*
==============
S_LoadSound
==============
*/
qboolean S_LoadSound(const char *fileName, sfx_t *sfx, int streamed, qboolean force_load)
{
    int          size;
    fileHandle_t file_handle;
    char         tempName[MAX_RES_NAME + 1];
    int          realKhz;

    sfx->buffer = 0;

    if (fileName[0] == '*') {
        return qfalse;
    }

    if (streamed) {
        sfx->length = 5000;
        sfx->width  = 1;
        sfx->iFlags |= SFX_FLAG_STREAMED;
        sfx->time_length = 5000.0;
        sfx->data        = NULL;
        return qtrue;
    }

    if (clc.state != CA_LOADING && !force_load) {
        Com_Printf("**************S_LoadSound: %s\n", fileName);
    }

    size = FS_FOpenFileRead(fileName, &file_handle, qfalse, qtrue);
    if (strstr(fileName, ".mp3")) {
        // Preserve the normal file lookup and fallback for missing or empty files.
        // S_NATIVE_CreateSfx reads the payload through the codec on the game thread.
        if (file_handle) {
            FS_FCloseFile(file_handle);
        }
        if (size <= 0) {
            return qfalse;
        }
        sfx->info   = {};
        sfx->length = size;
        sfx->width  = 1;
        sfx->iFlags |= SFX_FLAG_MP3;
        return qtrue;
    }

    if (size <= 0) {
        void *builtin;

        if (file_handle) {
            FS_FCloseFile(file_handle);
        }
        // Added: one compiled into the client when no file on disk or in a pak has the name (FS_ReadFile reads
        // those; the hitmarker's sounds on macOS, cmake/client.cmake)
        size = FS_ReadFile(fileName, &builtin);
        if (size <= 0) {
            return qfalse;
        }
        sfx->data = (byte *)Z_TagMalloc(size, TAG_SOUND);
        Com_Memcpy(sfx->data, builtin, size);
        FS_FreeFile(builtin);
    } else {
        sfx->data = (byte *)Z_TagMalloc(size, TAG_SOUND);

        FS_Read(sfx->data, size, file_handle);
        FS_FCloseFile(file_handle);
    }
    sfx->info = GetWavinfo(fileName, sfx->data, size);

    if (sfx->info.channels != 1 && !streamed) {
        Com_Printf("%s is a stereo wav file\n", fileName);
        Z_Free(sfx->data);
        sfx->data = NULL;
        return qfalse;
    }

    if (!sfx->info.dataofs) {
        sfx->iFlags |= SFX_FLAG_NO_OFFSET;
    }

    switch (s_khz->integer) {
    case 11:
        realKhz = 11025;
        break;
    case 22:
    default:
        realKhz = 22050;
        break;
    case 44:
        realKhz = 44100;
        break;
    }

    if (!(sfx->iFlags & SFX_FLAG_STREAMED) && realKhz < sfx->info.rate) {
        byte *newdata;
        int   newdatasize;

        newdata = NULL;
        if (sfx->iFlags & SFX_FLAG_NO_OFFSET) {
            newdatasize = DownSampleWav_MILES(&sfx->info, sfx->data, size, realKhz, &newdata);
        } else {
            newdatasize = DownSampleWav(&sfx->info, sfx->data, size, realKhz, &newdata);
        }

        if (newdatasize) {
            Z_Free(sfx->data);
            sfx->data          = newdata;
            sfx->info.datasize = newdatasize;
        }
    }

    sfx->length      = sfx->info.samples;
    sfx->width       = sfx->info.width;
    sfx->time_length = sfx->info.samples / sfx->info.rate * 1000.f;

    if (sfx->iFlags & SFX_FLAG_STREAMED) {
        Z_Free(sfx->data);
        sfx->data = NULL;
    }

    Com_sprintf(tempName, sizeof(tempName), "k%s", fileName);
    UI_LoadResource(tempName);

    if (strstr(fileName, "sound/null.wav")) {
        sfx->iFlags |= SFX_FLAG_NULL;
        return qtrue;
    }

    return qtrue;
}
