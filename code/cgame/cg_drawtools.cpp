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
// Some tools used to drawing 2d stuff

#include "cg_local.h"
#include "../qcommon/crosshair_layout.h"

/*
================
CG_AdjustFrom640

Adjusted for resolution and screen aspect ratio
================
*/
void CG_AdjustFrom640(float *x, float *y, float *w, float *h)
{
#if 0
	// adjust for wide screens
	if ( cgs.glconfig.vidWidth * 480 > cgs.glconfig.vidHeight * 640 ) {
		*x += 0.5 * ( cgs.glconfig.vidWidth - ( cgs.glconfig.vidHeight * 640 / 480 ) );
	}
#endif
    // scale for screen sizes
    *x *= cgs.screenXScale;
    *y *= cgs.screenYScale;
    *w *= cgs.screenXScale;
    *h *= cgs.screenYScale;
}

/*
=============
CG_TileClearBox

This repeats a 64*64 tile graphic to fill the screen around a sized down
refresh window.
=============
*/
void CG_TileClearBox(int x, int y, int w, int h, qhandle_t hShader)
{
    float s1, t1, s2, t2;

    s1 = x / 64.0;
    t1 = y / 64.0;
    s2 = (x + w) / 64.0;
    t2 = (y + h) / 64.0;
    cgi.R_DrawStretchPic(x, y, w, h, s1, t1, s2, t2, hShader);
}

/*
==============
CG_TileClear

Clear around a sized down screen
==============
*/
void CG_TileClear(void)
{
    int top, bottom, left, right;
    int w, h;

    w = cgs.glconfig.vidWidth;
    h = cgs.glconfig.vidHeight;

    if (cg.refdef.x == 0 && cg.refdef.y == 0 && cg.refdef.width == w && cg.refdef.height == h) {
        return; // full screen rendering
    }

    top    = cg.refdef.y;
    bottom = top + cg.refdef.height - 1;
    left   = cg.refdef.x;
    right  = left + cg.refdef.width - 1;

    // clear above view screen
    CG_TileClearBox(0, 0, w, top, cgs.media.backTileShader);

    // clear below view screen
    CG_TileClearBox(0, bottom, w, h - bottom, cgs.media.backTileShader);

    // clear left of view screen
    CG_TileClearBox(0, top, left, bottom - top + 1, cgs.media.backTileShader);

    // clear right of view screen
    CG_TileClearBox(right, top, w - right, bottom - top + 1, cgs.media.backTileShader);
}

/*
===============================================================================

LAGOMETER

===============================================================================
*/

/*
==============
CG_DrawDisconnect
==============
*/
void CG_DrawDisconnect(void)
{
    int       cmdNum;
    usercmd_t cmd;

    // draw the phone jack if we are completely past our buffers
    cmdNum = cgi.GetCurrentCmdNumber() - CMD_BACKUP + 1;
    cgi.GetUserCmd(cmdNum, &cmd);
    if (!cg.snap || cmd.serverTime <= cg.snap->ps.commandTime
        || cmd.serverTime > cg.time) { // special check for map_restart
        return;
    }

    // blink it
    if ((cg.time >> 9) & 1) {
        return;
    }

    // Changed: the client's, in the HUD's style
    cgi.UI_DrawStatusIcon(UI_ICON_NOSNAPSHOTS, qfalse);
}

/*
==============
CG_DrawLagometer
==============
*/
void CG_DrawLagometer(void)
{
    // Changed: the client's (Project: Omaha's netgraph in the HUD's style):
    // 1 the graph, 2 compact
    if (cg_lagometer->integer) {
        cgi.UI_DrawLagometer(cg_lagometer->integer);
    }
    CG_DrawDisconnect();
}

static void CG_DrawPauseIcon()
{
    if (!paused->integer) {
        return;
    }
    // Changed: the client's, in the HUD's style (higher over a faded screen)
    cgi.UI_DrawStatusIcon(UI_ICON_PAUSED, cg.snap && cg.snap->ps.blend[3] > 0 ? qtrue : qfalse);
}

