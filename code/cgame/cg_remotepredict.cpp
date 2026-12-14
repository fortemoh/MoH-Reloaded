/*
===========================================================================
Copyright (C) 2026 Project: Omaha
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

// cg_remotepredict.cpp: remote prediction (Added). Project: Omaha's (its
// cg_remotepredict.cpp, copied with notuern's permission); the model itself
// is remote_predict.cpp.
//
// Stock servers have no lag compensation: a shot is traced on the server
// frame after the shooter's command arrives, against where everyone is then,
// so a moving player has to be led by about the ping. Snapshots acking our
// commands tell when they arrive: other players are drawn where the model has
// them at cg.time plus that lead, and half a frame for where in the frame the
// command lands. Every snapshot is read as it arrives (the cgame itself reads
// them only when its clock reaches them). Collision keeps the stock position
// (netLerpOrigin): only the drawing moves.
//
// With the lagometer up, where each enemy was drawn for each server frame is
// kept, and the update for that frame tells how far off it was: the lagometer
// shows the lead and that error (cgi.Lagometer_Prediction). Only enemies in
// view are measured, so it never tells of one behind a wall, and one whose own
// connection put them off (their commands stalled at the server, or landed in
// a burst) isn't charged to the prediction.

#include "cg_local.h"
#include "cg_remotepredict.h"
#include "remote_predict.h"

#include <stdint.h>

static cvar_t *cg_remotePrediction;
static cvar_t *cg_remotePredictionMaxLead;
static cvar_t *cg_remotePredictionPush;
static cvar_t *cg_remotePredictionSmooth;
static cvar_t *cg_remotePredictionPose;
static cvar_t *cg_remotePredictionPlace;
static cvar_t *cl_movesubgrid;

#define RP_MAX_ENTS  MAX_CLIENTS // players are entities 0..MAX_CLIENTS-1
#define RP_DRAWN     16          // server frames of where a player was drawn (800 ms at 20 Hz)
#define RP_STEPSIZE  18          // bg_pmove's STEPSIZE
#define RP_SNAPS     32          // the snapshots the client keeps (PACKET_BACKUP)
#define RP_FLOORSTEP 16          // how far along the move each floor check is (a stair step is 8-16 deep)
#define RP_FLOORMAX  8           // floor checks at most (128 units of move)
#define RP_EASE_MSEC 25.0f       // a grounded player's height eases onto a new step this fast (time constant)
#define RP_WALK_NORMAL 0.7f      // bg_pmove's MIN_WALK_NORMAL: steeper ground can't be walked on
#define RP_OVERCLIP    1.001f    // bg_pmove's OVERCLIP: a slide leaves the plane it is clipped to by a hair
#define RP_NUDGE       0.05f     // and by this much (units) when it meets the same plane again
#define RP_POSE_SLOTS  4         // a player's legs are animation slots 0 and 1, the torso 2 and 3
#define RP_POSE_FADE_MSEC 30.0f  // a new snapshot's change of pose fades in this fast (a third left after it)
#define RP_PELVIS_BONE 3         // bg_local.h's PELVIS_TAG: its roll is 0.8 of the lean (PmoveAdjustAngleSettings)
#define RP_LEAN_PELVIS 0.8f
#define RP_SKEL_LOOP   32        // the skeleton flag of an animation that repeats (animate.h's ANIM_LOOP)

// what a snapshot says of a player's pose
typedef struct {
    int      serverTime;
    rpSlot_t slot[RP_POSE_SLOTS];
    float    actionWeight;
    float    roll[NUM_BONE_CONTROLLERS]; // the bone controllers' roll: all of it is lean
} rpPose_t;

enum { RPV_ACTION = RP_POSE_SLOTS, RPV_LEAN, RPV_COUNT }; // the pose values that fade: the slots' weights, then these

// where a player was drawn for a server frame: the frame whose cg.time + lead
// came nearest it
typedef struct {
    int    serverTime;
    float  dist;       // how far the frame's target was from it (ms)
    vec3_t origin;     // where it was drawn, the fade included
    int    fromTime;   // the update the prediction started from: its server time
    int    fromTrTime; // and the player's last command time in it
} rpDrawn_t;

typedef struct {
    rpPlayer_t rp;
    int        lastServerTime; // newest snapshot the player was in
    int        legs[2];        // last legs frameInfo, for the newest slot
    float      legsW[2];
    int        legsSlot;
    int        haveLegs;
    float      prevVel[2];
    int        modelindex;
    int        usable; // alive, solid, not on a ladder, a turret or in water
    vec3_t     mins, maxs;

    // what was drawn
    int    shownValid;
    int    shownFrom; // serverTime of the record the drawn prediction came from
    vec3_t shown;
    vec3_t shownPrev;
    vec3_t offset; // a new snapshot's correction, being faded out
    float  easedZ; // the drawn height while on the ground, eased onto each new step
    int    wasAir; // the newest record had them in the air (a landing snaps)

    // the pose (Added)
    rpPose_t   pose[2]; // the newest snapshot's and the one before
    int        poseCount;
    int        frameTime;    // cg.time of the frame the prediction last ran for them
    float      frameHorizon; // and its horizon
    int        poseValid;
    int        poseFrom; // serverTime of the snapshot the drawn pose came from
    float      poseShown[RPV_COUNT];
    float      poseOffset[RPV_COUNT]; // a new snapshot's change, being faded out
    int        poseTurning;                    // the legs were left at stock's time: changing direction, or due to
    rpRhythm_t rhythm;                         // their changes of direction
    int        poseAnim[RP_POSE_SLOTS];        // the animation each slot was drawn with, -1 none
    float      poseTime[RP_POSE_SLOTS];        // and how far into it
    float      timeOffset[RP_POSE_SLOTS];      // a change of the legs' time, being faded out
    rpSlot_t   ghost[RP_POSE_SLOTS / 2];       // per pair: an animation the server replaced in its slot, fading out
    float      leanRoll[NUM_BONE_CONTROLLERS]; // each bone controller's roll per degree of lean, as last seen
    quat_t     boneQuat[NUM_BONE_CONTROLLERS];

    rpDrawn_t drawn[RP_DRAWN];
    int       drawnHead;
    int       drawnCount;
} rpEnt_t;

static rpEnt_t    s_ents[RP_MAX_ENTS];
static rpServer_t s_server;
static rpLearn_t  s_learn;
static rpLead_t   s_lead;
static byte       s_isWeapon[MAX_MODELS]; // 0 unknown, 1 weapon, 2 not

static rpClickLead_t s_clickLead;
static qboolean      s_leadDirty;

// legs animation classes, cached per (model, anim)
#define RP_ANIM_BITS  12
#define RP_ANIM_CACHE (1u << RP_ANIM_BITS)
static uint32_t s_animKey[RP_ANIM_CACHE];
static rpAnim_t s_animVal[RP_ANIM_CACHE];

static snapshot_t s_snap;           // the snapshot being read (too big for the stack)
static int        s_lastSnapNum;    // last snapshot number read
static int        s_lastServerTime; // only newer snapshots are used, so rewinds are skipped
static int        s_latestTime;     // the newest snapshot's server time
static qboolean   s_readGap;        // snapshots went unread (prediction off): the histories are stale

// per frame (CG_RP_BeginFrame): only a snapshot changes them
static qboolean s_frameActive;
static float    s_frameLead;
static int      s_place; // cg_remotePredictionPlace

void CG_RP_RegisterCvars(void)
{
    cg_remotePrediction = cgi.Cvar_Get("cg_remotePrediction", "1", CVAR_ARCHIVE);
    // the most ping compensated for, ms (0: all of it); the rest of the lead, the
    // interpolation buffer and the wait for the server frame, is always in
    cg_remotePredictionMaxLead = cgi.Cvar_Get("cg_remotePredictionMaxLead", "0", CVAR_ARCHIVE);
    // run a player whose commands reach the server late further ahead, by half
    // their backlog (0: the lead only)
    cg_remotePredictionPush = cgi.Cvar_Get("cg_remotePredictionPush", "1", CVAR_ARCHIVE);
    // a new snapshot's correction fades out: a third of it left after that many ms (0: none)
    cg_remotePredictionSmooth = cgi.Cvar_Get("cg_remotePredictionSmooth", "15", CVAR_ARCHIVE);
    // Added: pose the player for the same time as the position (their lean,
    // crossblends such as crouching, and how far into its animations)
    cg_remotePredictionPose = cgi.Cvar_Get("cg_remotePredictionPose", "1", CVAR_ARCHIVE);
    // Added: place the predicted move in the map as bg_pmove moves a player
    // (CG_RP_Slide, CG_RP_WalkPiece and CG_RP_Place say what changes). 0: the
    // placement from before, kept as a way back
    cg_remotePredictionPlace = cgi.Cvar_Get("cg_remotePredictionPlace", "1", CVAR_ARCHIVE);
    cl_movesubgrid = cgi.Cvar_Get("cl_movesubgrid", "1", 0);
}

static void CG_RP_ResetHistory(void)
{
    memset(s_ents, 0, sizeof(s_ents));
    RP_LeadReset(&s_lead);
    RP_ClickReset(&s_clickLead);
    s_leadDirty = qtrue;
}

void CG_RP_Init(void)
{
    const int fps = atoi(Info_ValueForKey(CG_ConfigString(CS_SERVERINFO), "sv_fps"));

    CG_RP_ResetHistory();
    memset(s_isWeapon, 0, sizeof(s_isWeapon));
    memset(s_animKey, 0, sizeof(s_animKey));
    RP_LearnReset(&s_learn);
    s_server.oldCmdScale = 0;
    s_server.frameMsec   = fps > 0 ? 1000 / fps : 50;

    s_lastSnapNum    = 0;
    s_lastServerTime = 0;
    s_latestTime     = 0;
    s_readGap        = qfalse;
    s_frameActive    = qfalse;
    s_frameLead      = -1;
}

void CG_RP_ServerRestart(void)
{
    CG_RP_Init();
    // Resume at the transition snapshot, never at earlier entries in the ring.
    s_lastSnapNum = cgs.processedSnapshotNum - 1;
    s_lastServerTime = -1;
}

/*
==================
Feeding the model
==================
*/

