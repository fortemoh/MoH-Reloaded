/*
===========================================================================
Copyright (C) 2025 the OpenMoHAA team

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
// cg_servercmds_filter.c -- filtered server commands

#include "cg_local.h"
#include "cg_servercmds_filter.h"
#include "../qcommon/cmd_split.h"

//
// List of variables allowed to be changed by the server
//
static const char *whiteListedVariables[] = {
    // some mods set this variable to make the sky uniform
    "r_fastsky",

    "ui_hud",
    "subtitle0",
    "subtitle1",
    "subtitle2",
    "subtitle3",
    "name",

    // for 3rd person server
    "cg_3rd_person",
    "cg_cameraverticaldisplacement"
};

//
// List of variables allowed to be changed by the server
//
static const char *whiteListedLocalServerVariables[] = {"cg_marks_add"};

//
// List of commands allowed to be executed by the server
//
static const char *whiteListedCommands[] = {
    //
    // HUD
    //==========
    "pushmenu",
    "pushmenu_teamselect",
    "pushmenu_weaponselect",
    "popmenu",
    "globalwidgetcommand", // used for mods adding custom HUDs
    "ui_hud",
    "ui_addhud",
    "ui_removehud",
    "echo", // to print stuff client-side

    //
    // Sounds
    //==========
    "tmstart",
    "tmstartloop",
    "tmstop",
    "tmvolume",
    "play",
    "playmp3",
    "stopmp3",

    //
    // Misc
    //==========
    "primarydmweapon",
    "wait",
    "+moveup", // workaround for mods that want to prevent inactivity when handling the spectate
    "-moveup",
    "screenshot",
    "screenshotJPEG",
    "levelshot",
    "`stufftext" // Stufftext detection from Reborn, the player gets kicked without it
};

//
// List of commands allowed to be executed locally
// (when the client also runs the server)
//
static const char *whiteListedLocalServerCommands[] = {
    // Used by briefings
    "spmap",
    "map",
    "disconnect",

    "showmenu",
    "hidemenu",
    "ui_hidemouse",
    "ui_showmouse"
};

/*
====================
CG_IsVariableAllowed

Returns whether or not the variable should be filtered
====================
*/
static qboolean CG_IsVariableAllowed(const char *name)
{
    size_t i;

    for (i = 0; i < ARRAY_LEN(whiteListedVariables); i++) {
        if (!Q_stricmp(name, whiteListedVariables[i])) {
            return qtrue;
        }
    }

    if (cgs.localServer) {
        for (i = 0; i < ARRAY_LEN(whiteListedLocalServerVariables); i++) {
            if (!Q_stricmp(name, whiteListedLocalServerVariables[i])) {
                return qtrue;
            }
        }
    }

    // Filtered
    return qfalse;
}

/*
====================
CG_IsSetVariableFiltered

Returns whether or not the variable should be filtered
====================
*/
static qboolean CG_IsSetVariableAllowed(const char *name, char type)
{
    cvar_t *var;

    if (CG_IsVariableAllowed(name)) {
        return qtrue;
    }

    if (type != 'a' && type != 's') {
        // Only allow ephemeral or userinfo variables

        var = cgi.Cvar_Find(name);
        if (!var) {
            // Allow as it doesn't exist
            return qtrue;
        }

        if (var->flags & CVAR_USER_CREATED) {
            // Allow, it's user-created, wouldn't cause issues
            return qtrue;
        }
    }

    // Filtered
    return qfalse;
}