static void CG_DrawServerLag()
{
    if (cgs.gametype == GT_SINGLE_PLAYER && (cg_protocol >= PROTOCOL_MOHTA_MIN || !developer->integer)) {
        // Fixed in 2.0
        //  Don't draw server lag in single-player mode
        return;
    }

    if (!cg_drawsvlag->integer) {
        return;
    }

    if (cg_protocol >= PROTOCOL_MOHTA_MIN && !developer->integer) {
        // Changed in 2.0
        //  Svlag should only be drawn when developer mode is enabled
        return;
    }

    if (!cgs.serverLagTime) {
        return;
    }

    if (cg.time - cgs.serverLagTime > 3000) {
        return;
    }

    // blink it
    if ((cg.time >> 9) & 1) {
        return;
    }

    // Changed: the client's, in the HUD's style
    cgi.UI_DrawStatusIcon(UI_ICON_SLOWSERVER, qfalse);
}

/*
==============
CG_DrawIcons
==============
*/
void CG_DrawIcons(void)
{
    if (!cg_hud->integer) {
        return;
    }

    CG_DrawPauseIcon();
    CG_DrawServerLag();
}

void CG_DrawZoomOverlay()
{
    static int   zoomType;
    static float fAlpha;
    const char  *weaponstring;
    qboolean     bDrawOverlay;

    weaponstring = "";
    bDrawOverlay = qtrue;

    if (!cg.snap) {
        return;
    }

    const playerState_t *zoomPs = cg.validPPS ? &cg.predicted_player_state : &cg.snap->ps;

    if (zoomPs->activeItems[1] >= 0) {
        weaponstring = CG_ConfigString(CS_WEAPONS + zoomPs->activeItems[1]);
    }

    if (!Q_stricmp(weaponstring, "Spy Camera")) {
        zoomType = 2;
    } else if (!Q_stricmp(weaponstring, "Binoculars")) {
        zoomType = 3;
    } else {
        if (zoomPs->stats[STAT_INZOOM] && zoomPs->stats[STAT_INZOOM] <= 30) {
            if (!Q_stricmp(weaponstring, "KAR98 - Sniper")) {
                zoomType = 1;
            } else {
                zoomType = 0;
            }
        } else {
            bDrawOverlay = qfalse;
        }
    }

    if (bDrawOverlay) {
        fAlpha += cg.frametime * 0.015;
        if (fAlpha > 1.0) {
            fAlpha = 1.0;
        }
    } else {
        fAlpha -= cg.frametime * 0.015;
        if (fAlpha < 0.0) {
            fAlpha = 0.0;
        }

        if (!fAlpha) {
            return;
        }
    }

    if (zoomType == 2) {
        // stock 1.11 draws nothing for the spy camera (cgamex86.dll
        // 0x3001f2c4: no case for it)
        return;
    }

    // Changed: drawn by the client (the Competitive HUD's mask and lines)
    cgi.UI_DrawZoomOverlay(zoomType, fAlpha, &cg.refdef);
}

void CG_HudDrawShader(int iInfo)
{
    if (iInfo < 0 || iInfo >= MAX_HUDDRAW_ELEMENTS) {
        return;
    }

    if (cgi.HudDrawElements[iInfo].shaderName[0]) {
        cgi.HudDrawElements[iInfo].hShader = cgi.R_RegisterShaderNoMip(cgi.HudDrawElements[iInfo].shaderName);
    } else {
        cgi.HudDrawElements[iInfo].hShader = 0;
    }
    CG_HudDrawMarkDirty();
}

void CG_HudDrawFont(int iInfo)
{
    if (iInfo < 0 || iInfo >= MAX_HUDDRAW_ELEMENTS) {
        return;
    }

    if (cgi.HudDrawElements[iInfo].fontName[0]) {
        cgi.HudDrawElements[iInfo].pFont = cgi.R_LoadFont(cgi.HudDrawElements[iInfo].fontName);
    } else {
        cgi.HudDrawElements[iInfo].pFont = nullptr;
    }
    CG_HudDrawMarkDirty();
}