// the serverTime of our first command after commandTime: with commandTime it
// brackets when our commands reach the server
static int CG_RP_NextCmdTime(int commandTime)
{
    usercmd_t cmd;
    const int cur  = cgi.GetCurrentCmdNumber();
    int       next = -1;

    for (int i = 0; i < CMD_BACKUP - 1; i++) {
        if (!cgi.GetUserCmd(cur - i, &cmd) || cmd.serverTime <= commandTime) {
            break;
        }
        next = cmd.serverTime;
    }
    return next;
}

void CG_RP_ModelChanged(int index)
{
    // A model slot can be reused. Clear the probe table on removal, not on
    // initial registration. Removing individual keys would leave holes.
    if (cgs.model_draw[index]) {
        memset(s_animKey, 0, sizeof(s_animKey));
        // A numeric animation slot can mean something else on the new model.
        for (rpEnt_t& ent : s_ents) {
            if (ent.modelindex == index) {
                memset(&ent, 0, sizeof(ent));
            }
        }
    }
    s_isWeapon[index]       = 0;
    s_learn.runCount[index] = 0;
}

static void CG_RP_Anim(int modelindex, int anim, rpAnim_t *out)
{
    if (modelindex <= 0 || modelindex >= MAX_MODELS || (unsigned)anim > 0xffffu || !cgs.model_draw[modelindex]) {
        RP_ClassifyAnim(NULL, out);
        return;
    }

    // The high bits of the product mix in both the model and animation.
    const uint32_t key  = ((uint32_t)modelindex << 16) | (uint32_t)anim;
    uint32_t       slot = (key * 2654435761u) >> (32 - RP_ANIM_BITS);

    for (int i = 0; i < 8; i++, slot = (slot + 1) & (RP_ANIM_CACHE - 1)) {
        if (s_animKey[slot] == key) {
            *out = s_animVal[slot];
            return;
        }
        if (!s_animKey[slot] || i == 7) {
            break; // replace inside the range we search
        }
    }
    dtiki_t *tiki = cgi.R_Model_GetHandle(cgs.model_draw[modelindex]);
    const char *name = tiki && anim < cgi.TIKI_NumAnims(tiki) ? cgi.Anim_NameForNum(tiki, anim) : NULL;
    RP_ClassifyAnim(name, out);
    if (name && *name) {
        s_animKey[slot] = key;
        s_animVal[slot] = *out;
    }
}

// the legs slot (frameInfo 0 or 1) holding the newest animation (RP_NewestLegs)
static int CG_RP_LegsSlot(rpEnt_t *e, const entityState_t *es)
{
    const int   index[2]  = {es->frameInfo[0].index, es->frameInfo[1].index};
    const float weight[2] = {es->frameInfo[0].weight, es->frameInfo[1].weight};
    const int   slot      = RP_NewestLegs(index, weight, e->haveLegs ? e->legs : NULL, e->legsW, e->legsSlot);

    e->legs[0]  = index[0];
    e->legs[1]  = index[1];
    e->legsW[0] = weight[0];
    e->legsW[1] = weight[1];
    e->legsSlot = slot;
    e->haveLegs = 1;
    return slot;
}

// First matching attachment per player, in the client's snapshot order.
static void CG_RP_Weapons(const snapshot_t *snap, int weapons[RP_MAX_ENTS])
{
    for (int i = 0; i < snap->numEntities; i++) {
        const entityState_t *c = &snap->entities[i];
        const int            m = c->modelindex;

        if ((unsigned)c->parent >= RP_MAX_ENTS || weapons[c->parent] || m <= 0 || m >= MAX_MODELS) {
            continue;
        }
        if (!s_isWeapon[m]) {
            s_isWeapon[m] = !Q_stricmpn(CG_ConfigString(CS_MODELS + m), "models/weapons/", 15) ? 1 : 2;
        }
        if (s_isWeapon[m] == 1) {
            weapons[c->parent] = m;
        }
    }
}

/*
==================
The lagometer's error
==================
*/

// where a player was drawn for the server frame serverTime, NULL if not
static const rpDrawn_t *CG_RP_DrawnAt(const rpEnt_t *e, int serverTime)
{
    for (int i = 0; i < e->drawnCount; i++) {
        const rpDrawn_t *d = &e->drawn[(e->drawnHead - i + RP_DRAWN) % RP_DRAWN];

        if (d->serverTime == serverTime) {
            return d;
        }
    }
    return NULL;
}

// an enemy: anyone else, but a teammate in a team game
static qboolean CG_RP_Enemy(const entityState_t *es, const snapshot_t *snap)
{
    const int team = snap->ps.stats[STAT_TEAM];

    if (cgs.gametype < GT_TEAM) {
        return qtrue;
    }
    return !((team == TEAM_ALLIES && (es->eFlags & EF_ALLIES)) || (team == TEAM_AXIS && (es->eFlags & EF_AXIS)));
}