/*
====================
CG_IsCommandAllowed

Returns whether or not the variable should be filtered
====================
*/
static qboolean CG_IsCommandAllowed(const char *name)
{
    size_t  i;
    cvar_t *var;

    for (i = 0; i < ARRAY_LEN(whiteListedCommands); i++) {
        if (!Q_stricmp(name, whiteListedCommands[i])) {
            return qtrue;
        }
    }

    if (cgs.localServer) {
        // Allow more commands when the client is hosting the server
        // Mostly used on single-player mode, like when briefings switch to the next map
        for (i = 0; i < ARRAY_LEN(whiteListedLocalServerCommands); i++) {
            if (!Q_stricmp(name, whiteListedLocalServerCommands[i])) {
                return qtrue;
            }
        }
    }

    // Cmd_ExecuteString resolves commands and aliases before cvars, so refuse
    // any bare variable invocation whose name collides with a command or alias.
    if (cgi.Cmd_Exists && cgi.Cmd_Exists(name)) {
        return qfalse;
    }

    //
    // Test variables
    //
    if (CG_IsVariableAllowed(name)) {
        return qtrue;
    }

    var = cgi.Cvar_Find(name);
    if (var && (var->flags & CVAR_USER_CREATED)) {
        // Allow, it's user-created, wouldn't cause issues
        return qtrue;
    }

    return qfalse;
}

/*
====================
CG_IsWidgetCommandAllowed

globalwidgetcommand <widget> <event> [args]: a widget event that gives a button
a command to run, or links a widget to a cvar that it then writes, is checked
as the command or the set would be
====================
*/
// Safe presentation, layout, styling, HUD stat, and sound events allowed over
// remote globalwidgetcommand. Command-setting events (stuffcommand, hovercommand,
// mouseawaycommand, checked_command, unchecked_command, showcommand, hidecommand,
// additem, addconfigstringitem, addpopup), synthetic input/interaction events
// (*_mouse_*, button_pressed, mouse_entered/exited/moved, autoinc/autodec,
// listbase_item_*), and widget destruction/lifecycle events (immediateremove,
// remove, delete, floatingwindow_close_pressed, widget_destroyed, deactivated,
// Listener script/thread events) are all refused by default.
static const char *const allowedWidgetEvents[] = {
    "hide", "enable", "disable", "fadein", "fadesequence",
    "title", "font", "bgcolor", "fgcolor", "borderstyle", "bordercolor",
    "shader", "tileshader", "hovershader", "pressedshader",
    "checked_shader", "unchecked_shader",
    "leftshader", "rightshader", "thumbshader",
    "menushader", "selmenushader",
    "highlight_bgcolor", "highlight_fgcolor",
    "popup_bgcolor", "popup_fgcolor", "popup_highlight_bgcolor", "popup_highlight_fgcolor",
    "textalign", "dontlocalize", "shadow", "shape", "drawcache", "outlinedtext",
    "size", "rect", "align", "anchor", "direction", "stretch", "virtualres",
    "noparentclip", "noparentadjust", "ordernumber",
    "flowafter", "flowbefore", "flowbelow", "fitbelow", "fitwidth", "moveif",
    "bgfill", "fullscreen",
    "enabledcvar", "scalecvar", "rotatecvar", "alphacvar", "colorcvar", "widthcvar",
    "linkstring", "linkcvartoshader",
    "playerstat", "playerstatalpha", "playerstatconfigstring", "maxplayerstat", "itemstat",
    "statbar", "statbar_shader", "statbar_shader_flash", "statbar_shader_marker",
    "statbar_tileshader", "statbar_tileshader_flash",
    "statbar_endangles", "statbar_needlewidth", "statbar_rotatorsize",
    "rendermodel", "modeloffset", "modelrotateoffset", "modelangles",
    "modelscale", "modelanim", "modelaspect", "modelstudio",
    "feed", "boldfont", "fromtop", "team", "icons", "countfont",
    "setrange", "slidertype", "stepsize", "deleteallitems",
    "stopsound", "clicksound", "hoversound", "oneshotsound",
};

static qboolean CG_IsAllowedWidgetEventName(const char *name)
{
    size_t i;

    for (i = 0; i < ARRAY_LEN(allowedWidgetEvents); i++) {
        if (!Q_stricmp(name, allowedWidgetEvents[i])) {
            return qtrue;
        }
    }
    return qfalse;
}

