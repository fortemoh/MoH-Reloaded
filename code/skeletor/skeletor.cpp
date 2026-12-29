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

// skeletor.cpp : Skeletor

#include "q_shared.h"
#include "qcommon.h"
#include "skeletor.h"
#include "../corepp/tiki.h"

#include <stdint.h>
#include <stdlib.h>

#if defined(__aarch64__) || defined(__ARM_NEON)
#include <arm_neon.h>
#elif defined(_M_ARM64)
#include <arm64_neon.h>
#endif

#define EPSILON 0.000000000001f

static unsigned int s_nextAnimGeneration = 1;

static inline unsigned int NextAnimGeneration(void)
{
    unsigned int gen = s_nextAnimGeneration++;
    if (gen == 0) {
        gen = s_nextAnimGeneration++;
    }
    return gen;
}

ChannelNameTable *skeletor_c::ChannelNames()
{
    return &m_channelNames;
}

int skelAnimDataGameHeader_s::GetFrameNums(
    float timeSeconds, float timeTolerance, int *beforeFrame, int *afterFrame, float *beforeWeight, float *afterWeight
)
{
    int frameNum1;
    int frameNum2;

    frameNum1 = (int)(timeSeconds / frameTime);
    if (frameNum1 < 0) {
        // Fixed in OPM
        //  Prevent negative frame numbers
        frameNum1 = 0;
    }
    frameNum2 = frameNum1 + 1;

    *afterWeight = (timeSeconds / frameTime) - (float)frameNum1;

    if ((1.0 - *afterWeight) * frameTime < timeTolerance || *afterWeight * frameTime < timeTolerance) {
        if (*afterWeight > 0.5) {
            frameNum1++;
        }

        if (frameNum1 >= numFrames) {
            if ((flags & TAF_DELTADRIVEN)) {
                frameNum1 %= numFrames;
            } else {
                frameNum1 = numFrames - 1;
            }
        }

        *beforeFrame  = frameNum1;
        *beforeWeight = 1.0;
        *afterFrame   = 0;
        *afterWeight  = 0.0;

        return 1;
    } else if (frameNum2 >= numFrames) {
        if ((flags & TAF_DELTADRIVEN)) {
            frameNum2 %= numFrames;
        } else {
            frameNum2 = numFrames - 1;
        }

        if (frameNum1 >= numFrames) {
            if ((flags & TAF_DELTADRIVEN)) {
                frameNum1 %= numFrames;
            } else {
                *beforeFrame  = numFrames - 1;
                *beforeWeight = 1.0;
                return 1;
            }
        }
    }

    *beforeFrame  = frameNum1;
    *afterFrame   = frameNum2;
    *beforeWeight = 1.0 - *afterWeight;

    return 2;
}

SkelVec3 skelAnimDataGameHeader_s::GetDeltaOverTime(float time1, float time2)
{
    float    deltaWeight1;
    int      frameNum1;
    float    deltaWeight2;
    int      frameNum2;
    SkelVec3 delta;
    int      currFrame;
    float    s, d;

    deltaWeight1 = time1 / frameTime;
    deltaWeight2 = time2 / frameTime;
    frameNum1    = ceil(deltaWeight1);
    frameNum2    = ceil(deltaWeight2);

    d = frameNum1 - deltaWeight1;
    s = 1.0 - (frameNum2 - deltaWeight2);

    if (frameNum1 < frameNum2) {
        delta = m_frame[frameNum1 % numFrames].delta;
        VectorScale(delta, d, delta);

        for (currFrame = frameNum1 + 1; currFrame < frameNum2; currFrame++) {
            delta += m_frame[currFrame % numFrames].delta;
        }

        delta.x += m_frame[frameNum2 % numFrames].delta.x * s;
        delta.y += m_frame[frameNum2 % numFrames].delta.y * s;
        delta.z += m_frame[frameNum2 % numFrames].delta.z * s;
    } else {
        s       = s - (1.0 - d);
        delta.x = m_frame[frameNum2 % numFrames].delta.x * s;
        delta.y = m_frame[frameNum2 % numFrames].delta.y * s;
        delta.z = m_frame[frameNum2 % numFrames].delta.z * s;
    }

    if (delta.x > -0.001f && delta.x < 0.001f) {
        delta.x = 0;
    }
    if (delta.y > -0.001f && delta.y < 0.001f) {
        delta.y = 0;
    }
    if (delta.z > -0.001f && delta.z < 0.001f) {
        delta.z = 0;
    }

    return delta;
}

float skelAnimDataGameHeader_s::GetAngularDeltaOverTime(float time1, float time2)
{
    float deltaWeight1;
    int   frameNum1;
    float deltaWeight2;
    int   frameNum2;
    float delta;
    int   currFrame;
    float s, d;

    deltaWeight1 = time1 / frameTime;
    deltaWeight2 = time2 / frameTime;
    frameNum1    = ceil(deltaWeight1);
    frameNum2    = ceil(deltaWeight2);

    d     = frameNum1 - deltaWeight1;
    s     = 1.0 - (frameNum2 - deltaWeight2);
    delta = 0;

    if (frameNum1 < frameNum2) {
        delta = m_frame[frameNum1 % numFrames].angleDelta * d;

        for (currFrame = frameNum1 + 1; currFrame < frameNum2; currFrame++) {
            delta += m_frame[currFrame % numFrames].angleDelta;
        }

        delta += m_frame[frameNum2 % numFrames].angleDelta * s;
    } else {
        s     = s - (1.0 - d);
        delta = m_frame[frameNum2 % numFrames].angleDelta * s;
    }

    if (delta > -0.001f && delta < 0.001f) {
        delta = 0;
    }

    return delta;
}

skelAnimDataGameHeader_t *skelAnimDataGameHeader_s::AllocAnimData(size_t numFrames, size_t numChannels)
{
    skelAnimDataGameHeader_t *data;

    const size_t animSize =
        sizeof(skelAnimDataGameHeader_t) + (16 * (3 * numFrames - 3)) + 16 * numChannels * numFrames;

    data        = (skelAnimDataGameHeader_t *)Skel_Alloc(animSize);
    data->flags = 0;
    data->channelList.InitChannels();
    data->nBytesUsed     = animSize;
    data->numFrames      = numFrames;
    data->m_frame        = NULL;
    data->pDenseDataRaw  = NULL;
    data->pDenseData     = NULL;
    data->pDenseChannels = NULL;
    data->animGeneration = NextAnimGeneration();
    return data;
}

skelAnimDataGameHeader_s *skelAnimDataGameHeader_s::AllocRLEChannelData(size_t numChannels)
{
    int                       animSize;
    skelAnimDataGameHeader_t *data;
    const size_t              extraChannels = (numChannels > 0) ? (numChannels - 1) : 0;

    animSize             = (int)(sizeof(skelAnimDataGameHeader_t) + extraChannels * sizeof(skanChannelHdr));
    data                 = (skelAnimDataGameHeader_t *)Skel_Alloc(animSize);
    data->flags          = 0;
    data->nTotalChannels = (short)numChannels;
    data->channelList.InitChannels();
    data->nBytesUsed     = animSize;
    data->m_frame        = NULL;
    data->pDenseDataRaw  = NULL;
    data->pDenseData     = NULL;
    data->pDenseChannels = NULL;
    data->animGeneration = NextAnimGeneration();
    if (numChannels > 0) {
        memset(data->ary_channels, 0, numChannels * sizeof(skanChannelHdr));
    }
    return data;
}

skeletor_c::skeletor_c(dtiki_t *tiki)
{
    int               numBones;
    int               mesh;
    skelHeaderGame_t *skelmodel;

    m_Tiki = tiki;

    m_morphTargetList.InitChannels();
    m_morphTargetList.ZeroChannels();

    m_frameBounds[0].set(-32, -32, 0);
    m_frameBounds[1].set(32, 32, 28);
    m_frameRadius                 = 64;
    m_frameList.numActionFrames   = 0;
    m_frameList.numMovementFrames = 0;
    m_frameList.actionWeight      = 0.0f;
    m_targetLookLeft              = 0;
    m_targetLookRight             = 0;
    m_targetLookUp                = 0;
    m_targetLookDown              = 0;
    m_targetLookCrossed           = 0;
    m_targetBlink                 = 0;

    VectorClear(m_eyeTargetPos);
    VectorClear(m_eyePrevTargetPos);

    m_timeNextBlink = Sys_Milliseconds();
    numBones        = m_Tiki->m_boneList.NumChannels();
    m_bone          = (skelBone_Base **)Skel_Alloc(numBones * sizeof(skelBone_Base *));
    memset(m_bone, 0, numBones * sizeof(skelBone_Base *));

    m_flatBones          = NULL;
    m_origToTopo         = NULL;
    m_numFlatBones       = 0;
    m_flatValid          = false;
    m_flatDirty          = true;
    m_flatEvalMask[0]    = 0;
    m_flatEvalMask[1]    = 0;
    m_flatCachedBones    = NULL;
    m_rotGlobalCh        = NULL;
    m_posGlobalCh        = NULL;
    m_flatControllers    = NULL;
    m_numFlatControllers = 0;
    m_animMapPool        = NULL;
    memset(m_animMapCache, 0, sizeof(m_animMapCache));

    for (mesh = 0; mesh < m_Tiki->numMeshes; mesh++) {
        skelmodel = TIKI_GetSkel(m_Tiki->mesh[mesh]);
        SkeletorLoadBonesFromBuffer(&m_Tiki->m_boneList, skelmodel, m_bone);
        LoadMorphTargetNames(skelmodel);
    }

    m_morphTargetList.PackChannels();
    m_headBoneIndex = m_Tiki->GetBoneNumFromName("Bip01 Head");

    BuildFlatSkeleton();
}

skeletor_c::~skeletor_c()
{
    int i;

    for (i = 0; i < m_Tiki->m_boneList.m_numChannels; i++) {
        delete m_bone[i];
    }

    m_morphTargetList.CleanUpChannels();
    Skel_Free(m_bone);
    m_bone = NULL;

    if (m_flatBones) {
        Skel_Free(m_flatBones);
        m_flatBones = NULL;
    }
    if (m_origToTopo) {
        Skel_Free(m_origToTopo);
        m_origToTopo = NULL;
    }
    if (m_flatCachedBones) {
        Skel_Free(m_flatCachedBones);
        m_flatCachedBones = NULL;
    }
    if (m_rotGlobalCh) {
        Skel_Free(m_rotGlobalCh);
        m_rotGlobalCh = NULL;
    }
    if (m_posGlobalCh) {
        Skel_Free(m_posGlobalCh);
        m_posGlobalCh = NULL;
    }
    if (m_flatControllers) {
        Skel_Free(m_flatControllers);
        m_flatControllers = NULL;
    }
    if (m_animMapPool) {
        Skel_Free(m_animMapPool);
        m_animMapPool = NULL;
    }
}

void skelAnimDataGameHeader_s::DeallocAnimData(skelAnimDataGameHeader_t *data)
{
    skanChannelHdr *pChannel;
    int             i;

    if (!data) {
        return;
    }

    for (i = 0; i < data->nTotalChannels; i++) {
        pChannel = &data->ary_channels[i];
        if (pChannel->ary_frames) {
            Skel_Free(pChannel->ary_frames);
            pChannel->ary_frames = NULL;
        }
    }

    if (data->pDenseChannels) {
        Skel_Free(data->pDenseChannels);
        data->pDenseChannels = NULL;
    }

    if (data->pDenseDataRaw) {
        Skel_Free(data->pDenseDataRaw);
        data->pDenseDataRaw = NULL;
        data->pDenseData    = NULL;
    }

    data->channelList.CleanUpChannels();

    if (data->m_frame) {
        Skel_Free(data->m_frame);
    }

    Skel_Free(data);
}

void ConvertToRotationName(const char *boneName, char *rotChannelName)
{
    strcpy(rotChannelName, boneName);
    strcat(rotChannelName, " rot");
}

void ConvertToPositionName(const char *boneName, char *posChannelName)
{
    strcpy(posChannelName, boneName);
    strcat(posChannelName, " rot");
}

void ConvertToFKRotationName(const char *boneName, char *rotChannelName)
{
    strcpy(rotChannelName, boneName);
    strcat(rotChannelName, " rot");
    strcat(rotChannelName, "FK");
}

void ConvertToFKPositionName(const char *boneName, char *rotChannelName)
{
    strcpy(rotChannelName, boneName);
    strcat(rotChannelName, " pos");
    strcat(rotChannelName, "FK");
}

int GetHighestFloat(float *selection)
{
    float currentHighest;
    int   currentHighestIndex;
    int   i;

    currentHighest      = selection[0];
    currentHighestIndex = 0;

    for (i = 0; i < 8; i++) {
        if (selection[i] > currentHighest) {
            currentHighest      = selection[i];
            currentHighestIndex = i;
        }
    }

    return currentHighestIndex;
}