// a player drawn there is in view: in front, nothing of the world between
static qboolean CG_RP_InView(const vec3_t origin)
{
    vec3_t  chest, d;
    trace_t tr;

    VectorCopy(origin, chest);
    chest[2] += 40;
    VectorSubtract(chest, cg.refdef.vieworg, d);
    if (DotProduct(d, cg.refdef.viewaxis[0]) <= 0) {
        return qfalse;
    }
    CG_Trace(&tr, cg.refdef.vieworg, vec3_origin, vec3_origin, chest, ENTITYNUM_NONE, CONTENTS_SOLID, qfalse, qfalse, "CG_RP_InView");
    return tr.fraction == 1.0f ? qtrue : qfalse;
}

/*
 * For the lagometer: how far across the ground from where this snapshot has
 * them we drew each enemy in view for its server frame, their average and the
 * worst. Not one whose own commands put them off: between the update the
 * prediction started from and this one the server ran a frame's worth or more
 * less of their commands than time went by (it held them still) or more (their
 * late ones landed at once).
 */
static void CG_RP_Measure(const snapshot_t *snap)
{
    float sum = 0.0f, worst = 0.0f;
    int   players = 0;

    for (int i = 0; i < snap->numEntities; i++) {
        const entityState_t *es = &snap->entities[i];
        const rpDrawn_t     *d;
        float                dx, dy, error;

        if (es->eType != ET_PLAYER || es->number < 0 || es->number >= RP_MAX_ENTS || es->number == snap->ps.clientNum
            || (es->eFlags & EF_DEAD) || !CG_RP_Enemy(es, snap)) {
            continue;
        }
        d = CG_RP_DrawnAt(&s_ents[es->number], snap->serverTime);
        if (!d || !CG_RP_InView(d->origin)) {
            continue;
        }
        if (es->pos.trTime && d->fromTrTime) {
            const int cmdSpan = es->pos.trTime - d->fromTrTime, srvSpan = snap->serverTime - d->fromTime;

            if (abs(cmdSpan - srvSpan) >= s_server.frameMsec) {
                continue;
            }
        }
        dx    = d->origin[0] - es->netorigin[0];
        dy    = d->origin[1] - es->netorigin[1];
        error = sqrtf(dx * dx + dy * dy);
        sum += error;
        worst = Q_max(worst, error);
        players++;
    }
    cgi.Lagometer_Prediction(snap->serverTime, s_frameLead, players, players ? sum / players : 0.0f, worst);
}

// the pose in a snapshot, kept with the one before
static void CG_RP_IngestPose(rpEnt_t *e, const entityState_t *es, int serverTime, int reset)
{
    rpPose_t *p;

    if (reset) {
        e->poseCount = 0;
    }
    e->pose[1]   = e->pose[0];
    e->poseCount = Q_min(e->poseCount + 1, 2);
    p            = &e->pose[0];
    p->serverTime   = serverTime;
    p->actionWeight = es->actionWeight;
    for (int i = 0; i < RP_POSE_SLOTS; i++) {
        p->slot[i].index  = es->frameInfo[i].index;
        p->slot[i].time   = es->frameInfo[i].time;
        p->slot[i].weight = es->frameInfo[i].weight;
    }
    for (int i = 0; i < NUM_BONE_CONTROLLERS; i++) {
        p->roll[i] = es->bone_tag[i] >= 0 ? AngleNormalize180(es->bone_angles[i][ROLL]) : 0;
    }
}

static void CG_RP_Ingest(const snapshot_t *snap)
{
    int weapons[RP_MAX_ENTS] = {};

    // our own lead: which of our commands this snapshot had run
    if (snap->ps.clientNum == cg.clientNum) {
        RP_LeadPush(&s_lead, snap->serverTime, snap->ps.commandTime, CG_RP_NextCmdTime(snap->ps.commandTime));
        s_clickLead.frameMsec = s_server.frameMsec;
        RP_ClickAck(&s_clickLead, snap->serverTime, snap->ps.commandTime);
        s_leadDirty = qtrue;
    }

    CG_RP_Weapons(snap, weapons);
    for (int i = 0; i < snap->numEntities; i++) {
        const entityState_t *es = &snap->entities[i];
        rpEnt_t             *e;
        rpObs_t              o;
        int                  weapon, steady;
        float                speed;

        if (es->eType != ET_PLAYER || es->number < 0 || es->number >= RP_MAX_ENTS) {
            continue;
        }
        e = &s_ents[es->number];
        // A player can switch between two already registered models. Their
        // animation indices and any fades belong to the old model.
        const bool changedModel = es->modelindex != e->modelindex;
        if (changedModel && e->haveLegs) {
            memset(e, 0, sizeof(*e));
        }
        memset(&o, 0, sizeof(o));
        CG_RP_Anim(es->modelindex, es->frameInfo[CG_RP_LegsSlot(e, es)].index, &o.legs);
        o.serverTime  = snap->serverTime;
        o.trTime      = es->pos.trTime;
        o.yaw         = es->netangles[YAW];
        o.teleportBit = es->eFlags & EF_TELEPORT_BIT;
        VectorCopy(es->netorigin, o.origin);
        VectorCopy(es->pos.trDelta, o.velocity);

        weapon     = weapons[es->number];
        o.runSpeed = RP_LearnRunSpeed(&s_learn, weapon);
        if (!o.runSpeed) {
            // the stock run speed with an SMG until the server shows its own
            o.runSpeed = cg_target_game >= TG_MOHTA ? 302 : 264;
        }
        e->usable = !(es->eFlags & (EF_DEAD | EF_CLIMBWALL | EF_PLAYER_ARTILLERY)) && es->solid && o.legs.cls != RPL_DEAD;
        if (e->usable) {
            vec3_t waist;

            VectorCopy(es->netorigin, waist);
            waist[2] += 32;
            if (CG_PointContents(waist, -1) & MASK_WATER) {
                e->usable = 0;
            }
        }
        o.reset = !e->usable || changedModel;

        // a steady speed teaches the server's run speeds and PM_CmdScale
        speed  = sqrtf(o.velocity[0] * o.velocity[0] + o.velocity[1] * o.velocity[1]);
        steady = e->lastServerTime == snap->serverTime - s_server.frameMsec
              && fabsf(o.velocity[0] - e->prevVel[0]) < 0.5f && fabsf(o.velocity[1] - e->prevVel[1]) < 0.5f;
        if (steady && e->usable) {
            RP_LearnObserve(&s_learn, &s_server, weapon, &o.legs, speed);
        }

        RP_Ingest(&e->rp, &o, &s_server);
        CG_RP_IngestPose(e, es, snap->serverTime, o.reset);
        if (o.reset) {
            memset(&e->rhythm, 0, sizeof(e->rhythm));
        } else {
            RP_RhythmObserve(&e->rhythm, snap->serverTime, &o.legs);
        }
        e->lastServerTime = snap->serverTime;
        e->prevVel[0]     = o.velocity[0];
        e->prevVel[1]     = o.velocity[1];
        e->modelindex     = es->modelindex;
        IntegerToBoundingBox(es->solid, e->mins, e->maxs);
    }

    if (s_frameActive && cg_lagometer->integer) {
        CG_RP_Measure(snap);
    }
}

/*
==================
Drawing
==================
*/

