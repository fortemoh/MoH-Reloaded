/*
===========================================================================
Copyright (C) 2026 the OpenMoHAA team

This file is part of OpenMoHAA source code.

OpenMoHAA source code is free software; you can redistribute it
and/or modify it under the terms of the GNU General Public License as
published by the Free Software Foundation; either version 2 of the License,
or (at your option) any later version.
===========================================================================
*/

// A whole click, from the picture it was made on to the bullet: the real game
// module runs two players on an engine made of a flat floor, with a client
// that sends its commands late and draws the other player with the cgame's own
// lead. The gun is fired by the server's frame, and the engine's trace tells
// where the bullet passed the other player.
//
// For a client with remote prediction a click and a held button hit what the
// crosshair was on, but nobody who has reached cover by the server's frame.
// Every other client's shots must stay as they are in the original game.

#include "../g_local.h"
#include "../g_phys.h"
#include "../player.h"
#include "../weapon.h"
#include "../weaputils.h"
#include "../../cgame/remote_predict.h"
#include "../../tiki/tiki_shared.h"

#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <initializer_list>
#include <map>
#include <string>
#include <utility>
#include <vector>

static int failures;

#define CHECK(cond)                                                         \
    do {                                                                    \
        if (!(cond)) {                                                      \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            failures++;                                                     \
        }                                                                   \
    } while (0)

/*
==============================================================================
The engine
==============================================================================
*/

static const int FRAME_MSEC = 50;
static const int SHOOTER    = 0;
static const int ENEMY      = 1;

struct TestCvar {
    cvar_t      cvar {};
    std::string string;
};

static std::map<std::string, TestCvar>    g_cvars;
static std::map<int, std::string>         g_configstrings;
static std::map<std::string, std::string> g_files;
static std::string                        g_userinfo[2];

struct Shot {
    Vector start, end;
    Vector enemy; // where the bullet's trace found them
    bool   hit;
    Vector place;   // and where the server's frame has them
    bool   retaken; // they had reached cover: judged again, where they are
};

static std::vector<Shot> g_shots;

// something the other player runs behind: its near side, seen from the shooter's place
static const int WALL_X = 800;
static bool      g_wall;
static int       g_wallSurface;

static void SetCvar(const char *name, const char *value)
{
    TestCvar& c    = g_cvars[name];
    c.string       = value;
    c.cvar.string  = &c.string[0];
    c.cvar.value   = (float)atof(value);
    c.cvar.integer = atoi(value);
}

static cvar_t *GetCvar(const char *name, const char *value, int flags)
{
    if (!g_cvars.count(name)) {
        SetCvar(name, value ? value : "");
    }
    g_cvars[name].cvar.flags |= flags;
    return &g_cvars[name].cvar;
}

static void LinkEntity(gentity_t *ent)
{
    for (int i = 0; i < 3; i++) {
        ent->r.absmin[i] = ent->s.origin[i] + ent->r.mins[i] - 1;
        ent->r.absmax[i] = ent->s.origin[i] + ent->r.maxs[i] + 1;
    }
    ent->r.linked = qtrue;
    ent->r.linkcount++;
}

// a box against the planes of another, both ends moved by the first one's size
static void
ClipToBox(trace_t *tr, const vec3_t start, const vec3_t end, const vec3_t lo, const vec3_t hi, int number, int contents)
{
    float enter = -1, leave = 1;
    int   axis = 0;

    for (int i = 0; i < 3; i++) {
        const float d = end[i] - start[i];

        if (fabsf(d) < 1e-6f) {
            if (start[i] <= lo[i] || start[i] >= hi[i]) {
                return;
            }
            continue;
        }
        const float in  = ((d > 0 ? lo[i] : hi[i]) - start[i]) / d;
        const float out = ((d > 0 ? hi[i] : lo[i]) - start[i]) / d;
        if (in > enter) {
            enter = in;
            axis  = i;
        }
        leave = Q_min(leave, out);
    }
    if (enter < 0 || enter >= leave || enter >= tr->fraction) {
        return;
    }
    tr->fraction = enter;
    VectorClear(tr->plane.normal);
    tr->plane.normal[axis] = end[axis] > start[axis] ? -1 : 1;
    tr->entityNum          = number;
    tr->contents           = contents;
}