#if defined(_MSC_VER)
#    include <intrin.h>
static __forceinline int CG_CTZ64(uint64_t m)
{
    unsigned long idx = 0;
#    if defined(_M_X64) || defined(_M_ARM64)
    _BitScanForward64(&idx, m);
#    else
    if ((uint32_t)m) {
        _BitScanForward(&idx, (uint32_t)m);
    } else {
        _BitScanForward(&idx, (uint32_t)(m >> 32));
        idx += 32;
    }
#    endif
    return (int)idx;
}
#else
static inline int CG_CTZ64(uint64_t m)
{
    return __builtin_ctzll(m);
}
#endif

static uint64_t cg_hudDrawActiveMask[4];
static qboolean cg_hudDrawMaskDirty = qtrue;

void CG_HudDrawMarkDirty(void)
{
    cg_hudDrawMaskDirty = qtrue;
}

static void CG_RebuildHudDrawMask(void)
{
    int i;
    static_assert(MAX_HUDDRAW_ELEMENTS == 256, "cg_hudDrawActiveMask expects 256 elements");
    cg_hudDrawActiveMask[0] = 0;
    cg_hudDrawActiveMask[1] = 0;
    cg_hudDrawActiveMask[2] = 0;
    cg_hudDrawActiveMask[3] = 0;
    for (i = 0; i < MAX_HUDDRAW_ELEMENTS; i++) {
        if ((cgi.HudDrawElements[i].hShader || cgi.HudDrawElements[i].string[0])
            && cgi.HudDrawElements[i].vColor[3]) {
            cg_hudDrawActiveMask[i >> 6] |= (uint64_t)1 << (i & 63);
        }
    }
    cg_hudDrawMaskDirty = qfalse;
}

void CG_RefreshHudDrawElements()
{
    int i;

    for (i = 0; i < MAX_HUDDRAW_ELEMENTS; ++i) {
        CG_HudDrawShader(i);
        CG_HudDrawFont(i);
    }
    CG_HudDrawMarkDirty();
}