// how far ahead of cg.time to draw, in server time; -1 when unknown
static float CG_RP_Lead(void)
{
    static float estimate;
    const int    max = cg_remotePredictionMaxLead->integer;

    // Only acknowledgements and resets change the samples. Ping and the cap
    // can change every frame, so cache the estimate before applying either.
    if (s_leadDirty) {
        estimate = RP_ClickMean(&s_clickLead);
        if (estimate < 0) {
            estimate = RP_LeadMean(&s_lead, s_server.frameMsec);
        }
        s_leadDirty = qfalse;
    }
    float lead = estimate;

    if (lead < 0) {
        // until our commands have been acked a few times: the snapshot round trip,
        // the client clock running behind snapshots, and half a frame
        lead = cg.snap->ping + 55 + 0.5f * s_server.frameMsec;
    }
    // cg_remotePredictionMaxLead: compensate at most that much ping. The rest of
    // the lead stays, so 60 at 82 ms ping leads as a 60 ms ping needs
    if (max > 0 && cg.snap->ping > max) {
        lead = Q_max(0.0f, lead - (cg.snap->ping - max));
    }
    return lead;
}

// the most the push for a player's late commands may add to the lead (ms): 0
// with cg_remotePredictionPush off, else the ping compensation
// cg_remotePredictionMaxLead leaves unused; -1 no limit
static int CG_RP_MaxPush(void)
{
    const int max = cg_remotePredictionMaxLead->integer;

    if (!cg_remotePredictionPush->integer) {
        return 0;
    }
    if (max <= 0) {
        return -1;
    }
    return cg.snap->ping < max ? max - cg.snap->ping : 0;
}

// a box move that slides along what it hits, as PM_SlideMove does (up to three
// surfaces); the share of the move made, -1 when it starts stuck
//
// Added, with cg_remotePredictionPlace. bg_pmove moves a player
// as a capsule (every one of its traces asks for the cylinder); a box of the
// same size stands a unit and more higher on any slope and is in the floor
// where the server has the player, so on a ramp the move started stuck or
// touching. And three things PM_SlideMove does that this slide did not: a
// plane too steep to walk on is a wall (the slide doesn't climb it); the move
// is clipped a hair off the plane (OVERCLIP); a plane met again is left by a
// nudge. Without the last two a move that starts touching a plane and runs
// along it got all the way or nowhere, by the trace's rounding, from one
// millisecond of the target time to the next. Four surfaces, as PM_SlideMove.
static float CG_RP_Slide(rpEnt_t *e, const vec3_t from, const vec3_t move, int number, vec3_t out)
{
    trace_t   tr;
    vec3_t    start, left, end, last;
    float     made = 0, total = VectorLength(move);
    int       haveLast = 0;
    const int bumps    = s_place ? 4 : 3;

    VectorCopy(from, start);
    VectorCopy(move, left);
    VectorCopy(from, out);
    for (int bump = 0; bump < bumps; bump++) {
        float into;

        VectorAdd(start, left, end);
        CG_Trace(&tr, start, e->mins, e->maxs, end, number, MASK_PLAYERSOLID, s_place ? qtrue : qfalse, qfalse, "CG_RP_Slide");
        if (tr.startsolid || tr.allsolid) {
            if (s_place && bump) {
                // (the share, as everywhere else: this returned the distance, so a
                // slide that ended in a crease of the terrain counted as not blocked)
                break;
            }
            return bump ? made : -1;
        }
        VectorCopy(tr.endpos, out);
        made += VectorLength(left) * tr.fraction;
        if (tr.fraction == 1.0f) {
            break;
        }
        VectorCopy(tr.endpos, start);
        VectorScale(left, 1.0f - tr.fraction, left);
        if (s_place) {
            if (tr.plane.normal[2] < RP_WALK_NORMAL && tr.plane.normal[2] > 0 && DotProduct(tr.plane.normal, left) <= 0) {
                tr.plane.normal[2] = 0;
                VectorNormalize(tr.plane.normal);
            }
            if (haveLast && DotProduct(tr.plane.normal, last) > 0.99f) {
                VectorMA(left, RP_NUDGE, tr.plane.normal, left);
                continue;
            }
            VectorCopy(tr.plane.normal, last);
            haveLast = 1;
        }
        into = DotProduct(left, tr.plane.normal);
        if (into < 0) {
            if (s_place) {
                into *= RP_OVERCLIP;
            }
            VectorMA(left, -into, tr.plane.normal, left);
        }
    }
    return total > 0 ? made / total : 1;
}

// Added (cg_remotePredictionPlace): down from there to the floor, at most a step
// under floorZ. A slide can end touching what it slid along, and a trace from
// there starts in it: then from a unit higher, as PM_CorrectAllSolid looks around
static void CG_RP_Settle(rpEnt_t *e, const vec3_t from, float floorZ, int number, trace_t *tr)
{
    vec3_t start, end;

    VectorCopy(from, start);
    VectorCopy(from, end);
    end[2] = floorZ - RP_STEPSIZE - 2;
    CG_Trace(tr, start, e->mins, e->maxs, end, number, MASK_PLAYERSOLID, qtrue, qfalse, "CG_RP_Settle");
    if (tr->startsolid || tr->allsolid) {
        start[2] += 1;
        CG_Trace(tr, start, e->mins, e->maxs, end, number, MASK_PLAYERSOLID, qtrue, qfalse, "CG_RP_Settle");
    }
}

// one piece of a walk on the ground, as PM_StepSlideMove: slide a unit above
// the floor, a step higher if that gets further, then settle on the floor at
// most a step below. 1: on the floor; 0: the floor dropped away there, the
// height is kept; -1: stuck, or the floor there too steep to walk on (a
// player is stopped at its foot), pos unchanged
//
// Added, with cg_remotePredictionPlace. -1 ended the walk: all
// of the move past the piece before was dropped, and which piece met such a
// spot changed with the move's length, so the player was drawn at a half or a
// third of the move in one millisecond and at all of it in the next. Now, as
// PM_StepSlideMove: the step up counts only if it lands on ground that can be
// walked on, else the slide without it stands (a steep bank stops the player
// at its foot, where that slide ends); and a piece that ends on steep ground
// (the foot of a leaning brush the lifted slide overhangs, a steep way down)
// is kept, at the height it had or the lower one found, and the walk goes on.
// -1 only when the piece starts stuck.
static int CG_RP_WalkPiece(rpEnt_t *e, vec3_t pos, const vec3_t move, int number)
{
    trace_t tr;
    vec3_t  start, end, a, b;
    float   fa;
    int     settled = 0;

    VectorCopy(pos, start);
    start[2] += 1;
    fa = CG_RP_Slide(e, start, move, number, a);
    if (fa < 0) {
        return -1;
    }
    if (fa < 0.999f) {
        start[2] += RP_STEPSIZE;
        if (CG_RP_Slide(e, start, move, number, b) > fa) {
            if (s_place) {
                CG_RP_Settle(e, b, pos[2], number, &tr);
                if (!tr.startsolid && !tr.allsolid && (tr.fraction == 1.0f || tr.plane.normal[2] >= RP_WALK_NORMAL)) {
                    VectorCopy(b, a);
                    settled = 1;
                }
            } else {
                VectorCopy(b, a);
            }
        }
    }
    if (s_place) {
        if (!settled) {
            CG_RP_Settle(e, a, pos[2], number, &tr);
        }
    } else {
        VectorCopy(a, end);
        end[2] = pos[2] - RP_STEPSIZE - 2;
        CG_Trace(&tr, a, e->mins, e->maxs, end, number, MASK_PLAYERSOLID, qfalse, qfalse, "CG_RP_WalkPiece");
    }
    if (s_place) {
        pos[0] = a[0];
        pos[1] = a[1];
        if (tr.startsolid || tr.allsolid) {
            return 1; // the slide got here: the height is kept
        }
        if (tr.fraction == 1.0f) {
            return 0;
        }
        if (tr.plane.normal[2] >= RP_WALK_NORMAL || tr.endpos[2] < pos[2]) {
            pos[2] = tr.endpos[2];
        }
        return 1;
    }
    if (tr.startsolid || tr.allsolid || (tr.fraction < 1.0f && tr.plane.normal[2] < RP_WALK_NORMAL)) {
        return -1;
    }
    pos[0] = a[0];
    pos[1] = a[1];
    if (tr.fraction == 1.0f) {
        return 0;
    }
    pos[2] = tr.endpos[2];
    return 1;
}