static void Trace(
    trace_t     *tr,
    const vec3_t start,
    const vec3_t mins,
    const vec3_t maxs,
    const vec3_t end,
    int          passEntityNum,
    int          contentMask,
    qboolean,
    qboolean
)
{
    const float bottom = start[2] + (mins ? mins[2] : 0);
    const float to     = end[2] + (mins ? mins[2] : 0);
    const bool  bullet = contentMask == MASK_SHOT_TRIG;

    memset(tr, 0, sizeof(*tr));
    tr->fraction  = 1;
    tr->entityNum = ENTITYNUM_NONE;

    if (to < 0 && bottom > to) {
        // the floor, kept 1/8 away from as the engine does
        tr->fraction = bottom <= 0 ? 0 : Q_max(0.0f, (bottom - 0.125f) / (bottom - to));
        VectorSet(tr->plane.normal, 0, 0, 1);
        tr->contents  = CONTENTS_SOLID;
        tr->entityNum = ENTITYNUM_WORLD;
    }
    for (int i = 0; i < 2; i++) {
        const gentity_t *ent = &g_entities[i];
        vec3_t           lo, hi;

        if (i == passEntityNum || !ent->inuse || !ent->r.linked || ent->solid == SOLID_NOT
            || !(ent->r.contents & contentMask)) {
            continue;
        }
        for (int k = 0; k < 3; k++) {
            lo[k] = ent->s.origin[k] + ent->r.mins[k] - (maxs ? maxs[k] : 0);
            hi[k] = ent->s.origin[k] + ent->r.maxs[k] - (mins ? mins[k] : 0);
        }
        if (contentMask == MASK_SHOT_TRIG || contentMask == MASK_SHOT) {
            // the engine finds a bullet's hit on the model: here a head's width of it
            lo[1] = ent->s.origin[1] - 5;
            hi[1] = ent->s.origin[1] + 5;
        }
        ClipToBox(tr, start, end, lo, hi, i, CONTENTS_BODY);
    }
    if (g_wall) {
        const vec3_t lo = {WALL_X, 0, -100}, hi = {WALL_X + 10, 10000, 200};

        ClipToBox(tr, start, end, lo, hi, ENTITYNUM_WORLD, CONTENTS_SOLID);
        if (tr->contents == CONTENTS_SOLID && tr->plane.normal[2] == 0) {
            tr->surfaceFlags = g_wallSurface;
        }
    }
    for (int i = 0; i < 3; i++) {
        tr->endpos[i] = start[i] + tr->fraction * (end[i] - start[i]);
    }

    if (bullet && passEntityNum == SHOOTER) {
        g_shots.push_back({start, end, g_entities[ENEMY].s.origin, tr->entityNum == ENEMY, vec_zero, false});
    }
}

static dtiki_t *TestTiki(void)
{
    static dtikianimdef_t def;
    static dtikianim_t    anim;
    static dtiki_t        tiki;
    static char           name[] = "test.tik";

    strcpy(def.alias, "idle");
    anim.name        = name;
    anim.num_anims   = 1;
    anim.animdefs[0] = &def;
    tiki.name        = name;
    tiki.a           = &anim;
    tiki.load_scale  = 1;
    return &tiki;
}

// an import the test has no use for: does nothing, returns 0
template<class R, class... A>
static void Stub(R (*&f)(A...))
{
    f = [](A...) -> R
    {
        return R();
    };
}

template<class R, class... A>
static R Variadic(A..., ...)
{
    return R();
}

template<class R, class... A>
static void Stub(R (*&f)(A..., ...))
{
    f = Variadic<R, A...>;
}

static void Error(int, const char *format, ...)
{
    va_list args;

    va_start(args, format);
    vfprintf(stderr, format, args);
    va_end(args);
    exit(1);
}

