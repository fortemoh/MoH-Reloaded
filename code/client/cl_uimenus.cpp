/*
===========================================================================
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

// cl_uimenus.cpp: the Reloaded menus (Added). The team page (the side and
// each side's model), the weapon page, the Esc menu, the
// scoreboard, the load screen (UI_Menus_Loading), the end of a mission's
// level, the main menu and the connect screen (cl_uimain.cpp), each a URC
// menu (ui/reloaded_*.urc) of a ReloadedMenu widget, which lays the screen
// out and draws it, and the stock 3D player model views it places. They are
// shown for the stock menus' names (SelectTeam, ObjSelectTeam,
// SelectFFAModel, SelectPrimaryWeapon[_<nation>], dm_main, DM_Scoreboard,
// DM_Round_Scoreboard, Obj_Scoreboard, Tow_Scoreboard, Lib_Scoreboard,
// main, connecting and its errors, StatsScreen_Success|Failed,
// mission_success|failed_N, the vote menus: UI_Menus_Alias; F3's Controls,
// F4's LoadSave and Training's briefingroom their pages: RL_Page; F2's
// mpoptions nothing), so nothing on the
// server or in the cgame changes. The cursor is RL_Cursor's.
//
// Sizes are design units: a 1080-line screen (900 below 900 lines, so small
// screens get bigger type), the width what the screen's shape gives. Type is
// Oswald baked at the pixel size drawn, outlines (moh-icons, ui/outlines/)
// filled at the size drawn.

#include "client.h"
#include "cl_ui.h"
#include "cl_uimenus.h"
#include "cl_uicomp.h"
#include "cl_uidraw.h"
#include "cl_uiwidget.h"
#include "cl_uiextras.h"
#include "../uilib/uibake.h"
#include "../qcommon/localization.h"

#include <algorithm>
#include <map>
#include <string>
#include <vector>

// a figure's head's top (a helmet's), in model units up from his feet
#define RL_FIGHEAD 98.0f
// the weapon page's figure, from the knees up (ui/reloaded_weapon.urc's label
// "figure"): its modelscale; the height in the middle of its view (48, the
// middle of the 96 units the model is fitted to, less modeloffset's height)
#define RL_FIGSCALE 0.82f
#define RL_FIGMID   63.0f
// the team page's, full length (ui/reloaded_team.urc's "allies" and "axis"): from 6.8 under his feet to 98.8 (the
// models' lowest feet are 4.6 under, their highest heads 96.7; ui/reloaded_main.urc's profile frames them alike)
#define RL_TFIGSCALE 1.1f
#define RL_TFIGMID   46.0f
// the in-game block (the weapon page's, the Esc menu's) drawn at this of the
// other menus' size (its design's units, a smaller view; the weapon page's
// figure as large as at their size); its captions never under RL_CAPTIONPX
// pixels; its header's height; its buttons' (the main menu's, 48 at its
// size)
#define RL_WSCALE      0.7f
#define RL_CAPTIONPX   11.0f
#define RL_BLOCKHEAD   104.0f
#define RL_BLOCKBUTTON (48.0f / RL_WSCALE)
// its panels' and tiles' padding: the emblem and the time in the header, a tile's label and dot
#define RL_BLOCKPAD   18.0f
// a tile's picture: its middle this far down the tile
#define RL_TILEPIC    0.47f

static cvar_t *ui_reloaded_figure;   // the weapon page's figure's model (the label's linkcvar)
static cvar_t *ui_reloaded_sides[2]; // the team page's figures' (its labels')
static cvar_t *ui_dm_primary;
static cvar_t *ui_reloaded_nation;

/*
====================================================================

DATA

What the menus show, read when drawn: the serverinfo, the player
configstrings (every connected player's name and, from OpenMoHAA's
servers, team) and the latest "scores" the server sent
(UI_Menus_ServerCommand; each player's team there too, the stock
scoreboard's own source)

====================================================================
*/

enum { NAT_US, NAT_UK, NAT_RU, NAT_DE, NAT_IT };

typedef struct {
    int      team; // TEAM_*: the row's own, or its header's (free-for-all)
    int      kills, deaths; // round modes (from round-based on): this round's kills, the match's (no deaths counted)
    char     time[16], ping[16];
    qboolean dead;
    int      order; // its place in the server's list
} rlScore_t;

// the configstrings' changes (UI_Menus_ConfigString)
static int rl_csChanges;

void UI_Menus_ConfigString(void)
{
    rl_csChanges++;
}

static struct {
    int       stamp; // a parse's number, 0 none yet
    rlScore_t client[MAX_CLIENTS];
    int       seen[MAX_CLIENTS]; // the stamp a client's row came with
    int       teamScore[2];      // the headers', -1 none
    int       tow[2][5];         // Tug of War: each side's objectives, 1 held
    int       requested;         // when a score was last asked for
} rl_sb = {0, {}, {}, {-1, -1}};

// the columns the scoreboard sorts by (DrawScoreboard): the ping, then the right columns' (rl_cols, rl_colsTotals:
// from round-based on the third is the match's kills, its Total)
enum { SBC_PING, SBC_TIME, SBC_KILLS, SBC_DEATHS, SBC_KD, SBC_NUM };
// the hits of its columns' names (+ SBC_*), FFA's "#"
enum { ID_SBSORT = 200, ID_SBRANK = ID_SBSORT + SBC_NUM };

// the column sorted by (-1: the server's order), the other way
static struct {
    int  col;
    bool flip;
} rl_sbSort = {-1, false};

typedef struct {
    int  client;
    char name[MAX_NAME_LENGTH];
} rlPlayer_t;

struct rlInfo_t {
    int                     gametype;
    int                     target;   // TG_MOH, TG_MOHTA, TG_MOHTT
    int                     dmflags, fraglimit, maxClients;
    char                    map[MAX_QPATH];
    std::vector<rlPlayer_t> allies, axis, spectators; // in client order
    // free-for-all's players whose side isn't sent (AA servers' configstrings carry the name only, as
    // stock 1.11, and FFA's "scores" rows no team), in client order
    std::vector<rlPlayer_t> freeForAll;
    int                     connected;
    int                     self;
    int                     teamScore[2]; // -1 unknown
};

static int RL_Gametype(void)
{
    return atoi(Info_ValueForKey(CL_ConfigString(CS_SERVERINFO), "g_gametype"));
}

// a map's name without the spawn point after a $ (out: MAX_QPATH)
static void RL_MapFile(char *out, const char *map)
{
    char *dollar;

    Q_strncpyz(out, map, MAX_QPATH);
    dollar = strchr(out, '$');
    if (dollar) {
        *dollar = 0;
    }
}

// a player's team: the configstring's "team" (OpenMoHAA's servers add it),
// else the latest "scores" row's (stock servers send no key)
static int RL_Team(int client, const char *cs)
{
    const char *team = Info_ValueForKey(cs, "team");

    return team[0] ? atoi(team) : UI_Menus_ScoreTeam(client);
}

// the teams' scores (Allies' first): the server's (CS_TEAMSCORES), else the scoreboard's, -1 unknown
void UI_TeamScores(int score[2])
{
    if (sscanf(CL_ConfigString(CS_TEAMSCORES), "%d %d", &score[0], &score[1]) != 2) {
        score[0] = rl_sb.teamScore[0];
        score[1] = rl_sb.teamScore[1];
    }
}

static void RL_Info(rlInfo_t *in)
{
    const char *info = CL_ConfigString(CS_SERVERINFO);

    in->gametype   = atoi(Info_ValueForKey(info, "g_gametype"));
    in->target     = com_target_game->integer;
    in->dmflags    = atoi(Info_ValueForKey(info, "dmflags"));
    in->fraglimit  = atoi(Info_ValueForKey(info, "fraglimit"));
    in->maxClients = atoi(Info_ValueForKey(info, "sv_maxclients"));
    RL_MapFile(in->map, Info_ValueForKey(info, "mapname"));
    in->connected = 0;
    in->self      = cl.snap.valid ? cl.snap.ps.clientNum : clc.clientNum;
    for (int i = 0; i < MAX_CLIENTS; i++) {
        const char *cs = CL_ConfigString(CS_PLAYERS + i);
        rlPlayer_t  p;
        int         team;

        if (!cs[0]) {
            continue;
        }
        Q_strncpyz(p.name, Info_ValueForKey(cs, "name"), sizeof(p.name));
        if (!p.name[0]) {
            continue;
        }
        p.client = i;
        team     = RL_Team(i, cs);
        in->connected++;
        if (team == TEAM_ALLIES) {
            in->allies.push_back(p);
        } else if (team == TEAM_AXIS) {
            in->axis.push_back(p);
        } else if (team == TEAM_SPECTATOR) {
            in->spectators.push_back(p);
        } else if (team == TEAM_FREEFORALL) {
            in->freeForAll.push_back(p);
        }
    }
    UI_TeamScores(in->teamScore);
}

// the scoreboard asked for now and every 2 s while a menu shows it (the
// HUD's own requests count)
static void RL_WantScores(void)
{
    // (not in a demo: nothing acknowledges the commands there, and 64 unacknowledged drop the client)
    if (clc.state == CA_ACTIVE && !clc.demoplaying
        && (!rl_sb.requested || (unsigned)(cls.realtime - rl_sb.requested) >= 2000) && CL_CanSendCommand()) {
        rl_sb.requested = cls.realtime;
        CL_AddReliableCommand("score", qfalse);
    }
}

// a player's row of "scores": the kills, deaths, time and ping from the argument at (a client out of range: none)
static void RL_ScoreRow(int client, int at, int team, qboolean dead, int& order)
{
    if (client < 0 || client >= MAX_CLIENTS) {
        return;
    }
    rlScore_t *r = &rl_sb.client[client];

    r->team   = team;
    r->kills  = atoi(Cmd_Argv(at));
    r->deaths = atoi(Cmd_Argv(at + 1));
    Q_strncpyz(r->time, Cmd_Argv(at + 2), sizeof(r->time));
    Q_strncpyz(r->ping, Cmd_Argv(at + 3), sizeof(r->ping));
    r->dead  = dead;
    r->order = order++;
    rl_sb.seen[client] = rl_sb.stamp;
}

/*
================
UI_Menus_ServerCommand

"disconnect"'s reason (the connect screen shows it), and "scores"
(fgame's DM_Manager::Score, read as the cgame's CG_ParseScores reads it):
its entries, the team games' a header per team (-1, the team, [SH/BT: the
players], the score, ...) and a row per player (client, team negative when
dead, kills, deaths, time, ping); free-for-all's rows (client, kills,
deaths, time, ping)
================
*/
void UI_Menus_ServerCommand(void)
{
    // (the server drops the player: its reason for the connect screen)
    if (!strcmp(Cmd_Argv(0), "disconnect")) {
        RL_ConnectDropped(Cmd_Argv(1));
        return;
    }
    // (its votes, in parts: the Esc menu's VOTE page's)
    if (!strncmp(Cmd_Argv(0), "vo", 2) && Cmd_Argv(0)[2] >= '0' && Cmd_Argv(0)[2] <= '2' && !Cmd_Argv(0)[3]) {
        RL_VoteRead(Cmd_Argv(0)[2] - '0', Cmd_Argv(1));
        return;
    }
    if (strcmp(Cmd_Argv(0), "scores")) {
        return;
    }
    const int  gametype = RL_Gametype();
    const bool v15      = Cvar_VariableIntegerValue("com_protocol") >= PROTOCOL_MOHTA_MIN;
    int        cur      = 2;
    // (Q_min is a macro: the count read once)
    const int  count    = atoi(Cmd_Argv(1));
    const int  n        = Q_min(count, MAX_CLIENTS + 8);
    int        order    = 0;

    rl_sb.stamp++;
    rl_sb.teamScore[0] = rl_sb.teamScore[1] = -1;
    if (gametype > GT_FFA) {
        if (gametype == GT_TOW && v15) {
            // the objectives' states: the Allies' five, the Axis' five
            for (int i = 0; i < 10; i++) {
                rl_sb.tow[i / 5][i % 5] = atoi(Cmd_Argv(cur + i));
            }
            cur += 10;
        }
        if (gametype == GT_LIBERATION && v15) {
            cur += 2;
        }
        for (int i = 0; i < n; i++) {
            const int client = atoi(Cmd_Argv(cur + 6 * i));
            int       team   = atoi(Cmd_Argv(cur + 6 * i + 1));
            const int dead   = team < 0;

            team = abs(team);
            if (client == -1) {
                if (team == TEAM_ALLIES || team == TEAM_AXIS) {
                    if (v15) {
                        cur++; // the team's players
                    }
                    // (below protocol 15 a round mode's line has the wins in a row, then the wins: fgame's BuildTeamInfo_ver6)
                    rl_sb.teamScore[team == TEAM_AXIS] = atoi(Cmd_Argv(cur + 6 * i + (!v15 && gametype >= GT_TEAM_ROUNDS ? 3 : 2)));
                }
                continue;
            }
            RL_ScoreRow(client, cur + 6 * i + 2, team, dead, order);
        }
    } else {
        // (a header's client is -1 - its team: the players', the spectators')
        int team = TEAM_FREEFORALL;

        for (int i = 0; i < n; i++) {
            const int client = atoi(Cmd_Argv(cur + 5 * i));

            if (client < 0) {
                team = -1 - client;
                continue;
            }
            RL_ScoreRow(client, cur + 5 * i + 1, team, qfalse, order);
        }
    }
}

static const rlScore_t *RL_Score(int client)
{
    return rl_sb.stamp && rl_sb.seen[client] == rl_sb.stamp ? &rl_sb.client[client] : NULL;
}

int UI_Menus_ScoreTeam(int client)
{
    const rlScore_t *r = client >= 0 && client < MAX_CLIENTS ? RL_Score(client) : NULL;

    return r ? r->team : 0;
}

// our own team. Through another player's eyes the snapshot has theirs: then it's the one the server tells everyone
//  of us (OpenMoHAA's do; on another the snapshot keeps our own)
static int RL_OwnTeam(void)
{
    if (!cl.snap.valid) {
        return TEAM_NONE;
    }

    const char *const team = Info_ValueForKey(CL_ConfigString(CS_PLAYERS + clc.clientNum), "team");

    return (cl.snap.ps.pm_flags & PMF_SPECTATING) && team[0] ? atoi(team) : cl.snap.ps.stats[STAT_TEAM];
}

// the map's display name: its loading screen's (a menu named after the
// map, its first titled label: "V2 Rocket Facility"), else the file's name
const char *RL_MapName(const char *map)
{
    static char last[MAX_QPATH], name[128];
    const char *slash;

    if (!strcmp(last, map)) {
        return name;
    }
    Q_strncpyz(last, map, sizeof(last));
    slash = strrchr(map, '/');
    Q_strncpyz(name, slash ? slash + 1 : map, sizeof(name));
    Menu *loading = menuManager.FindMenu(map);
    UIWidget *c = loading ? loading->GetContainerWidget() : NULL;

    for (UIWidget *w = c ? c->getFirstChild() : NULL; w; w = c->getNextChild(w)) {
        if (w->isSubclassOf(UILabel) && w->getTitle() && w->getTitle()[0]) {
            Q_strncpyz(name, Sys_LV_CL_ConvertString(w->getTitle()), sizeof(name));
            break;
        }
    }
    return name;
}

static const char *RL_ModeName(int gametype)
{
    static const char *const names[] = {"SINGLE PLAYER", "FREE-FOR-ALL", "TEAM DEATHMATCH", "ROUND-BASED", "OBJECTIVE", "TUG OF WAR", "LIBERATION"};

    return names[gametype >= 0 && gametype < (int)ARRAY_LEN(names) ? gametype : 0];
}

// the round's or match's time left, "" none (as the HUD's timer); its own buffer
static const char *RL_TimeLeft(int gametype)
{
    static char text[32];

    const int matchEnd = atoi(CL_ConfigString(CS_MATCHEND));
    const int left     = atoi(CL_ConfigString(CS_WARMUP)) >= 0 && matchEnd && gametype != GT_LIBERATION
                        && matchEnd > cl.serverTime
                        && !PM_MATCH_OVER(cl.snap.ps.pm_flags, CL_ConfigString(CS_MATCHOVER))
                           ? (matchEnd - cl.serverTime) / 1000
                           : -1;

    text[0] = 0;
    if (left >= 0) {
        Com_sprintf(text, sizeof(text), "%d:%02d", left / 60, left % 60);
    }
    return text;
}

/*
====================================================================

DRAWING

====================================================================
*/

rlColor_t RL_Rgb(int r, int g, int b, int a)
{
    rlColor_t c = {r / 255.0f, g / 255.0f, b / 255.0f, a / 255.0f};
    return c;
}

rlColor_t RL_Alpha(rlColor_t c, int a)
{
    c.a = a / 255.0f;
    return c;
}

// top drawn over bottom, as one color (two flat layers blended make one)
static rlColor_t RL_Over(rlColor_t top, rlColor_t bottom)
{
    rlColor_t c;

    c.a = 1.0f - (1.0f - top.a) * (1.0f - bottom.a);
    c.r = c.a > 0.0f ? (top.r * top.a + bottom.r * bottom.a * (1.0f - top.a)) / c.a : 0.0f;
    c.g = c.a > 0.0f ? (top.g * top.a + bottom.g * bottom.a * (1.0f - top.a)) / c.a : 0.0f;
    c.b = c.a > 0.0f ? (top.b * top.a + bottom.b * bottom.a * (1.0f - top.a)) / c.a : 0.0f;
    return c;
}

rlColor_t RL_T(const int *c, int a)
{
    return RL_Rgb(c[0], c[1], c[2], a);
}

rlView_t RL_View(void)
{
    rlView_t v;

    v.dh   = uid.vidHeight >= 900 ? 1080.0f : 900.0f;
    v.s    = uid.vidHeight / v.dh;
    v.dw   = uid.vidWidth / v.s;
    v.hud  = false;
    v.font = NULL;
    return v;
}

// the view at k of its size: as many more units across and down
static rlView_t RL_Scaled(const rlView_t& v, float k)
{
    rlView_t o = v;

    o.s  = v.s * k;
    o.dw = v.dw / k;
    o.dh = v.dh / k;
    return o;
}

// laid out to bake what it draws ahead (UI_Menus_PreBake): nothing drawn
bool rl_bakeOnly;

int RL_P(const rlView_t& v, float d)
{
    return (int)floorf(d * v.s + 0.5f);
}

void RL_SetColor(rlColor_t c)
{
    const vec4_t col = {c.r, c.g, c.b, c.a};

    uii.Rend_SetColor(col);
}

void RL_Box(const rlView_t& v, float x, float y, float w, float h, rlColor_t c)
{
    RL_BoxPx(RL_P(v, x), RL_P(v, y), RL_P(v, x + w), RL_P(v, y + h), c);
}

// a box in pixels (x1, y1 past its edge)
void RL_BoxPx(int x0, int y0, int x1, int y1, rlColor_t c)
{
    if (x1 <= x0 || y1 <= y0 || c.a <= 0.0f || rl_bakeOnly) {
        return;
    }
    RL_SetColor(c);
    uii.Rend_DrawBox(x0, y0, x1 - x0, y1 - y0);
}

// a baked shape (white, tinted) over pixels
void RL_Shape(int x, int y, int w, int h, const char *text, rlColor_t c, float s)
{
    // (copied: the strings va gives are reused while it bakes, a font page's name)
    const std::string layer(text);
    const char       *layers[1] = {layer.c_str()};
    qhandle_t         shader;

    if (w <= 0 || h <= 0 || c.a <= 0.0f) {
        return;
    }
    shader = UI_BakeShape("rlmenu", layers, 1, w, h, s);
    if (!shader || rl_bakeOnly) {
        return;
    }
    RL_SetColor(c);
    uii.Rend_DrawPicStretched(x, y, w, h, 0, 0, 1, 1, shader);
}

// over the pixels from x0 y0 to x1 y1, a picture of a box as small as its corners (that many pixels each, and two
// between them, baked at the size it is drawn): the corners as they are, the middle stretched, none in an edge
void UI_DrawNineParts(qhandle_t shader, int corner, float x0, float y0, float x1, float y1, bool edge)
{
    const float c = corner, n = 2 * corner + 2;
    const float px[4] = {x0, x0 + c, x1 - c, x1};
    const float py[4] = {y0, y0 + c, y1 - c, y1};
    // the texture's parts: a corner, the middle texel (its centre: no neighbour bleeds in), the other corner
    const float t[3][2] = {{0.0f, c / n}, {(c + 0.5f) / n, (c + 1.5f) / n}, {(c + 2.0f) / n, 1.0f}};

    for (int row = 0; row < 3; row++) {
        for (int col = 0; col < 3; col++) {
            if (edge && row == 1 && col == 1) {
                continue;
            }
            if (px[col + 1] > px[col] && py[row + 1] > py[row]) {
                uii.Rend_DrawPicStretched(px[col], py[row], px[col + 1] - px[col], py[row + 1] - py[row], t[col][0], t[row][0], t[col][1], t[row][1], shader);
            }
        }
    }
}

// pixels from which a box with round corners has no picture of its own (RL_Round): baking a large one takes milliseconds
#define RL_ROUND_LARGE 65536

void RL_Round(const rlView_t& v, float x, float y, float w, float h, float r, rlColor_t c)
{
    const int x0 = RL_P(v, x), y0 = RL_P(v, y), x1 = RL_P(v, x + w), y1 = RL_P(v, y + h);

    if (r * v.s < 1.0f) {
        RL_Box(v, x, y, w, h, c);
        return;
    }
    const int corner = (int)ceilf(r * v.s), size = 2 * corner + 2;

    if ((x1 - x0) * (y1 - y0) >= RL_ROUND_LARGE && x1 - x0 >= 2 * corner && y1 - y0 >= 2 * corner) {
        // as a picture of its own each size was baked as it was first drawn: the scoreboard, as high as its players
        // are many, held a frame up for 9 to 14 ms when it opened after a player came or went
        const std::string layer(va("roundbox %g 1 1 1 1", r));
        const char       *layers[1] = {layer.c_str()};
        const qhandle_t   shader    = c.a > 0.0f ? UI_BakeShape("rlmenu", layers, 1, size, size, v.s) : 0;

        if (shader && !rl_bakeOnly) {
            RL_SetColor(c);
            UI_DrawNineParts(shader, corner, x0, y0, x1, y1, false);
        }
        return;
    }
    RL_Shape(x0, y0, x1 - x0, y1 - y0, va("roundbox %g 1 1 1 1", r), c, v.s);
}

// a disc d across about cx cy (its edge as smooth as the baker's circles, not a box rounded)
static void RL_Disc(const rlView_t& v, float cx, float cy, float d, rlColor_t c)
{
    const int x0 = RL_P(v, cx - d / 2), y0 = RL_P(v, cy - d / 2), x1 = RL_P(v, cx + d / 2);

    RL_Shape(x0, y0, x1 - x0, x1 - x0, "circle 1 1 1 1", c, v.s);
}

void RL_Arrow(const rlView_t& v, float x, float y, float w, float h, bool up, rlColor_t c)
{
    const int x0 = RL_P(v, x), y0 = RL_P(v, y);

    RL_Shape(x0, y0, RL_P(v, x + w) - x0, RL_P(v, y + h) - y0, up ? "poly 1 1 1 1 0.5 0 1 1 0 1" : "poly 1 1 1 1 0 0 1 0 0.5 1", c, v.s);
}

void RL_RoundFrame(const rlView_t& v, float x, float y, float w, float h, float r, float width, rlColor_t c)
{
    const int x0 = RL_P(v, x), y0 = RL_P(v, y), x1 = RL_P(v, x + w), y1 = RL_P(v, y + h);

    RL_Shape(x0, y0, x1 - x0, y1 - y0, va("roundframe %g %g 1 1 1 1", r, width), c, v.s);
}

