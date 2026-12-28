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

// skeletor_loadanimation.cpp : Responsible of loading animations

#include "q_shared.h"
#include "qcommon.h"
#include "skeletor.h"

#include <limits.h>
#include <stdint.h>
#include <stdlib.h>

typedef struct {
    short int nFrameNum;
    short int nPrevFrameIndex;
    float     data[4];
} skanStageFrame_t;

static constexpr int    SKAN_MAX_STAGE_FRAMES_PER_CH = 1000000;
static constexpr size_t SKAN_MAX_TOTAL_STAGE_FRAMES  = 16u * 1024u * 1024u;

static inline void EvalStageSample(
    const skanStageFrame_t *keys, int frameCnt, int f, int& k, bool isPos, float out4[4]
)
{
    if (frameCnt <= 0 || !keys) {
        out4[0] = 0.0f;
        out4[1] = 0.0f;
        out4[2] = 0.0f;
        out4[3] = isPos ? 0.0f : 1.0f;
        return;
    }
    int idx;
    while (k < frameCnt && keys[k].nFrameNum < f) {
        k++;
    }
    if (k >= frameCnt) {
        idx = frameCnt - 1;
    } else if (keys[k].nFrameNum > f) {
        idx = keys[k].nPrevFrameIndex;
        if (idx < 0) {
            idx = 0;
        } else if (idx >= frameCnt) {
            idx = frameCnt - 1;
        }
    } else {
        idx = k;
    }
    out4[0] = keys[idx].data[0];
    out4[1] = keys[idx].data[1];
    out4[2] = keys[idx].data[2];
    out4[3] = isPos ? 0.0f : keys[idx].data[3];
}

// Check whether a staged channel evaluates identically across all frames (0 heap allocation).
static bool IsStageChannelConstant(
    const skanStageFrame_t *keys, int frameCnt, int numFrames, bool isPos, float outFirst[4]
)
{
    int k = 0;
    EvalStageSample(keys, frameCnt, 0, k, isPos, outFirst);
    if (frameCnt <= 1 || numFrames <= 1) {
        return true;
    }
    for (int f = 1; f < numFrames; f++) {
        float cur[4];
        EvalStageSample(keys, frameCnt, f, k, isPos, cur);
        if (memcmp(cur, outFirst, sizeof(cur)) != 0) {
            return false;
        }
    }
    return true;
}

// Stream staged RLE keyframes directly into frame-major dense f32 storage.
static void ExpandStageChannelStrided(
    const skanStageFrame_t *keys, int frameCnt, int numFrames, bool isPos, float *dstBase, size_t strideFloats
)
{
    int k = 0;
    for (int f = 0; f < numFrames; f++) {
        EvalStageSample(keys, frameCnt, f, k, isPos, dstBase + (size_t)f * strideFloats);
    }
}