static void InitImports(game_import_t& in)
{
#define STUB_IMPORT(name) Stub(in.name);
#define UNUSED_IMPORTS(X)                                                                                              \
    X(Printf)                                                                                                          \
    X(DPrintf)                                                                                                         \
    X(DPrintf2)                                                                                                        \
    X(DebugPrintf)                                                                                                     \
    X(Milliseconds)                                                                                                    \
    X(NextCvar)                                                                                                        \
    X(Cvar_CheckRange)                                                                                                 \
    X(Argc)                                                                                                            \
    X(AddCommand)                                                                                                      \
    X(FS_WriteFile)                                                                                                    \
    X(FS_FOpenFileWrite) X(FS_FOpenFileAppend) X(FS_PrepFileWrite) X(FS_Write) X(FS_Read) X(FS_FCloseFile) X(          \
        FS_Tell                                                                                                        \
    ) X(FS_Seek) X(FS_Flush) X(FS_FileNewer) X(FS_CanonicalFilename) X(FS_FreeFileList) X(SendConsoleCommand)          \
        X(ExecuteConsoleCommand) X(DebugGraph) X(SendServerCommand) X(DropClient) X(MSG_WriteBits) X(MSG_WriteChar) X( \
            MSG_WriteByte                                                                                              \
        ) X(MSG_WriteSVC) X(MSG_WriteShort) X(MSG_WriteLong) X(MSG_WriteFloat) X(MSG_WriteString) X(MSG_WriteAngle8)   \
            X(MSG_WriteAngle16) X(MSG_WriteCoord) X(MSG_WriteDir) X(MSG_StartCGM) X(MSG_EndCGM) X(MSG_SetClient) X(    \
                SetBroadcastVisible                                                                                    \
            ) X(SetBroadcastHearable) X(SetBroadcastAll) X(SetBrushModel) X(ModelBoundsFromName) X(SightTraceEntity)   \
                X(CM_VisualObfuscation) X(GetShader) X(pointcontents) X(PointBrushnum) X(AdjustAreaPortalState) X(     \
                    AreaForPoint                                                                                       \
                ) X(AreaEntities) X(HitEntity) X(imageindex) X(itemindex) X(soundindex) X(SetLightStyle) X(clearmodel) \
                    X(TIKI_NumSurfaces) X(TIKI_NumTags) X(TIKI_GetSkeletor) X(Anim_NumForName) X(Anim_Random) X(       \
                        Anim_CrossTime                                                                                 \
                    ) X(Anim_HasDelta) X(Anim_Flags) X(Anim_FlagsSkel) X(Anim_HasCommands) X(Anim_HasCommands_Client)  \
                        X(NumHeadModels) X(GetHeadModel) X(NumHeadSkins)                                               \
                            X(GetHeadSkin) X(Frame_Commands) X(Frame_Commands_Client) X(Surface_NameToNum) X(          \
                                Tag_NumForName                                                                         \
                            ) X(TIKI_TransformInternal) X(TIKI_IsOnGroundInternal) X(TIKI_SetPoseInternal)             \
                                X(CM_GetHitLocationInfo) X(CM_GetHitLocationInfoSecondary) X(Alias_Add) X(             \
                                    Alias_FindRandom                                                                   \
                                ) X(Alias_Dump) X(Alias_Clear) X(Alias_UpdateDialog) X(GlobalAlias_Add)                \
                                    X(GlobalAlias_FindRandom) X(GlobalAlias_Dump) X(GlobalAlias_Clear) X(centerprintf) \
                                        X(locationprintf) X(Sound) X(StopSound)                                        \
                                            X(SoundLength) X(SoundAmplitudes) X(S_IsSoundPlaying) X(CalcCRC)           \
                                                X(LocateGameData) X(SetFarPlane) X(SetSkyPortal)                       \
                                                    X(Popmenu) X(Showmenu) X(Hidemenu) X(Pushmenu) X(HideMouseCursor)  \
                                                        X(ShowMouseCursor) X(LoadResource) X(ClearResource) X(         \
                                                            Key_StringToKeynum                                         \
                                                        ) X(Key_GetKeysForCommand) X(ArchiveLevel) X(AddSvsTimeFixup)  \
                                                            X(HudDrawShader) X(HudDrawAlign) X(HudDrawRect)            \
                                                                X(HudDrawVirtualSize) X(HudDrawColor) X(HudDrawAlpha)  \
                                                                    X(HudDrawString) X(HudDrawFont) X(SanitizeName)    \
                                                                        X(PrintfClient) X(pvssoundindex)               \
                                                                            X(KickClientForReason)                     \
                                                                                X(Client_NumPendingCommands)           \
                                                                                    X(Client_MaxPendingCommands)

    UNUSED_IMPORTS(STUB_IMPORT)

    static debugline_t   *lines;
    static debugstring_t *strings;
    static int            numLines, numStrings;
    static cvar_t         fsDebug;
    static char           empty[] = "";

    in.DebugLines      = &lines;
    in.numDebugLines   = &numLines;
    in.DebugStrings    = &strings;
    in.numDebugStrings = &numStrings;
    in.fsDebug         = &fsDebug;

    in.Error  = Error;
    in.Malloc = [](size_t size)
    {
        return calloc(1, size);
    };
    in.Free = [](void *ptr)
    {
        free(ptr);
    };
    in.Cvar_Get  = GetCvar;
    in.cvar_set  = SetCvar;
    in.cvar_set2 = [](const char *name, const char *value, qboolean)
    {
        SetCvar(name, value);
        return &g_cvars[name].cvar;
    };
    in.Cvar_Find = [](const char *name) -> cvar_t *
    {
        return g_cvars.count(name) ? &g_cvars[name].cvar : NULL;
    };
    in.Argv = [](int)
    {
        return empty;
    };
    in.Args = []
    {
        return empty;
    };

    in.LV_ConvertString = in.CL_LV_ConvertString = [](const char *s)
    {
        return s;
    };
    in.GetArchiveFileName = [](const char *, const char *) -> const char *
    {
        return empty;
    };
    in.GameDir = in.MapTime = []() -> const char *
    {
        return empty;
    };
    in.Key_KeynumToBindString = [](int) -> const char *
    {
        return empty;
    };
    in.TIKI_NameForNum = [](dtiki_t *tiki) -> const char *
    {
        return tiki->name;
    };
    in.Anim_NameForNum = in.Surface_NumToName = in.Tag_NameForNum = [](dtiki_t *, int) -> const char *
    {
        return "idle";
    };

    in.FS_ReadFile = [](const char *path, void **buffer, qboolean) -> long
    {
        const auto file = g_files.find(path);

        if (file == g_files.end()) {
            if (buffer) {
                *buffer = NULL;
            }
            return -1;
        }
        if (buffer) {
            *buffer = calloc(1, file->second.size() + 1);
            memcpy(*buffer, file->second.data(), file->second.size());
        }
        return (long)file->second.size();
    };
    in.FS_FreeFile = [](void *buffer)
    {
        free(buffer);
    };
    in.FS_FOpenFile = [](const char *, fileHandle_t *file, qboolean, qboolean) -> long
    {
        *file = 0;
        return -1;
    };

    in.FS_ListFiles = [](const char *, const char *, qboolean, int *numFiles)
    {
        static char *none[] = {NULL};

        *numFiles = 0;
        return none;
    };

    in.setConfigstring = [](int index, const char *value)
    {
        g_configstrings[index] = value;
    };
    in.getConfigstring = [](int index)
    {
        return &g_configstrings[index][0];
    };
    in.SetUserinfo = [](int index, const char *value)
    {
        g_userinfo[index] = value;
    };
    in.GetUserinfo = [](int index, char *buffer, int size)
    {
        Q_strncpyz(buffer, g_userinfo[index].c_str(), size);
    };

    in.trace        = Trace;
    in.linkentity   = LinkEntity;
    in.unlinkentity = [](gentity_t *ent)
    {
        ent->r.linked = qfalse;
    };
    in.SightTrace = [](const vec3_t, const vec3_t, const vec3_t, const vec3_t, int, int, int, qboolean) -> qboolean
    {
        return qtrue;
    };
    in.InPVS = [](float *, float *) -> qboolean
    {
        return qtrue;
    };
    in.AreasConnected = [](int, int) -> qboolean
    {
        return qtrue;
    };
    in.ClipToEntity = [](trace_t *tr, const vec3_t, const vec3_t, const vec3_t, const vec3_t end, int, int)
    {
        memset(tr, 0, sizeof(*tr));
        tr->fraction  = 1;
        tr->entityNum = ENTITYNUM_NONE;
        VectorCopy(end, tr->endpos);
    };

    in.TIKI_RegisterModel = in.modeltiki = [](const char *)
    {
        return TestTiki();
    };
    in.modeltikianim = [](const char *)
    {
        return TestTiki()->a;
    };
    in.TIKI_NumAnims = [](dtiki_t *)
    {
        return 1;
    };
    in.Anim_NumFrames = [](dtiki_t *, int)
    {
        return 1;
    };
    in.Anim_Time = in.Anim_Frametime = [](dtiki_t *, int)
    {
        return 0.05f;
    };
    in.Anim_Delta = in.Anim_AngularDelta = [](dtiki_t *, int, float *delta)
    {
        VectorClear(delta);
    };
    in.Anim_DeltaOverTime = in.Anim_AngularDeltaOverTime = [](dtiki_t *, int, float, float, float *delta)
    {
        VectorClear(delta);
    };
    in.TIKI_CalculateBounds = [](dtiki_t *, float, vec3_t mins, vec3_t maxs)
    {
        VectorClear(mins);
        VectorClear(maxs);
    };
    in.setmodel = [](gentity_t *ent, const char *) -> qboolean
    {
        ent->tiki         = TestTiki();
        ent->s.modelindex = 1;
        return qtrue;
    };
    in.TIKI_OrientationInternal = [](dtiki_t *, int, int, float)
    {
        orientation_t o {};

        AxisClear(o.axis);
        return o;
    };
}