// a horizontal gradient as strips (a and b at the left and right edges)
void RL_HGradient(const rlView_t& v, float x, float y, float w, float h, rlColor_t a, rlColor_t b)
{
    const int x0 = RL_P(v, x), x1 = RL_P(v, x + w), y0 = RL_P(v, y), y1 = RL_P(v, y + h);
    const int n  = Q_max(1, Q_min(64, (x1 - x0) / 8));

    for (int i = 0; i < n; i++) {
        const int   sx = x0 + (x1 - x0) * i / n, ex = x0 + (x1 - x0) * (i + 1) / n;
        const float f  = (i + 0.5f) / n;
        rlColor_t   c;

        // (between premultiplied colors)
        c.a = a.a + (b.a - a.a) * f;
        c.r = c.a > 0 ? (a.r * a.a + (b.r * b.a - a.r * a.a) * f) / c.a : 0;
        c.g = c.a > 0 ? (a.g * a.a + (b.g * b.a - a.g * a.a) * f) / c.a : 0;
        c.b = c.a > 0 ? (a.b * a.a + (b.b * b.a - a.b * a.a) * f) / c.a : 0;
        if (c.a <= 0.002f || rl_bakeOnly) {
            continue;
        }
        RL_SetColor(c);
        uii.Rend_DrawBox(sx, y0, ex - sx, y1 - y0);
    }
}

// an outline fitted in a box (its middle at cx cy), tinted; false: no such file
bool RL_Outline(const rlView_t& v, const char *name, float cx, float cy, float bw, float bh, rlColor_t c, bool mirror)
{
    const std::string file(name);
    float             sw, sh, k;
    int               pw, ph;

    if (!UI_OutlineSize(file.c_str(), &sw, &sh)) {
        return false;
    }
    k  = Q_min(bw / sw, bh / sh);
    pw = Q_max(1, (int)floorf(sw * k * v.s + 0.5f));
    ph = Q_max(1, (int)floorf(sh * k * v.s + 0.5f));
    RL_Shape((int)floorf(cx * v.s - pw * 0.5f + 0.5f), (int)floorf(cy * v.s - ph * 0.5f + 0.5f), pw, ph,
             va("svg 1 1 1 1 %s center%s", file.c_str(), mirror ? " mirror" : ""), c, v.s);
    return true;
}

void RL_TeamIcon(const rlView_t& v, int t, float cx, float cy, float d)
{
    RL_Outline(v, rl_teams[t].icon, cx, cy, d, d, {1, 1, 1, 1});
}

/*
----------------
Text: Oswald Medium (m) and SemiBold (b), baked at the pixel size drawn
("oswald-medium-<px>p"); a size is design pixels (Oswald's em), 9 pixels at
least on the screen. The HUD's small text in the HUD's font (cg_hud_font),
another font's capitals as tall as Oswald's (uibake.cpp)
----------------
*/

// the HUD's fonts: Oswald, then those of the Competitive HUD's font choice
// (all SIL Open Font Licence, fonts/OFL-<name>.txt), each its Medium and
// SemiBold (Rajdhani and Titillium Web a step heavier, SemiBold and Bold:
// both run light, and Titillium has no Medium)
const rlFont_t rl_fonts[] = {
    {"oswald",    "Oswald",    "oswald-medium",               "oswald-semibold"              },
    {"plex",      "Plex",      "ibmplexsanscondensed-medium", "ibmplexsanscondensed-semibold"},
    {"barlow",    "Barlow",    "barlowsemicondensed-medium",  "barlowsemicondensed-semibold" },
    {"rajdhani",  "Rajdhani",  "rajdhani-semibold",           "rajdhani-bold"                },
    {"saira",     "Saira",     "sairasemicondensed-medium",   "sairasemicondensed-semibold"  },
    {"teko",      "Teko",      "teko-medium",                 "teko-semibold"                },
    {"titillium", "Titillium", "titilliumweb-semibold",       "titilliumweb-bold"            },
    {"exo",       "Exo",       "exo2-medium",                 "exo2-semibold"                },
    {"oxanium",   "Oxanium",   "oxanium-medium",              "oxanium-semibold"             },
    {"roboto",    "Roboto",    "robotocondensed-medium",      "robotocondensed-semibold"     },
};
const int rl_numFonts = (int)ARRAY_LEN(rl_fonts);

const rlFont_t *RL_FindFont(const char *value)
{
    for (const rlFont_t& f : rl_fonts) {
        if (!Q_stricmp(f.value, value)) {
            return &f;
        }
    }
    return &rl_fonts[0];
}

// the type scale (design pixels): three header sizes, two for what's under them
#define RL_H1 60.0f // the scores
#define RL_H2 36.0f // a screen's title
#define RL_H3 28.0f // the map's name, the time left
#define RL_S1 20.0f // an item's name: weapons, tiles, buttons, teams in the lists, players
#define RL_S2 14.0f // captions: modes, counts, classes, columns

rlFace_t RL_Face(const rlView_t& v, float size, bool bold, bool shadow)
{
    rlFace_t face;

    char name[64];

    face.px = Q_max(9, (int)floorf(size * v.s + 0.5f));
    // (h: the HUD's small text, in the HUD's font: uibake.cpp)
    Com_sprintf(name, sizeof(name), "%s-%dp%s%s", v.font ? (bold ? v.font->semibold : v.font->medium) : bold ? "oswald-semibold" : "oswald-medium",
                face.px, shadow ? "s" : "", !v.font && v.hud && size <= UI_HUD_SMALL ? "h" : "");
    face.f    = UI_BakeFont(name);
    face.page = face.f ? UI_BakedFontScale(face.f) : 0.0f;
    return face;
}

float RL_Advance(const rlFace_t& face, unsigned char ch)
{
    const fontheader_sgl_t *g = face.f->sgl[0];
    int                     i = g->indirection[ch];

    if (i < 0) {
        i = g->indirection['?'];
    }
    return i < 0 ? 0.0f : g->locations[i].size[0] * 256.0f * face.page;
}

// pixels across
float RL_WidthPx(const rlFace_t& face, const char *text, float trackPx)
{
    float w = 0.0f;
    int   n = 0;

    if (!face.f || face.page <= 0.0f) {
        return 0.0f;
    }
    for (const unsigned char *p = (const unsigned char *)text; *p; p++, n++) {
        w += RL_Advance(face, *p);
    }
    return w + (n > 1 ? trackPx * (n - 1) : 0.0f);
}

float RL_TextW(const rlView_t& v, const char *str, float size, bool bold, float track)
{
    const std::string text(str); // (a string from va: kept while faces are baked)

    return RL_WidthPx(RL_Face(v, size, bold), text.c_str(), track * v.s) / v.s;
}

// the text drawn; its width in units. maxw: drawn smaller to fit
float RL_Text(
    const rlView_t& v,
    float           x,
    float           y,
    const char     *str,
    float           size,
    rlColor_t       c,
    bool            bold,
    int             anchor,
    float           track,
    int             valign,
    float           maxw,
    bool            shadow
)
{
    const std::string copy(str); // (a string from va: kept while faces are baked)
    const char       *text = copy.c_str();
    rlFace_t          face = RL_Face(v, size, bold, shadow);
    float             w, lineH, capH, base, px, py;

    if (!face.f || face.page <= 0.0f) {
        return 0.0f;
    }
    while (maxw > 0.0f && size > 8.0f && RL_WidthPx(face, text, track * v.s) > maxw * v.s) {
        size -= 1.0f;
        face = RL_Face(v, size, bold, shadow);
        if (face.px <= 9) {
            break;
        }
    }
    w     = RL_WidthPx(face, text, track * v.s);
    lineH = face.f->sgl[0]->height * face.page;
    capH  = face.px * 0.81f; // Oswald's capitals
    base  = floorf(lineH * 0.5f + capH * 0.5f + 0.5f);
    px    = x * v.s - (anchor == RL_CENTER ? w * 0.5f : anchor == RL_RIGHT ? w : 0.0f);
    py    = y * v.s - (valign == RL_TOP ? base - capH : valign == RL_MID ? base - capH * 0.5f : base);
    px    = floorf(px + 0.5f);
    py    = floorf(py + 0.5f);

    if (!rl_bakeOnly) {
        const float vs[2] = {face.page, face.page};

        RL_SetColor(c);
        if (track <= 0.0f) {
            uii.Rend_DrawString(face.f, text, px / face.page, py / face.page, -1, vs);
        } else {
            char one[2] = {0, 0};

            for (const unsigned char *p = (const unsigned char *)text; *p; p++) {
                one[0] = *p;
                uii.Rend_DrawString(face.f, one, floorf(px + 0.5f) / face.page, py / face.page, -1, vs);
                px += RL_Advance(face, *p) + track * v.s;
            }
        }
    }
    return w / v.s;
}

// a name cut with "…" to fit
std::string RL_Ellipsize(const rlView_t& v, const char *text, float size, bool bold, float maxw)
{
    std::string s(text);

    if (RL_TextW(v, text, size, bold) <= maxw) {
        return s;
    }
    while (!s.empty() && RL_TextW(v, (s + "\x85").c_str(), size, bold) > maxw) {
        s.erase(s.size() - 1);
    }
    return s + "\x85";
}

std::string RL_Upper(const char *s)
{
    std::string u(s);

    for (char& c : u) {
        c = toupper((unsigned char)c);
    }
    return u;
}

/*
====================================================================

WEAPONS

The classes primarydmweapon takes, and what each nation gets for them
(fgame's Player::EquipWeapons)

====================================================================
*/

enum { WC_RIFLE, WC_SNIPER, WC_SMG, WC_MG, WC_HEAVY, WC_SHOTGUN, WC_LANDMINE, WC_NUM };

static const char *const rl_classCmd[WC_NUM]  = {"rifle", "sniper", "smg", "mg", "heavy", "shotgun", "landmine"};
static const char *const rl_classCvar[WC_NUM] = {"cg_weapon_rifle",  "cg_weapon_sniper",  "cg_weapon_smg",     "cg_weapon_mg",
                                                 "cg_weapon_rocket", "cg_weapon_shotgun", "cg_weapon_landmine"};

typedef struct {
    const char *cls, *name, *svg;
} rlWeapon_t;

// what a nation gets for a class; axisModel: the Axis model it is for (the German sniper's)
static rlWeapon_t RL_WeaponFor(int nation, int wc, int target, int dmflags, const char *axisModel)
{
    const bool bt = target >= TG_MOHTT, aa = target < TG_MOHTA;

    switch (wc) {
    case WC_RIFLE:
        switch (nation) {
        case NAT_UK:
            return {"RIFLE", "LEE-ENFIELD", "enfield"};
        case NAT_RU:
            return {"RIFLE", "MOSIN-NAGANT", "mosin_nagant_rifle"};
        case NAT_DE:
            return {"RIFLE", "KAR98K", "kar98"};
        case NAT_IT:
            return {"RIFLE", "CARCANO", "it_w_carcano"};
        default:
            return {"RIFLE", "M1 GARAND", "m1_garand"};
        }
    case WC_SNIPER:
        if (nation == NAT_UK && bt) {
            return {"SNIPER", "L42A1", "uk_w_l42a1"};
        }
        if (nation == NAT_RU && !(dmflags & DF_OLD_SNIPER)) {
            return {"SNIPER", "SVT-40", "svt_rifle"};
        }
        if (nation == NAT_DE) {
            if (aa || (dmflags & DF_OLD_SNIPER) || !Q_stricmpn(axisModel, "german_panzer", 13)) {
                return {"SNIPER", "KAR98K SNIPER", "kar98sniper"};
            }
            return {"SNIPER", "GEWEHR 43", "g43"};
        }
        if (nation == NAT_IT) {
            return {"SNIPER", "KAR98K SNIPER", "kar98sniper"};
        }
        return {"SNIPER", "SPRINGFIELD '03", "springfield"};
    case WC_SMG:
        switch (nation) {
        case NAT_UK:
            return {"SUBMACHINE GUN", "STEN MK II", "sten"};
        case NAT_RU:
            return {"SUBMACHINE GUN", "PPSH-41", "ppsh_smg"};
        case NAT_DE:
            return {"SUBMACHINE GUN", "MP40", "mp40"};
        case NAT_IT:
            return {"SUBMACHINE GUN", "MOSCHETTO", "it_w_moschetto"};
        default:
            return {"SUBMACHINE GUN", "THOMPSON", "thompsonsmg"};
        }
    case WC_MG:
        if (nation == NAT_UK && bt) {
            return {"MACHINE GUN", "VICKERS-BERTHIER", "uk_w_vickers"};
        }
        if (nation == NAT_DE) {
            return {"MACHINE GUN", "STG 44", "mp44"};
        }
        if (nation == NAT_IT) {
            return {"MACHINE GUN", "BREDA", "it_w_breda"};
        }
        return {"MACHINE GUN", "BAR", "bar"};
    case WC_HEAVY:
        if (nation == NAT_UK && bt) {
            return {"ANTI-TANK", "PIAT", "uk_w_piat"};
        }
        if (nation == NAT_DE || nation == NAT_IT) {
            return {"ANTI-TANK", "PANZERSCHRECK", "panzerschreck"};
        }
        return {"ANTI-TANK", "BAZOOKA", "bazooka"};
    case WC_SHOTGUN:
        if (nation == NAT_UK && bt) {
            return {"SILENCED CARBINE", "DE LISLE", "delisle"};
        }
        if (nation == NAT_DE && !aa && !(dmflags & DF_DISALLOW_KAR98_MORTAR)) {
            return {"RIFLE GRENADE", "GEWEHRGRANATE", "kar98_mortar"};
        }
        return {"SHOTGUN", "TRENCH GUN", "shotgun"};
    default:
        if (nation == NAT_DE || nation == NAT_IT) {
            return {"MINE SWEEPER", "MINENSUCHGER\xc4T", "gr_w_minedetector"};
        }
        return {"MINE SWEEPER", "MINE DETECTOR", "us_w_minedetector"};
    }
}

// the nations as the weapon menus' names have them (SelectPrimaryWeapon_<nation>), as the weapon page shows them
static const char *const rl_nationNames[] = {"american", "british", "russian", "german", "italian"};
static const char *const rl_nationShown[] = {"UNITED STATES", "BRITAIN", "SOVIET UNION", "GERMANY", "ITALY"};

// the nation the weapon page was opened for (ui_reloaded_nation)
static int RL_Nation(void)
{
    for (int i = 0; i < (int)ARRAY_LEN(rl_nationNames); i++) {
        if (!Q_stricmp(ui_reloaded_nation->string, rl_nationNames[i])) {
            return i;
        }
    }
    return NAT_US;
}

static int RL_NationTeam(int nation)
{
    return nation == NAT_DE || nation == NAT_IT;
}

/*
====================================================================

PLAYER MODELS

The team page's model cyclers, the weapon page's figure, the main menu's
profile. Each side's models are models/player's .tik but the view models
and hidden ones (the Axis' german*, axis*, it*, sc*), in the order of their
names ("US - Soldier": PM_FilenameToDisplayname), listed when a page
showing them opens. What the pages preview (each side's model, the weapon
page's side) is kept here for both layers (the back one places the live
models) and set again each time a page opens; nothing is sent until a side
is picked (UIReloadedMenu::Choose)

====================================================================
*/

std::vector<rlModel_t> rl_models[2];

static struct {
    int own[2];  // the player's (dm_playermodel, dm_playergermanmodel), -1 not listed
    int pick[2]; // the one previewed
    int tab;     // the weapon page's side
    int serial;  // the lists' (the draw cache's key)
} rl_wp = {{-1, -1}, {-1, -1}, 0, 0};

// the models' names (the stock model picker's), "US - Soldier"
static const struct {
    const char *fileName;
    const char *displayName;
} pickerModels[] = {
    // 2.0 skins
    {"allied_101st_captain",                    "US - 101st Airborne Captain"    },
    {"allied_101st_infantry",                   "US - 101st Airborne Private 1"  },
    {"allied_101st_scout",                      "US - 101st Airborne Private 2"  },
    {"allied_501st_pir_scout",                  "US - 501st Paratrooper 1"       },
    {"allied_501st_pir_soldier",                "US - 501st Paratrooper 2"       },
    // 1.0 skins
    {"allied_airborne",                         "US - 501st Paratrooper 3"       },
    // Readded in OPM (was removed in 2.0)
    {"allied_manon",                            "US - Manon"                     },
    // 2.0 skins
    {"allied_british_6th_airborne_captain",     "UK - 6th Airborne Captain"      },
    {"allied_british_6th_airborne_paratrooper", "UK - 6th Airborne Paratrooper"  },
    // 1.0 skins
    {"allied_pilot",                            "US - Army Pilot"                },
    // 2.0 skins
    {"allied_russian_corporal",                 "RA - Corporal"                  },
    {"allied_russian_crazy_boris",              "RA - Crazy Boris"               },
    {"allied_russian_recon_scout",              "RA - Junior Lieutenant"         },
    {"allied_russian_recon_soldier",            "RA - Black Sea Petty Officer"   },
    // 1.0 skins
    {"allied_sas",                              "UK - SAS Officer"               },
    {"american_army",                           "US - Soldier"                   },
    {"american_ranger",                         "US - Ranger"                    },
    // 1.0 skins
    {"german_afrika_officer",                   "DE - Afrika Officer"            },
    {"german_afrika_private",                   "DE - Afrika Private"            },
    // 2.0 skins
    {"german_ardennes_artillery_commander",     "DE - Artillery Commander"       },
    {"german_dday_colonel",                     "DE - Normandy Colonel"          },
    // 1.0 skins
    {"german_elite_officer",                    "DE - Elite Officer"             },
    {"german_elite_sentry",                     "DE - Elite Sentry"              },
    {"german_kradshutzen",                      "DE - Kradshutzen"               },
    {"german_panzer_grenadier",                 "DE - Panzer Grenadier"          },
    {"german_panzer_obershutze",                "DE - Panzer Obershutze"         },
    {"german_panzer_shutze",                    "DE - Panzer Shutze"             },
    {"german_panzer_tankcommander",             "DE - Panzer Tank Commander"     },
    {"german_scientist",                        "DE - German Scientist"          },
    // 1.0 skins
    {"german_waffenss_officer",                 "DE - Waffen Officer"            },
    {"german_waffenss_shutze",                  "DE - Waffen Shutze"             },
    {"german_wehrmacht_officer",                "DE - Wehrmacht Officer"         },
    {"german_wehrmacht_soldier",                "DE - Wehrmacht Soldier"         },
    {"german_winter_1",                         "DE - Winter Infantry 1"         },
    {"german_winter_2",                         "DE - Winter Infantry 2"         },
    {"german_worker",                           "DE - German Mechanic"           },
    // 2.11 skins
    {"allied_british_tank_corporal",            "UK - 6th Royal Tank Regiment"   },
    {"allied_russian_seaman",                   "RA - Red Navy Seaman"           },
    {"german_Panzer_Corporal",                  "DE - 1st Panzer Regiment"       },
    {"allied_technician",                       "US - Air Force Technician"      },
    {"german_stukageschwader",                  "DE - Stukageschwader"           },
    // 2.30 skins
    {"It_AX_Ital_Vol",                          "IT - 10th Army XXI Corps"       },
    {"SC_AX_Ital_Inf",                          "IT - 6th Army 202nd Coastal Div"},
    {"SC_AX_Ital_Inf2",                         "IT - 114th Inf Regiment"        },
    {"SC_AX_ITAL_PARA",                         "IT - Paracadutista Militare"    },
    // 2.40 skins
    {"allied_Wheathers",                        "US - General Wheathers"         },
    {"allied_US_Tank",                          "US - II Corps Tank Commander"   },
    {"allied_US_Mask",                          "US - II Corps Infantry"         },
    {"allied_british_Cmd",                      "UK - 10th Corps"                },
    {"allied_british_Tank",                     "UK - 8th Army"                  },
    {NULL,                                      NULL                             }
};

// Allied Assault never named its models: its paratrooper is "Airborne" there,
// not Spearhead's "501st Paratrooper 3" (the third beside its own 1 and 2)
static const char pmAirborneAA[] = "US - Airborne";

const char *PM_FilenameToDisplayname(const char *fileName)
{
    int i;

    if (com_target_game->integer == target_game_e::TG_MOH && !Q_stricmp(fileName, "allied_airborne")) {
        return pmAirborneAA;
    }

    for (i = 0; pickerModels[i].fileName; i++) {
        if (!Q_stricmp(pickerModels[i].fileName, fileName)) {
            return pickerModels[i].displayName;
        }
    }

    return fileName;
}

// the name without its nation ("DE - Wehrmacht Soldier": "Wehrmacht
// Soldier"), else the file's
std::string RL_ModelName(const char *file)
{
    const char *shown = PM_FilenameToDisplayname(file);
    std::string s;

    if (shown == file) {
        s = file;
        std::replace(s.begin(), s.end(), '_', ' ');
    } else if (strlen(shown) > 5 && shown[2] == ' ' && shown[3] == '-' && shown[4] == ' ') {
        s = shown + 5;
    } else {
        s = shown;
    }
    return s;
}

// the nation a side's model gives (fgame's GetPlayerAlliedTeamType and GetPlayerAxisTeamType)
static int RL_ModelNation(int side, const char *file, int target)
{
    if (target < TG_MOHTA) {
        return side ? NAT_DE : NAT_US;
    }
    if (side) {
        if (target >= TG_MOHTT && (!Q_stricmpn(file, "it", 2) || !Q_stricmpn(file, "sc", 2))) {
            return NAT_IT;
        }
        return NAT_DE;
    }
    if (!Q_stricmpn(file, "allied_russian", 14)) {
        return NAT_RU;
    }
    if (!Q_stricmpn(file, "allied_british", 14) || (target >= TG_MOHTT && !Q_stricmpn(file, "allied_sas", 10))) {
        return NAT_UK;
    }
    return NAT_US;
}

// a side's own model (dm_playermodel, dm_playergermanmodel): its file (the old
// Waffen-SS names the files' german_waffenss_, as UI_GetPlayerModel_f shows them)
std::string RL_OwnModel(int side)
{
    const char *own = Cvar_VariableString(side ? "dm_playergermanmodel" : "dm_playermodel");

    if (side && !Q_stricmpn(own, "german_waffen_", 14)) {
        return std::string("german_waffenss_") + (own + 14);
    }
    return own;
}

// the model a side previews: its file (no extension)
static std::string RL_PreviewModel(int side)
{
    const int pick = rl_wp.pick[side];

    if (pick >= 0 && pick < (int)rl_models[side].size()) {
        return rl_models[side][pick].file;
    }
    return RL_OwnModel(side);
}

/*
The team and weapon pages' figures stand in the game's own unarmed idle
(models/human/animation/idle/generic_idle_B.skc, a loop), which the player
models don't have. So each is a copy of the player model previewed made
here, ui/figures/<model>.tik, read as a file compiled in: the model's TIKI
and that idle. The models the game shows in play aren't touched
*/
// (a name ending in digits would be one of a set played at random)
#define RL_FIGANIM "reloadedidle"

static const char rl_figAnims[] = "\n"
                                  "animations\n"
                                  "{\n"
                                  "\t$path models/human/animation\n"
                                  "\t" RL_FIGANIM "\tidle/generic_idle_B.skc\n"
                                  "}\n";

typedef struct {
    std::string name; // ui/figures/<model>.tik
    std::string text;
} rlFigure_t;

static std::map<std::string, rlFigure_t> rl_figures; // by the model's file, lower case