void CG_HudDrawElements()
{
    static cvar_t *cg_hud_score = cgi.Cvar_Get("cg_hud_score", "1", CVAR_ARCHIVE);
    int            i, w;
    float          fX, fY;
    float          fWidth, fHeight;
    vec2_t         virtualScale;
    qboolean       jail;

    if (!cg_huddraw_force->integer && !cg_hud->integer) {
        return;
    }
    if (cg_hudDrawMaskDirty || cgs.localServer) {
        CG_RebuildHudDrawMask();
    }
    if (!(cg_hudDrawActiveMask[0] | cg_hudDrawActiveMask[1] | cg_hudDrawActiveMask[2] | cg_hudDrawActiveMask[3])) {
        return;
    }
    // Added: Liberation's jail (global/lib_dm.scr's 101-105, its lock 105) the
    // Competitive HUD's top bar shows (the client's cl_uicomp.cpp): not drawn here
    jail = cgs.gametype == GT_LIBERATION && cg_hud_score->integer
        && !Q_stricmp(cgi.HudDrawElements[105].shaderName, "textures/hud/lock_icon");

    virtualScale[0] = cgs.glconfig.vidWidth / 640.0;
    virtualScale[1] = cgs.glconfig.vidHeight / 480.0;

    for (w = 0; w < 4; w++) {
        uint64_t mask = cg_hudDrawActiveMask[w];
        while (mask) {
            i = (w << 6) + CG_CTZ64(mask);
            mask &= mask - 1;
            if ((!cgi.HudDrawElements[i].hShader && !cgi.HudDrawElements[i].string[0])
                || !cgi.HudDrawElements[i].vColor[3] || (jail && i >= 101 && i <= 105)) {
                // skip invisible elements
                continue;
            }

        fX      = cgi.HudDrawElements[i].iX;
        fY      = cgi.HudDrawElements[i].iY;
        fWidth  = cgi.HudDrawElements[i].iWidth;
        fHeight = cgi.HudDrawElements[i].iHeight;

        if (!cgi.HudDrawElements[i].bVirtualScreen) {
            fWidth *= cgs.uiHiResScale[0];
            fHeight *= cgs.uiHiResScale[1];
            fX *= cgs.uiHiResScale[0];
            fY *= cgs.uiHiResScale[1];
        }

        if (cgi.HudDrawElements[i].iHorizontalAlign == HUD_ALIGN_X_CENTER) {
            if (cgi.HudDrawElements[i].bVirtualScreen) {
                fX += 320.0 - fWidth * 0.5;
            } else {
                fX += cgs.glconfig.vidWidth * 0.5 - fWidth * 0.5;
            }
        } else if (cgi.HudDrawElements[i].iHorizontalAlign == HUD_ALIGN_X_RIGHT) {
            if (cgi.HudDrawElements[i].bVirtualScreen) {
                fX += 640.0;
            } else {
                fX += cgs.glconfig.vidWidth;
            }
        }

        if (cgi.HudDrawElements[i].iVerticalAlign == HUD_ALIGN_Y_CENTER) {
            if (cgi.HudDrawElements[i].bVirtualScreen) {
                fY += 240.0 - fHeight * 0.5;
            } else {
                fY += cgs.glconfig.vidHeight * 0.5 - fHeight * 0.5;
            }
        } else if (cgi.HudDrawElements[i].iVerticalAlign == HUD_ALIGN_Y_BOTTOM) {
            if (cgi.HudDrawElements[i].bVirtualScreen) {
                fY += 480.0;
            } else {
                fY += cgs.glconfig.vidHeight;
            }
        }

        cgi.R_SetColor(cgi.HudDrawElements[i].vColor);
        if (cgi.HudDrawElements[i].string[0]) {
            fontheader_t *pFont = cgi.HudDrawElements[i].pFont;
            if (!pFont) {
                pFont = cgs.media.hudDrawFont;
            }

            if (cgi.HudDrawElements[i].bVirtualScreen) {
                const char *pszString = cgi.LV_ConvertString(cgi.HudDrawElements[i].string);

                // Added: the original stretches letters on a wide screen, the renderer doesn't:
                // a centered text's middle stays where the original has it
                if (cgi.HudDrawElements[i].iHorizontalAlign == HUD_ALIGN_X_CENTER
                    && virtualScale[0] > virtualScale[1]) {
                    fX += cgi.UI_FontStringWidth(pFont, pszString, -1) * (1.0 - virtualScale[1] / virtualScale[0]) / 2;
                }
                cgi.R_DrawString(pFont, pszString, fX, fY, -1, virtualScale);
            } else {
                cgi.R_DrawString(
                    pFont,
                    cgi.LV_ConvertString(cgi.HudDrawElements[i].string),
                    fX / cgs.uiHiResScale[0],
                    fY / cgs.uiHiResScale[1],
                    -1,
                    cgs.uiHiResScale
                );
            }
        } else {
            if (cgi.HudDrawElements[i].bVirtualScreen) {
                CG_AdjustFrom640(&fX, &fY, &fWidth, &fHeight);
            }

            cgi.R_DrawStretchPic(fX, fY, fWidth, fHeight, 0.0, 0.0, 1.0, 1.0, cgi.HudDrawElements[i].hShader);
        }
        }
    }
}

void CG_InitializeObjectives()
{
    cg.ObjectivesDesiredAlpha = 0.0;
}

static qhandle_t CG_TeamHudIcon(int team)
{
    if (team == TEAM_ALLIES) {
        if (!cgs.media.alliesHudIcon) {
            cgs.media.alliesHudIcon = cgi.R_RegisterShader("textures/hud/allies");
        }
        return cgs.media.alliesHudIcon;
    }
    if (team == TEAM_AXIS) {
        if (!cgs.media.axisHudIcon) {
            cgs.media.axisHudIcon = cgi.R_RegisterShader("textures/hud/axis");
        }
        return cgs.media.axisHudIcon;
    }
    return 0;
}