void AddToBounds(SkelVec3 *bounds, SkelVec3 *newBounds)
{
    int i;

    for (i = 0; i < 3; i++) {
        if (bounds[0][i] > newBounds[0][i]) {
            bounds[0][i] = newBounds[0][i];
        }

        if (bounds[1][i] < newBounds[1][i]) {
            bounds[1][i] = newBounds[1][i];
        }
    }
}

void skeletor_c::SetPose(
    const frameInfo_t *frameInfo, const int *contIndices, const vec4_t *contValues, float actionWeight
)
{
    skelAnimDataGameHeader_t *animData;
    short int                *aliases;
    int                       boneNum;
    int                       blendNum;
    int                       i;
    int                       blendFrame;
    int                       movementBlendFrame;
    int                       actionBlendFrame;
    int                       realAnimIndex;
    int                       beforeFrame;
    int                       afterFrame;
    float                     beforeWeight;
    float                     afterWeight;
    int                       numFramesAdded;
    float                     cutoff_weight;
    int                       contNum;
    float                     animWeight;
    skanBlendInfo            *frame1, *frame2;

    if (m_flatValid) {
        m_flatDirty       = true;
        m_flatEvalMask[0] = 0;
        m_flatEvalMask[1] = 0;
        if (m_numFlatControllers > 0) {
            memset(m_flatControllers, 0, (size_t)m_numFlatBones * sizeof(const float *));
            m_numFlatControllers = 0;
        }
        if (contIndices && contValues) {
            for (contNum = 0; contNum < 5; contNum++) {
                boneNum = contIndices[contNum];
                if (boneNum < 0 || boneNum >= m_numFlatBones) {
                    continue;
                }
                cutoff_weight = (contValues[contNum][3] - 1.0) * (contValues[contNum][3] - 1.0);
                if (cutoff_weight >= EPSILON) {
                    m_flatControllers[boneNum] = contValues[contNum];
                    m_numFlatControllers++;
                }
            }
        }
    } else {
        for (i = 0; i < m_Tiki->m_boneList.NumChannels(); i++) {
            m_bone[i]->m_controller = NULL;
            m_bone[i]->m_isDirty    = true;
        }

        if (contIndices && contValues) {
            for (contNum = 0; contNum < 5; contNum++) {
                boneNum = contIndices[contNum];
                // Added in 2.0.
                //  Make sure the bone is a valid channel
                if (boneNum < 0 || boneNum >= m_Tiki->m_boneList.NumChannels()) {
                    continue;
                }

                cutoff_weight = (contValues[contNum][3] - 1.0) * (contValues[contNum][3] - 1.0);
                if (cutoff_weight >= EPSILON) {
                    m_bone[boneNum]->m_controller = (float *)contValues[contNum];
                }
            }
        }
    }

    for (i = 0; i < 3; i++) {
        m_frameBounds[0][i] = -2.0f;
        m_frameBounds[1][i] = 2.0f;
    }

    m_frameRadius      = 2.0f;
    animWeight         = 0.0f;
    movementBlendFrame = 0;
    actionBlendFrame   = MAX_SKEL_BLEND_MOVEMENT_FRAMES;
    aliases            = m_Tiki->a->m_aliases;

    for (blendNum = 0; blendNum < MAX_FRAMEINFOS; blendNum++) {
        const frameInfo_t& currentFrame = frameInfo[blendNum];

        if (animWeight < currentFrame.weight) {
            animWeight = currentFrame.weight;
        }
    }

    cutoff_weight = animWeight * 0.01f;

    for (blendNum = 0; blendNum < MAX_FRAMEINFOS; blendNum++) {
        const frameInfo_t& currentFrame = frameInfo[blendNum];

        if (currentFrame.weight <= cutoff_weight) {
            continue;
        }

        // Added in 2.0.
        //  Validate the index number
        if (currentFrame.index < 0 || currentFrame.index >= m_Tiki->a->num_anims) {
            continue;
        }

        realAnimIndex = aliases[currentFrame.index];
        // Added in 2.0.
        //  Check if the alias is within bounds
        if (realAnimIndex < 0 || realAnimIndex >= MAX_TIKI_ALIASES) {
            continue;
        }

        animData = SkeletorCacheGetData(realAnimIndex);
        // Added in 2.0.
        //  Make sure the anim data is valid
        if (!animData) {
            continue;
        }

        if (animData->bHasDelta) {
            blendFrame = movementBlendFrame;
        } else {
            blendFrame = actionBlendFrame;
        }

        beforeWeight = 0.0;
        afterWeight  = 0.0;
        beforeFrame  = 0.0;
        afterFrame   = 0.0;

        numFramesAdded =
            animData->GetFrameNums(currentFrame.time, 0.001f, &beforeFrame, &afterFrame, &beforeWeight, &afterWeight);

        frame1                 = &m_frameList.m_blendInfo[blendFrame];
        frame1->frame          = beforeFrame;
        frame1->pAnimationData = animData;
        frame1->weight         = beforeWeight * currentFrame.weight;

        AddToBounds(m_frameBounds, animData->bounds);

        if (frame1->pAnimationData->m_frame[frame1->frame].radius > m_frameRadius) {
            m_frameRadius = frame1->pAnimationData->m_frame[frame1->frame].radius;
        }

        if (numFramesAdded == 2) {
            frame2                 = &m_frameList.m_blendInfo[blendFrame + 1];
            frame2->frame          = afterFrame;
            frame2->pAnimationData = animData;
            frame2->weight         = afterWeight * currentFrame.weight;
            AddToBounds(m_frameBounds, animData->bounds);

            if (frame2->pAnimationData->m_frame[frame2->frame].radius > m_frameRadius) {
                m_frameRadius = frame2->pAnimationData->m_frame[frame2->frame].radius;
            }
        }

        if (animData->bHasDelta) {
            movementBlendFrame = blendFrame + numFramesAdded;
        } else {
            actionBlendFrame = blendFrame + numFramesAdded;
        }
    }

    for (i = 0; i < 3; i++) {
        m_frameBounds[0][i] += -7.0f;
        m_frameBounds[1][i] += 7.0f;
    }

    m_frameList.numMovementFrames = movementBlendFrame;
    m_frameList.numActionFrames   = actionBlendFrame - MAX_SKEL_BLEND_MOVEMENT_FRAMES;
    m_frameList.actionWeight      = actionWeight;

    assert(m_frameList.numMovementFrames < MAX_SKEL_BLEND_MOVEMENT_FRAMES);
    assert(m_frameList.numActionFrames < MAX_SKEL_BLEND_ACTION_FRAMES);
}

static SkelMat4 GetGlobalDefaultPosition(skelBone_Base *bone)
{
    SkelMat4 lLocalPosition;
    SkelMat4 lGlobalPosition;
    SkelMat4 lParentGlobalPosition;

    lLocalPosition = bone->GetTransform(NULL);

    if (bone->Parent()) {
        //lParentGlobalPosition = GetGlobalDefaultPosition( bone->Parent() );
        //lGlobalPosition.Multiply( lParentGlobalPosition, lLocalPosition );
        lGlobalPosition = lLocalPosition;
    } else {
        lGlobalPosition = lLocalPosition;
    }

    return lGlobalPosition;
}

SkelMat4 GlobalToLocal(skelBone_Base *bone, SkelMat4 pGlobalPosition)
{
    SkelMat4 lLocalPosition;
    SkelMat4 lParentGlobalPosition;

    if (bone->Parent()) {
        lParentGlobalPosition = GetGlobalDefaultPosition(bone->Parent());
        lParentGlobalPosition.Inverse();
        lLocalPosition.Multiply(lParentGlobalPosition, pGlobalPosition);
    } else {
        lLocalPosition = pGlobalPosition;
    }

    return lLocalPosition;
}

void BoneGetFrames(
    skelHeaderGame_t         *skelmodel,
    skelAnimDataGameHeader_t *animData,
    skelChannelList_c        *boneList,
    int                       boneNum,
    Container<skanAnimFrame>& outFrames
)
{
    int             numBones;
    skelBone_Base **bone;
    int             i;
    skanAnimFrame   frame;
    int             localChannelNum;

    outFrames.FreeObjectList();

    numBones = boneList->NumChannels();

    bone = (skelBone_Base **)Skel_Alloc(sizeof(skelBone_Base *) * numBones);
    memset(bone, 0, sizeof(skelBone_Base *) * numBones);

    SkeletorLoadBonesFromBuffer(boneList, skelmodel, bone);

    for (i = 0; i < numBones; i++) {
        bone[i]->m_controller = NULL;
        bone[i]->m_isDirty    = true;
    }

    // process the rot channel
    localChannelNum = animData->channelList.GetLocalFromGlobal(bone[boneNum]->GetChannelIndex(1));
    if (localChannelNum >= 0 && localChannelNum < animData->nTotalChannels) {
        if (animData->pDenseChannels && animData->pDenseChannels[localChannelNum].base) {
            const skanDenseChannel_t& dc = animData->pDenseChannels[localChannelNum];
            for (i = 0; i < animData->numFrames; i++) {
                frame.nFrameNum = (short)i;
                VectorClear(frame.pos);
                QuatToAngles(dc.base + (size_t)i * dc.strideFloats, frame.rot);
                outFrames.AddObject(frame);
            }
        } else {
            skanChannelHdr *channel = &animData->ary_channels[localChannelNum];

            for (i = 0; i < channel->nFramesInChannel; i++) {
                skanGameFrame *pFrame = &channel->ary_frames[i];

                frame.nFrameNum = pFrame->nFrameNum;
                VectorClear(frame.pos);
                QuatToAngles(pFrame->pChannelData, frame.rot);

                outFrames.AddObject(frame);
            }
        }
    }

    if (bone[boneNum]->GetChannelIndex(0) != bone[boneNum]->GetChannelIndex(1)) {
        // process the pos channel
        localChannelNum = animData->channelList.GetLocalFromGlobal(bone[boneNum]->GetChannelIndex(0));
        if (localChannelNum >= 0 && localChannelNum < animData->nTotalChannels) {
            if (animData->pDenseChannels && animData->pDenseChannels[localChannelNum].base) {
                const skanDenseChannel_t& dc = animData->pDenseChannels[localChannelNum];
                for (i = 0; i < animData->numFrames && i < outFrames.NumObjects(); i++) {
                    VectorCopy(dc.base + (size_t)i * dc.strideFloats, outFrames[i].pos);
                }
            } else {
                skanChannelHdr *channel = &animData->ary_channels[localChannelNum];

                for (i = 0; i < channel->nFramesInChannel; i++) {
                    skanGameFrame *pFrame    = &channel->ary_frames[i];
                    skanAnimFrame *pOutFrame = &outFrames[i];

                    VectorCopy(pFrame->pChannelData, pOutFrame->pos);
                }
            }
        }
    }

    for (i = 0; i < numBones; i++) {
        delete bone[i];
    }
    Skel_Free(bone);
}

void SkeletorGetAnimFrame2(
    skelHeaderGame_t         *skelmodel,
    skelChannelList_c        *boneList,
    skelBoneCache_t          *bones,
    skelAnimStoreFrameList_c *frameList,
    float                    *radius,
    vec3_t                   *mins,
    vec3_t                   *maxes
)
{
    int              numBones;
    skelBone_Base  **bone;
    int              i;
    skelAnimFrame_t *newFrame;

    numBones = skelmodel->numBones;

    bone = (skelBone_Base **)Skel_Alloc(sizeof(skelBone_Base *) * numBones);
    memset(bone, 0, sizeof(skelBone_Base *) * numBones);

    SkeletorLoadBonesFromBuffer(boneList, skelmodel, bone);

    for (i = 0; i < numBones; i++) {
        bone[i]->m_controller = NULL;
        bone[i]->m_isDirty    = true;
    }

    newFrame            = (skelAnimFrame_t *)Skel_Alloc(sizeof(skelAnimFrame_t) + sizeof(SkelMat4) * numBones);
    newFrame->radius    = 0;
    newFrame->bounds[0] = SkelVec3();
    newFrame->bounds[1] = SkelVec3();

    for (i = 0; i < numBones; i++) {
        //skelBone_Base *Parent = bone[ i ]->Parent();
        //bone[ i ]->SetParent( &skeletor_c::m_worldBone );
        newFrame->bones[i] = bone[i]->GetTransform(frameList);
        //bone[ i ]->SetParent( Parent );
    }

    for (i = 0; i < numBones; i++) {
        VectorCopy(newFrame->bones[i][3], bones[i].offset);
        bones[i].matrix[0][0] = newFrame->bones[i][0][0];
        bones[i].matrix[0][1] = newFrame->bones[i][0][1];
        bones[i].matrix[0][2] = newFrame->bones[i][0][2];
        bones[i].matrix[0][3] = 0;
        bones[i].matrix[1][0] = newFrame->bones[i][1][0];
        bones[i].matrix[1][1] = newFrame->bones[i][1][1];
        bones[i].matrix[1][2] = newFrame->bones[i][1][2];
        bones[i].matrix[1][3] = 0;
        bones[i].matrix[2][0] = newFrame->bones[i][2][0];
        bones[i].matrix[2][1] = newFrame->bones[i][2][1];
        bones[i].matrix[2][2] = newFrame->bones[i][2][2];
        bones[i].matrix[2][3] = 0;
    }

    for (i = 0; i < numBones; i++) {
        delete bone[i];
    }

    Skel_Free(bone);

    if (radius) {
        *radius = newFrame->radius;
    }

    if (mins || maxes) {
        for (i = 0; i < 3; i++) {
            if (mins) {
                (*mins)[i] = newFrame->bounds[0][i];
            }
            if (maxes) {
                (*maxes)[i] = newFrame->bounds[1][i];
            }
        }
    }

    Skel_Free(newFrame);
}

