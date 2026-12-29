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
#define RP_SLOPE_ACCEL    8      // pm_accelerate and pm_friction, for the speed that comes back after a bend
#define RP_SLOPE_FRICTION 6
#define RP_GRID_AHEAD 4          // the floor RP_EASE_MSEC further on is that many steps of the path on
#define RP_GRID      (RP_GRID_AHEAD + 2)
#define RP_LEVEL_NORMAL 0.998f   // a floor less than 4 degrees off counts as level
#define RP_LEVEL     6          // so many steps further on is looked whether the way is level
#define RP_FLOORMAX  8           // floor checks at most (128 units of move)
#define RP_EASE_MSEC 30.0f       // a grounded player's height eases onto a new step in about this long (two stages of half of it)
#define RP_WALK_NORMAL 0.7f      // bg_pmove's MIN_WALK_NORMAL: steeper ground can't be walked on
#define RP_OVERCLIP    1.001f    // bg_pmove's OVERCLIP: a slide leaves the plane it is clipped to by a hair
#define RP_NUDGE       0.05f     // and by this much (units) when it meets the same plane again
#define RP_POSE_SLOTS  4         // a player's legs are animation slots 0 and 1, the torso 2 and 3
#define RP_POSE_FADE_MSEC 30.0f  // a new snapshot's change of pose fades in this fast (a third left after it)
#define RP_LEAN_MSEC   14.0f     // a new snapshot's change of the lean fades in two stages of this
#define RP_FACE_MSEC   34.0f     // a new snapshot's change of the way they face fades in two stages of this
#define RP_PELVIS_BONE 3         // bg_local.h's PELVIS_TAG: its roll is 0.8 of the lean (PmoveAdjustAngleSettings)
#define RP_LEAN_PELVIS 0.8f
#define RP_ARC_MSEC    25.0f     // a fall the straight way of which is blocked is traced in pieces of this,
#define RP_ARC_MAX     12        // of longer ones when that would be more
#define RP_MOUNT_TOUCH 1.5f      // a wall that near is touched (units)
#define RP_MOUNT_FALL  60.0f     // one who falls faster than this doesn't get onto it any more
#define RP_RAY_STEPS   16        // steps climbed, or flights followed down, at most on the way to a wall (CG_RP_WallNear)
#define RP_RAY_DROP    128.0f    // a floor that far below is still followed
#define RP_WATER_AHEAD 350       // ms: so far ahead who wades is asked for another depth (CG_RP_WaterAhead)
#define RP_POP         1.0f      // a step this much (units) longer than their speed makes is a jump of the placement
#define RP_LEAVE_MSEC  30.0f     // from the prediction to where they are without one: two stages of this
#define RP_LEAVE_FAR   256.0f    // from further off they are there at once (units)
#define RP_LEFT_MSEC   100.0f    // that long after it their pose is stock's again
#define RP_GONE_FRAMES 2         // one who left the newest snapshots is predicted on for so many server frames
#define RP_SPEED_MSEC  1.0f      // the shortest time a drawn speed is measured over: uncapped frames are shorter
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
    float      prevYaw;
    int        prevTrTime;
    int        modelindex;
    int        usable; // alive, solid, not on a ladder or a turret
    int        ladder; // on one: what they do there (RPC_HOLD..), 0 not
    float      ladderTime; // so far into its animation
    int        onLadder;   // they were drawn on it in the frame before
    vec3_t     mins, maxs;

    // what was drawn
    int        shownValid;
    int        shownFrame; // the frame (s_frameCount) they were last drawn in
    int        shownFrom; // serverTime of the record the drawn prediction came from
    vec3_t     shown;
    vec3_t     shownSpeed; // how they were drawn moving (units a ms), over at least RP_SPEED_MSEC
    vec3_t     speedFrom;  // since they were drawn here,
    float      speedMsec;  // that long ago
    int        mountFrom;  // serverTime of the record it was looked for (CG_RP_FindMount)
    int        mounts;     // they are about to get onto something:
    float      mountAt, mountZ; // when (ms after the record), and its top
    int        gridFrom;   // serverTime of the record these places are for (CG_RP_PlaceBetween),
    int        gridStep;   // that many steps of the path after it and the ones that follow
    vec3_t     grid[RP_GRID];
    float      gridTo[RP_GRID][2];
    int        levelTo;    // up to this step of it the way is free and level (0: not looked, -1: it isn't)
    float      levelMove[2], levelZ; // the move until then, and the floor there
    vec3_t     ground;     // the plane of the floor they are on at the newest snapshot (CG_RP_Ground)
    float      groundShare; // how much of their speed there goes sideways
    float      levelSpeed;  // what they make on level ground by that, and at which serverTime
    int        levelAt;
    float      floorShare, floorSpeed; // the share by the floor alone, and their speed sideways, then
    int        deadSince;  // serverTime of the first snapshot that had them dead, 0 alive
    vec3_t     deadAt;     // and where
    int        leaving;    // on the way from the prediction to where they are drawn without (CG_RP_Leave)
    int        leaveMode;  // which that is: 1 where they fell, 0 stock's
    vec3_t     leaveTo;    // it, as of the last frame
    vec3_t     leaveOff, leaveSpeed; // what is left of the way (CG_RP_FadeSteadily)
    vec3_t     offset;    // a new snapshot's correction, being faded out
    vec3_t     placed;    // the prediction itself, without the fade
    double     placedFor; // and the server time it is for
    float      easedZ;    // the drawn height while on the ground, eased onto each new step
    float      easingZ;   // the first of its two stages
    int        wasAir;    // the newest record had them in the air (a landing snaps)

    // the way they are drawn facing (Added, CG_RP_Face): degrees, and degrees a ms
    int        faceFrom;      // serverTime of the record it came from
    float      face;
    float      faceSpeed;
    float      faceOff;       // what is left of the changes, and how fast it goes
    float      faceOffSpeed;

    // the pose (Added)
    rpPose_t   pose[2]; // the newest snapshot's and the one before
    int        poseCount;
    int        frameTime;    // cg.time of the frame the prediction last ran for them
    float      frameHorizon; // and its horizon
    int        poseValid;
    int        poseFrom; // serverTime of the snapshot the drawn pose came from
    float      poseShown[RPV_COUNT];
    float      poseOffset[RPV_COUNT]; // a new snapshot's change, being faded out
    float      leanSpeed;                      // how fast the drawn lean moves (degrees a ms),
    float      leanOff, leanOffSpeed;          // and what is left of its changes (CG_RP_FadeSteadily)
    int        poseStock;                      // so many slots were left at stock's time: the legs' two, changing
                                               // direction or due to, all without a prediction
    float      poseLeft;                       // how long they have been without one (ms)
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

// legs animation classes, cached per (model, anim)
#define RP_ANIM_BITS 12
#define RP_ANIM_CACHE (1u << RP_ANIM_BITS)
#define RP_ANIM_PROBES 8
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
static float    s_moveDelay; // from our commands' serverTime to when the server runs them, -1 unknown

// the frame's moment (CG_RP_BeginFrame). Changed: cg.time and the part of its
// millisecond the frame is drawn at, as the world and the player's own view
// are. In whole milliseconds (cg.time, cg.frametime) another player stood still
// for a frame or skipped one of the client's milliseconds, a quarter of a unit
// at a run, while the view beside them moved on evenly.
static double s_frameMoment;
static float  s_frameMsec; // since the frame before
static int    s_frameCount;

void CG_RP_RegisterCvars(void)
{
    // in the userinfo for the server's g_clickTime: who leads by eye keeps the timing they know
    cg_remotePrediction = cgi.Cvar_Get("cg_remotePrediction", "1", CVAR_ARCHIVE | CVAR_USERINFO);
    // the most ping compensated for, ms (0: all of it); the rest of the lead, the
    // interpolation buffer and the wait for the server frame, is always in
    cg_remotePredictionMaxLead = cgi.Cvar_Get("cg_remotePredictionMaxLead", "0", CVAR_ARCHIVE);
    // run a player whose commands reach the server late further ahead (0: the lead only)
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
    cl_movesubgrid           = cgi.Cvar_Get("cl_movesubgrid", "1", 0);
}

static int CG_RP_FrameMsec(void)
{
    const int fps = atoi(Info_ValueForKey(CG_ConfigString(CS_SERVERINFO), "sv_fps"));

    return fps > 0 ? 1000 / fps : 50;
}

void CG_RP_ModelChanged(int index)
{
    static_assert(MAX_MODELS <= RP_WEAPONS, "rpLearn_t model table");
    if (index < 0 || index >= MAX_MODELS) {
        return;
    }
    // A model slot can be reused. Clear the probe table on removal, not on
    // initial registration. Removing individual keys would leave holes.
    if (cgs.model_draw[index]) {
        memset(s_animKey, 0, sizeof(s_animKey));
        // A numeric animation slot can mean something else on the new model.
        for (rpEnt_t &ent : s_ents) {
            if (ent.modelindex == index) {
                memset(&ent, 0, sizeof(ent));
            }
        }
    }
    s_isWeapon[index]     = 0;
    s_learn.weapon[index] = {};
}

void CG_RP_Init(void)
{
    memset(s_ents, 0, sizeof(s_ents));
    memset(s_isWeapon, 0, sizeof(s_isWeapon));
    memset(s_animKey, 0, sizeof(s_animKey));
    memset(&s_snap, 0, sizeof(s_snap)); // its pages too, before a match reads one
    RP_LearnReset(&s_learn);
    s_server.learn = &s_learn;
    RP_LeadReset(&s_lead);
    RP_ClickReset(&s_clickLead);
    s_server.oldCmdScale = 0;
    s_server.frameMsec   = CG_RP_FrameMsec();

    s_lastSnapNum    = 0;
    s_lastServerTime = 0;
    s_latestTime     = 0;
    s_readGap        = qfalse;
    s_frameActive    = qfalse;
    s_frameLead      = -1;
    s_moveDelay      = -1;
    s_frameMoment    = 0;
    s_frameMsec      = 0;
    s_frameCount     = 0;
}