/*
==============================================================================
The game
==============================================================================
*/

static game_export_t *ge;
static int            g_serverTime = 10000;

static Player *PlayerNum(int num)
{
    return static_cast<Player *>(g_entities[num].entity);
}

static void Connect(int num)
{
    usercmd_t cmd {};

    g_userinfo[num] = "\\name\\p\\ip\\localhost\\dm_playermodel\\american_army\\dm_playergermanmodel\\german_army";
    g_entities[num].s.number = num;
    CHECK(!ge->ClientConnect(num, qtrue, qfalse));
    ge->ClientBegin(&g_entities[num], &cmd);

    // into the fight, or they would stay a spectator
    Q_strncpyz(g_entities[num].client->pers.dm_primary, "rifle", sizeof(g_entities[num].client->pers.dm_primary));
    PlayerNum(num)->SetTeam(num == SHOOTER ? TEAM_ALLIES : TEAM_AXIS);
    PlayerNum(num)->EndSpectator();
    PlayerNum(num)->ProcessEvent(EV_Player_Respawn);
    CHECK(!PlayerNum(num)->IsSpectator() && PlayerNum(num)->getMoveType() == MOVETYPE_WALK);
}

static Weapon *g_gun;

static void InitGame(void)
{
    static game_import_t in;
    static char          entities[] =
        "{\n\"classname\" \"worldspawn\"\n}\n"
        "{\n\"classname\" \"info_player_deathmatch\"\n\"origin\" \"0 0 8\"\n}\n";
    const char *state =
        "state STAND\n{\n\tmovetype legs\n\tlegs\n\t{\n\t\tnone : default\n\t}\n\taction\n\t{\n\t\tnone : default\n"
        "\t}\n\tstates\n\t{\n\t}\n}\n";

    SetCvar("g_gametype", "1");
    SetCvar("com_protocol", "8");
    SetCvar("sv_maxclients", "2");
    SetCvar("g_statefile", "global/test");
    SetCvar("g_inactiveSpectate", "0"); // the shooter may stand still as long as the test runs
    SetCvar("g_inactivekick", "0");
    g_files["global/test_Legs.st"] = g_files["global/test_Torso.st"] = state;

    InitImports(in);
    ge = static_cast<game_export_t *>(GAME_ENTRY(&in, sizeof(in)));
    ge->Init(g_serverTime, 1);
    ge->SetMap("maps/dm/test.bsp");
    ge->SpawnEntities(entities, g_serverTime);
    ge->Precache();
    ge->ServerSpawned();

    Connect(SHOOTER);
    Connect(ENEMY);

    g_gun = new Weapon;
    for (const auto& setting : std::initializer_list<std::pair<const char *, const char *>> {
             {"firetype",     "bullet"},
             {"bulletrange",  "8192"  },
             {"bulletdamage", "1"     },
             {"bulletcount",  "1"     }
    }) {
        Event *ev = new Event(setting.first);

        ev->AddString(setting.second);
        g_gun->ProcessEvent(ev);
    }
    g_gun->SetOwner(PlayerNum(SHOOTER));
    PlayerNum(ENEMY)->takedamage = DAMAGE_NO; // there are more shots here than they'd survive
}