static qboolean CG_IsWidgetEventAllowed(const char *tok, const char *p, qboolean allowDelay)
{
    char arg[MAX_STRING_CHARS];

    // Listener::CommandDelay posts <event> [args...] after <delay> seconds;
    // require an explicit target event and validate it with the same rules (no nesting).
    if (!Q_stricmp(tok, "commanddelay")) {
        if (!allowDelay) {
            return qfalse;
        }
        if (!Cmd_StatementToken(&p, arg, sizeof(arg)) || !Cmd_StatementToken(&p, arg, sizeof(arg))) {
            return qfalse;
        }
        return CG_IsWidgetEventAllowed(arg, p, qfalse);
    }

    if (!Q_stricmp(tok, "linkcvar")) {
        return Cmd_StatementToken(&p, arg, sizeof(arg)) && CG_IsSetVariableAllowed(arg, 0);
    }

    return CG_IsAllowedWidgetEventName(tok);
}

static qboolean CG_IsWidgetCommandAllowed(const char *p)
{
    char tok[MAX_STRING_CHARS];

    // the widget's name, then the event's
    if (!Cmd_StatementToken(&p, tok, sizeof(tok)) || !Cmd_StatementToken(&p, tok, sizeof(tok))) {
        return qtrue;
    }

    return CG_IsWidgetEventAllowed(tok, p, qtrue);
}

static qboolean CG_IsScreenshotAllowed(const char *p)
{
    char tok[MAX_STRING_CHARS];

    if (!Cmd_StatementToken(&p, tok, sizeof(tok))) {
        return qtrue;
    }

    // Reject path separators / traversal / command-injection characters
    // (prevents overwriting savegames/configs or breaking out of centerprint)
    // and reject explicit width/height resample arguments over stufftext.
    if (strpbrk(tok, "/\\:\";\n\r") || strstr(tok, "..")) {
        return qfalse;
    }
    if (Cmd_StatementToken(&p, tok, sizeof(tok))) {
        return qfalse;
    }

    return qtrue;
}

/*
====================
CG_IsStatementAllowed

Returns whether or not the statement is filtered

Splits and tokenizes statements using cmd_split.h so what is checked matches
Cbuf_Execute and Cmd_TokenizeString. Refuses unclosed block comments or
statements >= sizeof(line). Verified by test_stufftext_filter (port/sftest.sh).
====================
*/
qboolean CG_IsStatementAllowed(char *cmd)
{
    const char *text = cmd;
    size_t      remaining = strlen(cmd);
    const char *p;
    char        line[MAX_STRING_CHARS];
    char        name[MAX_STRING_CHARS];
    char        var[MAX_STRING_CHARS];

    while (remaining > 0) {
        cmdScan_t scan = {qfalse, qfalse, 0};
        int       i    = Cmd_StatementLength(text, (int)remaining, &scan);

        if (((size_t)i == remaining && scan.block) || (size_t)i >= sizeof(line)) {
            return qfalse;
        }

        memcpy(line, text, (size_t)i);
        line[i] = 0;
        if ((size_t)i == remaining) {
            text += remaining;
            remaining = 0;
        } else {
            text += i + 1;
            remaining -= (size_t)(i + 1);
        }

        p = line;
        if (!Cmd_StatementToken(&p, name, sizeof(name))) {
            continue;
        }

        if (!Q_stricmp(name, "set") || !Q_stricmp(name, "setu") || !Q_stricmp(name, "seta")
            || !Q_stricmp(name, "sets") || !Q_stricmp(name, "append")) {
            char type;

            if (Q_stricmp(name, "append")) {
                type = (char)tolower((unsigned char)name[3]);
            } else {
                type = 0;
            }

            //
            // variable
            //
            Cmd_StatementToken(&p, var, sizeof(var));

            if (!CG_IsSetVariableAllowed(var, type)) {
                return qfalse;
            }
        } else {
            //
            // normal command
            //
            if (!CG_IsCommandAllowed(name)) {
                return qfalse;
            }

            if (!Q_stricmp(name, "globalwidgetcommand") && !CG_IsWidgetCommandAllowed(p)) {
                return qfalse;
            }

            if ((!Q_stricmp(name, "screenshot") || !Q_stricmp(name, "screenshotJPEG")) && !CG_IsScreenshotAllowed(p)) {
                return qfalse;
            }
        }
    }

    return qtrue;
}
