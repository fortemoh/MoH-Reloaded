// SPDX-License-Identifier: GPL-2.0-or-later
// Real client decoder and request clock. Only command arguments, cvars, and reliable sends are stubbed.
#include <cassert>
#include <iomanip>
#include <map>
#include <sstream>
#include <vector>
#include "../client.h"
#include "../cl_scores.h"

clientConnection_t clc;
clientStatic_t cls;
static std::vector<std::string> args;
static std::map<std::string, std::string> cvars;
static int sent, published;
static qboolean canSend = qtrue;

int Cmd_Argc() { return (int)args.size(); }
char *Cmd_Argv(int i) {
    static char empty[] = "";
    return i < Cmd_Argc() ? args[i].data() : empty;
}
void Q_strncpyz(char *out, const char *s, size_t size) { snprintf(out, size, "%s", s); }
const char *va(const char *fmt, ...) {
    static char buf[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    return buf;
}
void Cvar_Set(const char *name, const char *value) {
    if (!strcmp(name, "ui_hud_sb")) ++published;
    cvars[name] = value;
}
void CL_AddReliableCommand(const char *s, qboolean disconnect) {
    assert(!disconnect && !strcmp(s, "score"));
    ++sent;
}

qboolean CL_CanSendCommand() { return canSend; }

static void parse(int mode, int protocol, const std::string& command) {
    args.clear();
    std::istringstream in(command);
    std::string token;
    while (in >> std::quoted(token)) args.push_back(token);
    ++clc.lastExecutedServerCommand;
    CL_ParseScores(mode, protocol);
}

int main() {
    const auto& s = CL_Scores();
    // Local AA and SH replies, including the empty spacer cells and the spectator section.
    parse(GT_TEAM, 8, R"(scores 6 -1 3 0 0 "" 0 -2 "" "" "" "" "" -1 4 0 0 "" 0 -2 "" "" "" "" "" -1 1 "" "" "" "" 0 1 0 0 0:04 0)");
    assert(s.client[0].present && s.client[0].team == TEAM_SPECTATOR && s.client[0].order == 0);
    parse(GT_TEAM, 15, R"(scores 6 -1 3 0 0 0 "" 0 -2 "" "" "" "" "" -1 4 0 0 0 "" 0 -2 "" "" "" "" "" -1 1 "" "" "" "" 0 1 0 0 0:04 0)");
    assert(s.client[0].team == TEAM_SPECTATOR && !strcmp(s.client[0].time, "0:04"));
    assert(cvars["ui_hud_sb"] == "0 0 " + std::string(MAX_CLIENTS, '0'));
    for (int seq : {1, 2}) {
        clc.lastExecutedServerCommand = seq;
        CL_ParseScores(GT_TEAM, 15);
    }
    assert(published == 2);
    parse(GT_OBJECTIVE, 8, R"(scores 3 -1 4 2 9 "" 0 3 -4 12 17 1:23 bot -1 3 1 6 "" 30)");
    assert(s.teamScore[0] == 6 && s.teamScore[1] == 9 && s.client[3].dead && !s.client[0].present);
    assert(s.client[3].team == TEAM_AXIS && s.client[3].kills == 12 && s.client[3].deaths == 17);
    assert(cvars["ui_hud_sb"].substr(0, 9) == "6 9 00010");
    parse(GT_TOW, 15, R"(scores 2 1 0 0 0 1 0 1 0 1 0 -1 3 4 7 2 "" 8 1 -3 1 2 3 4)");
    assert(s.tow[0][4] && s.tow[1][1] && !s.tow[1][4] && s.teamScore[0] == 7 && s.client[1].dead);
    assert(cvars["tow_allied_obj5"] == "1" && cvars["tow_axis_obj5"] == "0");
    parse(GT_LIBERATION, 17, R"(scores 2 0 1 -1 4 2 3 4 "" 0 7 4 3 2 1 0)");
    assert(cvars["scoreboard_toggle1"] == "0" && cvars["scoreboard_toggle2"] == "1");
    assert(s.teamScore[1] == 3 && s.client[7].present);
    for (int protocol : {8, 15}) {
        parse(GT_FFA, protocol, R"(scores 4 -3 "" "" "" "" 2 7 6 0:45 41 -2 "" "" "" "" 1 1 0 0:30 23)");
        assert(s.client[2].team == TEAM_FREEFORALL && s.client[1].team == TEAM_SPECTATOR && s.client[1].order == 1);
        parse(GT_TEAM, protocol, "scores 72 66 3 11 2 1 0 5 -3 1 2 0:22 bot 0 4");
        assert(!s.client[0].present && s.client[5].dead && !strcmp(s.client[5].ping, "bot"));
    }
    std::string large = R"(scores 66 -1 3 6 0 "" 0 -1 4 7 0 "" 0)";
    for (int i = 0; i < MAX_CLIENTS; ++i) large += " " + std::to_string(i) + " -3 1 2 3 4";
    parse(GT_TEAM, 8, large);
    assert(s.client[63].order == 63 && cvars["ui_hud_sb"] == "6 7 " + std::string(MAX_CLIENTS, '1'));

    assert(!CL_RequestScores());
    clc.state = CA_ACTIVE;
    clc.demoplaying = qtrue;
    assert(!CL_RequestScores());
    clc.demoplaying = qfalse;
    for (int ms = 0; ms <= 4000; ++ms) {
        cls.realtime = ms;
        for (int source = 0; source < 3; ++source) CL_RequestScores();
    }
    assert(sent == 3); // 0, 2000, 4000, even with no reply
    CL_ClearScores();
    assert(!s.client[63].present && s.teamScore[0] == -1 && cvars["ui_hud_sb"].empty());
    clc.lastExecutedServerCommand = 0;
    parse(GT_TEAM, 8, "scores 0");
    assert(s.sequence == 1);
    clc.reliableSequence = MAX_RELIABLE_COMMANDS - 1;
    assert(!CL_RequestScores());
    clc.reliableSequence = 0;
    cls.realtime = -1000;
    assert(CL_RequestScores());
    cls.realtime = 999;
    assert(!CL_RequestScores());
    cls.realtime = 1000;
    canSend = qfalse; // flood protection: skipped without starting the 2 s again
    assert(!CL_RequestScores());
    canSend = qtrue;
    assert(CL_RequestScores());
    puts("scores: both protocols, objectives, rosters, two-pass delivery and request timing passed");
}