// from the player's server position toward the prediction: slides along walls,
// steps up stairs when blocked, and settles on the floor (or follows gravity
// in the air). floorAhead: the floor RP_EASE_MSEC further on, for the ease.
static void CG_RP_Place(rpEnt_t *e, const rpRecord_t *r, const float d[2], float horizon, int number, vec3_t out, float *floorAhead)
{
    trace_t tr;
    vec3_t  start, end, move, stepped;
    float   f;

    // sideways, a unit above the ground
    VectorCopy(r->obs.origin, start);
    start[2] += 1;
    VectorSet(move, d[0], d[1], 0);
    if (s_place && r->air) {
        // Added (cg_remotePredictionPlace): in the air, first straight to where
        // the coast ends. Sideways at the starting height and then down, as
        // below, a falling player's head met an overhang they pass under
        const float g  = cg.snap->ps.gravity > 0 ? (float)cg.snap->ps.gravity : 800.0f;
        const float t  = (r->jumpIn ? Q_max(0.0f, horizon - (float)r->jumpIn) : horizon) * 0.001f;
        const float vz = r->obs.velocity[2] + (r->jumpIn ? sqrtf(2.0f * g * RP_JUMP_HEIGHT) : 0.0f);

        VectorAdd(start, move, end);
        end[2] = r->obs.origin[2] + vz * t - 0.5f * g * t * t;
        CG_Trace(&tr, start, e->mins, e->maxs, end, number, MASK_PLAYERSOLID, qtrue, qfalse, "CG_RP_Place");
        if (!tr.startsolid && !tr.allsolid && tr.fraction == 1.0f) {
            VectorCopy(end, out);
            *floorAhead = out[2];
            return;
        }
    }
    f = CG_RP_Slide(e, start, move, number, out);
    if (f < 0) {
        // the box already touches something here: don't second-guess the prediction
        VectorAdd(start, move, out);
    } else if (f < 0.999f && r->air) {
        // blocked: a stair step up may get further
        start[2] += RP_STEPSIZE;
        if (CG_RP_Slide(e, start, move, number, stepped) > f) {
            VectorCopy(stepped, out);
        }
    }

    if (r->air) {
        // a coast under gravity
        const float g  = cg.snap->ps.gravity > 0 ? (float)cg.snap->ps.gravity : 800.0f;
        float       t  = horizon * 0.001f;
        float       vz = r->obs.velocity[2];

        // Changed: a takeoff animation tells of the jump before it has its
        // speed (remote_predict.h, RP_JUMP_DELAY): the player stays down until
        // then and goes up as the jump will. Before, they were drawn on the
        // ground until the next snapshot, up to 40 units under the server's.
        if (r->jumpIn) {
            t  = Q_max(0.0f, horizon - (float)r->jumpIn) * 0.001f;
            vz += sqrtf(2.0f * g * RP_JUMP_HEIGHT); // Player::Jump adds it
        }
        VectorCopy(out, start);
        VectorCopy(out, end);
        end[2] = r->obs.origin[2] + vz * t - 0.5f * g * t * t;
        CG_Trace(&tr, start, e->mins, e->maxs, end, number, MASK_PLAYERSOLID, s_place ? qtrue : qfalse, qfalse, "CG_RP_Place");
        if (tr.startsolid || tr.allsolid) {
            // Changed: the box can't be traced from here. On sloping terrain
            // it counts as in the ground for the first frames of a jump, and
            // the player was drawn at the server height all the way up, 20
            // units and more under the jump (mohdm2's open ground). On the way
            // up nothing but a ceiling is in the way: the jump's height. On
            // the way down the server height, as before.
            out[2] = Q_max(end[2], r->obs.origin[2]);
        } else {
            out[2] = tr.endpos[2];
        }
        *floorAhead = out[2];
        return;
    }

    // Changed: on the ground, unless it is level, walk the move in pieces of
    // RP_FLOORSTEP, each a step-slide as bg_pmove's (CG_RP_WalkPiece). A
    // staircase is followed all the way up and down: one slide stopped at the
    // first riser more than a step above the server height (past about 110 ms
    // up these stairs, then the player jumped ahead at the next snapshot), and
    // one trace 20 units down lost the floor past about 120 ms going down and
    // kept the player in the air. A real ledge still stops the floor: the
    // height is kept there, the next snapshot shows the fall.
    if (f >= 0.999f) {
        // not blocked: level ground the quick way, the floor right at the server height
        VectorCopy(out, end);
        end[2] = r->obs.origin[2] - RP_STEPSIZE - 2;
        CG_Trace(&tr, out, e->mins, e->maxs, end, number, MASK_PLAYERSOLID, s_place ? qtrue : qfalse, qfalse, "CG_RP_Place");
        if (!tr.startsolid && !tr.allsolid && tr.fraction < 1.0f && fabsf(tr.endpos[2] - r->obs.origin[2]) < 0.25f) {
            out[2] = tr.endpos[2];
            goto ahead;
        }
    }
    {
        const float dist   = sqrtf(d[0] * d[0] + d[1] * d[1]);
        int         n      = (int)ceilf(dist / RP_FLOORSTEP);
        int         onFloor = 1, res = 1;
        float       left    = dist;
        vec3_t      pos, piece;

        if (n < 1) {
            n = 1;
        } else if (n > RP_FLOORMAX) {
            n = RP_FLOORMAX;
        }
        VectorCopy(r->obs.origin, pos);
        VectorSet(piece, d[0] / n, d[1] / n, 0);
        for (int i = 0; i < n; i++) {
            if (s_place) {
                // Added (cg_remotePredictionPlace): pieces of RP_FLOORSTEP and the
                // rest last, not n equal ones. A longer move then adds to the last
                // piece and leaves the ones before as they were; with equal pieces
                // every one of them changed, and near a wall the place jumped each
                // time the move passed a multiple of RP_FLOORSTEP
                const float len = (i == n - 1 || left < RP_FLOORSTEP) ? left : (float)RP_FLOORSTEP;

                VectorSet(piece, dist > 0 ? d[0] / dist * len : 0, dist > 0 ? d[1] / dist * len : 0, 0);
                left -= len;
            }
            if (onFloor) {
                res = CG_RP_WalkPiece(e, pos, piece, number);
            } else {
                // off a ledge: on sideways at the kept height
                vec3_t a;

                VectorCopy(pos, start);
                res = CG_RP_Slide(e, start, piece, number, a) < 0 ? -1 : 0;
                if (!res) {
                    pos[0] = a[0];
                    pos[1] = a[1];
                }
            }
            if (res < 0) {
                break;
            }
            if (!res) {
                onFloor = 0;
            }
        }
        if (res < 0 && VectorCompare(pos, r->obs.origin)) {
            // stuck from the start: as before, the slide's spot and the floor under it
            VectorCopy(out, end);
            end[2] = r->obs.origin[2] - RP_STEPSIZE - 2;
            CG_Trace(&tr, out, e->mins, e->maxs, end, number, MASK_PLAYERSOLID, s_place ? qtrue : qfalse, qfalse, "CG_RP_Place");
            out[2]      = (tr.startsolid || tr.allsolid || tr.fraction == 1.0f) ? r->obs.origin[2] : tr.endpos[2];
            *floorAhead = out[2];
            return;
        }
        VectorCopy(pos, out);
        if (!onFloor) {
            *floorAhead = out[2];
            return;
        }
    }

ahead:
    // the floor RP_EASE_MSEC further on: the drawn height eases toward it,
    // which takes about that long, so it doesn't trail. Changed: not for a
    // player who doesn't move, for whom it is the floor here, just found (two
    // box traces a frame saved for each player standing still). Not the
    // server's position with no trace at all: netorigin comes in quarter
    // units, and the trace finds the height they stand at
    *floorAhead = out[2];
    if (horizon > 1.0f && (d[0] != 0.0f || d[1] != 0.0f)) {
        vec3_t pos, piece;

        VectorCopy(out, pos);
        VectorSet(piece, d[0] * (RP_EASE_MSEC / horizon), d[1] * (RP_EASE_MSEC / horizon), 0);
        if (CG_RP_WalkPiece(e, pos, piece, number) > 0) {
            *floorAhead = pos[2];
        }
    }
}