// Build 16B-aligned Frame-Major Dense f32 cache for CHANNEL_ROTATION & CHANNEL_POSITION
// directly from staged RLE frames, and populate ary_frames ONLY for CHANNEL_VALUE (morphs).
static bool BuildDenseAnimFromStaging(
    skelAnimDataGameHeader_t *enAnim,
    const skanStageFrame_t   *stageFrames,
    const int                *stageOffsets,
    const int                *stageCounts
)
{
    const int numChannels = enAnim->nTotalChannels;
    const int numFrames   = enAnim->numFrames;
    int       i, j;

    if (numChannels == 0) {
        return true;
    }
    if (numChannels < 0 || numFrames <= 0 || !stageOffsets || !stageCounts) {
        return false;
    }

    channelType_t *types   = (channelType_t *)malloc((size_t)numChannels * sizeof(channelType_t));
    unsigned char *isConst = (unsigned char *)calloc((size_t)numChannels, 1);
    if (!types || !isConst) {
        free(isConst);
        free(types);
        return false;
    }

    int    nConstRot = 0, nConstPos = 0, nAnimRot = 0, nAnimPos = 0;
    size_t extraBytesUsed = 0;

    for (i = 0; i < numChannels; i++) {
        skanChannelHdr         *pChannel = &enAnim->ary_channels[i];
        const skanStageFrame_t *keys     = stageFrames ? (stageFrames + stageOffsets[i]) : NULL;
        const int               frameCnt = stageCounts[i];

        types[i] = GetBoneChannelType(enAnim->channelList.ChannelName(&skeletor_c::m_channelNames, i));

        switch (types[i]) {
        case CHANNEL_ROTATION:
        case CHANNEL_POSITION: {
            const bool isPos = (types[i] == CHANNEL_POSITION);
            float      firstVal[4];
            const bool c = IsStageChannelConstant(keys, frameCnt, numFrames, isPos, firstVal);
            isConst[i]   = c ? 1 : 0;
            if (isPos) {
                if (c) nConstPos++;
                else   nAnimPos++;
            } else {
                if (c) nConstRot++;
                else   nAnimRot++;
            }

            // Dense cache replaces per-channel RLE arrays for rot/pos
            pChannel->ary_frames       = NULL;
            pChannel->nFramesInChannel = 0;
            break;
        }
        case CHANNEL_NONE:
            pChannel->ary_frames       = NULL;
            pChannel->nFramesInChannel = 0;
            break;
        case CHANNEL_VALUE: {
            const size_t frameSize = (sizeof(skanGameFrame) - sizeof(skanGameFrame::pChannelData) + sizeof(float));
            if (frameCnt > SHRT_MAX) {
                free(isConst);
                free(types);
                return false;
            }
            if (frameCnt > 0 && keys) {
                const size_t allocBytes    = frameSize * (size_t)frameCnt;
                pChannel->ary_frames       = (skanGameFrame *)Skel_Alloc(allocBytes);
                if (!pChannel->ary_frames) {
                    free(isConst);
                    free(types);
                    return false;
                }
                pChannel->nFramesInChannel = (short)frameCnt;
                extraBytesUsed += allocBytes;
                for (j = 0; j < frameCnt; j++) {
                    skanGameFrame *pFrame   = (skanGameFrame *)((byte *)pChannel->ary_frames + (size_t)j * frameSize);
                    int            prevIdx  = keys[j].nPrevFrameIndex;
                    if (prevIdx < 0) {
                        prevIdx = 0;
                    } else if (prevIdx >= frameCnt) {
                        prevIdx = frameCnt - 1;
                    }
                    pFrame->nFrameNum       = keys[j].nFrameNum;
                    pFrame->nPrevFrameIndex = (short)prevIdx;
                    pFrame->pChannelData[0] = keys[j].data[0];
                }
            } else {
                pChannel->ary_frames       = NULL;
                pChannel->nFramesInChannel = 0;
            }
            break;
        }
        default:
            pChannel->ary_frames       = NULL;
            pChannel->nFramesInChannel = 0;
            break;
        }
    }

    const size_t denseChanBytes = (size_t)numChannels * sizeof(skanDenseChannel_t);
    const size_t totalFloats =
        ((size_t)nConstRot + (size_t)nConstPos + (size_t)numFrames * ((size_t)nAnimRot + (size_t)nAnimPos)) * 4;
    const size_t denseDataBytes = (totalFloats > 0) ? (totalFloats * sizeof(float) + 16) : 0;
    const size_t maxDenseBytes  = 256u * 1024u * 1024u;
    if (totalFloats > maxDenseBytes / sizeof(float)
        || denseChanBytes > maxDenseBytes
        || extraBytesUsed > maxDenseBytes
        || denseDataBytes > maxDenseBytes - denseChanBytes
        || denseChanBytes + denseDataBytes > (size_t)(INT_MAX - enAnim->nBytesUsed)
        || extraBytesUsed > (size_t)(INT_MAX - enAnim->nBytesUsed) - (denseChanBytes + denseDataBytes)) {
        free(isConst);
        free(types);
        return false;
    }

    enAnim->pDenseChannels = (skanDenseChannel_t *)Skel_Alloc(denseChanBytes);
    if (!enAnim->pDenseChannels) {
        free(isConst);
        free(types);
        return false;
    }
    memset(enAnim->pDenseChannels, 0, denseChanBytes);
    extraBytesUsed += denseChanBytes;

    if (totalFloats > 0) {
        enAnim->pDenseDataRaw = Skel_Alloc(denseDataBytes);
        if (!enAnim->pDenseDataRaw) {
            Skel_Free(enAnim->pDenseChannels);
            enAnim->pDenseChannels = NULL;
            free(isConst);
            free(types);
            return false;
        }
        extraBytesUsed += denseDataBytes;
        enAnim->pDenseData = (float *)(((uintptr_t)enAnim->pDenseDataRaw + 15u) & ~(uintptr_t)15u);

        float *pConstRot = enAnim->pDenseData;
        float *pConstPos = pConstRot + (size_t)nConstRot * 4;
        float *pAnimRot  = pConstPos + (size_t)nConstPos * 4;
        float *pAnimPos  = pAnimRot + (size_t)numFrames * (size_t)nAnimRot * 4;

        const size_t rotStride = (size_t)nAnimRot * 4;
        const size_t posStride = (size_t)nAnimPos * 4;

        int cr = 0, cp = 0, ar = 0, ap = 0;
        for (i = 0; i < numChannels; i++) {
            const skanStageFrame_t *keys     = stageFrames ? (stageFrames + stageOffsets[i]) : NULL;
            const int               frameCnt = stageCounts[i];
            if (types[i] == CHANNEL_ROTATION) {
                if (isConst[i]) {
                    float *slot = pConstRot + (size_t)cr * 4;
                    int    k    = 0;
                    EvalStageSample(keys, frameCnt, 0, k, false, slot);
                    enAnim->pDenseChannels[i].base         = slot;
                    enAnim->pDenseChannels[i].strideFloats = 0;
                    cr++;
                } else {
                    float *base = pAnimRot + (size_t)ar * 4;
                    ExpandStageChannelStrided(keys, frameCnt, numFrames, false, base, rotStride);
                    enAnim->pDenseChannels[i].base         = base;
                    enAnim->pDenseChannels[i].strideFloats = rotStride;
                    ar++;
                }
            } else if (types[i] == CHANNEL_POSITION) {
                if (isConst[i]) {
                    float *slot = pConstPos + (size_t)cp * 4;
                    int    k    = 0;
                    EvalStageSample(keys, frameCnt, 0, k, true, slot);
                    enAnim->pDenseChannels[i].base         = slot;
                    enAnim->pDenseChannels[i].strideFloats = 0;
                    cp++;
                } else {
                    float *base = pAnimPos + (size_t)ap * 4;
                    ExpandStageChannelStrided(keys, frameCnt, numFrames, true, base, posStride);
                    enAnim->pDenseChannels[i].base         = base;
                    enAnim->pDenseChannels[i].strideFloats = posStride;
                    ap++;
                }
            }
        }
    }

    enAnim->nBytesUsed += (int)extraBytesUsed;

    free(isConst);
    free(types);
    return true;
}