// the figure of a model's file (no extension): its TIKI's name; the model's own
// when it can't be made
std::string RL_Figure(const std::string& file)
{
    const std::string own = "models/player/" + file + ".tik";
    std::string       key = file;

    std::transform(key.begin(), key.end(), key.begin(), [](unsigned char c) { return (char)tolower(c); });
    auto it = rl_figures.find(key);
    if (it == rl_figures.end()) {
        rlFigure_t fig;
        void      *buf;
        const long len = FS_ReadFile(own.c_str(), &buf);

        if (len <= 0 || !buf) {
            return own;
        }
        fig.name = "ui/figures/" + key + ".tik";
        fig.text.assign((const char *)buf, len);
        fig.text += rl_figAnims;
        FS_FreeFile(buf);
        it = rl_figures.emplace(key, fig).first;
        if (!UI_CompHud_AddFile(it->second.name.c_str(), it->second.text.data(), (int)it->second.text.size())) {
            rl_figures.erase(it);
            return own;
        }
    }
    return it->second.name;
}

// the nation previewed: the server's (the menu's name) for the side and model it
// was opened for, else what the model gives
static int RL_PreviewNation(int target)
{
    const int t = rl_wp.tab;

    if (RL_NationTeam(RL_Nation()) == t && rl_wp.pick[t] == rl_wp.own[t]) {
        return RL_Nation();
    }
    return RL_ModelNation(t, RL_PreviewModel(t).c_str(), target);
}

void RL_ListModels(void)
{
    char **files;
    int    count;

    rl_models[0].clear();
    rl_models[1].clear();
    files = FS_ListFiles("models/player", ".tik", qfalse, &count);
    for (int i = 0; i < count; i++) {
        char      work[128];
        rlModel_t m;
        size_t    len;

        Q_strncpyz(work, files[i], sizeof(work));
        len = strlen(work);
        // (not the view models, not the hidden ones)
        if (len <= 4 || strstr(work, "_fps") || work[0] == '_') {
            continue;
        }
        work[len - 4] = 0;
        m.file  = work;
        m.order = PM_FilenameToDisplayname(work);
        m.name  = RL_ModelName(work);
        rl_models[!Q_stricmpn(work, "german", 6) || !Q_stricmpn(work, "axis", 4) || !Q_stricmpn(work, "it", 2)
                  || !Q_stricmpn(work, "sc", 2)]
            .push_back(m);
    }
    FS_FreeFileList(files);
    for (std::vector<rlModel_t>& list : rl_models) {
        std::sort(list.begin(), list.end(), [](const rlModel_t& a, const rlModel_t& b) {
            return Q_stricmp(a.order.c_str(), b.order.c_str()) < 0;
        });
    }
}

int RL_OwnIndex(int side)
{
    const std::string own = RL_OwnModel(side);

    for (int i = 0; i < (int)rl_models[side].size(); i++) {
        if (!Q_stricmp(rl_models[side][i].file.c_str(), own.c_str())) {
            return i;
        }
    }
    return -1;
}

// a page opened: the models listed, the player's own previewed; the weapon page's side the player's (FFA's too), a
// spectator's the menu's nation's
static void RL_PreviewReset(void)
{
    const int team = RL_OwnTeam();

    RL_ListModels();
    for (int t = 0; t < 2; t++) {
        rl_wp.own[t] = rl_wp.pick[t] = RL_OwnIndex(t);
    }
    rl_wp.tab = team == TEAM_ALLIES ? 0 : team == TEAM_AXIS ? 1 : RL_NationTeam(RL_Nation());
    rl_wp.serial++;
}

/*
====================================================================

ALIASES

====================================================================
*/

static const struct {
    const char *stock, *ours;
} rl_aliases[] = {
    // (free-for-all's too: a side there is the uniform, and the weapons' nation)
    {"SelectTeam",                  "reloaded_team"      },
    {"ObjSelectTeam",               "reloaded_team"      },
    {"SelectFFAModel",              "reloaded_team"      },
    {"SelectPrimaryWeapon",         "reloaded_weapon"    },
    {"SelectPrimaryWeapon_british", "reloaded_weapon"    },
    {"SelectPrimaryWeapon_russian", "reloaded_weapon"    },
    {"SelectPrimaryWeapon_german",  "reloaded_weapon"    },
    {"SelectPrimaryWeapon_italian", "reloaded_weapon"    },
    {"dm_main",                     "reloaded_esc"       },
    {"DM_Scoreboard",               "reloaded_scoreboard"},
    {"DM_Round_Scoreboard",         "reloaded_scoreboard"},
    {"Obj_Scoreboard",              "reloaded_scoreboard"},
    {"Tow_Scoreboard",              "reloaded_scoreboard"},
    {"Lib_Scoreboard",              "reloaded_scoreboard"},
    {"main",                        "reloaded_main"      },
    // a connect and how it ends: the connect screen (cl_uimain.cpp)
    {"connecting",                  "reloaded_connect"   },
    {"errormessage",                "reloaded_connect"   },
    {"servertimeout",               "reloaded_connect"   },
    {"serverdisconnected",          "reloaded_connect"   },
    {"disconnected",                "reloaded_connect"   },
    {"badserveraddy",               "reloaded_connect"   },
    {"wrongversion",                "reloaded_connect"   },
    // the end of a mission's level (Spearhead's and Breakthrough's a menu a mission)
    {"StatsScreen_Success",         "reloaded_end"       },
    {"StatsScreen_Failed",          "reloaded_end"       },
    {"mission_success_1",           "reloaded_end"       },
    {"mission_success_2",           "reloaded_end"       },
    {"mission_success_3",           "reloaded_end"       },
    {"mission_failed_1",            "reloaded_end"       },
    {"mission_failed_2",            "reloaded_end"       },
    {"mission_failed_3",            "reloaded_end"       },
};

// Spearhead's and Breakthrough's vote menus (the cgame's: votemain, votecast, votesub*): the Esc menu's VOTE page
// (the page over it), shown in their place (UI_Menus_Pushing)
#define RL_VOTEMENUS "reloaded_options"

// the menu shown for a stock menu's name, NULL: none (the menu of that name)
static const char *RL_Alias(const char *name)
{
    if (!name) {
        return NULL;
    }
    // (every menu lookup asks, the HUD's 13 each frame: the stock names start with s, o, d, t, l, m, c, e, b, w or v)
    switch (name[0]) {
    case 'V':
    case 'v':
        return Q_stricmpn(name, "vote", 4) ? NULL : RL_VOTEMENUS;
    case 'S':
    case 's':
    case 'O':
    case 'o':
    case 'D':
    case 'd':
    case 'T':
    case 't':
    case 'L':
    case 'l':
    case 'M':
    case 'm':
    case 'C':
    case 'c':
    case 'E':
    case 'e':
    case 'B':
    case 'b':
    case 'W':
    case 'w':
        break;
    default:
        return NULL;
    }
    for (size_t i = 0; i < ARRAY_LEN(rl_aliases); i++) {
        if (!Q_stricmp(name, rl_aliases[i].stock)) {
            return rl_aliases[i].ours;
        }
    }
    return NULL;
}

// original HUD: use the stock team and weapon screens while Original is selected.
static const char *UI_Menus_Alias(const char *name)
{
    const char *ours = RL_Alias(name);

    return ours && !UI_CompHud_Active() && (!strcmp(ours, "reloaded_team") || !strcmp(ours, "reloaded_weapon")) ? NULL : ours;
}

qboolean UI_Menus_Scoreboard(const char *name)
{
    return UI_Menus_Alias(name) && menuManager.FindMenuNamed("reloaded_scoreboard") ? qtrue : qfalse;
}

qboolean UI_Menus_Covering(void)
{
    static const char *const covering[] = {"reloaded_team", "reloaded_weapon", "reloaded_esc", "reloaded_options"};
    Menu *const              m          = menuManager.CurrentMenu();

    // (asked each frame: most menus' names don't start with r)
    if (!m || tolower((unsigned char)m->m_name.c_str()[0]) != 'r') {
        return qfalse;
    }
    for (size_t i = 0; i < ARRAY_LEN(covering); i++) {
        if (!Q_stricmp(m->m_name.c_str(), covering[i])) {
            return qtrue;
        }
    }
    return qfalse;
}

void UI_GetPlayerModel_f(void);

// F3 and F4 (default.cfg's "pushmenu Controls" and "pushmenu_sp LoadSave", the stock menus): Options' KEYS (in a game
// over the Esc menu, unless the main menu is up), Campaign's saved games (over a game as the Esc menu's LOAD); the end of
// Allied Assault's Training (training.scr's "disconnect; pushmenu briefingroom", the stock briefing room): Campaign's
// missions
static const struct {
    const char *stock;
    int         what; // RL_SHOW_*
} rl_pages[] = {
    {"Controls",     RL_SHOW_KEYS    },
    {"LoadSave",     RL_SHOW_SAVES   },
    {"briefingroom", RL_SHOW_MISSIONS},
};

static void RL_Page(int what)
{
    Menu *const up = menuManager.CurrentMenu();

    RL_MainShow(what);
    if (up == menuManager.FindMenu("main")) {
        return;
    }
    if (what == RL_SHOW_KEYS && clc.state > CA_PRIMED) {
        RL_OverShow(RL_OVER_OPTIONS);
    } else if (up && clc.state > CA_PRIMED) {
        Cbuf_AddText("popmenu 0;wait 250;pushmenu main\n");
    } else {
        UI_PushMenu("main");
    }
}

qboolean UI_Menus_Replacing(const char *name)
{
    const char *alias = RL_Alias(name); // original HUD: replace reloaded_esc with stock screens too
    Menu *const up    = menuManager.CurrentMenu();

    if (!alias || !up) {
        return qfalse;
    }
    // (the Esc menu opens them in one step: before, it closed, and its "wait 250" left the mouse to the game, a click
    // there a shot as the menu came up, queued behind the wait)
    if (up == menuManager.FindMenu("reloaded_esc")) {
        return !strcmp(alias, "reloaded_team") || !strcmp(alias, "reloaded_weapon") || !strcmp(alias, "reloaded_main") ? qtrue : qfalse;
    }
    // (the team page: the weapon page after its side)
    return up == menuManager.FindMenu("reloaded_team") && !strcmp(alias, "reloaded_weapon") ? qtrue : qfalse;
}

qboolean UI_Menus_Pushing(const char *name)
{
    const char *alias = UI_Menus_Alias(name);

    if (!alias) {
        for (size_t i = 0; name && i < ARRAY_LEN(rl_pages); i++) {
            if (!Q_stricmp(name, rl_pages[i].stock)) {
                RL_Page(rl_pages[i].what);
                return qfalse;
            }
        }
        // F2's (default.cfg's "pushmenu_dm mpoptions", the stock Multiplayer Options): nothing
        return name && !Q_stricmp(name, "mpoptions") ? qfalse : qtrue;
    }
    if (!strcmp(alias, RL_VOTEMENUS)) {
        // (the cgame's pushcallvote and pushvote, its votes' arrival: the page, not pushed again)
        RL_OverShow(RL_OVER_VOTE);
        return qfalse;
    }
    if (!strcmp(alias, "reloaded_connect")) {
        // a connect's end: what happened, in its box
        if (Q_stricmp(name, "connecting")) {
            RL_ConnectError(name);
        }
        return qtrue;
    }
    if (!strcmp(alias, "reloaded_team") || !strcmp(alias, "reloaded_weapon")) {
        const int   side = RL_OwnTeam() == TEAM_AXIS;
        Menu *const up   = menuManager.CurrentMenu();

        // already up (pushed again): what it previews left as it is
        if (up && !Q_stricmp(up->m_name.c_str(), alias)) {
            return qtrue;
        }
        if (!strcmp(alias, "reloaded_weapon")) {
            // the nation: the name's (SH/BT servers send each nation its own), else
            // what the player's side's model gives (Allied Assault's Americans and Germans)
            if (strchr(name, '_')) {
                Cvar_Set("ui_reloaded_nation", strchr(name, '_') + 1);
            } else {
                Cvar_Set("ui_reloaded_nation",
                         rl_nationNames[RL_ModelNation(side, Cvar_VariableString(side ? "dm_playergermanmodel" : "dm_playermodel"),
                                                       com_target_game->integer)]);
            }
        }
        UI_GetPlayerModel_f(); // (called, not executed: the push's own arguments stay)
        RL_PreviewReset();
    }
    return qtrue;
}

/*
====================================================================

THE CURSOR

A brass dart (ui/outlines/glyphs/cursor.svg, in its colours: the tip of
its dark edge, the top-left, the hot spot) 22 units high, baked at its
size for the UI's draw and the system's cursor (a window's) when the size
changes, registered again after a map's load or a renderer's restart

====================================================================
*/

#define RL_CURSOR RL_OUTLINES "glyphs/cursor.svg"

static struct {
    int               w, h;   // its size, 0 not baked
    std::vector<byte> texels;
    uihandle_t        shader;
    int               stamp;  // UI_BakeStamp when registered
} rl_cur;

static const byte *RL_Cursor(int *w, int *h, uihandle_t *shader)
{
    static const char *const layer = "svg 1 1 1 1 " RL_CURSOR " left";
    const int                ph    = Q_max(12, RL_P(RL_View(), 22.0f));
    float                    sw, sh;

    if (ph != rl_cur.h) {
        if (!UI_OutlineSize(RL_CURSOR, &sw, &sh)) {
            return NULL;
        }
        rl_cur.h = ph;
        rl_cur.w = (int)ceilf(ph * sw / sh);
        rl_cur.texels.resize(rl_cur.w * rl_cur.h * 4);
        UI_BakeTexels(&layer, 1, rl_cur.w, rl_cur.h, 1.0f, rl_cur.texels.data());
        rl_cur.stamp = UI_BakeStamp() + 1;
    }
    // (registered only for a draw: shader NULL, the system's cursor, wants the
    // texels alone, and a registration at a map's load would move the HUD's
    // pictures in the renderer's 2D atlas)
    if (shader && rl_cur.stamp != UI_BakeStamp()) {
        rl_cur.shader = uii.Rend_RegisterImage2D("*rl_cursor", rl_cur.texels.data(), rl_cur.w, rl_cur.h);
        rl_cur.stamp  = UI_BakeStamp();
    }
    *w = rl_cur.w;
    *h = rl_cur.h;
    if (shader) {
        *shader = rl_cur.shader;
    }
    return rl_cur.texels.data();
}

rlColor_t RL_BRASS = {222 / 255.0f, 178 / 255.0f, 80 / 255.0f, 1}, RL_BRASS_HOT = {236 / 255.0f, 196 / 255.0f, 106 / 255.0f, 1};

void UI_Menus_Init(void)
{
    extern const char *(*ui_menuAlias)(const char *name);
    // the game's accent and, under the mouse, a lighter one (the logos' badges the same)
    static const int accents[3][2][3] = {
        {{222, 178, 80},  {236, 196, 106}},
        {{150, 168, 96},  {172, 190, 122}},
        {{198, 134, 74},  {216, 158, 104}},
    };
    const int(&a)[2][3] = accents[Q_max(0, Q_min(2, com_target_game->integer))];

    RL_BRASS     = RL_Rgb(a[0][0], a[0][1], a[0][2]);
    RL_BRASS_HOT = RL_Rgb(a[1][0], a[1][1], a[1][2]);

    ui_dm_primary        = Cvar_Get("ui_dm_primary", "", CVAR_ARCHIVE);
    ui_reloaded_nation   = Cvar_Get("ui_reloaded_nation", "american", 0);
    ui_reloaded_figure   = Cvar_Get("ui_reloaded_figure", "", 0);
    ui_reloaded_sides[0] = Cvar_Get("ui_reloaded_side_allies", "", 0);
    ui_reloaded_sides[1] = Cvar_Get("ui_reloaded_side_axis", "", 0);
    ui_menuAlias         = UI_Menus_Alias;
    ui_cursorPicture     = RL_Cursor;
}

/*
====================================================================

THE LOAD SCREEN

Shown while a map loads in place of the stock one (the menu named after
the map, else loading_default); the level starts once loaded (no stock
CONTINUE to wait for). A mission's level (single player on a map outside
dm/, obj/ and lib/): its orders letter, the stock screen's pictures,
unstretched, full height, black beside it; in the stock CONTINUE's place
what loads and how far. Else (a multiplayer map, whatever the game type:
"map dm/mohdm5" at the console starts it single player) the map's picture
as a 4:3 card in the middle, over a dimmed, blurred copy
of it filling the screen; the map's name above it on the left, the mode on
the right (the name made smaller, then cut, to leave it room), a brass
bar and what loads under it. The picture is the stock screen's: the dm
and obj maps' photo (a label of its own, its image in textures/mohmenu/
dmloading/ or objloading/), read from its file in colour (its shader fades
it to sepia over white with the alpha); without one (loading_default's
painting, a custom map's own screen) the stock screen's pictures are drawn
into the card, on black. The connect screen (cl_uimain.cpp) is its first
stage, drawn in the same layout with the same pictures (RL_LoadLayout,
RL_LoadDraw; RL_LoadMap makes a map's ahead of its load: the browser's),
so a connect and the load after it are one screen

====================================================================
*/

#define RL_LOADSHOT "*rl_loadshot"
#define RL_LOADBLUR "*rl_loadblur"

static struct {
    char      map[MAX_QPATH];
    int       gametype;
    bool      mission;       // a mission's level: its letter
    Menu     *stock;         // the stock load screen
    qhandle_t shot, blur;    // the photo and its blurred copy, 0 none
    int       stamp, refSeq; // UI_BakeStamp and the renderer's sequence then
} rl_ld;

// the photo shrunk to rows texels high in the screen's shape (the part of it
// a screen filled with it shows), blurred, dimmed and darker to the corners:
// stretched over the screen, a blur that costs nothing a frame (the load
// screen's, the main menu's background)
qhandle_t RL_Blur(const char *name, const byte *pic, int pw, int ph, int rows, float dim, float photo)
{
    const float aspect = (float)uid.vidWidth / (float)uid.vidHeight;
    const int   bh = rows, bw = Q_max(1, Q_min(4 * rows, (int)(bh * aspect + 0.5f)));
    float       sx0 = 0, sx1 = (float)pw, sy0 = 0, sy1 = (float)ph;

    if (aspect > photo) {
        sy0 = ph * (1.0f - photo / aspect) * 0.5f;
        sy1 = ph - sy0;
    } else {
        sx0 = pw * (1.0f - aspect / photo) * 0.5f;
        sx1 = pw - sx0;
    }
    std::vector<float> a(bw * bh * 3), b(bw * bh * 3);
    std::vector<byte>  out(bw * bh * 4);

    // each texel the mean of its part of the photo
    for (int y = 0; y < bh; y++) {
        const int ya = (int)(sy0 + (sy1 - sy0) * y / bh), yb = Q_max(ya + 1, (int)(sy0 + (sy1 - sy0) * (y + 1) / bh));

        for (int x = 0; x < bw; x++) {
            const int xa = (int)(sx0 + (sx1 - sx0) * x / bw), xb = Q_max(xa + 1, (int)(sx0 + (sx1 - sx0) * (x + 1) / bw));
            float     sum[3] = {0, 0, 0};

            for (int sy = ya; sy < yb; sy++) {
                for (int sx = xa; sx < xb; sx++) {
                    const byte *p = pic + (sy * pw + sx) * 4;

                    sum[0] += p[0];
                    sum[1] += p[1];
                    sum[2] += p[2];
                }
            }
            for (int c = 0; c < 3; c++) {
                a[(y * bw + x) * 3 + c] = sum[c] / ((yb - ya) * (xb - xa));
            }
        }
    }
    // twice 1 2 1 across, then down (the edges clamped)
    for (int pass = 0; pass < 4; pass++) {
        const bool across = pass < 2;

        for (int y = 0; y < bh; y++) {
            for (int x = 0; x < bw; x++) {
                const int i0 = across ? y * bw + Q_max(x - 1, 0) : Q_max(y - 1, 0) * bw + x;
                const int i2 = across ? y * bw + Q_min(x + 1, bw - 1) : Q_min(y + 1, bh - 1) * bw + x;

                for (int c = 0; c < 3; c++) {
                    b[(y * bw + x) * 3 + c] = (a[i0 * 3 + c] + 2 * a[(y * bw + x) * 3 + c] + a[i2 * 3 + c]) * 0.25f;
                }
            }
        }
        a.swap(b);
    }
    for (int y = 0; y < bh; y++) {
        for (int x = 0; x < bw; x++) {
            const float r = sqrtf(Square((x + 0.5f) / bw * 2 - 1) + Square((y + 0.5f) / bh * 2 - 1)) * 0.7071f;
            const float k = dim * Q_max(0.0f, 1.0f - 0.7f * powf(r, 1.8f));

            for (int c = 0; c < 3; c++) {
                out[(y * bw + x) * 4 + c] = (byte)Q_min(255.0f, a[(y * bw + x) * 3 + c] * k + 0.5f);
            }
            out[(y * bw + x) * 4 + 3] = 255;
        }
    }
    return re.RegisterTexture2D(name, out.data(), bw, bh);
}

// a stock load screen's photo: of its pictures covering a third to nine
// tenths of the screen (the dm maps': the photo, its white mount, its sepia
// tint), the one with the most texels where the stock maps keep their
// photos, opaque (in colour)
byte *RL_MenuPhoto(Menu *stock, int *width, int *height)
{
    UIWidget *c   = stock ? stock->GetContainerWidget() : NULL;
    byte     *pic = NULL;
    int       w = 0, h = 0;

    for (UIWidget *l = c ? c->getFirstChild() : NULL; l; l = c->getNextChild(l)) {
        const UIRect2D f = l->getFrame(), cf = c->getFrame();
        const float    k = f.size.width * f.size.height / (cf.size.width * cf.size.height);

        if (!l->getMaterial() || k < 0.3f || k > 0.9f) {
            continue;
        }
        for (const char *dir : {"dmloading", "objloading"}) {
            byte *p;
            int   pw, ph;

            if (uii.Rend_LoadRawImage(va("textures/mohmenu/%s/%s.tga", dir, l->getMaterial()->GetName().c_str()), &p, &pw, &ph)) {
                if (pw * ph > w * h) {
                    std::swap(pic, p);
                    w = pw;
                    h = ph;
                }
                if (p) {
                    uii.Rend_FreeRawImage(p);
                }
                break;
            }
        }
    }
    for (int i = 0; pic && i < w * h; i++) {
        pic[i * 4 + 3] = 255;
    }
    *width  = w;
    *height = h;
    return pic;
}

// the load screen's photo, registered, with its blurred copy
static void RL_LoadPictures(void)
{
    int   w, h;
    byte *pic = RL_MenuPhoto(rl_ld.stock, &w, &h);

    rl_ld.shot = rl_ld.blur = 0;
    rl_ld.stamp             = UI_BakeStamp();
    rl_ld.refSeq            = uii.GetRefSequence();
    if (!pic) {
        return;
    }
    rl_ld.shot = re.RegisterTexture2D(RL_LOADSHOT, pic, w, h);
    // (36 texels high, dimmed to 0.42)
    rl_ld.blur = RL_Blur(RL_LOADBLUR, pic, w, h, 36, 0.42f);
    uii.Rend_FreeRawImage(pic);
}

// the map whose pictures the load screen shows (its file's name) and its stock screen: made when either changed
static void RL_LoadSet(const char *name, Menu *stock)
{
    if (stock != rl_ld.stock || Q_stricmp(name, rl_ld.map)) {
        Q_strncpyz(rl_ld.map, name, sizeof(rl_ld.map));
        rl_ld.stock = stock;
        RL_LoadPictures();
    }
}

void RL_LoadMap(const char *map)
{
    char  name[MAX_QPATH];
    Menu *stock;

    RL_MapFile(name, map);
    // (as the game finds it: the menu of the map's name, else loading_default)
    stock = menuManager.FindMenu(name);
    RL_LoadSet(name, stock ? stock : menuManager.FindMenu("loading_default"));
}