void CG_DrawPlayerEntInfo()
{
    int         iClientNum;
    const char *pszClientInfo;
    const char *pszName;
    float       fX, fY;
    float       color[4];
    qhandle_t   handle;
    const bool  ta = cg_protocol >= PROTOCOL_MOHTA_MIN;

    if (!cg_hud->integer) {
        return;
    }

    if (!cg.snap || cg.snap->ps.stats[STAT_INFOCLIENT] == -1) {
        return;
    }

    iClientNum = cg.snap->ps.stats[STAT_INFOCLIENT];
    if (iClientNum < 0 || iClientNum >= MAX_CLIENTS) {
        return;
    }
    handle        = 0;
    pszClientInfo = CG_ConfigString(iClientNum + CS_PLAYERS);
    pszName       = Info_ValueForKey(pszClientInfo, "name");

    color[0] = 0.5;
    color[1] = 1.0;
    color[2] = 0.5;
    color[3] = 1.0;

    fX = 56.0;
    fY = (float)cgs.glconfig.vidHeight * 0.5;

    handle = CG_TeamHudIcon(cg.clientinfo[iClientNum].team);

    if (handle) {
        cgi.R_SetColor(0);
        cgi.R_DrawStretchPic(
            fX, fY, 16.0 * cgs.uiHiResScale[0], 16.0 * cgs.uiHiResScale[1], 0.0, 0.0, 1.0, 1.0, handle
        );
    }

    // back in the font's own units
    fX /= cgs.uiHiResScale[0];
    fY /= cgs.uiHiResScale[1];

    // Changed in 2.0
    //  Only make room for an icon that is there
    if (handle || !ta) {
        fX += 24.0;
    }

    cgi.R_SetColor(color);
    cgi.R_DrawString(cgs.media.hudDrawFont, (char *)pszName, fX, fY, -1, cgs.uiHiResScale);
    cgi.R_DrawString(
        cgs.media.hudDrawFont,
        va("%i", cg.snap->ps.stats[STAT_INFOCLIENT_HEALTH]),
        fX,
        fY + (ta ? 18.0 : 20.0),
        -1,
        cgs.uiHiResScale
    );
}

void CG_UpdateAttackerDisplay()
{
    int         iClientNum;
    const char *pszClientInfo;
    const char *pszName;
    float       fX, fY;
    float       color[4];

    if (!cg_hud->integer) {
        return;
    }

    if (!cg.snap || cg.snap->ps.stats[STAT_ATTACKERCLIENT] == -1) {
        return;
    }

    iClientNum = cg.snap->ps.stats[STAT_ATTACKERCLIENT];
    if (iClientNum < 0 || iClientNum >= MAX_CLIENTS) {
        return;
    }
    pszClientInfo = CG_ConfigString(CS_PLAYERS + iClientNum);
    pszName       = Info_ValueForKey(pszClientInfo, "name");

    color[3] = 1.0;
    fY       = (float)(cgs.glconfig.vidHeight - 90);
    fX       = 24.0;

    if (cgs.gametype > GT_FFA) {
        qhandle_t handle;

        handle = CG_TeamHudIcon(cg.clientinfo[iClientNum].team);

        if (handle) {
            cgi.R_SetColor(0);
            cgi.R_DrawStretchPic(
                56.0 * cgs.uiHiResScale[0],
                fY,
                24.0 * cgs.uiHiResScale[0],
                24.0 * cgs.uiHiResScale[1],
                0.0,
                0.0,
                1.0,
                1.0,
                handle
            );
        }

        if ((cg.snap->ps.stats[STAT_TEAM] == TEAM_ALLIES || cg.snap->ps.stats[STAT_TEAM] == TEAM_AXIS)
            && cg.clientinfo[iClientNum].team == cg.snap->ps.stats[STAT_TEAM]) {
            color[0] = 0.5;
            color[1] = 1.0;
            color[2] = 0.5;
        } else {
            color[0] = 1.0;
            color[1] = 0.5;
            color[2] = 0.5;
        }

        fX = 56.0;
    } else {
        color[0] = 1.0;
        color[1] = 0.5;
        color[2] = 0.5;
    }

    cgi.R_SetColor(color);
    cgi.R_DrawString(
        cgs.media.attackerFont, pszName, fX + 32.0, fY / cgs.uiHiResScale[1], -1, cgs.uiHiResScale
    );
}