skelAnimDataGameHeader_t *
skeletor_c::ConvertSkelFileToGame(skelAnimDataFileHeader_t *pHeader, int iBuffLength, const char *path)
{
    int                       i, j;
    skelAnimFileFrame_t      *pFileFrame;
    skelAnimGameFrame_t      *pGameFrame;
    skelChannelName_t        *pChannelNames;
    skelAnimDataGameHeader_t *enAnim;
    skelAnimGameFrame_t      *oldFrame;
    skelAnimGameFrame_t      *newFrame;
    int                       channelIndex;

    static_assert(sizeof(skelAnimDataFileHeader_t) == 96, "Skeletor anim header size doesn't match!");
    static_assert(sizeof(skelAnimFileFrame_t) == 48, "Skeletor anim file frame size doesn't match!");

    if (!pHeader || iBuffLength < (int)sizeof(skelAnimDataFileHeader_t)) {
        return NULL;
    }

    if (pHeader->numFrames <= 0 || pHeader->numFrames > SHRT_MAX
        || pHeader->numChannels < 0 || pHeader->numChannels > MAX_GLOBAL_FROM_LOCAL) {
        return NULL;
    }

    {
        size_t framesBytes = sizeof(skelAnimDataFileHeader_t)
                           + sizeof(skelAnimFileFrame_t) * (size_t)(pHeader->numFrames - 1);
        size_t chanBytes   = sizeof(vec4_t) * (size_t)pHeader->numChannels * (size_t)pHeader->numFrames;
        size_t namesBytes  = sizeof(skelChannelName_t) * (size_t)pHeader->numChannels;

        if (framesBytes > (size_t)iBuffLength || chanBytes > (size_t)iBuffLength - framesBytes) {
            return NULL;
        }
        if (pHeader->ofsChannelNames < 0
            || (size_t)pHeader->ofsChannelNames > (size_t)iBuffLength
            || namesBytes > (size_t)iBuffLength - (size_t)pHeader->ofsChannelNames) {
            return NULL;
        }
    }

    pGameFrame = new skelAnimGameFrame_t[pHeader->numFrames];
    pFileFrame = pHeader->frame;
    newFrame   = pGameFrame;

    for (i = 0; i < pHeader->numFrames; i++) {
        vec4_t *pChannels;

        newFrame->bounds[0][0] = LittleFloat(pFileFrame->bounds[0][0]);
        newFrame->bounds[0][1] = LittleFloat(pFileFrame->bounds[0][1]);
        newFrame->bounds[0][2] = LittleFloat(pFileFrame->bounds[0][2]);
        newFrame->bounds[1][0] = LittleFloat(pFileFrame->bounds[1][0]);
        newFrame->bounds[1][1] = LittleFloat(pFileFrame->bounds[1][1]);
        newFrame->bounds[1][2] = LittleFloat(pFileFrame->bounds[1][2]);
        newFrame->radius       = LittleFloat(pFileFrame->radius);
        newFrame->delta[0]     = LittleFloat(pFileFrame->delta[0]);
        newFrame->delta[1]     = LittleFloat(pFileFrame->delta[1]);
        newFrame->delta[2]     = LittleFloat(pFileFrame->delta[2]);
        newFrame->angleDelta   = LittleFloat(pFileFrame->angleDelta);
        //
        // Load channels
        //
        newFrame->pChannels = new vec4_t[pHeader->numChannels];
        pChannels =
            (vec4_t *)((byte *)pHeader
                       + (sizeof(skelAnimDataFileHeader_t) + sizeof(skelAnimFileFrame_t) * (pHeader->numFrames - 1)
                          + sizeof(vec4_t) * pHeader->numChannels * i));
        for (j = 0; j < pHeader->numChannels; j++) {
            newFrame->pChannels[j][0] = LittleFloat(pChannels[j][0]);
            newFrame->pChannels[j][1] = LittleFloat(pChannels[j][1]);
            newFrame->pChannels[j][2] = LittleFloat(pChannels[j][2]);
            newFrame->pChannels[j][3] = LittleFloat(pChannels[j][3]);
        }

        AddToBounds(newFrame->bounds, pFileFrame->bounds);

        pFileFrame++;
        newFrame++;
    }

    enAnim                  = skelAnimDataGameHeader_t::AllocRLEChannelData(pHeader->numChannels);
    enAnim->flags           = pHeader->flags;
    enAnim->frameTime       = pHeader->frameTime;
    enAnim->totalDelta      = pHeader->totalDelta;
    enAnim->totalAngleDelta = pHeader->totalAngleDelta;
    enAnim->numFrames       = pHeader->numFrames;
    enAnim->nTotalChannels  = pHeader->numChannels;
    ClearBounds(enAnim->bounds[0], enAnim->bounds[1]);
    enAnim->m_frame = (skelAnimGameFrame_t *)Skel_Alloc(pHeader->numFrames * sizeof(skelAnimGameFrame_t));

    oldFrame = pGameFrame;
    newFrame = enAnim->m_frame;

    for (i = 0; i < pHeader->numFrames; i++) {
        newFrame->bounds[0]  = oldFrame->bounds[0];
        newFrame->bounds[1]  = oldFrame->bounds[1];
        newFrame->radius     = oldFrame->radius;
        newFrame->delta      = oldFrame->delta;
        newFrame->angleDelta = oldFrame->angleDelta;
        newFrame->pChannels  = NULL;
        AddToBounds(enAnim->bounds, oldFrame->bounds);

        oldFrame++;
        newFrame++;
    }

    enAnim->channelList.ZeroChannels();

    pChannelNames = (skelChannelName_t *)((char *)pHeader + pHeader->ofsChannelNames);

    for (i = 0; i < pHeader->numChannels; i++) {
        char chanName[sizeof(skelChannelName_t) + 1];
        memcpy(chanName, *pChannelNames, sizeof(skelChannelName_t));
        chanName[sizeof(skelChannelName_t)] = '\0';
        channelIndex = m_channelNames.RegisterChannel(chanName);
        enAnim->channelList.AddChannel(channelIndex);
        pChannelNames++;
    }

    enAnim->channelList.PackChannels();

    // Build Frame-Major Dense f32 cache directly from pGameFrame (and RLE for CHANNEL_VALUE)
    if (enAnim->nTotalChannels > 0 && enAnim->numFrames > 0) {
        const int         numCh      = enAnim->nTotalChannels;
        const int         numFr      = enAnim->numFrames;
        const size_t      totalStage = (size_t)numCh * (size_t)numFr;
        int              *offsets    = (int *)malloc((size_t)numCh * sizeof(int));
        int              *counts     = (int *)malloc((size_t)numCh * sizeof(int));
        skanStageFrame_t *stage      =
            (totalStage <= SKAN_MAX_TOTAL_STAGE_FRAMES)
                ? (skanStageFrame_t *)malloc(totalStage * sizeof(skanStageFrame_t))
                : NULL;
        bool built = false;

        if (offsets && counts && stage) {
            for (i = 0; i < numCh; i++) {
                offsets[i] = i * numFr;
                counts[i]  = numFr;
                for (j = 0; j < numFr; j++) {
                    skanStageFrame_t *sf = &stage[offsets[i] + j];
                    sf->nFrameNum        = (short)j;
                    sf->nPrevFrameIndex  = (short)(j > 0 ? j - 1 : 0);
                    sf->data[0]          = pGameFrame[j].pChannels[i][0];
                    sf->data[1]          = pGameFrame[j].pChannels[i][1];
                    sf->data[2]          = pGameFrame[j].pChannels[i][2];
                    sf->data[3]          = pGameFrame[j].pChannels[i][3];
                }
            }
            built = BuildDenseAnimFromStaging(enAnim, stage, offsets, counts);
        }
        free(stage);
        free(counts);
        free(offsets);
        if (!built) {
            for (i = 0; i < pHeader->numFrames; i++) {
                if (pGameFrame[i].pChannels) {
                    delete[] pGameFrame[i].pChannels;
                }
            }
            delete[] pGameFrame;
            skelAnimDataGameHeader_t::DeallocAnimData(enAnim);
            return NULL;
        }
    }

    if (enAnim->channelList.HasChannel(&m_channelNames, "Bip01 pos")
        && enAnim->channelList.HasChannel(&m_channelNames, "Bip01 R Foot pos")
        && enAnim->channelList.HasChannel(&m_channelNames, "Bip01 L Foot pos")) {
        enAnim->bHasDelta = true;
    } else {
        enAnim->bHasDelta = false;
    }

    if (enAnim->channelList.HasChannel(&m_channelNames, "Bip01 Spine rot")
        && enAnim->channelList.HasChannel(&m_channelNames, "Bip01 Spine1 rot")) {
        enAnim->bHasUpper = true;
    } else {
        enAnim->bHasUpper = false;
    }

    if (enAnim->channelList.HasChannel(&m_channelNames, "VISEME_Bump")
        || enAnim->channelList.HasChannel(&m_channelNames, "VISME_Cage_")
        || enAnim->channelList.HasChannel(&m_channelNames, "VISME_Earth")
        || enAnim->channelList.HasChannel(&m_channelNames, "VISME_Fave")
        || enAnim->channelList.HasChannel(&m_channelNames, "VISME_If")
        || enAnim->channelList.HasChannel(&m_channelNames, "VISME_New")
        || enAnim->channelList.HasChannel(&m_channelNames, "VISME_Ox")
        || enAnim->channelList.HasChannel(&m_channelNames, "VISME_Roar")
        || enAnim->channelList.HasChannel(&m_channelNames, "VISME_Size")
        || enAnim->channelList.HasChannel(&m_channelNames, "VISME_Though")
        || enAnim->channelList.HasChannel(&m_channelNames, "VISME_Told")
        || enAnim->channelList.HasChannel(&m_channelNames, "VISME_Wet")
        || enAnim->channelList.HasChannel(&m_channelNames, "BROW_frown")
        || enAnim->channelList.HasChannel(&m_channelNames, "BROW_R_lift")
        || enAnim->channelList.HasChannel(&m_channelNames, "BROW_lift")
        || enAnim->channelList.HasChannel(&m_channelNames, "BROW_worry")
        || enAnim->channelList.HasChannel(&m_channelNames, "EYE_blink")
        || enAnim->channelList.HasChannel(&m_channelNames, "EYES_Excited__")
        || enAnim->channelList.HasChannel(&m_channelNames, "EYES_L_squint")
        || enAnim->channelList.HasChannel(&m_channelNames, "EYES_narrow__")
        || enAnim->channelList.HasChannel(&m_channelNames, "EYES_down")
        || enAnim->channelList.HasChannel(&m_channelNames, "EYES_left")
        || enAnim->channelList.HasChannel(&m_channelNames, "EYES_right")
        || enAnim->channelList.HasChannel(&m_channelNames, "EYES_smile")
        || enAnim->channelList.HasChannel(&m_channelNames, "EYES_up__")
        || enAnim->channelList.HasChannel(&m_channelNames, "JAW_open-closed")
        || enAnim->channelList.HasChannel(&m_channelNames, "JAW_open-open")
        || enAnim->channelList.HasChannel(&m_channelNames, "LIPS_compressed")
        || enAnim->channelList.HasChannel(&m_channelNames, "MOUTH_L_smile_closed")
        || enAnim->channelList.HasChannel(&m_channelNames, "MOUTH_L_smile_open")
        || enAnim->channelList.HasChannel(&m_channelNames, "MOUTH_L_snarl_closed_")
        || enAnim->channelList.HasChannel(&m_channelNames, "MOUTH_L_snarl_open")
        || enAnim->channelList.HasChannel(&m_channelNames, "MOUTH_grimace")
        || enAnim->channelList.HasChannel(&m_channelNames, "MOUTH_smile_closed")
        || enAnim->channelList.HasChannel(&m_channelNames, "MOUTH_smile_open")
        || enAnim->channelList.HasChannel(&m_channelNames, "MOUTH_Snarl_closed")
        || enAnim->channelList.HasChannel(&m_channelNames, "MOUTH_Snarl_open")) {
        enAnim->bHasMorph = true;
    } else {
        enAnim->bHasMorph = false;
    }

    for (i = 0; i < pHeader->numFrames; i++) {
        if (pGameFrame[i].pChannels) {
            delete[] pGameFrame[i].pChannels;
        }
    }

    delete[] pGameFrame;
    return enAnim;
}

