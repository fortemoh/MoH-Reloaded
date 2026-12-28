/*
===========================================================================
Copyright (C) 2023 the OpenMoHAA team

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

// DESCRIPTION:
// this file generates cg.predicted_player_state by either
// interpolating between snapshots from the server or locally predicting
// ahead the client's movement. It also handles local physics interaction,
// like fragments bouncing off walls
//
// ADDITIONS:
// - CG_InterpolatePlayerState() footer: Interpolate the lean angles

#include "cg_local.h"
#include "cg_remotepredict.h"
#include "../fgame/bg_speed.h"
#if defined(__aarch64__) || defined(__ARM_NEON)
#include <arm_neon.h>
#elif defined(_M_ARM64)
#include <arm64_neon.h>
#endif

#if defined(_MSC_VER)
#include <intrin.h>
#define CG_ALIGN64 __declspec(align(64))
static __forceinline int CG_CTZ32(uint32_t m)
{
    unsigned long idx = 0;
    _BitScanForward(&idx, m);
    return (int)idx;
}
#else
#define CG_ALIGN64 __attribute__((aligned(64)))
static inline int CG_CTZ32(uint32_t m)
{
    return __builtin_ctz(m);
}
#endif

static pmove_t  cg_pmove;
static int      cg_moveTime; // Added: the serverTime of the command being predicted, 0 outside of one
static qboolean cg_moveMet;  // and whether a trace of it came near a player, who moves on with the next one
static qboolean cg_moveNear; // or within range to reach us across the remaining commands
static int      cg_replayTime; // Added: the command time of the snapshot the prediction starts from
static int      cg_jumpTime;   // the command time of the server's frame that starts our jump, 0 without one

static int        cg_numSolidEntities;
static centity_t *cg_solidEntities[MAX_ENTITIES_IN_SNAPSHOT];
static int        cg_numTriggerEntities;

#define CG_MAX_SOLIDS_PAD (((MAX_ENTITIES_IN_SNAPSHOT) + 3) & ~3)

typedef struct {
    qboolean     valid;
    int          count;
    int          countPad4;
    CG_ALIGN64 float wminX[CG_MAX_SOLIDS_PAD];
    CG_ALIGN64 float wmaxX[CG_MAX_SOLIDS_PAD];
    CG_ALIGN64 float wminY[CG_MAX_SOLIDS_PAD];
    CG_ALIGN64 float wmaxY[CG_MAX_SOLIDS_PAD];
    CG_ALIGN64 float wminZ[CG_MAX_SOLIDS_PAD];
    CG_ALIGN64 float wmaxZ[CG_MAX_SOLIDS_PAD];
    float        bmin[CG_MAX_SOLIDS_PAD][3];
    float        bmax[CG_MAX_SOLIDS_PAD][3];
    float        orig[CG_MAX_SOLIDS_PAD][3];
    int          number[CG_MAX_SOLIDS_PAD];
    byte         isBModel[CG_MAX_SOLIDS_PAD];
    byte         hasLinkAngles[CG_MAX_SOLIDS_PAD];
    clipHandle_t cmodel[CG_MAX_SOLIDS_PAD];
    centity_t   *cent[CG_MAX_SOLIDS_PAD];
} cgSolidSoA_t;

typedef struct {
    int          number;
    clipHandle_t cmodel;
    vec3_t       origin;
    vec3_t       angles;
} cgSolidBModel_t;

static qboolean        cg_solidSoAEnabled;
static cgSolidSoA_t    cg_solidSoA;
static qboolean        cg_solidBModelsValid;
static int             cg_numSolidBModels;
static cgSolidBModel_t cg_solidBModels[MAX_ENTITIES_IN_SNAPSHOT];

void CG_InvalidateSolidSoA(void)
{
    cg_solidSoA.valid    = qfalse;
    cg_solidBModelsValid = qfalse;
}

static void CG_RebuildSolidBModels(void)
{
    int i;
    cg_numSolidBModels = 0;

    for (i = 0; i < cg_numSolidEntities; i++) {
        const centity_t     *cent = cg_solidEntities[i];
        const entityState_t *ent  = &cent->currentState;
        clipHandle_t         cmodel;

        if (ent->solid != SOLID_BMODEL) {
            continue;
        }
        cmodel = cgi.CM_InlineModel(ent->modelindex);
        if (!cmodel) {
            continue;
        }
        {
            cgSolidBModel_t *bm = &cg_solidBModels[cg_numSolidBModels++];
            bm->number          = ent->number;
            bm->cmodel          = cmodel;
            VectorCopy(ent->origin, bm->origin);
            VectorCopy(ent->angles, bm->angles);
        }
    }
    cg_solidBModelsValid = qtrue;
}

static void CG_SetSolidBounds(int i, const vec3_t mins, const vec3_t maxs)
{
    const float *o = cg_solidSoA.orig[i];

    cg_solidSoA.wminX[i] = o[0] + mins[0];
    cg_solidSoA.wmaxX[i] = o[0] + maxs[0];
    cg_solidSoA.wminY[i] = o[1] + mins[1];
    cg_solidSoA.wmaxY[i] = o[1] + maxs[1];
    cg_solidSoA.wminZ[i] = o[2] + mins[2];
    cg_solidSoA.wmaxZ[i] = o[2] + maxs[2];
}

static void CG_RebuildSolidSoA(void)
{
    int i;

    cg_solidSoA.count     = cg_numSolidEntities;
    cg_solidSoA.countPad4 = (cg_numSolidEntities + 3) & ~3;

    for (i = 0; i < cg_numSolidEntities; i++) {
        centity_t           *cent = cg_solidEntities[i];
        const entityState_t *ent  = &cent->currentState;
        vec3_t               bmins, bmaxs;

        cg_solidSoA.cent[i]          = cent;
        cg_solidSoA.number[i]        = ent->number;
        cg_solidSoA.hasLinkAngles[i] = (ent->eFlags & EF_LINKANGLES) ? 1 : 0;
        VectorCopy(cent->netLerpOrigin, cg_solidSoA.orig[i]);

        if (ent->solid == SOLID_BMODEL) {
            clipHandle_t cm = cgi.CM_InlineModel(ent->modelindex);
            cg_solidSoA.isBModel[i] = 1;
            cg_solidSoA.cmodel[i]   = cm;
            VectorClear(cg_solidSoA.bmin[i]);
            VectorClear(cg_solidSoA.bmax[i]);
            if (cm && !cg_solidSoA.hasLinkAngles[i] && cgi.CM_InlineModelBounds(cm, bmins, bmaxs)) {
                CG_SetSolidBounds(i, bmins, bmaxs);
            } else if (cm) {
                // Turned, or its collision can reach past its bounds: every
                // trace goes to CM.
                cg_solidSoA.wminX[i] = cg_solidSoA.wminY[i] = cg_solidSoA.wminZ[i] = -1e30f;
                cg_solidSoA.wmaxX[i] = cg_solidSoA.wmaxY[i] = cg_solidSoA.wmaxZ[i] =  1e30f;
            } else {
                cg_solidSoA.wminX[i] = cg_solidSoA.wminY[i] = cg_solidSoA.wminZ[i] =  1e30f;
                cg_solidSoA.wmaxX[i] = cg_solidSoA.wmaxY[i] = cg_solidSoA.wmaxZ[i] = -1e30f;
            }
        } else {
            cg_solidSoA.isBModel[i] = 0;
            cg_solidSoA.cmodel[i]   = 0;
            IntegerToBoundingBox(ent->solid, bmins, bmaxs);
            VectorCopy(bmins, cg_solidSoA.bmin[i]);
            VectorCopy(bmaxs, cg_solidSoA.bmax[i]);
            if (cg_solidSoA.hasLinkAngles[i]) {
                // Stock never pre-culls EF_LINKANGLES non-bmodels.
                cg_solidSoA.wminX[i] = cg_solidSoA.wminY[i] = cg_solidSoA.wminZ[i] = -1e30f;
                cg_solidSoA.wmaxX[i] = cg_solidSoA.wmaxY[i] = cg_solidSoA.wmaxZ[i] =  1e30f;
            } else {
                CG_SetSolidBounds(i, bmins, bmaxs);
            }
        }
    }

    for (i = cg_solidSoA.count; i < cg_solidSoA.countPad4; i++) {
        cg_solidSoA.wminX[i] = cg_solidSoA.wminY[i] = cg_solidSoA.wminZ[i] = NAN;
        cg_solidSoA.wmaxX[i] = cg_solidSoA.wmaxY[i] = cg_solidSoA.wmaxZ[i] = NAN;
        cg_solidSoA.number[i] = -1;
    }

    cg_solidSoA.valid = qtrue;
}

#if defined(__aarch64__) || defined(_M_ARM64)
static inline uint32_t CG_NeonMoveMaskU32(uint32x4_t m)
{
    static const uint32x4_t bits = {1, 2, 4, 8};
    return vaddvq_u32(vandq_u32(m, bits));
}
#endif

// Incremental closed-command prediction cache (Job 3):
// Caches predicted state across frames while the base snapshot is unchanged,
// and advances incrementally by 1+ closed commands when new cl_movefps commands
// close. Swept trajectory bounds keep distant moving entities from invalidating
// the cache while any overlapping solid entity change triggers a clean replay.
#define CG_PREDICT_MAX_NEAR_SOLIDS 64

typedef struct {
    int    number;
    int    solid;
    int    modelindex;
    int    eFlags;
    vec3_t netLerpOrigin;
    vec3_t lerpAngles;
    vec3_t origin;
    vec3_t angles;
} cgPredictSolid_t;

typedef struct {
    qboolean      valid;

    // Base snapshot & pmove configuration keys
    int           basePhysicsTime;
    playerState_t basePs;
    int           entryTracemask;
    qboolean      noFootsteps;
    qboolean      alwaysAllowLean;
    float         leanMax;
    float         leanAdd;
    float         leanRecoverSpeed;
    float         leanSpeed;
    int           protocol;
    int           pmove_fixed;
    int           pmove_msec;
    int           serverFrameMsec;
    int           entryWaterlevel;

    // Learned prediction state at loop entry
    int           snapSpeed;
    qboolean      before;
    qboolean      entryCrouched;
    qboolean      entryCrouchPending;
    qboolean      entrySprinting;
    qboolean      entryCanJump;
    qboolean      entryJumping;
    int           entryJumpTime;
    qboolean      entryMoveHasDelay;
    int           entryMoveHeldDelay;
    int           entryFallTime;
    int           topSpeedLastTime;
    int           topSpeedAir;
    int           topSpeedWeapon;
    int           topSpeedGround[2][2][2];
    int           topSpeedSprint;

    // Closed-command range covered by cache (before liveCmd)
    int           firstUsedCmdNum;
    int           lastPreBefore50CmdNum;
    int           firstPostCmdTime;
    int           uptoCmdNum;
    int           uptoCmdTime;
    usercmd_t     uptoCmd;
    usercmd_t     uptoLastPmoveCmd;
    qboolean      anyJumpPress;
    qboolean      anySkippedFutureCmd;

    // Saved post-closed-command state (before liveCmd)
    playerState_t uptoPs;
    int           uptoWaterlevel;
    int           uptoTracemask;
    qboolean      uptoCrouched;
    int           uptoUpHeld;
    qboolean      uptoCrouchPending;
    qboolean      uptoSprinting;
    int           uptoJumpTime;
    qboolean      uptoMoved;
    qboolean      uptoRanNewest;

    // Swept trajectory bounds across all closed-command traces & pointcontents
    qboolean      hasTrajBounds;
    qboolean      hasTrajStart;
    vec3_t        trajMin;
    vec3_t        trajMax;
    float         trajStartMin[2];
    float         trajStartMax[2];

    // Solid entities overlapping the swept trajectory bounds
    qboolean         solidsOverflow;
    int              numNearSolids;
    cgPredictSolid_t nearSolids[CG_PREDICT_MAX_NEAR_SOLIDS];
} cgPredictCache_t;

static cgPredictCache_t cg_predictCache;
static qboolean         cg_recordingTraj;

static void CG_PredictRecordPoint(const vec3_t point)
{
    int i;

    if (!cg_predictCache.hasTrajBounds) {
        VectorCopy(point, cg_predictCache.trajMin);
        VectorCopy(point, cg_predictCache.trajMax);
        cg_predictCache.hasTrajBounds = qtrue;
        return;
    }
    for (i = 0; i < 3; i++) {
        if (point[i] < cg_predictCache.trajMin[i]) {
            cg_predictCache.trajMin[i] = point[i];
        }
        if (point[i] > cg_predictCache.trajMax[i]) {
            cg_predictCache.trajMax[i] = point[i];
        }
    }
}

// How far a trace's capsule reaches past its box on both sides in Y. Its radius comes from the
// box's X and Z sizes alone (CM_TransformedBoxTrace), so the feet's is wider (PM_FeetOnGround)
static float CG_CapsuleOverhang(const vec3_t mins, const vec3_t maxs, qboolean cylinder)
{
    const float radius = Q_min(maxs[0] - mins[0], maxs[2] - mins[2]) * 0.5f;

    return cylinder ? Q_max(0.0f, radius - (maxs[1] - mins[1]) * 0.5f) : 0.0f;
}

static void CG_PredictRecordTrace(
    const vec3_t start, const vec3_t mins, const vec3_t maxs, const vec3_t end, qboolean cylinder
)
{
    const float overhang = CG_CapsuleOverhang(mins, maxs, cylinder);
    int         i;

    if (!cg_predictCache.hasTrajStart) {
        cg_predictCache.trajStartMin[0] = cg_predictCache.trajStartMax[0] = start[0];
        cg_predictCache.trajStartMin[1] = cg_predictCache.trajStartMax[1] = start[1];
        cg_predictCache.hasTrajStart    = qtrue;
    } else {
        if (start[0] < cg_predictCache.trajStartMin[0]) {
            cg_predictCache.trajStartMin[0] = start[0];
        }
        if (start[0] > cg_predictCache.trajStartMax[0]) {
            cg_predictCache.trajStartMax[0] = start[0];
        }
        if (start[1] < cg_predictCache.trajStartMin[1]) {
            cg_predictCache.trajStartMin[1] = start[1];
        }
        if (start[1] > cg_predictCache.trajStartMax[1]) {
            cg_predictCache.trajStartMax[1] = start[1];
        }
    }

    for (i = 0; i < 3; i++) {
        const float pad = i == 1 ? overhang : 0.0f;
        const float lo  = Q_min(start[i], end[i]) + mins[i] - pad;
        const float hi  = Q_max(start[i], end[i]) + maxs[i] + pad;

        if (!cg_predictCache.hasTrajBounds) {
            cg_predictCache.trajMin[i] = lo;
            cg_predictCache.trajMax[i] = hi;
        } else {
            if (lo < cg_predictCache.trajMin[i]) {
                cg_predictCache.trajMin[i] = lo;
            }
            if (hi > cg_predictCache.trajMax[i]) {
                cg_predictCache.trajMax[i] = hi;
            }
        }
    }
    cg_predictCache.hasTrajBounds = qtrue;
}

static qboolean CG_PredictBoxesOverlap3D(
    const vec3_t aMin, const vec3_t aMax, const vec3_t bMin, const vec3_t bMax, float pad
)
{
    return aMin[0] <= bMax[0] + pad && aMax[0] >= bMin[0] - pad && aMin[1] <= bMax[1] + pad
        && aMax[1] >= bMin[1] - pad && aMin[2] <= bMax[2] + pad && aMax[2] >= bMin[2] - pad;
}

static qboolean CG_PredictSolidAffectsTraj(
    const centity_t *cent, const cgPredictCache_t *cache, int checkTime0, int checkTime1, qboolean *rpOverlap
)
{
    const entityState_t *ent = &cent->currentState;
    vec3_t               bmins, bmaxs, rmins, rmaxs, ang;

    if (!cache->hasTrajBounds) {
        return qfalse;
    }

    if (ent->solid == SOLID_BMODEL) {
        clipHandle_t cmodel = cgi.CM_InlineModel(ent->modelindex);
        if (!cmodel) {
            return qfalse;
        }
        if (!cgi.R_GetInlineModelBounds) {
            return qtrue;
        }
        cgi.R_GetInlineModelBounds(cmodel, bmins, bmaxs);

        // Trace transform bounds (netLerpOrigin + lerpAngles when EF_LINKANGLES)
        VectorCopy(bmins, rmins);
        VectorCopy(bmaxs, rmaxs);
        if ((ent->eFlags & EF_LINKANGLES) && (cent->lerpAngles[0] || cent->lerpAngles[1] || cent->lerpAngles[2])) {
            VectorCopy(cent->lerpAngles, ang);
            CalculateRotatedBounds(ang, rmins, rmaxs);
        }
        VectorAdd(rmins, cent->netLerpOrigin, rmins);
        VectorAdd(rmaxs, cent->netLerpOrigin, rmaxs);
        if (CG_PredictBoxesOverlap3D(rmins, rmaxs, cache->trajMin, cache->trajMax, (ent->eFlags & EF_LINKANGLES) ? 32.0f : 2.0f)) {
            return qtrue;
        }

        // PointContents transform bounds (ent->origin + ent->angles)
        VectorCopy(bmins, rmins);
        VectorCopy(bmaxs, rmaxs);
        if (ent->angles[0] || ent->angles[1] || ent->angles[2]) {
            VectorCopy(ent->angles, ang);
            CalculateRotatedBounds(ang, rmins, rmaxs);
        }
        VectorAdd(rmins, ent->origin, rmins);
        VectorAdd(rmaxs, ent->origin, rmaxs);
        return CG_PredictBoxesOverlap3D(rmins, rmaxs, cache->trajMin, cache->trajMax, 2.0f);
    }

    if (!(cache->entryTracemask & CONTENTS_BBOX)) {
        return qfalse;
    }

    IntegerToBoundingBox(ent->solid, bmins, bmaxs);
    if (ent->eFlags & EF_LINKANGLES) {
        VectorCopy(bmins, rmins);
        VectorCopy(bmaxs, rmaxs);
        if (cent->lerpAngles[0] || cent->lerpAngles[1] || cent->lerpAngles[2]) {
            VectorCopy(cent->lerpAngles, ang);
            CalculateRotatedBounds(ang, rmins, rmaxs);
        }
        VectorAdd(rmins, cent->netLerpOrigin, rmins);
        VectorAdd(rmaxs, cent->netLerpOrigin, rmaxs);
        return CG_PredictBoxesOverlap3D(rmins, rmaxs, cache->trajMin, cache->trajMax, 2.0f);
    }

    {
        const float   *o        = cent->netLerpOrigin;
        const qboolean stockHit = (o[0] + bmaxs[0] >= cache->trajMin[0] - 2.0f
                                && o[0] + bmins[0] <= cache->trajMax[0] + 2.0f
                                && o[1] + bmaxs[1] >= cache->trajMin[1] - 2.0f
                                && o[1] + bmins[1] <= cache->trajMax[1] + 2.0f);

        // Players within 256u XY of any trace start may be relocated by CG_RP_ServerOrigin
        // linearly between checkTime0 and checkTime1.
        if (cache->hasTrajStart && ent->eType == ET_PLAYER
            && o[0] > cache->trajStartMin[0] - 256.0f && o[0] < cache->trajStartMax[0] + 256.0f
            && o[1] > cache->trajStartMin[1] - 256.0f && o[1] < cache->trajStartMax[1] + 256.0f) {
            vec3_t rp0, rp1;
            if (CG_RP_ServerOrigin(cent, checkTime0, rp0)) {
                CG_RP_ServerOrigin(cent, checkTime1, rp1);
                {
                    const float    rminX = Q_min(rp0[0], rp1[0]);
                    const float    rmaxX = Q_max(rp0[0], rp1[0]);
                    const float    rminY = Q_min(rp0[1], rp1[1]);
                    const float    rmaxY = Q_max(rp0[1], rp1[1]);
                    const qboolean rpHit = (rmaxX + bmaxs[0] >= cache->trajMin[0] - 2.0f
                                         && rminX + bmins[0] <= cache->trajMax[0] + 2.0f
                                         && rmaxY + bmaxs[1] >= cache->trajMin[1] - 2.0f
                                         && rminY + bmins[1] <= cache->trajMax[1] + 2.0f);
                    if (stockHit || rpHit) {
                        *rpOverlap = qtrue;
                        return qtrue;
                    }
                    return qfalse;
                }
            }
        }
        return stockHit;
    }
}

static void CG_PredictCaptureNearSolids(cgPredictCache_t *cache, int skipNumber)
{
    const int checkTime0 = cache->firstPostCmdTime ? cache->firstPostCmdTime : cache->uptoCmdTime;
    const int checkTime1 = cache->uptoCmdTime;
    int       i;

    cache->numNearSolids  = 0;
    cache->solidsOverflow = qfalse;
    if (!cache->hasTrajBounds) {
        return;
    }

    for (i = 0; i < cg_numSolidEntities; i++) {
        const centity_t     *cent = cg_solidEntities[i];
        const entityState_t *ent  = &cent->currentState;
        qboolean             rpOverlap = qfalse;

        if (ent->number == skipNumber) {
            continue;
        }
        if (!CG_PredictSolidAffectsTraj(cent, cache, checkTime0, checkTime1, &rpOverlap)) {
            continue;
        }
        if (rpOverlap || cache->numNearSolids >= CG_PREDICT_MAX_NEAR_SOLIDS) {
            cache->solidsOverflow = qtrue;
            return;
        }
        {
            cgPredictSolid_t *dst = &cache->nearSolids[cache->numNearSolids++];
            dst->number     = ent->number;
            dst->solid      = ent->solid;
            dst->modelindex = ent->modelindex;
            dst->eFlags     = ent->eFlags;
            VectorCopy(cent->netLerpOrigin, dst->netLerpOrigin);
            VectorCopy(cent->lerpAngles, dst->lerpAngles);
            VectorCopy(ent->origin, dst->origin);
            VectorCopy(ent->angles, dst->angles);
        }
    }
}

static qboolean CG_PredictSolidsMatch(const cgPredictCache_t *cache, int skipNumber)
{
    const int checkTime0 = cache->firstPostCmdTime ? cache->firstPostCmdTime : cache->uptoCmdTime;
    const int checkTime1 = cache->uptoCmdTime;
    int       i, matched = 0;

    if (cache->solidsOverflow) {
        return qfalse;
    }
    if (!cache->hasTrajBounds) {
        return cache->numNearSolids == 0;
    }

    for (i = 0; i < cg_numSolidEntities; i++) {
        const centity_t        *cent = cg_solidEntities[i];
        const entityState_t    *ent  = &cent->currentState;
        const cgPredictSolid_t *ref;
        qboolean                rpOverlap = qfalse;

        if (ent->number == skipNumber) {
            continue;
        }
        if (!CG_PredictSolidAffectsTraj(cent, cache, checkTime0, checkTime1, &rpOverlap)) {
            continue;
        }
        if (rpOverlap || matched >= cache->numNearSolids) {
            return qfalse;
        }
        ref = &cache->nearSolids[matched++];
        if (ref->number != ent->number || ref->solid != ent->solid || ref->modelindex != ent->modelindex
            || ref->eFlags != ent->eFlags || !VectorCompare(ref->netLerpOrigin, cent->netLerpOrigin)
            || ((ent->eFlags & EF_LINKANGLES) && !VectorCompare(ref->lerpAngles, cent->lerpAngles))
            || (ent->solid == SOLID_BMODEL
                && (!VectorCompare(ref->origin, ent->origin) || !VectorCompare(ref->angles, ent->angles)))) {
            return qfalse;
        }
    }
    return matched == cache->numNearSolids;
}

// static	centity_t	*cg_triggerEntities[MAX_ENTITIES_IN_SNAPSHOT];

/*
====================
CG_BuildSolidList

When a new cg.snap has been set, this function builds a sublist
of the entities that are actually solid, to make for more
efficient collision detection
====================
*/
void CG_BuildSolidList(void)
{
    int            i;
    centity_t     *cent;
    snapshot_t    *snap;
    entityState_t *ent;

    cg_numSolidEntities   = 0;
    cg_numTriggerEntities = 0;
    cg_numSolidBModels    = 0;
    cg_solidBModelsValid  = qfalse;
    cg_solidSoAEnabled    = qtrue;
    cg_solidSoA.valid     = qfalse;

    if (cg.nextSnap && !cg.nextFrameTeleport && !cg.thisFrameTeleport) {
        snap = cg.nextSnap;
    } else {
        snap = cg.snap;
    }

    for (i = 0; i < snap->numEntities; i++) {
        cent = &cg_entities[snap->entities[i].number];
        ent  = &cent->currentState;

        if (ent->eType == ET_ITEM || ent->eType == ET_PUSH_TRIGGER || ent->eType == ET_TELEPORT_TRIGGER) {
            /*
                           cg_triggerEntities[cg_numTriggerEntities] = cent;
                           cg_numTriggerEntities++;
            */
            continue;
        }

        if (cent->nextState.solid) {
            cg_solidEntities[cg_numSolidEntities] = cent;
            cg_numSolidEntities++;
            continue;
        }
    }
}