/*
==============================================================================
The clients
==============================================================================
*/

enum class Aim {
    Still,  // the crosshair waits, the click comes as the other player is on it
    Follow, // the crosshair stays on them
    Swing,  // the crosshair passes them, on them only until the click is read
    Held    // and so does the button
};

struct Scenario {
    Aim         aim;
    double      frameMsec;      // the shooter's pictures
    int         uplink;         // and how long their packets take, one way
    int         strafe;         // the shooter's own rightmove
    const char *prediction;     // cg_remotePrediction in their userinfo, NULL for a client without it
    int         jitter     = 0; // the most a packet of theirs is held up
    int         firstClick = 2000;
};

struct Result {
    std::vector<Shot>  shots;
    std::vector<float> ahead; // how far each bullet passed in front of the other player's middle
    float              mean = 0, worst = 0;
};

struct Packet {
    double     arrival;
    usercmd_t  cmd;
    usereyes_t eyes;
};

// somebody who moves evenly, at any time
struct Line {
    double at = 0;
    Vector origin, velocity;

    Vector At(double time) const { return origin + velocity * (float)((time - at) * 0.001); }
};

static const int CMD_MSEC   = 10;
static const int EYE_HEIGHT = 64;
static const int DISTANCE   = 1000;

static void Place(Player *player, const Vector& origin, int commandTime)
{
    player->setOrigin(origin);
    player->velocity = vec_zero;
    player->ResetMoveClock(g_serverTime, true);
    player->client->ps.commandTime         = commandTime;
    player->client->newestMove.commandTime = 0;
}