void SkeletorGetAnimFrame(
    skelHeaderGame_t         *skelmodel,
    skelAnimDataGameHeader_t *animData,
    skelChannelList_c        *boneList,
    skelBoneCache_t          *bones,
    int                       frame,
    float                    *radius,
    vec3_t                   *mins,
    vec3_t                   *maxes
)
{
    int                      numBones;
    skelBone_Base          **bone;
    int                      i;
    skelAnimStoreFrameList_c frameList;
    skelAnimFrame_t         *newFrame;

    frameList.actionWeight = animData ? 1.0 : 0;

    if (animData) {
        if (!animData->bHasDelta) {
            frameList.numMovementFrames = 0;
            frameList.numActionFrames   = 1;

            frameList.m_blendInfo[MAX_SKEL_BLEND_MOVEMENT_FRAMES].weight         = 1.0;
            frameList.m_blendInfo[MAX_SKEL_BLEND_MOVEMENT_FRAMES].pAnimationData = animData;
            frameList.m_blendInfo[MAX_SKEL_BLEND_MOVEMENT_FRAMES].frame          = frame;
        } else {
            frameList.numMovementFrames             = 1;
            frameList.numActionFrames               = 0;
            frameList.m_blendInfo[0].weight         = 1.0;
            frameList.m_blendInfo[0].pAnimationData = animData;
            frameList.m_blendInfo[0].frame          = frame;
        }
    }
    numBones = skelmodel->numBones;

    bone = (skelBone_Base **)Skel_Alloc(sizeof(skelBone_Base *) * numBones);
    memset(bone, 0, sizeof(skelBone_Base *) * numBones);

    SkeletorLoadBonesFromBuffer(boneList, skelmodel, bone);

    for (i = 0; i < numBones; i++) {
        bone[i]->m_controller = NULL;
        bone[i]->m_isDirty    = true;
    }

    newFrame = (skelAnimFrame_t *)Skel_Alloc(sizeof(skelAnimFrame_t) + sizeof(SkelMat4) * numBones);

    if (animData) {
        if (animData->m_frame) {
            newFrame->radius = animData->m_frame->radius;
        } else {
            newFrame->radius = 0;
        }

        newFrame->bounds[0] = animData->bounds[0];
        newFrame->bounds[1] = animData->bounds[1];
    } else {
        newFrame->radius    = 0;
        newFrame->bounds[0] = SkelVec3();
        newFrame->bounds[1] = SkelVec3();
    }

    if (animData) {
        for (i = 0; i < numBones; i++) {
            //skelBone_Base *Parent = bone[ i ]->Parent();
            //bone[ i ]->SetParent( &skeletor_c::m_worldBone );
            newFrame->bones[i] = bone[i]->GetTransform(&frameList);
            //bone[ i ]->SetParent( Parent );
        }
    } else {
        for (i = 0; i < numBones; i++) {
            newFrame->bones[i] = SkelMat4();
        }
    }

    for (i = 0; i < numBones; i++) {
        VectorCopy(newFrame->bones[i][3], bones[i].offset);
        bones[i].matrix[0][0] = newFrame->bones[i][0][0];
        bones[i].matrix[0][1] = newFrame->bones[i][0][1];
        bones[i].matrix[0][2] = newFrame->bones[i][0][2];
        bones[i].matrix[0][3] = 0;
        bones[i].matrix[1][0] = newFrame->bones[i][1][0];
        bones[i].matrix[1][1] = newFrame->bones[i][1][1];
        bones[i].matrix[1][2] = newFrame->bones[i][1][2];
        bones[i].matrix[1][3] = 0;
        bones[i].matrix[2][0] = newFrame->bones[i][2][0];
        bones[i].matrix[2][1] = newFrame->bones[i][2][1];
        bones[i].matrix[2][2] = newFrame->bones[i][2][2];
        bones[i].matrix[2][3] = 0;
    }

    for (i = 0; i < numBones; i++) {
        delete bone[i];
    }

    Skel_Free(bone);

    if (radius) {
        *radius = newFrame->radius;
    }

    if (mins || maxes) {
        for (i = 0; i < 3; i++) {
            if (mins) {
                (*mins)[i] = newFrame->bounds[0][i];
            }
            if (maxes) {
                (*maxes)[i] = newFrame->bounds[1][i];
            }
        }
    }

    Skel_Free(newFrame);
}

void TIKI_GetSkelAnimFrameInternal2(
    dtiki_t                  *tiki,
    skelBoneCache_t          *bones,
    skelAnimStoreFrameList_c *frameList,
    float                    *radius,
    vec3_t                   *mins,
    vec3_t                   *maxes
)
{
    //int boneNum;
    int              numBones;
    skelBone_Base  **bone;
    int              i;
    skelAnimFrame_t *newFrame;
    //int realAnimIndex;
    //skanBlendInfo *frame;
    skelHeaderGame_t *skelmodel;

    numBones = tiki->m_boneList.NumChannels();

    bone = (skelBone_Base **)Skel_Alloc(sizeof(skelBone_Base *) * numBones);
    memset(bone, 0, sizeof(skelBone_Base *) * numBones);

    for (i = 0; i < tiki->numMeshes; i++) {
        skelmodel = TIKI_GetSkel(tiki->mesh[i]);
        SkeletorLoadBonesFromBuffer(&tiki->m_boneList, skelmodel, bone);
    }

    for (i = 0; i < numBones; i++) {
        bone[i]->m_controller = NULL;
        bone[i]->m_isDirty    = true;
    }

    newFrame = (skelAnimFrame_t *)Skel_Alloc(sizeof(skelAnimFrame_t) + sizeof(SkelMat4) * numBones);

    /*
	if (animData)
	{
		if (animData->m_frame)
		{
			newFrame->radius = animData->m_frame->radius;
		}
		else
		{
			newFrame->radius = 0;
		}

		newFrame->bounds[0] = animData->bounds[0];
		newFrame->bounds[1] = animData->bounds[1];
	}
	else
	*/
    {
        newFrame->radius    = 0;
        newFrame->bounds[0] = SkelVec3();
        newFrame->bounds[1] = SkelVec3();
    }

    for (i = 0; i < numBones; i++) {
        newFrame->bones[i] = bone[i]->GetTransform(frameList);
    }

    for (i = 0; i < numBones; i++) {
        delete bone[i];
    }

    Skel_Free(bone);

    for (i = 0; i < numBones; i++) {
        VectorCopy(newFrame->bones[i][3], bones[i].offset);
        bones[i].matrix[0][0] = newFrame->bones[i][0][0];
        bones[i].matrix[0][1] = newFrame->bones[i][0][1];
        bones[i].matrix[0][2] = newFrame->bones[i][0][2];
        bones[i].matrix[0][3] = 0;
        bones[i].matrix[1][0] = newFrame->bones[i][1][0];
        bones[i].matrix[1][1] = newFrame->bones[i][1][1];
        bones[i].matrix[1][2] = newFrame->bones[i][1][2];
        bones[i].matrix[1][3] = 0;
        bones[i].matrix[2][0] = newFrame->bones[i][2][0];
        bones[i].matrix[2][1] = newFrame->bones[i][2][1];
        bones[i].matrix[2][2] = newFrame->bones[i][2][2];
        bones[i].matrix[2][3] = 0;
    }

    if (radius) {
        *radius = newFrame->radius;
    }

    if (mins && maxes) {
        for (i = 0; i < 3; i++) {
            (*mins)[i]  = newFrame->bounds[0][i];
            (*maxes)[i] = newFrame->bounds[1][i];
        }
    }

    Skel_Free(newFrame);
}

void TIKI_GetSkelAnimFrameInternal(
    dtiki_t                  *tiki,
    skelBoneCache_t          *bones,
    skelAnimDataGameHeader_t *animData,
    int                       frame,
    float                    *radius,
    vec3_t                   *mins,
    vec3_t                   *maxes
)
{
    //int boneNum;
    int                      numBones;
    skelBone_Base          **bone;
    int                      i;
    skelAnimStoreFrameList_c frameList;
    skelAnimFrame_t         *newFrame;
    //int realAnimIndex;
    //skanBlendInfo *frame;
    skelHeaderGame_t *skelmodel;

    frameList.actionWeight = animData ? 1.0 : 0;
    if (!animData || !animData->bHasDelta) {
        frameList.numMovementFrames = 0;
        frameList.numActionFrames   = 1;

        frameList.m_blendInfo[MAX_SKEL_BLEND_MOVEMENT_FRAMES].weight         = 1.0;
        frameList.m_blendInfo[MAX_SKEL_BLEND_MOVEMENT_FRAMES].pAnimationData = animData;
        frameList.m_blendInfo[MAX_SKEL_BLEND_MOVEMENT_FRAMES].frame          = frame;
    } else {
        frameList.numMovementFrames             = 1;
        frameList.numActionFrames               = 0;
        frameList.m_blendInfo[0].weight         = 1.0;
        frameList.m_blendInfo[0].pAnimationData = animData;
        frameList.m_blendInfo[0].frame          = frame;
    }
    numBones = tiki->m_boneList.NumChannels();

    bone = (skelBone_Base **)Skel_Alloc(sizeof(skelBone_Base *) * numBones);
    memset(bone, 0, sizeof(skelBone_Base *) * numBones);

    for (i = 0; i < tiki->numMeshes; i++) {
        skelmodel = TIKI_GetSkel(tiki->mesh[i]);
        SkeletorLoadBonesFromBuffer(&tiki->m_boneList, skelmodel, bone);
    }

    for (i = 0; i < numBones; i++) {
        bone[i]->m_controller = NULL;
        bone[i]->m_isDirty    = true;
    }

    newFrame = (skelAnimFrame_t *)Skel_Alloc(sizeof(skelAnimFrame_t) + sizeof(SkelMat4) * numBones);

    if (animData) {
        if (animData->m_frame) {
            newFrame->radius = animData->m_frame->radius;
        } else {
            newFrame->radius = 0;
        }

        newFrame->bounds[0] = animData->bounds[0];
        newFrame->bounds[1] = animData->bounds[1];
    } else {
        newFrame->radius    = 0;
        newFrame->bounds[0] = SkelVec3();
        newFrame->bounds[1] = SkelVec3();
    }

    for (i = 0; i < numBones; i++) {
        newFrame->bones[i] = bone[i]->GetTransform(&frameList);
    }

    for (i = 0; i < numBones; i++) {
        delete bone[i];
    }

    Skel_Free(bone);

    for (i = 0; i < numBones; i++) {
        VectorCopy(newFrame->bones[i][3], bones[i].offset);
        bones[i].matrix[0][0] = newFrame->bones[i][0][0];
        bones[i].matrix[0][1] = newFrame->bones[i][0][1];
        bones[i].matrix[0][2] = newFrame->bones[i][0][2];
        bones[i].matrix[0][3] = 0;
        bones[i].matrix[1][0] = newFrame->bones[i][1][0];
        bones[i].matrix[1][1] = newFrame->bones[i][1][1];
        bones[i].matrix[1][2] = newFrame->bones[i][1][2];
        bones[i].matrix[1][3] = 0;
        bones[i].matrix[2][0] = newFrame->bones[i][2][0];
        bones[i].matrix[2][1] = newFrame->bones[i][2][1];
        bones[i].matrix[2][2] = newFrame->bones[i][2][2];
        bones[i].matrix[2][3] = 0;
    }

    if (radius) {
        *radius = newFrame->radius;
    }

    if (mins && maxes) {
        for (i = 0; i < 3; i++) {
            (*mins)[i]  = newFrame->bounds[0][i];
            (*maxes)[i] = newFrame->bounds[1][i];
        }
    }

    Skel_Free(newFrame);
}