// a multiplayer map: in maps/dm/, obj/ or lib/ (the host menu's folders)
static bool RL_MultiplayerMap(const char *map)
{
    return !Q_stricmpn(map, "dm/", 3) || !Q_stricmpn(map, "obj/", 4) || !Q_stricmpn(map, "lib/", 4);
}

const char *UI_Menus_Loading(Menu *stock, const char *map)
{
    // (a local server's own: its configstring isn't here yet when it loads a map)
    const char *info = com_sv_running->integer ? Cvar_InfoString(CVAR_SERVERINFO) : CL_ConfigString(CS_SERVERINFO);
    const char *ours = "reloaded_loading";
    char        name[MAX_QPATH];

    // (it has no continuebutton: the level starts once loaded, UI_ServerLoaded)
    if (!menuManager.FindMenuNamed(ours)) {
        return NULL;
    }
    rl_ld.gametype = atoi(Info_ValueForKey(info, "g_gametype"));
    RL_MapFile(name, map);
    rl_ld.mission = rl_ld.gametype == GT_SINGLE_PLAYER && !RL_MultiplayerMap(name);
    if (rl_ld.mission) {
        Q_strncpyz(rl_ld.map, name, sizeof(rl_ld.map));
        rl_ld.stock = stock;
        rl_ld.shot = rl_ld.blur = 0;
        return ours;
    }
    // (the same map's pictures kept: the connect screen's for the browser's map, made ahead)
    RL_LoadSet(name, stock);
    // (the server's name and its map, should it drop the player)
    RL_ConnectLoaded(info, name);
    return ours;
}

// a stock screen's pictures (not its bar, button and text) in the box x0 y0
// x1 y1, as on its screen, clipped to it; tall: only those its height (an end
// of a level's painting, not the photos Spearhead's fade in over it)
static void RL_StockPictures(Menu *stock, int x0, int y0, int x1, int y1, bool tall = false)
{
    UIWidget *c = stock ? stock->GetContainerWidget() : NULL;

    RL_SetColor(RL_Rgb(255, 255, 255));
    for (UIWidget *l = c ? c->getFirstChild() : NULL; l; l = c->getNextChild(l)) {
        const UIRect2D f = l->getFrame(), cf = c->getFrame();
        const float    u0 = f.pos.x / cf.size.width, v0 = f.pos.y / cf.size.height;
        const float    u1 = (f.pos.x + f.size.width) / cf.size.width, v1 = (f.pos.y + f.size.height) / cf.size.height;
        const float    cu0 = Q_max(u0, 0.0f), cv0 = Q_max(v0, 0.0f), cu1 = Q_min(u1, 1.0f), cv1 = Q_min(v1, 1.0f);

        if (!l->getMaterial() || !l->isEnabled() || !Q_stricmpn(l->getName(), "loading", 7) || !l->isSubclassOf(UILabel)
            || (l->getTitle() && l->getTitle()[0]) || cu1 <= cu0 || cv1 <= cv0 || (tall && (v0 > 0.0f || v1 < 0.99f))) {
            continue;
        }
        uii.Rend_DrawPicStretched(
            x0 + (x1 - x0) * cu0, y0 + (y1 - y0) * cv0, (x1 - x0) * (cu1 - cu0), (y1 - y0) * (cv1 - cv0), (cu0 - u0) / (u1 - u0),
            (cv0 - v0) / (v1 - v0), (cu1 - u0) / (u1 - u0), (cv1 - v0) / (v1 - v0), l->getMaterial()->GetMaterial()
        );
    }
}

// what loads, from its name's start (UI_LoadResource's callers)
static const char *RL_LoadStage(const char *what)
{
    switch (what[0]) {
    case 'n':
        return "Loading textures";
    case 'k':
        return "Loading sounds";
    case 'm':
    case 'o':
        return "Loading scripts";
    case '*':
        // (*14x: the level's entities spawned; the rest the world's steps)
        return what[1] == '1' && what[2] == '4' ? "Spawning entities" : "Loading the map";
    case 0:
        return "Loading the map";
    default:
        // (a to e, h: the TIKIs and their animations; g, l: the skeletons)
        return "Loading models";
    }
}

// the load bar, 4 high: the part loaded, or (the map's first load: not known) a dash sweeping across
static void RL_LoadBar(const rlView_t& v, float x, float y, float w, float frac)
{
    RL_Box(v, x, y, w, 4, RL_Rgb(255, 255, 255, 30));
    if (frac >= 0.0f) {
        RL_Box(v, x, y, w * Q_min(frac, 1.0f), 4, RL_BRASS);
    } else {
        const float dw = w * 0.2f, dx = (w + dw) * (cls.realtime % 1400) / 1400.0f - dw;

        RL_Box(v, x + Q_max(dx, 0.0f), y, Q_min(dx + dw, w) - Q_max(dx, 0.0f), 4, RL_BRASS);
    }
}

// a mission's level: its letter 4:3 (the stock screen's 640 x 480), black
// beside it; in the stock CONTINUE's box (its middle 460 of 480 down) what
// loads over the bar
static void RL_DrawMission(const rlView_t& v, float frac, const char *what)
{
    const float lw = v.dh * 4 / 3, lx = (v.dw - lw) / 2, bw = 260, bh = 48, bx = (v.dw - bw) / 2, by = v.dh * 460 / 480 - bh / 2;

    RL_Box(v, 0, 0, v.dw, v.dh, RL_Rgb(0, 0, 0));
    RL_StockPictures(rl_ld.stock, RL_P(v, lx), 0, RL_P(v, lx + lw), RL_P(v, v.dh));
    RL_Box(v, bx, by, bw, bh, RL_Rgb(10, 11, 12, 228));
    RL_Text(v, bx + 16, by + (bh - 4) / 2, va("%s\x85", RL_LoadStage(what)), 17, RL_MUTED, false, RL_LEFT, 0, RL_MID);
    if (frac >= 0.0f) {
        RL_Text(v, bx + bw - 16, by + (bh - 4) / 2, va("%d%%", (int)(Q_min(frac, 1.0f) * 100)), 17, RL_TEXT, true, RL_RIGHT, 0, RL_MID);
    }
    RL_LoadBar(v, bx, by + bh - 4, bw, frac);
}

rlLoadLayout_t RL_LoadLayout(const rlView_t& v)
{
    const float    head = 80, foot = 70;
    rlLoadLayout_t l;

    l.w    = Q_min(720.0f, v.dw * 0.88f);
    l.h    = l.w * 0.75f;
    l.x    = (v.dw - l.w) / 2;
    l.y    = (v.dh - head - l.h - foot) / 2 + head;
    l.bar  = l.y + l.h + 22;
    l.line = l.bar + 28;
    return l;
}

void RL_LoadDraw(const rlView_t& v, const rlLoadLayout_t& l, bool map, const char *titleText, const char *wordText, rlColor_t wordColor,
                 float frac)
{
    // (copied: the strings va gives are reused while it draws)
    const std::string title(titleText), word(wordText);
    const int         x0 = RL_P(v, l.x), y0 = RL_P(v, l.y), x1 = RL_P(v, l.x + l.w), y1 = RL_P(v, l.y + l.h);
    const rlColor_t   white = RL_Rgb(255, 255, 255), line = RL_Rgb(255, 255, 255, 40);

    if (map) {
        // the renderer restarted since: made again; the map's load reset its shaders: looked up again
        if (rl_ld.shot && rl_ld.refSeq != uii.GetRefSequence()) {
            RL_LoadPictures();
        } else if (rl_ld.shot && rl_ld.stamp != UI_BakeStamp()) {
            rl_ld.shot  = re.RegisterShaderNoMip(RL_LOADSHOT);
            rl_ld.blur  = re.RegisterShaderNoMip(RL_LOADBLUR);
            rl_ld.stamp = UI_BakeStamp();
        }
        if (rl_ld.blur) {
            RL_SetColor(white);
            uii.Rend_DrawPicStretched(0, 0, uid.vidWidth, uid.vidHeight, 0, 0, 1, 1, rl_ld.blur);
        } else {
            RL_Box(v, 0, 0, v.dw, v.dh, RL_Rgb(8, 9, 10));
        }
        if (rl_ld.shot) {
            RL_SetColor(white);
            uii.Rend_DrawPicStretched(x0, y0, x1 - x0, y1 - y0, 0, 0, 1, 1, rl_ld.shot);
        } else {
            RL_StockPictures(rl_ld.stock, x0, y0, x1, y1);
        }
    } else {
        RL_BoxPx(x0, y0, x1, y1, RL_Rgb(0, 0, 0, 70));
    }
    RL_BoxPx(x0, y0, x1, y0 + 1, line);
    RL_BoxPx(x0, y1 - 1, x1, y1, line);
    RL_BoxPx(x0, y0 + 1, x0 + 1, y1 - 1, line);
    RL_BoxPx(x1 - 1, y0 + 1, x1, y1 - 1, line);
    {
        // the title in what the word leaves: smaller (to H2 at least), then cut
        const float room = l.w - RL_TextW(v, word.c_str(), 16, true, 2.6f) - 32, w = RL_TextW(v, title.c_str(), RL_H1, true);
        const float size = w > room ? Q_max(RL_H2, floorf(RL_H1 * room / w)) : RL_H1;

        RL_Text(v, l.x, l.y - 26, RL_Ellipsize(v, title.c_str(), size, true, room).c_str(), size, RL_TEXT, true, RL_LEFT, 0, RL_BASE);
        RL_Text(v, l.x + l.w, l.y - 26, word.c_str(), 16, wordColor, true, RL_RIGHT, 2.6f, RL_BASE);
    }
    RL_LoadBar(v, l.x, l.bar, l.w, frac);
}

static void RL_DrawLoading(const rlView_t& v)
{
    const char          *what = "";
    const float          frac = UI_LoadProgress(&what);
    const rlLoadLayout_t l    = RL_LoadLayout(v);

    // a mission: its letter as it loads
    if (rl_ld.mission) {
        RL_DrawMission(v, frac, what);
        return;
    }
    // the map's pictures, its name and mode, the bar; under it what loads and how far (the map's first load: not known)
    RL_LoadDraw(v, l, true, RL_MapName(rl_ld.map), RL_ModeName(rl_ld.gametype), RL_BRASS, frac);
    if (frac >= 0.0f) {
        RL_Text(v, l.x + l.w, l.line, va("%d%%", (int)(Q_min(frac, 1.0f) * 100)), RL_S1, RL_TEXT, true, RL_RIGHT, 0, RL_TOP);
    }
    RL_Text(v, l.x, l.line, va("%s\x85", RL_LoadStage(what)), RL_S1, RL_MUTED, false, RL_LEFT, 0, RL_TOP);
}

/*
====================================================================

THE WIDGET

ReloadedMenu (cl_uiwidget.h)

====================================================================
*/

// the front layer's hot item, for the back layer (a frame later)
static int rl_hot[SCR_NUM] = {-1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1};

Event EV_ReloadedMenu_Screen(
    "screen", EV_DEFAULT, "s", "screen", "weapon, team, esc, scoreboard, loading, main, confirm, end, connect, options, hdrblack or hdrpeak"
);
Event EV_ReloadedMenu_Layer("layer", EV_DEFAULT, "s", "layer", "back (under the model views) or front");

CLASS_DECLARATION(UIWidget, UIReloadedMenu, NULL) {
    {&EV_ReloadedMenu_Screen, &UIReloadedMenu::SetScreen},
    {&EV_ReloadedMenu_Layer,  &UIReloadedMenu::SetLayer },
    {&W_LeftMouseUp,          &UIReloadedMenu::MouseUp     },
    {&W_AnyMouseDown,         &UIReloadedMenu::MouseButtons},
    {NULL,                    NULL                         }
};

void UIReloadedMenu::SetScreen(Event *ev)
{
    const str s = ev->GetString(1);

    m_screen = !str::icmp(s, "team")         ? SCR_TEAM
             : !str::icmp(s, "esc")        ? SCR_ESC
             : !str::icmp(s, "scoreboard") ? SCR_SCOREBOARD
             : !str::icmp(s, "loading")    ? SCR_LOADING
             : !str::icmp(s, "main")       ? SCR_MAIN
             : !str::icmp(s, "confirm")    ? SCR_CONFIRM
             : !str::icmp(s, "end")        ? SCR_END
             : !str::icmp(s, "connect")    ? SCR_CONNECT
             : !str::icmp(s, "options")    ? SCR_OPTIONS
             : !str::icmp(s, "hdrblack")   ? SCR_HDRBLACK
             : !str::icmp(s, "hdrpeak")    ? SCR_HDRPEAK
                                           : SCR_WEAPON;
    AllowKeys();
}

void UIReloadedMenu::SetLayer(Event *ev)
{
    m_back = !str::icmp(ev->GetString(1), "back");
    AllowKeys();
}

// the keys never the back layer's: the menu hidden, the front's keys would go
// to it (DeactivateCurrentSmart) and bring it to the front of the menu's
// widgets; opened again, the front's Tick takes them back while the menu's
// widgets are being drawn, which draws the front twice and the back not at
// all, and the draw cache keeps that frame (Options over the game: its panel
// gone until the mouse moved over another item)
void UIReloadedMenu::AllowKeys(void)
{
    AllowActivate(!m_back && m_screen != SCR_SCOREBOARD && m_screen != SCR_LOADING);
}

void UIReloadedMenu::Hit(const rlView_t& v, float x, float y, float w, float h, int id)
{
    rlHit_t hit;

    hit.x  = RL_P(v, x);
    hit.y  = RL_P(v, y);
    hit.w  = RL_P(v, x + w) - hit.x;
    hit.h  = RL_P(v, y + h) - hit.y;
    hit.id = id;
    m_hits.push_back(hit);
}

int UIReloadedMenu::HitAt(int x, int y)
{
    // (the last added on top)
    for (int i = (int)m_hits.size() - 1; i >= 0; i--) {
        const rlHit_t& h = m_hits[i];

        if (x >= h.x && y >= h.y && x < h.x + h.w && y < h.y + h.h) {
            return h.id;
        }
    }
    return -1;
}

void UIReloadedMenu::MouseUp(Event *ev)
{
    const UIPoint2D p  = MouseEventToClientPoint(ev);
    const int       id = HitAt((int)p.x, (int)p.y);

    if (m_back) {
        return;
    }
    if (Main()) {
        // (a click on nothing too: it closes what is open)
        ChooseMain(id);
    } else if (Hdr()) {
        ChooseHdr(id);
    } else if (id >= 0) {
        Choose(id);
    }
}

// the mouse's buttons as they changed (the buttons down): Options' KEYS take one as a key
void UIReloadedMenu::MouseButtons(Event *ev)
{
    if (!m_back && (m_screen == SCR_MAIN || m_screen == SCR_OPTIONS)) {
        MainButtons(ev->GetInteger(3));
    }
}

void UIReloadedMenu::CharEvent(int ch)
{
    if (TakesText()) {
        MainChar(ch);
    }
}

qboolean UIReloadedMenu::KeyEvent(int key, unsigned int time)
{
    int at, n = (int)m_order.size();

    if (!m_back && Main()) {
        return MainKey(key);
    }
    if (Hdr()) {
        return HdrKey(key);
    }
    if (m_back || m_screen == SCR_SCOREBOARD || !n) {
        return qfalse;
    }
    if (key == K_ENTER || key == K_KP_ENTER || key == K_SPACE) {
        if (m_focus >= 0) {
            Choose(m_focus);
        } else if (m_screen == SCR_END) {
            // (the end of a level, nothing picked: its last item, CONTINUE)
            Choose(m_order.back());
        }
        return qtrue;
    }
    if (key != K_UPARROW && key != K_DOWNARROW && key != K_LEFTARROW && key != K_RIGHTARROW) {
        return qfalse;
    }
    // (m_order is the grid, row by row; -1: a place that can't be chosen, a
    // banned class, stepped over)
    for (at = 0; at < n && (m_focus < 0 || m_order[at] != m_focus); at++) {
    }
    if (at == n) {
        // nothing hot yet: the first that can be chosen
        for (at = 0; at < n && m_order[at] < 0; at++) {
        }
        if (at < n) {
            m_focus = m_order[at];
        }
        return qtrue;
    }
    {
        const bool across = key == K_LEFTARROW || key == K_RIGHTARROW;
        const int  step   = across ? (key == K_LEFTARROW ? -1 : 1) : (key == K_UPARROW ? -m_cols : m_cols);
        const int  row    = at / m_cols;
        int        to     = at;

        // the next place that can be chosen that way (across: within the row; a
        // wide item's other places stepped over)
        do {
            to += step;
        } while (to >= 0 && to < n && (!across || to / m_cols == row) && (m_order[to] < 0 || m_order[to] == m_order[at]));
        if (to < 0 || to >= n || (across && to / m_cols != row)) {
            // down past the last row: the last that can be chosen
            if (!across && step > 0) {
                for (to = n - 1; to > at && m_order[to] < 0; to--) {
                }
            } else {
                to = at;
            }
        }
        at = to;
    }
    m_focus = m_order[at];
    return qtrue;
}

// the view (as wide as its frame: modelaspect) shows scale of the 96 units the
// model is fitted to, mid up from his feet in its middle
void UIReloadedMenu::PlaceFigure(const rlView_t& v, const char *name, float scale, float mid, float cx, float headY, float k, float width)
{
    PlaceView(v, name, cx - width / 2, headY - (mid + 48.0f * scale - RL_FIGHEAD) * k, width, 96.0f * scale * k);
}

void UIReloadedMenu::PlaceView(const rlView_t& v, const char *name, float x, float y, float w, float h)
{
    UIWidget *view = m_parent ? m_parent->FindWidget(name) : NULL;
    const int px = RL_P(v, x), py = RL_P(v, y);

    if (view) {
        view->setFrame(UIRect2D(px, py, RL_P(v, x + w) - px, RL_P(v, y + h) - py));
        view->setShow(w > 0 && h > 0);
    }
}

// the active control is in a floating window (the console, the chat)
static bool RL_FloatingHasKeys(void)
{
    for (UIWidget *wid = uWinMan.ActiveControl(); wid; wid = wid->getParent()) {
        if (wid->isSubclassOf(UIFloatingWindow)) {
            return true;
        }
    }
    return false;
}

void UI_Menus_TakeKeys(void)
{
    Menu *const     m = menuManager.CurrentMenu();
    UIWidget *const w = m && m->GetContainerWidget() ? m->GetContainerWidget()->FindWidget("front") : NULL;

    // (Tick's rule, a frame sooner)
    if (w && w->isSubclassOf(UIReloadedMenu) && w->CanActivate() && !RL_FloatingHasKeys()) {
        uWinMan.ActivateControl(w);
    }
}

/*
================
Tick

Each frame the menu shows (from DrawKey, its list drawn again, or from
Draw): the keys to it, what the mouse is over hot (nothing while another
menu is shown over it), the scoreboard asked for, the main menu's servers
queried
================
*/
void UIReloadedMenu::Tick(void)
{
    const bool opened = m_tick != cls.framecount - 1;

    if (m_tick == cls.framecount) {
        return;
    }
    // shown again: nothing hot this frame (its hits are the last show's until it is drawn), from the next what the
    // mouse rests on, as when it moves (CS's: a side under the cursor lit as the team page opens)
    if (opened) {
        m_scores   = rl_sb.stamp;
        m_focus    = -1;
        m_mouse[0] = m_mouse[1] = -1;
        if (!m_back) {
            rl_hot[m_screen] = -1;
        }
    }
    m_tick = cls.framecount;
    if (m_screen == SCR_MAIN || m_screen == SCR_CONNECT || m_screen == SCR_OPTIONS) {
        MainTick(opened);
    }
    if (m_screen == SCR_ESC && !m_back) {
        // (a page asked for before it was up: over it now)
        RL_OverTick();
    }
    if (m_back) {
        m_focus = rl_hot[m_screen];
        return;
    }
    if (m_screen == SCR_SCOREBOARD || (m_screen == SCR_TEAM && (m_scores == rl_sb.stamp || !CL_FloodProtected()))) {
        // (the teams' players on stock servers, the scores; the team page's once with flood protection, as a side
        // clicked waits for each)
        RL_WantScores();
    }
    if (m_screen == SCR_SCOREBOARD) {
        // (its cursor on: what it is over hot)
        if (!UI_ScoreboardCursor()) {
            m_focus = -1;
        } else if (!opened && (uid.mouseX != m_mouse[0] || uid.mouseY != m_mouse[1])) {
            m_mouse[0] = uid.mouseX;
            m_mouse[1] = uid.mouseY;
            m_focus    = HitAt(uid.mouseX - (int)m_screenframe.pos.x, uid.mouseY - (int)m_screenframe.pos.y);
        }
        return;
    }
    if (!menuManager.CurrentMenu() || !getParent() || menuManager.CurrentMenu()->GetContainerWidget() != getParent()) {
        // another menu over it (Options over the Esc menu); after it, what the mouse rests on hot
        m_focus = rl_hot[m_screen] = -1;
        m_mouse[0] = m_mouse[1] = -1;
        return;
    } else if (uWinMan.ActiveControl() != this && !RL_FloatingHasKeys()) {
        // the keys come here while the menu is up (a menu shown gives them
        // only to its widget of ordernumber 1, which only the loading screen
        // has), never from a window floating over it (the console, the chat:
        // theirs until it closes or the menu is clicked)
        uWinMan.ActivateControl(this);
    }
    // the mouse moved (or the menu just shown): what it is over is hot
    if (!opened && (uid.mouseX != m_mouse[0] || uid.mouseY != m_mouse[1])) {
        const int id = HitAt(uid.mouseX - (int)m_screenframe.pos.x, uid.mouseY - (int)m_screenframe.pos.y);

        m_mouse[0] = uid.mouseX;
        m_mouse[1] = uid.mouseY;
        m_focus = id;
    }
    rl_hot[m_screen] = m_focus;
    if (Hdr()) {
        HdrTick();
    }
}

int UIReloadedMenu::DrawKey(void)
{
    struct {
        int cs, scores, seconds, focus, self, team, gametype, banner, style, follow, sort;
        int wtab, wpick[2], wserial; // the team and weapon pages' preview
        int main;                    // the main menu's
        int over;                    // the Esc menu's: the page over it
    } k;
    int h = 0;

    Tick();
    memset(&k, 0, sizeof(k));
    k.cs    = rl_csChanges;
    k.focus = m_focus;
    if (cl.snap.valid) {
        k.self = cl.snap.ps.clientNum;
        k.team = RL_OwnTeam();
    }
    if (m_screen == SCR_SCOREBOARD) {
        k.sort   = rl_sbSort.col * 2 + rl_sbSort.flip;
        // (the round's end banner over the header)
        k.banner = UI_Extras_BannerKey();
        k.style  = Cvar_VariableIntegerValue("cg_hudstyle");
        k.follow = Cvar_VariableIntegerValue("ui_hud_follow_on");
    }
    if (m_screen == SCR_SCOREBOARD || m_screen == SCR_TEAM) {
        k.scores = rl_sb.stamp;
    }
    if (m_screen == SCR_WEAPON || m_screen == SCR_ESC || m_screen == SCR_SCOREBOARD) {
        // (the time left's seconds)
        k.seconds = (atoi(CL_ConfigString(CS_MATCHEND)) - cl.serverTime) / 1000;
    }
    if (m_screen == SCR_WEAPON || m_screen == SCR_TEAM) {
        k.wtab     = rl_wp.tab;
        k.wpick[0] = rl_wp.pick[0];
        k.wpick[1] = rl_wp.pick[1];
        k.wserial  = rl_wp.serial;
    }
    if (Main()) {
        k.main = MainDrawKey();
    }
    if (m_screen == SCR_ESC) {
        k.over = RL_OverPage();
    }
    for (size_t i = 0; i + 4 <= sizeof(k); i += 4) {
        int w;

        memcpy(&w, (const byte *)&k + i, 4);
        h = (h ^ w) * 16777619;
    }
    return h;
}