static void SetPrediction(int num, const char *value)
{
    char userinfo[MAX_INFO_STRING];

    Q_strncpyz(userinfo, g_userinfo[num].c_str(), sizeof(userinfo));
    Info_SetValueForKey(userinfo, "cg_remotePrediction", value ? value : "");
    g_userinfo[num] = userinfo;
    ge->ClientUserinfoChanged(&g_entities[num], userinfo);
}

static Result Run(const Scenario& sc)
{
    static rpClickLead_t lead;
    Player              *shooter = PlayerNum(SHOOTER);
    Player              *enemy   = PlayerNum(ENEMY);
    std::deque<Packet>   way[2];
    Line                 them, us;
    Result               result;
    const int            start     = g_serverTime;
    const int            lag       = sc.uplink + 35; // the client's clock behind the server's
    const bool           fresh     = sc.prediction && atoi(sc.prediction);
    double               t         = start + 0.3; // no picture on the very moment of a server's frame or a command
    double               nextClick = start + sc.firstClick, release = 0;
    int                  stamp = start - lag, enemyStamp = start - lag;
    int                  buttons = 0, held = 0, clickStamp = 0;
    bool                 fire = false;
    float                yaw = 0, still = 0;
    double               stillUntil = 0, onThem = 0;
    enum class Click {
        None,
        Made,
        Read
    } clicked      = Click::None;
    float clickYaw = 0;

    Place(shooter, Vector(0, sc.strafe ? -600 : 0, 0), stamp);
    Place(enemy, Vector(DISTANCE, -1300, 0), enemyStamp);
    SetPrediction(SHOOTER, sc.prediction);
    RP_ClickReset(&lead);
    lead.frameMsec = FRAME_MSEC;
    g_shots.clear();

    while (t < start + 10500) {
        t += sc.frameMsec;

        // the server's frames until now, each with the packets that came before it
        while (g_serverTime + FRAME_MSEC <= t) {
            const int frame = g_serverTime + FRAME_MSEC;

            for (int num = 0; num < 2; num++) {
                for (; !way[num].empty() && way[num].front().arrival <= frame; way[num].pop_front()) {
                    Packet& p = way[num].front();

                    if (num == SHOOTER && (p.cmd.buttons & BUTTON_ATTACKLEFT)) {
                        // a gun that is ready fires for a click, and every other frame for a held button
                        if (!held) {
                            fire       = true;
                            clickStamp = p.cmd.serverTime;
                        }
                        held = Q_max(held, 1);
                    } else if (num == SHOOTER) {
                        held = 0;
                    }
                    ge->ClientThink(&g_entities[num], &p.cmd, &p.eyes);
                }
            }
            if (held && !fire && held++ % 2 == 0) {
                fire = true;
            }

            const size_t before = g_shots.size();

            if (fire) {
                g_gun->PostEvent(EV_Weapon_Shoot, 0);
            }
            ge->RunFrame(frame, FRAME_MSEC);
            g_serverTime = frame;
            CHECK(!ge->errorMessage);
            CHECK(fire ? g_shots.size() > before : g_shots.size() == before);

            them = {(double)frame, enemy->origin, enemy->velocity};
            us   = {(double)shooter->client->ps.commandTime, shooter->origin, shooter->velocity};

            if (fire && g_shots.size() > before) {
                Shot& shot   = g_shots.back(); // the trace that counts
                shot.place   = enemy->origin;
                shot.retaken = g_shots.size() > before + 1;

                const Vector dir   = shot.end - shot.start;
                const float  reach = (shot.enemy[0] - shot.start[0]) / dir[0];
                const float  ahead = shot.start[1] + reach * dir[1] - shot.enemy[1];

                // the first shot of a held button is a click
                if (sc.aim != Aim::Held || held > 1) {
                    result.shots.push_back(shot);
                    result.ahead.push_back(ahead);
                }
                if (fresh && held <= 1) {
                    // a click's bullet starts where its own command had the shooter
                    CHECK(fabsf(shot.start[1] - us.At(clickStamp)[1]) < 0.1f);
                }
                if (!fresh) {
                    CHECK(shot.enemy == enemy->origin); // nobody is moved for their shots
                }
                // the trace alone finds them where they were
                CHECK(Vector(enemy->edict->s.origin) == enemy->origin);
                CHECK(fabsf(enemy->edict->r.absmin[1] - (enemy->origin[1] + enemy->mins[1] - 1)) < 0.01f);
                CHECK(enemy->edict->r.linked);
                CHECK(fabsf(enemy->origin[1] - shot.enemy[1]) <= enemy->velocity[1] * 0.001f * FRAME_MSEC + 0.01f);
            }
            fire = false;
            // the snapshot tells them of the newest command it has run (PlayerMove_Report)
            RP_ClickAck(
                &lead,
                frame,
                shooter->edict->r.svFlags & SVF_NEWESTMOVE ? shooter->client->newestMove.commandTime
                                                           : shooter->client->ps.commandTime
            );
        }

        const double now = t - lag;

        // the picture
        float ahead = fresh ? RP_AimMean(&lead) : RP_ClickMean(&lead);
        if (ahead < 0) {
            ahead = (float)(lag + sc.uplink);
        }
        const Vector drawn = them.At(now + ahead) - us.At(now);

        yaw = t < stillUntil ? still : RAD2DEG(atan2f(drawn[1], drawn[0]));
        if (sc.aim == Aim::Swing && t < nextClick && t >= onThem) {
            yaw += 5;
        }

        // a click on the picture before is read now, and its command gets this frame's aim (CL_ClickEyeInfo)
        if (clicked == Click::Made) {
            clicked  = Click::Read;
            clickYaw = yaw;
        }
        // every other command due goes out with the view of the frame that makes it (CL_RefreshEyeAngles)
        while (now - enemyStamp >= CMD_MSEC) {
            Packet p {};

            enemyStamp += CMD_MSEC;
            p.arrival         = t + 20;
            p.cmd.serverTime  = enemyStamp;
            p.cmd.forwardmove = 127;
            p.cmd.angles[YAW] = ANGLE2SHORT(90) - enemy->client->ps.delta_angles[YAW];
            p.cmd.buttons     = BUTTON_RUN;
            p.eyes.ofs[2]     = EYE_HEIGHT;
            p.eyes.angles[1]  = 90;
            way[ENEMY].push_back(p);
        }
        while (now - stamp >= CMD_MSEC) {
            Packet p {};

            stamp += CMD_MSEC;
            p.arrival = t + sc.uplink + ((stamp - start + lag) / CMD_MSEC * 7 % 11) * sc.jitter / 10.0;
            if (!way[SHOOTER].empty()) {
                p.arrival = Q_max(p.arrival, way[SHOOTER].back().arrival);
            }
            p.cmd.serverTime = stamp;
            p.cmd.rightmove  = sc.strafe;
            p.cmd.buttons    = BUTTON_RUN | buttons;
            p.eyes.ofs[2]    = EYE_HEIGHT;
            p.eyes.angles[1] = clicked == Click::Read ? clickYaw : yaw;
            clicked          = Click::None;
            way[SHOOTER].push_back(p);
            RP_ClickCmd(&lead, stamp, now);
        }
        RP_ClickFrame(&lead, (int)now, (float)(now - (int)now), CMD_MSEC, 0);

        // what the hand does on the picture
        if (buttons && t >= release && sc.aim != Aim::Held) {
            buttons = 0;
        }
        if (t >= nextClick) {
            buttons = BUTTON_ATTACKLEFT;
            clicked = Click::Made;
            release = t + 70;
            onThem  = t + 1.5 * sc.frameMsec;
            // at another moment of the server's frame each time
            nextClick += sc.aim == Aim::Held ? 1e9 : 307;
            if (sc.aim == Aim::Still) {
                still      = yaw;
                stillUntil = t + 150;
            }
        }
    }

    CHECK(!shooter->IsSpectator() && !enemy->IsSpectator());
    // even movement is what the drawing is right for: the test must have had it
    CHECK(enemy->velocity[1] > 150 && fabsf(enemy->velocity[0]) < 1);
    CHECK(result.shots.size() >= 20);
    for (float ahead : result.ahead) {
        result.mean += ahead / result.ahead.size();
        result.worst = Q_max(result.worst, fabsf(ahead));
    }
    return result;
}

