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

// dm_mapfixes.cpp: places outside the stock multiplayer maps that players get to (g_mapfixes)
//
// Players on each other's heads get over walls and onto roofs, from where they
// see and shoot through the backs of the walls. The boxes, inside which nobody
// stays alive, are those of Hokum's and Armo's map fix 2.4 (2004). Two of the
// places can be jumped to alone: a wall is in the way there, and one over the
// casks its crates stood on. Omaha's mines leave two gaps.

#include "g_local.h"
#include "level.h"
#include "scriptthread.h"
#include "trigger.h"
#include "dm_mapfixes.h"

struct mapBox_t {
    const char *map;
    float       mins[3];
    float       maxs[3];
};

static const mapBox_t outOfBounds[] = {
    {"dm/mohdm1",     {-1684.82, 150, 786.49},        {-261.55, 891.85, 947.58} }, // a roof
    {"dm/mohdm1",     {1760.87, 911.13, 176.13},      {2208.87, 1568.87, 231.88}}, // behind a wall
    {"dm/mohdm1",     {-240.83, -1552.87, 0.13},      {1264.87, -1103.13, 1000} }, // behind the gate

    {"dm/mohdm2",     {-3592.87, 1080.75, -96},       {-1158.57, 2214.4, -95.88}}, // under the map
    {"dm/mohdm2",     {-2136.87, -719.08, 630},       {-2130, -716.29, 640}     }, // on top of a wall
    {"dm/mohdm2",     {-2605.76, 313.83, 500},        {-2175.51, 320.17, 1000}  }, // on top of a wall

    // under the map, and far down: OutOfBounds spares everyone in the first seconds after they spawn
    {"dm/mohdm3",     {-10723.87, -1526.62, -16000},  {7353.34, 704.87, -215.88}},

    {"dm/mohdm4",     {-4000, -6000, 0.13},           {3000, 8000, 0.14}        }, // under the map
    {"dm/mohdm4",     {117, 2740, 144},               {275, 2740, 150}          }, // on top of the sewers
    {"dm/mohdm4",     {256.87, 2767.13, 144},         {275, 3168.88, 150}       },
    {"dm/mohdm4",     {256.87, 3190, 144},            {752.87, 3215.13, 150}    },
    {"dm/mohdm4",     {415, 3056, 144},               {720, 3080, 150}          },
    {"dm/mohdm4",     {390, 2640, 144},               {390, 3056, 150}          },
    {"dm/mohdm4",     {117, 2625, 144},               {390, 2625, 150}          },
    {"dm/mohdm4",     {117, 1650, 144},               {740, 1650, 150}          },
    {"dm/mohdm4",     {755, 1400, 144},               {755, 1650, 150}          },
    {"dm/mohdm4",     {650, 1400, 144},               {650, 1540, 150}          },
    {"dm/mohdm4",     {117, 1545, 144},               {650, 1545, 150}          },

    {"dm/mohdm6",     {698.46, -1056.88, 592.66},     {1248.87, -369.89, 800}   }, // a roof

    {"dm/mohdm7",     {-2912.87, 719.15, 445},        {-1951.13, 991.73, 600}   }, // above the roofs

    {"obj/obj_team1", {-1354.18, -949.29, -511.88},   {6000, 5128.88, -511.77}  }, // under the map
};

// A client is told a box's size from its middle, up to 511 to each side in x,
// 255 in y and 511 up: a longer wall is made of several
static const mapBox_t playerWalls[] = {
    // off the church's tower
    {"dm/mohdm4", {720, 3370, 900},  {1000, 3530, 1400}},

    // over the casks in the cellar. With their eyes above 216 there, players of the
    // original game see no walls in the sewers, and those who are in them: this
    // server sends them (sv_fatpvs). A jump from the floor stays below
    {"dm/mohdm4", {956, 840, 224},   {1148, 964, 256}  },

    // onto the roof
    {"dm/mohdm6", {688, -1088, 560}, {696, -724, 960}  },
    {"dm/mohdm6", {688, -1088, 960}, {696, -724, 1360} },
    {"dm/mohdm6", {688, -724, 560},  {696, -360, 960}  },
    {"dm/mohdm6", {688, -724, 960},  {696, -360, 1360} },
    {"dm/mohdm6", {696, -368, 560},  {1260, -360, 960} },
    {"dm/mohdm6", {696, -368, 960},  {1260, -360, 1360}},
};

static const mapBox_t mines[] = {
    // along the edge of the western bluff
    {"obj/obj_team3", {-2304, -760, -392}, {-1408, -192, 800}},
    // at the water, past the end of the eastern mines
    {"obj/obj_team3", {3136, -5600, -600}, {4352, -5440, 320}},
};

class TriggerOutOfBounds : public Trigger
{
public:
    CLASS_PROTOTYPE(TriggerOutOfBounds);

    TriggerOutOfBounds();

