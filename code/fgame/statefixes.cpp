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

// statefixes.cpp: faults in Allied Assault's own player states (global/mike_torso.st and mike_legs.st)
//
// What a player does next is up to these two files, which mods replace. The
// changes below are made to the text of the game's own, byte for byte, as it's
// loaded. Any other file is used exactly as it is.

#include "g_local.h"
#include "../corepp/script.h"
#include "dm_mapfixes.h"
#include "statefixes.h"

struct stateFix_t {
    const char    *state;
    const char    *text; // only the first one in the state
    const char    *newText;
    cvar_t *const *setting; // none: always
};

static const stateFix_t stateFixes[] = {
    // holding fire doesn't keep the shotgun or a rocket launcher from being reloaded or put away
    {"ATTACK_SHOTGUN_PRIMARY", "!ATTACK_PRIMARY ANIMDONE_TORSO", "ANIMDONE_TORSO"},
    {"ATTACK_BAZOOKA_PRIMARY", "!ATTACK_PRIMARY ANIMDONE_TORSO", "ANIMDONE_TORSO"},

    // a rifle whose reload is cut short goes back to the right hand, without the clip
    {"RELOAD_INTERUPTED", "STAND", "RELOAD_INTERUPTED_CORRECT_ATTACHMENTS"},
    // nor does a shot that ends the reload leave the round in the hand
    {"RELOAD_SPRINGFIELD_END",
     "viewmodelanim reload_end", "viewmodelanim reload_end\n"
     "removeattachedmodel tag_weapon_right 0 models/ammo/springfield_clip_reload.tik"},

    // a weapon taken out in the air is held as that weapon, as on the ground
    {"FALL", "+CROUCH", "+CROUCH\nFALL : +HAS_WEAPON\nFALL : -HAS_WEAPON"},
    {"FALL_DUCKED", "ONGROUND", "ONGROUND\nFALL_DUCKED : +HAS_WEAPON\nFALL_DUCKED : -HAS_WEAPON"},
    {"FALL_DUCKED_WANT_STAND",
     "+CROUCH", "+CROUCH\nFALL_DUCKED_WANT_STAND : +HAS_WEAPON\nFALL_DUCKED_WANT_STAND : -HAS_WEAPON"},

    // a grenade dropped with the click that pulls its pin doesn't leave the hands empty until death
    {"CHARGE_ATTACK_GRENADE", "RELEASE_KILLED_FRAG", "STAND : !HAS_WEAPON\nRELEASE_KILLED_FRAG"},
    {"CHARGE_ATTACK_GRENADE_SECONDARY", "RELEASE_KILLED_FRAG", "STAND : !HAS_WEAPON\nRELEASE_KILLED_FRAG"},

    // a switch doesn't wait for the bolt or the pump at the end of a reload
    {"RELOAD_SPRINGFIELD_END", "KILLED", "KILLED\nRELOAD_INTERUPTED_CORRECT_ATTACHMENTS : NEW_WEAPON", &g_reloadswitch},
    {"RELOAD_SHOTGUN_END", "KILLED", "KILLED\nRELOAD_INTERUPTED_CORRECT_ATTACHMENTS : NEW_WEAPON", &g_reloadswitch},

    // an empty pistol can hit until the new clip is in. The reload starts over after it
    {"RELOAD_PISTOL",
     "IS_USING_TURRET", "IS_USING_TURRET\nATTACK_PISTOL_SECONDARY : +ATTACK_SECONDARY !HAS_AMMO_IN_CLIP \"mainhand\"",
     &g_emptywhip},
    {"ATTACK_PISTOL_SECONDARY", "viewmodelanim", "correctweaponattachments\nviewmodelanim", &g_emptywhip},

    // the bolt isn't worked after the last round, the reload does that
    {"ATTACK_RIFLE_PRIMARY",
     "ATTACK_SPRINGFIELD_RECHAMBER", "STAND : ANIMDONE_TORSO !HAS_AMMO_IN_CLIP \"mainhand\"\nATTACK_SPRINGFIELD_RECHAMBER",
     &g_skipemptybolt},

    // an underhand grenade goes by its own shortest time, not the overhand one's
    {"CHARGE_ATTACK_GRENADE_SECONDARY",
     "MIN_CHARGE_TIME_MET \"mainhand\"", "MIN_SECONDARY_CHARGE_TIME_MET",
     &g_quickunderhand},
    {"RELEASE_ATTACK_GRENADE_SECONDARY",
     "MIN_CHARGE_TIME_MET \"mainhand\"", "MIN_SECONDARY_CHARGE_TIME_MET",
     &g_quickunderhand},
};

/*
====================
G_LoadStates

Loads a file of player states, with the fixes if it's one of the game's own two
====================
*/
void G_LoadStates(Script& script, const char *name)
{
    script.LoadFile(name);

    if (!G_IsStockScript(name, 52586, 0xf2d1) && !G_IsStockScript(name, 44529, 0x35e5)) {
        // Spearhead's and Breakthrough's own are others
        if (g_target_game == target_game_e::TG_MOH) {
            gi.Printf("%s isn't the game's own: it's used as it is, without the fixes for the stock file\n", name);
        }
        return;
    }

    str text = script.buffer;

    for (const stateFix_t& fix : stateFixes) {
        const char *const state = strstr(text, va("\nstate %s\r", fix.state));

        // each state is in one of the two files
        if (state && (!fix.setting || (*fix.setting)->integer)) {
            const char *const at = strstr(state, fix.text);

            text = str(text, at - text.c_str()) + fix.newText + (at + strlen(fix.text));
        }
    }

    script.LoadFile(name, text.length(), text.c_str());
}
