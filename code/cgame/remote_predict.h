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

// remote_predict.h: remote prediction's model (Added; Project: Omaha's
// qcommon/remote_predict.cpp, copied with notuern's permission). No engine
// state, so it is unit tested (tests/test_remote_predict.cpp); the cgame's
// side is cg_remotepredict.cpp.
//
// Stock servers have no lag compensation: a shot is traced on the server frame
// after the shooter's command arrives, against where everyone is then. Each
// snapshot gives a remote player's exact velocity at their exact last command
// time. Between two snapshots the keys they held (at most one switch) must turn
// the old velocity into the new one under the real movement physics, which
// tells the keys they hold now. The prediction runs those keys forward, and
// beside them what the player may do instead (let go, turn on, strafe the other
// way), and draws the mean of those moves, each weighted by how often players in
// that state made it (RP_Shares, fitted on recorded matches).

#pragma once

#ifdef __cplusplus
extern "C" {
#endif

#define RP_RECENT     16  // window for command timing and stalls
#define RP_PATH_STEP  8   // ms per simulated command
#define RP_PATH_STEPS 64  // so paths reach 512 ms
#define RP_FACTS_NOW  49  // what the shares of the moves are told of a player now,
#define RP_SIDED      26  // from here on what has a left and a right: the walls, their turn and strafe
#define RP_PAST       5   // how they moved and turned at so many snapshots, the newest first,
#define RP_HISTORY    (RP_PAST * 5 + 1) // at 100 Hz each 50 ms interval spans five records, plus the starting point
#define RP_PAST_FACTS 8   // each with so many facts
#define RP_BODY_FACTS 9   // what their torso does (RPT_COUNT more) and for how long, how long ago they fired, stood,
                          // moved and were in the air, how fast they run and climb, and what the legs do,
#define RP_LOOK_FACTS 20  // and what they look at, how they lean, and who is near them
#define RP_FACTS      (RP_FACTS_NOW + RP_PAST * RP_PAST_FACTS + RPT_COUNT + RP_BODY_FACTS + RP_LOOK_FACTS)
#define RP_KNOTS      8   // the shares are known at so many times ahead (rpKnots), and go straight between them
#define RP_OUT        (RPM_COUNT + 3) // the shares, a shift along and across the way they face, and how that turns on
#define RP_HOLDS      2   // how much earlier a run ends is known at the last so many of them (RP_Hold)
#define RP_RAYS       9   // ways around a runner in which the walls are looked for: 90 degrees to their right
                          // to 90 to their left of the way they go, every 22.5
#define RP_RAY_REACH  200 // that far (units)
// A jump (Added): mike_legs.st's jump states start the takeoff animation and
// give the jump its speed that much later ("commanddelay 0.05 jump 56"), so the
// snapshot with the animation tells of the jump before the player leaves the ground
#define RP_JUMP_DELAY  50 // ms
#define RP_JUMP_HEIGHT 56 // units: the speed is sqrt(2 * gravity * height)

// legs animation classes and key directions (RP_ClassifyAnim)
enum { RPL_NONE, RPL_IDLE, RPL_MOVE, RPL_JUMP, RPL_FALL, RPL_LAND, RPL_WALLRUN, RPL_DEAD, RPL_OTHER };
enum { RPD_NONE, RPD_FWD, RPD_BACK, RPD_LEFT, RPD_RIGHT };
// what somebody on a ladder does, by the torso's animation (RP_PredictLadder)
enum { RPC_NONE, RPC_HOLD, RPC_UP, RPC_DOWN, RPC_GETON, RPC_GETOFF, RPC_GETON_DOWN, RPC_GETOFF_DOWN };

// what the torso does (RP_ClassifyAnim): who fires, reloads or changes weapons moves another way
enum { RPT_NONE, RPT_FIRE, RPT_RELOAD, RPT_RECHAMBER, RPT_RAISE, RPT_LOWER, RPT_CHARGE, RPT_PAIN, RPT_BASH, RPT_COUNT };

typedef struct {
    int cls;
    int dir;
    int crouch;
    int run;
    int takeoff; // a jump's takeoff animation
    int ladder;  // RPC_UP..: one of the ladder's
    int torso;   // RPT_FIRE..: one of the torso's
} rpAnim_t;

// Classifies a player animation by name, from the right: <prefix>_<stand|crouch>_<run|walk>_<dir>
void RP_ClassifyAnim(const char *name, rpAnim_t *out);

// what the server runs, learned from the players
// The moves a player may make from their newest record on
enum {
    RPM_KEEP,     // the keys held, their turn dying out
    RPM_COAST,    // the velocity as it is
    RPM_STOP,     // no keys
    RPM_STRAIGHT, // the keys held, no turn
    RPM_FLIP,     // strafing the other way
    RPM_DROP,     // the strafe key of a diagonal let go
    RPM_TURN,     // the keys held, turning on for longer
    RPM_SWEEP,    // the same at the mean turn of the last two snapshots
    RPM_LEFT,     // the keys held, turning off to the left
    RPM_RIGHT,    // or to the right
    RPM_COUNT
};

// Shared by all players on this server. Speeds are in units per second,
// newest first. Zero marks an unused sample.
typedef struct {
    unsigned short sample[6];
} rpSpeeds_t;

typedef struct {
    rpSpeeds_t forward; // straight runs also identify the server's PM_CmdScale
    rpSpeeds_t run, walk;
} rpWeapon_t;

#define RP_WEAPONS 1024
typedef struct {
    rpWeapon_t weapon[RP_WEAPONS];
    float      strafeStock, strafeOld;
} rpLearn_t;

typedef struct {
    int        oldCmdScale; // upstream OpenMoHAA's PM_CmdScale (faster backpedal and strafe)
    int        frameMsec;   // 1000 / sv_fps
    float      gravity;     // units/s2, 0: 800
    rpLearn_t *learn;       // optional shared weapon measurements
} rpServer_t;

// another player near them
typedef struct {
    int   there;
    float at[2];       // from them (units)
    float velocity[2];
} rpOther_t;

// one snapshot of one player
typedef struct {
    int      serverTime;
    int      trTime; // their last command time; 0 when the server doesn't send it
    float    origin[3];
    float    velocity[3];
    float    yaw;
    rpAnim_t legs;     // the newest legs animation
    int      runSpeed; // their weapon's run speed on this server
    int      reset;    // teleported, respawned or changed model: forget the past
    int      teleportBit;
    float    wall[RP_RAYS]; // how near a wall is that way: 0 none within RP_RAY_REACH, 1 touched
    int      level;    // the velocity is what it would be on level ground (CG_RP_Ground)
    int      onSlope;  // so fast up or down that only a floor as steep as that tells it from the air
    int      onGround; // standing on a walkable floor while a jump or fall animation is still finishing
    int      stumbled; // a step under a low ceiling took their speed, not they (CG_RP_Stumbled)
    int      water; // how deep they stand in water, as bg_pmove's waterlevel: 0 not, 1 feet, 2 waist, 3 head
    int      waterAt, waterThen; // in so many ms, if they go on like this, it is another, this one (0: not so soon)
    int      weapon;   // the model of the weapon they carry, 0 when none is seen
    int      torso;    // what their torso does (RPT_*),
    float    torsoTime; // and for how long (seconds)
    float    upper;     // how much of the torso's animation is over the legs' (actionWeight)
    float    pitch;     // how far down they look
    float    lean;      // and how far they lean out to the left (degrees)
    rpOther_t foe;      // the opponent they face most nearly,
    rpOther_t mate;     // and the nearest teammate
} rpObs_t;

typedef struct {
    rpObs_t obs;
    int     W;     // wish speed (horizontal share) for these keys
    int     air;
    int     jumpIn; // ms until a jump just announced gets its speed (0: none), see RP_JUMP_DELAY
    int     trans; // the step from the previous record is usable for key inference
    int     key;   // inferred keys index (-1 unknown)
    int     sw;    // ms into the interval where the keys switched (0 = held)
    float   res;   // velocity residual of the inference (u/s)
    int     dwell; // snapshots the keys have been held
} rpRecord_t;

// several moves run side by side (RP_PmoveLanes): a multiple of four that holds the nine keys and the ten moves
#define RP_LANES 12

typedef struct {
    float x[RP_LANES], y[RP_LANES], vx[RP_LANES], vy[RP_LANES];
    float forward[RP_LANES], right[RP_LANES]; // the speed the keys ask for (PM_CmdScale), each way
    float wish[RP_LANES];                     // and in all
    float ahead[RP_LANES], aside[RP_LANES];   // the facing
} rpLanes_t;

typedef struct {
    rpRecord_t rec[RP_HISTORY];
    int        count; // records in rec, newest at rec[(head) % RP_HISTORY]
    int        head;

    double usualOffset; // how much older than the snapshot their last command usually is (ms)
    int    silent;      // server frames in a row, up to the newest, on which none of their commands ran

    // their last change of keys: the command time (0: none seen), and for how long
    // they had held the keys before (ms, 0 unknown)
    int   changeTime;
    float holdBefore;

    // Added: the serverTime of the last snapshot that had them so, 0 none
    int   firedAt, stoodAt, movedAt, airAt, slopeAt;

    // in the air: the keys they hold there (-1 unknown) and the share of their
    // speed those push with (RP_AirKeys)
    int   airKey;
    int   airPush;  // whether they hold any, by the height speed it takes
    float airShare;
    int   jumpsAtOnce; // their last jump left the ground with the next command, as a server's bots do
    float gravity;

    // the moves from the newest record on, at RP_PATH_STEP ms steps, run as far as
    // a prediction has needed them (RP_Reach): XY offsets from the origin
    int   pathValid;
    int   oldCmdScale;
    float late;                         // how much older than usual their last command is (ms)
    int   lateFor;                      // and how many snapshots before had it so already (up to 3)
    float turn[2];                      // their turn: over the last snapshot and over two (degrees a ms)
    float facts[RP_FACTS];              // what the shares are told
    float evenTurn;                     // the server turns them, a bot, at this rate (degrees a ms), 0 if not
    float hold;                         // how much earlier RP_Predict ends their run (ms): RP_Hold's, set by the caller
    int   factsAdded;                   // and what the network makes of them, once it has been asked:
    float knot[RP_KNOTS][RP_OUT];       // the shares, not yet as parts of one, the shift and the turn at each of rpKnots,
    float holds[RP_HOLDS];              // and how much earlier their run ends at the last of them (ms)
    float facing[2];                    // the way they face
    rpLanes_t lane;                     // where each move is at lastStep,
    int   laneWater;                    // in water so deep
    int   firstStep, lastStep;          // the steps path holds, none when last < first
    float path[RP_PATH_STEPS + 1][2];   // the weighted mean of the moves
} rpPlayer_t;

void RP_Reset(rpPlayer_t *p);
// adds the player's state in a new snapshot, infers keys and rebuilds the paths
void RP_Ingest(rpPlayer_t *p, const rpObs_t *obs, const rpServer_t *srv);
// How much earlier than the target a run is taken to end (ms) with that lead, for p->hold
double RP_Hold(rpPlayer_t *p, double lead);
// The predicted XY displacement from the newest origin for a target server time
// (the frame the shot will be traced on, as a continuous time). Returns 0 when
// there is nothing to predict from. horizonMsec gets the horizon in the
// player's command time: the lead to the target plus a push by how much later
// than usual their last command is (half of it; for a player who has held their
// keys for a while all of it up to RP_PUSH_FULL and half of the rest), which adds at most maxPushMsec (0: no push, < 0: no limit), less p->hold. A player
// none of whose commands the server has run for RP_STALL_FRAMES frames is held
// where the server has them (displacement 0, horizon 0).
int RP_Predict(rpPlayer_t *p, double targetTime, int maxPushMsec, float out[2], float *horizonMsec);
void RP_PredictStep(rpPlayer_t *p, int step, float out[2]);
// Where a player in the air is horizonMsec of their command time later, as an
// offset from the newest origin, with nothing in the way (a jump just announced
// leaves the ground jumpIn later). Returns 0 for one on the ground.
int RP_PredictAir(const rpPlayer_t *p, float horizonMsec, float out[3]);
// How far one who lands airMsec from now runs on the ground in the rest of the
// horizon, with the keys they hold in the air, or the forward key, in water so
// deep there (XY)
void RP_PredictLanded(const rpPlayer_t *p, float airMsec, float horizonMsec, int forward, int water, float out[2]);
// How far somebody on a ladder gets in so long, up and forward (units), doing
// this (RPC_UP..), so far into its animation (seconds)
void RP_PredictLadder(int doing, float time, float msec, int frameMsec, float *up, float *forward);
// The way they face horizonMsec of their command time after the newest record
// (degrees), their turn dying out, by the network's reckoning of it; speed: how fast they
// turn then (degrees a ms)
float RP_PredictYaw(rpPlayer_t *p, float horizonMsec, float *speed);
// the newest record, or NULL
const rpRecord_t *RP_Newest(const rpPlayer_t *p);

// One flat-ground command of the movement physics in XY, exactly as bg_pmove
// does it (exposed for tests). st = x, y, vx, vy.
void RP_PmoveStep(
    float st[4], int msec, int forwardmove, int rightmove, float yaw, int speed, int water, int oldCmdScale
);

/*
 * Pose (Added): the server judges a shot on the player's bones as they are on
 * its frame, so the pose is predicted to the same time as the position. Each
 * part is run on by the server's own rule from the last two snapshots.
 */

// one animation slot of a snapshot
typedef struct {
    int   index;  // animation, -1 none
    float time;   // seconds into it
    float weight;
} rpSlot_t;

// The lean horizonMsec after cur (degrees; prev is the lean a snapshot before),
// by bg_pmove's rules: one still growing has its key held and goes on to
// leanMax, one shrinking was let go and recovers, one unchanged stays.
float RP_PredictLean(
    float prev, float cur, float horizonMsec, float leanMax, float leanAdd, float leanSpeed, float leanRecoverSpeed
);
// The weights of a crossblending pair of slots (a player's legs are 0 and 1,
// the torso 2 and 3) aheadMsec after cur; prev is the pair a server frame
// before. The server moves a crossblend by the same amount each frame from the
// frame it starts on, so the step between two snapshots is its speed.
void RP_PredictBlend(const rpSlot_t prev[2], const rpSlot_t cur[2], int frameMsec, float aheadMsec, float out[2]);
// How far into its animation a slot is aheadMsec after cur (prev: the slot a
// server frame before, or NULL). length is the animation's, loop whether it
// repeats.
float RP_PredictAnimTime(
    const rpSlot_t *prev, const rpSlot_t *cur, int frameMsec, float aheadMsec, float length, int loop
);

// The legs slot (0 or 1) that holds a player's newest animation in a snapshot:
// the one whose animation just changed, else the one whose weight is rising,
// else the heavier one. lastIndex and lastWeight are the snapshot before's
// (lastIndex NULL: there is none), lastSlot what this gave for it. A slot the
// server has just emptied (a crossblend over: the animation gone, no weight
// left) has changed too, but is not the newest.
int RP_NewestLegs(
    const int index[2], const float weight[2], const int *lastIndex, const float *lastWeight, int lastSlot
);

// Whether a pair of legs animations (a snapshot's slots 0 and 1, with their
// weights) is a change of direction under way: both carry weight and both are
// a run or a walk, in different directions. The legs are then left at the time
// stock draws (CG_RP_PoseModel says why).
int RP_LegsTurning(const rpAnim_t *a, float weightA, const rpAnim_t *b, float weightB);
// Whether a pair of legs slots is one run or walk alone: one of them carries
// weight and it is a run or a walk.
int RP_LegsAlone(const rpAnim_t *a, float weightA, const rpAnim_t *b, float weightB);

// The rhythm of a player's changes of direction: which way the legs run, since
// when, and how long they ran the way before. A player dodging left and right
// switches again after about as long as the last time, and a switch can't be
// seen for about the lead after it is made (CG_RP_PoseModel says what follows).
typedef struct {
    int dir;   // RPD_* the legs run, RPD_NONE while they don't
    int since; // server time of the snapshot that first showed it
    int hold;  // ms the way before it was kept, 0 when none is known
} rpRhythm_t;

// feeds the newest legs animation of a snapshot
void RP_RhythmObserve(rpRhythm_t *r, int serverTime, const rpAnim_t *newest);
// Whether the player's next change of direction is due and could not be seen
// yet: heldMsec, how long the legs have run this way at the time the pose is
// drawn for, is past the last hold, by no more than the pose is drawn ahead of
// the newest snapshot (aheadMsec) and a server frame. After that a switch made
// on time would have shown, so the player is holding on.
int RP_RhythmDue(const rpRhythm_t *r, float heldMsec, float aheadMsec, int frameMsec);
// How far the time shown is from the one wanted now in an animation (seconds,
// shown less now): the shorter way round one that repeats.
float RP_AnimTimeGap(float shown, float now, float length, int loop);
// Whether a slot that was drawn with one animation now has another (or none):
// the one drawn then fades out in a spare slot instead of vanishing, and the
// new one comes in from nothing. A slot drawn empty or all but weightless has
// nothing to fade out.
int RP_SlotReplaced(int shownAnim, float shownWeight, int anim);

void RP_LearnReset(rpLearn_t *l);
// feeds one steady observation (velocity and view not changing) of a player with
// a weapon model (0: no weapon in their hands)
void RP_LearnObserve(
    rpLearn_t *l, rpServer_t *srv, int weaponModel, const rpAnim_t *legs, const float velocity[3], float yaw
);
// the learned run speed for a weapon (0 when unknown)
int RP_LearnRunSpeed(const rpLearn_t *l, int weaponModel);

// Shooter lead: brackets of when our commands reach the server, from snapshots
typedef struct {
    float samples[64];
    int   count;
    int   head;
} rpLead_t;

void RP_LeadReset(rpLead_t *l);
// snapshot at serverTime acked commands up to commandTime; nextCmdTime is our
// first command after it (-1 unknown)
void RP_LeadPush(rpLead_t *l, int serverTime, int commandTime, int nextCmdTime);
// the mean time from a command's serverTime to the frame that runs it, or -1
float RP_LeadMean(const rpLead_t *l, int frameMsec);

// The shooter's lead measured on commands that really went out: for each
// moment a picture was on screen, the command that would have carried a click
// made then. A click is read by the first client frame after it, drawn or not,
// and goes out in the first command that frame makes or, if it makes none, in
// the next one. The snapshot that first shows that command run is when such a
// click fires.
#define RP_CLICKS 2048

typedef struct {
    double picture; // the moment of the picture on screen (Changed: with the millisecond's part, as players are drawn for it)
    int    stamp;   // the serverTime of the command that carries the click
    float  early;   // how much sooner than that command the sub-grid's goes out (ms)
    float  msec;    // how long the picture was on screen: its weight
} rpClick_t;

typedef struct {
    rpClick_t clicks[RP_CLICKS];
    int       head, tail;
    double    lastPicture;          // of the drawn frame before
    int       lastCmd;              // and RP_ClickFrame's caller's
    double    from;                 // the picture's clicks up to this time have their command
    int       lastStamp;            // the serverTime of the newest command
    int       frameMsec;            // the server's frame, RP_ClickAck's caller's; 0 unknown
    int       lastAck;              // the serverTime of the snapshot before
    float     mean[64];             // a snapshot's clicks
    float     weight[64];
    float     filtered;             // valid with at least four samples
    int       count, next;
    float     aim[64];              // and how long the newest command's aim waited in each
    float     filteredAim;
} rpClickLead_t;

void RP_ClickReset(rpClickLead_t *l);
// a frame: a click read in it is stamped so; returns 0 when it is refused
int RP_ClickPush(rpClickLead_t *l, const rpClick_t *c);
// a command of serverTime stamp made since the last drawn frame, in order, by
// the frame of time made (the drawn frames' clock, with the millisecond's
// part): the picture's clicks since the frame before that one are its own
void RP_ClickCmd(rpClickLead_t *l, int stamp, double made);
// a drawn frame of that time and part of its millisecond, after its commands:
// the picture's clicks no command took yet wait for the next one, interval
// after the newest (0: one a frame); with subGrid half an interval sooner, or
// now, when the frame before was in the first half of the step (the client's
// sub-grid, a command that never went: the one part that is not measured)
void RP_ClickFrame(rpClickLead_t *l, int time, float fraction, int interval, int subGrid);
// a snapshot of serverTime that has run our commands up to commandTime. One
// that comes more than a server frame (l->frameMsec) after the one before
// measures nothing: a frame between them ran some of these commands
void RP_ClickAck(rpClickLead_t *l, int serverTime, int commandTime);
// the time from the picture to the frame that fires, the mean of the recent snapshots, or -1
float RP_ClickMean(const rpClickLead_t *l);
// the same for the newest aim the frame has, which a held button fires with
float RP_AimMean(const rpClickLead_t *l);

#ifdef __cplusplus
}
#endif