void TIKI_GetSkelAnimFrame2(
    dtiki_t *tiki, skelBoneCache_t *bones, int anim, int frame, float *radius, vec3_t *mins, vec3_t *maxes
)
{
    short                    *aliases;
    skelAnimDataGameHeader_t *animData;

    aliases = tiki->a->m_aliases;
    if (*aliases == -1) {
        SKEL_Warning(
            "TIKI_GetSkelAnimFrame: Bad anim in static model %s, couldn't generate pose properly.\n", tiki->name
        );
        return;
    }

    animData = SkeletorCacheGetData(aliases[anim]);

    TIKI_GetSkelAnimFrameInternal(tiki, bones, animData, frame, radius, mins, maxes);
}

void TIKI_GetSkelAnimFrame(dtiki_t *tiki, skelBoneCache_t *bones, float *radius, vec3_t *mins, vec3_t *maxes)
{
    TIKI_GetSkelAnimFrame2(tiki, bones, 0, 0, radius, mins, maxes);
}

// =========================================================================
// Flat Topological NEON FMA Bone Solver + (tiki, anim) int16 Channel Map
// =========================================================================

#if defined(__aarch64__) || defined(_M_ARM64)
#if defined(_MSC_VER)
#    include <intrin.h>
static __forceinline int Skel_CTZ64(uint64_t m)
{
    unsigned long idx = 0;
    _BitScanForward64(&idx, m);
    return (int)idx;
}
#    define SKEL_UNLIKELY(x) (x)
#else
static inline int Skel_CTZ64(uint64_t m)
{
    return __builtin_ctzll(m);
}
#    define SKEL_UNLIKELY(x) __builtin_expect((x), 0)
#endif

struct alignas(16) NeonSkelMat4 {
    float32x4_t r[4];
};

static inline float32x4_t FlatNormQuatNEON(float32x4_t q)
{
    float lenSq = vaddvq_f32(vmulq_f32(q, q));
    if (lenSq > 0.0f) {
        return vmulq_n_f32(q, 1.0f / sqrtf(lenSq));
    }
    return q;
}

// Inline pure-SIMD QuatToMat using portable standard ARM64 NEON intrinsics
// (compiles cleanly on Clang, GCC ARM64, and MSVC ARM64; bit-exact with QuatToMat).
static inline void FlatQuatToMatNEON(float32x4_t q, float32x4_t& r0, float32x4_t& r1, float32x4_t& r2)
{
    const float32x4_t q2 = vaddq_f32(q, q);
    const float32x4_t qq = vmulq_f32(q, q2);
    const float32x4_t wq = vmulq_laneq_f32(q2, q, 3);

    const float32x2_t q_lo  = vget_low_f32(q);
    const float32x2_t q_hi  = vget_high_f32(q);
    const float32x2_t q2_lo = vget_low_f32(q2);
    const float32x2_t q2_hi = vget_high_f32(q2);

    // q_yzx = [y, z, x, w], q2_zxy = [2z, 2x, 2y, 2w] -> cross = [2yz, 2zx, 2xy, 2w^2]
    const float32x4_t q_yzx  = vcombine_f32(vext_f32(q_lo, q_hi, 1), vzip1_f32(q_lo, vrev64_f32(q_hi)));
    const float32x4_t q2_zxy = vcombine_f32(vzip1_f32(q2_hi, q2_lo), vzip2_f32(q2_lo, q2_hi));
    const float32x4_t cross  = vmulq_f32(q_yzx, q2_zxy);

    // qq_yxx = [2y^2, 2x^2, 2x^2, 2w^2], qq_zzy = [2z^2, 2z^2, 2y^2, 2w^2]
    const float32x2_t qq_lo  = vget_low_f32(qq);
    const float32x2_t qq_hi  = vget_high_f32(qq);
    const float32x4_t qq_yxx = vcombine_f32(vrev64_f32(qq_lo), vzip1_f32(qq_lo, vrev64_f32(qq_hi)));
    const float32x4_t qq_zzy = vcombine_f32(vdup_lane_f32(qq_hi, 0), vzip2_f32(qq_lo, qq_hi));
    const float32x4_t diag   = vsubq_f32(vdupq_n_f32(1.0f), vaddq_f32(qq_yxx, qq_zzy));

    const float32x4_t cp    = vaddq_f32(cross, wq);
    const float32x4_t cm    = vsubq_f32(cross, wq);
    const float32x2_t zero2 = vdup_n_f32(0.0f);

    const float32x2_t diag_lo = vget_low_f32(diag);
    const float32x2_t diag_hi = vget_high_f32(diag);
    const float32x2_t cp_lo   = vget_low_f32(cp);
    const float32x2_t cp_hi   = vget_high_f32(cp);
    const float32x2_t cm_lo   = vget_low_f32(cm);
    const float32x2_t cm_hi   = vget_high_f32(cm);

    // r0 = [diag[0], cm[2], cp[1], 0]
    r0 = vcombine_f32(vzip1_f32(diag_lo, cm_hi), vzip2_f32(cp_lo, zero2));
    // r1 = [cp[2], diag[1], cm[0], 0]
    r1 = vcombine_f32(vzip1_f32(cp_hi, vrev64_f32(diag_lo)), vzip1_f32(cm_lo, zero2));
    // r2 = [cm[1], cp[0], diag[2], 0]
    r2 = vcombine_f32(vext_f32(cm_lo, cp_lo, 1), vzip1_f32(diag_hi, zero2));
}

static inline void FlatMatMulFMA(NeonSkelMat4& out, const NeonSkelMat4& m1, const NeonSkelMat4& m2)
{
    float32x4_t b0 = m2.r[0], b1 = m2.r[1], b2 = m2.r[2], b3 = m2.r[3];
    float32x4_t a0 = m1.r[0], a1 = m1.r[1], a2 = m1.r[2], a3 = m1.r[3];

    out.r[0] = vfmaq_laneq_f32(vfmaq_laneq_f32(vmulq_laneq_f32(b0, a0, 0), b1, a0, 1), b2, a0, 2);
    out.r[1] = vfmaq_laneq_f32(vfmaq_laneq_f32(vmulq_laneq_f32(b0, a1, 0), b1, a1, 1), b2, a1, 2);
    out.r[2] = vfmaq_laneq_f32(vfmaq_laneq_f32(vmulq_laneq_f32(b0, a2, 0), b1, a2, 1), b2, a2, 2);
    out.r[3] = vaddq_f32(vfmaq_laneq_f32(vfmaq_laneq_f32(vmulq_laneq_f32(b0, a3, 0), b1, a3, 1), b2, a3, 2), b3);
}

struct FlatFrameList {
    int                             numMov;
    int                             numAct;
    float                           actionWeight;
    const skanDenseChannel_t       *movDense[MAX_SKEL_BLEND_MOVEMENT_FRAMES];
    const short int                *movMap[MAX_SKEL_BLEND_MOVEMENT_FRAMES];
    size_t                          movFrame[MAX_SKEL_BLEND_MOVEMENT_FRAMES];
    float                           movW[MAX_SKEL_BLEND_MOVEMENT_FRAMES];
    const skanDenseChannel_t       *actDense[MAX_SKEL_BLEND_ACTION_FRAMES];
    const short int                *actMap[MAX_SKEL_BLEND_ACTION_FRAMES];
    size_t                          actFrame[MAX_SKEL_BLEND_ACTION_FRAMES];
    float                           actW[MAX_SKEL_BLEND_ACTION_FRAMES];
};

static inline float32x4_t FlatSlerpGroupNEON(
    int numFrames,
    const skanDenseChannel_t *const *denseArr,
    const short int *const *mapArr,
    const size_t *frameArr,
    const float *wArr,
    int slot,
    bool& hasAny
)
{
    if (numFrames == 1) {
        int l0 = mapArr[0][slot];
        if (l0 >= 0 && wArr[0] != 0.0f) {
            const skanDenseChannel_t& e0 = denseArr[0][l0];
            if (e0.base) {
                hasAny = true;
                return vld1q_f32(e0.base + frameArr[0] * e0.strideFloats);
            }
        }
        hasAny = false;
        return vdupq_n_f32(0.0f);
    }

    if (numFrames == 2) {
        int         l0 = mapArr[0][slot];
        int         l1 = mapArr[1][slot];
        const float *p0 = (l0 >= 0 && wArr[0] != 0.0f && denseArr[0][l0].base)
                              ? (denseArr[0][l0].base + frameArr[0] * denseArr[0][l0].strideFloats)
                              : NULL;
        const float *p1 = (l1 >= 0 && wArr[1] != 0.0f && denseArr[1][l1].base)
                              ? (denseArr[1][l1].base + frameArr[1] * denseArr[1][l1].strideFloats)
                              : NULL;
        if (p0 && p1) {
            float32x4_t q0  = vld1q_f32(p0);
            float32x4_t q1  = vld1q_f32(p1);
            float       dot = vaddvq_f32(vmulq_f32(q0, q1));
            float       w1  = (dot >= 0.0f) ? wArr[1] : -wArr[1];
            hasAny          = true;
            return FlatNormQuatNEON(vfmaq_n_f32(vmulq_n_f32(q0, wArr[0]), q1, w1));
        } else if (p0) {
            hasAny = true;
            return vld1q_f32(p0);
        } else if (p1) {
            hasAny = true;
            return vld1q_f32(p1);
        }
        hasAny = false;
        return vdupq_n_f32(0.0f);
    }

    float32x4_t  acc    = vdupq_n_f32(0.0f);
    int          nTot   = 0;
    const float *firstQ = NULL;

    for (int i = 0; i < numFrames; i++) {
        int l = mapArr[i][slot];
        if (l < 0 || wArr[i] == 0.0f) {
            continue;
        }
        const skanDenseChannel_t& e = denseArr[i][l];
        if (!e.base) {
            continue;
        }
        const float *qp = e.base + frameArr[i] * e.strideFloats;
        float32x4_t  q  = vld1q_f32(qp);
        nTot++;
        if (nTot == 1) {
            firstQ = qp;
            acc    = vmulq_n_f32(q, wArr[i]);
        } else {
            float dot = vaddvq_f32(vmulq_f32(q, acc));
            float ws  = (dot >= 0.0f) ? wArr[i] : -wArr[i];
            acc       = vfmaq_n_f32(acc, q, ws);
        }
    }

    if (nTot == 1) {
        hasAny = true;
        return vld1q_f32(firstQ);
    }
    if (nTot > 1) {
        hasAny = true;
        return FlatNormQuatNEON(acc);
    }
    hasAny = false;
    return vdupq_n_f32(0.0f);
}

static inline float32x4_t FlatSlerpNEON(const FlatFrameList& fl, int slot)
{
    float32x4_t aq     = vdupq_n_f32(0.0f);
    float       chActW = 0.0f;

    if (fl.actionWeight > 0.001 && fl.numAct > 0) {
        bool hasAct = false;
        aq          = FlatSlerpGroupNEON(fl.numAct, fl.actDense, fl.actMap, fl.actFrame, fl.actW, slot, hasAct);
        if (hasAct) {
            chActW = fl.actionWeight;
        }
    }

    if (chActW >= 0.999) {
        return aq;
    }

    float32x4_t mq = {0.0f, 0.0f, 0.0f, 1.0f};
    if (fl.numMov > 0) {
        bool        hasMov = false;
        float32x4_t tmp    = FlatSlerpGroupNEON(fl.numMov, fl.movDense, fl.movMap, fl.movFrame, fl.movW, slot, hasMov);
        if (hasMov) {
            mq = tmp;
        }
    }

    if (chActW < 0.001) {
        return mq;
    }

    float t   = 1.0f - chActW;
    float dot = vaddvq_f32(vmulq_f32(aq, mq));
    float s   = (dot >= 0.0f) ? chActW : -chActW;
    return FlatNormQuatNEON(vfmaq_n_f32(vmulq_n_f32(mq, t), aq, s));
}

