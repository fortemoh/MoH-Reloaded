/*
===========================================================================
Copyright (C) 2023-2024 the OpenMoHAA team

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

// tr_sun_flare.cpp: Sun flares

#include "tr_local.h"

#define MAX_FLARES 20

class flare_s
{
public:
    float     size;
    float     where;
    shader_t *shader;
    float     alphascale;
};

class lens_flare
{
public:
    float dot_min;
    float fullscale;

    // List of flares
    int     num_flares;
    flare_s flares[MAX_FLARES];

    shader_t *fullscreen;
    int       fullfade;
    qboolean  blend_active;

    // Flare location
    vec3_t trace_v;
    vec3_t v;

    // Color and alpha
    vec3_t color;
    float  alpha;

    // Screen projection
    vec2_t screen;
    float  dot;

    int   lasttime;
    float lastbright;

    // Whether or not it's inside a portal sky
    bool inportalsky;

    qboolean initted;

public:
    lens_flare()
    {
        color[0] = 1.0;
        color[1] = 1.0;
        color[2] = 1.0;
        alpha    = 1.0;
        initted  = false;
    }

    bool CheckRange();
    bool CheckRay();
    bool ScreenCalc();
    void Try(shader_t *corona = nullptr);
    void Draw(float brightness, bool fading = false);
    void DrawQuad(shader_t *shader, const vec2_t center, float size, float opacity);
    void Init(const char *which);
    void ScreenBlend();
    void SetVect(const float *vect);

    void SetColor(const float *c) { VectorCopy(c, color); }
};

class sun_flare_class : public lens_flare
{
public:
    bool SunCheckRay();
    void SunTry();
};

static lens_flare      torches, dlights;
static sun_flare_class sunFlare;
static shader_t       *coronaShader;

void lens_flare::SetVect(const float *vect)
{
    // The queued view already places the camera in the sky portal.
    // Only the sky visibility trace needs the player's world coordinates.
    VectorCopy(vect, v);
    if (inportalsky) {
        vec3_t offset, direction;
        VectorSubtract(vect, backEnd.viewParms.ori.origin, offset);
        VectorRotate(offset, backEnd.viewParms.ori.axis, direction);
        MatrixTransformVector(direction, backEnd.refdef.viewaxis, offset);
        VectorNormalize(offset);
        VectorMA(backEnd.refdef.vieworg, 16384, offset, trace_v);
    } else {
        VectorCopy(vect, trace_v);
    }
}

bool lens_flare::CheckRange()
{
    vec3_t diff;

    VectorSubtract(v, backEnd.viewParms.ori.origin, diff);
    VectorNormalizeFast(diff);
    dot = DotProduct(backEnd.viewParms.ori.axis[0], diff);

    return dot > dot_min;
}

bool lens_flare::CheckRay()
{
    trace_t trace;

    const float *start = inportalsky ? backEnd.refdef.vieworg : backEnd.viewParms.ori.origin;
    ri.CM_BoxTrace(&trace, start, trace_v, vec3_origin, vec3_origin, 0, CONTENTS_SOLID, qfalse);
    if (inportalsky) {
        return (trace.surfaceFlags & SURF_SKY) != 0;
    }

    return trace.fraction == 1.0;
}

bool lens_flare::ScreenCalc()
{
    vec4_t eye, clip;
    R_TransformModelToClip(v, backEnd.viewParms.world.modelMatrix, backEnd.viewParms.projectionMatrix, eye, clip);

    // The sun and coronas still use offscreen positions.
    screen[0] = clip[0] / clip[3];
    screen[1] = clip[1] / clip[3];
    for (int i = 0; i < 3; i++) {
        if (clip[i] >= clip[3] || clip[i] <= -clip[3]) {
            return false;
        }
    }
    return true;
}

void lens_flare::Try(shader_t *corona)
{
    // A corona can extend onto the screen even when its center is outside.
    const bool onscreen = ScreenCalc();
    if (!onscreen && !corona) {
        return;
    }
    const bool flare = CheckRange() && onscreen;
    const bool sprite = corona && dot > 0;
    if ((!flare && !sprite) || !CheckRay()) {
        return;
    }
    if (flare) {
        Draw((dot - dot_min) / (1.0 - dot_min));
    }
    if (sprite) {
        DrawQuad(corona, screen, r_lightcoronasize->value, alpha);
    }
}

void lens_flare::Draw(float brightness, bool fading)
{
    vec2_t diff, point;
    VectorScale2D(screen, -2.0, diff);
    for (int i = 0; i < num_flares; ++i) {
        const flare_s &flare = flares[i];
        VectorMA2D(screen, flare.where, diff, point);
        DrawQuad(flare.shader, point, flare.size, brightness * alpha * flare.alphascale);
    }
    if (!fading) {
        lasttime     = backEnd.refdef.time;
        blend_active = true;
        lastbright   = Square(brightness) * Square(brightness) * fullscale;
    }
}

void lens_flare::DrawQuad(shader_t *shader, const vec2_t center, float size, float opacity)
{
    RB_Color4f(color[0], color[1], color[2], opacity);
    RB_StreamBegin(shader);
    RB_Texcoord2f(0.0, 0.0);
    RB_Vertex2f(center[0] - size, center[1] + size);
    RB_Texcoord2f(1.0, 0.0);
    RB_Vertex2f(center[0] + size, center[1] + size);
    RB_Texcoord2f(0.0, 1.0);
    RB_Vertex2f(center[0] - size, center[1] - size);
    RB_Texcoord2f(1.0, 1.0);
    RB_Vertex2f(center[0] + size, center[1] - size);
    RB_StreamEnd();
}

void lens_flare::ScreenBlend()
{
    float alpha;
    int   timediff;

    if (!fullscreen || !blend_active) {
        return;
    }

    timediff = backEnd.refdef.time - lasttime;
    if (timediff > fullfade) {
        blend_active = false;
        return;
    }

    alpha = (float)(fullfade - timediff) / fullfade * lastbright;
    if (alpha <= 0.0001) {
        blend_active = false;
        return;
    }

    RB_Color4f(1.0, 1.0, 1.0, alpha);

    RB_StreamBegin(fullscreen);
    RB_Vertex2f(-1.0, -1.0);
    RB_Vertex2f(1.0, -1.0);
    RB_Vertex2f(-1.0, 1.0);
    RB_Vertex2f(1.0, 1.0);

    RB_StreamEnd();
}

class tmpRiFile
{
private:
    bool  file_exists;
    void *buf;

public:
    tmpRiFile()
    {
        file_exists = false;
        buf         = NULL;
    }

    ~tmpRiFile() { close(); }

    int open(const char *which, void **buffer)
    {
        close();

        if (ri.FS_ReadFile(which, buffer) != -1) {
            file_exists = true;
            buf         = *buffer;
        }

        return file_exists;
    }

    bool exists() const { return file_exists; }

    void close()
    {
        if (file_exists) {
            ri.FS_FreeFile(buf);
            file_exists = false;
        }
    }
};

void lens_flare::Init(const char *which)
{
    char       *file;
    const char *token;
    tmpRiFile   theFile;

    initted = false;
    theFile.open("global/lensflaredefs.txt", (void **)&file);

    if (!theFile.exists()) {
        ri.Printf(PRINT_WARNING, "WARNING: Could not open lens flare info file!\n");
        return;
    }

    while ((token = COM_ParseExt(&file, qtrue))) {
        if (!file) {
            ri.Printf(PRINT_WARNING, "WARNING: could not find begin for section '%s' in lensflares\n", which);
            return;
        }

        if (!Q_stricmp(token, "begin")) {
            token = COM_ParseExt(&file, qfalse);
            if (!Q_stricmp(token, which)) {
                break;
            }
        }
    }

    dot_min      = 0.8f;
    fullscale    = 0.7f;
    num_flares   = 0;
    fullscreen   = NULL;
    initted      = true;
    fullfade     = 0;
    blend_active = false;

    while ((token = COM_ParseExt(&file, qtrue))) {
        if (!file) {
            ri.Printf(PRINT_WARNING, "WARNING: could not find end for section '%s' in lensflares\n", which);
            break;
        }

        if (!Q_stricmp(token, "dot_min")) {
            token = COM_ParseExt(&file, qfalse);
            if (!token[0]) {
                ri.Printf(PRINT_WARNING, "WARNING: invalid dot_min in lensflares\n");
                continue;
            }
            dot_min = atof(token);
        } else if (!Q_stricmp(token, "flare")) {
            assert(num_flares < MAX_FLARES);

            flares[num_flares].alphascale = 1.0;

            token = COM_ParseExt(&file, qfalse);
            if (!token[0]) {
                ri.Printf(PRINT_WARNING, "WARNING: no flare arg 1 for flare '%d' in lensflares\n", num_flares);
                continue;
            }
            flares[num_flares].size = atof(token);

            token = COM_ParseExt(&file, qfalse);
            if (!token[0]) {
                ri.Printf(PRINT_WARNING, "WARNING: no flare arg 2 for flare '%d' in lensflares\n", num_flares);
                continue;
            }
            flares[num_flares].where = atof(token);

            token = COM_ParseExt(&file, qfalse);
            if (!token[0]) {
                ri.Printf(PRINT_WARNING, "WARNING: no flare arg 3 for flare '%d' in lensflares\n", num_flares);
                continue;
            }
            flares[num_flares].shader = R_FindShader(token, -1, qfalse, qfalse, qfalse, qfalse);

            token = COM_ParseExt(&file, qfalse);
            if (token[0]) {
                flares[num_flares].alphascale = atof(token);
            }

            num_flares++;
        } else if (!Q_stricmp(token, "fullscale")) {
            token = COM_ParseExt(&file, qfalse);
            if (!token[0]) {
                ri.Printf(PRINT_WARNING, "WARNING: no arg for fullscale, assuming default (in lensflares)\n");
                continue;
            }
            fullscale = atof(token);
        } else if (!Q_stricmp(token, "fullscreen")) {
            token = COM_ParseExt(&file, qfalse);
            if (!token[0]) {
                ri.Printf(PRINT_WARNING, "WARNING: no arg for fullsreen in lensflares\n");
                continue;
            }
            fullscreen = R_FindShader(token, -1, qfalse, qfalse, qfalse, qfalse);
        } else if (!Q_stricmp(token, "fullfade")) {
            token = COM_ParseExt(&file, qfalse);
            if (!token[0]) {
                ri.Printf(PRINT_WARNING, "WARNING: no arg for fullfade in lensflares\n");
                continue;
            }
            fullfade = atof(token);
        } else if (!Q_stricmp(token, "end")) {
            break;
        }
    }

    if (!num_flares) {
        ri.Printf(PRINT_WARNING, "WARNING: no lensflares defined!\n");
    }
    lasttime = backEnd.refdef.time - fullfade;
}

static void R_DrawSunFlare()
{
    if (!s_sun.exists) {
        return;
    }
    if (!sunFlare.initted) {
        if (!s_sun.szFlareName[0]) {
            return;
        }
        if (Q_stricmp(s_sun.szFlareName, "none")) {
            sunFlare.Init(s_sun.szFlareName);
        }
    }

    if (!sunFlare.initted) {
        s_sun.szFlareName[0] = 0;
        return;
    }

    if (!sunFlare.num_flares) {
        return;
    }

    VectorMA(backEnd.viewParms.ori.origin, 16384, s_sun.flaredirection, sunFlare.trace_v);
    VectorMA(backEnd.viewParms.ori.origin, 128, s_sun.flaredirection, sunFlare.v);

    sunFlare.SunTry();
}

static void R_DrawSunFlareBlend()
{
    if (!s_sun.exists) {
        return;
    }
    if (!sunFlare.initted) {
        return;
    }

    sunFlare.ScreenBlend();
}

void R_DrawLensFlares()
{
    int i;

    mbPushMatrix();
    mbLoadIdentity();
    mbMatrixMode(MB_PROJECTION);
    mbPushMatrix();
    mbLoadIdentity();
    mbOrtho(-1.0, 1.0, -1.0, 1.0, -99999.0, 99999.0);

    tess.no_global_fog = true;
    R_DrawSunFlare();

    for (i = 0; i < backEnd.refdef.num_entities; i++) {
        const refEntity_t &ent = backEnd.refdef.entities[i].e;
        const bool sky = (ent.renderfx & RF_SKYENTITY) != 0;
        if (!(ent.renderfx & (RF_LENSFLARE | RF_VIEWLENSFLARE)) || sky != bool(backEnd.viewParms.isPortalSky)) {
            continue;
        }
        vec3_t rgb;
        for (int j = 0; j < 3; ++j) {
            rgb[j] = ent.shaderRGBA[j] / 255.0;
        }
        if (ent.renderfx & RF_LENSFLARE) {
            dlights.inportalsky = sky;
            dlights.SetVect(ent.origin);
            dlights.SetColor(rgb);
            dlights.Try(coronaShader);
        }
        if (ent.renderfx & RF_VIEWLENSFLARE) {
            torches.inportalsky = sky;
            torches.SetVect(ent.origin);
            torches.SetColor(rgb);
            torches.Try();
        }
    }

    for (i = 0; i < backEnd.refdef.num_dlights; i++) {
        if ((backEnd.refdef.dlights[i].type & dlighttype_t::lensflare)
            || (backEnd.refdef.dlights[i].type & dlighttype_t::additive)) {
            dlights.inportalsky = false;
            dlights.SetVect(backEnd.refdef.dlights[i].origin);
            dlights.SetColor(backEnd.refdef.dlights[i].color);

            dlights.Try(coronaShader);
        }
    }

    R_DrawSunFlareBlend();
    tess.no_global_fog = qfalse;

    mbPopMatrix();
    mbMatrixMode(MB_MODELVIEW);
    mbPopMatrix();
}

void R_InitLensFlare()
{
    torches.Init("entity");
    dlights.Init("dlight");
    coronaShader = R_FindShader("textures/sprites/corona", -1, qfalse, qfalse, qfalse, qfalse);
    sunFlare.initted = false;
}

bool sun_flare_class::SunCheckRay()
{
    mnode_t *pViewLeaf;
    trace_t  trace;

    pViewLeaf = R_PointInLeaf(backEnd.viewParms.ori.origin);

    if (pViewLeaf->area == -1 || !tr.world->vis || tr.sSunLight.leaf != (mnode_s *)-1
        || pViewLeaf->numlights && pViewLeaf->lights[0] == &tr.sSunLight) {
        ri.CM_BoxTrace(
            &trace, backEnd.viewParms.ori.origin, trace_v, vec3_origin, vec3_origin, 0, CONTENTS_SOLID, qfalse
        );

        if (trace.surfaceFlags & SURF_SKY) {
            return true;
        }
    }

    return false;
}

void sun_flare_class::SunTry()
{
    float alpha;
    bool bDrawingFade = false;

    if (!CheckRange()) {
        return;
    }

    if (SunCheckRay()) {
        alpha = (dot - dot_min) / (1.0 - dot_min);
    } else {
        int timediff;

        if (!fullscreen) {
            return;
        }
        if (!blend_active) {
            return;
        }

        timediff = backEnd.refdef.time - lasttime;
        alpha    = (float)(fullfade - timediff) / fullfade * lastbright;

        if (alpha <= 0.0001) {
            return;
        }

        bDrawingFade = true;
    }

    ScreenCalc();
    Draw(alpha, bDrawingFade);
}