// the in-game pages' backdrop (the weapon page's, the team page's, the Esc menu's: their back layer): the game
// blurred (the renderer's "*frameblur", the Vulkan and Metal renderers'; without one the dim alone) and dimmed by a
// black of 47%
static void RL_BlurredGame(const rlView_t& v)
{
    static qhandle_t blur;
    static int       stamp = -1, refSeq = -1;

    if (stamp != UI_BakeStamp() || refSeq != uii.GetRefSequence()) {
        stamp  = UI_BakeStamp();
        refSeq = uii.GetRefSequence();
        blur   = uii.Rend_ImageExists("*frameblur.tga") ? uii.Rend_RegisterMaterial("*frameblur") : 0;
    }
    if (blur && !rl_bakeOnly) {
        RL_SetColor(RL_Rgb(255, 255, 255));
        uii.Rend_DrawPicStretched(0, 0, uid.vidWidth, uid.vidHeight, 0, 0, 1, 1, blur);
    }
    RL_Box(v, 0, 0, v.dw, v.dh, RL_Rgb(0, 0, 0, 120));
}

void UIReloadedMenu::Draw(void)
{
    const rlView_t v = RL_View();
    const vec4_t   white = {1, 1, 1, 1};
    rlInfo_t       in;

    if (m_screen == SCR_LOADING) {
        m_hits.clear();
        RL_DrawLoading(v);
        uii.Rend_SetColor(white);
        return;
    }
    // (the main menu's, the connect's and the HDR calibration's before any map)
    if (clc.state < CA_PRIMED && m_screen != SCR_MAIN && m_screen != SCR_CONFIRM && m_screen != SCR_CONNECT && !Hdr()) {
        return;
    }
    if (!rl_bakeOnly) {
        Tick();
    }
    m_hits.clear();
    m_order.clear();
    m_cols = 1;
    if (m_back && (m_screen == SCR_WEAPON || m_screen == SCR_TEAM || m_screen == SCR_ESC)) {
        RL_BlurredGame(v);
    }
    switch (m_screen) {
    case SCR_MAIN:
        DrawMain(v);
        break;
    case SCR_CONFIRM:
        DrawConfirm(v);
        break;
    case SCR_CONNECT:
        DrawConnect(v);
        break;
    case SCR_OPTIONS:
        DrawOptions(v);
        break;
    case SCR_HDRBLACK:
    case SCR_HDRPEAK:
        DrawHdr(v);
        break;
    case SCR_WEAPON:
        RL_Info(&in);
        DrawWeapon(RL_Scaled(v, RL_WSCALE), in);
        break;
    case SCR_TEAM:
        RL_Info(&in);
        DrawTeam(v, in);
        break;
    case SCR_ESC:
        RL_Info(&in);
        DrawEsc(RL_Scaled(v, RL_WSCALE), in);
        break;
    case SCR_END:
        RL_Info(&in);
        DrawEnd(v, in);
        break;
    default:
        RL_Info(&in);
        DrawScoreboard(v, in);
        break;
    }
    uii.Rend_SetColor(white);
}

/*
================
RL_HeaderPanel

The header of the end of a level and of a mission's objectives: a dark
panel, the title (H2 or H3) over its
caption on the left, the time left over "TIME LEFT" on the right; k scales
it (the scoreboard's slimmer header); the title and the caption fit
leftW (0: all the panel but the time)
================
*/
static void RL_HeaderPanel(const rlView_t& v, float x, float y, float w, float h, const char *titleText, float titleSize,
                           const char *captionText, const char *leftText, float k = 1.0f, float leftW = 0.0f)
{
    // (copied: the strings va gives are reused while it draws)
    const std::string title(titleText), caption(captionText), left(leftText ? leftText : "");
    const float       tx = x + 28;
    float             room;

    RL_Round(v, x, y, w, h, 6, RL_Rgb(10, 11, 12, 236));
    room = leftW > 0.0f ? leftW - (tx - x - 28)
                        : x + w - 28 - tx - (left.empty() ? 0.0f : RL_TextW(v, left.c_str(), RL_H3 * k, true) + 24);
    RL_Text(v, tx, y + 32 * k, title.c_str(), titleSize * k, RL_TEXT, true, RL_LEFT, 0, RL_MID, room);
    RL_Text(v, tx, y + 68 * k, caption.c_str(), RL_S2 * Q_max(k, 0.85f), RL_MUTED, false, RL_LEFT, 2.4f, RL_MID, room);
    if (!left.empty()) {
        RL_Text(v, x + w - 28, y + 32 * k, left.c_str(), RL_H3 * k, RL_TEXT, true, RL_RIGHT, 0, RL_MID);
        RL_Text(v, x + w - 28, y + 68 * k, "TIME LEFT", RL_S2 * Q_max(k, 0.85f), RL_MUTED, false, RL_RIGHT, 2.4f, RL_MID);
    }
}

/*
================
The in-game block: the weapon page's and the Esc menu's, alike, drawn at
RL_WSCALE of the other menus' size (notuern found the weapon menu large
beside them). A header RL_BLOCKHEAD high (an emblem, the title over its
caption, the time left alone at the right), tiles two a row as wide as the
menus' grid (a label in the corner, a picture, a name under it; hot: lit and
framed brass; off: dimmed); the grid's gap between them all
================
*/

// the menus' grid (the in-game block's, the end of a level's column): three tiles' size and its width
static void RL_Grid(const rlView_t& v, float *tw, float *th, float *gap, float *gw)
{
    *gap = 14;
    *tw  = v.dw < 1500.0f ? 200.0f : 210.0f; // (narrower on a narrow screen)
    *th  = 168;
    *gw  = 3 * *tw + 2 * *gap;
}

float RL_BlockWidth(const rlView_t& v)
{
    float tw, th, gap, gw;

    RL_Grid(RL_Scaled(v, RL_WSCALE), &tw, &th, &gap, &gw);
    return gw * RL_WSCALE;
}

// the block's captions' size (a floor in pixels)
static float RL_CaptionSize(const rlView_t& v)
{
    return Q_max(RL_S2, RL_CAPTIONPX / v.s);
}

// the block's header at x y, w wide: the emblem of team (-1 none), the title over its caption, the time (alone; ""
// none), all in its middle
static void RL_BlockHeader(const rlView_t& v, float x, float y, float w, int team, const char *titleText, const char *captionText,
                           const char *timeText)
{
    // (copied: the strings va gives are reused while it draws)
    const std::string title(titleText), caption(captionText), time(timeText);
    const float       mid = y + RL_BLOCKHEAD / 2, tx = x + RL_BLOCKPAD + (team >= 0 ? 44 + 20 : 0);
    const float       room = x + w - RL_BLOCKPAD - tx - (time.empty() ? 0.0f : RL_TextW(v, time.c_str(), RL_H2, true) + 24);

    RL_Round(v, x, y, w, RL_BLOCKHEAD, 6, RL_Rgb(10, 11, 12, 236));
    if (team >= 0) {
        RL_TeamIcon(v, team, x + RL_BLOCKPAD + 22, mid, 44);
    }
    RL_Text(v, tx, mid - 12, title.c_str(), RL_H2, RL_TEXT, true, RL_LEFT, 0, RL_MID, room);
    RL_Text(v, tx, mid + 21, caption.c_str(), RL_CaptionSize(v), RL_MUTED, false, RL_LEFT, 2.4f, RL_MID, room);
    if (!time.empty()) {
        RL_Text(v, x + w - RL_BLOCKPAD, mid, time.c_str(), RL_H2, RL_TEXT, true, RL_RIGHT, 0, RL_MID);
    }
}

void UIReloadedMenu::Tile(const rlView_t& v, float x, float y, float w, float h, int id, const rlTile_t& t)
{
    const bool      hot = !t.off && Hot(id);
    const rlTeam_t *T   = t.team >= 0 ? &rl_teams[t.team] : NULL;
    // the picture in the team's light (pale when hot), else as the text
    const rlColor_t pic = t.off ? (T ? RL_T(T->light, 70) : RL_Alpha(RL_FAINT, 110))
                        : T     ? RL_T(hot ? T->pale : T->light, hot ? 255 : 220)
                        : hot   ? RL_TEXT
                                : RL_Rgb(200, 196, 186);

    RL_Round(v, x, y, w, h, 4, !hot ? RL_Rgb(14, 16, 18, 226) : T ? RL_T(T->mid, 150) : RL_Rgb(38, 40, 43, 236));
    if (hot) {
        RL_RoundFrame(v, x, y, w, h, 4, 2, RL_BRASS);
    }
    if (t.label && t.label[0]) {
        const rlColor_t c = t.warn ? RL_Rgb(200, 120, 100) : t.off ? RL_FAINT : hot && T ? RL_T(T->pale, 220) : RL_MUTED;

        RL_Text(v, x + RL_BLOCKPAD, y + 24, t.label, RL_CaptionSize(v), c, false, RL_LEFT, 1.8f, RL_MID, w - 50);
    }
    if (t.marked) {
        RL_Round(v, x + w - RL_BLOCKPAD - 8, y + 20, 8, 8, 4, RL_BRASS);
    }
    if (t.outline) {
        // (as wide as in a tile two a row at most: a row's last tile alone takes the row)
        RL_Outline(v, t.outline, x + w / 2, y + h * RL_TILEPIC, t.picW > 0.0f ? t.picW : Q_min(w, h * 1.92f) * 0.8f, h * 0.38f, pic);
    }
    RL_Text(v, x + w / 2, y + h - 30, t.name, RL_S1, t.off ? RL_FAINT : RL_TEXT, true, RL_CENTER, 1.6f, RL_MID, w - 20);
    if (!t.off) {
        Hit(v, x, y, w, h, id);
    }
}

bool UIReloadedMenu::ModelCycler(const rlView_t& v, float cx, float cy, float w, float h, int side, int idPrev, float nameSize, float countSize)
{
    const std::vector<rlModel_t>& models = rl_models[side];
    const int                     nm = (int)models.size(), pick = rl_wp.pick[side] < nm ? rl_wp.pick[side] : -1;
    // (the player's own model unlisted: the one listed is another)
    const bool                    cycle = nm > 1 || (nm == 1 && pick < 0);
    const std::string             name  = RL_Upper((pick >= 0 ? models[pick].name : RL_ModelName(RL_PreviewModel(side).c_str())).c_str());
    const float                   room  = w - 200;
    char                          count[32] = "";
    float                         nw, kw;

    for (int d = 0; d < 2; d++) {
        const int   id  = idPrev + 2 * d;
        const bool  hot = cycle && Hot(id);
        const float x   = d ? cx + w / 2 - 46 : cx - w / 2 + 46;

        if (hot) {
            RL_Round(v, x - 30, cy - h / 4, 60, h / 2, 4, RL_Rgb(255, 255, 255, 18));
        }
        RL_Outline(v, RL_OUTLINES "glyphs/chevron.svg", x, cy, 16, 26, !cycle ? RL_Alpha(RL_FAINT, 110) : hot ? RL_BRASS : RL_MUTED, !d);
        if (cycle) {
            Hit(v, x - 46, cy - h / 2, 92, h, id);
        }
    }
    // one line: the model's name, its place in the list muted after it (the own model unlisted: none)
    if (pick >= 0) {
        Com_sprintf(count, sizeof(count), "%d / %d", pick + 1, nm);
    }
    kw = count[0] ? RL_TextW(v, count, countSize, false) + 14 : 0.0f;
    nw = Q_min(RL_TextW(v, name.c_str(), nameSize, true), room - kw);
    RL_Text(v, cx - (nw + kw) / 2, cy, name.c_str(), nameSize, RL_TEXT, true, RL_LEFT, 0, RL_MID, room - kw);
    if (count[0]) {
        RL_Text(v, cx - (nw + kw) / 2 + nw + 14, cy, count, countSize, RL_MUTED, false, RL_LEFT, 0, RL_MID);
    }
    return cycle;
}

// a side's next (dir 1) or previous model previewed (the figure follows)
static void RL_CycleModel(int side, int dir)
{
    const int nm = (int)rl_models[side].size();
    const int p  = rl_wp.pick[side];

    if (nm) {
        rl_wp.pick[side] = p < 0 || p >= nm ? (dir > 0 ? 0 : nm - 1) : (p + dir + nm) % nm;
    }
}

// the models cycled to set (dm_playermodel, dm_playergermanmodel: the userinfo sends them); true: one changed
static bool RL_SetModels(void)
{
    bool changed = false;

    for (int t = 0; t < 2; t++) {
        const int p = rl_wp.pick[t];

        if (p >= 0 && p < (int)rl_models[t].size() && p != rl_wp.own[t]) {
            Cvar_Set(t ? "dm_playergermanmodel" : "dm_playermodel", rl_models[t][p].file.c_str());
            changed = true;
        }
    }
    return changed;
}

/*
================
The weapon page: the in-game block over the game blurred and dimmed (as
the team page and the Esc menu: RL_BlurredGame), the side's emblem,
SELECT YOUR WEAPON over the side and the nation; two tiles a row (rifle
and sniper, SMG and MG, anti-tank and shotgun; Breakthrough's mine
detector a row of its own), each its class in the corner, the nation's
outline, the weapon's name under it, the last pick marked, a banned class
dimmed in its place; the side's model beside it from the knees up, at the
other menus' size (the block as it was there: his head where its header's
top would be)
================
*/

void UIReloadedMenu::DrawWeapon(const rlView_t& v, const rlInfo_t& in)
{
    const int         tab       = rl_wp.tab;
    const int         nation    = RL_PreviewNation(in.target);
    const std::string axisModel = RL_PreviewModel(1); // (the German sniper's)
    const int         n         = in.target >= TG_MOHTT ? 7 : 6;
    const int         rows      = (n + 1) / 2;
    // (the model's slot as wide as at the other menus' size, this far right of the block: his arm clear of it)
    // (figFoot: the footer's height the figure's place is set by, the one before the footer's one line)
    const float       head = RL_BLOCKHEAD, figFoot = 104, modelW = 440 / RL_WSCALE, modelGap = 70;
    float             tw, th, gap, gw;

    RL_Grid(v, &tw, &th, &gap, &gw);
    // the tiles' height on a screen dh high: shorter where the rows don't fit (Breakthrough's four at 900 lines)
    const float tile   = th;
    const auto  tileH  = [&](float dh) { return Q_min(tile, (dh - 80 - head - figFoot - (rows + 1) * gap) / rows); };
    // (the block as it was with a footer footH high: the figure's place is set by it)
    const auto  height = [&](float dh, float footH) { return head + footH + rows * tileH(dh) + (rows + 1) * gap; };
    const float total  = head + rows * (tileH(v.dh) + gap);
    const float wtw    = (gw - gap) / 2; // two a row, as wide as three

    th = tileH(v.dh);
    // the block centred, then 150 units right as far as the model's slot stays
    // on screen: the figure is narrower than his slot and lighter than the
    // grid, so centred on the slot the block reads left of the middle
    const float spare = Q_max(0.0f, (v.dw - (gw + modelGap + modelW)) / 2);
    const float x0 = spare + Q_min(150.0f, spare), y0 = (v.dh - total) / 2;
    const float gy = y0 + head + gap;

    // (the cvars it draws from: the cache draws again when one changes)
    UI_DrawDep(ui_reloaded_nation);
    UI_DrawDep(ui_dm_primary);
    UI_DrawDep(Cvar_Get("dm_playermodel", "", 0));
    UI_DrawDep(Cvar_Get("dm_playergermanmodel", "", 0));
    for (int i = 0; i < WC_NUM; i++) {
        UI_DrawDep(Cvar_Get(rl_classCvar[i], "1", 0));
    }
    if (m_back) {
        // (the figure placed at the other menus' size, as if the block were: his head where its header's top would be)
        const rlView_t    full   = RL_Scaled(v, 1.0f / RL_WSCALE);
        const std::string figure = RL_Figure(RL_PreviewModel(tab));
        const float       cx     = (x0 + gw + modelGap + modelW / 2) * RL_WSCALE;
        const float       headY  = (full.dh - height(full.dh, figFoot)) / 2 - 6;

        // the figure beside, from the knees up (the view's foot on the screen's); his view as wide as an arm's
        // reach, on screen (he stays in its middle)
        if (Q_stricmp(ui_reloaded_figure->string, figure.c_str())) {
            Cvar_Set("ui_reloaded_figure", figure.c_str());
        }
        PlaceFigure(full, "figure", RL_FIGSCALE, RL_FIGMID, cx, headY, (full.dh - headY) / (RL_FIGHEAD - RL_FIGMID + 48.0f * RL_FIGSCALE),
                    2 * Q_min(280.0f, Q_min(cx, full.dw - cx)));
        return;
    }

    RL_BlockHeader(v, x0, y0, gw, tab, "SELECT YOUR WEAPON", va("%s  \xb7  %s", rl_teams[tab].name, rl_nationShown[nation]),
                   RL_TimeLeft(in.gametype));
    // the tiles two a row (a last one alone the whole row); the keys row by row
    for (int i = 0; i < n; i++) {
        const rlWeapon_t  w       = RL_WeaponFor(nation, i, in.target, in.dmflags, axisModel.c_str());
        const std::string outline = std::string(RL_OUTLINES "weapons/") + w.svg + ".svg";
        // (the cgame's cg_weapon_<class>: 0 banned)
        const char       *on      = Cvar_VariableString(rl_classCvar[i]);
        const bool        allowed = !(on[0] == '0' && !on[1]);
        const int         col = i % 2, row = i / 2;
        const float       x = x0 + col * (wtw + gap), y = gy + row * (th + gap), cw = i == n - 1 && !col ? gw : wtw;
        // (the class in the corner, a banned one's refusal in its place; the last pick marked)
        const rlTile_t    t = {allowed ? w.cls : "OFF ON THIS SERVER", w.name, outline.c_str(), 0.0f, tab, !allowed, !allowed,
                               !Q_stricmp(ui_dm_primary->string, rl_classCmd[i])};

        Tile(v, x, y, cw, th, i, t);
        m_order.push_back(allowed ? i : -1);
    }
    if (n % 2) {
        m_order.push_back(m_order.back());
    }
    m_cols = 2;
}

/*
================
The team page, CS:GO's team select in our colours: the game under it
blurred and dimmed, no title. Each side a medallion (a disc in its
colours, no border, its star or cross large in it in a lighter tone, as
CS:GO's emblems; the symbol alone, not the badge on its own disc:
rlTeam_t's mark), its figure standing
full length in front of it (the model previewed; its cycler under him),
its name over it in its colour, its players and bots under that; its
whole half of the screen over the foot's line joins the side (as CS's;
the medallion lighter under the mouse), its cycler's row apart. Between
them the two lists either side of a thin divider, the names alone (a bot's
muted, the player's own brass); the rows 72 high tighten to fit 16 a side,
the rest folded ("+ N more"). No time left (the
weapon page and the Esc menu have it). A line across the foot, SPECTATE
and AUTO SELECT (team games) under it at the right (in the screen's middle
16:9 on a wider one, as the main menu's screens). A side picked: the
models cycled to set, then the side joined (the player's own: its weapon
page), as the stock team menus do (the server pushes the weapon page when
it wants a weapon: fgame's Player::Join_DM_Team). Free-for-all: a side is
the uniform and the weapons' nation; no players, bots or lists, no AUTO
SELECT. Laid out on 1080 units down (ky: 900 under 900 lines), the
medallions narrower where the screen is
================
*/

#define RL_TEDGE   64.0f  // the foot's items' margin from the middle 16:9's edge
#define RL_TMED    510.0f // a medallion across, at most
#define RL_TINNER  187.0f // a medallion's inner edge from the middle
#define RL_TROWMAX 72.0f  // a list's row, at most
#define RL_TROWMIN 34.0f  // at least (16 a side)

enum { ID_TJOIN = 30, ID_TPREV = 32, ID_TNEXT = 34, ID_TAUTO = 36, ID_TSPEC };

static bool RL_IsBot(int client)
{
    const rlScore_t *r = RL_Score(client);

    return r && !Q_stricmp(r->ping, "bot");
}