static inline float32x4_t FlatLerp3NEON(const FlatFrameList& fl, int slot)
{
    float32x4_t out    = vdupq_n_f32(0.0f);
    float       chActW = 0.0f;

    if (fl.actionWeight > 0.001 && fl.numAct > 0) {
        float       totW = 0.0f;
        float32x4_t acc  = vdupq_n_f32(0.0f);
        for (int i = 0; i < fl.numAct; i++) {
            int l = fl.actMap[i][slot];
            if (l >= 0) {
                const skanDenseChannel_t& e = fl.actDense[i][l];
                if (e.base) {
                    acc = vfmaq_n_f32(acc, vld1q_f32(e.base + fl.actFrame[i] * e.strideFloats), fl.actW[i]);
                    totW += fl.actW[i];
                }
            }
        }
        if (totW != 0.0f) {
            out    = vmulq_n_f32(acc, 1.0f / totW);
            chActW = fl.actionWeight;
        }
    }

    if (chActW >= 0.999 || fl.numMov == 0) {
        return out;
    }

    float       totW = 0.0f;
    float32x4_t acc  = vdupq_n_f32(0.0f);
    for (int i = 0; i < fl.numMov; i++) {
        int l = fl.movMap[i][slot];
        if (l >= 0) {
            const skanDenseChannel_t& e = fl.movDense[i][l];
            if (e.base) {
                acc = vfmaq_n_f32(acc, vld1q_f32(e.base + fl.movFrame[i] * e.strideFloats), fl.movW[i]);
                totW += fl.movW[i];
            }
        }
    }

    if (totW != 0.0f) {
        float t = (1.0f - chActW) / totW;
        out     = vfmaq_n_f32(vmulq_n_f32(out, chActW), acc, t);
    }
    return out;
}

static inline void StoreNeonToSkelMat4(SkelMat4& dst, const NeonSkelMat4& src)
{
    vst1q_f32(&dst.val[0][0], src.r[0]);
    vst1q_f32(&dst.val[1][0], src.r[1]);
    vst1q_f32(&dst.val[2][0], src.r[2]);
    vst1_f32(&dst.val[3][0], vget_low_f32(src.r[3]));
    dst.val[3][2] = vgetq_lane_f32(src.r[3], 2);
}

static inline void LoadSkelMat4ToNeon(NeonSkelMat4& dst, const SkelMat4& src)
{
    dst.r[0] = vsetq_lane_f32(0.0f, vld1q_f32(&src.val[0][0]), 3);
    dst.r[1] = vsetq_lane_f32(0.0f, vld1q_f32(&src.val[1][0]), 3);
    dst.r[2] = vsetq_lane_f32(0.0f, vld1q_f32(&src.val[2][0]), 3);
    float t3[4] = {src.val[3][0], src.val[3][1], src.val[3][2], 0.0f};
    dst.r[3]    = vld1q_f32(t3);
}

static inline void FlatVec3Cross(const float a[3], const float b[3], float out[3])
{
    out[0] = a[1] * b[2] - a[2] * b[1];
    out[1] = a[2] * b[0] - a[0] * b[2];
    out[2] = a[0] * b[1] - a[1] * b[0];
}

static inline float FlatVec3Norm(float v[3])
{
    float len = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    if (len > 0.0f) {
        float inv = 1.0f / len;
        v[0] *= inv;
        v[1] *= inv;
        v[2] *= inv;
    }
    return len;
}
#endif

void skeletor_c::BuildFlatSkeleton()
{
    const int numBones = m_Tiki->m_boneList.NumChannels();
    int       i, mesh, b;

    m_flatValid    = false;
    m_numFlatBones = numBones;
    if (numBones <= 0 || numBones > 1024) {
        return;
    }

    // Collect first-wins boneData_t per local bone index matching SkeletorLoadBonesFromBuffer
    const boneData_t **boneDatas = (const boneData_t **)calloc((size_t)numBones, sizeof(const boneData_t *));
    if (!boneDatas) {
        return;
    }
    for (mesh = 0; mesh < m_Tiki->numMeshes; mesh++) {
        skelHeaderGame_t *skelmodel = TIKI_GetSkel(m_Tiki->mesh[mesh]);
        if (!skelmodel) {
            continue;
        }
        for (b = 0; b < skelmodel->numBones; b++) {
            const boneData_t *bd    = &skelmodel->pBones[b];
            int               local = m_Tiki->m_boneList.GetLocalFromGlobal(bd->channel);
            if (local >= 0 && local < numBones && !boneDatas[local]) {
                boneDatas[local] = bd;
            }
        }
    }

    for (i = 0; i < numBones; i++) {
        if (!boneDatas[i] || !m_bone[i]) {
            free(boneDatas);
            return;
        }
    }

    int   *parentLocal     = (int *)malloc((size_t)numBones * sizeof(int));
    int   *ref0Local       = (int *)malloc((size_t)numBones * sizeof(int));
    int   *ref1Local       = (int *)malloc((size_t)numBones * sizeof(int));
    int   *wristOfShoulder = (int *)malloc((size_t)numBones * sizeof(int));
    float *upperLen        = (float *)calloc((size_t)numBones, sizeof(float));
    float *lowerLen        = (float *)calloc((size_t)numBones, sizeof(float));

    // Dependency adjacency matrix (numBones <= 1024, usually 42-61) via edge list
    int *indeg    = (int *)calloc((size_t)numBones, sizeof(int));
    int *edgeHead = (int *)malloc((size_t)numBones * sizeof(int));
    int *edgeTo   = (int *)malloc((size_t)(numBones * 4 + 4) * sizeof(int));
    int *edgeNext = (int *)malloc((size_t)(numBones * 4 + 4) * sizeof(int));
    int  numEdges = 0;

    if (!parentLocal || !ref0Local || !ref1Local || !wristOfShoulder || !upperLen || !lowerLen || !indeg
        || !edgeHead || !edgeTo || !edgeNext) {
        free(edgeNext);
        free(edgeTo);
        free(edgeHead);
        free(indeg);
        free(lowerLen);
        free(upperLen);
        free(wristOfShoulder);
        free(ref1Local);
        free(ref0Local);
        free(parentLocal);
        free(boneDatas);
        return;
    }

    for (i = 0; i < numBones; i++) {
        parentLocal[i]     = -1;
        ref0Local[i]       = -1;
        ref1Local[i]       = -1;
        wristOfShoulder[i] = -1;
        edgeHead[i]        = -1;
    }

    auto addEdge = [&](int u, int v) {
        if (u < 0 || u >= numBones || v < 0 || v >= numBones || u == v) {
            return;
        }
        for (int e = edgeHead[u]; e != -1; e = edgeNext[e]) {
            if (edgeTo[e] == v) {
                return;
            }
        }
        edgeTo[numEdges]   = v;
        edgeNext[numEdges] = edgeHead[u];
        edgeHead[u]        = numEdges++;
        indeg[v]++;
    };

    bool ok = true;
    for (i = 0; i < numBones; i++) {
        const boneData_t *bd = boneDatas[i];
        int               pl = (bd->parent < 0) ? -1 : m_Tiki->m_boneList.GetLocalFromGlobal(bd->parent);
        if (pl >= numBones) {
            ok = false;
            break;
        }
        parentLocal[i] = pl;
        if (pl >= 0) {
            addEdge(pl, i);
        }

        switch (bd->boneType) {
        case SKELBONE_IKELBOW: {
            int sh = m_Tiki->m_boneList.GetLocalFromGlobal(bd->refIndex[0]);
            if (sh < 0 || sh >= numBones) {
                ok = false;
                break;
            }
            ref0Local[i] = sh;
            upperLen[sh] = bd->length;
            addEdge(sh, i);
            break;
        }
        case SKELBONE_IKWRIST: {
            int sh = m_Tiki->m_boneList.GetLocalFromGlobal(bd->refIndex[0]);
            if (sh < 0 || sh >= numBones) {
                ok = false;
                break;
            }
            ref0Local[i]        = sh;
            wristOfShoulder[sh] = i;
            lowerLen[sh]        = bd->length;
            addEdge(sh, i);
            break;
        }
        case SKELBONE_AVROT: {
            int r0 = m_Tiki->m_boneList.GetLocalFromGlobal(bd->refIndex[0]);
            int r1 = m_Tiki->m_boneList.GetLocalFromGlobal(bd->refIndex[1]);
            if (r0 < 0 || r0 >= numBones || r1 < 0 || r1 >= numBones) {
                ok = false;
                break;
            }
            ref0Local[i] = r0;
            ref1Local[i] = r1;
            addEdge(r0, i);
            addEdge(r1, i);
            break;
        }
        case SKELBONE_HOSEROT:
        case SKELBONE_HOSEROTBOTH:
        case SKELBONE_HOSEROTPARENT: {
            int tgt = m_Tiki->m_boneList.GetLocalFromGlobal(bd->refIndex[0]);
            if (tgt < 0 || tgt >= numBones) {
                ok = false;
                break;
            }
            ref0Local[i] = tgt;
            addEdge(tgt, i);
            break;
        }
        default:
            break;
        }
        if (!ok) {
            break;
        }
    }

    int *queue      = (int *)malloc((size_t)numBones * sizeof(int));
    int *order      = (int *)malloc((size_t)numBones * sizeof(int));
    int *origToTopo = (int *)malloc((size_t)numBones * sizeof(int));
    int  qHead = 0, qTail = 0, nOrdered = 0;

    if (!queue || !order || !origToTopo) {
        ok = false;
    }

    if (ok) {
        for (i = 0; i < numBones; i++) {
            if (indeg[i] == 0) {
                queue[qTail++] = i;
            }
        }
        while (qHead < qTail) {
            int u             = queue[qHead++];
            order[nOrdered++] = u;
            for (int e = edgeHead[u]; e != -1; e = edgeNext[e]) {
                int v = edgeTo[e];
                if (--indeg[v] == 0) {
                    queue[qTail++] = v;
                }
            }
        }
    }

    if (ok && nOrdered == numBones) {
        for (i = 0; i < numBones; i++) {
            origToTopo[order[i]] = i;
        }

        m_flatBones       = (skelFlatBone_t *)Skel_Alloc((size_t)numBones * sizeof(skelFlatBone_t));
        m_origToTopo      = (short int *)Skel_Alloc((size_t)numBones * sizeof(short int));
        m_flatCachedBones = (SkelMat4 *)Skel_Alloc((size_t)numBones * sizeof(SkelMat4));
        m_rotGlobalCh     = (int *)Skel_Alloc((size_t)numBones * sizeof(int));
        m_posGlobalCh     = (int *)Skel_Alloc((size_t)numBones * sizeof(int));
        m_flatControllers = (const float **)Skel_Alloc((size_t)numBones * sizeof(const float *));
        memset(m_flatControllers, 0, (size_t)numBones * sizeof(const float *));

        for (i = 0; i < numBones; i++) {
            m_origToTopo[i] = (short int)origToTopo[i];
        }

        for (i = 0; i < numBones; i++) {
            const boneData_t *bd = boneDatas[i];
            m_rotGlobalCh[i]     = -1;
            m_posGlobalCh[i]     = -1;
            if (bd->boneType == SKELBONE_ROTATION) {
                m_rotGlobalCh[i] = bd->channelIndex[0];
            } else if (bd->boneType == SKELBONE_POSROT || bd->boneType == SKELBONE_IKWRIST) {
                m_rotGlobalCh[i] = bd->channelIndex[0];
                m_posGlobalCh[i] = bd->channelIndex[1];
            }
            m_flatCachedBones[i].MakeIdentity();
        }

        for (i = 0; i < numBones; i++) {
            const int         oi = order[i];
            const boneData_t *bd = boneDatas[oi];
            skelFlatBone_t&   fd = m_flatBones[i];
            memset(&fd, 0, sizeof(fd));
            fd.type       = (unsigned char)bd->boneType;
            fd.origIdx    = (short)oi;
            fd.parentTopo = (parentLocal[oi] < 0) ? -1 : (short)origToTopo[parentLocal[oi]];
            fd.ref0Topo   = (ref0Local[oi] < 0) ? -1 : (short)origToTopo[ref0Local[oi]];
            fd.ref1Topo   = (ref1Local[oi] < 0) ? -1 : (short)origToTopo[ref1Local[oi]];
            fd.wristOrig  = (short)wristOfShoulder[oi];
            fd.quatSlot   = (short)(oi * 2 + 0);
            fd.posSlot    = (short)(oi * 2 + 1);
            if (bd->boneType == SKELBONE_IKSHOULDER && fd.wristOrig >= 0) {
                fd.quatSlot = (short)(fd.wristOrig * 2 + 0);
                fd.posSlot  = (short)(fd.wristOrig * 2 + 1);
            }
            fd.basePos[0] = bd->offset[0];
            fd.basePos[1] = bd->offset[1];
            fd.basePos[2] = bd->offset[2];
            fd.basePos[3] = 0.0f;
            if (bd->boneType == SKELBONE_HOSEROTBOTH || bd->boneType == SKELBONE_HOSEROTPARENT) {
                fd.basePos[0] = -bd->offset[0];
                fd.basePos[2] = -bd->offset[2];
            }
            fd.upperLen  = upperLen[oi];
            fd.lowerLen  = lowerLen[oi];
            fd.bendRatio = bd->bendRatio;
            fd.bendMax   = bd->bendMax;
            fd.spinRatio = bd->spinRatio;
            fd.weight    = bd->weight;
        }

        m_flatValid       = true;
        m_flatDirty       = true;
        m_flatEvalMask[0] = 0;
        m_flatEvalMask[1] = 0;
    }

    free(origToTopo);
    free(order);
    free(queue);
    free(edgeNext);
    free(edgeTo);
    free(edgeHead);
    free(indeg);
    free(lowerLen);
    free(upperLen);
    free(wristOfShoulder);
    free(ref1Local);
    free(ref0Local);
    free(parentLocal);
    free(boneDatas);
}