int CG_GetBrushEntitiesInBounds(int iMaxEnts, centity_t** pEntList, const vec3_t vMins, const vec3_t vMaxs)
{
    int i;
    int iEntCount;
    clipHandle_t cmodel;
    vec3_t vEntMins, vEntMaxs;
    centity_t* cent;

    iEntCount = 0;
    for (i = 0; i < cg_numSolidEntities; i++) {
        cent = cg_solidEntities[i];
        if (cent->currentState.solid != SOLID_BMODEL) {
            continue;
        }

        cmodel = cgi.CM_InlineModel(cent->currentState.modelindex);
        cgi.R_GetInlineModelBounds(cmodel, vEntMins, vEntMaxs);
        if (cent->lerpAngles[0] || cent->lerpAngles[1] || cent->lerpAngles[2]) {
            CalculateRotatedBounds(cent->lerpAngles, vEntMins, vEntMaxs);
        }

        VectorAdd(vEntMins, cent->lerpOrigin, vEntMins);
        VectorAdd(vEntMaxs, cent->lerpOrigin, vEntMaxs);

        if (vEntMins[0] <= vMaxs[0] && vEntMaxs[0] >= vMins[0]
            && vEntMins[1] <= vMaxs[1] && vEntMaxs[1] >= vMins[1]
            && vEntMins[2] <= vMaxs[2] && vEntMaxs[2] >= vMins[2]) {
            pEntList[iEntCount++] = cent;
            if (iEntCount >= iMaxEnts) {
                return iEntCount;
            }
        }
    }

    return iEntCount;
}

