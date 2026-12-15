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
// UI features

#include "cg_local.h"
#include "../corepp/str.h"
#include "../client/keycodes.h"

// Changed: the chat window (F6) to All alone; team and private lines are say's
void CG_MessageMode_f(void)
{
    if (!cgs.gametype) {
        return;
    }

    cgi.UI_ToggleDMMessageConsole(100);
}

void CG_MessageSingleAll_f(void)
{
    if (!cgs.gametype) {
        return;
    }

    if (cgi.Argc() > 1) {
        cgi.SendClientCommand(va("dmmessage 0 %s\n", cgi.Args()));
    } else {
        cgi.UI_ToggleDMMessageConsole(-100);
    }
}

void CG_MessageSingleTeam_f(void)
{
    if (!cgs.gametype) {
        return;
    }

    if (cgi.Argc() > 1) {
        cgi.SendClientCommand(va("dmmessage -1 %s\n", cgi.Args()));
    } else {
        cgi.UI_ToggleDMMessageConsole(-200);
    }
}

void CG_MessageSingleClient_f(void)
{
    int clientNum;

    if (!cgs.gametype) {
        return;
    }

    clientNum = atoi(cgi.Argv(1));
    if (clientNum < 1 || clientNum > MAX_CLIENTS) {
        cgi.Printf(HUD_MESSAGE_CHAT_WHITE "Message Error: %s is a bad client number\n", cgi.Argv(1));
        return;
    }

    if (cgi.Argc() > 2) {
        int i;
        str sString;

        sString = "dmmessage ";
        sString += va("%i", clientNum);

        // copy the rest
        for (i = 2; i < cgi.Argc(); i++) {
            sString += va(" %s", cgi.Argv(i));
        }

        sString += "\n";
        cgi.SendClientCommand(sString.c_str());
    } else {
        cgi.UI_ToggleDMMessageConsole(-clientNum);
    }
}

void CG_InstaMessageMain_f(void)
{
    if (!voiceChat->integer) {
        return;
    }

    if (!cgs.gametype) {
        return;
    }

    cg.iInstaMessageMenu = -1;
}

void CG_InstaMessageGroupA_f(void)
{
    if (!cgs.gametype) {
        return;
    }

    cg.iInstaMessageMenu = 1;
}

void CG_InstaMessageGroupB_f(void)
{
    if (!cgs.gametype) {
        return;
    }

    cg.iInstaMessageMenu = 2;
}

void CG_InstaMessageGroupC_f(void)
{
    if (!cgs.gametype) {
        return;
    }

    cg.iInstaMessageMenu = 3;
}

void CG_InstaMessageGroupD_f(void)
{
    if (!cgs.gametype) {
        return;
    }

    cg.iInstaMessageMenu = 4;
}

void CG_InstaMessageGroupE_f(void)
{
    if (!cgs.gametype) {
        return;
    }

    cg.iInstaMessageMenu = 5;
}

void CG_HudPrint_f(void)
{
    cgi.Printf("\x1%s", cgi.Argv(1));
}

// the quick messages' groups: 1.11's five, Spearhead's five, Breakthrough's six (Liberation's)
static int CG_InstaMessageGroups(void)
{
    return cg_protocol >= PROTOCOL_MOHTA_MIN && cg_target_game >= TG_MOHTT ? 6 : 5;
}

// Display and key selection use the same one-based page, including the
// short groups. The client hides both NULL entries and empty strings.
static const char *const *CG_InstaMessageLines(int group)
{
    if (group < 1 || group > CG_InstaMessageGroups()) {
        return NULL;
    }
    return cg_protocol >= PROTOCOL_MOHTA_MIN ? pInstantMsgEng[group - 1] : pInstantMsgEng_ver6[group - 1];
}

void CG_DrawInstantMessageMenu(void)
{
    const int group = cg.iInstaMessageMenu;
    if (!group) {
        return;
    }

    const char *const *groups = cg_protocol >= PROTOCOL_MOHTA_MIN ? pInstantMsgGroupsEng : pInstantMsgGroupsEng_ver6;
    if (group < 0) {
        cgi.UI_DrawInstaMessage(NULL, groups, CG_InstaMessageGroups());
    } else if (const char *const *lines = CG_InstaMessageLines(group)) {
        cgi.UI_DrawInstaMessage(groups[group - 1], lines, ARRAY_LEN(pInstantMsgEng[0]));
    }
}

qboolean CG_CheckCaptureKey(int key, qboolean down, unsigned int time)
{
    char minKey = '1', maxKey = '9';

    if (!cg.iInstaMessageMenu || !down) {
        return qfalse;
    }

    if (cg_protocol >= protocol_e::PROTOCOL_MOHTA_MIN) {
        maxKey = '8';
    }

    if (key < minKey || key > maxKey) {
        if (key == K_ESCAPE || key == '0') {
            cg.iInstaMessageMenu = 0;
            return qtrue;
        }
        return qfalse;
    }

    if (cg.iInstaMessageMenu == -1) {
        // Changed: a group there is (the stock took a sixth on 1.11 and Spearhead)
        if (key - '0' > CG_InstaMessageGroups()) {
            cg.iInstaMessageMenu = 0;
        } else {
            cg.iInstaMessageMenu = key - '0';
        }
    } else if (cg.iInstaMessageMenu > 0) {
        const char *const *lines = CG_InstaMessageLines(cg.iInstaMessageMenu);
        const char        *line  = lines ? lines[key - '1'] : NULL;
        if (line && *line) {
            cgi.SendClientCommand(va("dmmessage 0 *%i%i\n", cg.iInstaMessageMenu, key - '0'));
            cg.iInstaMessageMenu = 0;
        }
    }

    return qtrue;
}