const short int *skeletor_c::GetAnimChannelMap(const skelAnimDataGameHeader_t *anim, unsigned int& usedMask) const
{
    const uintptr_t h    = (uintptr_t)anim;
    const size_t    base = ((h >> 6) ^ (h >> 13)) & (SKEL_ANIM_MAP_CACHE_SIZE - 1);

    // Fast path: 4-way probe for an existing valid entry
    for (size_t k = 0; k < 4; k++) {
        const size_t       s    = (base + k) & (SKEL_ANIM_MAP_CACHE_SIZE - 1);
        skelAnimMapSlot_t& slot = m_animMapCache[s];
        if (slot.anim == anim && slot.generation == anim->animGeneration && slot.localCh) {
            usedMask |= (1u << s);
            return slot.localCh;
        }
    }

    // Full scan on cold miss: reuse an existing spilled slot if present, else pick first unpinned slot
    size_t victim = SKEL_ANIM_MAP_CACHE_SIZE;
    for (size_t k = 0; k < SKEL_ANIM_MAP_CACHE_SIZE; k++) {
        const size_t       s    = (base + k) & (SKEL_ANIM_MAP_CACHE_SIZE - 1);
        skelAnimMapSlot_t& slot = m_animMapCache[s];
        if (slot.anim == anim && slot.generation == anim->animGeneration && slot.localCh) {
            usedMask |= (1u << s);
            return slot.localCh;
        }
        if (victim == SKEL_ANIM_MAP_CACHE_SIZE && (usedMask & (1u << s)) == 0u) {
            victim = s;
        }
    }

    if (victim == SKEL_ANIM_MAP_CACHE_SIZE) {
        // All 32 slots are pinned by the current pose: signal fallback to polymorphic solver
        // rather than overwriting an active slot referenced earlier in the same pose.
        return NULL;
    }

    const int stride = m_numFlatBones * 2;
    if (!m_animMapPool) {
        m_animMapPool =
            (short int *)Skel_Alloc((size_t)SKEL_ANIM_MAP_CACHE_SIZE * (size_t)stride * sizeof(short int));
    }

    short int *map = m_animMapPool + victim * (size_t)stride;
    for (int i = 0; i < m_numFlatBones; i++) {
        int r          = (m_rotGlobalCh[i] >= 0) ? anim->channelList.GetLocalFromGlobal(m_rotGlobalCh[i]) : -1;
        int p          = (m_posGlobalCh[i] >= 0) ? anim->channelList.GetLocalFromGlobal(m_posGlobalCh[i]) : -1;
        map[i * 2 + 0] = (r >= 0 && r < anim->nTotalChannels) ? (short int)r : -1;
        map[i * 2 + 1] = (p >= 0 && p < anim->nTotalChannels) ? (short int)p : -1;
    }

    skelAnimMapSlot_t& slot = m_animMapCache[victim];
    slot.anim               = anim;
    slot.generation         = anim->animGeneration;
    slot.localCh            = map;
    usedMask |= (1u << victim);
    return map;
}