void UIReloadedMenu::DrawTeam(const rlView_t& v, const rlInfo_t& in)
{
    const bool     ffa     = in.gametype <= GT_FFA;
    const int      team    = RL_OwnTeam();
    const float    ky = v.dh / 1080.0f, mid = v.dw / 2;
    const float    d    = Q_min(RL_TMED * ky, mid - RL_TINNER - 24);
    const float    medY = 603 * ky, headY = 296 * ky, feetY = 910 * ky, lineY = 985 * ky;
    const float    cx[2] = {mid - RL_TINNER - d / 2, mid + RL_TINNER + d / 2};

    // (the cvars it draws from: the cache draws again when one changes)
    UI_DrawDep(Cvar_Get("dm_playermodel", "", 0));
    UI_DrawDep(Cvar_Get("dm_playergermanmodel", "", 0));
    if (m_back) {
        // each side's medallion (its disc and emblem lighter under the mouse) and its figure in front
        for (int t = 0; t < 2; t++) {
            const rlTeam_t&   T      = rl_teams[t];
            const bool        hot    = Hot(ID_TJOIN + t);
            const std::string figure = RL_Figure(RL_PreviewModel(t));

            RL_Disc(v, cx[t], medY, d, RL_T(hot ? T.base : T.deep, 235));
            // (as strong as CS:GO's: about 65 levels lighter than the disc, under the mouse 100)
            RL_Outline(v, T.mark, cx[t], medY, d * 0.8f, d * 0.8f, RL_Rgb(255, 255, 255, hot ? 120 : 74));
            if (Q_stricmp(ui_reloaded_sides[t]->string, figure.c_str())) {
                Cvar_Set(ui_reloaded_sides[t]->name, figure.c_str());
            }
            PlaceFigure(v, t ? "axis" : "allies", RL_TFIGSCALE, RL_TFIGMID, cx[t], headY, (feetY - headY) / RL_FIGHEAD, d);
        }
        return;
    }

    // each side: its name in its colour over its medallion, its players and bots under it (team games)
    for (int t = 0; t < 2; t++) {
        const rlTeam_t&                T    = rl_teams[t];
        const std::vector<rlPlayer_t>& list = t ? in.axis : in.allies;
        const bool                     hot  = Hot(ID_TJOIN + t);
        int                            bots = 0;

        for (const rlPlayer_t& p : list) {
            bots += RL_IsBot(p.client);
        }
        const int   humans = (int)list.size() - bots;
        std::string caption = va("%d Player%s", humans, humans == 1 ? "" : "s");

        if (bots) {
            caption += va("  \xb7  %d bot%s", bots, bots == 1 ? "" : "s");
        }
        RL_Text(v, cx[t], 239 * ky, T.name, RL_H3, RL_T(hot ? T.pale : T.light), true, RL_CENTER, 2.4f, RL_MID);
        if (!ffa) {
            RL_Text(v, cx[t], 274 * ky, caption.c_str(), RL_S1, RL_Rgb(200, 196, 186), false, RL_CENTER, 0.6f, RL_MID);
        }
        // (its whole half over the foot's line, the divider between)
        Hit(v, t ? mid : 0, 0, t ? v.dw - mid : mid, lineY, ID_TJOIN + t);
    }

    // the divider; either side of it (team games) the lists, the same rows both sides (72 high, tighter to fit, the
    // rest folded)
    {
        const float top = 298 * ky, bottom = medY + d / 2, inset = 34;
        const int   most = (int)Q_max(in.allies.size(), in.axis.size());
        const float pitch = Q_max(RL_TROWMIN * ky, Q_min(RL_TROWMAX * ky, most ? (bottom - top) / most : RL_TROWMAX * ky));
        const int   fit = (int)((bottom - top) / pitch);

        RL_BoxPx(RL_P(v, mid), RL_P(v, top), RL_P(v, mid) + 1, RL_P(v, bottom), RL_Rgb(255, 255, 255, 60));
        for (int t = 0; !ffa && t < 2; t++) {
            const std::vector<rlPlayer_t>& list = t ? in.axis : in.allies;
            const int                      n = (int)list.size(), anchor = t ? RL_LEFT : RL_RIGHT;
            const float                    nx = mid + (t ? inset : -inset);

            for (int i = 0; i < n && i < fit; i++) {
                const float y = top + (i + 0.5f) * pitch;

                if (i == fit - 1 && n > fit) {
                    RL_Text(v, nx, y, va("+ %d more", n - i), RL_S1, RL_MUTED, false, anchor, 0.6f, RL_MID);
                    break;
                }
                // (a name as far as the figure's arm at most: three tenths of the medallion in)
                RL_Text(v, nx, y, RL_Ellipsize(v, list[i].name, RL_S1, false, RL_TINNER + d * 0.3f - inset).c_str(), RL_S1,
                        list[i].client == in.self ? RL_BRASS : RL_IsBot(list[i].client) ? RL_MUTED : RL_Rgb(214, 210, 200), false, anchor, 0.6f,
                        RL_MID);
            }
        }
    }

    // each side's model cycler under its figure
    bool cycles[2];

    for (int t = 0; t < 2; t++) {
        // (its row no side's: a click that misses a chevron joins nothing)
        Hit(v, cx[t] - d / 2, 944 * ky - 24, d, 48, -1);
        cycles[t] = ModelCycler(v, cx[t], 944 * ky, d, 48, t, ID_TPREV + t, RL_S1, 18);
    }

    // the foot: a line across, SPECTATE and AUTO SELECT (team games) at its right, an icon before each
    RL_BoxPx(0, RL_P(v, lineY), uid.vidWidth, RL_P(v, lineY) + 1, RL_Rgb(255, 255, 255, 40));
    {
        const float y = 1035 * ky;
        float       right = (v.dw + Q_min(v.dw, 16.0f / 9.0f * v.dh)) / 2 - RL_TEDGE;
        const auto  item  = [&](const char *glyph, const char *label, int id, bool off) {
            const bool  hot = !off && Hot(id);
            const float lw = RL_TextW(v, label, 18, true, 2.4f), x = right - lw - 12 - 26;
            const rlColor_t c = off ? RL_FAINT : hot ? RL_BRASS : RL_TEXT;

            RL_Outline(v, glyph, x + 13, y, 26, 26, c);
            RL_Text(v, right, y, label, 18, c, true, RL_RIGHT, 2.4f, RL_MID);
            if (!off) {
                Hit(v, x - 12, y - 24, right - x + 24, 48, id);
            }
            right = x - 40;
        };

        if (!ffa) {
            item(RL_OUTLINES "glyphs/auto.svg", "AUTO SELECT", ID_TAUTO, false);
        }
        item(RL_OUTLINES "glyphs/camera.svg", "SPECTATE", ID_TSPEC, team == TEAM_SPECTATOR);
    }

    // the keys, four a row: the medallions; the cyclers' chevrons; the foot's items, at the right (AUTO SELECT last)
    {
        const int spec        = team == TEAM_SPECTATOR ? -1 : ID_TSPEC;
        const int order[3][4] = {
            {ID_TJOIN,                  ID_TJOIN,                  ID_TJOIN + 1,                  ID_TJOIN + 1                 },
            {cycles[0] ? ID_TPREV : -1, cycles[0] ? ID_TNEXT : -1, cycles[1] ? ID_TPREV + 1 : -1, cycles[1] ? ID_TNEXT + 1 : -1},
            {-1,                        -1,                        ffa ? -1 : spec,               ffa ? spec : ID_TAUTO        },
        };

        m_order.insert(m_order.end(), &order[0][0], &order[0][0] + 12);
    }
    m_cols = 4;
}

/*
================
The Esc menu: the in-game block over the game, blurred (the renderer's
"*frameblur", made where it is drawn: nothing while the menu is closed)
and dimmed. Its header the map, the mode and the players, the time left
(a mission's: the level, the mission and the difficulty); tiles two a row
(a mission's three), a row of buttons under them, the ways out, nearest on
the left; no RESUME (Esc closes it). Multiplayer: TEAM, WEAPON (the pick
now: its outline), OPTIONS, SPECTATE (off while spectating); MAIN MENU,
DISCONNECT, QUIT GAME. Spearhead's and Breakthrough's: CALL A VOTE after
WEAPON (a vote running in its corner; off where the server allows none;
Allied Assault has no votes) and DISCONNECT a tile, after SPECTATE; MAIN
MENU, QUIT GAME. A mission's: SAVE, LOAD (Campaign's saved games),
OPTIONS; MAIN MENU, LEAVE MISSION, QUIT GAME. OPTIONS and CALL A VOTE show
their page over the game, the block hidden under it
(ui/reloaded_options.urc; BACK and Esc back to it); DISCONNECT (LEAVE
MISSION) and QUIT GAME ask first, the main menu's confirmation over it
(CANCEL and Esc back to it)
================
*/

enum { ID_MAINMENU, ID_WEAPON, ID_OPTIONS, ID_SPECTATOR, ID_DISCONNECT, ID_QUIT, ID_SAVE, ID_LOAD, ID_CONTINUE, ID_VOTE, ID_TEAM };

void UIReloadedMenu::DrawEsc(const rlView_t& v, const rlInfo_t& in)
{
    const bool sp    = in.gametype == GT_SINGLE_PLAYER;
    const bool votes = !sp && in.target >= TG_MOHTA;
    const int  team  = RL_OwnTeam();
    const int  side  = team == TEAM_ALLIES ? 0 : team == TEAM_AXIS ? 1 : -1;
    float      tw, th, gap, gw;
    // the tiles: an item, its tile (its outline's file kept here); the buttons: an item, its name
    struct {
        int         id;
        rlTile_t    t;
        std::string outline;
    } tiles[6];
    struct {
        int         id;
        const char *name;
    } buttons[3];
    int        n = 0, nb = 0;
    const auto tile = [&](int id, const char *label, const char *name, const std::string& outline, bool off, bool warn) {
        tiles[n].id      = id;
        tiles[n].t       = {label, name, NULL, 0.0f, -1, off, warn, false};
        tiles[n].outline = outline;
        n++;
    };
    const auto button = [&](int id, const char *name) {
        buttons[nb].id   = id;
        buttons[nb].name = name;
        nb++;
    };

    if (m_back) {
        return;
    }
    // (Options or CALL A VOTE's page over it: the block hidden, the game blurred alone)
    if (RL_OverPage() >= 0) {
        return;
    }
    // (the cvars it draws from: the cache draws again when one changes; cg_allowvote follows the serverinfo)
    UI_DrawDep(ui_dm_primary);

    if (sp) {
        tile(ID_SAVE, "", "SAVE", RL_OUTLINES "glyphs/save.svg", false, false);
        tile(ID_LOAD, "", "LOAD", RL_OUTLINES "glyphs/load.svg", false, false);
        tile(ID_OPTIONS, "", "OPTIONS", RL_OUTLINES "glyphs/options.svg", false, false);
        button(ID_MAINMENU, "MAIN MENU");
        button(ID_DISCONNECT, "LEAVE MISSION");
    } else {
        // the weapon now: the class last picked, the nation of the side's model (a spectator's the last weapon page's)
        const int  nation  = side >= 0 ? RL_ModelNation(side, RL_OwnModel(side).c_str(), in.target) : RL_Nation();
        const bool allowed = Cvar_VariableIntegerValue("cg_allowvote") != 0;
        int        wc      = -1;

        for (int i = 0; i < WC_NUM; i++) {
            if (!Q_stricmp(ui_dm_primary->string, rl_classCmd[i])) {
                wc = i;
            }
        }
        const rlWeapon_t w = RL_WeaponFor(nation, wc >= 0 ? wc : WC_SMG, in.target, in.dmflags, RL_OwnModel(1).c_str());

        tile(ID_TEAM, "", "TEAM", "", false, false);
        tile(ID_WEAPON, "", "WEAPON", std::string(RL_OUTLINES "weapons/") + w.svg + ".svg", false, false);
        if (votes) {
            tile(ID_VOTE, !allowed ? "OFF ON THIS SERVER" : atoi(CL_ConfigString(CS_VOTE_TIME)) ? "VOTE RUNNING" : "", "CALL A VOTE",
                 RL_OUTLINES "glyphs/vote.svg", !allowed, !allowed);
        }
        tile(ID_OPTIONS, "", "OPTIONS", RL_OUTLINES "glyphs/options.svg", false, false);
        tile(ID_SPECTATOR, team == TEAM_SPECTATOR ? "SPECTATING" : "", "SPECTATE", RL_OUTLINES "glyphs/spectate.svg", team == TEAM_SPECTATOR,
             false);
        button(ID_MAINMENU, "MAIN MENU");
        if (votes) {
            tile(ID_DISCONNECT, "", "DISCONNECT", RL_OUTLINES "glyphs/disconnect.svg", false, false);
        } else {
            button(ID_DISCONNECT, "DISCONNECT");
        }
    }
    button(ID_QUIT, "QUIT GAME");

    RL_Grid(v, &tw, &th, &gap, &gw);
    const int   across = sp ? 3 : 2, rows = n / across;
    const float sw = (gw - (across - 1) * gap) / across, bw = (gw - (nb - 1) * gap) / nb;
    const float total = RL_BLOCKHEAD + gap + rows * (th + gap) + RL_BLOCKBUTTON;
    const float x0 = (v.dw - gw) / 2, y0 = (v.dh - total) / 2, gy = y0 + RL_BLOCKHEAD + gap, by = gy + rows * (th + gap);

    if (sp) {
        // (the mission's line, its difficulty in it)
        const char *level = CL_ConfigString(CS_MESSAGE);

        RL_BlockHeader(v, x0, y0, gw, -1, level[0] ? level : in.map, RL_MissionLine(in.map).c_str(), "");
    } else {
        // (bots take slots past sv_maxclients, which the client isn't told: then no limit shown)
        const std::string players = in.connected <= in.maxClients ? va("%d / %d PLAYERS", in.connected, in.maxClients)
                                                                  : va("%d PLAYERS", in.connected);

        RL_BlockHeader(v, x0, y0, gw, side, RL_MapName(in.map), (std::string(RL_ModeName(in.gametype)) + "  \xb7  " + players).c_str(),
                       RL_TimeLeft(in.gametype));
    }
    // the tiles (TEAM's picture both emblems, the side's over the other; the others' outlines the glyphs' size, twice as
    // wide as they are high); the keys row by row, six places a row
    for (int i = 0; i < n; i++) {
        const float x = x0 + (i % across) * (sw + gap), y = gy + (i / across) * (th + gap);

        if (!tiles[i].outline.empty()) {
            tiles[i].t.outline = tiles[i].outline.c_str();
            tiles[i].t.picW    = th * 0.38f * 2;
        }
        Tile(v, x, y, sw, th, tiles[i].id, tiles[i].t);
        if (tiles[i].id == ID_TEAM) {
            const float d = th * 0.3f;

            for (int t = 0; t < 2; t++) {
                const int e = side == 0 ? 1 - t : t; // (the side's last: over the other)

                RL_TeamIcon(v, e, x + sw / 2 + (e ? 0.36f : -0.36f) * d, y + th * RL_TILEPIC, d);
            }
        }
        m_order.insert(m_order.end(), 6 / across, tiles[i].t.off ? -1 : tiles[i].id);
    }
    // the buttons, the row's ends straight on the block's edges, their names the tiles' size
    for (int i = 0; i < nb; i++) {
        const int edges = i == 0 ? RL_SL_RIGHT : i == nb - 1 ? RL_SL_LEFT : RL_SL_BOTH;

        RL_Button(this, v, x0 + i * (bw + gap), by, bw, RL_BLOCKBUTTON, buttons[i].name, false, buttons[i].id, false, edges, RL_S1);
        m_order.insert(m_order.end(), 6 / nb, buttons[i].id);
    }
    m_cols = 6;
}

/*
================
The end of a mission's level (single player), shown for the statistics
screens the cgame shows at the intermission (StatsScreen_Success and
_Failed; Spearhead's and Breakthrough's mission_success_N and
mission_failed_N): the stock screen's painting (Spearhead's and
Breakthrough's: the level's load screen's, theirs being black or
letterboxed), unstretched, full height, black beside it (not the photos
Spearhead's fade in over it), dimmed as the Esc menu dims the game; on
it a column as wide as the grid: the level's name, the mission and the difficulty, the outcome; the stock screen's numbers
(the ui_* cvars of the stats the cgame asks for: CG_ParseStats); the
weapon most hits came from and where they landed; the medal won, if one
was; MAIN MENU and CONTINUE (TRY AGAIN when failed), which sends the fire
the game waits for (not taken in its first 4 s: Player's intermission).
Pushed, not just shown, so that its buttons take the mouse and the keys
(UI_Menus_End). The stock screens' sounds as their labels play them:
Spearhead's poem and its music, Breakthrough's music
================
*/

#define RL_ENDWAIT 4000 // what the game waits before it takes the fire

static struct {
    Menu *stock;      // the stock screen it is shown for
    bool  ok;         // a success
    int   mission;    // Spearhead's and Breakthrough's number, 0 Allied Assault's
    int   at, drawn;  // when it was pushed, last drawn
    int   sound;      // the music: 0 not begun, 1 held, 2 raised
} rl_end;

// the medals a level can award: the stock medal cases' (ui/medals.urc) cvar
// and picture, the name on its sign
static const struct {
    int         game;
    const char *cvar, *pic, *name;
} rl_medals[] = {
    {TG_MOH,   "g_medal0",    "armycommendation_med",                 "Army Commendation Medal"        },
    {TG_MOH,   "g_medal1",    "distinguishedservice_med",             "Distinguished Service Medal"    },
    {TG_MOH,   "g_medal2",    "legionmerit_med",                      "The Legion of Merit"            },
    {TG_MOH,   "g_medal3",    "goodconduct_med",                      "The Good Conduct Medal"         },
    {TG_MOH,   "g_medal4",    "norwegiancross",                       "Norwegian War Cross With Sword" },
    {TG_MOH,   "g_medal5",    "americanmedal",                        "American Campaign Medal"        },
    {TG_MOH,   "g_eogmedal0", "distinguishedcross_med",               "Distinguished Service Cross"    },
    {TG_MOH,   "g_eogmedal1", "silverstar_med",                       "Silver Star"                    },
    {TG_MOH,   "g_eogmedal2", "bronzestar_med",                       "Bronze Star"                    },
    {TG_MOHTA, "g_medal0",    "distinguishedcross_med",               "Distinguished Service Cross"    },
    {TG_MOHTA, "g_medal1",    "silverstar_med",                       "Silver Star"                    },
    {TG_MOHTA, "g_medal2",    "bronzestar_med",                       "Bronze Star"                    },
    {TG_MOHTA, "g_medal3",    "textures/mohmenu/frangermstar_med",    "The France And Germany Star"    },
    {TG_MOHTA, "g_medal4",    "textures/mohmenu/croixdeguerre_med",   "Belgian Croix De Guerre"        },
    {TG_MOHTA, "g_medal5",    "textures/mohmenu/captureofberlin_med", "Medal For The Capture Of Berlin"},
    {TG_MOHTT, "g_medalbt0",  "distinguishedcross_med",               "Distinguished Service Cross"    },
    {TG_MOHTT, "g_medalbt1",  "silverstar_med",                       "Silver Star"                    },
    {TG_MOHTT, "g_medalbt2",  "bronzestar_med",                       "Bronze Star"                    },
    {TG_MOHTT, "g_medalbt3",  "africastar_med",                       "Africa Star"                    },
    {TG_MOHTT, "g_medalbt4",  "distinguishedflyingcross_med",         "Distinguished Flying Cross"     },
    {TG_MOHTT, "g_medalbt5",  "airmedal_med",                         "Air Medal"                      },
};

qboolean UI_Menus_End(const char *name, Menu *m, qboolean show)
{
    // (the menu found for the stock name: UI_Menus_Alias's)
    if (Q_stricmp(m->m_name.c_str(), "reloaded_end")) {
        return qfalse;
    }
    if (!show) {
        if (menuManager.CurrentMenu() == m) {
            menuManager.PopMenu(qfalse);
            UI_FocusMenuIfExists();
        }
        return qtrue;
    }
    // (shown each frame of the intermission: pushed once, not over a menu opened from it)
    if (m->isVisible() || menuManager.CurrentMenu()) {
        return qtrue;
    }
    // (taken down by Esc a moment ago: its wait and its sounds go on)
    if (cls.realtime - rl_end.drawn > 1000) {
        UIWidget *c;

        rl_end.stock   = menuManager.FindMenuNamed(name);
        rl_end.ok      = !Q_stricmp(name, "StatsScreen_Success") || !Q_stricmpn(name, "mission_success_", 16);
        rl_end.mission = Q_stricmpn(name, "mission_", 8) ? 0 : atoi(strrchr(name, '_') + 1);
        rl_end.at      = cls.realtime;
        rl_end.sound   = 0;
        // (a stock menu's widgets load when it is first shown)
        c = rl_end.stock ? rl_end.stock->GetContainerWidget() : NULL;
        if (c && c->isSubclassOf(UIWidgetContainer) && static_cast<UIWidgetContainer *>(c)->m_layout) {
            static_cast<UIWidgetContainer *>(c)->m_layout->ForceLoad();
        }
    }
    UI_PushMenu("reloaded_end");
    return qtrue;
}

// the stock screen's sounds, as its labels play them: 2 s on, Spearhead's
// poem (the game's sounds stopped) and the music at 0.35, held (by the
// mission) then raised to full over 2 s; Breakthrough's music so
static void RL_EndSounds(void)
{
    static const float hold[3] = {120, 70, 77};
    const int          t       = cls.realtime - rl_end.at - 2000;
    const bool         sh      = com_target_game->integer == TG_MOHTA;

    if (!rl_end.ok || rl_end.mission < 1 || rl_end.mission > 3 || t < 0 || rl_end.sound == 2) {
        return;
    }
    if (!rl_end.sound) {
        if (sh) {
            uii.Snd_StopAllSound();
            uii.Snd_FadeSound(0);
            uii.Snd_PlaySoundDialog(va("sound/menu/mission%dpoem.mp3", rl_end.mission));
        }
        Cbuf_AddText(va("tmstartloop sound/music/mus_stat_%c%d.mp3\ntmvolume 0.35\n", sh ? 't' : 'e', rl_end.mission));
        rl_end.sound = 1;
    } else if (t > hold[rl_end.mission - 1] * 1000) {
        const float k = Q_min(1.0f, (t - hold[rl_end.mission - 1] * 1000) / 2000.0f);

        Cbuf_AddText(va("tmvolume %4.2f\n", 0.35f + 0.65f * k));
        rl_end.sound = k < 1.0f ? 1 : 2;
    }
}

