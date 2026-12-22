// SPDX-License-Identifier: GPL-2.0-or-later
// The Reloaded scoreboard, team page and Competitive HUD share each "scores" reply and request.
#include <limits.h>
#include "client.h"
#include "cl_scores.h"

static clScores_t scores;
static bool       requested;
static unsigned   lastRequest;

const clScores_t& CL_Scores()
{
    return scores;
}

void CL_ClearScores()
{
    if (scores.sequence >= 0) {
        Cvar_Set("ui_hud_sb", "");
    }
    scores    = {};
    requested = false;
}

bool CL_RequestScores()
{
    // Use client time even for Tab. Demos never acknowledge reliable commands.
    const unsigned now = cls.realtime;
    if (clc.state != CA_ACTIVE || clc.demoplaying || (requested && now - lastRequest < 2000)
        || (unsigned)clc.reliableSequence - (unsigned)clc.reliableAcknowledge >= MAX_RELIABLE_COMMANDS - 1
        || !CL_CanSendCommand()) {
        return false;
    }
    requested   = true;
    lastRequest = now;
    CL_AddReliableCommand("score", qfalse);
    return true;
}

void CL_ParseScores(int gametype, int protocol)
{
    // CG_ExecuteNewServerCommands visits the entire batch twice (models first).
    if (clc.lastExecutedServerCommand <= scores.sequence) {
        return;
    }
    scores = {};
    scores.sequence = clc.lastExecutedServerCommand;

    const bool v15 = protocol >= PROTOCOL_MOHTA_MIN;
    const bool teams = gametype > GT_FFA;
    const int argc = Cmd_Argc();
    int at = 2;
    if (v15 && (gametype == GT_TOW || gametype == GT_LIBERATION)) {
        const int objectives = gametype == GT_TOW ? 10 : 2;
        for (int i = 0; i < objectives; ++i) {
            const double raw = atof(Cmd_Argv(at++));
            const int value = raw >= INT_MIN && raw <= INT_MAX ? (int)raw : 0;
            char name[32];
            if (gametype == GT_TOW) {
                scores.tow[i / 5][i % 5] = value;
                snprintf(name, sizeof(name), "tow_%s_obj%d", i < 5 ? "allied" : "axis", 1 + i % 5);
            } else {
                snprintf(name, sizeof(name), "scoreboard_toggle%d", i + 1);
            }
            Cvar_Set(name, va("%d", value));
        }
    }

    // Headers and spacers count as entries too. Do not invent a client 0 for absent arguments.
    const int count = atoi(Cmd_Argv(1));
    const int stride = teams ? 6 : 5;
    int team = TEAM_FREEFORALL;
    int order = 0;
    for (int i = 0; i < count && i < MAX_CLIENTS + 8 && at + stride <= argc; ++i, at += stride) {
        const int client = atoi(Cmd_Argv(at));
        if (!teams && client < 0) {
            team = -1 - client;
            continue;
        }
        bool dead = false;
        if (teams) {
            team = atoi(Cmd_Argv(at + 1));
            if (team == INT_MIN) {
                continue;
            }
            dead = team < 0;
            team = abs(team);
            if (client == -1 && (team == TEAM_ALLIES || team == TEAM_AXIS)) {
                if (v15) {
                    if (at + stride == argc) {
                        break;
                    }
                    ++at; // SH/BT inserts the team size before the score
                }
                // AA round modes send the streak before the wins.
                scores.teamScore[team == TEAM_AXIS] = atoi(Cmd_Argv(at + (!v15 && gametype >= GT_TEAM_ROUNDS ? 3 : 2)));
                continue;
            }
        }
        if (client < 0 || client >= MAX_CLIENTS) {
            continue;
        }
        rlScore_t& row = scores.client[client];
        const int stats = at + (teams ? 2 : 1);
        row.present = true;
        row.team    = team;
        row.dead    = dead;
        row.order   = order++;
        row.kills   = atoi(Cmd_Argv(stats));
        row.deaths  = atoi(Cmd_Argv(stats + 1));
        Q_strncpyz(row.time, Cmd_Argv(stats + 2), sizeof(row.time));
        Q_strncpyz(row.ping, Cmd_Argv(stats + 3), sizeof(row.ping));
    }

    // Preserve the HUD cvar and its modification semantics for identical replies.
    char dead[MAX_CLIENTS + 1];
    for (int i = 0; i < MAX_CLIENTS; ++i) {
        dead[i] = scores.client[i].dead ? '1' : '0';
    }
    dead[MAX_CLIENTS] = 0;
    Cvar_Set("ui_hud_sb", va("%d %d %s", scores.teamScore[0], scores.teamScore[1], dead));
}
