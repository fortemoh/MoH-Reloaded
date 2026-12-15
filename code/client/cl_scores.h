// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "../qcommon/q_shared.h"

struct rlScore_t {
    int      team;          // TEAM_*, from the header in free-for-all
    int      kills, deaths; // in round modes, this round's kills and the total
    char     time[16], ping[16];
    qboolean dead;
    int      order;         // place in the server's list
    bool     present;
};

struct clScores_t {
    int       sequence = -1;
    rlScore_t client[MAX_CLIENTS] = {};
    int       teamScore[2] = {-1, -1};
    int       tow[2][5] = {};
};

const clScores_t& CL_Scores();
void CL_ClearScores();
void CL_ParseScores(int gametype, int protocol);
bool CL_RequestScores();