void UIReloadedMenu::DrawEnd(const rlView_t& v, const rlInfo_t& in)
{
    static const char *const hitNames[5] = {"HEAD", "TORSO", "ARMS", "GROIN", "LEGS"};
    const float hits[5] = {Cvar_VariableValue("ui_HeadShots"), Cvar_VariableValue("ui_TorsoShots"),
                           Cvar_VariableValue("ui_LeftArmShots") + Cvar_VariableValue("ui_RightArmShots"), Cvar_VariableValue("ui_GroinShots"),
                           Cvar_VariableValue("ui_LeftLegShots") + Cvar_VariableValue("ui_RightLegShots")};
    const std::string numbers[6][2] = {
        {va("%d", Cvar_VariableIntegerValue("ui_NumEnemysKilled")), "ENEMIES KILLED" },
        {va("%d%%", (int)(Cvar_VariableValue("ui_Accuracy") + 0.5f)), "ACCURACY"       },
        {va("%d", Cvar_VariableIntegerValue("ui_NumComplete")), "OBJECTIVES DONE"},
        {va("%d", Cvar_VariableIntegerValue("ui_NumShotsFired")), "SHOTS FIRED"    },
        {va("%d", Cvar_VariableIntegerValue("ui_NumHits")), "SHOTS HIT"      },
        {va("%d", Cvar_VariableIntegerValue("ui_NumHitsTaken")), "HITS TAKEN"     },
    };
    const std::string weapon(Cvar_VariableString("ui_PreferredWeapon"));
    // (copied: va's buffers are reused while it draws)
    const char       *found = UI_CompHud_WeaponOutline(weapon.c_str());
    const std::string outline(found ? found : "");
    const char       *level   = CL_ConfigString(CS_MESSAGE);
    const float       wait    = (cls.realtime - rl_end.at) / (float)RL_ENDWAIT;
    const float       lw = v.dh * 4 / 3, lx = (v.dw - lw) / 2;
    const float       th = 112, mh = 76, bh = 48, head = 104;
    int               medal = -1;
    float             tw, wh, gap, gw; // (the grid; wh its tiles' height)

    // the medal won: the first whose cvar the level set (as the game tells, g_gotmedal: ui_gotmedal)
    for (int i = 0; medal < 0 && i < (int)ARRAY_LEN(rl_medals) && Cvar_VariableIntegerValue("ui_gotmedal"); i++) {
        const cvar_t *c = rl_medals[i].game == Q_min(in.target, TG_MOHTT) ? Cvar_FindVar(rl_medals[i].cvar) : NULL;

        if (c && c->modificationCount > 1) {
            medal = i;
        }
    }
    RL_Grid(v, &tw, &wh, &gap, &gw);
    const float x0 = (v.dw - gw) / 2;
    float       y  = (v.dh - (head + gap + 2 * th + 2 * gap + wh + (medal < 0 ? 0 : gap + mh) + 22 + bh)) / 2;
    float       aspect   = 1;
    qhandle_t   painting = 0; // (Spearhead's and Breakthrough's: the level's)

    if (!rl_bakeOnly) {
        rl_end.drawn = cls.realtime;
        RL_EndSounds();
        painting = RL_LevelPainting(in.map, &aspect);
    }
    RL_Box(v, 0, 0, v.dw, v.dh, RL_Rgb(0, 0, 0));
    if (painting > 0) {
        // (as wide as its shape gives, its sides cut on a narrower screen)
        const float pw = Q_min(v.dh * aspect, v.dw), cut = (1.0f - pw / (v.dh * aspect)) / 2;

        RL_SetColor(RL_Rgb(255, 255, 255));
        uii.Rend_DrawPicStretched(RL_P(v, (v.dw - pw) / 2), 0, RL_P(v, (v.dw + pw) / 2) - RL_P(v, (v.dw - pw) / 2), RL_P(v, v.dh), cut, 0,
                                  1.0f - cut, 1, painting);
    } else {
        RL_StockPictures(rl_end.stock, RL_P(v, lx), 0, RL_P(v, lx + lw), RL_P(v, v.dh), true);
    }
    RL_Box(v, 0, 0, v.dw, v.dh, RL_Rgb(0, 0, 0, 120));
    // the header: the level, the mission; the outcome a tag the buttons' height and
    // shape (CONTINUE's), as far in from the panel's top, bottom and right as the title from its left
    {
        const char *tag = rl_end.ok ? "SUCCESS" : "FAILED";
        const float cw  = RL_TextW(v, tag, 18, true, 2) + 56;

        RL_HeaderPanel(v, x0, y, gw, head, level[0] ? level : in.map, RL_H3, RL_MissionLine(in.map).c_str(), NULL, 1.0f,
                       gw - 56 - cw - 16);
        RL_Box(v, x0 + gw - 28 - cw, y + (head - bh) / 2, cw, bh, rl_end.ok ? RL_BRASS : RL_Rgb(214, 104, 88));
        RL_Text(v, x0 + gw - 28 - cw / 2, y + head / 2, tag, 18, RL_INK, true, RL_CENTER, 2, RL_MID);
    }
    y += head + gap;
    // the numbers, three a row
    for (int k = 0; k < 6; k++) {
        const float x = x0 + (k % 3) * (tw + gap), ty = y + (k / 3) * (th + gap);

        RL_Round(v, x, ty, tw, th, 4, RL_Rgb(14, 16, 18, 226));
        RL_Text(v, x + tw / 2, ty + th / 2 - 12, numbers[k][0].c_str(), 44, RL_TEXT, true, RL_CENTER, 0, RL_MID);
        RL_Text(v, x + tw / 2, ty + th - 22, numbers[k][1].c_str(), RL_S2, RL_MUTED, true, RL_CENTER, 1.6f, RL_MID);
    }
    y += 2 * th + 2 * gap;
    // the weapon most hits came from (none without a hit), where they landed
    {
        const float hx = x0 + tw + gap, hw = 2 * tw + gap, top = y + 50, rh = (wh - 66) / 5;
        const float bx0 = hx + 96, bx1 = hx + hw - 76;

        RL_Round(v, x0, y, tw, wh, 4, RL_Rgb(14, 16, 18, 226));
        if (!outline.empty()) {
            RL_Outline(v, outline.c_str(), x0 + tw / 2, y + wh * 0.36f, tw * 0.74f, wh * 0.34f, RL_Rgb(200, 196, 186));
        }
        RL_Text(v, x0 + tw / 2, y + wh - 52, Q_stricmp(weapon.c_str(), "none") ? RL_Upper(weapon.c_str()).c_str() : "\x97", RL_S1, RL_TEXT, true,
                RL_CENTER, 1.6f, RL_MID, tw - 20);
        RL_Text(v, x0 + tw / 2, y + wh - 22, "PREFERRED WEAPON", RL_S2, RL_MUTED, true, RL_CENTER, 1.6f, RL_MID);
        RL_Round(v, hx, y, hw, wh, 4, RL_Rgb(14, 16, 18, 226));
        RL_Text(v, hx + 20, y + 24, "WHERE YOUR HITS LANDED", RL_S2, RL_MUTED, true, RL_LEFT, 1.6f, RL_MID);
        for (int k = 0; k < 5; k++) {
            const float cy = top + rh * (k + 0.5f), f = Q_max(0.0f, Q_min(hits[k], 100.0f)) / 100;

            RL_Text(v, hx + 20, cy, hitNames[k], 15, RL_Rgb(200, 196, 186), true, RL_LEFT, 1.6f, RL_MID);
            RL_Box(v, bx0, cy - 2, bx1 - bx0, 4, RL_Rgb(255, 255, 255, 30));
            RL_Box(v, bx0, cy - 2, (bx1 - bx0) * f, 4, RL_BRASS);
            RL_Text(v, hx + hw - 20, cy, va("%d%%", (int)(hits[k] + 0.5f)), 17, RL_TEXT, true, RL_RIGHT, 0, RL_MID);
        }
    }
    y += wh;
    // the medal won: its picture, its name
    if (medal >= 0) {
        const qhandle_t pic = re.RegisterShaderNoMip(rl_medals[medal].pic);
        const float     ph  = mh - 20;
        const float     pw  = pic ? ph * uii.Rend_GetShaderWidth(pic) / Q_max(1, uii.Rend_GetShaderHeight(pic)) : 0.0f;

        y += gap;
        RL_Round(v, x0, y, gw, mh, 4, RL_Rgb(14, 16, 18, 226));
        if (pic && !rl_bakeOnly) {
            RL_SetColor(RL_Rgb(255, 255, 255));
            uii.Rend_DrawPicStretched(RL_P(v, x0 + 14), RL_P(v, y + 10), RL_P(v, x0 + 14 + pw) - RL_P(v, x0 + 14), RL_P(v, y + 10 + ph) - RL_P(v, y + 10),
                                      0, 0, 1, 1, pic);
        }
        RL_RoundFrame(v, x0 + 14, y + 10, pw, ph, 0, 1, RL_Rgb(255, 255, 255, 40));
        RL_Text(v, x0 + 30 + pw, y + mh / 2 - 12, "MEDAL AWARDED", RL_S2, RL_BRASS, true, RL_LEFT, 2.6f, RL_MID);
        RL_Text(v, x0 + 30 + pw, y + mh / 2 + 13, rl_medals[medal].name, RL_S1, RL_TEXT, true, RL_LEFT, 0, RL_MID);
        y += mh;
    }
    y += 22;
    // MAIN MENU, CONTINUE (off, a brass bar filling under it, while the game waits)
    {
        const float cx = x0 + tw + gap, cw = 2 * tw + gap;

        RL_Button(this, v, x0, y, tw, bh, "MAIN MENU", false, ID_MAINMENU);
        RL_Button(this, v, cx, y, cw, bh, rl_end.ok ? "CONTINUE" : "TRY AGAIN", true, ID_CONTINUE, wait < 1.0f);
        if (wait < 1.0f) {
            RL_Box(v, cx, y + bh - 4, cw * wait, 4, RL_BRASS);
        }
        if (!rl_end.ok) {
            RL_Text(v, x0 + gw, y + bh + 24, *Cvar_VariableString("g_lastsave") ? "TRY AGAIN loads your last save." : "TRY AGAIN starts the level again.",
                    15, RL_MUTED, false, RL_RIGHT, 0, RL_MID);
        }
    }
    m_order.push_back(ID_MAINMENU);
    m_order.push_back(ID_CONTINUE);
    m_cols = 2;
}

/*
================
Choose: what an item does (the stock menus' commands)
================
*/
void UIReloadedMenu::Choose(int id)
{
    const char *cmd = NULL;
    std::string sent;

    switch (m_screen) {
    case SCR_WEAPON:
        if (id >= 0 && id < WC_NUM) {
            // the weapon sent
            sent = va("popmenu 0\nprimarydmweapon %s\n", rl_classCmd[id]);
            Cvar_Set("ui_dm_primary", rl_classCmd[id]);
            cmd = sent.c_str();
        }
        break;
    case SCR_TEAM:
        if (id >= ID_TPREV && id < ID_TNEXT + 2) {
            // a side's next or previous model previewed (its figure follows)
            RL_CycleModel((id - ID_TPREV) % 2, id >= ID_TNEXT ? 1 : -1);
        } else if (id == ID_TJOIN || id == ID_TJOIN + 1 || id == ID_TAUTO) {
            // the models cycled to set (the userinfo they are in sent first: CL_CheckUserinfo, a frame on), then the
            // side joined; the player's own: its weapon page, in the team page's place (UI_Menus_Replacing)
            const int  team   = RL_OwnTeam();
            const bool models = RL_SetModels();

            if (id != ID_TAUTO && team == (id == ID_TJOIN ? TEAM_ALLIES : TEAM_AXIS)) {
                sent = models ? "wait 50\n" : "";
                sent += com_target_game->integer >= TG_MOHTA ? "pickweapon\n" : "pushmenu_weaponselect\n";
            } else {
                sent = models ? "popmenu 0\nwait 50\n" : "popmenu 0\n";
                sent += id == ID_TAUTO ? "auto_join_team\n" : id == ID_TJOIN ? "join_team allies\n" : "join_team axis\n";
            }
            cmd = sent.c_str();
        } else if (id == ID_TSPEC) {
            cmd = "popmenu 0\nspectator\n";
        }
        break;
    case SCR_ESC:
        switch (id) {
        case ID_TEAM:
            // the team page in its place (UI_Menus_Replacing; the cgame's push: the game type's team menu)
            cmd = "pushmenu_teamselect\n";
            break;
        case ID_WEAPON:
            // the weapon page in its place (UI_Menus_Replacing), Spearhead's and Breakthrough's when the server sends it
            // (up till then)
            cmd = com_target_game->integer >= TG_MOHTA ? "pickweapon\n" : "pushmenu_weaponselect\n";
            break;
        case ID_QUIT:
            // (asked first: the main menu's confirmation over it)
            RL_EscConfirm(true, -1);
            break;
        case ID_OPTIONS:
        case ID_VOTE:
            // Options or the vote's page over it (BACK and Esc back to it)
            RL_OverShow(id == ID_VOTE ? RL_OVER_VOTE : RL_OVER_OPTIONS);
            break;
        case ID_SPECTATOR:
            cmd = "popmenu 0;wait 250;spectator\n";
            break;
        case ID_DISCONNECT:
            // (asked first; then the main menu: a mission left on Campaign, a match on Multiplayer)
            RL_EscConfirm(false, RL_Gametype() == GT_SINGLE_PLAYER ? RL_SHOW_MISSIONS : RL_SHOW_PLAY);
            break;
        case ID_MAINMENU:
            if (RL_Gametype() == GT_SINGLE_PLAYER) {
                RL_MainShow(RL_SHOW_MISSIONS);
            }
            // (in its place: UI_Menus_Replacing)
            cmd = "pushmenu main\n";
            break;
        case ID_SAVE:
            // (back in the mission: the shot taken of it, not of the menu)
            cmd = "popmenu 0;savegame\n";
            break;
        case ID_LOAD:
            // Campaign's saved games (in its place: UI_Menus_Replacing)
            RL_MainShow(RL_SHOW_SAVES);
            cmd = "pushmenu main\n";
            break;
        }
        break;
    case SCR_SCOREBOARD:
        if (id == ID_SBRANK) {
            rl_sbSort.col = -1;
        } else if (id >= ID_SBSORT && id < ID_SBSORT + SBC_NUM) {
            // a column its own way first, again the other way, a third time the server's order
            const int col = id - ID_SBSORT;

            if (rl_sbSort.col != col) {
                rl_sbSort.col  = col;
                rl_sbSort.flip = false;
            } else if (!rl_sbSort.flip) {
                rl_sbSort.flip = true;
            } else {
                rl_sbSort.col = -1;
            }
        }
        break;
    case SCR_END:
        if (id == ID_MAINMENU) {
            // (over it: it is there again when the main menu closes)
            RL_MainShow(RL_SHOW_MISSIONS);
            cmd = "pushmenu main\n";
        } else if (id == ID_CONTINUE && cls.realtime - rl_end.at >= RL_ENDWAIT) {
            // the fire the game waits for (down and up at once: still a press in the next command)
            cmd = "+attackprimary\n-attackprimary\n";
        }
        break;
    }
    if (cmd) {
        Cbuf_AddText(cmd);
    }
}

/*
================
The scoreboard: CS2's. One panel: the mode and the map over the server's
name, the time left; the columns' names (the ping's as bars); a section a
team, Allies over Axis, its badge at the left (the team's emblem faded
under its score, its name, how many are alive) beside its rows (ping,
name, time, kills, deaths, K/D; from round-based on the stock
board's kills and total), the last column a little lighter, the player's
own row in the accent; the spectators under them. Rows from the player
configstrings, filled from the latest "scores" ("\x96" where it has no
row). The rows touch (every other one a little lighter); they tighten
from 28 to what 36 players take (RL_SB_MOST: 1920x1080 24 px, 1280x720
19 px); past 36 they don't shrink: each team keeps its top players and
folds the rest into "+ N more". Never rows under 12 px (the original
game's) or letters under 9.6 px (what 1280x720 shows). Tug of War's
objectives over the columns, an objective game's over each team's rows.
FFA: one table ranked by kills. No team emblem in the rows (the owner's:
the sections say the team). With its
cursor (cl_scoreboardcursor on, a right click: UI_ScoreboardCursor; off,
the server's order and nothing more) the columns' names sort each
table: a name its own way first (the most first; the ping the least),
again the other way, a third time the server's order (FFA's "#": the
server's order at once); the column sorted by in the accent with its arrow.
Kept while the game runs (as the server browser's order)
================
*/

typedef struct {
    const rlPlayer_t *p;
    const rlScore_t  *sc;
    int               side;  // 0 allies, 1 axis
    int               place; // its place in the server's order, from 1 (FFA's rank)
} rlRow_t;

#define RL_SB_MOST   36      // the players the board is sized for: past them the rows don't shrink, the last fold
#define RL_SB_ROWMAX 28.0f   // a row while there's room
#define RL_SB_ROWPX  12.0f   // a row at least, in pixels (the original game's)
#define RL_SB_TEXTPX 9.6f    // the board's letters at least, in pixels
#define RL_SB_W      1000.0f // the panel's width at most
#define RL_SB_PAD    24.0f   // its padding
#define RL_SB_SIDE   168.0f  // its left column: the teams' badges
#define RL_SB_HEAD   78.0f   // its header: the mode and the map, the server's name
#define RL_SB_LABELS 30.0f   // the columns' names
#define RL_SB_GAP    24.0f   // between the teams
#define RL_SB_BADGE  156.0f  // a team's section at least: its badge's height
#define RL_SB_OBJ    30.0f   // an objective game's line over a team's rows

// the board's letters at least (units), a row's letters, the captions' (the columns, the counts, the spectators)
static float RL_SbMinText(const rlView_t& v)
{
    return RL_SB_TEXTPX / v.s;
}

static float RL_SbRowText(const rlView_t& v, float rh)
{
    return Q_min(17.0f, Q_max(RL_SbMinText(v), rh * 0.64f));
}

static float RL_SbSmall(const rlView_t& v)
{
    return Q_max(RL_S2, RL_SbMinText(v));
}

// the margin over the board and the one under it, over what the HUD has at the bottom's middle: CS2's strip, and the
// followed player's plate over that or over the HUD's margin (UIHudFollow)
static float RL_SbEdge(const rlView_t& v)
{
    return v.dh >= 1000 ? 28.0f : 16.0f;
}

static float RL_SbLow(const rlView_t& v, bool strip, bool follow)
{
    const float hud = follow ? (strip ? COMP_STRIP_H : COMP_EDGE_H) + COMP_FOLLOW_H : strip ? COMP_STRIP_H : 0.0f;

    return Q_max(RL_SbEdge(v), hud * UI_DesignScale(1920.0f, 1080.0f) / v.s);
}

// a row's height for n players in avail: from 28 down to what RL_SB_MOST take, never under 12 px; how many rows fit at that
static float RL_SbRowH(const rlView_t& v, float avail, int n, int *cap)
{
    const float lo = RL_SB_ROWPX / v.s;
    const float rh = Q_max(lo, Q_min(Q_max(RL_SB_ROWMAX, lo), avail / Q_max(1, Q_min(n, RL_SB_MOST))));

    // (a hair over: rows that exactly fill avail must not lose one to rounding)
    *cap = Q_max(1, (int)(avail / rh + 0.001f));
    return rh;
}

// the columns from the right, each name and its numbers centered in its width; from round-based on the server counts
// no deaths: a row's numbers are the player's kills this round and in the match (fgame's DM_Team::AddKills and its
// sort), the stock board's "Kills" and "Total"
typedef struct {
    const char *label;
    float       w;
} rlCol_t;

static const rlCol_t rl_cols[]       = {{"Time", 80}, {"Kills", 68}, {"Deaths", 76}, {"K/D", 76}};
static const rlCol_t rl_colsTotals[] = {{"Time", 80}, {"Kills", 76}, {"Total", 76}};

static const rlCol_t *RL_Cols(bool totals, int *n)
{
    *n = totals ? (int)ARRAY_LEN(rl_colsTotals) : (int)ARRAY_LEN(rl_cols);
    return totals ? rl_colsTotals : rl_cols;
}

static float RL_ColsW(bool totals)
{
    int            n;
    const rlCol_t *cols = RL_Cols(totals, &n);
    float          w    = 0;

    for (int i = 0; i < n; i++) {
        w += cols[i].w;
    }
    return w;
}

// a row's places from its left: the ping's centre, FFA's rank's, the name's start (past the rank in FFA; where the
// team's emblem was)
#define RL_SB_PINGX 22.0f
#define RL_SB_RANKX 52.0f

static float RL_SbName(bool ranked)
{
    return ranked ? 79.0f : 49.0f;
}

// a mode's name in title case ("TUG OF WAR": "Tug of War")
static std::string RL_TitleCase(const char *str)
{
    std::string o(str);
    bool        start = true;
    size_t      of;

    for (char& c : o) {
        c     = start ? (char)toupper((unsigned char)c) : (char)tolower((unsigned char)c);
        start = c == ' ' || c == '-';
    }
    if ((of = o.find(" Of ")) != std::string::npos) {
        o[of + 1] = 'o';
    }
    return o;
}

// the ping's column name: four bars, rising
static void RL_SignalBars(const rlView_t& v, float cx, float cy, rlColor_t c)
{
    for (int i = 0; i < 4; i++) {
        const float h = 4 + i * 3;

        RL_Box(v, cx - 9 + i * 5, cy + 6 - h, 3, h, c);
    }
}

// a column's name's color: sorted by, under the cursor, else muted
static rlColor_t RL_SbLabelColor(UIReloadedMenu *m, int col)
{
    return rl_sbSort.col == col ? RL_BRASS : m->Hot(ID_SBSORT + col) ? RL_TEXT : RL_MUTED;
}

// the arrow after the name of the column sorted by (pointing down: from the least, as the server browser's)
static void RL_SbArrow(const rlView_t& v, float x, float cy, int col)
{
    if (rl_sbSort.col == col) {
        RL_Arrow(v, x, cy - 3, 9, 6, (col == SBC_PING) == rl_sbSort.flip, RL_BRASS);
    }
}

// the columns' names over the rows at x, w wide (the ping's bars, FFA's "#"), each a hit (sorting by it), h high
static void RL_SbLabels(UIReloadedMenu *m, const rlView_t& v, float x, float cy, float w, float h, bool totals, bool ranked)
{
    int            n;
    const rlCol_t *cols = RL_Cols(totals, &n);
    float          r    = x + w;

    RL_SignalBars(v, x + RL_SB_PINGX, cy, RL_SbLabelColor(m, SBC_PING));
    RL_SbArrow(v, x + RL_SB_PINGX + 14, cy, SBC_PING);
    m->Hit(v, x, cy - h / 2, RL_SB_PINGX * 2, h, ID_SBSORT + SBC_PING);
    if (ranked) {
        RL_Text(v, x + RL_SB_RANKX, cy, "#", RL_SbSmall(v), m->Hot(ID_SBRANK) ? RL_TEXT : RL_MUTED, false, RL_CENTER, 0, RL_MID);
        m->Hit(v, x + RL_SB_RANKX - 15, cy - h / 2, 30, h, ID_SBRANK);
    }
    for (int i = n - 1; i >= 0; i--) {
        const int   col = SBC_TIME + i;
        const float lw  = RL_Text(v, r - cols[i].w / 2, cy, cols[i].label, RL_SbSmall(v), RL_SbLabelColor(m, col), false, RL_CENTER, 0, RL_MID);

        RL_SbArrow(v, r - cols[i].w / 2 + lw / 2 + 5, cy, col);
        m->Hit(v, r - cols[i].w, cy - h / 2, cols[i].w, h, ID_SBSORT + col);
        r -= cols[i].w;
    }
}

// a row's background, the i-th: every other one a little lighter, a team's tinted with its colour
static void RL_SbRowBox(const rlView_t& v, float x, float y, float w, float rh, int i, int side)
{
    RL_Box(v, x, y, w, rh, RL_Rgb(255, 255, 255, i % 2 == 0 ? 16 : 9));
    if (side >= 0) {
        RL_Box(v, x, y, w, rh, RL_T(rl_teams[side].mid, 34));
    }
}

// a player's row (rank > 0: FFA's place); the rows touch, nothing seen through between them
static void RL_SbRow(const rlView_t& v, float x, float y, float w, float rh, const rlRow_t& r, int i, int rank, bool rounds, bool totals, int self)
{
    const bool      me   = r.p->client == self;
    const bool      dead = rounds && r.sc && r.sc->dead;
    const rlColor_t col  = me ? RL_Rgb(255, 255, 255) : dead ? RL_Rgb(150, 146, 136, 150) : RL_TEXT;
    const float     fs   = RL_SbRowText(v, rh);
    const float     cy   = y + rh / 2;
    int             n;
    const rlCol_t  *cols = RL_Cols(totals, &n);
    float           rx   = x + w;
    char            vals[4][16] = {"\x96", "\x96", "\x96", "\x96"};

    // (the player's own in the accent; the last column's cell lighter, as CS2's damage)
    if (me) {
        RL_Box(v, x, y, w, rh, RL_Alpha(RL_BRASS, 150));
    } else {
        RL_SbRowBox(v, x, y, w, rh, i, rank > 0 ? -1 : r.side);
    }
    RL_Box(v, x + w - cols[n - 1].w, y, cols[n - 1].w, rh, RL_Rgb(255, 255, 255, 14));
    RL_Text(v, x + RL_SB_PINGX, cy, r.sc ? (!Q_stricmp(r.sc->ping, "bot") ? "BOT" : r.sc->ping) : "\x96", fs * 0.9f, me ? col : RL_MUTED, false,
            RL_CENTER, 0, RL_MID);
    if (rank > 0) {
        RL_Text(v, x + RL_SB_RANKX, cy, va("%d", rank), fs, me ? col : rank == 1 ? RL_BRASS : RL_MUTED, true, RL_CENTER, 0, RL_MID);
    }
    RL_Text(v, x + RL_SbName(rank > 0), cy, RL_Ellipsize(v, r.p->name, fs, me, w - RL_ColsW(totals) - RL_SbName(rank > 0) - 16).c_str(), fs, col,
            me, RL_LEFT, 0, RL_MID);
    if (r.sc) {
        Q_strncpyz(vals[0], r.sc->time, sizeof(vals[0]));
        Com_sprintf(vals[1], sizeof(vals[1]), "%d", r.sc->kills);
        Com_sprintf(vals[2], sizeof(vals[2]), "%d", r.sc->deaths);
        Com_sprintf(vals[3], sizeof(vals[3]), "%.2f", r.sc->deaths ? (float)r.sc->kills / r.sc->deaths : (float)r.sc->kills);
    }
    for (int c = n - 1; c >= 0; c--) {
        // (the time muted)
        RL_Text(v, rx - cols[c].w / 2, cy, vals[c], fs, c == 0 && !me ? RL_Alpha(RL_MUTED, dead ? 150 : 255) : col, false, RL_CENTER, 0, RL_MID);
        rx -= cols[c].w;
    }
}

// the line of those folded away ("+ N more"), a row of its own (the i-th; side -1: FFA's table)
static void RL_SbMore(const rlView_t& v, float x, float y, float w, float rh, int i, int side, int n)
{
    RL_SbRowBox(v, x, y, w, rh, i, side);
    RL_Text(v, x + RL_SbName(side < 0), y + rh / 2, va("+ %d more", n), RL_SbRowText(v, rh), RL_FAINT, false, RL_LEFT, 0, RL_MID);
}

// a team's badge in the left column, centred on (cx, cy): its emblem faded under its score, its name, how many are alive
static void RL_SbBadge(const rlView_t& v, float cx, float cy, int t, int score, const std::vector<rlRow_t>& rows)
{
    const rlTeam_t& T     = rl_teams[t];
    int             alive = 0;

    for (const rlRow_t& r : rows) {
        alive += !(r.sc && r.sc->dead);
    }
    // (the emblem darkened, a silhouette under the score)
    RL_Outline(v, T.icon, cx, cy - 22, 96, 96, RL_Rgb(84, 84, 84, 170));
    RL_Text(v, cx, cy - 22, score >= 0 ? va("%d", score) : "\x96", 56, RL_TEXT, true, RL_CENTER, 0, RL_MID, 0, true);
    RL_Text(v, cx, cy + 40, T.name, 18, RL_T(T.light), true, RL_CENTER, 1.5f, RL_MID);
    RL_Text(v, cx, cy + 64, va("Alive: %d/%d", alive, (int)rows.size()), RL_SbSmall(v), RL_FAINT, false, RL_CENTER, 0, RL_MID);
}

