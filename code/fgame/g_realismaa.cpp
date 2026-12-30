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

// g_realismaa.cpp: realism mode in Allied Assault, the values of CKR's realism
// mod 1.1 for guns and grenades, but 55 for a hit with a pistol itself. It stays
// off, for all of them, on a server that has guns of its own from a pk3: they
// aren't mixed with these.

#include "g_local.h"
#include "entity.h"
#include "weapon.h"
#include "g_realismaa.h"
#include "dm_manager.h"
#include "../corepp/tiki.h"

// Init commands as they are in the game's files, and in realism mode
struct realismCommand_t {
    const char *model;
    const char *stock;
    const char *realism;
};

static const realismCommand_t realismGuns[] = {
    {"models/weapons/colt45.tik",      "dmstartammo 100",                    "dmstartammo 21"                    },
    {"models/weapons/colt45.tik",      "dmbulletdamage 30",                  "dmbulletdamage 75"                 },
    {"models/weapons/colt45.tik",      "secondary dmbulletdamage 35",        "secondary dmbulletdamage 55"       },
    {"models/weapons/p38.tik",         "dmstartammo 100",                    "dmstartammo 24"                    },
    {"models/weapons/p38.tik",         "dmbulletdamage 35",                  "dmbulletdamage 60"                 },
    {"models/weapons/p38.tik",         "secondary dmbulletdamage 35",        "secondary dmbulletdamage 55"       },

    {"models/weapons/m1_garand.tik",   "dmstartammo 200",                    "dmstartammo 128"                   },
    {"models/weapons/m1_garand.tik",   "dmbulletdamage 48",                  "dmbulletdamage 104"                },
    {"models/weapons/m1_garand.tik",   "dmmovementspeed 0.94",               "dmmovementspeed 1"                 },
    {"models/weapons/kar98.tik",       "dmstartammo 200",                    "dmstartammo 60"                    },
    {"models/weapons/kar98.tik",       "dmbulletdamage 90",                  "dmbulletdamage 106"                },
    {"models/weapons/kar98.tik",       "dmmovementspeed 0.94",               "dmmovementspeed 1"                 },

    {"models/weapons/springfield.tik", "dmstartammo 50",                     "dmstartammo 60"                    },
    {"models/weapons/springfield.tik", "zoom 20",                            "zoom 30"                           },
    {"models/weapons/springfield.tik", "dmzoomspreadmult 0.055",             "dmzoomspreadmult 0.057"            },
    {"models/weapons/springfield.tik", "dmmovementspeed 0.8",                "dmmovementspeed 1"                 },
    {"models/weapons/KAR98sniper.tik", "dmstartammo 50",                     "dmstartammo 60"                    },
    {"models/weapons/KAR98sniper.tik", "dmfiredelay 2.0",                    "dmfiredelay 1.1"                   },
    {"models/weapons/KAR98sniper.tik", "dmzoomspreadmult 0.055",             "dmzoomspreadmult 0.045"            },
    {"models/weapons/KAR98sniper.tik", "dmmovementspeed 0.8",                "dmmovementspeed 1"                 },

    {"models/weapons/thompsonsmg.tik", "dmstartammo 200",                    "dmstartammo 180"                   },
    {"models/weapons/thompsonsmg.tik", "dmbulletdamage 25",                  "dmbulletdamage 75"                 },
    {"models/weapons/thompsonsmg.tik", "dmbulletspread 40 40 50 50",         "dmbulletspread 70 70 130 130"      },
    {"models/weapons/thompsonsmg.tik", "dmmovementspeed 0.96",               "dmmovementspeed 1"                 },
    {"models/weapons/mp40.tik",        "dmstartammo 200",                    "dmstartammo 192"                   },
    {"models/weapons/mp40.tik",        "dmbulletdamage 25",                  "dmbulletdamage 60"                 },
    {"models/weapons/mp40.tik",        "dmbulletspread 38 38 50 50",         "dmbulletspread 60 60 130 130"      },
    {"models/weapons/mp40.tik",        "dmmovementspeed 0.96",               "dmmovementspeed 1"                 },

    {"models/weapons/bar.tik",         "dmstartammo 200",                    "dmstartammo 240"                   },
    {"models/weapons/bar.tik",         "dmbulletdamage 30",                  "dmbulletdamage 104"                },
    {"models/weapons/bar.tik",         "dmfirespreadmult 0.35 0.65 160 0.7", "dmfirespreadmult 0.38 0.68 200 1.5"},
    {"models/weapons/bar.tik",         "dmmovementspeed 0.89",               "dmmovementspeed 0.85"              },
    {"models/weapons/mp44.tik",        "dmstartammo 200",                    "dmstartammo 180"                   },
    {"models/weapons/mp44.tik",        "dmbulletdamage 27",                  "dmbulletdamage 80"                 },
    {"models/weapons/mp44.tik",        "dmmovementspeed 0.89",               "dmmovementspeed 0.85"              },

    {"models/weapons/shotgun.tik",     "dmbulletcount 20",                   "dmbulletcount 12"                  },
    {"models/weapons/shotgun.tik",     "dmbulletdamage 17",                  "dmbulletdamage 15"                 },
    {"models/weapons/shotgun.tik",     "dmmovementspeed 0.99",               "dmmovementspeed 1"                 },
};