void WriteEncodedFrames(msg_t *msg, skelAnimDataGameHeader_t *enAnim)
{
    skanChannelHdr *pChannel;
    skanGameFrame  *pFrame;
    int             i, j;

    MSG_WriteLong(msg, enAnim->numFrames);
    MSG_WriteShort(msg, enAnim->nTotalChannels);

    for (i = 0; i < enAnim->nTotalChannels; i++) {
        pChannel = &enAnim->ary_channels[i];
        MSG_WriteShort(msg, pChannel->nFramesInChannel);

        for (j = 0; j < pChannel->nFramesInChannel; j++) {
            vec4_t channelData;

            pFrame = &pChannel->ary_frames[i];
            MSG_WriteShort(msg, pFrame->nFrameNum);
            MSG_WriteShort(msg, pFrame->nPrevFrameIndex);

            channelData[0] = LittleFloat(pFrame->pChannelData[0]);
            channelData[1] = LittleFloat(pFrame->pChannelData[1]);
            channelData[2] = LittleFloat(pFrame->pChannelData[2]);
            channelData[3] = LittleFloat(pFrame->pChannelData[3]);
            MSG_WriteData(msg, channelData, sizeof(vec4_t));
        }
    }

    MSG_WriteLong(msg, enAnim->nBytesUsed);
}