// where we drew a player this frame, kept under the server frame its target
// time (cg.time + lead) is nearest, if nearer than before
static void CG_RP_RecordDrawn(rpEnt_t *e, const vec3_t pos, const rpRecord_t *r, float lead)
{
    const int    fm     = s_server.frameMsec > 0 ? s_server.frameMsec : 50;
    const double target = (double)cg.time + lead; // (CG_RP_UpdateEntity says why double)
    const int    phase  = ((s_latestTime % fm) + fm) % fm; // server frames needn't start at 0
    const int    frame  = (int)floor((target - phase) / fm + 0.5) * fm + phase;
    const float  dist   = (float)fabs(target - frame);
    rpDrawn_t  *d      = &e->drawn[e->drawnHead];

    if (e->drawnCount && d->serverTime == frame) {
        if (dist >= d->dist) {
            return;
        }
    } else if (e->drawnCount && frame < d->serverTime) {
        // the lead fell: that frame is already kept
        return;
    } else {
        e->drawnHead = (e->drawnHead + 1) % RP_DRAWN;
        d            = &e->drawn[e->drawnHead];
        e->drawnCount = Q_min(e->drawnCount + 1, RP_DRAWN);
    }
    d->serverTime = frame;
    d->dist       = dist;
    VectorCopy(pos, d->origin);
    d->fromTime   = r->obs.serverTime;
    d->fromTrTime = r->obs.trTime;
}



void CG_RP_UpdateEntity(centity_t *cent)
{
    const entityState_t *es = &cent->currentState;
    const rpRecord_t    *r;
    rpEnt_t             *e;
    float                d[2], horizon, f, floorAhead;
    vec3_t               pos;

    VectorCopy(cent->lerpOrigin, cent->netLerpOrigin);
    if (es->eType != ET_PLAYER || es->number < 0 || es->number >= RP_MAX_ENTS || es->number == cg.snap->ps.clientNum) {
        return;
    }
    e = &s_ents[es->number];
    r = RP_Newest(&e->rp);
    // Changed: the target time in double. cg.time is the server's clock, which
    // runs from the server's start, not the map's: cg.time + s_frameLead was a
    // float, which past 2^24 ms (4.7 hours up) holds no millisecond, and the
    // players were drawn at times rounded to 2 ms, then 8 a day up, 16 at three
    // Prediction can read a new model before interpolation switches to it.
    if (!s_frameActive || !e->usable || !r || e->modelindex != es->modelindex
        || e->lastServerTime < s_latestTime || s_frameLead < 0
        || !RP_Predict(&e->rp, &s_server, (double)cg.time + s_frameLead, CG_RP_MaxPush(), d, &horizon)) {
        e->shownValid = 0;
        return;
    }

    CG_RP_Place(e, r, d, horizon, es->number, pos, &floorAhead);
    e->frameTime    = cg.time;
    e->frameHorizon = horizon;

    // Changed: on the ground, ease the height onto a new step rather than
    // jumping a step in one frame (stock draws a smooth ramp between
    // snapshots). In the air, on landing and after a jump too big for a
    // staircase (a respawn or teleport) it snaps.
    if (!r->air && !e->wasAir && e->shownValid && fabsf(floorAhead - e->easedZ) <= 2 * RP_STEPSIZE) {
        e->easedZ += (floorAhead - e->easedZ) * (1.0f - expf(-cg.frametime / RP_EASE_MSEC));
        pos[2] = e->easedZ;
    } else {
        e->easedZ = pos[2];
    }
    e->wasAir = r->air;

    // a new snapshot moves the prediction: fade the jump out instead of popping
    if (e->shownValid && e->shownFrom != r->obs.serverTime) {
        vec3_t last;

        VectorSubtract(e->shown, e->shownPrev, last);
        VectorAdd(e->shown, last, last); // where we would have drawn it now
        VectorSubtract(last, pos, e->offset);
        if (VectorLength(e->offset) > 64) {
            VectorClear(e->offset); // a respawn or teleport: no fade
        }
    } else if (!e->shownValid) {
        VectorClear(e->offset);
    }
    f = cg_remotePredictionSmooth->value > 0 ? expf(-cg.frametime / cg_remotePredictionSmooth->value) : 0.0f;
    VectorScale(e->offset, f, e->offset);
    VectorAdd(pos, e->offset, pos);

    VectorCopy(e->shownValid ? e->shown : pos, e->shownPrev);
    VectorCopy(pos, e->shown);
    e->shownValid = 1;
    e->shownFrom  = r->obs.serverTime;
    VectorCopy(pos, cent->lerpOrigin);
    if (cg_lagometer->integer) {
        CG_RP_RecordDrawn(e, pos, r, s_frameLead);
    }
}

/*
 * Added: the pose for the time the position is drawn for. The server judges a
 * shot on the bones as it has them on that frame, and stock draws the pose of
 * cg.time, a lead behind the drawn position: a head that leans out, ducks or
 * comes up was drawn where it had been. Each part runs on from the newest
 * snapshot by the server's own rule (remote_predict.cpp):
 *  - the lean, by bg_pmove's lean with the key it shows held or let go;
 *  - a crossblend (crouching, standing up, starting to run) at the speed the
 *    last server frame moved it;
 *  - how far into each animation, at the server's clock.
 *
 * Not while the legs change direction (RP_LegsTurning: two runs or walks of
 * different directions crossblending): then the legs' two slots stay as stock
 * has them, at cg.time. A change of direction can't be seen for about the lead
 * after the key, so until it is, and while the drawn position then catches up,
 * the player is drawn on the side they came from. In the run animations the
 * head sits a few units to one side, away from the way the legs run: legs a
 * lead old put the head nearer the side the player has really gone to, and
 * legs posed for the position's time take that away again. Starting and
 * stopping (an idle with a run) is not a change of direction: there the
 * predicted legs are the better ones.
 *
 * Nor while the next change of direction is due and could not be seen yet
 * (RP_RhythmDue): a player who ran one way for 300 ms and then switched is
 * dodging, and is taken to switch again after as long. From the moment that
 * hold is up until a switch made then would have shown in a snapshot (the time
 * the pose is drawn ahead, and a server frame), a run alone keeps stock's legs
 * too; a player who holds on past that gets the predicted legs back.
 *
 * What a new snapshot changes fades in over RP_POSE_FADE_MSEC: the weights,
 * the lean, the legs' time when they go to stock's time or come back from it,
 * and an animation the server replaced in its slot, which goes out in a spare
 * slot while the new one comes in (without that, a crossblend the server cut
 * short stepped the head in one frame).
 * Only the copy that is drawn is posed: the animations' sounds and effects
 * keep stock's timing. The caller must force the pose (cgi.ForceUpdatePose):
 * the footstep checks may have posed the skeleton for this frame from stock's.
 * What else reads the drawn skeleton (the shadow's feet, the eye tag, the
 * team icon) comes after. qfalse: draw model as it is.
 */