static const char *const AIMS[] = {
    "still crosshair, one click", "following, one click", "swinging, one click", "following, held"
};

static Result Report(const Scenario& sc)
{
    const Result r = Run(sc);

    printf(
        "%4.1f ms a picture, %2d to %3d ms uplink, %s, %-26s: %2d shots, %+6.2f units on average, %6.2f at worst\n",
        sc.frameMsec,
        sc.uplink,
        sc.uplink + sc.jitter,
        sc.strafe ? "strafing" : "standing",
        AIMS[(int)sc.aim],
        (int)r.shots.size(),
        r.mean,
        r.worst
    );
    return r;
}

static bool Same(const Result& a, const Result& b)
{
    if (a.shots.size() != b.shots.size()) {
        return false;
    }
    for (size_t i = 0; i < a.shots.size(); i++) {
        if (a.shots[i].start != b.shots[i].start || a.shots[i].end != b.shots[i].end
            || a.shots[i].enemy != b.shots[i].enemy) {
            return false;
        }
    }
    return true;
}

int main(void)
{
    InitGame();

    // the clients are told in the server's info, and nobody can set it
    const cvar_t& told = g_cvars["g_clickTime"].cvar;
    CHECK(told.integer == 1 && (told.flags & CVAR_SERVERINFO) && (told.flags & CVAR_ROM));

    Run({Aim::Follow, 8, 25, 0, NULL}); // the first moves turn both players from how they spawned
    for (const Scenario& line : std::initializer_list<Scenario> {
             {Aim::Still, 8, 25, 0, NULL},
             {Aim::Still, 8, 25, 127, NULL},
             {Aim::Still, 1000.0 / 60, 25, 0, NULL},
             {Aim::Still, 4, 7, 0, NULL},
             {Aim::Still, 7, 70, 127, NULL},
             {Aim::Still, 8, 25, 127, NULL, 40},
    }) {
        for (Aim aim : {Aim::Still, Aim::Follow, Aim::Swing, Aim::Held}) {
            Scenario sc = line;

            sc.aim = aim;

            // a client that doesn't tell of cg_remotePrediction, as a stock one, and one that has it off
            printf("stock: ");
            const Result stock = Report(sc);
            sc.prediction      = "0";
            CHECK(Same(Run(sc), stock));

            // and one that has it on: every bullet where the crosshair was. A command's 10 ms are up
            // to 2.75 units of the other player's way, and as much of the shooter's own. A picture's
            // time more, because a command has the view of the picture after the one its lead is from:
            // right for a still crosshair, as RP_ClickMean is
            const float picture = 0.275f * sc.frameMsec;
            sc.prediction       = "1";
            printf("ours:  ");
            const Result on = Report(sc);
            CHECK(fabsf(on.mean) < 2 + picture);
            CHECK(on.worst < stock.worst);
            if (!sc.jitter) {
                CHECK(on.worst < 5 + picture);
                for (const Shot& shot : on.shots) {
                    CHECK(shot.hit || sc.frameMsec > 10);
                }
            } else if (aim != Aim::Held) {
                // (a held button's aim is as late as the packet that brings it, as before)
                CHECK(on.worst < 7 + picture);
            }
        }
    }

    // the other player runs behind a wall, with a click at every moment around it: no hit on a spot
    // that is behind it by the server's frame. A bush stops no bullet, so it takes none of them away
    int hits[2] = {}, retaken[2] = {}, late = 0;

    g_wall = true;
    for (int bush : {0, 1}) {
        g_wallSurface = bush ? SURF_FOLIAGE : 0;
        for (int first = 2000; first < 2307; first += 5) {
            const Result r = Run({Aim::Follow, 8, 25, 0, "1", 0, first});

            for (size_t i = 0; i < r.shots.size(); i++) {
                hits[bush] += r.shots[i].hit;
                retaken[bush] += r.shots[i].retaken;
                late += !bush && r.shots[i].hit && r.shots[i].place[1] + r.ahead[i] > 0;
            }
        }
    }
    g_wall = false;
    printf("behind a wall: %d hits, %d judged again; a bush: %d hits\n", hits[0], retaken[0], hits[1]);
    CHECK(!late);
    CHECK(retaken[0] > 0 && !retaken[1]);
    CHECK(hits[0] < hits[1]);

    // nobody is put back on the way of a spawn or a teleport
    Player *enemy = PlayerNum(ENEMY);
    enemy->setOrigin(enemy->origin + Vector(0, 400, 0));
    CHECK(enemy->OriginAgo(FRAME_MSEC) == enemy->origin);

    if (failures) {
        fprintf(stderr, "%d failure(s)\n", failures);
        return 1;
    }
    printf("test_click_shot: ok\n");
    return 0;
}