void skeletor_c::SaveProcessedAnim(
    skelAnimDataGameHeader_t *enAnim, const char *path, skelAnimDataFileHeader_t *pHeader
)
{
    /*
	int i;
	skelChannelName_t *pChannelNames;
	msg_t msg;
	skelAnimGameFrame_t *newFrame;
	char npath[ 128 ];
	unsigned char buf[ 2000000 ];

	// FIXME:
	// Write animation
*/
}

static bool ReadEncodedFramesEx(msg_t *msg, skelAnimDataGameHeader_t *enAnim)
{
    const int numChannels = enAnim->nTotalChannels;
    int       i, j;

    if (numChannels == 0) {
        return true;
    }
    if (numChannels < 0 || numChannels > MAX_GLOBAL_FROM_LOCAL) {
        return false;
    }

    int   *offsets = (int *)calloc((size_t)numChannels, sizeof(int));
    int   *counts  = (int *)calloc((size_t)numChannels, sizeof(int));
    size_t cap     = (size_t)numChannels * (size_t)(enAnim->numFrames > 0 && enAnim->numFrames <= 4096 ? enAnim->numFrames : 8);
    if (cap == 0) {
        cap = 64;
    } else if (cap > SKAN_MAX_TOTAL_STAGE_FRAMES) {
        cap = SKAN_MAX_TOTAL_STAGE_FRAMES;
    }
    size_t            total = 0;
    skanStageFrame_t *stage = (skanStageFrame_t *)malloc(cap * sizeof(skanStageFrame_t));
    if (!offsets || !counts || !stage) {
        free(stage);
        free(counts);
        free(offsets);
        return false;
    }

    bool ok = true;
    for (i = 0; i < numChannels; i++) {
        const char   *name     = enAnim->channelList.ChannelName(&skeletor_c::m_channelNames, i);
        channelType_t type     = GetBoneChannelType(name);
        int           frameCnt = MSG_ReadShort(msg);
        if (frameCnt < 0 || frameCnt > SKAN_MAX_STAGE_FRAMES_PER_CH || msg->readcount > msg->cursize) {
            ok = false;
            break;
        }

        offsets[i] = (int)total;
        counts[i]  = (type == CHANNEL_NONE) ? 0 : frameCnt;

        if (type != CHANNEL_NONE && total + (size_t)frameCnt > cap) {
            if ((size_t)frameCnt > SKAN_MAX_TOTAL_STAGE_FRAMES || total + (size_t)frameCnt > SKAN_MAX_TOTAL_STAGE_FRAMES) {
                ok = false;
                break;
            }
            size_t newCap = cap;
            while (total + (size_t)frameCnt > newCap) {
                newCap = (newCap < SKAN_MAX_TOTAL_STAGE_FRAMES / 2) ? (newCap * 2) : SKAN_MAX_TOTAL_STAGE_FRAMES;
            }
            skanStageFrame_t *newStage = (skanStageFrame_t *)realloc(stage, newCap * sizeof(skanStageFrame_t));
            if (!newStage) {
                ok = false;
                break;
            }
            stage = newStage;
            cap   = newCap;
        }

        switch (type) {
        case CHANNEL_ROTATION:
            for (j = 0; j < frameCnt; j++) {
                skanStageFrame_t *sf = &stage[total++];
                sf->nFrameNum        = MSG_ReadShort(msg);
                sf->nPrevFrameIndex  = MSG_ReadShort(msg);
                sf->data[0]          = MSG_ReadFloat(msg);
                sf->data[1]          = MSG_ReadFloat(msg);
                sf->data[2]          = MSG_ReadFloat(msg);
                sf->data[3]          = MSG_ReadFloat(msg);
            }
            break;
        case CHANNEL_POSITION:
            for (j = 0; j < frameCnt; j++) {
                skanStageFrame_t *sf = &stage[total++];
                sf->nFrameNum        = MSG_ReadShort(msg);
                sf->nPrevFrameIndex  = MSG_ReadShort(msg);
                sf->data[0]          = MSG_ReadFloat(msg);
                sf->data[1]          = MSG_ReadFloat(msg);
                sf->data[2]          = MSG_ReadFloat(msg);
                sf->data[3]          = 0.0f;
            }
            break;
        case CHANNEL_VALUE:
            for (j = 0; j < frameCnt; j++) {
                skanStageFrame_t *sf = &stage[total++];
                sf->nFrameNum        = MSG_ReadShort(msg);
                sf->nPrevFrameIndex  = MSG_ReadShort(msg);
                sf->data[0]          = MSG_ReadFloat(msg);
                sf->data[1]          = 0.0f;
                sf->data[2]          = 0.0f;
                sf->data[3]          = 0.0f;
            }
            break;
        case CHANNEL_NONE:
        default:
            break;
        }
        if (msg->readcount > msg->cursize) {
            ok = false;
            break;
        }
    }

    if (ok) {
        ok = BuildDenseAnimFromStaging(enAnim, stage, offsets, counts);
    }
    free(stage);
    free(counts);
    free(offsets);
    return ok;
}