/*
====================
CG_MoveMeets

Added: where our own movement meets another player: where the server has them
when it runs the command (CG_RP_ServerOrigin), qfalse when that isn't known.
Their prediction doesn't know of us, so one who leans on us is predicted a
little inside. The server never has two players in one place, and a move that
starts inside another one is stuck: they are put beside us, the short way out
====================
*/
static qboolean CG_MoveMeets(
    const centity_t *cent,
    const vec3_t     start,
    const vec3_t     mins,
    const vec3_t     maxs,
    const vec3_t     bmins,
    const vec3_t     bmaxs,
    vec3_t           origin
)
{
    const float gap = 0.125f; // what a move that hits something leaves (SURFACE_CLIP_EPSILON)
    float       out[2];
    int         i;

    if (!cg_moveTime || !CG_RP_ServerOrigin(cent, cg_moveTime, origin)) {
        return qfalse;
    }
    if (start[2] + mins[2] >= origin[2] + bmaxs[2] || start[2] + maxs[2] <= origin[2] + bmins[2]) {
        return qtrue; // one stands on the other
    }
    for (i = 0; i < 2; i++) {
        const float over  = origin[i] + bmaxs[i] + gap - (start[i] + mins[i]); // to be off our low side
        const float under = start[i] + maxs[i] + gap - (origin[i] + bmins[i]); // our high side

        if (over <= 0 || under <= 0) {
            return qtrue;
        }
        out[i] = over < under ? -over : under;
    }
    i = fabs(out[0]) < fabs(out[1]) ? 0 : 1;
    origin[i] += out[i];
    return qtrue;
}