// a row's number in column col (rl_sbSort), false when it has none (no score yet, a bot's ping)
static bool RL_SbValue(const rlRow_t& r, int col, float *value)
{
    const rlScore_t *sc = r.sc;

    if (!sc) {
        return false;
    }
    switch (col) {
    case SBC_PING:
        *value = (float)atoi(sc->ping);
        return Q_stricmp(sc->ping, "bot") != 0;
    case SBC_TIME: {
        // ([h:]m:ss: the seconds)
        int total = 0, field = 0;

        for (const char *t = sc->time; *t; t++) {
            if (*t >= '0' && *t <= '9') {
                field = field * 10 + (*t - '0');
            } else if (*t == ':') {
                total = (total + field) * 60;
                field = 0;
            }
        }
        *value = (float)(total + field);
        return true;
    }
    case SBC_KILLS:
        *value = (float)sc->kills;
        return true;
    case SBC_DEATHS:
        *value = (float)sc->deaths;
        return true;
    default:
        *value = sc->deaths ? (float)sc->kills / sc->deaths : (float)sc->kills;
        return true;
    }
}

// the server's order (kills), then those it hasn't sent; their places; then, sorted by a column (col: -1 none), by
// it (those with no number in it last; even, in the server's order)
static void RL_SortRows(std::vector<rlRow_t>& rows, int col)
{
    std::stable_sort(rows.begin(), rows.end(), [](const rlRow_t& a, const rlRow_t& b) {
        if (!!a.sc != !!b.sc) {
            return a.sc != NULL;
        }
        return a.sc && a.sc->order < b.sc->order;
    });
    for (size_t i = 0; i < rows.size(); i++) {
        rows[i].place = (int)i + 1;
    }
    if (col < 0) {
        return;
    }
    // (the least first: the ping's own way, the others' the other way)
    const bool least = (col == SBC_PING) != rl_sbSort.flip;

    std::stable_sort(rows.begin(), rows.end(), [col, least](const rlRow_t& a, const rlRow_t& b) {
        float x, y;
        const bool hx = RL_SbValue(a, col, &x), hy = RL_SbValue(b, col, &y);

        if (hx != hy) {
            return hx;
        }
        return hx && (least ? x < y : x > y);
    });
}

// a side's objective line i (1-5) of the map, trimmed: the server's g_obj_alliedtext1-5, g_obj_axistext1-5
static std::string RL_ObjLine(int t, int i)
{
    std::string s = Info_ValueForKey(CL_ConfigString(CS_SERVERINFO), va(t ? "g_obj_axistext%d" : "g_obj_alliedtext%d", i));

    s.erase(0, s.find_first_not_of(' '));
    s.erase(s.find_last_not_of(' ') + 1);
    return s;
}

// an objective map's objectives, each side's as one line (the stock scoreboard's narrow lines joined again, a "-"
// starting each objective, the objectives dot-separated)
static void RL_MapObjectives(std::string objs[2])
{
    for (int t = 0; t < 2; t++) {
        objs[t].clear();
        for (int i = 1; i <= 5; i++) {
            std::string piece = RL_ObjLine(t, i);
            const bool  next  = !piece.empty() && piece[0] == '-';

            if (next) {
                piece.erase(0, piece.find_first_not_of(' ', 1));
            }
            if (!piece.empty()) {
                objs[t] += objs[t].empty() ? piece : (next ? "  \xb7  " : " ") + piece;
            }
        }
    }
}

// Tug of War's objectives (the map's g_obj_alliedtext1-5, g_obj_axistext1-5, one each), the sides side by side
// under the header: a band each (emblem, ALLIED or AXIS OBJECTIVES, how many held), a row each, its box ticked while the side
// holds it (the "scores" states, rl_sb.tow). RL_TowObjectives: the rows, 0 without objectives
#define RL_TOWBAND 38.0f
#define RL_TOWROW  30.0f

static int RL_TowObjectives(std::string text[2][5])
{
    int n = 0;

    for (int t = 0; t < 2; t++) {
        for (int i = 0; i < 5; i++) {
            text[t][i] = RL_ObjLine(t, i + 1);
            if (!text[t][i].empty()) {
                n = Q_max(n, i + 1);
            }
        }
    }
    return n;
}

static void RL_SbTow(const rlView_t& v, float x, float y, float w, const std::string text[2][5], int n)
{
    const float cw = (w - 12) / 2;

    for (int t = 0; t < 2; t++) {
        const rlTeam_t& T  = rl_teams[t];
        const float     cx = x + t * (cw + 12);
        int             held = 0, all = 0;

        for (int i = 0; i < n; i++) {
            all += !text[t][i].empty();
            held += !text[t][i].empty() && rl_sb.tow[t][i];
        }
        RL_HGradient(v, cx, y, cw, RL_TOWBAND, RL_T(T.mid, 235), RL_T(T.base, 235));
        RL_TeamIcon(v, t, cx + 24, y + RL_TOWBAND / 2, 24);
        RL_Text(v, cx + 44, y + RL_TOWBAND / 2, t ? "Axis Objectives" : "Allied Objectives", RL_SbSmall(v), RL_TEXT, true, RL_LEFT, 0, RL_MID);
        RL_Text(v, cx + cw - 16, y + RL_TOWBAND / 2, va("%d / %d held", held, all), RL_SbSmall(v), RL_T(T.pale, 220), false, RL_RIGHT, 0, RL_MID);
        for (int i = 0; i < n; i++) {
            const float     ry  = y + RL_TOWBAND + i * RL_TOWROW, cy = ry + RL_TOWROW / 2;
            const bool      on  = rl_sb.tow[t][i] != 0;
            const rlColor_t row = RL_Rgb(22, 24, 26, 232);

            // (touching, every other row a little lighter, as the scoreboard's)
            RL_Box(v, cx, ry, cw, RL_TOWROW, i % 2 == 0 ? RL_Over(RL_Rgb(255, 255, 255, 9), row) : row);
            if (text[t][i].empty()) {
                continue;
            }
            if (on) {
                RL_Box(v, cx + 14, cy - 9, 18, 18, RL_T(T.light));
                RL_Outline(v, RL_OUTLINES "glyphs/check.svg", cx + 23, cy, 13, 13, RL_INK);
            } else {
                RL_RoundFrame(v, cx + 14, cy - 9, 18, 18, 2, 2, RL_Rgb(120, 117, 110));
            }
            RL_Text(v, cx + 46, cy, text[t][i].c_str(), 18, on ? RL_TEXT : RL_MUTED, false, RL_LEFT, 0, RL_MID, cw - 60);
        }
    }
}

// the spectators' names wrapped to w, on so many lines at most: past them "+ N more"
static std::vector<std::string>
RL_SpecLines(const rlView_t& v, float w, const std::vector<rlPlayer_t>& names, size_t most)
{
    std::vector<std::string> lines;
    std::vector<size_t>      ends; // the names up to each line's last
    std::string              cur;
    float                    cw = 0;

    for (const rlPlayer_t& p : names) {
        const float nw = RL_TextW(v, va("%s  \xb7  ", p.name), RL_SbSmall(v), false);

        if (!cur.empty() && cw + nw > w - 8) {
            lines.push_back(cur);
            ends.push_back(&p - names.data());
            cur.clear();
            cw = 0;
        }
        if (!cur.empty()) {
            cur += "  \xb7  ";
        }
        cur += p.name;
        cw += nw;
    }
    if (!cur.empty()) {
        lines.push_back(cur);
    }
    if (lines.size() > most) {
        const size_t first = most > 1 ? ends[most - 2] : 0;
        size_t       end   = ends[most - 1];

        // the last line's names, fewer until what's left out fits after them
        do {
            cur.clear();
            for (size_t i = first; i < end; i++) {
                cur += va("%s  \xb7  ", names[i].name);
            }
            cur += va("+ %d more", (int)(names.size() - end));
        } while (RL_TextW(v, cur.c_str(), RL_SbSmall(v), false) > w - 8 && end-- > first);

        lines.resize(most);
        lines.back() = cur;
    }
    return lines;
}

void UIReloadedMenu::DrawScoreboard(const rlView_t& v, const rlInfo_t& in)
{
    if (m_back) {
        return;
    }

    const bool  rounds = in.gametype == GT_TEAM_ROUNDS || in.gametype == GT_OBJECTIVE;
    const bool  totals = in.gametype >= GT_TEAM_ROUNDS;
    const bool  ffa    = in.gametype == GT_FFA;
    const int   nl     = ffa ? 1 : 2; // the tables: the teams', or FFA's one
    const float w = Q_min(RL_SB_W, v.dw - 64), x = (v.dw - w) / 2;
    const bool  strip  = Cvar_VariableIntegerValue("cg_hudstyle") == 2;
    const bool  follow = Cvar_VariableIntegerValue("ui_hud_follow_on") != 0;
    const float edge = RL_SbEdge(v), low = RL_SbLow(v, strip, follow);
    const float sm   = RL_SbSmall(v);
    // the rows' left: right of the badges (FFA: none)
    const float rx = x + RL_SB_PAD + (ffa ? 0.0f : RL_SB_SIDE), rw = x + w - RL_SB_PAD - rx;
    const float              lead  = RL_TextW(v, "Spectating", sm, true) + 16;
    const float              banner = UI_Extras_BannerHeight(), over = banner > 0.0f ? banner + 16.0f : 0.0f;
    std::string              tow[2][5], objs[2];
    const int                towN = in.gametype == GT_TOW ? RL_TowObjectives(tow) : 0;
    const float              towH = towN ? RL_TOWBAND + towN * RL_TOWROW + 14 : 0.0f;
    float                    objH[2] = {0, 0};
    std::vector<rlRow_t>     lists[2]; // FFA: everyone in the first

    for (int t = 0; t < 2; t++) {
        for (const rlPlayer_t& p : t ? in.axis : in.allies) {
            lists[ffa ? 0 : t].push_back({&p, RL_Score(p.client), t, 0});
        }
    }
    // (FFA's players of no known side with the others: its table shows no sides)
    if (ffa) {
        for (const rlPlayer_t& p : in.freeForAll) {
            lists[0].push_back({&p, RL_Score(p.client), 0, 0});
        }
    }
    {
        // (no K/D from round-based on: the server's order; the cursor turned off, the order chosen gone)
        if (!Cvar_VariableIntegerValue("cl_scoreboardcursor")) {
            rl_sbSort.col = -1;
        }
        const int col = rl_sbSort.col == SBC_KD && totals ? -1 : rl_sbSort.col;

        RL_SortRows(lists[0], col);
        RL_SortRows(lists[1], col);
    }
    // (an objective game's objectives over each team's rows: the other modes' maps may set the same lines)
    if (in.gametype == GT_OBJECTIVE) {
        RL_MapObjectives(objs);
        for (int t = 0; t < 2; t++) {
            objH[t] = objs[t].empty() ? 0.0f : RL_SB_OBJ;
        }
    }

    const int   n[2]  = {(int)lists[0].size(), (int)lists[1].size()};
    const float bare  = RL_SB_HEAD + towH + RL_SB_LABELS + (nl - 1) * RL_SB_GAP + RL_SB_PAD;
    const float room  = v.dh - edge - low - over - bare - objH[0] - objH[1];
    // the spectators' lines: what the players' rows at their smallest and the badges leave, one at least
    const float rows  = Q_max(ffa ? 0.0f : RL_SB_BADGE - objH[0], n[0] * RL_SB_ROWPX / v.s)
                      + Q_max(ffa ? 0.0f : RL_SB_BADGE - objH[1], n[1] * RL_SB_ROWPX / v.s);
    const int   most  = Q_max(1, (int)((room - rows - 10) / 24));
    const std::vector<std::string> spec = RL_SpecLines(v, w - 2 * RL_SB_PAD - lead, in.spectators, most);
    const float specH = spec.empty() ? 0.0f : 10 + 24.0f * spec.size();
    const float fixed = bare + specH;
    const float avail = room - specH;
    int         cap, m[2], shown[2];
    float       sect[2], last;
    // the rows' height, again less what a short team's badge takes past its rows, which is more the lower they are
    float       rh = RL_SbRowH(v, avail, n[0] + n[1], &cap);

    do {
        float extra = 0;

        for (int k = 0; k < 2 && !ffa; k++) {
            extra += Q_max(0.0f, RL_SB_BADGE - objH[k] - Q_min(n[k], cap) * rh);
        }
        last = rh;
        rh   = RL_SbRowH(v, avail - extra, n[0] + n[1], &cap);
    } while (last - rh > 0.01f);
    // the rows shared out: each team up to half, the rest to whichever needs it; a team over its share shows one
    // player fewer, the line "+ N more" in the last row
    m[0] = Q_min(n[0], Q_max(cap / 2, cap - n[1]));
    m[1] = Q_min(n[1], cap - m[0]);
    for (int k = 0; k < 2; k++) {
        shown[k] = m[k] < n[k] ? Q_max(0, m[k] - 1) : n[k];
        sect[k]  = objH[k] + (shown[k] + (shown[k] < n[k])) * rh;
        if (!ffa) {
            sect[k] = Q_max(RL_SB_BADGE, sect[k]);
        }
    }

    const float h   = fixed + sect[0] + sect[1];
    const float top = Q_max(edge, Q_min((v.dh - over - h) / 2, v.dh - low - over - h)) + over;
    float       y   = top;

    if (banner > 0.0f) {
        UI_Extras_DrawBanner(v, top - over);
    }
    RL_Round(v, x, top, w, h, 4, RL_Rgb(26, 27, 29, 226));
    // the header: the mode and the map, the time left; the server's name under them
    {
        const char       *left = RL_TimeLeft(in.gametype);
        const std::string line = RL_TitleCase(RL_ModeName(in.gametype)) + "  |  " + RL_MapName(in.map);
        const float       tw   = left[0] ? RL_TextW(v, left, 20, false) + 24 : 0.0f;

        RL_Text(v, x + RL_SB_PAD, y + 30, line.c_str(), 20, RL_Rgb(214, 210, 200), false, RL_LEFT, 0, RL_MID, w - 2 * RL_SB_PAD - tw);
        if (left[0]) {
            RL_Text(v, x + w - RL_SB_PAD, y + 30, left, 20, RL_MUTED, false, RL_RIGHT, 0, RL_MID);
        }
        RL_Text(v, x + RL_SB_PAD, y + 58, Info_ValueForKey(CL_ConfigString(CS_SERVERINFO), "sv_hostname"), Q_max(15.0f, RL_SbMinText(v)), RL_FAINT,
                false, RL_LEFT, 0, RL_MID, w - 2 * RL_SB_PAD);
        y += RL_SB_HEAD;
    }
    if (towN) {
        RL_SbTow(v, x + RL_SB_PAD, y, w - 2 * RL_SB_PAD, tow, towN);
        y += towH;
    }
    RL_SbLabels(this, v, rx, y + RL_SB_LABELS / 2, rw, RL_SB_LABELS, totals, ffa);
    y += RL_SB_LABELS;
    for (int k = 0; k < nl; k++) {
        const std::vector<rlRow_t>& rows = lists[k];
        float                       ry   = y;
        int                         me   = n[k]; // the player's own row (n[k]: not in this table)

        for (int i = 0; i < n[k]; i++) {
            me = rows[i].p->client == in.self ? i : me;
        }
        if (!ffa) {
            RL_SbBadge(v, x + RL_SB_PAD + (RL_SB_SIDE - 16) / 2, y + sect[k] / 2, k, in.teamScore[k], rows);
        }
        if (objH[k] > 0.0f) {
            RL_Text(v, rx + 8, ry + objH[k] / 2, objs[k].c_str(), sm, RL_T(rl_teams[k].pale), false, RL_LEFT, 0, RL_MID, rw - 16);
            ry += objH[k];
        }
        for (int i = 0; i < shown[k]; i++) {
            // (the player's own row always in view: folded away, it takes the last place shown, its rank its own)
            const int j = i == shown[k] - 1 && me > i && me < n[k] ? me : i;

            RL_SbRow(v, rx, ry + i * rh, rw, rh, rows[j], i, ffa ? rows[j].place : 0, rounds, totals, in.self);
        }
        if (shown[k] < n[k]) {
            RL_SbMore(v, rx, ry + shown[k] * rh, rw, rh, shown[k], ffa ? -1 : k, n[k] - shown[k]);
        }
        y += sect[k] + (k + 1 < nl ? RL_SB_GAP : 0.0f);
    }
    if (!spec.empty()) {
        y += 10 + 12;
        RL_Text(v, x + RL_SB_PAD, y, "Spectating", sm, RL_FAINT, true, RL_LEFT, 0, RL_MID);
        for (size_t k = 0; k < spec.size(); k++) {
            RL_Text(v, x + RL_SB_PAD + lead, y + k * 24, spec[k].c_str(), sm, RL_MUTED, false, RL_LEFT, 0, RL_MID);
        }
    }
}

/*
================
UI_Menus_DrawObjectives

A mission's objectives while TAB is held (the cgame's call), as the
scoreboard's card: its header (the level, the mission's line, how many
are done) over a row each, the box ticked when done, the current one
marked in brass
================
*/
void UI_Menus_DrawObjectives(qboolean shown)
{
    struct rlObj_t {
        std::string text;
        bool        done, now;
    };
    std::vector<rlObj_t> objs;
    int                  done = 0, current;
    char                 map[MAX_QPATH];
    const char          *level;

    if (!shown || !uii.IsRendererLoaded()) {
        return;
    }
    current = atoi(CL_ConfigString(CS_CURRENT_OBJECTIVE));
    for (int i = 0; i < MAX_OBJECTIVES; i++) {
        const char *cs    = CL_ConfigString(CS_OBJECTIVES + i);
        const int   flags = atoi(Info_ValueForKey(cs, "flags"));
        std::string text;

        if (flags == OBJ_FLAG_NONE || (flags & OBJ_FLAG_HIDDEN)) {
            continue;
        }
        text = Info_ValueForKey(cs, "text");
        text = Sys_LV_CL_ConvertString(text.c_str());
        std::replace(text.begin(), text.end(), '\n', ' ');
        objs.push_back({text, (flags & OBJ_FLAG_COMPLETED) != 0, i == current && !(flags & OBJ_FLAG_COMPLETED)});
        done += objs.back().done;
    }
    RL_MapFile(map, Info_ValueForKey(CL_ConfigString(CS_SERVERINFO), "mapname"));
    level = CL_ConfigString(CS_MESSAGE);
    {
        const rlView_t v = RL_View();
        const float    w = Q_min(900.0f, v.dw - 64), x = (v.dw - w) / 2, head = 104, band = 40, rh = 52;
        const float    y0 = Q_max(48.0f, (v.dh - (head + 14 + band + 4 + objs.size() * rh)) / 2);
        const float    count = objs.empty() ? 0.0f : RL_TextW(v, "OBJECTIVES DONE", RL_S2, false, 2.4f) + 28;
        float          y = y0 + head + 14;

        RL_HeaderPanel(v, x, y0, w, head, level[0] ? level : map, RL_H3, RL_MissionLine(map).c_str(), NULL, 1.0f, w - 56 - count);
        RL_Box(v, x, y0 + head - 4, w, 4, RL_BRASS);
        if (objs.empty()) {
            return;
        }
        RL_Text(v, x + w - 28, y0 + 32, va("%d / %d", done, (int)objs.size()), RL_H3, RL_TEXT, true, RL_RIGHT, 0, RL_MID);
        RL_Text(v, x + w - 28, y0 + 68, "OBJECTIVES DONE", RL_S2, RL_MUTED, false, RL_RIGHT, 2.4f, RL_MID);
        RL_Round(v, x, y, w, band, 4, RL_Rgb(30, 33, 36, 235));
        RL_Text(v, x + 14, y + band / 2, "MISSION OBJECTIVES", RL_S2, RL_MUTED, true, RL_LEFT, 1.5f, RL_MID);
        y += band + 4;
        for (size_t i = 0; i < objs.size(); i++, y += rh) {
            const rlObj_t&  o   = objs[i];
            const float     cy  = y + rh / 2 - 1;
            const rlColor_t row = RL_Rgb(22, 24, 26, 232);

            // (every other row a little lighter, as the scoreboard's)
            RL_Box(v, x, y, w, rh - 2, i % 2 == 0 ? RL_Over(RL_Rgb(255, 255, 255, 9), row) : row);
            if (o.now) {
                RL_Box(v, x, y, 4, rh - 2, RL_BRASS);
            }
            if (o.done) {
                RL_Box(v, x + 22, cy - 10, 20, 20, RL_BRASS);
                RL_Outline(v, RL_OUTLINES "glyphs/check.svg", x + 32, cy, 14, 14, RL_INK);
            } else {
                RL_RoundFrame(v, x + 22, cy - 10, 20, 20, 2, 2, o.now ? RL_BRASS : RL_Rgb(120, 117, 110));
            }
            RL_Text(v, x + 58, cy, o.text.c_str(), RL_S1, o.done ? RL_MUTED : o.now ? RL_TEXT : RL_Rgb(200, 196, 186), false, RL_LEFT, 0,
                    RL_MID, w - 80);
        }
    }
}

/*
================
RL_SbFaces

The faces of the scoreboard's rows for up to so many players: its letters
shrink with the rows (RL_SbRowH), and laid out at the map's load it has none
================
*/
static void RL_SbFaces(const rlView_t& v, int players)
{
    // (the least room: over CS2's strip, as a change of cg_hudstyle bakes nothing, and a plate, under the win banner,
    // an objective over each team's rows)
    const float avail = v.dh - RL_SbEdge(v) - RL_SbLow(v, true, true) - (UI_BANNER_H + 16) - RL_SB_HEAD - RL_SB_LABELS - RL_SB_GAP - RL_SB_PAD - 2 * RL_SB_OBJ;
    int         cap;
    const float least = RL_SbRowText(v, RL_SbRowH(v, avail, players, &cap));

    for (float fs = RL_SbRowText(v, RL_SB_ROWMAX); fs > least - 1 / v.s; fs -= 1 / v.s) {
        RL_Face(v, fs, false);
        RL_Face(v, fs, true); // (the player's own row, the ranks)
        RL_Face(v, fs * 0.9f, false); // (the ping)
    }
}

/*
================
UI_Menus_PreBake

At a map's load (and at a new screen size): each menu laid out with the
data as it is, drawing nothing, so the faces (on the other threads) and
shapes it draws are baked then, not when it opens
================
*/
void UI_Menus_PreBake(void)
{
    static const char *const menus[] = {"reloaded_team", "reloaded_weapon", "reloaded_esc", "reloaded_options", "reloaded_scoreboard"};

    if (clc.state < CA_PRIMED || !uii.IsRendererLoaded()) {
        return;
    }
    UI_BakeBatch(true);
    rl_bakeOnly = true;
    for (const char *name : menus) {
        Menu     *m = menuManager.FindMenu(name);
        UIWidget *c = m ? m->GetContainerWidget() : NULL;

        for (UIWidget *w = c ? c->getFirstChild() : NULL; w; w = c->getNextChild(w)) {
            if (w->isSubclassOf(UIReloadedMenu)) {
                static_cast<UIReloadedMenu *>(w)->Draw();
            }
        }
    }
    RL_SbFaces(RL_View(), atoi(Info_ValueForKey(CL_ConfigString(CS_SERVERINFO), "sv_maxclients")));
    rl_bakeOnly = false;
    UI_BakeBatch(false);
    // the figures of the player's own models (both sides) loaded with the map,
    // so the team and weapon pages' first opening loads nothing
    for (int t = 0; t < 2; t++) {
        re.RegisterModel(RL_Figure(RL_OwnModel(t)).c_str());
    }
}