skelAnimDataGameHeader_t *skeletor_c::LoadProcessedAnim(const char *path, void *buffer, int len, const char *name)
{
    skelAnimDataGameHeader_t *enAnim;
    int                       i, j;
    msg_t                     msg;
    int                       numChannels;
    skelAnimGameFrame_t      *newFrame;

    if (!buffer || len <= 0) {
        return NULL;
    }

    MSG_Init(&msg, (byte *)buffer, len);
    msg.cursize = len;
    MSG_BeginReading(&msg);

    numChannels = MSG_ReadLong(&msg);
    if (numChannels < 0 || numChannels > MAX_GLOBAL_FROM_LOCAL) {
        return NULL;
    }
    enAnim                  = skelAnimDataGameHeader_t::AllocRLEChannelData(numChannels);
    enAnim->flags           = MSG_ReadLong(&msg);
    enAnim->frameTime       = MSG_ReadFloat(&msg);
    enAnim->totalDelta[0]   = MSG_ReadFloat(&msg);
    enAnim->totalDelta[1]   = MSG_ReadFloat(&msg);
    enAnim->totalDelta[2]   = MSG_ReadFloat(&msg);
    enAnim->totalAngleDelta = MSG_ReadFloat(&msg);
    enAnim->numFrames       = MSG_ReadLong(&msg);
    {
        int readChannels = MSG_ReadShort(&msg);
        enAnim->bHasDelta       = MSG_ReadByte(&msg) != 0;
        enAnim->bHasUpper       = MSG_ReadByte(&msg) != 0;
        enAnim->bHasMorph       = MSG_ReadByte(&msg) != 0;

        if (enAnim->numFrames <= 0 || enAnim->numFrames > SHRT_MAX
            || readChannels < 0 || readChannels > numChannels) {
            skelAnimDataGameHeader_t::DeallocAnimData(enAnim);
            return NULL;
        }
        enAnim->nTotalChannels = (short)readChannels;
    }

    newFrame        = (skelAnimGameFrame_t *)Skel_Alloc(enAnim->numFrames * sizeof(skelAnimGameFrame_t));
    enAnim->m_frame = newFrame;

    for (i = 0; i < enAnim->numFrames; i++) {
        newFrame->bounds[0][0] = MSG_ReadFloat(&msg);
        newFrame->bounds[0][1] = MSG_ReadFloat(&msg);
        newFrame->bounds[0][2] = MSG_ReadFloat(&msg);
        newFrame->bounds[1][0] = MSG_ReadFloat(&msg);
        newFrame->bounds[1][1] = MSG_ReadFloat(&msg);
        newFrame->bounds[1][2] = MSG_ReadFloat(&msg);
        newFrame->radius       = MSG_ReadFloat(&msg);
        newFrame->delta[0]     = MSG_ReadFloat(&msg);
        newFrame->delta[1]     = MSG_ReadFloat(&msg);
        newFrame->delta[2]     = MSG_ReadFloat(&msg);
        newFrame->angleDelta   = MSG_ReadFloat(&msg);
        newFrame->pChannels    = NULL;
        newFrame++;
    }

    enAnim->bounds[0][0] = MSG_ReadFloat(&msg);
    enAnim->bounds[0][1] = MSG_ReadFloat(&msg);
    enAnim->bounds[0][2] = MSG_ReadFloat(&msg);
    enAnim->bounds[1][0] = MSG_ReadFloat(&msg);
    enAnim->bounds[1][1] = MSG_ReadFloat(&msg);
    enAnim->bounds[1][2] = MSG_ReadFloat(&msg);

    {
        int numFrames2    = MSG_ReadLong(&msg);
        int readChannels2 = MSG_ReadShort(&msg);
        if (numFrames2 != enAnim->numFrames || readChannels2 < 0 || readChannels2 > numChannels) {
            skelAnimDataGameHeader_t::DeallocAnimData(enAnim);
            return NULL;
        }
        enAnim->nTotalChannels = (short)readChannels2;
    }

    // Single-pass Huffman decode: read all channel RLE records ONCE into a staging buffer,
    // then read nBytesUsed + channel names from the same stream, then build the dense cache.
    {
        const int         nTotal  = enAnim->nTotalChannels;
        int              *offsets = (int *)calloc((size_t)(nTotal > 0 ? nTotal : 1), sizeof(int));
        int              *counts  = (int *)calloc((size_t)(nTotal > 0 ? nTotal : 1), sizeof(int));
        size_t            cap     = (size_t)(nTotal > 0 ? nTotal : 1) * 8;
        size_t            total   = 0;
        skanStageFrame_t *stage   = (skanStageFrame_t *)malloc(cap * sizeof(skanStageFrame_t));

        if (!offsets || !counts || !stage) {
            free(stage);
            free(counts);
            free(offsets);
            skelAnimDataGameHeader_t::DeallocAnimData(enAnim);
            return NULL;
        }

        for (i = 0; i < nTotal; i++) {
            int    frameCnt = MSG_ReadShort(&msg);
            vec4_t channelData;

            if (frameCnt < 0 || frameCnt > SKAN_MAX_STAGE_FRAMES_PER_CH
                || msg.readcount > msg.cursize
                || (size_t)frameCnt > SKAN_MAX_TOTAL_STAGE_FRAMES
                || total + (size_t)frameCnt > SKAN_MAX_TOTAL_STAGE_FRAMES) {
                free(stage);
                free(counts);
                free(offsets);
                skelAnimDataGameHeader_t::DeallocAnimData(enAnim);
                return NULL;
            }

            offsets[i] = (int)total;
            counts[i]  = frameCnt;

            if (total + (size_t)frameCnt > cap) {
                size_t newCap = cap;
                while (total + (size_t)frameCnt > newCap) {
                    newCap = (newCap < SKAN_MAX_TOTAL_STAGE_FRAMES / 2) ? (newCap * 2) : SKAN_MAX_TOTAL_STAGE_FRAMES;
                }
                skanStageFrame_t *newStage = (skanStageFrame_t *)realloc(stage, newCap * sizeof(skanStageFrame_t));
                if (!newStage) {
                    free(stage);
                    free(counts);
                    free(offsets);
                    skelAnimDataGameHeader_t::DeallocAnimData(enAnim);
                    return NULL;
                }
                stage = newStage;
                cap   = newCap;
            }

            for (j = 0; j < frameCnt; j++) {
                skanStageFrame_t *sf = &stage[total++];
                sf->nFrameNum        = MSG_ReadShort(&msg);
                sf->nPrevFrameIndex  = MSG_ReadShort(&msg);
                MSG_ReadData(&msg, channelData, sizeof(vec4_t));
                sf->data[0] = LittleFloat(channelData[0]);
                sf->data[1] = LittleFloat(channelData[1]);
                sf->data[2] = LittleFloat(channelData[2]);
                sf->data[3] = LittleFloat(channelData[3]);
            }
            if (msg.readcount > msg.cursize) {
                free(stage);
                free(counts);
                free(offsets);
                skelAnimDataGameHeader_t::DeallocAnimData(enAnim);
                return NULL;
            }
        }

        enAnim->nBytesUsed = MSG_ReadLong(&msg);

        numChannels = MSG_ReadLong(&msg);
        if (numChannels != nTotal || numChannels > MAX_GLOBAL_FROM_LOCAL || msg.readcount > msg.cursize) {
            free(stage);
            free(counts);
            free(offsets);
            skelAnimDataGameHeader_t::DeallocAnimData(enAnim);
            return NULL;
        }
        enAnim->channelList.ZeroChannels();

        for (i = 0; i < numChannels; i++) {
            const char *chanName = MSG_ReadString(&msg);
            if (msg.readcount > msg.cursize) {
                free(stage);
                free(counts);
                free(offsets);
                skelAnimDataGameHeader_t::DeallocAnimData(enAnim);
                return NULL;
            }

            if (enAnim->channelList.AddChannel(m_channelNames.RegisterChannel(chanName)) != i) {
                Com_Printf("^~^~^ Animation '%s' has duplicate channel '%s'\n", path, chanName);
            }
        }

        const bool built = BuildDenseAnimFromStaging(enAnim, stage, offsets, counts);
        free(stage);
        free(counts);
        free(offsets);
        if (!built) {
            skelAnimDataGameHeader_t::DeallocAnimData(enAnim);
            return NULL;
        }
    }
    return enAnim;
}