void CG_RP_ServerRestart(void)
{
    CG_RP_Init();
    // Resume at the transition snapshot, never at earlier entries in the ring.
    s_lastSnapNum    = cgs.processedSnapshotNum - 1;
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

static void CG_RP_Anim(int modelindex, int anim, rpAnim_t *out)
{
    if (modelindex <= 0 || modelindex >= MAX_MODELS || anim < 0 || anim > 0xffff) {
        RP_ClassifyAnim(NULL, out);
        return;
    }
    const uint32_t key  = ((uint32_t)modelindex << 16 | (uint32_t)anim) + 1;
    // Take the high bits so the model participates in the hash.
    uint32_t       slot = (key * 2654435761u) >> (32 - RP_ANIM_BITS);
    const char    *name = NULL;

    for (int i = 0; i < RP_ANIM_PROBES; i++, slot = (slot + 1) & (RP_ANIM_CACHE - 1)) {
        if (s_animKey[slot] == key) {
            *out = s_animVal[slot];
            return;
        }
        if (!s_animKey[slot] || i == RP_ANIM_PROBES - 1) { // replace within the window we search
            break;
        }
    }
    dtiki_t *tiki = cgi.R_Model_GetHandle(cgs.model_draw[modelindex]);
    if (tiki && anim < cgi.TIKI_NumAnims(tiki)) {
        name = cgi.Anim_NameForNum(tiki, anim);
    }
    RP_ClassifyAnim(name, out);
    if (!name) {
        return; // retry after the model becomes available
    }
    s_animKey[slot] = key;
    s_animVal[slot] = *out;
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

// how deep a player stands in water (PM_SetWaterLevel)
static int CG_RP_WaterLevel(const vec3_t origin, int crouched)
{
    const float view = crouched ? CROUCH_VIEWHEIGHT : DEFAULT_VIEWHEIGHT;
    vec3_t      point;

    VectorCopy(origin, point);
    point[2] += 1;
    if (!(CG_PointContents(point, -1) & MASK_WATER)) {
        return 0;
    }
    point[2] = origin[2] + view / 2;
    if (!(CG_PointContents(point, -1) & MASK_WATER)) {
        return 1;
    }
    point[2] = origin[2] + view;
    return CG_PointContents(point, -1) & MASK_WATER ? 3 : 2;
}

// how near a wall is on the way there: 0 none, 1 touched. Steps are climbed, stairs
// followed down (a ceiling over them is no wall), and neither is a slope that can
// be walked on
static float CG_RP_WallNear(const vec3_t origin, const vec3_t way, const vec3_t mins, const vec3_t maxs)
{
    float  left = 1; // of the way
    int    climbed = 0;
    vec3_t at, end;

    VectorCopy(origin, at);
    for (int i = 0; i <= RP_RAY_STEPS; i++) {
        trace_t tr;
        float   drop;

        VectorMA(at, left, way, end);
        cgi.CM_BoxTrace(&tr, at, end, mins, maxs, 0, MASK_PLAYERSOLID, qtrue);
        if (tr.startsolid || tr.allsolid || (climbed && tr.fraction * left * RP_RAY_REACH < 1)) {
            break;
        }
        if (tr.fraction == 1 || tr.plane.normal[2] >= RP_WALK_NORMAL) {
            return 0;
        }
        left *= 1 - tr.fraction;
        VectorCopy(tr.endpos, at);
        // the floor there, under the feet
        VectorCopy(at, end);
        end[2] -= RP_RAY_DROP + mins[2];
        cgi.CM_BoxTrace(&tr, at, end, mins, maxs, 0, MASK_PLAYERSOLID, qtrue);
        drop = tr.fraction * (RP_RAY_DROP + mins[2]) - mins[2];
        if (!tr.startsolid && !tr.allsolid && tr.fraction < 1 && drop > RP_STEPSIZE / 2) {
            at[2] -= drop;
            climbed = 0;
        } else {
            at[2] += RP_STEPSIZE;
            climbed = 1;
        }
    }
    return left;
}

// Added: the walls of the map around a runner, by the way they go. Nobody runs on
// into one: they turn off to the side that is open, or stop, and that was only
// seen in the snapshot after. The map alone, without other players or doors
static void CG_RP_Walls(const rpObs_t *o, float wall[RP_RAYS])
{
    // of the angles, right to left
    static const float along[RP_RAYS]  = {0, 0.38268f, 0.70711f, 0.92388f, 1, 0.92388f, 0.70711f, 0.38268f, 0};
    static const float beside[RP_RAYS] = {-1, -0.92388f, -0.70711f, -0.38268f, 0, 0.38268f, 0.70711f, 0.92388f, 1};
    const vec3_t       mins = {-15, -15, RP_STEPSIZE + 1}, maxs = {15, 15, o->legs.crouch ? 48.0f : 80.0f};
    const float        speed = sqrtf(o->velocity[0] * o->velocity[0] + o->velocity[1] * o->velocity[1]);

    if (speed < 50) {
        return;
    }
    for (int i = 0; i < RP_RAYS; i++) {
        const float a = along[i] / speed * RP_RAY_REACH, b = beside[i] / speed * RP_RAY_REACH;
        const vec3_t way = {a * o->velocity[0] - b * o->velocity[1], a * o->velocity[1] + b * o->velocity[0], 0};

        wall[i] = CG_RP_WallNear(o->origin, way, mins, maxs);
    }
}

static void CG_RP_Settle(rpEnt_t *e, const vec3_t from, float floorZ, int number, trace_t *tr);
static float CG_RP_Slope(const vec3_t normal, const float way[2], float *rise);

// Added (cg_remotePredictionPlace): the floor a player stands on, how much of their
// speed along it goes sideways, and their speed as it would be on level ground, which
// the model is told. bg_pmove keeps the speed along the ground (PM_WalkMove clips it to
// the plane): a slope of 35 degrees leaves 0.82 of it sideways, which looked like other
// keys, and they were run on with that past its end, or with all of it up it
static void CG_RP_Ground(rpEnt_t *e, rpObs_t *o, int number)
{
    const float speed = sqrtf(o->velocity[0] * o->velocity[0] + o->velocity[1] * o->velocity[1]);
    trace_t     tr;
    vec3_t      start;

    const float shareWas = e->groundShare;

    VectorSet(e->ground, 0, 0, 1);
    e->groundShare = 1;
    if (!cg_remotePredictionPlace->integer) {
        return;
    }
    VectorCopy(o->origin, start);
    start[2] += 1;
    CG_RP_Settle(e, start, o->origin[2], number, &tr);
    if (tr.startsolid || tr.allsolid || tr.fraction == 1 || tr.plane.normal[2] < RP_WALK_NORMAL) {
        return;
    }
    VectorCopy(tr.plane.normal, e->ground);
    if (speed > 0) {
        const float way[2] = {o->velocity[0] / speed, o->velocity[1] / speed};
        float       rise;
        float       share = CG_RP_Slope(e->ground, way, &rise);

        if (fabsf(o->velocity[2] - rise * speed) > 0.1f * speed) {
            // the ground bends here: their speed is from where their last command
            // began, a few units back
            VectorSet(start, o->origin[0] - 6 * way[0], o->origin[1] - 6 * way[1], o->origin[2] + 9);
            CG_RP_Settle(e, start, o->origin[2], number, &tr);
            if (!tr.startsolid && !tr.allsolid && tr.fraction < 1 && tr.plane.normal[2] >= RP_WALK_NORMAL) {
                const float before = CG_RP_Slope(tr.plane.normal, way, &rise);

                if (fabsf(o->velocity[2] - rise * speed) <= 0.1f * speed) {
                    share = before;
                }
            }
        }
        const float floorShare = share;
        // (not of one whose speed doesn't come back on the same floor: they hold other keys)
        const qboolean bent = fabsf(floorShare - e->floorShare) > 0.01f ? qtrue : qfalse;
        if (e->levelSpeed > 0 && o->serverTime - e->levelAt <= 100 && speed > share * e->levelSpeed && bent) {
            // at the foot of a slope they go on as before at first, and friction takes
            // what is too much for it: no faster than before for that
            share = Q_min(Q_max(share, shareWas), speed / e->levelSpeed);
        } else if (e->levelSpeed > 0 && o->serverTime - e->levelAt <= 100 && speed < share * e->levelSpeed
                   && (bent || speed > e->floorSpeed + 1)) {
            // or it is flatter here than where they come from, and their speed isn't
            // back yet: taken for all of it, the next slope would take from it again
            share = Q_max(Q_min(share, shareWas), speed / e->levelSpeed);
        }
        e->groundShare = share;
        e->levelSpeed  = speed / share;
        e->levelAt     = o->serverTime;
        e->floorShare  = floorShare;
        e->floorSpeed  = speed;
        o->velocity[0] /= share;
        o->velocity[1] /= share;
        o->level = 1;
    }
}

// Added: a runner goes up or down a slope of more than 35 degrees as fast as one falls.
// Are they on a floor that is as steep as they go?
static qboolean CG_RP_OnSlope(rpEnt_t *e, const rpObs_t *o, int number)
{
    const float speed = sqrtf(o->velocity[0] * o->velocity[0] + o->velocity[1] * o->velocity[1]);
    trace_t     tr;
    vec3_t      start;
    float       rise;

    if (speed < 50) {
        return qfalse;
    }
    const float way[2] = {o->velocity[0] / speed, o->velocity[1] / speed};
    // where they are, or a few units back, where their last command began: at a bend
    // their speed is still from there
    for (int back = 0; back <= 6; back += 6) {
        VectorSet(start, o->origin[0] - back * way[0], o->origin[1] - back * way[1], o->origin[2] + 1 + 1.5f * back);
        CG_RP_Settle(e, start, o->origin[2], number, &tr);
        if (tr.startsolid || tr.allsolid || tr.fraction == 1 || tr.plane.normal[2] < RP_WALK_NORMAL) {
            continue;
        }
        if (!back && o->origin[2] - tr.endpos[2] > 2) {
            return qfalse; // above it
        }
        CG_RP_Slope(tr.plane.normal, way, &rise);
        if (fabsf(o->velocity[2] - rise * speed) < 0.15f * speed) {
            return qtrue;
        }
    }
    return qfalse;
}

// a player whose jump or fall animation has not yielded to landing or running yet,
// though Pmove has already put them on a floor and clipped their vertical speed
static qboolean CG_RP_OnGround(rpEnt_t *e, const rpObs_t *o, int number)
{
    trace_t tr;
    vec3_t  start;

    if (fabsf(o->velocity[2]) >= 1.0f) {
        return qfalse;
    }
    VectorSet(start, o->origin[0], o->origin[1], o->origin[2] + 1);
    CG_RP_Settle(e, start, o->origin[2], number, &tr);
    return !tr.startsolid && !tr.allsolid && tr.fraction < 1 && tr.plane.normal[2] >= RP_WALK_NORMAL
        && o->origin[2] - tr.endpos[2] <= 1.0f
             ? qtrue
             : qfalse;
}

static float CG_RP_StepUp(rpEnt_t *e, const vec3_t from, const vec3_t move, int number, vec3_t out);

// Added (cg_remotePredictionPlace): did a step take their speed since the snapshot
// before? PM_StepSlideMove lifts a player onto it from where the command began, a few
// units back, and where there is only just room under the ceiling of the steps below
// that fails now and then: they stop at the riser with all keys held, and run on with
// the next command. It looked like keys let go, and was wrong twice
static qboolean CG_RP_Stumbled(rpEnt_t *e, const rpRecord_t *r, const rpObs_t *o, int number)
{
    const float was = sqrtf(r->obs.velocity[0] * r->obs.velocity[0] + r->obs.velocity[1] * r->obs.velocity[1]);
    const float now = sqrtf(o->velocity[0] * o->velocity[0] + o->velocity[1] * o->velocity[1]);
    trace_t     tr;
    vec3_t      start, end, out;

    if (r->air || r->key < 0 || r->key == 4 || was < 100 || now > 0.9f * was || o->serverTime - r->obs.serverTime > 100) {
        return qfalse;
    }
    const float way[2] = {r->obs.velocity[0] / was, r->obs.velocity[1] / was};
    const float gone = (o->origin[0] - r->obs.origin[0]) * way[0] + (o->origin[1] - r->obs.origin[1]) * way[1] + 1;

    if (gone <= 0) {
        return qfalse;
    }
    // the riser they came to
    VectorSet(start, r->obs.origin[0], r->obs.origin[1], r->obs.origin[2] + 1);
    VectorSet(end, start[0] + way[0] * gone, start[1] + way[1] * gone, start[2]);
    CG_Trace(&tr, start, e->mins, e->maxs, end, number, MASK_PLAYERSOLID, qtrue, qfalse, "CG_RP_Stumbled");
    if (tr.startsolid || tr.allsolid || tr.fraction == 1 || tr.plane.normal[2] >= RP_WALK_NORMAL) {
        return qfalse;
    }
    // up it from there,
    VectorCopy(tr.endpos, start);
    VectorSet(end, way[0] * 2, way[1] * 2, 0);
    if (CG_RP_StepUp(e, start, end, number, out) < 0.9f) {
        return qfalse;
    }
    // but not from a command's way back
    VectorSet(end, start[0] - 3 * way[0], start[1] - 3 * way[1], start[2] + RP_STEPSIZE - 1);
    CG_Trace(&tr, end, e->mins, e->maxs, end, number, MASK_PLAYERSOLID, qtrue, qfalse, "CG_RP_Stumbled");
    return tr.startsolid || tr.allsolid ? qtrue : qfalse;
}

static qboolean CG_RP_Active(void);
static void CG_RP_WaterAhead(rpEnt_t *e, rpObs_t *o, int number);

// Added: where they look and how they lean, and who is near them: the opponent they face most
// nearly, by the angle to them and a little by how far they are (as the fit was made), and the
// nearest teammate. We are one of them
static void CG_RP_Look(const snapshot_t *snap, const entityState_t *es, rpObs_t *o)
{
    const int   team = es->eFlags & EF_ANY_TEAM;
    const float yaw = es->netangles[YAW] * (float)(M_PI / 180), c = cosf(yaw), s = sinf(yaw);
    float       best = 1e9f, nearest = 1e9f;

    auto see = [&](const vec3_t origin, const vec3_t velocity, int theirs) {
        const float     dx = origin[0] - es->netorigin[0], dy = origin[1] - es->netorigin[1], far = hypotf(dx, dy) + 1;
        const rpOther_t other = {1, {dx, dy}, {velocity[0], velocity[1]}};

        if (theirs && theirs == team) {
            if (far < nearest) {
                nearest = far;
                o->mate = other;
            }
            return;
        }
        const float angle = fabsf(atan2f(dy * c - dx * s, dx * c + dy * s));

        if (angle < 1.2f && angle * 600 + far * 0.3f < best) {
            best   = angle * 600 + far * 0.3f;
            o->foe = other;
        }
    };

    for (int i = 0; i < 3; i++) {
        o->pitch += AngleNormalize180(es->bone_angles[i][PITCH]); // (of the head, the torso and the arms)
    }
    o->lean  = -AngleNormalize180(es->bone_angles[RP_PELVIS_BONE][ROLL]) / RP_LEAN_PELVIS;
    o->upper = es->actionWeight;

    bool haveLocal = false;
    for (int i = 0; i < snap->numEntities; i++) {
        const entityState_t *other = &snap->entities[i];

        if (other->eType != ET_PLAYER || other->number == es->number) {
            continue;
        }
        if (other->number == snap->ps.clientNum) {
            haveLocal = true;
        }
        if (other->solid && !(other->eFlags & (EF_DEAD | EF_CLIMBWALL | EF_PLAYER_ARTILLERY))) {
            see(other->netorigin, other->pos.trDelta, other->eFlags & EF_ANY_TEAM);
        }
    }
    const int ours = snap->ps.stats[STAT_TEAM];
    if (!haveLocal && snap->ps.clientNum != es->number && ours > TEAM_SPECTATOR && snap->ps.stats[STAT_HEALTH] > 0
        && snap->ps.pm_type == PM_NORMAL && !(snap->ps.pm_flags & (PMF_SPECTATING | PMF_TURRET))) {
        see(snap->ps.origin, snap->ps.velocity, ours == TEAM_ALLIES ? EF_ALLIES : ours == TEAM_AXIS ? EF_AXIS : 0);
    }
}

static void CG_RP_Ingest(const snapshot_t *snap, qboolean walls)
{
    s_server.gravity = (float)snap->ps.gravity;
    // our own lead: which of our commands this snapshot had run
    if (snap->ps.clientNum == cg.clientNum) {
        RP_LeadPush(&s_lead, snap->serverTime, snap->ps.commandTime, CG_RP_NextCmdTime(snap->ps.commandTime));
        s_moveDelay = RP_LeadMean(&s_lead, 0);
        s_clickLead.frameMsec = s_server.frameMsec;
        RP_ClickAck(&s_clickLead, snap->serverTime, snap->ps.commandTime);
    }

    int weapons[RP_MAX_ENTS] = {};
    CG_RP_Weapons(snap, weapons);
    for (int i = 0; i < snap->numEntities; i++) {
        const entityState_t *es = &snap->entities[i];
        rpEnt_t             *e;
        const rpRecord_t    *r;
        rpObs_t              o;
        int                  weapon, steady;

        if (es->eType != ET_PLAYER || es->number < 0 || es->number >= RP_MAX_ENTS) {
            continue;
        }
        e = &s_ents[es->number];
        // A player can switch between two already registered models. Their
        // animation indices and any fades belong to the old model.
        if (es->modelindex != e->modelindex && e->haveLegs) {
            memset(e, 0, sizeof(*e));
        }
        const int legsSlot = CG_RP_LegsSlot(e, es);
        memset(&o, 0, sizeof(o));
        CG_RP_Anim(es->modelindex, es->frameInfo[legsSlot].index, &o.legs);
        o.serverTime  = snap->serverTime;
        o.trTime      = es->pos.trTime;
        o.yaw         = es->netangles[YAW];
        o.teleportBit = es->eFlags & EF_TELEPORT_BIT;
        o.weapon      = weapons[es->number];
        VectorCopy(es->netorigin, o.origin);
        VectorCopy(es->pos.trDelta, o.velocity);
        // Added: what their torso does. On a ladder it tells how they climb
        const frameInfo_t &arms = es->frameInfo[2].weight >= es->frameInfo[3].weight ? es->frameInfo[2] : es->frameInfo[3];
        rpAnim_t           torso;
        CG_RP_Anim(es->modelindex, arms.weight > 0 && arms.index > 0 ? arms.index : -1, &torso);
        o.torso     = torso.torso;
        o.torsoTime = arms.time;
        CG_RP_Look(snap, es, &o);

        weapon     = weapons[es->number];
        o.runSpeed = RP_LearnRunSpeed(&s_learn, weapon);
        if (!o.runSpeed) {
            // the stock run speed with an SMG until the server shows its own
            o.runSpeed = cg_target_game >= TG_MOHTA ? 302 : 264;
        }
        e->usable = !(es->eFlags & (EF_DEAD | EF_CLIMBWALL | EF_PLAYER_ARTILLERY)) && es->solid && o.legs.cls != RPL_DEAD;
        r         = RP_Newest(&e->rp);
        e->ladder = 0;
        if ((es->eFlags & EF_CLIMBWALL) && !(es->eFlags & EF_DEAD) && es->solid && o.legs.cls != RPL_DEAD) {
            // Added: they climb by the torso's animation (RP_PredictLadder)
            e->ladder     = torso.ladder ? torso.ladder : RPC_HOLD;
            e->ladderTime = arms.time;
            if (r && r->obs.teleportBit != o.teleportBit) {
                e->shownValid = 0; // moved there by the server
            }
        }
        if (e->usable) {
            // Changed: players in water to the waist weren't predicted: drawn a
            // lead behind in it, they jumped by that where they came out
            o.water = CG_RP_WaterLevel(es->netorigin, o.legs.crouch);
        }
        if (!((es->eFlags & EF_DEAD) || o.legs.cls == RPL_DEAD)) {
            e->deadSince = 0;
        } else if (!e->deadSince) {
            e->deadSince = snap->serverTime;
            VectorCopy(o.origin, e->deadAt);
        }
        o.reset = !e->usable || es->modelindex != e->modelindex;

        // a steady speed teaches the server's run speeds and PM_CmdScale
        // (a frame that ran none of their commands shows the speed of the one before again)
        steady = e->lastServerTime == snap->serverTime - s_server.frameMsec && o.trTime != e->prevTrTime
              && fabsf(o.velocity[0] - e->prevVel[0]) < 0.5f && fabsf(o.velocity[1] - e->prevVel[1]) < 0.5f
              && fabsf(AngleSubtract(o.yaw, e->prevYaw)) < 0.5f;
        if (steady && e->usable && !o.water) {
            RP_LearnObserve(&s_learn, &s_server, weapon, &o.legs, o.velocity, o.yaw);
        }

        IntegerToBoundingBox(es->solid, e->mins, e->maxs);
        if (e->usable) {
            if (o.legs.cls == RPL_FALL && cg_remotePredictionPlace->integer && fabsf(o.velocity[2]) <= 150
                && (o.velocity[0] != 0 || o.velocity[1] != 0 || (r && r->obs.origin[2] - o.origin[2] > 0.5f))) {
                o.onGround = CG_RP_OnGround(e, &o, es->number);
            } else if (o.legs.cls == RPL_JUMP && cg_remotePredictionPlace->integer && !o.reset && r
                       && es->frameInfo[legsSlot].time > 0.10f
                       && ((r->obs.onGround && r->obs.legs.cls == RPL_JUMP) || (r->air && !r->jumpIn))) {
                o.onGround = CG_RP_OnGround(e, &o, es->number);
            } else if (o.legs.cls != RPL_JUMP && o.legs.cls != RPL_FALL) {
                o.onSlope = cg_remotePredictionPlace->integer && fabsf(o.velocity[2]) > 150 && CG_RP_OnSlope(e, &o, es->number);
            }
        }
        if (e->usable && (o.onGround || (o.legs.cls != RPL_JUMP && o.legs.cls != RPL_FALL && (o.onSlope || fabsf(o.velocity[2]) <= 150)))) {
            if (o.reset || (r && r->obs.teleportBit != o.teleportBit)) {
                e->levelSpeed = 0;
            }
            if (walls) {
                CG_RP_WaterAhead(e, &o, es->number); // (by their speed sideways, before CG_RP_Ground)
            }
            CG_RP_Ground(e, &o, es->number);
            o.stumbled = r && cg_remotePredictionPlace->integer && CG_RP_Stumbled(e, r, &o, es->number);
            if (walls) {
                CG_RP_Walls(&o, o.wall); // (not in the air: they are carried on there)
            }
        }
        RP_Ingest(&e->rp, &o, &s_server);
        if (e->usable && e->rp.count < 2) {
            // a respawn or teleport: drawn there at once, also when a frame reads
            // this snapshot and the next
            e->shownValid = 0;
        }
        CG_RP_IngestPose(e, es, snap->serverTime, o.reset);
        if (o.reset) {
            memset(&e->rhythm, 0, sizeof(e->rhythm));
        } else {
            RP_RhythmObserve(&e->rhythm, snap->serverTime, &o.legs);
        }
        e->lastServerTime = snap->serverTime;
        e->prevVel[0]     = o.velocity[0];
        e->prevVel[1]     = o.velocity[1];
        e->prevYaw        = o.yaw;
        e->prevTrTime     = o.trTime;
        e->modelindex     = es->modelindex;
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
    const int max  = cg_remotePredictionMaxLead->integer;
    // with the server's g_clickTime a click is as old as the aim, else it waits for the frame too
    float lead = cgs.clickTime ? RP_AimMean(&s_clickLead) : RP_ClickMean(&s_clickLead);

    if (lead < 0) {
        lead = RP_LeadMean(&s_lead, s_server.frameMsec);
    }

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

static qboolean CG_RP_Active(void)
{
    // Keep history warm while spectating. After a read gap wait for a fresh snapshot.
    return !s_readGap && !(cg.snap->ps.pm_flags & PMF_SPECTATING) && cg.snap->ps.clientNum == cg.clientNum
             ? qtrue
             : qfalse;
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

// the move from a step higher, or where there is no room for that from half a
// step, as PM_StepSlideMove; the share made, -1 when there is none. from is a unit
// above the floor, as in every slide here (its height is rounded): with it first
static float CG_RP_StepUp(rpEnt_t *e, const vec3_t from, const vec3_t move, int number, vec3_t out)
{
    static const float lifts[] = {RP_STEPSIZE, RP_STEPSIZE - 1, RP_STEPSIZE - 9, RP_STEPSIZE - 10};
    vec3_t             start;
    float              made = -1;

    for (int i = 0; i < 4 && made < 0; i++) {
        VectorCopy(from, start);
        start[2] += lifts[i];
        made = CG_RP_Slide(e, start, move, number, out);
    }
    return made;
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
static int CG_RP_WalkPiece(rpEnt_t *e, vec3_t pos, const vec3_t move, int number, vec3_t normal = NULL)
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
        float fb = CG_RP_Slide(e, start, move, number, b);

        if (fb < 0 && s_place) {
            // Added: no room for the step here, under the ceiling over the steps
            // below. The server walks them a few units a command, so they stand at
            // the riser when they are lifted: from there, with what is left
            start[2] -= RP_STEPSIZE;
            VectorAdd(start, move, end);
            CG_Trace(&tr, start, e->mins, e->maxs, end, number, MASK_PLAYERSOLID, qtrue, qfalse, "CG_RP_WalkPiece");
            VectorScale(move, 1 - tr.fraction, end);
            fb = CG_RP_StepUp(e, tr.endpos, end, number, b);
            if (fb >= 0) {
                fb = tr.fraction + (1 - tr.fraction) * fb;
            }
        }
        if (fb > fa) {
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
        if (normal && tr.plane.normal[2] >= RP_WALK_NORMAL) {
            VectorCopy(tr.plane.normal, normal);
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

// Added (cg_remotePredictionPlace): a server position whose box starts in
// something, moved out of it. A player is stopped an eighth of a unit off what
// they touch, and positions come rounded to a quarter: one at a wall or at the
// next riser of a staircase came as touching it, about every second time, and the
// placement took them for stuck. Up a staircase they were then drawn at the
// server's height for that snapshot, 20 units and more under the others'
static qboolean CG_RP_Unstick(rpEnt_t *e, vec3_t origin, int number)
{
    static const signed char out[8][2] = {{-1, 0}, {1, 0}, {0, -1}, {0, 1}, {-1, -1}, {1, -1}, {-1, 1}, {1, 1}};
    trace_t                  tr;
    vec3_t                   at;

    for (int i = 0; i < 8; i++) {
        VectorSet(at, origin[0] + out[i][0] * 0.1875f, origin[1] + out[i][1] * 0.1875f, origin[2] + 1);
        CG_Trace(&tr, at, e->mins, e->maxs, at, number, MASK_PLAYERSOLID, qtrue, qfalse, "CG_RP_Unstick");
        if (!tr.startsolid && !tr.allsolid) {
            origin[0] = at[0];
            origin[1] = at[1];
            return qtrue;
        }
    }
    return qfalse;
}

// Added: when who wades gets to another depth if they go on like this, and to which.
// They came out of the water in the snapshot after, and were drawn behind until then
static void CG_RP_WaterAhead(rpEnt_t *e, rpObs_t *o, int number)
{
    const vec3_t move = {o->velocity[0] * 0.05f, o->velocity[1] * 0.05f, 0};
    vec3_t       at;

    if (!o->water || (move[0] == 0 && move[1] == 0)) {
        return;
    }
    VectorCopy(o->origin, at);
    for (int msec = 50; !o->waterAt && msec <= RP_WATER_AHEAD; msec += 50) {
        CG_RP_WalkPiece(e, at, move, number); // (who starts stuck stays there, and in water as deep)
        o->waterThen = CG_RP_WaterLevel(at, o->legs.crouch);
        o->waterAt   = o->waterThen != o->water ? msec : 0;
    }
}

// so far on along the floor, as a walk. A step off an edge keeps the floor's height
static void CG_RP_RunOn(rpEnt_t *e, vec3_t pos, const float run[2], int number)
{
    const float total = sqrtf(run[0] * run[0] + run[1] * run[1]);
    float       left  = total;
    vec3_t      piece;

    for (int n = 0; left > 0.01f && n < RP_FLOORMAX; n++) {
        const float len = Q_min(left, (float)RP_FLOORSTEP) / total;

        VectorSet(piece, run[0] * len, run[1] * len, 0);
        if (CG_RP_WalkPiece(e, pos, piece, number) <= 0) {
            break;
        }
        left -= RP_FLOORSTEP;
    }
}

// Added: a jump or a fall that meets something, along its arc in pieces (all alike
// but the last: a longer one then leaves the ones before as they were). start is a
// unit above the server's position. qfalse when it is stuck in something
//
// They go along a wall, or on the way down up a step that is there at the height
// they are at by then, as PM_StepSlideMove. They were slid at the height they had
// in the snapshot, and one who fell past a ledge or a sill was put on it, up to 45
// units above. Who lands on the way runs on from there, up to their running speed
// again, along the floor
static qboolean CG_RP_FollowArc(rpEnt_t *e, const rpRecord_t *r, const vec3_t start, float horizon, int number, vec3_t out)
{
    vec3_t  coast, was, piece, next, lifted;
    float   to = 0;
    trace_t tr;

    VectorCopy(start, out);
    VectorClear(was);
    while (to < horizon) {
        const float from   = to;
        float       landed = -1; // the share of the piece they are in the air for
        float       made, down;

        to = Q_min(from + Q_max(RP_ARC_MSEC, horizon / RP_ARC_MAX), horizon);
        RP_PredictAir(&e->rp, to, coast);
        VectorSubtract(coast, was, piece);
        VectorCopy(coast, was);
        down = piece[2];
        if (from == 0) {
            piece[2] -= 1;
        }
        VectorAdd(out, piece, next);
        CG_Trace(&tr, out, e->mins, e->maxs, next, number, MASK_PLAYERSOLID, qtrue, qfalse, "CG_RP_FollowArc");
        if (tr.startsolid || tr.allsolid) {
            return qfalse;
        }
        if (tr.fraction < 1.0f && !r->jumpIn && down < 0 && tr.plane.normal[2] >= RP_WALK_NORMAL) {
            VectorCopy(tr.endpos, next);
            landed = tr.fraction;
        } else if (tr.fraction < 1.0f) {
            made = CG_RP_Slide(e, out, piece, number, next);
            if (made < 0) {
                return qfalse;
            }
            VectorCopy(out, lifted);
            lifted[2] += RP_STEPSIZE;
            if (made < 0.999f && down <= 0 && CG_RP_Slide(e, lifted, piece, number, lifted) > made) {
                vec3_t under;

                VectorCopy(lifted, under);
                under[2] -= RP_STEPSIZE;
                CG_Trace(&tr, lifted, e->mins, e->maxs, under, number, MASK_PLAYERSOLID, qtrue, qfalse, "CG_RP_FollowArc");
                if (!tr.startsolid && !tr.allsolid && tr.fraction < 1.0f && tr.plane.normal[2] >= RP_WALK_NORMAL) {
                    VectorCopy(tr.endpos, next);
                    landed = r->jumpIn ? -1.0f : 1.0f;
                }
            }
        }
        VectorCopy(next, out);
        if (landed >= 0) {
            float run[2];

            // (who drops into water is slowed by it from there)
            RP_PredictLanded(&e->rp, from + (to - from) * landed, horizon, 0, CG_RP_WaterLevel(out, r->obs.legs.crouch), run);
            CG_RP_RunOn(e, out, run, number);
            break;
        }
    }
    return qtrue;
}

// Added: a player who jumps against a crate or a sill gets onto it when they stop
// rising, if its top is within a step of their feet by then (PM_StepSlideMove
// steps up on the way down only), or lands on it. The wall has taken their speed,
// so the prediction had them fall down in front of it. Of those who touch one they
// face 82 to 88 % do get onto it on recorded matches; not one who holds no keys,
// jumping on the spot. Once for each snapshot
static void CG_RP_FindMount(rpEnt_t *e, const rpRecord_t *r, int number)
{
    static const float ways[3] = {0, 45, -45};
    const float        g       = e->rp.gravity;
    const float        vz      = r->obs.velocity[2];
    const float        rise    = vz > 0 ? vz * vz / (2 * g) : 0;
    vec3_t             from, start, end, way;
    trace_t            tr;

    e->mountFrom = r->obs.serverTime;
    e->mounts    = 0;
    if (r->jumpIn || vz < -RP_MOUNT_FALL || !e->rp.airPush) {
        return;
    }
    VectorCopy(r->obs.origin, from);
    for (int i = 0; i < 3; i++) {
        const float yaw = (r->obs.yaw + ways[i]) * (float)(M_PI / 180);
        float       top;

        VectorSet(way, cosf(yaw), sinf(yaw), 0);
        VectorCopy(from, start);
        start[2] += 1;
        VectorMA(start, RP_MOUNT_TOUCH, way, end);
        CG_Trace(&tr, start, e->mins, e->maxs, end, number, MASK_PLAYERSOLID, qtrue, qfalse, "CG_RP_FindMount");
        if ((tr.startsolid || tr.allsolid) && !i && CG_RP_Unstick(e, from, number)) {
            VectorSet(start, from[0], from[1], start[2]);
            VectorMA(start, RP_MOUNT_TOUCH, way, end);
            CG_Trace(&tr, start, e->mins, e->maxs, end, number, MASK_PLAYERSOLID, qtrue, qfalse, "CG_RP_FindMount");
        }
        if (tr.startsolid || tr.allsolid) {
            return;
        }
        if (tr.fraction == 1.0f || fabsf(tr.plane.normal[2]) > 0.3f || DotProduct(tr.plane.normal, way) > -0.7f) {
            continue;
        }
        // over its edge, a step above where their feet will be
        VectorMA(from, 2 * RP_MOUNT_TOUCH, way, start);
        start[2] = r->obs.origin[2] + rise + RP_STEPSIZE;
        VectorCopy(start, end);
        end[2] = r->obs.origin[2];
        CG_Trace(&tr, start, e->mins, e->maxs, end, number, MASK_PLAYERSOLID, qtrue, qfalse, "CG_RP_FindMount");
        if (tr.startsolid || tr.allsolid || tr.fraction == 1.0f || tr.plane.normal[2] < RP_WALK_NORMAL) {
            continue;
        }
        top        = tr.endpos[2];
        e->mounts  = 1;
        e->mountZ  = top;
        e->mountAt = vz > 0 ? vz / g * 1000 : 0;
        if (top < r->obs.origin[2] + rise) {
            // the rest of the way down to it
            const float down = Q_max(0.0f, -vz);

            e->mountAt += (sqrtf(down * down + 2 * g * (r->obs.origin[2] + rise - top)) - down) / g * 1000;
        }
        return;
    }
}

// how much of a player's speed along the ground goes sideways on this floor, and
// how steep it is on their way
static float CG_RP_Slope(const vec3_t normal, const float way[2], float *rise)
{
    *rise = normal[2] > 0 ? -(normal[0] * way[0] + normal[1] * way[1]) / normal[2] : 0;
    return 1 / sqrtf(1 + *rise * *rise);
}

// how much of the move x units on ground with this share take, and no more than most
// of it: then x is what it makes. pace is their speed of what they get to on this
// ground: at a bend it stays what it was sideways, and then friction takes what is too
// much for steeper ground, or comes back what flatter ground lets them have (PM_Friction,
// PM_Accelerate). msec: a unit of the move
static float CG_RP_SlopeNeed(float *x, float share, float *pace, float msec, float most)
{
    float made = 0, used = 0;

    while (made < *x - 0.0001f) {
        float step = fabsf(*pace - 1) > 0.001f ? Q_min(2.0f, *x - made) : *x - made;
        float need = step / (share * *pace);

        if (used + need > most) {
            step *= (most - used) / need;
            *x = made + step;
            return most;
        }
        made += step;
        used += need;
        if (*pace > 1) {
            *pace = Q_max(1.0f, *pace - RP_SLOPE_FRICTION * *pace * need * msec * 0.001f);
        } else {
            *pace = Q_min(1.0f, *pace + (RP_SLOPE_ACCEL - RP_SLOPE_FRICTION * *pace) * need * msec * 0.001f);
        }
    }
    return used;
}

// Added (cg_remotePredictionPlace): the move d along the floor, in pieces of
// RP_FLOORSTEP and the rest last. d is as far as they get on level ground: each piece
// takes the time its own ground needs, and where that bends within one is told by how
// high it ends.
// 1: on the floor; 0: it dropped away, *left of the move remains; -1: stuck
static int CG_RP_WalkSlopes(rpEnt_t *e, vec3_t pos, const float d[2], float dist, float horizon, int number, float *left)
{
    const float way[2] = {d[0] / dist, d[1] / dist}, msec = horizon / dist;
    float       rise, share, pace = 1;
    vec3_t      normal;

    VectorCopy(e->ground, normal);
    share = CG_RP_Slope(normal, way, &rise);
    pace = (e->groundShare > 0 ? e->groundShare : 1) / share;

    for (int i = 0; i < RP_FLOORMAX && (*left > 0.001f || !i); i++) {
        const float len = (i == RP_FLOORMAX - 1 || *left < RP_FLOORSTEP) ? *left : (float)RP_FLOORSTEP;
        const float riseWas = rise, shareWas = share;
        float       bend = 0, rest, used;
        vec3_t      was, piece;
        int         res;

        VectorCopy(pos, was);
        VectorSet(piece, way[0] * len, way[1] * len, 0);
        res   = CG_RP_WalkPiece(e, pos, piece, number, normal);
        if (res < 0) {
            return -1;
        }
        share = CG_RP_Slope(normal, way, &rise);
        if (fabsf(riseWas - rise) > 0.01f) {
            bend = Q_max(0.0f, Q_min(len, (pos[2] - was[2] - rise * len) / (riseWas - rise)));
        }
        if (res > 0 && fabsf(riseWas - rise) > 0.01f) {
            // at an edge down they stand on it until all of the box is past: back at the
            // height behind it, it is in the way. Up a step onto a slope, that begins there
            const int down = rise < riseWas;
            trace_t   tr;
            vec3_t    here, there;

            VectorSet(here, was[0], was[1], (down ? pos[2] : was[2]) + 1);
            VectorSet(there, pos[0], pos[1], here[2]);
            if (down) {
                CG_Trace(&tr, there, e->mins, e->maxs, here, number, MASK_PLAYERSOLID, qtrue, qfalse, "CG_RP_WalkSlopes");
            } else {
                CG_Trace(&tr, here, e->mins, e->maxs, there, number, MASK_PLAYERSOLID, qtrue, qfalse, "CG_RP_WalkSlopes");
            }
            if (!tr.startsolid && !tr.allsolid && tr.fraction < 1 && (down || tr.plane.normal[2] < RP_WALK_NORMAL)) {
                bend = Q_max(bend, len * (down ? 1 - tr.fraction : tr.fraction));
            }
        }
        rest = len - bend;
        used = CG_RP_SlopeNeed(&bend, shareWas, &pace, msec, *left);
        if (used < *left) {
            pace = pace * shareWas / share;
            used += CG_RP_SlopeNeed(&rest, share, &pace, msec, *left - used);
        } else {
            rest = 0;
        }
        if (bend + rest < len - 0.001f) {
            // the last one, not all the way
            VectorCopy(was, pos);
            VectorSet(piece, way[0] * (bend + rest), way[1] * (bend + rest), 0);
            res = CG_RP_WalkPiece(e, pos, piece, number);
        }
        *left -= used;
        if (res <= 0) {
            return res;
        }
    }
    *left = 0;
    return 1;
}

// from the player's server position toward the prediction: slides along walls,
// steps up stairs when blocked, and settles on the floor (or follows gravity
// in the air). floorAhead: the floor RP_EASE_MSEC further on, for the ease.
static void CG_RP_Place(rpEnt_t *e, const rpRecord_t *r, const float d[2], float horizon, int number, vec3_t out, float *floorAhead)
{
    float   here;
    trace_t tr;
    vec3_t  from, start, end, move, stepped;
    float   f;

    if (!floorAhead) {
        floorAhead = &here;
    }
    // sideways, a unit above the ground
    VectorCopy(r->obs.origin, from);
    VectorCopy(from, start);
    start[2] += 1;
    VectorSet(move, d[0], d[1], 0);
    if (s_place && r->air) {
        // Added (cg_remotePredictionPlace): in the air, first straight to where
        // the coast ends. Sideways at the starting height and then down, as
        // below, a falling player's head met an overhang they pass under
        vec3_t coast;

        if (e->mountFrom != r->obs.serverTime) {
            CG_RP_FindMount(e, r, number);
        }
        if (e->mounts && horizon > e->mountAt) {
            float run[2];

            RP_PredictAir(&e->rp, e->mountAt, coast);
            coast[2] = 0;
            if (CG_RP_Slide(e, start, coast, number, out) < 0) {
                VectorCopy(start, out);
            }
            out[2] = e->mountZ;
            RP_PredictLanded(&e->rp, e->mountAt, horizon, 1, CG_RP_WaterLevel(out, r->obs.legs.crouch), run);
            CG_RP_RunOn(e, out, run, number);
            *floorAhead = out[2];
            return;
        }
        RP_PredictAir(&e->rp, horizon, coast);
        VectorAdd(start, move, end);
        end[2] = r->obs.origin[2] + coast[2];
        CG_Trace(&tr, start, e->mins, e->maxs, end, number, MASK_PLAYERSOLID, qtrue, qfalse, "CG_RP_Place");
        if ((tr.startsolid || tr.allsolid) && CG_RP_Unstick(e, from, number)) {
            VectorSet(start, from[0], from[1], start[2]);
            VectorSet(end, start[0] + move[0], start[1] + move[1], end[2]);
            CG_Trace(&tr, start, e->mins, e->maxs, end, number, MASK_PLAYERSOLID, qtrue, qfalse, "CG_RP_Place");
        }
        if (!tr.startsolid && !tr.allsolid) {
            if (tr.fraction == 1.0f) {
                VectorCopy(end, out);
                *floorAhead = out[2];
                return;
            }
            // Added: a fall is an arc, and the straight way to its end cuts
            // through the edge they just left: they were drawn standing on it,
            // and up to 50 units lower from one frame to the next once the way
            // was clear
            if (horizon > 0 && CG_RP_FollowArc(e, r, start, horizon, number, out)) {
                *floorAhead = out[2];
                return;
            }
        }
    }
    f = CG_RP_Slide(e, start, move, number, out);
    if (f < 0 && s_place && CG_RP_Unstick(e, from, number)) {
        VectorSet(start, from[0], from[1], start[2]);
        f = CG_RP_Slide(e, start, move, number, out);
    }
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
        vec3_t coast;

        // Changed: a takeoff animation tells of the jump before it has its
        // speed (remote_predict.h, RP_JUMP_DELAY): the player stays down until
        // then and goes up as the jump will. Before, they were drawn on the
        // ground until the next snapshot, up to 40 units under the server's.
        // (RP_PredictAir)
        RP_PredictAir(&e->rp, horizon, coast);
        VectorCopy(out, start);
        VectorCopy(out, end);
        end[2] = r->obs.origin[2] + coast[2];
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
        // (Added: and level it is, at both ends: from one slope to the next the height can be the same)
        if (!tr.startsolid && !tr.allsolid && tr.fraction < 1.0f && fabsf(tr.endpos[2] - r->obs.origin[2]) < 0.25f
            && (!s_place || (tr.plane.normal[2] > RP_LEVEL_NORMAL && e->ground[2] > RP_LEVEL_NORMAL))) {
            out[2] = tr.endpos[2];
            goto ahead;
        }
    }
    {
        const float dist = sqrtf(d[0] * d[0] + d[1] * d[1]);
        int         n    = (int)ceilf(dist / RP_FLOORSTEP);
        int         onFloor = 1, res = 1;
        float       left    = dist;
        vec3_t      pos, piece;

        if (n < 1) {
            n = 1;
        } else if (n > RP_FLOORMAX) {
            n = RP_FLOORMAX;
        }
        VectorCopy(from, pos);
        VectorSet(piece, d[0] / n, d[1] / n, 0);
        if (s_place && dist > 0) {
            res     = CG_RP_WalkSlopes(e, pos, d, dist, horizon, number, &left);
            onFloor = res != 0;
            n       = res ? 0 : (int)Q_min(ceilf(left / RP_FLOORSTEP), (float)RP_FLOORMAX); // the rest, off a ledge
        }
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
        if (res < 0 && VectorCompare(pos, from)) {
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
    if (floorAhead != &here && horizon > 1.0f && (d[0] != 0.0f || d[1] != 0.0f)) {
        vec3_t pos, piece;

        VectorCopy(out, pos);
        VectorSet(piece, d[0] * (RP_EASE_MSEC / horizon), d[1] * (RP_EASE_MSEC / horizon), 0);
        if (CG_RP_WalkPiece(e, pos, piece, number) > 0) {
            *floorAhead = pos[2];
        }
    }
}

// Added (cg_remotePredictionPlace): is the way to that step of the path on open level
// ground? Looked at some steps further on, twice a snapshot: when nothing is in the way
// until there and the floor is as high as here, that holds for every step before too, as
// CG_RP_Place would find with traces of its own for each (its quick way for level ground)
static qboolean CG_RP_Level(rpEnt_t *e, const rpRecord_t *r, int step, int number, vec3_t out)
{
    const float *to = e->gridTo[step - e->gridStep];

    if (!e->levelTo || (e->levelTo > 0 && step > e->levelTo)) {
        const int last = Q_min(step + RP_LEVEL, RP_PATH_STEPS);
        trace_t   tr;
        vec3_t    start, move, end;

        e->levelTo = -1;
        RP_PredictStep(&e->rp, last, e->levelMove);
        VectorSet(start, r->obs.origin[0], r->obs.origin[1], r->obs.origin[2] + 1);
        VectorSet(move, e->levelMove[0], e->levelMove[1], 0);
        if (CG_RP_Slide(e, start, move, number, end) >= 0.999f) {
            VectorCopy(end, start);
            end[2] = r->obs.origin[2] - RP_STEPSIZE - 2;
            CG_Trace(&tr, start, e->mins, e->maxs, end, number, MASK_PLAYERSOLID, qtrue, qfalse, "CG_RP_Level");
            if (!tr.startsolid && !tr.allsolid && tr.fraction < 1 && fabsf(tr.endpos[2] - r->obs.origin[2]) < 0.25f
                && tr.plane.normal[2] > RP_LEVEL_NORMAL && e->ground[2] > RP_LEVEL_NORMAL) {
                e->levelTo = last;
                e->levelZ  = tr.endpos[2];
            }
        }
    }
    if (step > e->levelTo) {
        return qfalse;
    }
    // off the straight way there, as they turn or double back: only between here and
    // there, and by no more to the side than the floor and a wall leave
    const float len2 = e->levelMove[0] * e->levelMove[0] + e->levelMove[1] * e->levelMove[1];
    const float dot  = to[0] * e->levelMove[0] + to[1] * e->levelMove[1];
    if ((len2 == 0.0f && (to[0] != 0.0f || to[1] != 0.0f)) || dot < 0.0f || dot > len2
        || Square(to[0] * e->levelMove[1] - to[1] * e->levelMove[0]) > 0.25f * len2) {
        return qfalse;
    }
    VectorSet(out, r->obs.origin[0] + to[0], r->obs.origin[1] + to[1], e->levelZ);
    return qtrue;
}

// Added (cg_remotePredictionPlace): the place between those at the two steps of the
// path around this time. The path is straight between them, so on open ground this is
// the same; but the way over the map to it is walked once in RP_PATH_STEP ms, not once
// a frame, which was most of what a player cost at a high frame rate. The floor ahead
// is the one at the steps to come, which are needed soon anyway
static void CG_RP_PlaceBetween(rpEnt_t *e, const rpRecord_t *r, const float d[2], float horizon, int number, vec3_t out, float *floorAhead)
{
    const float at    = horizon / RP_PATH_STEP;
    const int   count = r->air ? 2 : RP_GRID;
    int         step, known = 0; // of the places

    if (!s_place || !(at >= 0.0f) || at >= (float)(RP_PATH_STEPS - RP_GRID + 1)) {
        CG_RP_Place(e, r, d, horizon, number, out, floorAhead);
        return;
    }
    step = (int)at;
    if (e->gridFrom == r->obs.serverTime && step >= e->gridStep && step < e->gridStep + count) {
        known = count - (step - e->gridStep);
        if (step > e->gridStep) {
            memmove(e->grid, &e->grid[step - e->gridStep], known * sizeof(e->grid[0]));
            memmove(e->gridTo, &e->gridTo[step - e->gridStep], known * sizeof(e->gridTo[0]));
        }
    }
    if (e->gridFrom != r->obs.serverTime) {
        e->levelTo = 0;
    }
    e->gridFrom = r->obs.serverTime;
    e->gridStep = step;
    for (int i = known; i < count; i++) {
        RP_PredictStep(&e->rp, step + i, e->gridTo[i]);
        if (!r->air && CG_RP_Level(e, r, step + i, number, e->grid[i])) {
            continue;
        }
        if (i && !r->air && e->gridTo[i][0] == e->gridTo[i - 1][0] && e->gridTo[i][1] == e->gridTo[i - 1][1]) {
            VectorCopy(e->grid[i - 1], e->grid[i]); // they stand
            continue;
        }
        CG_RP_Place(e, r, e->gridTo[i], (float)((step + i) * RP_PATH_STEP), number, e->grid[i], NULL);
    }
    for (int i = 0; i < 3; i++) {
        out[i] = e->grid[0][i] + (at - step) * (e->grid[1][i] - e->grid[0][i]);
    }
    *floorAhead = r->air ? out[2]
                         : e->grid[RP_GRID_AHEAD][2] + (at - step) * (e->grid[RP_GRID_AHEAD + 1][2] - e->grid[RP_GRID_AHEAD][2]);
}

// where we drew a player this frame, kept under the server frame its target
// time (cg.time + lead) is nearest, if nearer than before
static void CG_RP_RecordDrawn(rpEnt_t *e, const vec3_t pos, const rpRecord_t *r, float lead)
{
    const int    fm     = s_server.frameMsec;
    const double target = s_frameMoment + lead; // (CG_RP_UpdateEntity says why double)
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

// Precomputed per-frame exponential decay factors (all depend only on s_frameMsec and smooth cvar)
static struct {
    qboolean valid;
    float    frameMsec;
    float    smoothVal;
    float    face;
    float    leave;
    float    lean;
    float    ease;
    float    smooth;
    float    pose;
} s_decays;

static void CG_RP_UpdateDecays(void)
{
    const float smoothVal = cg_remotePredictionSmooth ? cg_remotePredictionSmooth->value : 0.0f;

    if (s_decays.valid && s_decays.frameMsec == s_frameMsec && s_decays.smoothVal == smoothVal) {
        return;
    }
    s_decays.valid     = qtrue;
    s_decays.frameMsec = s_frameMsec;
    s_decays.smoothVal = smoothVal;
    s_decays.face      = expf(-(1.0f / RP_FACE_MSEC) * s_frameMsec);
    s_decays.leave     = expf(-(1.0f / RP_LEAVE_MSEC) * s_frameMsec);
    s_decays.lean      = expf(-(1.0f / RP_LEAN_MSEC) * s_frameMsec);
    s_decays.ease      = expf(-(2.0f / RP_EASE_MSEC) * s_frameMsec);
    s_decays.smooth    = smoothVal > 0.0f ? expf(-s_frameMsec / smoothVal) : 0.0f;
    s_decays.pose      = expf(-s_frameMsec / RP_POSE_FADE_MSEC);
}

// Added: one frame of a change that fades in two stages of msec each: what is left
// of it (off), and how fast that goes (units a ms), exactly over the frame's time.
// Begun with the speed something was drawn moving with, it goes on without a kink
static void CG_RP_FadeSteadily(float *off, float *speed, float msec, float left)
{
    const float rate = 1.0f / msec;
    const float push = *speed + rate * *off;

    *off   = (*off + push * s_frameMsec) * left;
    *speed = (*speed - rate * push * s_frameMsec) * left;
}

// Added (cg_remotePredictionPose): the way a player faces, for the time their pose
// is drawn for, a server frame before the position's (CG_RP_PoseModel says why).
// Stock turns them from one snapshot to the next at cg.time, a lead behind: 4.4, 7.0
// and 9.4 degrees off the server's at 50, 100 and 150 ms on recorded matches. Their
// turn is run on instead, and what a new snapshot changes fades in two stages, from
// the turn they were drawn making: 3.1, 5.3 and 7.5 degrees off, and evener than
// stock's, which has a kink at every snapshot (the turn's speed changes from frame
// to frame by 14 to 17 degrees a second, 22 in stock's; stages of 30 ms are 0.2
// nearer, and less even than before the network reckoned the turn)
static void CG_RP_Face(rpEnt_t *e, const rpRecord_t *r, float horizon, qboolean fresh, centity_t *cent)
{
    float       turn;
    const float yaw = RP_PredictYaw(&e->rp, Q_max(0.0f, horizon - (float)s_server.frameMsec), &turn);

    if (fresh) {
        e->faceOff = e->faceOffSpeed = 0;
    } else if (e->faceFrom != r->obs.serverTime) {
        e->faceOff      = AngleSubtract(e->face, yaw - turn * s_frameMsec);
        e->faceOffSpeed = e->faceSpeed - turn;
    }
    CG_RP_UpdateDecays();
    CG_RP_FadeSteadily(&e->faceOff, &e->faceOffSpeed, RP_FACE_MSEC, s_decays.face);
    e->face      = yaw + e->faceOff;
    e->faceSpeed = turn + e->faceOffSpeed;
    e->faceFrom  = r->obs.serverTime;
    if (cg_remotePredictionPose->integer && !(cent->currentState.eFlags & EF_LINKANGLES)) {
        cent->lerpAngles[YAW] = AngleMod(e->face);
    }
}

// what is left of a way and the speed it is gone at: not so fast that it would
// end past it (CG_RP_FadeSteadily)
static float CG_RP_NotPast(float off, float speed, float msec)
{
    return off * speed < 0 && fabsf(speed) > fabsf(off) / msec ? -off / msec : speed;
}

// Added: a player who can't be predicted (dead, on a turret, no lead yet),
// drawn by stock's position. One who was predicted a frame ago was drawn a
// lead ahead of it, and stepped back by that, 20 to 40 units, in one frame: at
// nearly every death of someone who ran. They go over to it evenly instead. The
// dead go to where they fell, not to stock's place a lead behind, from which they
// would run up to it again, until stock's time has come to that. (Not the other
// way: when a prediction starts they are drawn there at once, no later than that)
static void CG_RP_Leave(rpEnt_t *e, const rpRecord_t *r, centity_t *cent)
{
    const qboolean drawn = s_frameCount - e->shownFrame == 1 ? qtrue : qfalse;
    const int      mode  = s_frameActive && e->deadSince && cg.time < e->deadSince ? 1 : 0;
    vec3_t         to;

    e->shownFrame = s_frameCount;
    VectorCopy(mode ? e->deadAt : cent->lerpOrigin, to);
    if (!drawn) {
        e->leaving   = 0;
        e->poseValid = 0;
    } else if (e->shownValid) {
        // just now
        e->leaving = 1;
        VectorSubtract(e->shown, to, e->leaveOff);
        VectorCopy(e->shownSpeed, e->leaveSpeed);
        if (cg_remotePredictionSmooth->value > 0) {
            // their own, without that of a correction still being faded out
            VectorMA(e->leaveSpeed, 1.0f / cg_remotePredictionSmooth->value, e->offset, e->leaveSpeed);
        }
        if (!mode && r) {
            VectorMA(e->leaveSpeed, -0.001f, r->obs.velocity, e->leaveSpeed);
        }
        e->faceOff      = AngleSubtract(e->face, cent->lerpAngles[YAW]);
        e->faceOffSpeed = CG_RP_NotPast(e->faceOff, e->faceSpeed, RP_LEAVE_MSEC);
        for (int i = 0; i < 3; i++) {
            e->leaveSpeed[i] = CG_RP_NotPast(e->leaveOff[i], e->leaveSpeed[i], RP_LEAVE_MSEC);
        }
    } else if (e->leaving && mode != e->leaveMode) {
        // stock's time has come to where they fell
        for (int i = 0; i < 3; i++) {
            e->leaveOff[i] += e->leaveTo[i] - to[i];
        }
    }
    if (e->leaving && VectorLength(e->leaveOff) > RP_LEAVE_FAR) {
        e->leaving = 0; // no lead is that long: the server moved them
    }
    e->shownValid = 0;
    e->leaveMode  = mode;
    VectorCopy(to, e->leaveTo);
    if (e->leaving) {
        CG_RP_UpdateDecays();
        for (int i = 0; i < 3; i++) {
            CG_RP_FadeSteadily(&e->leaveOff[i], &e->leaveSpeed[i], RP_LEAVE_MSEC, s_decays.leave);
        }
        CG_RP_FadeSteadily(&e->faceOff, &e->faceOffSpeed, RP_LEAVE_MSEC, s_decays.leave);
        VectorAdd(to, e->leaveOff, cent->lerpOrigin);
        if (cg_remotePredictionPose->integer && !(cent->currentState.eFlags & EF_LINKANGLES)) {
            cent->lerpAngles[YAW] = AngleMod(cent->lerpAngles[YAW] + e->faceOff);
        }
        if (!mode && VectorLength(e->leaveOff) < 0.05f && fabsf(e->faceOff) < 0.05f) {
            e->leaving = 0;
        }
    }
}

// draws them there, with what a new snapshot changed fading out, and keeps what
// was drawn. steps: a step further than they move is one of the placement
static void CG_RP_Show(rpEnt_t *e, const rpRecord_t *r, vec3_t pos, qboolean steps, centity_t *cent)
{
    float f;

    // a new snapshot moves the prediction: fade the jump out instead of popping
    if (e->shownValid && e->shownFrom != r->obs.serverTime) {
        vec3_t last;

        // where we would have drawn it now. Changed: as far on as this frame is
        // long. It was the step of the frame before again, whatever the two took:
        // after a frame of 25 ms one of 1 ms put a runner 7 units ahead, and with
        // no two frames alike every snapshot moved them by the difference
        VectorMA(e->shown, s_frameMsec, e->shownSpeed, last);
        // (Changed: a correction of more than 64 units wasn't faded, which at 200 ms
        // of ping one who dodges back makes too. After a respawn or teleport there
        // is nothing to fade from: CG_RP_Ingest)
        VectorSubtract(last, pos, e->offset);
        if (e->ladder && VectorLength(e->offset) > RP_LEAVE_FAR) {
            VectorClear(e->offset); // put there by the server, whose bit didn't tell
        }
    } else if (!e->shownValid) {
        VectorClear(e->offset);
    } else if (steps) {
        // Added: with nothing new known of them they can't step further than
        // they run or fall. One that does met the map another way than in the
        // frame before (a corner passed on its other side): fade that out too
        const float dx = pos[0] - e->placed[0], dy = pos[1] - e->placed[1], dz = pos[2] - e->placed[2];
        const float ran  = (sqrtf(e->shownSpeed[0] * e->shownSpeed[0] + e->shownSpeed[1] * e->shownSpeed[1]) + 0.1f) * s_frameMsec;
        const float fell = (fabsf(e->shownSpeed[2]) + 0.1f) * s_frameMsec;

        if (dx * dx + dy * dy > Square(RP_POP + ran)) {
            e->offset[0] += e->shownSpeed[0] * s_frameMsec - dx;
            e->offset[1] += e->shownSpeed[1] * s_frameMsec - dy;
        }
        if (r->air && fabsf(dz) > RP_POP + fell) {
            e->offset[2] += e->shownSpeed[2] * s_frameMsec - dz;
        }
    }
    VectorCopy(pos, e->placed);
    e->placedFor = s_frameMoment + s_frameLead;
    CG_RP_UpdateDecays();
    f = s_decays.smooth;
    VectorScale(e->offset, f, e->offset);
    VectorAdd(pos, e->offset, pos);

    if (!e->shownValid) {
        VectorScale(r->obs.velocity, 0.001f, e->shownSpeed);
        VectorCopy(pos, e->speedFrom);
        e->speedMsec = 0;
    } else {
        e->speedMsec += s_frameMsec;
        if (e->speedMsec >= RP_SPEED_MSEC) {
            VectorSubtract(pos, e->speedFrom, e->shownSpeed);
            VectorScale(e->shownSpeed, 1.0f / e->speedMsec, e->shownSpeed);
            VectorCopy(pos, e->speedFrom);
            e->speedMsec = 0;
        }
    }
    VectorCopy(pos, e->shown);
    e->shownValid = 1;
    e->leaving    = 0;
    e->shownFrom  = r->obs.serverTime;
    VectorCopy(pos, cent->lerpOrigin);
}

// Added: somebody on a ladder, where their climb has taken them when our shot
// runs. That is before the server frame that acks it moves them on: they climb by
// its frames, not by their commands (as the pose, CG_RP_PoseModel). They were
// drawn a lead behind, a rung or two too low. Facing and pose stay stock's
static void CG_RP_OnLadder(rpEnt_t *e, const rpRecord_t *r, centity_t *cent)
{
    const float ahead = Com_Clamp(
        0, RP_PATH_STEP * RP_PATH_STEPS, (float)(s_frameMoment - r->obs.serverTime - s_server.frameMsec) + s_frameLead
    );
    const float yaw = r->obs.yaw * (float)(M_PI / 180);
    float       up, forward;
    vec3_t      pos;

    if (s_frameCount - e->shownFrame > 1) {
        e->shownValid = 0;
        e->poseValid  = 0;
    }
    e->shownFrame = s_frameCount;
    RP_PredictLadder(e->ladder, e->ladderTime, ahead, s_server.frameMsec, &up, &forward);
    VectorSet(
        pos, r->obs.origin[0] + forward * cosf(yaw), r->obs.origin[1] + forward * sinf(yaw), r->obs.origin[2] + up
    );
    if (up < 0) {
        // no lower than the floor under where they get to (not the one they left at the top)
        trace_t tr;
        vec3_t  from;

        VectorSet(from, pos[0], pos[1], r->obs.origin[2] + 1);
        CG_Trace(&tr, from, e->mins, e->maxs, pos, cent->currentState.number, MASK_PLAYERSOLID, qtrue, qfalse, "CG_RP_OnLadder");
        if (!tr.startsolid && !tr.allsolid) {
            pos[2] = tr.endpos[2];
        }
    }
    e->easedZ = e->easingZ = pos[2];
    e->wasAir              = 1;

    // the way they face goes over to stock's
    if (!e->shownValid) {
        e->faceOff = e->faceOffSpeed = 0;
    } else if (!e->onLadder) {
        e->faceOff      = AngleSubtract(e->face, cent->lerpAngles[YAW]);
        e->faceOffSpeed = CG_RP_NotPast(e->faceOff, e->faceSpeed, RP_FACE_MSEC);
    }
    CG_RP_UpdateDecays();
    CG_RP_FadeSteadily(&e->faceOff, &e->faceOffSpeed, RP_FACE_MSEC, s_decays.face);
    if (cg_remotePredictionPose->integer && !(cent->currentState.eFlags & EF_LINKANGLES)) {
        cent->lerpAngles[YAW] = AngleMod(cent->lerpAngles[YAW] + e->faceOff);
    }
    e->onLadder  = 1;
    e->faceFrom  = r->obs.serverTime;
    e->face      = cent->lerpAngles[YAW];
    e->faceSpeed = 0;
    CG_RP_Show(e, r, pos, qfalse, cent);
}

void CG_RP_UpdateEntity(centity_t *cent)
{
    const entityState_t *es = &cent->currentState;
    const rpRecord_t    *r;
    rpEnt_t             *e;
    float                d[2], horizon, floorAhead;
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
    // (Changed: also one who has just left the snapshots, around a corner. They are
    // on the screen until cg.time comes to that, and stepped back a lead for it)
    if (s_frameActive && e->ladder && r && s_frameLead >= 0
        && e->lastServerTime >= s_latestTime - RP_GONE_FRAMES * s_server.frameMsec) {
        CG_RP_OnLadder(e, r, cent);
        return;
    }
    e->onLadder = 0;
    if (!s_frameActive || !e->usable || !r || e->lastServerTime < s_latestTime - RP_GONE_FRAMES * s_server.frameMsec
        || s_frameLead < 0) {
        CG_RP_Leave(e, r, cent);
        return;
    }
    e->rp.hold = (float)RP_Hold(&e->rp, s_frameLead);
    if (!RP_Predict(&e->rp, s_frameMoment + s_frameLead, CG_RP_MaxPush(), d, &horizon)) {
        CG_RP_Leave(e, r, cent);
        return;
    }

    // Added: someone who wasn't in the frame before (out of sight, for a moment or
    // for long) is back, not still where they were last drawn. They slid in from
    // there, when it was less than 64 units away
    if (s_frameCount - e->shownFrame > 1) {
        e->shownValid = 0;
        e->poseValid  = 0;
    }
    e->shownFrame = s_frameCount;

    CG_RP_PlaceBetween(e, r, d, horizon, es->number, pos, &floorAhead);
    e->frameTime    = cg.time;
    e->frameHorizon = horizon;

    // Changed: on the ground, ease the height onto a new step rather than
    // jumping a step in one frame (stock draws a smooth ramp between
    // snapshots). In the air, on landing and after a jump too big for a
    // staircase (a respawn or teleport) it snaps.
    if (!r->air && !e->wasAir && e->shownValid && fabsf(floorAhead - e->easedZ) <= 2 * RP_STEPSIZE) {
        // Changed: in two stages, so that the height sets off gently at each step.
        // One of 25 ms set off at full speed: up a staircase their height jerked 16
        // times a second. (Both stages exactly, over the frame's own time)
        CG_RP_UpdateDecays();
        const float rate = 2.0f / RP_EASE_MSEC, left = s_decays.ease;
        const float easing = e->easingZ - floorAhead, eased = e->easedZ - floorAhead;

        e->easedZ  = floorAhead + (eased + easing * rate * s_frameMsec) * left;
        e->easingZ = floorAhead + easing * left;
        pos[2]     = e->easedZ;
    } else {
        e->easedZ = e->easingZ = pos[2];
    }
    e->wasAir = r->air;

    CG_RP_Face(e, r, horizon, e->shownValid ? qfalse : qtrue, cent);
    CG_RP_Show(e, r, pos, qtrue, cent);
    if (cg_lagometer->integer) {
        CG_RP_RecordDrawn(e, pos, r, s_frameLead);
    }
}

// Added: where the server has another player when it runs our command of that
// serverTime, for our own movement's collision with them (CG_PredictMove): on
// the way from the newest snapshot's position to the one predicted for the
// frame a shot fires on. qfalse when they aren't predicted: the stock position.
//
// Our commands are predicted up to a ping and a server frame past the
// snapshots, but the players they are traced against stood where the snapshots
// had them: a teammate we run close behind, or one who crosses close by, was
// met 20 to 60 units behind where the server has them. The view ran into
// nothing, stuck and jumped on, as the server never saw us touch.
qboolean CG_RP_ServerOrigin(const centity_t *cent, int cmdTime, vec3_t origin)
{
    const int         number = cent->currentState.number;
    const rpEnt_t    *e;
    const rpRecord_t *r;
    double            from, to;
    float             f;

    if (!s_frameActive || cent->currentState.eType != ET_PLAYER || number < 0 || number >= RP_MAX_ENTS) {
        return qfalse;
    }
    e = &s_ents[number];
    r = RP_Newest(&e->rp);
    if (!e->usable || !e->shownValid || !r || e->lastServerTime < s_latestTime || s_moveDelay < 0
        || s_frameCount - e->shownFrame > 1 || e->onLadder) {
        return qfalse;
    }
    from = r->obs.serverTime;
    to   = e->placedFor;
    if (to <= from) {
        return qfalse;
    }
    f = (float)Com_Clamp(0, 1, (float)((cmdTime + (double)s_moveDelay - from) / (to - from)));
    for (int i = 0; i < 3; i++) {
        origin[i] = r->obs.origin[i] + f * (e->placed[i] - r->obs.origin[i]);
    }
    return qtrue;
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
    float                v[RPV_COUNT], times[RP_POSE_SLOTS], ahead, horizon, f, lean, leanNow, leanSpeed = 0;
    int                  anim[RP_POSE_SLOTS], numAnims, turning, leaning, stock;
    qboolean             left;

    if (es->number < 0 || es->number >= RP_MAX_ENTS || !model->tiki) {
        return qfalse;
    }
    e = &s_ents[es->number];
    if (!cg_remotePredictionPose->integer || !e->poseCount) {
        e->poseValid = 0;
        return qfalse;
    }
    // Added: when they are drawn without a prediction from now on (CG_RP_Leave),
    // they go from the predicted pose to stock's instead of stepping to it, legs
    // and all, in one frame. Predicted again, they have that pose at once
    left = e->frameTime != cg.time || !e->shownValid || e->ladder || e->pose[0].serverTime != e->lastServerTime ? qtrue : qfalse;
    if (!left) {
        if (e->poseStock == RP_POSE_SLOTS) {
            e->poseValid = 0;
        }
        e->poseLeft = 0;
    } else {
        e->poseLeft += s_frameMsec;
        if (!e->poseValid || e->poseLeft >= RP_LEFT_MSEC) {
            e->poseValid = 0;
            return qfalse;
        }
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
        0, RP_PATH_STEP * RP_PATH_STEPS, (float)(s_frameMoment - n->serverTime - s_server.frameMsec) + s_frameLead
    );
    horizon  = Com_Clamp(0.0f, 1000.0f, e->frameHorizon - (float)s_server.frameMsec);
    numAnims = cgi.TIKI_NumAnims(model->tiki);
    CG_RP_Anim(es->modelindex, n->slot[0].index, &legs[0]);
    CG_RP_Anim(es->modelindex, n->slot[1].index, &legs[1]);
    turning = RP_LegsTurning(&legs[0], n->slot[0].weight, &legs[1], n->slot[1].weight);
    if (!left && !turning && RP_LegsAlone(&legs[0], n->slot[0].weight, &legs[1], n->slot[1].weight)) {
        // legs that are at stock's time stay there when the hold is up within a
        // server frame: no going to the predicted time and back for less than one
        const float held = ahead + (float)(n->serverTime - e->rhythm.since)
                         + (e->poseValid && e->poseStock ? (float)s_server.frameMsec : 0.0f);

        turning = RP_RhythmDue(&e->rhythm, held, ahead, s_server.frameMsec);
    }
    stock = left ? RP_POSE_SLOTS : turning ? 2 : 0;

    // the animations: the two crossblending pairs, the torso's share, and their times
    for (int pair = 0; pair < RP_POSE_SLOTS; pair += 2) {
        if (pair < stock) {
            v[pair]     = model->frameInfo[pair].weight;
            v[pair + 1] = model->frameInfo[pair + 1].weight;
        } else if (p) {
            RP_PredictBlend(&p->slot[pair], &n->slot[pair], s_server.frameMsec, ahead, &v[pair]);
        } else {
            v[pair]     = n->slot[pair].weight;
            v[pair + 1] = n->slot[pair + 1].weight;
        }
    }
    v[RPV_ACTION] = left ? model->actionWeight : n->actionWeight;
    if (p && !left) {
        v[RPV_ACTION] = Com_Clamp(
            0, 1, n->actionWeight + (n->actionWeight - p->actionWeight) * ahead / s_server.frameMsec
        );
    }
    for (int i = 0; i < RP_POSE_SLOTS; i++) {
        const int index = n->slot[i].index;

        if (i >= stock && n->slot[i].weight > 0 && index >= 0 && index < numAnims) {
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
    if (left) {
        // stock's
        lean = es->bone_angles[RP_PELVIS_BONE][ROLL];
        if (cent->interpolate && cent->nextState.bone_tag[RP_PELVIS_BONE] == es->bone_tag[RP_PELVIS_BONE]) {
            lean = LerpAngle(lean, cent->nextState.bone_angles[RP_PELVIS_BONE][ROLL], cg.frameInterpolation);
        }
        lean = es->bone_tag[RP_PELVIS_BONE] >= 0 ? AngleNormalize180(lean) / RP_LEAN_PELVIS : 0;
    }
    leaning = fabsf(leanNow) > 0.01f || (p && fabsf(p->roll[RP_PELVIS_BONE]) > 0.01f);
    if (p && leaning && !left) {
        // bg_pmove's lean, with the settings CG_PredictPlayerState gives our own
        const float prev = p->roll[RP_PELVIS_BONE] / RP_LEAN_PELVIS;

        if (cg_protocol >= PROTOCOL_MOHTA_MIN) {
            lean      = RP_PredictLean(prev, leanNow, horizon, 45.0f, 6.0f, 2.0f, 8.5f);
            leanSpeed = RP_PredictLean(prev, leanNow, horizon + RP_PATH_STEP, 45.0f, 6.0f, 2.0f, 8.5f) - lean;
        } else if (cgs.gametype != GT_SINGLE_PLAYER) {
            lean      = RP_PredictLean(prev, leanNow, horizon, 40.0f, 10.0f, 4.0f, 15.0f);
            leanSpeed = RP_PredictLean(prev, leanNow, horizon + RP_PATH_STEP, 40.0f, 10.0f, 4.0f, 15.0f) - lean;
        }
        leanSpeed /= RP_PATH_STEP;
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
        const int moved = e->poseFrom != n->serverTime || stock != e->poseStock;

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
        if (moved) {
            e->poseOffset[RPV_ACTION] = e->poseShown[RPV_ACTION] - v[RPV_ACTION];
        }
        if (e->poseFrom != n->serverTime || (left && e->poseStock != RP_POSE_SLOTS)) {
            e->leanOff      = e->poseShown[RPV_LEAN] - (lean - leanSpeed * s_frameMsec);
            e->leanOffSpeed = e->leanSpeed - leanSpeed;
        }
        if (stock != e->poseStock) {
            // the legs go to stock's time or come back from it, or all go
            for (int i = 0; i < Q_max(stock, e->poseStock); i++) {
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
        e->leanOff = e->leanOffSpeed = 0;
    }
    CG_RP_UpdateDecays();
    f = s_decays.pose;
    for (int i = 0; i < RPV_COUNT; i++) {
        if (i == RPV_LEAN) {
            // Changed: in two stages, from the speed the lean was drawn moving with,
            // as near to the server's as one stage of 30 ms and with half its
            // jerks: players lean 40 % of the time on recorded matches
            CG_RP_FadeSteadily(&e->leanOff, &e->leanOffSpeed, RP_LEAN_MSEC, s_decays.lean);
            v[i] += e->leanOff;
            e->leanSpeed = leanSpeed + e->leanOffSpeed;
        } else {
            e->poseOffset[i] *= f;
            v[i] += e->poseOffset[i];
        }
        e->poseShown[i] = v[i];
    }
    e->poseValid   = 1;
    e->poseFrom    = n->serverTime;
    e->poseStock   = stock;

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

static vec3_t s_look;       // the view of the last picture, without the recoil
static bool   s_attackDown; // and whether its newest command held the button

// A click's packet goes out before its picture is drawn, with the last picture's aim. The server
// fires the click with it (g_clickTime), so what the mouse did since is added
void CG_RP_ClickAngles(vec3_t eyeAngles)
{
    usercmd_t cmd;

    if (!cgs.clickTime || !s_frameActive || s_attackDown || !cgi.GetUserCmd(cgi.GetCurrentCmdNumber(), &cmd)
        || !(cmd.buttons & BUTTON_ATTACKLEFT)) {
        return;
    }
    cgi.GetViewUserCmd(&cmd);
    for (int i = 0; i < 3; i++) {
        eyeAngles[i] += AngleSubtract(SHORT2ANGLE(cmd.angles[i]), s_look[i]);
    }
}

static void CG_RP_ClickLook(void)
{
    usercmd_t cmd;

    s_attackDown = cgi.GetUserCmd(cgi.GetCurrentCmdNumber(), &cmd) && (cmd.buttons & BUTTON_ATTACKLEFT);
    cgi.GetViewUserCmd(&cmd);
    for (int i = 0; i < 3; i++) {
        s_look[i] = SHORT2ANGLE(cmd.angles[i]);
    }
}

// The shooter's lead from our own commands: each one made since the last
// picture with the time of the frame that made it (cl_movefps makes commands
// in frames of their own between pictures; a late frame makes them itself),
// then this picture's time. The step is the client's (CL_CmdInterval).
static void CG_RP_ClickFrame(float fraction)
{
    const int cur  = cgi.GetCurrentCmdNumber();
    const int rate = (int)Com_Clamp(85, 125, cl_movefps->integer);
    usercmd_t cmd;

    // 100 ms of pictures have 13 commands at most: past that is a hitch, which measures nothing
    for (int n = Q_max(s_clickLead.lastCmd + 1, cur - 15); n <= cur; n++) {
        if (cgi.GetUserCmd(n, &cmd)) {
            RP_ClickCmd(&s_clickLead, cmd.serverTime, cgi.GetUserCmdFrameTime(n));
        }
    }
    RP_ClickFrame(
        &s_clickLead,
        cg.time,
        fraction,
        cl_movefps->integer > 0 ? 1000 / rate : 0,
        cl_movesubgrid->integer > 0
    );
    s_clickLead.lastCmd = cur;
}

void CG_RP_BeginFrame(void)
{
    const bool multiplayer = cgs.gametype != GT_SINGLE_PLAYER && !cg.demoPlayback;
    int        latest, n;
    float      fraction; // the part of cg.time's millisecond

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

    const int frameMsec = CG_RP_FrameMsec();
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
        // A server can change sv_fps without a map restart. Discard samples
        // taken on the old clock when the next valid snapshot arrives.
        if (s_readGap || s_server.frameMsec != frameMsec) {
            s_server.frameMsec = frameMsec;
            s_frameActive      = qfalse; // no drawings from this clock for the lagometer yet
            memset(s_ents, 0, sizeof(s_ents));
            RP_LeadReset(&s_lead);
            RP_ClickReset(&s_clickLead);
            s_moveDelay = -1;
            s_readGap   = qfalse;
        }
        CG_RP_Ingest(snap, (n == latest || snap->serverTime >= s_latestTime) && CG_RP_Active() ? qtrue : qfalse);
    }
    s_lastSnapNum = latest;

    fraction = cgi.GetRenderTimeFraction();
    CG_RP_ClickFrame(fraction);
    s_place       = cg_remotePredictionPlace->integer != 0;
    s_frameActive = CG_RP_Active();
    s_frameLead   = s_frameActive ? CG_RP_Lead() : -1;
    CG_RP_ClickLook();

    // the client lets neither the time nor its part go back; a new game's does
    s_frameMsec   = (float)Com_Clamp(0, 1000, (float)((double)cg.time + fraction - s_frameMoment));
    s_frameMoment = (double)cg.time + fraction;
    s_frameCount++;
    CG_RP_UpdateDecays();
}