    void OutOfBounds(Event *ev);
};

CLASS_DECLARATION(Trigger, TriggerOutOfBounds, NULL) {
    {&EV_Trigger_Effect, &TriggerOutOfBounds::OutOfBounds},
    {NULL,               NULL                            }
};

TriggerOutOfBounds::TriggerOutOfBounds()
{
    // everyone in it, not one after the other
    wait = 0;
}

void TriggerOutOfBounds::OutOfBounds(Event *ev)
{
    Entity *const other = ev->GetEntity(1);

    if (!other || other->IsDead()) {
        return;
    }

    // not in the first seconds after they spawn, as for the console command
    other->ProcessEvent(EV_Kill);

    if (other->IsDead()) {
        gi.SendServerCommand(
            other->edict - g_entities, "print \"" HUD_MESSAGE_WHITE "%s\n\"", gi.LV_ConvertString("Out of bounds")
        );
    }
}

static void SetBox(Entity *ent, const mapBox_t& box, const Vector& from)
{
    ent->setOrigin(from);
    ent->setSize(Vector(box.mins) - from, Vector(box.maxs) - from);
}

/*
====================
G_IsStockScript

Whether a script is the game's own, not a mod's
====================
*/
bool G_IsStockScript(const char *name, long size, int crc)
{
    void      *buffer = NULL;
    const long length = gi.FS_ReadFile(name, &buffer, qtrue);
    bool       stock;

    if (length <= 0 || !buffer) {
        return false;
    }

    stock = length == size && gi.CalcCRC((unsigned char *)buffer, length) == crc;
    gi.FS_FreeFile(buffer);

    return stock;
}

// whether the map has the game's own global/minefield.scr
static bool stockMinefieldScript;

/*
====================
G_TakeOverMines

The script blows up one player half a second to a second after their first
step, and only looks for the next one 3 seconds later: whoever follows them
runs through. The trigger does it instead, and the script's thread goes: whatever
else waits for the trigger, a mod's thread, still hears of it. Mines that another
script handles, a mod's or the map's own, stay with it. Returns whether the
trigger's mines were the script's
====================
*/
bool G_TakeOverMines(Entity *trigger)
{
    const ConList *const threads = trigger->m_NotifyList ? trigger->m_NotifyList->findKeyValue(STRING_TRIGGER) : NULL;
    bool                 taken   = false;

    if (!threads || !stockMinefieldScript) {
        return false;
    }

    // a copy: a thread that goes takes itself off the trigger's list
    const ConList waiting = *threads;

    for (int i = 1; i <= waiting.NumObjects(); i++) {
        Listener *const thread = waiting.ObjectAt(i);

        if (thread && thread->isSubclassOf(ScriptThread)
            && static_cast<ScriptThread *>(thread)->FileName() == "global/minefield.scr") {
            delete thread;
            taken = true;
        }
    }

    return taken;
}

static bool AreMapFixesOn()
{
    return g_gametype->integer != GT_SINGLE_PLAYER && g_mapfixes->integer && level.IsStockMap();
}

/*
====================
G_SpawnMines

On every start of the map, before its script: whenever that starts the game's
mines, these are among them. Their origin is the map's, as that of its own is
====================
*/
void G_SpawnMines()
{
    stockMinefieldScript = G_IsStockScript("global/minefield.scr", 3017, 0xf62b);

    if (!AreMapFixesOn() || !stockMinefieldScript) {
        return;
    }

    for (const mapBox_t& box : mines) {
        if (!Q_stricmp(level.mapname, box.map)) {
            TriggerAll *const minefield = new TriggerAll;

            // the name is what the script goes by, and tells bots to stay away
            minefield->SetTargetName("minefield");
            SetBox(minefield, box, vec_zero);
        }
    }
}

/*
====================
G_SpawnMapFixes

On every start of the map, after its own script has made its things
====================
*/
void G_SpawnMapFixes()
{
    if (!AreMapFixesOn()) {
        return;
    }

    // obj_team4 is the same map as mohdm4
    const char *const map = !Q_stricmp(level.mapname, "obj/obj_team4") ? "dm/mohdm4" : level.mapname.c_str();

    for (const mapBox_t& box : outOfBounds) {
        if (!Q_stricmp(map, box.map)) {
            SetBox(new TriggerOutOfBounds, box, box.mins);
        }
    }

    for (const mapBox_t& box : playerWalls) {
        if (!Q_stricmp(map, box.map)) {
            Entity *const wall = new Entity;

            wall->setContents(CONTENTS_PLAYERCLIP);
            wall->setSolidType(SOLID_BBOX);
            // clients, stock ones too, stop at it before the server's answer
            wall->edict->r.svFlags |= SVF_SENDPVS;
            SetBox(wall, box, Vector((box.mins[0] + box.maxs[0]) / 2, (box.mins[1] + box.maxs[1]) / 2, box.mins[2]));
        }
    }
}