static const realismCommand_t realismGrenades[] = {
    {"models/projectiles/M2FGrenade_primary.tik",       "speed 900", "speed 1000"},
    {"models/projectiles/steilhandgranate_primary.tik", "speed 900", "speed 1000"},
};

// Players start with g_nades of them, in both modes, or with g_nades_defend
// when the other side plants the bomb. g_nades 0: nobody has any
static const struct {
    const char *model;
    const_str   otherSide;
} grenades[] = {
    {"models/weapons/m2frag_grenade.tik",   STRING_AXIS  },
    {"models/weapons/steilhandgranate.tik", STRING_ALLIES},
};

// The seconds it takes to load a single round
struct realismReload_t {
    const char *model;
    float       time;
};

static const float           stockReloadTime  = 19 / 30.f;
static const realismReload_t realismReloads[] = {
    {"models/weapons/springfield.tik", 31 / 30.f},
    {"models/weapons/KAR98sniper.tik", 31 / 30.f},
    {"models/weapons/shotgun.tik",     35 / 30.f},
};

static bool realismAA;

// Whether a file's last command of this name, the one that counts, is this one.
// One for realism mode only counts too, so that a mod's own isn't overwritten.
static bool HasInitCommand(const dtikianim_t *a, const char *text)
{
    const size_t nameLength = strcspn(text, "0123456789");

    for (int i = a->num_server_initcmds - 1; i >= 0; i--) {
        char      **args  = a->server_initcmds[i].args;
        const int   first = !Q_stricmp(args[0], "realism") || !Q_stricmp(args[0], "dmrealism");
        str         command;

        for (int j = first; j < a->server_initcmds[i].num_args; j++) {
            command += str(args[j]) + " ";
        }

        if (!command.icmpn(text, nameLength)) {
            return !command.icmp(str(text) + " ");
        }
    }

    return false;
}

static void ApplyCommand(Entity *ent, const realismCommand_t& command)
{
    if (ent->model.icmp(command.model) || !HasInitCommand(ent->edict->tiki->a, command.stock)) {
        return;
    }

    char  *text  = const_cast<char *>(command.realism);
    Event *event = new Event(COM_Parse(&text));

    for (const char *token = COM_Parse(&text); *token; token = COM_Parse(&text)) {
        event->AddToken(token);
    }

    ent->ProcessEvent(event);
}

/*
====================
G_InitRealismAA

Before a map's entities spawn or come from a saved game: realism mode is on when
it is set and all the guns are the game's
====================
*/
void G_InitRealismAA()
{
    realismAA = false;

    if (!g_realismmode->integer || g_target_game >= target_game_e::TG_MOHTA) {
        return;
    }

    for (const realismCommand_t& command : realismGuns) {
        const dtiki_t *tiki = gi.modeltiki(command.model);

        if (!tiki || !HasInitCommand(tiki->a, command.stock)) {
            gi.Printf("Realism mode is off: %s isn't the game's own\n", command.model);
            return;
        }
    }

    realismAA = true;
}

/*
====================
G_ApplyRealismAA
====================
*/
void G_ApplyRealismAA(Entity *ent)
{
    if (g_target_game >= target_game_e::TG_MOHTA) {
        return;
    }

    for (const auto& grenade : grenades) {
        const bool    defends = dmManager.GetBombPlantTeam() == grenade.otherSide;
        const cvar_t *nades   = defends && g_nades->integer && g_nades_defend->integer ? g_nades_defend : g_nades;

        ApplyCommand(ent, {grenade.model, "dmstartammo 6", va("dmstartammo %i", nades->integer)});
    }

    if (!realismAA) {
        return;
    }

    for (const realismCommand_t& command : realismGuns) {
        ApplyCommand(ent, command);
    }

    for (const realismCommand_t& command : realismGrenades) {
        ApplyCommand(ent, command);
    }
}

/*
====================
G_SingleReloadTimeAA

How long it takes to load a single round, for an animation of that time
====================
*/
float G_SingleReloadTimeAA(const Weapon *weapon, float time)
{
    if (!realismAA || !weapon || fabs(time - stockReloadTime) > 0.01f) {
        return time;
    }

    for (const realismReload_t& reload : realismReloads) {
        if (!weapon->model.icmp(reload.model)) {
            return reload.time;
        }
    }

    return time;
}
