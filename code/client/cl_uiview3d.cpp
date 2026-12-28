/*
===========================================================================
Copyright (C) 2024 the OpenMoHAA team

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

#include "cl_ui.h"
#include "cl_uimenus.h"
#include "cl_uiextras.h"
#include "../uilib/uibake.h"
#include "../qcommon/localization.h"

CLASS_DECLARATION(UIWidget, View3D, NULL) {
    {&W_Activated,     &View3D::OnActivate  },
    {&W_Deactivated,   &View3D::OnDeactivate},
    {&W_LeftMouseDown, &View3D::Pressed     },
    {NULL,             NULL                 }
};

cvar_t *subs[MAX_SUBTITLES];
cvar_t *teams[MAX_SUBTITLES];
static HudTimer subtitleTimers[MAX_SUBTITLES];
float   alpha[MAX_SUBTITLES];
char    oldStrings[MAX_SUBTITLES][2048];

View3D::View3D()
{
    // set as transparent
    setBackgroundColor(UClear, true);
    // no border
    setBorderStyle(border_none);
    AllowActivate(true);

    m_print_mat     = NULL;
    m_locationprint = qfalse;
    Cvar_Get("subAlpha", "0.5", 0);
}

void View3D::UpdateCenterPrint(const char *s, float opacity)
{
    m_printstring = s;

    if (s[0] == '@') {
        m_print_mat = uWinMan.RegisterShader(s + 1);
    } else {
        m_print_mat = NULL;
    }

    m_printalpha    = opacity;
    m_printTimer.Start(cls.realtime, 4000.0f);
    m_locationprint = qfalse;
}

void View3D::UpdateLocationPrint(int x, int y, const char *s, float opacity)
{
    m_printstring   = s;
    m_printalpha    = opacity;
    m_printTimer.Start(cls.realtime, 4000.0f);
    m_x_coord       = x;
    m_y_coord       = y;
    m_locationprint = qtrue;
}

void View3D::FrameInitialized(void)
{
    Connect(this, W_Activated, W_Activated);
    Connect(this, W_Deactivated, W_Deactivated);
}

void View3D::Pressed(Event *ev)
{
    IN_MouseOff();
    OnActivate(ev);
}

void View3D::OnActivate(Event *ev)
{
    UIWidget         *wid;
    UList<UIWidget *> widgets;

    Key_SetCatcher(Key_GetCatcher() & ~KEYCATCH_UI);
    CL_RestoreGameMouse();

    for (wid = getParent()->getFirstChild(); wid; wid = getParent()->getNextChild(wid)) {
        if (wid->getAlwaysOnBottom() && wid != this) {
            widgets.AddTail(wid);
        }
    }

    widgets.IterateFromHead();
    while (widgets.IsCurrentValid()) {
        widgets.getCurrent()->BringToFrontPropogated();
        widgets.IterateNext();
    }
}

void View3D::OnDeactivate(Event *ev)
{
    Key_SetCatcher(Key_GetCatcher() | KEYCATCH_UI);
}

void View3D::DrawFPS(void)
{
    // Changed: the frame rate alone and whole (Com_Frame counts it four times a second, slow enough to read), in
    // the bottom left corner: on the Competitive HUD's left line, in the gap under the health's bar (32 in, 13 up to its
    // middle, of 1920x1080). Any fps on draws this (no fps_location, no fps 2 counts, no fps 3 band); the font made
    // once, not each frame (it loads itself again after a restart)
    static UIFont font("verdana-14");
    const float  *vs = getHighResScale();
    const float   s  = UI_DesignScale(1920.0f, 1080.0f);

    font.setColor(currentfps > 23.94f ? (cl_greenfps->integer ? UGreen : UWhite) : currentfps > 18.0f ? UYellow : URed);
    font.Print(
        floorf(32.0f * s) / vs[0],
        floorf(m_frame.pos.y + m_frame.size.height - 13.0f * s - font.getHeight(vs) * 0.5f) / vs[1],
        va("FPS %d", (int)(currentfps + 0.5f)),
        -1,
        vs
    );
}

void View3D::Draw2D(void)
{
    if (!cls.no_menus) {
        DrawFades();
    }

    DrawLetterbox();

    if ((cl_debuggraph->integer || cl_timegraph->integer) && !cls.no_menus) {
        SCR_DrawDebugGraph();
    } else if (!cls.no_menus) {
        if (cge) {
            cge->CG_Draw2D();
        }

        // Changed: no prints under the Reloaded weapon and Esc menus (no HUD there); they run down there
        // as if drawn, so one that came under a menu isn't shown in full when it closes
        if (!UI_Menus_Covering()) {
            if (m_locationprint) {
                LocationPrint();
            } else {
                CenterPrint();
            }
        }
        // Added: the Competitive HUD's round banner
        UI_Extras_Draw2D();

        if (!cls.no_menus) {
            DrawSubtitleOverlay();
        }
    }

    if (fps->integer && !cls.no_menus) {
        DrawFPS();
    }
}

static float PrintOpacity(float remaining, float scale)
{
    float opacity;

    if (remaining > 3250) {
        opacity = 1.f - (remaining - 3250.f) / 750.f * scale;
    } else if (remaining >= 750) {
        opacity = 1.f;
    } else {
        opacity = remaining / 750.f * scale;
    }

    return Q_clamp_float(opacity, 0, 1);
}

void View3D::CenterPrint(void)
{
    const char *p;
    qhandle_t   mat;
    float       x, y;
    float       w, h;

    const float remaining = m_printTimer.Remaining(cls.realtime, cls.frametime);
    if (!remaining) {
        return;
    }

    p = Sys_LV_CL_ConvertString(m_printstring);
    const float opacity = PrintOpacity(remaining, m_printalpha);

    if (!m_print_mat) {
        // Changed: the Competitive HUD's boxed print
        UI_Extras_Print(p, opacity, -2, -2);
    } else if ((mat = m_print_mat->GetMaterial())) {
        vec4_t col {opacity, opacity, opacity, opacity};

        re.SetColor(col);

        w = re.GetShaderWidth(mat);
        h = re.GetShaderHeight(mat);
        x = (m_frame.pos.x + m_frame.size.width - w) * 0.5f;
        y = (m_frame.pos.y + m_frame.size.height - h) * 0.5f;

        re.DrawStretchPic(x, y, w, h, 0, 0, 1, 1, mat);
    }
}

void View3D::LocationPrint(void)
{
    const char *p;

    const float remaining = m_printTimer.Remaining(cls.realtime, cls.frametime);
    if (!remaining) {
        m_locationprint = false;
        return;
    }

    p = Sys_LV_CL_ConvertString(m_printstring);
    const float opacity = PrintOpacity(remaining, m_printalpha);

    // Changed: the Competitive HUD's boxed print
    UI_Extras_Print(p, opacity, m_x_coord, m_y_coord);
}

void View3D::DrawLetterbox(void)
{
    float  frac;
    vec4_t col;

    col[0] = col[1] = col[2] = 0;
    col[3]                   = 1;

    frac = (float)cl.snap.ps.stats[STAT_LETTERBOX] / MAX_LETTERBOX_SIZE;
    if (frac <= 0) {
        m_letterbox_active = false;
        return;
    }

    m_letterbox_active = true;
    re.SetColor(col);

    re.DrawBox(0.0, 0.0, m_screenframe.size.width, m_screenframe.size.height * frac);
    re.DrawBox(
        0.0,
        m_screenframe.size.height - m_screenframe.size.height * frac,
        m_screenframe.size.width,
        m_screenframe.size.height
    );
}

void View3D::DrawFades(void)
{
    // Changed in Reloaded
    //  a followed player watched through their eyes: their red flash too (cg_followeyes.c)
    const playerState_t *ps = CL_FollowEyesPlayerState();

    if (!ps) {
        ps = &cl.snap.ps;
    }

    if (ps->blend[3] > 0) {
        re.SetColor(ps->blend);
        if (ps->stats[STAT_ADDFADE]) {
            re.AddBox(0.0, 0.0, m_screenframe.size.width, m_screenframe.size.height);
        } else {
            re.DrawBox(0.0, 0.0, m_screenframe.size.width, m_screenframe.size.height);
        }
    }
}

void View3D::Draw(void)
{
    if (clc.state != CA_DISCONNECTED) {
        SCR_DrawScreenField();
    }

    set2D();

    Draw2D();
}

float avWidth = 0.0;

void View3D::InitSubtitle(void)
{
    float totalWidth;

    for (int i = 0; i < 4; i++) {
        subs[i]  = Cvar_Get(va("subtitle%d", i), "", 0);
        teams[i] = Cvar_Get(va("subteam%d", i), "0", 0);
        Q_strncpyz(oldStrings[i], subs[i]->string, sizeof(oldStrings[i]));
        subtitleTimers[i].Start(cls.realtime, 4000.0f);
    }

    totalWidth = 0.0;
    for (char j = 'A'; j <= 'Z'; j++) {
        totalWidth += m_font->getCharWidth(j);
    }

    avWidth = totalWidth / 26.0;
}

// a subtitle's next piece to lay out: a word and the spaces or dashes after it (a character below a space alone), 0 at
// the end; what UIFont's two-byte word count (gone) gave for the games' one-byte fonts
static int UI_SubtitleWord(const char *text)
{
    const unsigned char *p = (const unsigned char *)text;
    int                  len;

    if (!p[0]) {
        return 0;
    }
    if (p[0] < ' ') {
        return 1;
    }
    for (len = 1; p[len] >= ' ' && !((p[len - 1] == ' ' || p[len - 1] == '-') && p[len] != ' ' && p[len] != '-'); len++) {
    }
    return len;
}

void View3D::DrawSubtitleOverlay(void)
{
    static cvar_t *subAlpha;
    float          fadeTime[MAX_SUBTITLES];
    int            i;
    float          minX, maxX;
    int            line;
    bool           anyActive = false;

    for (i = 0; i < MAX_SUBTITLES; i++) {
        if (strcmp(oldStrings[i], subs[i]->string)) {
            subtitleTimers[i].Start(cls.realtime, 2500 * ((strlen(subs[i]->string) / 68) + 1.f) + 1500);
            Q_strncpyz(oldStrings[i], subs[i]->string, sizeof(oldStrings[i]));
        }

        fadeTime[i] = subtitleTimers[i].Remaining(cls.realtime);
        if (!fadeTime[i]) {
            // Clear the subtitle
            oldStrings[i][0] = 0;

            if (subs[i]->string && subs[i]->string[0]) {
                Cvar_Set(va("subtitle%d", i), "");
            }
            continue;
        }

        anyActive = true;
        if (fadeTime[i] > subtitleTimers[i].Life() - 750.f) {
            alpha[i] = 1.f - (fadeTime[i] - (subtitleTimers[i].Life() - 750.f)) / 750.f;
        } else if (fadeTime[i] < 750) {
            alpha[i] = fadeTime[i] / 750.f;
        } else {
            alpha[i] = 1.f;
        }
    }

    if (!anyActive) {
        return;
    }

    if (!subAlpha) {
        subAlpha = Cvar_Get("subAlpha", "0.5", 0);
    }

    setFont("facfont-20");
    m_font->setColor(URed);

    minX = m_screenframe.size.height - m_font->getHeight(getHighResScale()) * 10;
    maxX = ((m_frame.pos.x + m_frame.size.width) - (m_frame.pos.x + m_frame.size.width) * 0.2f) / getHighResScale()[0];
    line = 0;

    for (i = 0; i < MAX_SUBTITLES; i++) {
        if (fadeTime[i] <= 0) {
            continue;
        }

        if (m_font->getWidth(subs[i]->string, sizeof(oldStrings[i])) > maxX) {
            char  buf[2048];
            char *c;
            char *end;
            char *start;
            float total;
            float width;
            int   blockcount;

            c = subs[i]->string;

            total  = 0;
            end    = NULL;
            start  = buf;
            buf[0] = 0;

            while (*c) {
                blockcount = UI_SubtitleWord(c);
                if (!blockcount) {
                    break;
                }

                width = m_font->getWidth(c, blockcount);

                if (total + width > maxX) {
                    m_font->setColor(UColor(0, 0, 0, alpha[i] * subAlpha->value));
                    m_font->Print(
                        18,
                        (m_font->getHeight(getHighResScale()) * line + minX + 1.f) / getHighResScale()[1],
                        buf,
                        -1,
                        getHighResScale()
                    );

                    m_font->setColor(UColor(1, 1, 1, alpha[i] * subAlpha->value));
                    m_font->Print(
                        20,
                        (m_font->getHeight(getHighResScale()) * line + minX) / getHighResScale()[1],
                        buf,
                        -1,
                        getHighResScale()
                    );

                    line++;

                    total = 0;
                    start = buf;
                }

                end = start + blockcount + 1;
                if (end > buf + MAX_STRING_CHARS) {
                    Com_DPrintf("ERROR - word longer than possible line\n");
                    break;
                }

                memcpy(start, c, blockcount);
                start += blockcount;
                total += width;
                *start = 0;

                c += blockcount;
            }

            m_font->setColor(UColor(0, 0, 0, alpha[i] * subAlpha->value));
            m_font->Print(
                18,
                (m_font->getHeight(getHighResScale()) * line + minX + 1.f) / getHighResScale()[1],
                buf,
                -1,
                getHighResScale()
            );

            m_font->setColor(UColor(1, 1, 1, alpha[i] * subAlpha->value));
            m_font->Print(
                20,
                (m_font->getHeight(getHighResScale()) * line + minX) / getHighResScale()[1],
                buf,
                -1,
                getHighResScale()
            );
            line++;
        } else {
            m_font->setColor(UColor(0, 0, 0, alpha[i] * subAlpha->value));
            m_font->Print(
                18,
                (m_font->getHeight(getHighResScale()) * line + minX + 1.f) / getHighResScale()[1],
                subs[i]->string,
                -1,
                getHighResScale()
            );

            m_font->setColor(UColor(1, 1, 1, alpha[i] * subAlpha->value));
            m_font->Print(
                20,
                (m_font->getHeight(getHighResScale()) * line + minX) / getHighResScale()[1],
                subs[i]->string,
                -1,
                getHighResScale()
            );

            line++;
        }
    }
}

void View3D::ClearCenterPrint(void)
{
    m_printTimer = {};
}

qboolean View3D::LetterboxActive(void)
{
    return m_letterbox_active;
}