qboolean CG_RP_PoseModel(centity_t *cent, const refEntity_t *model, refEntity_t *posed)
{
    const entityState_t *es = &cent->currentState;
    const rpPose_t      *n, *p;
    rpEnt_t             *e;
    rpAnim_t             legs[2];
    float                v[RPV_COUNT], times[RP_POSE_SLOTS], ahead, horizon, f, lean, leanNow;
    int                  anim[RP_POSE_SLOTS], numAnims, turning, leaning;

    if (es->number < 0 || es->number >= RP_MAX_ENTS || !model->tiki) {
        return qfalse;
    }
    e = &s_ents[es->number];
    if (!cg_remotePredictionPose->integer || e->frameTime != cg.time || !e->shownValid || !e->poseCount
        || e->pose[0].serverTime != e->lastServerTime) {
        e->poseValid = 0;
        return qfalse;
    }
    n = &e->pose[0];
    p = e->poseCount > 1 && n->serverTime - e->pose[1].serverTime == s_server.frameMsec ? &e->pose[1] : NULL;
    // The server poses a player once a frame, before their animations move on
    // in it (G_UpdatePoseInternal keeps the first pose of a frame), so a shot
    // meets the pose the snapshot a frame earlier had: the pose's target is a
    // server frame before the position's.
    // (the times' difference first: each one is past what a float holds to the
    // millisecond on a server up for hours, CG_RP_UpdateEntity)
    ahead = Com_Clamp(
        0, RP_PATH_STEP * RP_PATH_STEPS, (float)(cg.time - n->serverTime - s_server.frameMsec) + s_frameLead
    );
    horizon  = Q_max(0.0f, e->frameHorizon - (float)s_server.frameMsec);
    numAnims = cgi.TIKI_NumAnims(model->tiki);
    CG_RP_Anim(es->modelindex, n->slot[0].index, &legs[0]);
    CG_RP_Anim(es->modelindex, n->slot[1].index, &legs[1]);
    turning = RP_LegsTurning(&legs[0], n->slot[0].weight, &legs[1], n->slot[1].weight);
    if (!turning && RP_LegsAlone(&legs[0], n->slot[0].weight, &legs[1], n->slot[1].weight)) {
        // legs that are at stock's time stay there when the hold is up within a
        // server frame: no going to the predicted time and back for less than one
        const float held = ahead + (float)(n->serverTime - e->rhythm.since)
                         + (e->poseValid && e->poseTurning ? (float)s_server.frameMsec : 0.0f);

        turning = RP_RhythmDue(&e->rhythm, held, ahead, s_server.frameMsec);
    }

    // the animations: the two crossblending pairs, the torso's share, and their times
    for (int pair = 0; pair < RP_POSE_SLOTS; pair += 2) {
        if (!pair && turning) {
            v[0] = model->frameInfo[0].weight;
            v[1] = model->frameInfo[1].weight;
        } else if (p) {
            RP_PredictBlend(&p->slot[pair], &n->slot[pair], s_server.frameMsec, ahead, &v[pair]);
        } else {
            v[pair]     = n->slot[pair].weight;
            v[pair + 1] = n->slot[pair + 1].weight;
        }
    }
    v[RPV_ACTION] = n->actionWeight;
    if (p) {
        v[RPV_ACTION] = Com_Clamp(
            0, 1, n->actionWeight + (n->actionWeight - p->actionWeight) * ahead / s_server.frameMsec
        );
    }
    for (int i = 0; i < RP_POSE_SLOTS; i++) {
        const int index = n->slot[i].index;

        if ((i >= 2 || !turning) && n->slot[i].weight > 0 && index >= 0 && index < numAnims) {
            anim[i]  = index;
            times[i] = RP_PredictAnimTime(
                p ? &p->slot[i] : NULL, &n->slot[i], s_server.frameMsec, ahead, cgi.Anim_Time(model->tiki, index),
                cgi.Anim_FlagsSkel(model->tiki, index) & RP_SKEL_LOOP
            );
        } else {
            // the legs changing direction, or what the newest snapshot no longer
            // has and is fading out of: stock's animation and time
            anim[i]  = model->frameInfo[i].index >= 0 && model->frameInfo[i].index < numAnims
                         ? model->frameInfo[i].index
                         : -1;
            times[i] = model->frameInfo[i].time;
        }
    }

    // the lean, in the player's command time as the position is
    leanNow = n->roll[RP_PELVIS_BONE] / RP_LEAN_PELVIS;
    lean    = leanNow;
    leaning = fabsf(leanNow) > 0.01f || (p && fabsf(p->roll[RP_PELVIS_BONE]) > 0.01f);
    if (p && leaning) {
        // bg_pmove's lean, with the settings CG_PredictPlayerState gives our own
        const float prev = p->roll[RP_PELVIS_BONE] / RP_LEAN_PELVIS;

        if (cg_protocol >= PROTOCOL_MOHTA_MIN) {
            lean = RP_PredictLean(prev, leanNow, horizon, 45.0f, 6.0f, 2.0f, 8.5f);
        } else if (cgs.gametype != GT_SINGLE_PLAYER) {
            lean = RP_PredictLean(prev, leanNow, horizon, 40.0f, 10.0f, 4.0f, 15.0f);
        }
    }
    v[RPV_LEAN] = lean;
    if (fabsf(leanNow) > 1.0f) {
        // how the lean is shared among the bone controllers (PmoveAdjustAngleSettings)
        for (int i = 0; i < NUM_BONE_CONTROLLERS; i++) {
            e->leanRoll[i] = n->roll[i] / leanNow;
        }
    }

    // a new snapshot moves the pose, and so do legs that go to stock's time or
    // come back between two snapshots (a hold that is up): fade the change in
    if (e->poseValid) {
        const int moved = e->poseFrom != n->serverTime || turning != e->poseTurning;

        for (int i = 0; i < RP_POSE_SLOTS; i++) {
            if (moved) {
                e->poseOffset[i] = e->poseShown[i] - v[i];
            }
            // Another animation in the slot: the one drawn goes out in a spare
            // slot and this one comes in from nothing. Not only on a new
            // snapshot: a slot that follows stock (the legs at stock's time)
            // gets another animation when stock's own snapshot moves on, in
            // any frame. Stock steps there, and with the old animation's fade
            // left on the new one the drawn head stepped further.
            if (RP_SlotReplaced(e->poseAnim[i], e->poseShown[i], anim[i])) {
                rpSlot_t *g = &e->ghost[i / 2];

                if (e->poseShown[i] > g->weight) {
                    g->index  = e->poseAnim[i];
                    g->time   = e->poseTime[i];
                    g->weight = Q_min(1.0f, e->poseShown[i]);
                }
                e->poseOffset[i] = -v[i];
            }
        }
        for (int i = RP_POSE_SLOTS; moved && i < RPV_COUNT; i++) {
            e->poseOffset[i] = e->poseShown[i] - v[i];
        }
        if (turning != e->poseTurning) {
            // the legs go to stock's time or come back from it
            for (int i = 0; i < 2; i++) {
                e->timeOffset[i] = 0;
                if (anim[i] >= 0 && anim[i] == e->poseAnim[i]) {
                    e->timeOffset[i] = RP_AnimTimeGap(
                        e->poseTime[i], times[i], cgi.Anim_Time(model->tiki, anim[i]),
                        cgi.Anim_FlagsSkel(model->tiki, anim[i]) & RP_SKEL_LOOP
                    );
                }
            }
        }
    } else {
        memset(e->poseOffset, 0, sizeof(e->poseOffset));
        memset(e->timeOffset, 0, sizeof(e->timeOffset));
        memset(e->ghost, 0, sizeof(e->ghost));
    }
    f = expf(-cg.frametime / RP_POSE_FADE_MSEC);
    for (int i = 0; i < RPV_COUNT; i++) {
        e->poseOffset[i] *= f;
        v[i] += e->poseOffset[i];
        e->poseShown[i] = v[i];
    }
    e->poseValid   = 1;
    e->poseFrom    = n->serverTime;
    e->poseTurning = turning;

    *posed = *model;
    for (int i = 0; i < RP_POSE_SLOTS; i++) {
        const float w = Com_Clamp(0, 1, v[i]);

        if (anim[i] != e->poseAnim[i]) {
            e->timeOffset[i] = 0;
        }
        e->timeOffset[i] *= f;
        if (w > 0 && anim[i] >= 0) {
            if (e->timeOffset[i] != 0) {
                const float length = cgi.Anim_Time(model->tiki, anim[i]);

                times[i] += e->timeOffset[i];
                if (length > 0 && (cgi.Anim_FlagsSkel(model->tiki, anim[i]) & RP_SKEL_LOOP)) {
                    times[i] = fmodf(times[i], length);
                    if (times[i] < 0) {
                        times[i] += length;
                    }
                } else {
                    times[i] = Com_Clamp(0, Q_max(0.0f, length), times[i]);
                }
            }
            posed->frameInfo[i].index  = anim[i];
            posed->frameInfo[i].time   = times[i];
            posed->frameInfo[i].weight = w;
            e->poseAnim[i]             = anim[i];
            e->poseTime[i]             = times[i];
        } else {
            posed->frameInfo[i].index  = -1;
            posed->frameInfo[i].weight = 0;
            e->poseAnim[i]             = -1;
        }
    }
    for (int i = 0; i < RP_POSE_SLOTS / 2; i++) {
        rpSlot_t *g = &e->ghost[i];

        g->weight *= f;
        if (g->weight < 0.01f || g->index < 0 || g->index >= numAnims) {
            g->weight = 0;
            continue;
        }
        // a slot of the copy that nothing uses
        for (int s = RP_POSE_SLOTS; s < MAX_FRAMEINFOS; s++) {
            if (!(posed->frameInfo[s].weight > 0)) {
                posed->frameInfo[s].index  = g->index;
                posed->frameInfo[s].time   = g->time;
                posed->frameInfo[s].weight = g->weight;
                break;
            }
        }
    }
    posed->actionWeight = Com_Clamp(0, 1, v[RPV_ACTION]);

    // the lean is the roll of the bone controllers, all in proportion: the rest
    // of their angles stay stock's (the view's pitch)
    if (leaning || fabsf(v[RPV_LEAN]) > 0.01f) {
        for (int i = 0; i < NUM_BONE_CONTROLLERS; i++) {
            vec3_t angles;

            if (es->bone_tag[i] < 0) {
                continue;
            }
            if (cent->interpolate && cent->nextState.bone_tag[i] == es->bone_tag[i]) {
                angles[PITCH] = LerpAngle(
                    es->bone_angles[i][PITCH], cent->nextState.bone_angles[i][PITCH], cg.frameInterpolation
                );
                angles[YAW] = LerpAngle(
                    es->bone_angles[i][YAW], cent->nextState.bone_angles[i][YAW], cg.frameInterpolation
                );
            } else {
                angles[PITCH] = es->bone_angles[i][PITCH];
                angles[YAW]   = es->bone_angles[i][YAW];
            }
            angles[ROLL] = e->leanRoll[i] * v[RPV_LEAN];
            EulerToQuat(angles, e->boneQuat[i]);
        }
        posed->bone_quat = e->boneQuat;
    }
    return qtrue;
}