/*
====================
CG_ClipMoveToEntities

====================
*/
void CG_ClipMoveToEntities(
    const vec3_t start,
    const vec3_t mins,
    const vec3_t maxs,
    const vec3_t end,
    int          skipNumber,
    int          mask,
    trace_t     *tr,
    qboolean     cylinder
)
{
    int            i;
    trace_t        trace;
    entityState_t *ent;
    clipHandle_t   cmodel;
    vec3_t         bmins, bmaxs;
    vec3_t         origin, angles;
    centity_t     *cent;
    qboolean       met;

    // A sweep can reject distant unrotated boxes before building a temporary
    // model. Leave room for clip epsilon and coordinate rounding. Only a
    // centered one, our body's, meets a player where the server will have them.
    const qboolean centered = mins && maxs && mins[0] == -maxs[0] && mins[1] == -maxs[1]
                              && (!cylinder || maxs[0] <= maxs[1]);
    const float overhang = mins && maxs ? CG_CapsuleOverhang(mins, maxs, cylinder) : 0.0f;
    const float x0 = Q_min(start[0], end[0]), x1 = Q_max(start[0], end[0]);
    const float y0 = Q_min(start[1], end[1]) - overhang, y1 = Q_max(start[1], end[1]) + overhang;

    if (cg_solidSoAEnabled && mins && maxs) {
        const float margin = 2.0f;
        const float xyPad  = centered && cg_moveTime ? 258.0f : margin;
        const float z0     = Q_min(start[2], end[2]);
        const float z1     = Q_max(start[2], end[2]);
        float       tx0, tx1, ty0, ty1, tz0, tz1;

        if (!cg_solidSoA.valid) {
            CG_RebuildSolidSoA();
        }

        tx0 = x0 + mins[0] - xyPad;
        tx1 = x1 + maxs[0] + xyPad;
        ty0 = y0 + mins[1] - xyPad;
        ty1 = y1 + maxs[1] + xyPad;
        tz0 = z0 + mins[2] - margin;
        tz1 = z1 + maxs[2] + margin;
#if defined(__aarch64__) || defined(_M_ARM64)
        const float32x4_t vtx0 = vdupq_n_f32(tx0), vtx1 = vdupq_n_f32(tx1);
        const float32x4_t vty0 = vdupq_n_f32(ty0), vty1 = vdupq_n_f32(ty1);
        const float32x4_t vtz0 = vdupq_n_f32(tz0), vtz1 = vdupq_n_f32(tz1);
#endif

#if defined(__aarch64__) || defined(_M_ARM64)
        for (i = 0; i < cg_solidSoA.countPad4; i += 4) {
            uint32x4_t ok = vandq_u32(
                vandq_u32(
                    vcleq_f32(vld1q_f32(cg_solidSoA.wminX + i), vtx1),
                    vcgeq_f32(vld1q_f32(cg_solidSoA.wmaxX + i), vtx0)
                ),
                vandq_u32(
                    vcleq_f32(vld1q_f32(cg_solidSoA.wminY + i), vty1),
                    vcgeq_f32(vld1q_f32(cg_solidSoA.wmaxY + i), vty0)
                )
            );
            if (!cg_moveTime) {
                ok = vandq_u32(
                    ok,
                    vandq_u32(
                        vcleq_f32(vld1q_f32(cg_solidSoA.wminZ + i), vtz1),
                        vcgeq_f32(vld1q_f32(cg_solidSoA.wmaxZ + i), vtz0)
                    )
                );
            }
            uint32_t m = CG_NeonMoveMaskU32(ok);
            while (m) {
                const int lane = CG_CTZ32(m);
                const int idx  = i + lane;
                m &= m - 1;
                if (idx >= cg_solidSoA.count) {
                    continue;
                }
#else
        for (i = 0; i < cg_solidSoA.count; i++) {
            const int idx = i;
            if (cg_solidSoA.wminX[idx] > tx1 || cg_solidSoA.wmaxX[idx] < tx0
                || cg_solidSoA.wminY[idx] > ty1 || cg_solidSoA.wmaxY[idx] < ty0) {
                continue;
            }
            if (!cg_moveTime && (cg_solidSoA.wminZ[idx] > tz1 || cg_solidSoA.wmaxZ[idx] < tz0)) {
                continue;
            }
            {
#endif
                if (cg_solidSoA.number[idx] == skipNumber) {
                    continue;
                }

                cent = cg_solidSoA.cent[idx];
                met  = qfalse;
                if (cg_solidSoA.isBModel[idx]) {
                    cmodel = cg_solidSoA.cmodel[idx];
                    if (!cmodel) {
                        continue;
                    }
                } else {
                    const float *sbmins, *sbmaxs;
                    if (!(mask & CONTENTS_BBOX)) {
                        continue;
                    }
                    sbmins = cg_solidSoA.bmin[idx];
                    sbmaxs = cg_solidSoA.bmax[idx];
                    if (!cg_solidSoA.hasLinkAngles[idx]) {
                        const float *o = cg_solidSoA.orig[idx];
                        float        gap;
                        if (centered && cg_moveTime && fabs(start[0] - o[0]) < 256.0f && fabs(start[1] - o[1]) < 256.0f
                            && CG_MoveMeets(cent, start, mins, maxs, sbmins, sbmaxs, origin)) {
                            met         = qtrue;
                            cg_moveNear = qtrue;
                            o           = origin;
                        }
                        gap = Q_max(
                            Q_max((x0 - o[0]) + mins[0] - sbmaxs[0], sbmins[0] - ((x1 - o[0]) + maxs[0])),
                            Q_max((y0 - o[1]) + mins[1] - sbmaxs[1], sbmins[1] - ((y1 - o[1]) + maxs[1]))
                        );
                        if (met && gap <= 8.0f) {
                            cg_moveMet = qtrue;
                        }
                        if (gap > (met && x0 == x1 && y0 == y1 ? 0.05f : 2.0f)) {
                            continue;
                        }
                        if (z0 + mins[2] > o[2] + sbmaxs[2] + margin || z1 + maxs[2] < o[2] + sbmins[2] - margin) {
                            continue;
                        }
                    }
                    cmodel = cgi.CM_TempBoxModel(sbmins, sbmaxs, CONTENTS_BBOX);
                }

                if (!met) {
                    VectorCopy(cg_solidSoA.orig[idx], origin);
                }
                if (cg_solidSoA.hasLinkAngles[idx]) {
                    VectorCopy(cent->lerpAngles, angles);
                } else {
                    VectorClear(angles);
                }

                cgi.CM_TransformedBoxTrace(&trace, start, end, mins, maxs, cmodel, mask, origin, angles, cylinder);

                if (trace.allsolid || trace.fraction < tr->fraction) {
                    trace.entityNum = cg_solidSoA.number[idx];
                    *tr             = trace;
                } else if (trace.startsolid) {
                    tr->startsolid = qtrue;
                }
            }
        }
        return;
    }

    for (i = 0; i < cg_numSolidEntities; i++) {
        cent = cg_solidEntities[i];
        ent  = &cent->currentState;

        if (ent->number == skipNumber) {
            continue;
        }

        met = qfalse;
        if (ent->solid == SOLID_BMODEL) {
            // special value for bmodel
            cmodel = cgi.CM_InlineModel(ent->modelindex);
            if (!cmodel) {
                continue;
            }
        } else {
            if (!(mask & CONTENTS_BBOX)) {
                continue;
            }
            IntegerToBoundingBox(ent->solid, bmins, bmaxs);
            if (mins && maxs && !(ent->eFlags & EF_LINKANGLES)) {
                const float *o = cent->netLerpOrigin;
                float gap;
                // Added: our own movement meets a player where the server will have them. No
                // one gets further than this from the stock position in the time predicted
                if (centered && cg_moveTime && fabs(start[0] - o[0]) < 256.0f && fabs(start[1] - o[1]) < 256.0f
                    && CG_MoveMeets(cent, start, mins, maxs, bmins, bmaxs, origin)) {
                    met         = qtrue;
                    cg_moveNear = qtrue;
                    o           = origin;
                }
                gap = Q_max(
                    Q_max((x0 - o[0]) + mins[0] - bmaxs[0], bmins[0] - ((x1 - o[0]) + maxs[0])),
                    Q_max((y0 - o[1]) + mins[1] - bmaxs[1], bmins[1] - ((y1 - o[1]) + maxs[1]))
                );
                if (met && gap <= 8.0f) {
                    cg_moveMet = qtrue; // one command can take them that far
                }
                // Straight up or down, a player beside us (CG_MoveMeets) isn't met
                if (gap > (met && x0 == x1 && y0 == y1 ? 0.05f : 2.0f)) {
                    continue;
                }
            }
            cmodel = cgi.CM_TempBoxModel(bmins, bmaxs, CONTENTS_BBOX);
        }

        // Changed: where the server has it, not where remote prediction draws it
        if (!met) {
            VectorCopy(cent->netLerpOrigin, origin);
        }
        if (ent->eFlags & EF_LINKANGLES) {
            VectorCopy(cent->lerpAngles, angles);
        } else {
            VectorClear(angles);
        }

        cgi.CM_TransformedBoxTrace(&trace, start, end, mins, maxs, cmodel, mask, origin, angles, cylinder);

        if (trace.allsolid || trace.fraction < tr->fraction) {
            trace.entityNum = ent->number;
            *tr             = trace;
        } else if (trace.startsolid) {
            tr->startsolid = qtrue;
        }
    }
}

void CG_ShowTrace(trace_t *trace, int passent, const char *reason)
{
    char text[1024];

    assert(reason);
    assert(trace);

    Com_sprintf(
        text,
        sizeof(text),
        "%0.2f : Pass (%d) Frac %f Hit (%d): '%s'\n",
        (float)cg.time / 1000.0f,
        passent,
        trace->fraction,
        trace->entityNum,
        reason ? reason : ""
    );

    if (cg_traceinfo->integer == 3) {
        cgi.DebugPrintf(text);
    } else {
        cgi.DPrintf(text);
    }
}

/*
================
CG_Trace
================
*/
void CG_Trace(
    trace_t     *result,
    const vec3_t start,
    const vec3_t mins,
    const vec3_t maxs,
    const vec3_t end,
    int          skipNumber,
    int          mask,
    qboolean     cylinder,
    qboolean     cliptoentities,
    const char  *description
)
{
    trace_t t;

    cgi.CM_BoxTrace(&t, start, end, mins, maxs, 0, mask, cylinder);
    t.entityNum = t.fraction != 1.0 ? ENTITYNUM_WORLD : ENTITYNUM_NONE;

    // If starting in a solid make sure the world is set as the entitynum

    if (t.startsolid) {
        t.entityNum = ENTITYNUM_WORLD;
    }

    if (cliptoentities) {
        // check all other solid models
        CG_ClipMoveToEntities(start, mins, maxs, end, skipNumber, mask, &t, cylinder);
    }

    *result = t;

    if (cg_traceinfo->integer) {
        CG_ShowTrace(result, skipNumber, description);
    }
}

// Adjacent movement steps often end and start with the same ground and
// water queries. Solids and their transforms stay fixed during one prediction,
// but for the players near us (CG_MoveMeets): of a trace that came near one the
// world's part is kept, and the solids are met again.
// Forget both results before the next prediction, even on the same snapshot.
static struct {
    qboolean traceValid, pointValid;
    qboolean met, near; // world is the world's part alone: a player near moves on across commands
    int      moveTime;
    vec3_t   start, end, mins, maxs;
    int      skip, mask;
    qboolean cylinder, deep;
    trace_t  world, trace;
    vec3_t   point;
    int      pass, contents;
} cg_lastMove;

/*
================
CG_PlayerTrace
================
*/
static void CG_PlayerTrace(
    trace_t     *result,
    const vec3_t start,
    const vec3_t mins,
    const vec3_t maxs,
    const vec3_t end,
    int          skipNumber,
    int          mask,
    qboolean     cylinder,
    qboolean     tracedeep
)
{
    if (cg_traceinfo->integer || !mins || !maxs) {
        cg_lastMove.traceValid = qfalse;
        CG_Trace(result, start, mins, maxs, end, skipNumber, mask, cylinder, qtrue, "PlayerTrace");
        return;
    }
    if (cg_lastMove.traceValid && cg_lastMove.skip == skipNumber && cg_lastMove.mask == mask
        && cg_lastMove.cylinder == cylinder && cg_lastMove.deep == tracedeep
        && !memcmp(cg_lastMove.start, start, sizeof(vec3_t)) && !memcmp(cg_lastMove.end, end, sizeof(vec3_t))
        && !memcmp(cg_lastMove.mins, mins, sizeof(vec3_t)) && !memcmp(cg_lastMove.maxs, maxs, sizeof(vec3_t))) {
        if (cg_lastMove.met || (cg_lastMove.near && cg_lastMove.moveTime != cg_moveTime)) {
            *result     = cg_lastMove.world;
            cg_moveMet  = qfalse;
            cg_moveNear = qfalse;
            CG_ClipMoveToEntities(
                cg_lastMove.start, cg_lastMove.mins, cg_lastMove.maxs, cg_lastMove.end, skipNumber, mask, result, cylinder
            );
            cg_lastMove.trace    = *result;
            cg_lastMove.met      = cg_moveMet;
            cg_lastMove.near     = cg_moveNear;
            cg_lastMove.moveTime = cg_moveTime;
            return;
        }
        *result = cg_lastMove.trace;
        return;
    }

    // A caller can pass a vector inside the destination trace as input.
    VectorCopy(start, cg_lastMove.start);
    VectorCopy(end, cg_lastMove.end);
    VectorCopy(mins, cg_lastMove.mins);
    VectorCopy(maxs, cg_lastMove.maxs);
    cg_lastMove.skip     = skipNumber;
    cg_lastMove.mask     = mask;
    cg_lastMove.cylinder = cylinder;
    cg_lastMove.deep     = tracedeep;
    CG_Trace(&cg_lastMove.world, start, mins, maxs, end, skipNumber, mask, cylinder, qfalse, "PlayerTrace");
    *result     = cg_lastMove.world;
    cg_moveMet  = qfalse;
    cg_moveNear = qfalse;
    CG_ClipMoveToEntities(
        cg_lastMove.start, cg_lastMove.mins, cg_lastMove.maxs, cg_lastMove.end, skipNumber, mask, result, cylinder
    );
    cg_lastMove.trace      = *result;
    cg_lastMove.met        = cg_moveMet;
    cg_lastMove.near       = cg_moveNear;
    cg_lastMove.moveTime   = cg_moveTime;
    cg_lastMove.traceValid = qtrue;
}

/*
================
CG_PointContents
================
*/
int CG_PointContents(const vec3_t point, int passEntityNum)
{
    int            i;
    entityState_t *ent;
    centity_t     *cent;
    clipHandle_t   cmodel;
    int            contents;

    contents = cgi.CM_PointContents(point, 0);

    if (cg_solidSoAEnabled) {
        if (!cg_solidBModelsValid) {
            CG_RebuildSolidBModels();
        }
        for (i = 0; i < cg_numSolidBModels; i++) {
            const cgSolidBModel_t *bm = &cg_solidBModels[i];
            if (bm->number == passEntityNum) {
                continue;
            }
            contents |= cgi.CM_TransformedPointContents(point, bm->cmodel, bm->origin, bm->angles);
        }
        return contents;
    }

    for (i = 0; i < cg_numSolidEntities; i++) {
        cent = cg_solidEntities[i];

        ent = &cent->currentState;

        if (ent->number == passEntityNum) {
            continue;
        }

        if (ent->solid != SOLID_BMODEL) { // special value for bmodel
            continue;
        }

        cmodel = cgi.CM_InlineModel(ent->modelindex);
        if (!cmodel) {
            continue;
        }

        contents |= cgi.CM_TransformedPointContents(point, cmodel, ent->origin, ent->angles);
    }

    return contents;
}

static int CG_MovePointContents(const vec3_t point, int passEntityNum)
{
    if (cg_lastMove.pointValid && cg_lastMove.pass == passEntityNum
        && !memcmp(cg_lastMove.point, point, sizeof(vec3_t))) {
        return cg_lastMove.contents;
    }

    VectorCopy(point, cg_lastMove.point);
    cg_lastMove.pass       = passEntityNum;
    cg_lastMove.contents   = CG_PointContents(point, passEntityNum);
    cg_lastMove.pointValid = qtrue;
    return cg_lastMove.contents;
}

static void CG_RecordPlayerTrace(
    trace_t     *result,
    const vec3_t start,
    const vec3_t mins,
    const vec3_t maxs,
    const vec3_t end,
    int          skipNumber,
    int          mask,
    qboolean     cylinder,
    qboolean     tracedeep
)
{
    CG_PredictRecordTrace(start, mins, maxs, end, cylinder);
    CG_PlayerTrace(result, start, mins, maxs, end, skipNumber, mask, cylinder, tracedeep);
}

static int CG_RecordPointContents(const vec3_t point, int passEntityNum)
{
    CG_PredictRecordPoint(point);
    return CG_MovePointContents(point, passEntityNum);
}

/*
========================
CG_InterpolatePlayerStateCamera

Generates cg.predicted_player_state by interpolating between
cg.snap->player_state and cg.nextFrame->player_state
========================
*/
static void CG_InterpolatePlayerStateCamera(void)
{
    float       f;
    int         i;
    snapshot_t *prev, *next;

    prev = cg.snap;
    next = cg.nextSnap;

    //
    // copy in the current ones if nothing else
    //
    VectorCopy(cg.predicted_player_state.camera_angles, cg.camera_angles);
    VectorCopy(cg.predicted_player_state.camera_origin, cg.camera_origin);

    //
    // Added in OPM
    //  Use the specified fov specified by the server
    //  when zooming
    //
    if (cg.predicted_player_state.stats[STAT_INZOOM] || (cg.snap->ps.pm_flags & PMF_CAMERA_VIEW)) {
        cg.camera_fov = cg.predicted_player_state.fov;
    } else {
        cg.camera_fov = cg_fov->value;
    }
    
    // if the next frame is a teleport, we can't lerp to it
    if (cg.nextFrameCameraCut) {
        return;
    }

    if (!next || next->serverTime <= prev->serverTime) {
        return;
    }

    f = (float)(cg.time - prev->serverTime) / (next->serverTime - prev->serverTime);

    if (cg.predicted_player_state.stats[STAT_INZOOM] || (cg.snap->ps.pm_flags & PMF_CAMERA_VIEW)) {
        // interpolate fov
        cg.camera_fov = prev->ps.fov + f * (next->ps.fov - prev->ps.fov);
    } else {
        cg.camera_fov = cg_fov->value;
    }

    if (!(cg.snap->ps.pm_flags & PMF_CAMERA_VIEW)) {
        return;
    }

    // Added in 2.0
    if (cg.predicted_player_state.camera_flags & CF_CAMERA_ANGLES_TURRETMODE) {
        VectorCopy(cg.nextSnap->ps.camera_origin, cg.camera_origin);
        VectorCopy(cg.nextSnap->ps.camera_angles, cg.camera_angles);
        return;
    }

    for (i = 0; i < 3; i++) {
        cg.camera_origin[i] = prev->ps.camera_origin[i] + f * (next->ps.camera_origin[i] - prev->ps.camera_origin[i]);
        cg.camera_angles[i] = LerpAngle(prev->ps.camera_angles[i], next->ps.camera_angles[i], f);
    }
}

/*
========================
CG_InterpolatePlayerState

Generates cg.predicted_player_state by interpolating between
cg.snap->player_state and cg.nextFrame->player_state
========================
*/
static void CG_InterpolatePlayerState(qboolean grabAngles)
{
    float          f;
    int            i;
    playerState_t *out;
    snapshot_t    *prev, *next;

    out  = &cg.predicted_player_state;
    prev = cg.snap;
    next = cg.nextSnap;

    VectorClear(cg.predictedError);
    cg.lastPredicted.commandTime = 0;

    *out = cg.snap->ps;

    // interpolate the camera if necessary
    CG_InterpolatePlayerStateCamera();

    // if we are still allowing local input, short circuit the view angles
    if (grabAngles) {
        usercmd_t cmd;
        int       cmdNum;
        float     phase;

        cmdNum = cgi.GetCurrentCmdNumber();
        // the client's decoupled mode (cl_movefps, Metal port): the open usercmd, its angles of now
        if (!cgi.GetLiveUserCmd(&cmd, &phase)) {
            cgi.GetUserCmd(cmdNum, &cmd);
        }

        PM_UpdateViewAngles(out, &cmd);
    }

    // if the next frame is a teleport, we can't lerp to it
    if (cg.nextFrameTeleport) {
        return;
    }

    if (!next || next->serverTime <= prev->serverTime) {
        return;
    }

    f = cg.frameInterpolation;

    for (i = 0; i < 3; i++) {
        out->origin[i] = prev->ps.origin[i] + f * (next->ps.origin[i] - prev->ps.origin[i]);
        if (!grabAngles) {
            out->viewangles[i] = LerpAngle(prev->ps.viewangles[i], next->ps.viewangles[i], f);
        }
        out->velocity[i] = prev->ps.velocity[i] + f * (next->ps.velocity[i] - prev->ps.velocity[i]);
    }

    // interpolate the lean angle
    out->fLeanAngle = LerpAngle(prev->ps.fLeanAngle, next->ps.fLeanAngle, f);
}

/*
=================
CG_SpeedSlot

Where the top speed for this way of moving is remembered, NULL if it isn't
=================
*/
static int *CG_SpeedSlot(const playerState_t *ps, qboolean run, qboolean crouched)
{
    const int weapon = ps->activeItems[ITEM_WEAPON] + 1;

    if (ps->pm_type != PM_NORMAL) {
        return NULL;
    }
    if (ps->groundEntityNum == ENTITYNUM_NONE) {
        return &cg.topSpeed.air;
    }
    // the tick before a jump has crouching speed without crouching (CG_PredictJump gives it to ours)
    if ((ps->pm_flags & PMF_VIEW_JUMP_START) && !cg_jumpTime) {
        return NULL;
    }
    if (weapon < 0 || weapon > MAX_WEAPONS) {
        return NULL;
    }
    return &cg.topSpeed.ground[weapon][ps->stats[STAT_INZOOM] != 0][run][crouched];
}

/*
=================
CG_LearnSpeed

Remembers the top speed of a new snapshot for the keys of the command it answers
=================
*/
static void CG_LearnSpeed(const playerState_t *ps, int current, int latestTime)
{
    const int        weapon   = ps->activeItems[ITEM_WEAPON] + 1;
    const qboolean   crouched = (ps->pm_flags & PMF_DUCKED) != 0;
    const usercmd_t *used     = NULL;
    usercmd_t        cmd, next;
    int              cmdNum;
    int             *slot = NULL;
    qboolean         run  = qfalse;

    if (ps->commandTime == cg.topSpeed.lastTime) {
        return;
    }
    cg.topSpeed.lastTime = ps->commandTime;

    memset(&next, 0, sizeof(next));
    for (cmdNum = current; cmdNum > current - CMD_BACKUP; cmdNum--) {
        if (!cgi.GetUserCmd(cmdNum, &cmd) || cmd.serverTime <= 0 || cmd.serverTime > latestTime) {
            break;
        }
        if (cmd.serverTime <= ps->commandTime) {
            if (cmd.serverTime == ps->commandTime) {
                used = &cmd;
            } else if (!cg_pmove.pmove_fixed && cmdNum < current && next.serverTime > ps->commandTime) {
                used = &next;
            }
            if (used) {
                run  = (used->buttons & BUTTON_RUN) != 0;
                slot = CG_SpeedSlot(ps, run, crouched);
            }
            break;
        }
        next = cmd;
    }

    // The speed is from before the command's move, the rest from after it:
    // they belong together once two snapshots in a row agree
    if (slot && slot == cg.topSpeed.lastSlot) {
        const qboolean canSprint = cg_protocol >= PROTOCOL_MOHTA_MIN && used && run && !crouched
                                && !ps->stats[STAT_INZOOM] && ps->groundEntityNum != ENTITYNUM_NONE
                                && used->forwardmove && !used->rightmove && !used->upmove;

        if (canSprint && *slot && ps->speed > *slot) {
            cg.topSpeed.sprint[weapon] = ps->speed;
            cg.topSpeed.sprinting      = qtrue;
        } else {
            cg.topSpeed.sprinting = qfalse;
            if (*slot && *slot != ps->speed) {
                if (cg_protocol < PROTOCOL_MOHTA_MIN || !run || crouched || ps->stats[STAT_INZOOM] || ps->speed > *slot) {
                    memset(cg.topSpeed.ground, 0, sizeof(cg.topSpeed.ground));
                    memset(cg.topSpeed.sprint, 0, sizeof(cg.topSpeed.sprint));
                    cg.topSpeed.air = 0;
                }
            }
            *slot = ps->speed;
        }
    } else if (!slot || !used || !run || crouched || ps->stats[STAT_INZOOM] || ps->groundEntityNum == ENTITYNUM_NONE
               || !used->forwardmove || used->rightmove || used->upmove) {
        cg.topSpeed.sprinting = qfalse;
    }
    cg.topSpeed.lastSlot = slot;
}

/*
=================
CG_LearnMoveDelay

With g_evenMoves the server runs our commands at their usual delay, but a snapshot
tells the time of our newest one. So the delay is worked out here as the server does.
In a gap it tells the times of guesses after that, and each counts as a delay here: this
one can be off then until as many of ours have come
=================
*/
static void CG_LearnMoveDelay(const playerState_t *ps)
{
    if (cgs.evenMoves && PlayerMove_AcceptCmd(&cg.moveClock, ps->commandTime)) {
        cg.moveClock.lastCmdTime = ps->commandTime;
        cg.moveClock.hasUpdate   = qtrue;
        PlayerMove_UpdateDelay(&cg.moveClock, cg.physicsTime, VectorCompare(ps->velocity, vec3_origin));
    }
}

/*
=================
CG_ErrorLeft

How much of cg.predictedError is still to fade, 1 to 0
=================
*/
static float CG_ErrorLeft(void)
{
    const int t = cg.time - cg.predictedErrorTime;

    if (!(cg_errorDecay->value > 0) || t < 0 || t >= cg_errorDecay->value) {
        return 0;
    }
    return 1.0f - t / cg_errorDecay->value;
}

/*
=================
CG_AddPredictedError

Shifts a first-person view sideways by what is left of the last corrections.
CG_EyeOffset sends it along, so shots start where the view is
=================
*/
void CG_AddPredictedError(vec3_t origin)
{
    VectorMA(origin, CG_ErrorLeft(), cg.predictedError, origin);
}

/*
=================
CG_CheckPredictionError

The replay is at the command the last frame ended with: when it is somewhere
else now, the server corrected us. Height has its own filter
(CG_OffsetFirstPersonView)
=================
*/
static void CG_CheckPredictionError(void)
{
    const playerState_t *ps = &cg.predicted_player_state;
    const centity_t     *ground;
    vec3_t               delta;
    float                len;

    if (cg.thisFrameTeleport || cg.nextFrameTeleport) {
        VectorClear(cg.predictedError);
        cg.lastPredicted.commandTime = 0;
        return;
    }
    if (!cg.lastPredicted.commandTime || ps->commandTime != cg.lastPredicted.commandTime) {
        return;
    }

    VectorSubtract(cg.lastPredicted.origin, ps->origin, delta);
    delta[2] = 0;
    len      = VectorLength(delta);
    VectorCopy(ps->origin, cg.lastPredicted.origin);

    if (len > 32) {
        VectorClear(cg.predictedError);
        return;
    }
    // positions come in 1/16 units
    if (len <= 0.1f) {
        return;
    }
    // A mover carries us along, that is no error. A bridge or floor that can be
    // blown up is an entity too, but stays where the last frame had it
    ground = &cg_entities[ps->groundEntityNum];
    if (ps->groundEntityNum != ENTITYNUM_WORLD && ps->groundEntityNum != ENTITYNUM_NONE
        && (!VectorCompare(ground->nextState.origin, ground->netLerpOrigin)
            || !VectorCompare(ground->nextState.angles, ground->lerpAngles))) {
        return;
    }
    if (cg_showmiss->integer) {
        cgi.Printf("prediction miss: %.1f\n", len);
    }

    VectorMA(delta, CG_ErrorLeft(), cg.predictedError, cg.predictedError);
    len = VectorLength(cg.predictedError);
    if (len > 15) {
        // stay within our own width: shots start there
        VectorScale(cg.predictedError, 15 / len, cg.predictedError);
    }
    cg.predictedErrorTime = cg.time;
}

// Player::Jump with global/mike_legs.st's height
#define JUMP_VELOCITY(ps) sqrt(2.0 * (ps)->gravity * 56)

/*
=================
CG_PredictJump

global/mike_legs.st: +JUMP on the ground starts at the server's next frame, one
frame at crouching speed, then "jump 56". Not while a landing plays (LAND_IMPACT,
up to 533 ms), and no snapshot tells: that jump shows when the server's does.
Spearhead and Breakthrough push off at once, which never sets canJump
=================
*/
static void CG_PredictJump(qboolean pressed, const vec3_t eye)
{
    playerState_t   *ps  = cg_pmove.ps;
    const usercmd_t *cmd = &cg_pmove.cmd;

    if (pressed && !cg_jumpTime && cg.canJump && ps->pm_type == PM_NORMAL
        && ps->groundEntityNum != ENTITYNUM_NONE && cmd->serverTime > cg.fallTime + 650
        && !(cg_pmove.pointcontents(eye, ps->clientNum) & MASK_WATER)) {
        const int frame = cgs.serverFrameMsec;
        const int last  = cg.moveClock.hasDelay ? cg.physicsTime - cg.moveClock.heldDelay : cg_replayTime;

        cg_jumpTime = last + Q_max(1, (cmd->serverTime - last + frame - 1) / frame) * frame;
    }
    if (cg_jumpTime && cmd->serverTime > cg_jumpTime) {
        ps->pm_flags |= PMF_VIEW_JUMP_START; // the eye goes down with it
        ps->speed = BG_SpeedTimes(ps->speed, 0.6f);
        if (cmd->serverTime > cg_jumpTime + 50) {
            ps->velocity[2] += JUMP_VELOCITY(ps);
            ps->walking = qfalse;
            cg_jumpTime = 0;
        }
    }
}

/*
=================
CG_PredictMove

One Pmove at the top speed the server will use for these keys
=================
*/
static void CG_PredictMove(
    int snapSpeed, qboolean *crouched, int *upHeld, qboolean *crouchPending, qboolean *sprinting
)
{
    const usercmd_t *cmd    = &cg_pmove.cmd;
    const qboolean   down   = cmd->upmove < 0;
    const qboolean   edge   = down && *upHeld >= 0;
    const qboolean   jump   = cmd->upmove > 0 && *upHeld <= 0 && !*crouched;
    const qboolean   run    = (cmd->buttons & BUTTON_RUN) != 0;
    const int        weapon = cg_pmove.ps->activeItems[ITEM_WEAPON] + 1;
    const vec3_t     eye    = {
        cg_pmove.ps->origin[0], cg_pmove.ps->origin[1], cg_pmove.ps->origin[2] + CROUCH_VIEWHEIGHT
    };
    const int *slot;

    *upHeld = cmd->upmove;
    if (cmd->serverTime > cg.physicsTime) {
        *crouchPending = qfalse;
    }
    cg_moveTime = cmd->serverTime;

    // global/mike_legs.st: +CROUCH toggles crouch on dry ground and stands up
    // when CHECK_HEIGHT "stand" passes; JUMP and water at eye height stand up too
    if (!*crouched) {
        if (*crouchPending && (edge || cmd->upmove > 0)) {
            *crouchPending = qfalse;
        } else if (edge && cg_pmove.ps->groundEntityNum != ENTITYNUM_NONE
                   && !(cg_pmove.pointcontents(eye, cg_pmove.ps->clientNum) & MASK_WATER)) {
            *crouched = qtrue;
        }
    } else if (*crouchPending && edge) {
        *crouchPending = qfalse;
    } else if ((edge || cmd->upmove > 0 || (cg_pmove.pointcontents(eye, cg_pmove.ps->clientNum) & MASK_WATER))
               && cg_pmove.ps->pm_type == PM_NORMAL) {
        const vec3_t mins = {MINS_X, MINS_Y, MINS_Z};
        const vec3_t maxs = {MAXS_X, MAXS_Y, MAXS_Z};
        trace_t      trace;

        cg_pmove.trace(
            &trace,
            cg_pmove.ps->origin,
            mins,
            maxs,
            cg_pmove.ps->origin,
            cg_pmove.ps->clientNum,
            cg_pmove.tracemask,
            qtrue,
            qfalse
        );
        *crouched = trace.startsolid || trace.allsolid;
    }

    if (!run || *crouched || cg_pmove.ps->stats[STAT_INZOOM] || !cmd->forwardmove || cmd->rightmove || cmd->upmove) {
        *sprinting = qfalse;
    }

    slot = CG_SpeedSlot(cg_pmove.ps, run, *crouched);
    if (*sprinting && slot && weapon >= 0 && weapon <= MAX_WEAPONS && cg.topSpeed.sprint[weapon]) {
        cg_pmove.ps->speed = cg.topSpeed.sprint[weapon];
    } else if (slot && *slot) {
        cg_pmove.ps->speed = *slot;
    } else {
        cg_pmove.ps->speed = snapSpeed;
        // not seen yet: walking takes 0.6 of running and crouching 0.6 of either
        // (sv_walkspeed, sv_walkspeedmult, sv_crouchspeedmult)
        slot = slot ? CG_SpeedSlot(cg_pmove.ps, qtrue, qfalse) : NULL;
        if (slot && *slot) {
            cg_pmove.ps->speed = run ? *slot : BG_SpeedTimes(*slot, 0.6f);
            if (*crouched) {
                cg_pmove.ps->speed = BG_SpeedTimes(cg_pmove.ps->speed, 0.6f);
            }
        }
    }
    if (jump || cg_jumpTime) {
        if (jump && cg_recordingTraj) {
            cg_predictCache.anyJumpPress = qtrue;
        }
        CG_PredictJump(jump, eye);
    }
    Pmove(&cg_pmove);
    cg_moveTime = 0;
}

// The client's decoupled mode (cl_movefps, Metal port): what only pmove sets
// after the newest usercmd (the snapshot doesn't carry it)
static int     cg_newestCmdNum;
static qboolean cg_newestWalking;
static qboolean cg_newestGroundPlane;
static trace_t cg_newestGroundTrace;
static vec3_t  cg_newestFalldir;

/*
=================
CG_PredictPlayerState

Generates cg.predicted_player_state for the current cg.time
cg.predicted_player_state is guaranteed to be valid after exiting.

For demo playback, this will be an interpolation between two valid
playerState_t.

For normal gameplay, it will be the result of predicted usercmd_t on
top of the most recent playerState_t received from the server.

Each new snapshot will usually have one or more new usercmd over the last,
but we simulate all unacknowledged commands each time, not just the new ones.
This means that on an internet connection, quite a few pmoves may be issued
each frame.

OPTIMIZE: don't re-simulate unless the newly arrived snapshot playerState_t
differs from the predicted one.  Would require saving all intermediate
playerState_t during prediction.

We detect prediction errors and allow them to be decayed off over several frames
to ease the jerk.
=================
*/
void CG_PredictPlayerState(void)
{
    int           cmdNum, current;
    playerState_t oldPlayerState;
    qboolean      moved;
    usercmd_t     latestCmd;
    usercmd_t     liveCmd;
    qboolean      live;
    qboolean      ranNewest;
    float         phase;
    int           i;
    int           snapSpeed;
    qboolean      before, crouched, crouchPending, sprinting;
    int           upHeld;
    qboolean      wasValidPPS;
    qboolean      cacheAllowed;
    qboolean      cacheHit;
    int           startCmdNum;
    int           weapon;

    cg.hyperspace = qfalse; // will be set if touching a trigger_teleport
    CG_InvalidateSolidSoA();

    // if this is the first frame we must guarantee
    // predicted_player_state is valid even if there is some
    // other error condition
    wasValidPPS = cg.validPPS;
    if (!cg.validPPS) {
        cg.validPPS               = qtrue;
        cg.predicted_player_state = cg.snap->ps;
        cg_predictCache.valid     = qfalse;
    }

    // demo playback just copies the moves
    if (cg.demoPlayback || (cg.snap->ps.pm_flags & PMF_NO_PREDICTION) || (cg.snap->ps.pm_flags & PMF_FROZEN)) {
        cg_predictCache.valid = qfalse;
        CG_InterpolatePlayerState(qfalse);
        return;
    }

    // non-predicting local movement will grab the latest angles
    // FIXME
    //  Noclip is jittery for some reason, so I'm disabling prediction while
    //  noclipping
    if (cg_nopredict->integer || cg_synchronousClients->integer || (cg.snap->ps.pm_type == PM_NOCLIP)) {
        cg_predictCache.valid = qfalse;
        CG_InterpolatePlayerState(qtrue);
        return;
    }

    // prepare for pmove
    cg_pmove.ps            = &cg.predicted_player_state;
    cg_pmove.trace         = CG_PlayerTrace;
    cg_pmove.pointcontents = CG_MovePointContents;

    if (cg_pmove.ps->pm_type == PM_DEAD) {
        cg_pmove.tracemask = MASK_PLAYERSOLID & ~CONTENTS_BODY;
    } else {
        cg_pmove.tracemask = MASK_PLAYERSOLID;
    }

    cg_pmove.noFootsteps = (cgs.dmflags & DF_NO_FOOTSTEPS) > 0;
    if (cg_protocol >= PROTOCOL_MOHTA_MIN) {
        // Leaning while moving is allowed in mohta and mohtt only with a specific dm flag bit set
        // Changed in Reloaded: always in single-player
        cg_pmove.alwaysAllowLean = cgs.gametype == GT_SINGLE_PLAYER || (cgs.dmflags & DF_ALLOW_LEAN_MOVEMENT);

        cg_pmove.leanMax = 45.f;
        cg_pmove.leanAdd = 6.f;
        cg_pmove.leanRecoverSpeed = 8.5f;
        cg_pmove.leanSpeed = 2.f;
    } else {
        cg_pmove.alwaysAllowLean = qtrue;
        if (cgs.gametype != GT_SINGLE_PLAYER || cgs.localServer) {
            // Changed in the Metal port: single-player leans as multiplayer
            // does on this build's own server (Player::SetMoveInfo)
            cg_pmove.leanMax = 40.f;
        } else {
            // Don't allow lean in single-player, like in the original game:
            // a remote single-player server may be stock
            cg_pmove.leanMax = 0;
        }

        cg_pmove.leanAdd = 10.f;
        cg_pmove.leanRecoverSpeed = 15.f;
        cg_pmove.leanSpeed = 4.f;
    }

    cg_pmove.protocol = cg_protocol;

    // save the state before the pmove so we can detect transitions
    oldPlayerState = cg.predicted_player_state;

    current = cgi.GetCurrentCmdNumber();

    // get the latest command so we can know which commands are from previous
    // map_restarts
    cgi.GetUserCmd(current, &latestCmd);

    // get the most recent information we have, even if
    // the server time is beyond our current cg.time,
    // because predicted player positions are going to
    // be ahead of everything else anyway
    // Added in OPM: prediction check
    //  Don't use the next snapshot if the prediction is about to be disabled
    //  this prevent "blinking" issues like when entering a vehicle turret gun
    //  where arms would be seen shortly
    if (cg.nextSnap && !cg.nextFrameTeleport && !cg.thisFrameTeleport && !(cg.nextSnap->ps.pm_flags & PMF_NO_PREDICTION)) {
        cg.predicted_player_state = cg.nextSnap->ps;
        cg.physicsTime            = cg.nextSnap->serverTime;
    } else {
        cg.predicted_player_state = cg.snap->ps;
        cg.physicsTime            = cg.snap->serverTime;
    }

    if (pmove_msec->integer >= 8) {
        if (pmove_msec->integer > 33) {
            cgi.Cvar_Set("pmove_msec", "33");
        }
    } else {
        cgi.Cvar_Set("pmove_msec", "8");
    }

    cg_pmove.pmove_fixed = pmove_fixed->integer;
    cg_pmove.pmove_msec  = pmove_msec->integer;

    cg_lastMove.traceValid = cg_lastMove.pointValid = qfalse;

    cg_jumpTime = 0; // first, or CG_LearnSpeed takes a snapshot's slow tick for ours
    CG_LearnSpeed(&cg.predicted_player_state, current, latestCmd.serverTime);
    CG_LearnMoveDelay(&cg.predicted_player_state);
    snapSpeed     = cg.predicted_player_state.speed;
    before        = (cg.predicted_player_state.pm_flags & PMF_DUCKED) != 0;
    crouched      = cg.predicted_player_state.viewheight == CROUCH_VIEWHEIGHT
                 || cg.predicted_player_state.viewheight == CROUCH_RUN_VIEWHEIGHT;
    crouchPending = crouched != before;
    upHeld        = 0;
    sprinting     = cg.topSpeed.sprinting;
    cg_replayTime = cg.predicted_player_state.commandTime;
    if (cg.predicted_player_state.pm_flags & PMF_VIEW_JUMP_START) {
        cg.jumping = qtrue;
        if (cg.predicted_player_state.groundEntityNum != ENTITYNUM_NONE) {
            // pushed off, its move still to come
            cg.canJump =
                fabs(cg.predicted_player_state.velocity[2] - JUMP_VELOCITY(&cg.predicted_player_state)) < 50;
        }
    } else if (cg.predicted_player_state.groundEntityNum != ENTITYNUM_NONE) {
        cg.jumping = qfalse;
        if (cg.predicted_player_state.viewheight == JUMP_START_VIEWHEIGHT && cg.canJump) {
            cg_jumpTime = cg_replayTime; // started, its slow frame still to come
        }
    } else if (cg.jumping) {
        // its fall ducks, but lands standing (FALL_DUCKED_WANT_STAND)
        crouched = crouchPending = qfalse;
    }

    // run cmds (reusing or incrementally advancing cached closed-command replay when valid)
    weapon       = cg.predicted_player_state.activeItems[ITEM_WEAPON] + 1;
    cacheAllowed = wasValidPPS && !cg.thisFrameTeleport && !cg.nextFrameTeleport && !cg_traceinfo->integer;
    cacheHit     = qfalse;
    if (cacheAllowed && cg_predictCache.valid
        && cg.physicsTime == cg_predictCache.basePhysicsTime
        && cg_pmove.tracemask == cg_predictCache.entryTracemask
        && cg_pmove.noFootsteps == cg_predictCache.noFootsteps
        && cg_pmove.alwaysAllowLean == cg_predictCache.alwaysAllowLean
        && cg_pmove.leanMax == cg_predictCache.leanMax && cg_pmove.leanAdd == cg_predictCache.leanAdd
        && cg_pmove.leanRecoverSpeed == cg_predictCache.leanRecoverSpeed
        && cg_pmove.leanSpeed == cg_predictCache.leanSpeed && cg_pmove.protocol == cg_predictCache.protocol
        && cg_pmove.pmove_fixed == cg_predictCache.pmove_fixed && cg_pmove.pmove_msec == cg_predictCache.pmove_msec
        && cgs.serverFrameMsec == cg_predictCache.serverFrameMsec
        && snapSpeed == cg_predictCache.snapSpeed && before == cg_predictCache.before
        && crouched == cg_predictCache.entryCrouched && crouchPending == cg_predictCache.entryCrouchPending
        && sprinting == cg_predictCache.entrySprinting && cg.canJump == cg_predictCache.entryCanJump
        && cg.jumping == cg_predictCache.entryJumping && cg_jumpTime == cg_predictCache.entryJumpTime
        && cg.moveClock.hasDelay == cg_predictCache.entryMoveHasDelay
        && cg.moveClock.heldDelay == cg_predictCache.entryMoveHeldDelay
        && (!cg_predictCache.anyJumpPress || cg.fallTime == cg_predictCache.entryFallTime)
        && cg.topSpeed.lastTime == cg_predictCache.topSpeedLastTime && cg.topSpeed.air == cg_predictCache.topSpeedAir
        && weapon == cg_predictCache.topSpeedWeapon
        && (!cg_predictCache.basePs.feetfalling || (cg_pmove.waterlevel < 2) == (cg_predictCache.entryWaterlevel < 2))
        && current >= cg_predictCache.uptoCmdNum
        && current - CMD_BACKUP + 1 <= cg_predictCache.firstUsedCmdNum
        && latestCmd.serverTime >= cg_predictCache.uptoCmdTime
        && (!cg_predictCache.anySkippedFutureCmd || latestCmd.serverTime == cg_predictCache.uptoCmdTime)
        && (!cg.lastPredicted.commandTime || cg.lastPredicted.commandTime == cg_predictCache.uptoPs.commandTime)
        && !memcmp(&cg.predicted_player_state, &cg_predictCache.basePs, sizeof(playerState_t))) {
        qboolean speedOk = qtrue;
        if (weapon >= 0 && weapon <= MAX_WEAPONS) {
            speedOk = cg.topSpeed.sprint[weapon] == cg_predictCache.topSpeedSprint
                   && !memcmp(
                       cg.topSpeed.ground[weapon], cg_predictCache.topSpeedGround, sizeof(cg_predictCache.topSpeedGround)
                   );
        }
        if (speedOk) {
            qboolean cmdOk = qfalse;
            if (current == cg_predictCache.uptoCmdNum) {
                cmdOk = latestCmd.serverTime == cg_predictCache.uptoCmdTime
                     && !memcmp(&latestCmd, &cg_predictCache.uptoCmd, sizeof(usercmd_t));
            } else {
                usercmd_t prevCmd;
                if (cgi.GetUserCmd(cg_predictCache.uptoCmdNum, &prevCmd)) {
                    cmdOk = !memcmp(&prevCmd, &cg_predictCache.uptoCmd, sizeof(usercmd_t));
                }
            }
            if (cmdOk && CG_PredictSolidsMatch(&cg_predictCache, cg.predicted_player_state.clientNum)) {
                cacheHit = qtrue;
            }
        }
    }

    if (cacheHit) {
        cg.predicted_player_state = cg_predictCache.uptoPs;
        cg_pmove.waterlevel       = cg_predictCache.uptoWaterlevel;
        cg_pmove.tracemask        = cg_predictCache.uptoTracemask;
        cg_pmove.cmd              = cg_predictCache.uptoLastPmoveCmd;
        crouched                  = cg_predictCache.uptoCrouched;
        upHeld                    = cg_predictCache.uptoUpHeld;
        crouchPending             = cg_predictCache.uptoCrouchPending;
        sprinting                 = cg_predictCache.uptoSprinting;
        cg_jumpTime               = cg_predictCache.uptoJumpTime;
        moved                     = cg_predictCache.uptoMoved;
        ranNewest                 = (current == cg_predictCache.uptoCmdNum) ? cg_predictCache.uptoRanNewest : qfalse;
        startCmdNum               = cg_predictCache.uptoCmdNum + 1;
    } else {
        cg_predictCache.valid = qfalse;
        if (cacheAllowed) {
            cg_predictCache.basePhysicsTime     = cg.physicsTime;
            cg_predictCache.basePs              = cg.predicted_player_state;
            cg_predictCache.entryTracemask      = cg_pmove.tracemask;
            cg_predictCache.noFootsteps         = cg_pmove.noFootsteps;
            cg_predictCache.alwaysAllowLean     = cg_pmove.alwaysAllowLean;
            cg_predictCache.leanMax             = cg_pmove.leanMax;
            cg_predictCache.leanAdd             = cg_pmove.leanAdd;
            cg_predictCache.leanRecoverSpeed    = cg_pmove.leanRecoverSpeed;
            cg_predictCache.leanSpeed           = cg_pmove.leanSpeed;
            cg_predictCache.protocol            = cg_pmove.protocol;
            cg_predictCache.pmove_fixed         = cg_pmove.pmove_fixed;
            cg_predictCache.pmove_msec          = cg_pmove.pmove_msec;
            cg_predictCache.serverFrameMsec     = cgs.serverFrameMsec;
            cg_predictCache.entryWaterlevel     = cg_pmove.waterlevel;
            cg_predictCache.snapSpeed           = snapSpeed;
            cg_predictCache.before              = before;
            cg_predictCache.entryCrouched       = crouched;
            cg_predictCache.entryCrouchPending  = crouchPending;
            cg_predictCache.entrySprinting      = sprinting;
            cg_predictCache.entryCanJump        = cg.canJump;
            cg_predictCache.entryJumping        = cg.jumping;
            cg_predictCache.entryJumpTime       = cg_jumpTime;
            cg_predictCache.entryMoveHasDelay   = cg.moveClock.hasDelay;
            cg_predictCache.entryMoveHeldDelay  = cg.moveClock.heldDelay;
            cg_predictCache.entryFallTime       = cg.fallTime;
            cg_predictCache.topSpeedLastTime    = cg.topSpeed.lastTime;
            cg_predictCache.topSpeedAir         = cg.topSpeed.air;
            cg_predictCache.topSpeedWeapon      = weapon;
            if (weapon >= 0 && weapon <= MAX_WEAPONS) {
                cg_predictCache.topSpeedSprint = cg.topSpeed.sprint[weapon];
                memcpy(
                    cg_predictCache.topSpeedGround, cg.topSpeed.ground[weapon], sizeof(cg_predictCache.topSpeedGround)
                );
            } else {
                cg_predictCache.topSpeedSprint = 0;
                memset(cg_predictCache.topSpeedGround, 0, sizeof(cg_predictCache.topSpeedGround));
            }
            cg_predictCache.firstUsedCmdNum       = current + 1;
            cg_predictCache.lastPreBefore50CmdNum = -1;
            cg_predictCache.firstPostCmdTime      = 0;
            cg_predictCache.anyJumpPress        = qfalse;
            cg_predictCache.anySkippedFutureCmd = qfalse;
            cg_predictCache.hasTrajBounds       = qfalse;
            cg_predictCache.hasTrajStart        = qfalse;
            cg_predictCache.solidsOverflow      = qfalse;
            cg_predictCache.numNearSolids       = 0;
        }
        moved       = qfalse;
        ranNewest   = qfalse;
        startCmdNum = current - CMD_BACKUP + 1;
    }

    if (startCmdNum <= current) {
        cg_recordingTraj = cacheAllowed;
        if (cacheAllowed) {
            cg_pmove.trace         = CG_RecordPlayerTrace;
            cg_pmove.pointcontents = CG_RecordPointContents;
        }
        for (cmdNum = current - (current - startCmdNum); cmdNum <= current; cmdNum++) {
            // get the command
            cgi.GetUserCmd(cmdNum, &cg_pmove.cmd);

            if (cg_pmove.pmove_fixed) {
                PM_UpdateViewAngles(cg_pmove.ps, &cg_pmove.cmd);
            }

            // don't do anything if the time is before the snapshot player time
            if (cg_pmove.cmd.serverTime <= cg.predicted_player_state.commandTime) {
                if (cg_pmove.cmd.serverTime > 0 && cg_pmove.cmd.serverTime <= latestCmd.serverTime) {
                    const qboolean down = cg_pmove.cmd.upmove < 0;

                    if (cg_pmove.cmd.serverTime > cg.predicted_player_state.commandTime - 50) {
                        if (cacheAllowed && cmdNum < cg_predictCache.firstUsedCmdNum) {
                            cg_predictCache.firstUsedCmdNum = cmdNum;
                        }
                        if ((down && upHeld >= 0) || (before && cg_pmove.cmd.upmove > 0)) {
                            crouchPending = qfalse;
                        }
                    } else if (cacheAllowed) {
                        // Earlier pre-snapshot cmds <= commandTime-50 only set upHeld, so only
                        // the last one before the 50ms window can affect later commands.
                        cg_predictCache.lastPreBefore50CmdNum = cmdNum;
                    }
                    upHeld = cg_pmove.cmd.upmove;
                }
                continue;
            }

            // don't do anything if the command was from a previous map_restart
            if (cg_pmove.cmd.serverTime > latestCmd.serverTime) {
                if (cacheAllowed) {
                    cg_predictCache.anySkippedFutureCmd = qtrue;
                }
                continue;
            }

            CG_CheckPredictionError();

            // check for a prediction error from last frame
            // on a lan, this will often be the exact value
            // from the snapshot, but on a wan we will have
            // to predict several commands to get to the point
            // we want to compare
            if (cg.predicted_player_state.commandTime == oldPlayerState.commandTime) {
                if (cg.thisFrameTeleport) {
                    // a teleport will not cause an error decay
                    VectorClear(cg.predictedError);
                    cg.thisFrameTeleport = qfalse;
                    if (cg_showmiss->integer) {
                        cgi.Printf("PredictionTeleport\n");
                    }
                }
            }

            // if our feet are falling, don't try to move
            if (cg_pmove.ps->feetfalling && (cg_pmove.waterlevel < 2)) {
                cg_pmove.cmd.forwardmove = 0;
                cg_pmove.cmd.rightmove   = 0;
            }

            if (cg_pmove.pmove_fixed) {
                cg_pmove.cmd.serverTime =
                    pmove_msec->integer * ((cg_pmove.cmd.serverTime + pmove_msec->integer - 1) / pmove_msec->integer);
            }

            if (cacheAllowed) {
                if (cmdNum < cg_predictCache.firstUsedCmdNum) {
                    cg_predictCache.firstUsedCmdNum = cmdNum;
                }
                if (!cg_predictCache.firstPostCmdTime) {
                    cg_predictCache.firstPostCmdTime = cg_pmove.cmd.serverTime;
                }
            }

            CG_PredictMove(snapSpeed, &crouched, &upHeld, &crouchPending, &sprinting);

            moved = qtrue;
            if (cmdNum == current) {
                ranNewest = qtrue;
            }

            // add push trigger movement effects
            // CG_TouchTriggerPrediction();
        }
        cg_recordingTraj       = qfalse;
        cg_pmove.trace         = CG_PlayerTrace;
        cg_pmove.pointcontents = CG_MovePointContents;

        if (cacheAllowed) {
            if (cg_predictCache.lastPreBefore50CmdNum >= 0
                && cg_predictCache.lastPreBefore50CmdNum < cg_predictCache.firstUsedCmdNum) {
                cg_predictCache.firstUsedCmdNum = cg_predictCache.lastPreBefore50CmdNum;
            }
            cg_predictCache.uptoCmdNum        = current;
            cg_predictCache.uptoCmdTime       = latestCmd.serverTime;
            cg_predictCache.uptoCmd           = latestCmd;
            cg_predictCache.uptoLastPmoveCmd  = cg_pmove.cmd;
            cg_predictCache.uptoPs            = cg.predicted_player_state;
            cg_predictCache.uptoWaterlevel    = cg_pmove.waterlevel;
            cg_predictCache.uptoTracemask     = cg_pmove.tracemask;
            cg_predictCache.uptoCrouched      = crouched;
            cg_predictCache.uptoUpHeld        = upHeld;
            cg_predictCache.uptoCrouchPending = crouchPending;
            cg_predictCache.uptoSprinting     = sprinting;
            cg_predictCache.uptoJumpTime      = cg_jumpTime;
            cg_predictCache.uptoMoved         = moved;
            cg_predictCache.uptoRanNewest     = ranNewest;
            CG_PredictCaptureNearSolids(&cg_predictCache, cg_predictCache.basePs.clientNum);
            cg_predictCache.valid = !cg_predictCache.solidsOverflow;
        }
    }

    CG_CheckPredictionError();
    if (moved) {
        VectorCopy(cg.predicted_player_state.origin, cg.lastPredicted.origin);
        cg.lastPredicted.commandTime = cg.predicted_player_state.commandTime;
        if (cg.predicted_player_state.groundEntityNum == ENTITYNUM_NONE
            && cg.predicted_player_state.velocity[2] <= -180) {
            cg.fallTime = cg.predicted_player_state.commandTime; // Player::CheckMoveFlags' mediumimpact
        }
    }

    // The client's decoupled mode (cl_movefps, Metal port) sends usercmds on
    // their own grid of server time and turns the view every frame. Its open
    // usercmd is the next one as it goes out if the keys stay as they are
    // (never sent): the grid's next step with the angles of now, and the part
    // of it gone at the frame's moment. That step runs here and the part gone
    // is shown (JayRewd's open step), so the player moves on every frame by
    // steps as long as the server's, at the world's moment. The view takes
    // its angles.
    live = cgi.GetLiveUserCmd(&liveCmd, &phase);
    if (live && ranNewest) {
        cg_newestCmdNum      = current;
        cg_newestWalking     = cg.predicted_player_state.walking;
        cg_newestGroundPlane = cg.predicted_player_state.groundPlane;
        cg_newestGroundTrace = cg.predicted_player_state.groundTrace;
        VectorCopy(cg.predicted_player_state.falldir, cg_newestFalldir);
    } else if (live && !moved && cg_newestCmdNum == current) {
        // the snapshot holds the newest usercmd (a LAN, between usercmds):
        // its state lacks what only pmove sets, which a stock client never
        // shows (each of its frames predicts a new usercmd), so keep that
        // from the newest usercmd's prediction (walking: landing sounds)
        cg.predicted_player_state.walking     = cg_newestWalking;
        cg.predicted_player_state.groundPlane = cg_newestGroundPlane;
        cg.predicted_player_state.groundTrace = cg_newestGroundTrace;
        VectorCopy(cg_newestFalldir, cg.predicted_player_state.falldir);
    } else if (live && !moved) {
        // the same, but no frame predicted the newest usercmd (prediction was
        // off: a ladder, a turret): pmove leaves walking set exactly when it
        // found a ground entity, which the snapshot carries
        cg.predicted_player_state.walking = cg.predicted_player_state.groundEntityNum != ENTITYNUM_NONE;
    }
    if (live) {
        if (!cg_pmove.pmove_fixed && liveCmd.serverTime > cg.predicted_player_state.commandTime) {
            // the step runs on a copy: the time, the ground and the rest of
            // the state stay the newest usercmd's (the server runs whole
            // usercmds only), the position, speed, view height and lean move
            // by the part of the window gone
            playerState_t end = cg.predicted_player_state;

            cg_pmove.ps  = &end;
            cg_pmove.cmd = liveCmd;
            if (end.feetfalling && (cg_pmove.waterlevel < 2)) {
                cg_pmove.cmd.forwardmove = 0;
                cg_pmove.cmd.rightmove   = 0;
            }
            CG_PredictMove(snapSpeed, &crouched, &upHeld, &crouchPending, &sprinting);
            cg_pmove.ps = &cg.predicted_player_state;

            for (i = 0; i < 3; i++) {
                cg.predicted_player_state.origin[i] += phase * (end.origin[i] - cg.predicted_player_state.origin[i]);
                cg.predicted_player_state.velocity[i] +=
                    phase * (end.velocity[i] - cg.predicted_player_state.velocity[i]);
            }
            cg.predicted_player_state.viewheight +=
                (int)(phase * (end.viewheight - cg.predicted_player_state.viewheight));
            cg.predicted_player_state.fLeanAngle += phase * (end.fLeanAngle - cg.predicted_player_state.fLeanAngle);
        }
        PM_UpdateViewAngles(&cg.predicted_player_state, &liveCmd);
    }

    if (cg_showmiss->integer > 1) {
        cgi.Printf("[%i : %i] ", cg_pmove.cmd.serverTime, cg.time);
    }

    // interpolate the camera if necessary
    CG_InterpolatePlayerStateCamera();

    // Interpolate the player position
    if (cg.predicted_player_state.groundEntityNum != ENTITYNUM_WORLD) {
        centity_t *cent;
        vec3_t     offset;

        cent = &cg_entities[cg.predicted_player_state.groundEntityNum];

        if (cent->interpolate) {
            float f;

            f = cg.frameInterpolation - 1.0;

            offset[0] = (cent->nextState.origin[0]
                         - cg_entities[cg.predicted_player_state.groundEntityNum].currentState.origin[0])
                      * f;
            offset[1] = (cent->nextState.origin[1]
                         - cg_entities[cg.predicted_player_state.groundEntityNum].currentState.origin[1])
                      * f;
            offset[2] = (cent->nextState.origin[2]
                         - cg_entities[cg.predicted_player_state.groundEntityNum].currentState.origin[2])
                      * f;

            cg.predicted_player_state.origin[0] += offset[0];
            cg.predicted_player_state.origin[1] += offset[1];
            cg.predicted_player_state.origin[2] += offset[2];
        }
    }

    // adjust for the movement of the groundentity

    if (!moved) {
        if (cg_showmiss->integer) {
            cgi.Printf("not moved\n");
        }
        return;
    }

    // fire events and other transition triggered things
    CG_TransitionPlayerState(&cg.predicted_player_state, &oldPlayerState);
}