void skeletor_c::EvaluateFlatPose(skelBoneCache_t *outCache, const uint64_t *onlyMask) const
{
    const int n = m_numFlatBones;

#if defined(__aarch64__) || defined(_M_ARM64)
    FlatFrameList fl;
    fl.numMov       = m_frameList.numMovementFrames;
    fl.numAct       = m_frameList.numActionFrames;
    fl.actionWeight = m_frameList.actionWeight;

    bool                            allDense    = true;
    unsigned int                    usedMapMask = 0u;
    const skelAnimDataGameHeader_t *prevAnim    = NULL;
    const short int                *prevMap     = NULL;

    for (int i = 0; i < fl.numMov; i++) {
        const skanBlendInfo&            bi   = m_frameList.m_blendInfo[i];
        const skelAnimDataGameHeader_t *anim = bi.pAnimationData;
        if (!anim || !anim->pDenseChannels) {
            allDense = false;
            break;
        }
        int f = bi.frame;
        if (f < 0) f = 0;
        else if (f >= anim->numFrames) f = anim->numFrames - 1;
        if (anim != prevAnim) {
            prevAnim = anim;
            prevMap  = GetAnimChannelMap(anim, usedMapMask);
            if (!prevMap) {
                allDense = false;
                break;
            }
        }
        fl.movDense[i] = anim->pDenseChannels;
        fl.movMap[i]   = prevMap;
        fl.movFrame[i] = (size_t)f;
        fl.movW[i]     = bi.weight;
    }

    if (allDense) {
        for (int i = 0; i < fl.numAct; i++) {
            const skanBlendInfo&            bi   = m_frameList.m_blendInfo[i + MAX_SKEL_BLEND_MOVEMENT_FRAMES];
            const skelAnimDataGameHeader_t *anim = bi.pAnimationData;
            if (!anim || !anim->pDenseChannels) {
                allDense = false;
                break;
            }
            int f = bi.frame;
            if (f < 0) f = 0;
            else if (f >= anim->numFrames) f = anim->numFrames - 1;
            if (anim != prevAnim) {
                prevAnim = anim;
                prevMap  = GetAnimChannelMap(anim, usedMapMask);
                if (!prevMap) {
                    allDense = false;
                    break;
                }
            }
            fl.actDense[i] = anim->pDenseChannels;
            fl.actMap[i]   = prevMap;
            fl.actFrame[i] = (size_t)f;
            fl.actW[i]     = bi.weight;
        }
    }

    if (!allDense) {
        // Fallback to polymorphic bones if a legacy animation lacks dense channels
        for (int i = 0; i < n; i++) {
            m_bone[i]->m_controller = (float *)m_flatControllers[i];
            m_bone[i]->m_isDirty    = true;
        }
        for (int i = 0; i < n; i++) {
            const SkelMat4& bm   = m_bone[i]->GetTransform(&m_frameList);
            m_flatCachedBones[i] = bm;
            if (outCache) {
                VectorCopy(bm[3], outCache[i].offset);
                outCache[i].offset[3] = 0.0f;
                for (int j = 0; j < 3; j++) {
                    outCache[i].matrix[j][0] = bm[j][0];
                    outCache[i].matrix[j][1] = bm[j][1];
                    outCache[i].matrix[j][2] = bm[j][2];
                    outCache[i].matrix[j][3] = 0.0f;
                }
            }
        }
        m_flatDirty = false;
        return;
    }

    NeonSkelMat4  stackMats[128];
    float32x4_t   stackWristPos[128];
    float32x4_t   stackWristAngle[128];
    float         stackCosElbow[128];
    NeonSkelMat4 *mats         = stackMats;
    float32x4_t  *ikWristPos   = stackWristPos;
    float32x4_t  *ikWristAngle = stackWristAngle;
    float        *ikCosElbow   = stackCosElbow;
    void         *heapBuf      = NULL;

    if (n > 128) {
        const size_t sz = (size_t)n * (sizeof(NeonSkelMat4) + 2 * sizeof(float32x4_t) + sizeof(float)) + 64;
        heapBuf         = malloc(sz);
        if (!heapBuf) {
            for (int i = 0; i < n; i++) {
                m_bone[i]->m_controller = (float *)m_flatControllers[i];
                m_bone[i]->m_isDirty    = true;
            }
            for (int i = 0; i < n; i++) {
                const SkelMat4& bm   = m_bone[i]->GetTransform(&m_frameList);
                m_flatCachedBones[i] = bm;
                if (outCache) {
                    VectorCopy(bm[3], outCache[i].offset);
                    outCache[i].offset[3] = 0.0f;
                    for (int j = 0; j < 3; j++) {
                        outCache[i].matrix[j][0] = bm[j][0];
                        outCache[i].matrix[j][1] = bm[j][1];
                        outCache[i].matrix[j][2] = bm[j][2];
                        outCache[i].matrix[j][3] = 0.0f;
                    }
                }
            }
            m_flatDirty = false;
            return;
        }
        uintptr_t p     = ((uintptr_t)heapBuf + 15u) & ~(uintptr_t)15u;
        mats            = (NeonSkelMat4 *)p;
        p += (size_t)n * sizeof(NeonSkelMat4);
        ikWristPos = (float32x4_t *)p;
        p += (size_t)n * sizeof(float32x4_t);
        ikWristAngle = (float32x4_t *)p;
        p += (size_t)n * sizeof(float32x4_t);
        ikCosElbow = (float *)p;
    }

    const NeonSkelMat4 ident     = {{{1.0f, 0.0f, 0.0f, 0.0f},
                                     {0.0f, 1.0f, 0.0f, 0.0f},
                                     {0.0f, 0.0f, 1.0f, 0.0f},
                                     {0.0f, 0.0f, 0.0f, 0.0f}}};
    const bool         hasCtrls  = (m_numFlatControllers != 0);

    if (onlyMask) {
        // Seed already-evaluated cached bones so partial queries reuse prior ancestors in O(1).
        uint64_t seed0 = m_flatEvalMask[0] & ~onlyMask[0];
        uint64_t seed1 = m_flatEvalMask[1] & ~onlyMask[1];
        while (seed0) {
            const int s = Skel_CTZ64(seed0);
            seed0 &= seed0 - 1;
            LoadSkelMat4ToNeon(mats[s], m_flatCachedBones[m_flatBones[s].origIdx]);
        }
        while (seed1) {
            const int s = 64 + Skel_CTZ64(seed1);
            seed1 &= seed1 - 1;
            LoadSkelMat4ToNeon(mats[s], m_flatCachedBones[m_flatBones[s].origIdx]);
        }
    }

    int      nextTopo = 0;
    uint64_t rem0     = onlyMask ? onlyMask[0] : 0;
    uint64_t rem1     = onlyMask ? onlyMask[1] : 0;
    for (;;) {
        int t;
        if (onlyMask) {
            if (rem0) {
                t = Skel_CTZ64(rem0);
                rem0 &= rem0 - 1;
            } else if (rem1) {
                t = 64 + Skel_CTZ64(rem1);
                rem1 &= rem1 - 1;
            } else {
                break;
            }
        } else {
            if (nextTopo >= n) {
                break;
            }
            t = nextTopo++;
        }
        const skelFlatBone_t& fd  = m_flatBones[t];
        NeonSkelMat4&         dst = mats[t];

        switch (fd.type) {
        case SKELBONE_ROTATION: {
            float32x4_t  qv = FlatSlerpNEON(fl, fd.quatSlot);
            NeonSkelMat4 inc;
            FlatQuatToMatNEON(qv, inc.r[0], inc.r[1], inc.r[2]);
            inc.r[3] = vld1q_f32(fd.basePos);
            if (fd.parentTopo >= 0) {
                FlatMatMulFMA(dst, inc, mats[fd.parentTopo]);
            } else {
                dst = inc;
            }
            if (SKEL_UNLIKELY(hasCtrls) && m_flatControllers[fd.origIdx]) {
                float32x4_t c0, c1, c2;
                FlatQuatToMatNEON(vld1q_f32(m_flatControllers[fd.origIdx]), c0, c1, c2);
                float32x4_t t0 = dst.r[0], t1 = dst.r[1], t2 = dst.r[2];
                dst.r[0] = vfmaq_laneq_f32(vfmaq_laneq_f32(vmulq_laneq_f32(c0, t0, 0), c1, t0, 1), c2, t0, 2);
                dst.r[1] = vfmaq_laneq_f32(vfmaq_laneq_f32(vmulq_laneq_f32(c0, t1, 0), c1, t1, 1), c2, t1, 2);
                dst.r[2] = vfmaq_laneq_f32(vfmaq_laneq_f32(vmulq_laneq_f32(c0, t2, 0), c1, t2, 1), c2, t2, 2);
            }
            break;
        }
        case SKELBONE_POSROT: {
            float32x4_t  qv = FlatSlerpNEON(fl, fd.quatSlot);
            float32x4_t  pv = FlatLerp3NEON(fl, fd.posSlot);
            NeonSkelMat4 inc;
            FlatQuatToMatNEON(qv, inc.r[0], inc.r[1], inc.r[2]);
            inc.r[3] = pv;
            if (fd.parentTopo >= 0) {
                FlatMatMulFMA(dst, inc, mats[fd.parentTopo]);
            } else {
                dst = inc;
            }
            if (SKEL_UNLIKELY(hasCtrls) && m_flatControllers[fd.origIdx]) {
                float32x4_t c0, c1, c2;
                FlatQuatToMatNEON(vld1q_f32(m_flatControllers[fd.origIdx]), c0, c1, c2);
                float32x4_t t0 = dst.r[0], t1 = dst.r[1], t2 = dst.r[2];
                dst.r[0] = vfmaq_laneq_f32(vfmaq_laneq_f32(vmulq_laneq_f32(c0, t0, 0), c1, t0, 1), c2, t0, 2);
                dst.r[1] = vfmaq_laneq_f32(vfmaq_laneq_f32(vmulq_laneq_f32(c0, t1, 0), c1, t1, 1), c2, t1, 2);
                dst.r[2] = vfmaq_laneq_f32(vfmaq_laneq_f32(vmulq_laneq_f32(c0, t2, 0), c1, t2, 1), c2, t2, 2);
            }
            break;
        }
        case SKELBONE_AVROT: {
            float               m1[3][3], m2[3][3];
            SkelQuat            q1, q2, cq;
            const NeonSkelMat4& r1 = mats[fd.ref0Topo];
            const NeonSkelMat4& r2 = mats[fd.ref1Topo];
            for (int r = 0; r < 3; r++) {
                float tmp[4];
                vst1q_f32(tmp, r1.r[r]);
                memcpy(m1[r], tmp, 12);
                vst1q_f32(tmp, r2.r[r]);
                memcpy(m2[r], tmp, 12);
            }
            MatToQuat(m1, q1.val);
            MatToQuat(m2, q2.val);
            Slerp(q1, q2, fd.weight, &cq);
            FlatQuatToMatNEON(vld1q_f32(cq.val), dst.r[0], dst.r[1], dst.r[2]);
            float32x4_t bp = vld1q_f32(fd.basePos);
            if (fd.parentTopo >= 0) {
                const NeonSkelMat4& pm = mats[fd.parentTopo];
                dst.r[3]               = vaddq_f32(
                    vfmaq_laneq_f32(vfmaq_laneq_f32(vmulq_laneq_f32(pm.r[0], bp, 0), pm.r[1], bp, 1), pm.r[2], bp, 2),
                    pm.r[3]
                );
            } else {
                dst.r[3] = bp;
            }
            break;
        }
        case SKELBONE_HOSEROT:
        case SKELBONE_HOSEROTBOTH:
        case SKELBONE_HOSEROTPARENT: {
            NeonSkelMat4 ptm = (fd.parentTopo >= 0) ? mats[fd.parentTopo] : ident;
            NeonSkelMat4 ttm = mats[fd.ref0Topo];
            if (fd.type == SKELBONE_HOSEROTBOTH) {
                ttm.r[0] = vnegq_f32(ttm.r[0]);
                ttm.r[2] = vnegq_f32(ttm.r[2]);
                ptm.r[0] = vnegq_f32(ptm.r[0]);
                ptm.r[2] = vnegq_f32(ptm.r[2]);
            } else if (fd.type == SKELBONE_HOSEROTPARENT) {
                ptm.r[0] = vnegq_f32(ptm.r[0]);
                ptm.r[2] = vnegq_f32(ptm.r[2]);
            }
            float a0[4], t0[4], rotaxis[3];
            vst1q_f32(a0, ptm.r[0]);
            vst1q_f32(t0, ttm.r[0]);
            FlatVec3Cross(t0, a0, rotaxis);
            float s = rotaxis[0] * rotaxis[0] + rotaxis[1] * rotaxis[1] + rotaxis[2] * rotaxis[2];
            if (s == 0.0f) {
                rotaxis[0] = 1.0f;
            } else if (s != 1.0f) {
                float inv = 1.0f / sqrtf(s);
                rotaxis[0] *= inv;
                rotaxis[1] *= inv;
                rotaxis[2] *= inv;
            }
            s           = vaddvq_f32(vmulq_f32(ptm.r[0], ttm.r[0]));
            float angle = (s < 1.0f) ? ((s > -0.999) ? acosf(s) : 6.2831855f) : 0.0f;
            float vScale = angle * fd.bendRatio;
            if (vScale > fd.bendMax) {
                vScale = fd.bendMax;
            }

            float32x4_t rav = {rotaxis[0], rotaxis[1], rotaxis[2], 0.0f};
            float       rx  = vaddvq_f32(vmulq_f32(rav, ptm.r[0]));
            float       ry  = vaddvq_f32(vmulq_f32(rav, ptm.r[1]));
            float       rz  = vaddvq_f32(vmulq_f32(rav, ptm.r[2]));

            float    c  = cosf(vScale * 0.5f);
            float    s2 = 1.0f - c * c;
            float    l  = (s2 > 0.0f) ? sqrtf(s2) : 0.0f;
            SkelQuat cq(rx * l, ry * l, rz * l, c);

            if (fd.spinRatio < 1.0f) {
                float rel[3][3];
                for (int r = 0; r < 3; r++) {
                    rel[r][0] = vaddvq_f32(vmulq_f32(ttm.r[r], ptm.r[0]));
                    rel[r][1] = vaddvq_f32(vmulq_f32(ttm.r[r], ptm.r[1]));
                    rel[r][2] = vaddvq_f32(vmulq_f32(ttm.r[r], ptm.r[2]));
                }
                SkelQuat tq;
                MatToQuat(rel, tq.val);
                Slerp(tq, cq, fd.spinRatio, &cq);
            }
            NeonSkelMat4 localM;
            FlatQuatToMatNEON(vld1q_f32(cq.val), localM.r[0], localM.r[1], localM.r[2]);
            localM.r[3] = vld1q_f32(fd.basePos);
            FlatMatMulFMA(dst, localM, ptm);
            break;
        }
        case SKELBONE_IKSHOULDER: {
            if (fd.wristOrig < 0) {
                dst             = ident;
                ikWristPos[t]   = vdupq_n_f32(0.0f);
                ikWristAngle[t] = (float32x4_t){0.0f, 0.0f, 0.0f, 1.0f};
                ikCosElbow[t]   = 1.0f;
                break;
            }
            NeonSkelMat4 bm = (fd.parentTopo >= 0) ? mats[fd.parentTopo] : ident;
            float32x4_t  bp = vld1q_f32(fd.basePos);
            bm.r[3]         = vaddq_f32(
                vfmaq_laneq_f32(vfmaq_laneq_f32(vmulq_laneq_f32(bm.r[0], bp, 0), bm.r[1], bp, 1), bm.r[2], bp, 2),
                bm.r[3]
            );
            bm.r[0] = vnegq_f32(bm.r[0]);
            bm.r[2] = vnegq_f32(bm.r[2]);

            float32x4_t wq  = FlatSlerpNEON(fl, fd.quatSlot);
            float32x4_t wp  = FlatLerp3NEON(fl, fd.posSlot);
            ikWristAngle[t] = wq;
            ikWristPos[t]   = wp;

            float32x4_t t0, t1, t2;
            FlatQuatToMatNEON(wq, t0, t1, t2);
            dst = bm;

            float32x4_t diff          = vsubq_f32(wp, bm.r[3]);
            float       sinUpperAngle = sqrtf(vaddvq_f32(vmulq_f32(diff, diff)));
            if (sinUpperAngle > 0.0f) {
                dst.r[0] = vmulq_n_f32(diff, 1.0f / sinUpperAngle);
            } else {
                dst.r[0] = diff;
            }

            float b2[4], d0[4], tm2[4], c1[3], c2[3], c3[3];
            vst1q_f32(b2, bm.r[2]);
            vst1q_f32(d0, dst.r[0]);
            vst1q_f32(tm2, t2);
            FlatVec3Cross(b2, d0, c1);
            FlatVec3Cross(tm2, d0, c2);
            float yv[3] = {c1[0] + c2[0], c1[1] + c2[1], c1[2] + c2[2]};
            if (FlatVec3Norm(yv) == 0.0f) {
                yv[1] = 1.0f;
            }
            FlatVec3Cross(d0, yv, c3);
            dst.r[1] = (float32x4_t){yv[0], yv[1], yv[2], 0.0f};
            dst.r[2] = (float32x4_t){c3[0], c3[1], c3[2], 0.0f};

            float cosUpperAngle = fd.upperLen + fd.lowerLen - 0.001;
            if (sinUpperAngle > cosUpperAngle) {
                sinUpperAngle = cosUpperAngle;
                ikWristPos[t] = vfmaq_n_f32(dst.r[3], dst.r[0], cosUpperAngle);
            }

            float maxLength = 1.0f;
            if (sinUpperAngle > 1e-6f && fd.upperLen > 0.0f) {
                maxLength = (sinUpperAngle * sinUpperAngle + fd.upperLen * fd.upperLen - fd.lowerLen * fd.lowerLen)
                          / (2.0f * sinUpperAngle * fd.upperLen);
                if (maxLength > 1.0f) {
                    maxLength = 1.0f;
                } else if (maxLength < -1.0f) {
                    maxLength = -1.0f;
                }
            }
            if (fd.upperLen > 0.0f && fd.lowerLen > 0.0f) {
                ikCosElbow[t] =
                    -((fd.lowerLen * fd.lowerLen + fd.upperLen * fd.upperLen - sinUpperAngle * sinUpperAngle)
                      / (2.0f * fd.upperLen * fd.lowerLen));
            } else {
                ikCosElbow[t] = 1.0f;
            }
            float l2     = 1.0f - maxLength * maxLength;
            float length = (l2 > 0.0f) ? -sqrtf(l2) : 0.0f;

            float32x4_t r0 = dst.r[0], r1 = dst.r[1];
            dst.r[0] = vfmaq_n_f32(vmulq_n_f32(r0, maxLength), r1, -length);
            dst.r[1] = vfmaq_n_f32(vmulq_n_f32(r1, maxLength), r0, length);
            break;
        }
        case SKELBONE_IKELBOW: {
            int sh  = fd.ref0Topo;
            dst     = mats[sh];
            dst.r[3] = vfmaq_n_f32(dst.r[3], dst.r[0], m_flatBones[sh].upperLen);
            float ce = ikCosElbow[sh];
            if (ce > 1.0f) ce = 1.0f;
            else if (ce < -1.0f) ce = -1.0f;
            float       e2      = 1.0f - ce * ce;
            float       fLength = (e2 > 0.0f) ? sqrtf(e2) : 0.0f;
            float32x4_t r0      = dst.r[0], r1 = dst.r[1];
            dst.r[0]            = vfmaq_n_f32(vmulq_n_f32(r0, ce), r1, -fLength);
            dst.r[1]            = vfmaq_n_f32(vmulq_n_f32(r1, ce), r0, fLength);
            break;
        }
        case SKELBONE_IKWRIST: {
            int sh = fd.ref0Topo;
            FlatQuatToMatNEON(ikWristAngle[sh], dst.r[0], dst.r[1], dst.r[2]);
            dst.r[3] = ikWristPos[sh];
            break;
        }
        default: {
            dst = (fd.parentTopo >= 0) ? mats[fd.parentTopo] : ident;
            break;
        }
        }

        const int oi = fd.origIdx;
        StoreNeonToSkelMat4(m_flatCachedBones[oi], dst);
        if (outCache) {
            vst1q_f32(outCache[oi].offset, dst.r[3]);
            vst1q_f32(outCache[oi].matrix[0], dst.r[0]);
            vst1q_f32(outCache[oi].matrix[1], dst.r[1]);
            vst1q_f32(outCache[oi].matrix[2], dst.r[2]);
        }
    }

    if (heapBuf) {
        free(heapBuf);
    }
    if (!onlyMask) {
        m_flatDirty = false;
    }
#else
    for (int i = 0; i < n; i++) {
        m_bone[i]->m_controller = (float *)m_flatControllers[i];
        m_bone[i]->m_isDirty    = true;
    }
    for (int i = 0; i < n; i++) {
        const SkelMat4& bm   = m_bone[i]->GetTransform(&m_frameList);
        m_flatCachedBones[i] = bm;
        if (outCache) {
            VectorCopy(bm[3], outCache[i].offset);
            outCache[i].offset[3] = 0.0f;
            for (int j = 0; j < 3; j++) {
                outCache[i].matrix[j][0] = bm[j][0];
                outCache[i].matrix[j][1] = bm[j][1];
                outCache[i].matrix[j][2] = bm[j][2];
                outCache[i].matrix[j][3] = 0.0f;
            }
        }
    }
    m_flatDirty = false;
#endif
}