skelAnimDataGameHeader_t *skeletor_c::LoadProcessedAnimEx(const char *path, void *buffer, int len, const char *name)
{
    skelAnimDataGameHeader_t *enAnim;
    int                       i;
    msg_t                     msg;
    int                       numChannels;
    skelAnimGameFrame_t      *newFrame;

    if (!buffer || len <= 0) {
        return NULL;
    }

    MSG_Init(&msg, (byte *)buffer, len);
    msg.cursize = len;
    MSG_BeginReading(&msg);

    numChannels = MSG_ReadShort(&msg);
    if (numChannels < 0 || numChannels > MAX_GLOBAL_FROM_LOCAL) {
        return NULL;
    }
    enAnim      = skelAnimDataGameHeader_t::AllocRLEChannelData(numChannels);
    enAnim->channelList.ZeroChannels();
    enAnim->flags           = MSG_ReadLong(&msg);
    enAnim->frameTime       = MSG_ReadFloat(&msg);
    enAnim->totalDelta[0]   = MSG_ReadFloat(&msg);
    enAnim->totalDelta[1]   = MSG_ReadFloat(&msg);
    enAnim->totalDelta[2]   = MSG_ReadFloat(&msg);
    enAnim->totalAngleDelta = MSG_ReadFloat(&msg);
    enAnim->numFrames       = MSG_ReadLong(&msg);
    enAnim->bHasDelta       = MSG_ReadByte(&msg) != 0;
    enAnim->bHasUpper       = MSG_ReadByte(&msg) != 0;
    enAnim->bHasMorph       = MSG_ReadByte(&msg) != 0;

    if (enAnim->numFrames <= 0 || enAnim->numFrames > SHRT_MAX || msg.readcount > msg.cursize) {
        skelAnimDataGameHeader_t::DeallocAnimData(enAnim);
        return NULL;
    }

    for (i = 0; i < enAnim->nTotalChannels; i++) {
        const char *chanName = MSG_ReadString(&msg);
        if (msg.readcount > msg.cursize) {
            skelAnimDataGameHeader_t::DeallocAnimData(enAnim);
            return NULL;
        }
        enAnim->channelList.AddChannel(m_channelNames.RegisterChannel(chanName));
    }

    newFrame        = (skelAnimGameFrame_t *)Skel_Alloc(enAnim->numFrames * sizeof(skelAnimGameFrame_t));
    enAnim->m_frame = newFrame;

    for (i = 0; i < enAnim->numFrames; i++) {
        newFrame->bounds[0][0] = MSG_ReadFloat(&msg);
        newFrame->bounds[0][1] = MSG_ReadFloat(&msg);
        newFrame->bounds[0][2] = MSG_ReadFloat(&msg);
        newFrame->bounds[1][0] = MSG_ReadFloat(&msg);
        newFrame->bounds[1][1] = MSG_ReadFloat(&msg);
        newFrame->bounds[1][2] = MSG_ReadFloat(&msg);
        newFrame->radius       = MSG_ReadFloat(&msg);
        newFrame->delta[0]     = MSG_ReadFloat(&msg);
        newFrame->delta[1]     = MSG_ReadFloat(&msg);
        newFrame->delta[2]     = MSG_ReadFloat(&msg);
        newFrame->angleDelta   = MSG_ReadFloat(&msg);
        newFrame->pChannels    = NULL;
        newFrame++;
    }

    enAnim->bounds[0][0] = MSG_ReadFloat(&msg);
    enAnim->bounds[0][1] = MSG_ReadFloat(&msg);
    enAnim->bounds[0][2] = MSG_ReadFloat(&msg);
    enAnim->bounds[1][0] = MSG_ReadFloat(&msg);
    enAnim->bounds[1][1] = MSG_ReadFloat(&msg);
    enAnim->bounds[1][2] = MSG_ReadFloat(&msg);
    if (!ReadEncodedFramesEx(&msg, enAnim)) {
        skelAnimDataGameHeader_t::DeallocAnimData(enAnim);
        return NULL;
    }

    return enAnim;
}