// The shooter's lead from our own commands: a click read in this frame was made
// looking at the picture of the frame before, and goes out in the first command
// of this frame or, if it makes none, the next one (the sub-grid's, sooner).
static void CG_RP_ClickFrame(void)
{
    const int cur = cgi.GetCurrentCmdNumber();
    usercmd_t cmd;
    rpClick_t c;

    if (s_clickLead.lastCmd >= 0 && cur >= s_clickLead.lastCmd && cg.time > s_clickLead.lastPicture
        && cg.time - s_clickLead.lastPicture <= 100 && cgi.GetUserCmd(s_clickLead.lastCmd, &cmd)) {
        const int fps      = cl_movefps->integer;
        const int interval = fps > 0 ? 1000 / (int)Com_Clamp(85, 125, fps) : 0;

        c.picture = s_clickLead.lastPicture;
        c.msec    = cg.time - s_clickLead.lastPicture;
        c.early   = 0;
        c.stamp   = 0;
        if (cur != s_clickLead.lastCmd) {
            if (cgi.GetUserCmd(s_clickLead.lastCmd + 1, &cmd)) {
                c.stamp = cmd.serverTime;
            }
        } else if (interval) {
            c.stamp = cmd.serverTime + interval;
            if (cl_movesubgrid->integer > 0 && c.picture - cmd.serverTime < interval / 2) {
                c.early = interval - interval / 2;
            }
        }
        const int samples = s_clickLead.count;
        RP_ClickPush(&s_clickLead, &c);
        if (s_clickLead.count < samples) {
            s_leadDirty = qtrue; // ClickPush reset its history on a time jump
        }
    }
    s_clickLead.lastCmd     = cur;
    s_clickLead.lastPicture = cg.time;
}

void CG_RP_BeginFrame(void)
{
    const bool multiplayer = cgs.gametype != GT_SINGLE_PLAYER && !cg.demoPlayback;
    int latest, n;

    cgi.GetCurrentSnapshotNumber(&latest, &s_latestTime);
    if (latest < s_lastSnapNum) {
        // a new connection numbers snapshots from the start again
        s_lastSnapNum = latest - 1;
    }

    // Skip single player and demos entirely. When toggled off in multiplayer,
    // keep the last offered snapshot for re-enabling. Spectators still ingest
    // normally so returning to play has a warm history.
    if (!multiplayer || !cg_remotePrediction->integer) {
        s_lastSnapNum = multiplayer ? latest - 1 : latest;
        s_readGap     = qtrue;
        s_frameActive = qfalse;
        s_frameLead   = -1;
        return;
    }

    for (n = Q_max(s_lastSnapNum + 1, latest - RP_SNAPS + 1); n <= latest; n++) {
        const snapshot_t *snap = &s_snap;

        // Interpolation can stop before the newest snapshot. Borrow only its
        // exact, successful read this frame and still fetch everything else.
        if (cg.readSnapshot && n == cgs.processedSnapshotNum) {
            snap = cg.readSnapshot;
        } else if (!cgi.GetSnapshot(n, &s_snap)) {
            continue;
        }
        if (snap->serverTime <= s_lastServerTime || (snap->snapFlags & SNAPFLAG_NOT_ACTIVE)) {
            continue;
        }
        s_lastServerTime = snap->serverTime;
        if (s_readGap) {
            // the histories and our lead are from before the gap
            CG_RP_ResetHistory();
            s_readGap = qfalse;
        }
        CG_RP_Ingest(snap);
    }
    s_lastSnapNum = latest;

    CG_RP_ClickFrame();
    s_place       = cg_remotePredictionPlace->integer != 0;
    s_frameActive = !(cg.snap->ps.pm_flags & PMF_SPECTATING) && cg.snap->ps.clientNum == cg.clientNum;
    s_frameLead   = s_frameActive ? CG_RP_Lead() : -1;
}