void skeletor_c::GetFrame(skelAnimFrame_t *newFrame)
{
    int boneNum;
    int numBones;

    numBones = m_Tiki->m_boneList.NumChannels();

    if (m_flatValid) {
        if (m_flatDirty) {
            EvaluateFlatPose(NULL);
        }
        memcpy(newFrame->bones, m_flatCachedBones, (size_t)numBones * sizeof(SkelMat4));
    } else {
        for (boneNum = 0; boneNum < numBones; boneNum++) {
            newFrame->bones[boneNum] = GetBoneFrame(boneNum);
        }
    }

    newFrame->bounds[0] = m_frameBounds[0];
    newFrame->bounds[1] = m_frameBounds[1];
    newFrame->radius    = m_frameRadius;
}

void skeletor_c::GetBoneCache(skelBoneCache_t *bones, int numBones) const
{
    if (m_flatValid && numBones == m_numFlatBones) {
        if (m_flatDirty) {
            EvaluateFlatPose(bones);
            return;
        }
        for (int i = 0; i < numBones; i++) {
            const SkelMat4& bm = m_flatCachedBones[i];
            bones[i].offset[0] = bm[3][0];
            bones[i].offset[1] = bm[3][1];
            bones[i].offset[2] = bm[3][2];
            bones[i].offset[3] = 0.0f;
            for (int j = 0; j < 3; j++) {
                bones[i].matrix[j][0] = bm[j][0];
                bones[i].matrix[j][1] = bm[j][1];
                bones[i].matrix[j][2] = bm[j][2];
                bones[i].matrix[j][3] = 0.0f;
            }
        }
        return;
    }

    for (int i = 0; i < numBones; i++) {
        const SkelMat4& bm = GetBoneFrame(i);
        bones[i].offset[0] = bm[3][0];
        bones[i].offset[1] = bm[3][1];
        bones[i].offset[2] = bm[3][2];
        bones[i].offset[3] = 0.0f;
        for (int j = 0; j < 3; j++) {
            bones[i].matrix[j][0] = bm[j][0];
            bones[i].matrix[j][1] = bm[j][1];
            bones[i].matrix[j][2] = bm[j][2];
            bones[i].matrix[j][3] = 0.0f;
        }
    }
}

SkelMat4& skeletor_c::GetBoneFrame(int boneIndex) const
{
    if (m_flatValid) {
        if (m_flatDirty) {
            if (m_numFlatBones <= 128 && m_origToTopo && boneIndex >= 0 && boneIndex < m_numFlatBones) {
                const int topo = m_origToTopo[boneIndex];
                if (m_flatEvalMask[topo >> 6] & (1ULL << (topo & 63))) {
                    return m_flatCachedBones[boneIndex];
                }
                uint64_t need[2] = {0, 0};
                int      stack[128];
                int      sp = 0;
                need[topo >> 6] |= (1ULL << (topo & 63));
                stack[sp++] = topo;
                while (sp > 0) {
                    const skelFlatBone_t& fd      = m_flatBones[stack[--sp]];
                    const int             deps[3] = {fd.parentTopo, fd.ref0Topo, fd.ref1Topo};
                    for (int d = 0; d < 3; d++) {
                        const int dt = deps[d];
                        if (dt >= 0 && !(need[dt >> 6] & (1ULL << (dt & 63)))) {
                            // Reuse already-evaluated non-IK ancestors from m_flatCachedBones
                            // (IKELBOW/IKWRIST need IKSHOULDER's local solver outputs).
                            if ((m_flatEvalMask[dt >> 6] & (1ULL << (dt & 63)))
                                && m_flatBones[dt].type != SKELBONE_IKSHOULDER) {
                                continue;
                            }
                            need[dt >> 6] |= (1ULL << (dt & 63));
                            stack[sp++] = dt;
                        }
                    }
                }
                EvaluateFlatPose(NULL, need);
                m_flatEvalMask[0] |= need[0];
                m_flatEvalMask[1] |= need[1];
                return m_flatCachedBones[boneIndex];
            }
            EvaluateFlatPose(NULL);
        }
        return m_flatCachedBones[boneIndex];
    }
    return m_bone[boneIndex]->GetTransform(&m_frameList);
}

bool skeletor_c::IsBoneOnGround(int boneIndex, float threshold)
{
    return GetBoneFrame(boneIndex).val[3][2] < threshold;
}

float skeletor_c::GetRadius()
{
    return m_frameRadius;
}

float skeletor_c::GetCentroidRadius(float *centroid)
{
    centroid[0] = (m_frameBounds[0][0] + m_frameBounds[1][0]) * 0.5f;
    centroid[1] = (m_frameBounds[0][1] + m_frameBounds[1][1]) * 0.5f;
    centroid[2] = (m_frameBounds[0][2] + m_frameBounds[1][2]) * 0.5f;
    return m_frameRadius;
}

int skeletor_c::GetMorphWeightFrame(int index, float time, int *data, int maxTargets)
{
    return GetMorphWeightFrame(data, maxTargets);
}

float DecodeFrameValue(skanChannelHdr *channelFrames, int desiredFrameNum)
{
    skanGameFrame *foundFrame;
    size_t         frameSize;
    int            i;

    if (!channelFrames || !channelFrames->ary_frames || channelFrames->nFramesInChannel <= 0) {
        return 0.0f;
    }

    frameSize = (sizeof(skanGameFrame) - sizeof(skanGameFrame::pChannelData) + sizeof(float));

    foundFrame = channelFrames->ary_frames;

    for (i = 0; i < channelFrames->nFramesInChannel; i++) {
        if (foundFrame->nFrameNum >= desiredFrameNum) {
            break;
        }

        foundFrame = (skanGameFrame *)((byte *)foundFrame + frameSize);
    }

    if (i >= channelFrames->nFramesInChannel) {
        foundFrame = (skanGameFrame *)((byte *)channelFrames->ary_frames
                                       + (size_t)(channelFrames->nFramesInChannel - 1) * frameSize);
    } else if (foundFrame->nFrameNum > desiredFrameNum) {
        int prev = foundFrame->nPrevFrameIndex;
        if (prev < 0) {
            prev = 0;
        } else if (prev >= channelFrames->nFramesInChannel) {
            prev = channelFrames->nFramesInChannel - 1;
        }
        foundFrame = (skanGameFrame *)((byte *)channelFrames->ary_frames + (size_t)prev * frameSize);
    }

    return foundFrame->pChannelData[0];
}

int skeletor_c::GetMorphWeightFrame(int *data, int maxTargets)
{
    int   numTargets;
    int   animChannelNum;
    int   blendNum;
    float weight;
    int   modelChannelNum;
    float channelData;

    numTargets = m_morphTargetList.NumChannels();

    if (!numTargets || numTargets > maxTargets) {
        return 0;
    }

    memset(data, 0, sizeof(*data) * numTargets);

    for (blendNum = 0; blendNum < m_frameList.numMovementFrames; blendNum++) {
        const skanBlendInfo& blendInfo = m_frameList.m_blendInfo[blendNum];
        weight                         = blendInfo.weight;

        if (weight > 0.001) {
            for (modelChannelNum = 0; modelChannelNum < numTargets; modelChannelNum++) {
                animChannelNum = m_morphTargetList.GlobalChannel(modelChannelNum);
                animChannelNum = blendInfo.pAnimationData->channelList.LocalChannel(animChannelNum);

                if (animChannelNum >= 0 && animChannelNum < blendInfo.pAnimationData->nTotalChannels) {
                    channelData =
                        DecodeFrameValue(&blendInfo.pAnimationData->ary_channels[animChannelNum], blendInfo.frame);
                    data[modelChannelNum] += (int)(channelData * weight);
                }
            }
        }
    }

    for (blendNum = 0; blendNum < m_frameList.numActionFrames; blendNum++) {
        const skanBlendInfo& blendInfo = m_frameList.m_blendInfo[blendNum + MAX_SKEL_BLEND_MOVEMENT_FRAMES];
        weight                         = blendInfo.weight;

        if (weight > 0.001) {
            for (modelChannelNum = 0; modelChannelNum < numTargets; modelChannelNum++) {
                animChannelNum = m_morphTargetList.GlobalChannel(modelChannelNum);
                animChannelNum = blendInfo.pAnimationData->channelList.LocalChannel(animChannelNum);

                if (animChannelNum >= 0 && animChannelNum < blendInfo.pAnimationData->nTotalChannels) {
                    channelData =
                        DecodeFrameValue(&blendInfo.pAnimationData->ary_channels[animChannelNum], blendInfo.frame);
                    data[modelChannelNum] += (int)(channelData * weight);
                }
            }
        }
    }

    if (m_headBoneIndex >= 0 && !VectorCompareEpsilon(m_eyeTargetPos, vec3_origin, EPSILON)) {
        SkelVec3        lookPos    = m_eyeTargetPos;
        const SkelMat4& headOrient = GetBoneFrame(m_headBoneIndex);
        SkelMat4        invHeadOrient;
        invHeadOrient.TransposeRotOf(headOrient);

        SkelVec3 temp = lookPos;
        lookPos[0]    = temp[0] * invHeadOrient[0][0] + temp[1] * invHeadOrient[1][0] + temp[2] * invHeadOrient[2][0];
        lookPos[1]    = temp[0] * invHeadOrient[0][1] + temp[1] * invHeadOrient[1][1] + temp[2] * invHeadOrient[2][1];
        lookPos[2]    = temp[0] * invHeadOrient[0][2] + temp[1] * invHeadOrient[1][2] + temp[2] * invHeadOrient[2][2];

        float lookLeftAmount = lookPos[2] * 100 + data[m_targetLookLeft] - data[m_targetLookRight];
        float lookUpAmount   = lookPos[0] * 100 + data[m_targetLookUp] - data[m_targetLookDown];

        const float s = VectorLengthSquared(lookPos);

        if (s == 0.0) {
            lookPos[0] = 1.0;
        } else if (s != 1.0) {
            float l = 1.0 / sqrt(s);
            VectorScale(lookPos, l, lookPos);
        }

        if (m_targetLookLeft >= 0 && m_targetLookRight >= 0 && m_targetLookUp >= 0 && m_targetLookDown >= 0) {
            if (lookLeftAmount > 0.0) {
                if (lookLeftAmount > 100.0) {
                    lookLeftAmount = 100.0;
                }

                data[m_targetLookLeft]  = lookLeftAmount;
                data[m_targetLookRight] = 0;
            } else {
                if (lookLeftAmount < -100.0) {
                    lookLeftAmount = -100.0;
                }

                data[m_targetLookLeft]  = 0;
                data[m_targetLookRight] = -lookLeftAmount;
            }

            if (lookUpAmount > 0.0) {
                if (lookUpAmount > 100.0) {
                    lookUpAmount = 100.0;
                }

                data[m_targetLookUp]   = lookUpAmount;
                data[m_targetLookDown] = 0;
            } else {
                if (lookUpAmount < -133.0) {
                    lookUpAmount = -133.0;
                }

                data[m_targetLookUp]   = 0.0;
                data[m_targetLookDown] = (-lookUpAmount * 0.75);
            }
        }
    }

    // check for blink
    if (m_targetBlink >= 0) {
        int sysMilliseconds;
        int blinkAmount;

        sysMilliseconds = Sys_Milliseconds();

        if (sysMilliseconds > m_timeNextBlink) {
            if (sysMilliseconds <= m_timeNextBlink + 250) {
                blinkAmount = sysMilliseconds - m_timeNextBlink;

                if (blinkAmount > 100) {
                    blinkAmount = 250 - blinkAmount;

                    if (blinkAmount > 100) {
                        blinkAmount = 100;
                    }
                }

                if (data[m_targetBlink] < blinkAmount) {
                    data[m_targetBlink] = blinkAmount;
                }
            } else {
                m_timeNextBlink = rand() / 5 + sysMilliseconds - 1000;
            }
        }
    }

    return numTargets;
}

void skeletor_c::SetEyeTargetPos(const float *pEyeTargetPos)
{
    VectorCopy(pEyeTargetPos, m_eyeTargetPos);
}

int skeletor_c::GetBoneParent(int boneIndex)
{
    int            iBoneNum;
    skelBone_Base *pBoneParent = m_bone[boneIndex]->Parent();

    for (iBoneNum = 0; iBoneNum < m_Tiki->m_boneList.NumChannels(); iBoneNum++) {
        if (m_bone[iBoneNum] == pBoneParent) {
            return iBoneNum;
        }
    }

    return -1;
    //return m_bone[ boneIndex ] - m_bone[ boneIndex ]->Parent();
}

const char *dtiki_s::GetBoneNameFromNum(int num) const
{
    return m_boneList.ChannelName(&skeletor_c::m_boneNames, num);
}

int dtiki_s::GetBoneNumFromName(const char *name)
{
    int iGlobalChannel;

    iGlobalChannel = skeletor_c::m_boneNames.FindNameLookup(name);

    if (iGlobalChannel < 0) {
        return -1;
    }

    return m_boneList.LocalChannel(iGlobalChannel);
}