void CG_UpdateCountdown()
{
    const char *message = "";

    if (!cg.snap) {
        return;
    }

    if (cg.matchStartTime >= 0) {
        if (cgs.gametype != GT_LIBERATION) {
            int iSecondsLeft, iMinutesLeft;

            iSecondsLeft = (cgs.matchEndTime - cg.time) / 1000;
            if (iSecondsLeft >= 0) {
                iMinutesLeft = iSecondsLeft / 60;
                message      = va("%s %2i:%02i", cgi.LV_ConvertString("Time Left:"), iMinutesLeft, iSecondsLeft % 60);
            } else if (!cgs.matchEndTime) {
                message = "";
            }
        } else {
            // No clock on liberation game mode
            message = "";
        }
    } else {
        // The match has not started yet
        message = "Waiting For Players";
    }

    if (strcmp(ui_timemessage->string, message)) {
        cgi.Cvar_Set("ui_timemessage", message);
    }
}

// The crosshair: its boxes in whole pixels, laid out again on a resolution change and when a setting changes
static struct : crosshairLayout_t {
    vec4_t color, outlineColor;
    int    settings;
} crosshairLayout;

static cvar_t **const crosshairSettings[] = {
    &cg_crosshair_length, &cg_crosshair_gap, &cg_crosshair_thickness, &cg_crosshair_color, &cg_crosshair_alpha,
    &cg_crosshair_outline, &cg_crosshair_outline_color, &cg_crosshair_outline_alpha, &cg_crosshair_dot, &cg_crosshair_t
};

// modification counts only grow: their sum changes whenever a setting does
static int CG_CrosshairSettings(void)
{
    int i, sum = 0;

    for (i = 0; i < (int)ARRAY_LEN(crosshairSettings); i++) {
        sum += (*crosshairSettings[i])->modificationCount;
    }
    return sum;
}

static void CG_CrosshairColor(const cvar_t *hex, unsigned int fallback, const cvar_t *alpha, vec4_t color)
{
    unsigned int rgb = Com_HexColor(hex->string, fallback);

    VectorSet4(
        color,
        (rgb >> 16) / 255.0f,
        ((rgb >> 8) & 0xFF) / 255.0f,
        (rgb & 0xFF) / 255.0f,
        Q_min(Q_max(alpha->integer, 0), 255) / 255.0f
    );
}

void CG_UpdateCrosshair(void)
{
    CrosshairLayout(crosshairLayout, cgs.glconfig.vidWidth / 2, cgs.glconfig.vidHeight / 2, cgs.glconfig.vidHeight,
                    cg_crosshair_length->value, cg_crosshair_thickness->value, cg_crosshair_gap->value,
                    cg_crosshair_t->integer, cg_crosshair_dot->integer, cg_crosshair_outline->integer);
    CG_CrosshairColor(cg_crosshair_color, 0xFFFFFF, cg_crosshair_alpha, crosshairLayout.color);
    CG_CrosshairColor(cg_crosshair_outline_color, 0x000000, cg_crosshair_outline_alpha, crosshairLayout.outlineColor);

    crosshairLayout.settings = CG_CrosshairSettings();
}

// Added: the crosshair's middle in screen pixels (the hitmarker's, cg_hitmarker.c): the corner the screen's middle
// pixel starts at, half a pixel up and left when the lines are an odd number of pixels thick (CG_UpdateCrosshair)
void CG_CrosshairMiddle(float *x, float *y)
{
    const float odd = (float)(CrosshairPixels(cg_crosshair_thickness->value, cgs.glconfig.vidHeight) & 1);

    *x = cgs.glconfig.vidWidth / 2 - odd * 0.5f;
    *y = cgs.glconfig.vidHeight / 2 - odd * 0.5f;
}

void CG_DrawCrosshair()
{
    if (!cg_hud->integer || !ui_crosshair->integer || !cg.snap) {
        return;
    }

    // where the stock image was drawn, without its friend check (the teammate image is in Spearhead and
    // Breakthrough only), leaving the 2D color white as it did
    if ((cg.snap->ps.pm_flags & (PMF_NO_HUD | PMF_INTERMISSION)) || !cg.snap->ps.stats[STAT_CROSSHAIR]) {
        return;
    }

    if (CG_CrosshairSettings() != crosshairLayout.settings) {
        CG_UpdateCrosshair();
    }

    cgi.R_SetColor(NULL);
    if (crosshairLayout.outlineCount) {
        cgi.R_DrawBoxes(crosshairLayout.outline, crosshairLayout.outlineCount, crosshairLayout.outlineColor);
    }
    if (crosshairLayout.count) {
        cgi.R_DrawBoxes(crosshairLayout.boxes, crosshairLayout.count, crosshairLayout.color);
    }
}

/*
==============
CG_DrawTargetInfo

Added in Reloaded: the player aimed at (the server's STAT_INFOCLIENT: a team
mate, or anyone while spectating free; kept 1.5 s after looking away) as
CG_DrawPlayerEntInfo, in the Competitive HUD's look. Not while following a
player (the HUD names them)
==============
*/
static void CG_DrawTargetInfo(void)
{
    static cvar_t *cg_hud_targetinfo = cgi.Cvar_Get("cg_hud_targetinfo", "1", CVAR_ARCHIVE);

    if (!cg_hud->integer || !cg_hud_targetinfo->integer || !cg.snap) {
        return;
    }

    const playerState_t *ps   = &cg.snap->ps;
    const int            info = ps->stats[STAT_INFOCLIENT];

    if ((ps->pm_flags & PMF_NO_HUD) || info < 0 || info >= MAX_CLIENTS || info == ps->clientNum
        || ps->stats[STAT_INFOCLIENT_HEALTH] <= 0) {
        return;
    }
    // following: from behind, or through their eyes (the snapshot is theirs)
    if ((ps->pm_flags & PMF_SPECTATING) && ((ps->pm_flags & PMF_CAMERA_VIEW) || ps->clientNum != cg.clientNum)) {
        return;
    }
    cgi.UI_DrawTargetInfo(info, ps->stats[STAT_INFOCLIENT_HEALTH]);
}

/*
==============
CG_Draw2D
==============
*/
void CG_Draw2D(void)
{
    // Added: no HUD under the Reloaded weapon and Esc menus (the client's
    // ui_menucover); a scope's mask stays, being the view
    static cvar_t *ui_menucover = cgi.Cvar_Get("ui_menucover", "0", 0);

    // original HUD: the same live cvar drives the client and the cgame.
    static cvar_t *cg_hudstyle = cgi.Cvar_Get("cg_hudstyle", "1", CVAR_ARCHIVE);
    const bool original = cg_hudstyle->integer == 0;
    if (original) {
        CG_UpdateCountdown();
    }
    CG_DrawZoomOverlay();
    if (ui_menucover->integer) {
        return;
    }
    CG_DrawLagometer();
    CG_HudDrawElements();
    if (!original) {
        CG_DrawTargetInfo();
    }
    // Added: a mission's objectives on TAB as the Reloaded menus' card (the
    // client's, at once as their scoreboard; no crosshair over it)
    cgi.UI_DrawObjectives(cg.ObjectivesDesiredAlpha > 0.0f ? qtrue : qfalse);
    CG_DrawIcons();
    // (the stopwatch, the spectator's keys, the team and the vote: the
    // Competitive HUD's, the client's cl_uicomp.cpp)
    if (original) { // original HUD: stock player and attacker names.
        CG_DrawPlayerEntInfo();
        CG_UpdateAttackerDisplay();
    }
    CG_DrawInstantMessageMenu();
    if (cg.ObjectivesDesiredAlpha <= 0.0f) {
        CG_Hitmarker_Draw(); // Added: round the crosshair, under it (Project: Omaha's)
        CG_DrawCrosshair();
    }
}
