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
// Nature effects

#include "cg_local.h"
#include "cg_commands.h"

cvar_t *cg_rain;
cvar_t *cg_rain_drawcoverage;

void RainTouch(ctempmodel_t *ct, trace_t *trace)
{
    Vector norm, neworg;

    if (!cgs.media.splashSpriteModel) {
        cgs.media.splashSpriteModel = cgi.R_RegisterModel("splash_z.spr");
    }
    ct->ent.hModel    = cgs.media.splashSpriteModel;
    ct->cgd.velocity  = vec_zero;
    ct->cgd.accel     = vec_zero;
    ct->killTime      = cg.time + 400;
    norm              = trace->plane.normal;
    norm.x            = -norm.x;
    norm.y            = -norm.y;
    ct->cgd.angles    = norm.toAngles();
    ct->ent.scale     = 0.3f;
    ct->cgd.scaleRate = 4.0;
    ct->cgd.flags |= T_FADE;

    neworg = trace->endpos + norm * 0.2f;
    VectorCopy(neworg, ct->ent.origin);
}

void ClientGameCommandManager::RainTouch(Event *ev)
{
    // Nothing to do
}

void ClientGameCommandManager::InitializeRainCvars()
{
    int i;

    cg_rain = cgi.Cvar_Get("cg_rain", "1", CVAR_ARCHIVE);
    cg_rain_drawcoverage =
        cgi.Cvar_Get("cg_rain_drawcoverage", "0", CVAR_SAVEGAME | CVAR_RESETSTRING | CVAR_SYSTEMINFO);

    cg.rain.density    = 0.0;
    cg.rain.speed      = 2048.0f;
    cg.rain.length     = 90.0f;
    cg.rain.min_dist   = 512.0f;
    cg.rain.width      = 1.0f;
    cg.rain.speed_vary = 512;
    cg.rain.slant      = 50;

    for (i = 0; i < MAX_RAIN_SHADERS; i++) {
        cg.rain.shader[i][0] = 0;
    }

    cg.rain.numshaders = 0;
}

static char      cg_rainCachedNames[16][MAX_QPATH];
static qhandle_t cg_rainCachedHandles[16];
static int       cg_rainCachedCount = 0;

void CG_ResetNatureCaches(void)
{
    cg_rainCachedCount = 0;
}

void CG_Rain(centity_t *cent)
{
    int         iLife;
    vec3_t      mins, maxs;
    vec3_t      vOmins, vOmaxs, vOe;
    float       fcolor[4];
    vec3_t      vStart, vEnd;
    int         iNumSpawn;
    int         i;
    int         iRandom;
    float       fDensity;
    vec3_t      vLength;
    const char *shadername;

    fcolor[0] = 1.0;
    fcolor[1] = 1.0;
    fcolor[2] = 1.0;
    fcolor[3] = 1.0;

    if (!cg_rain->integer || paused->integer) {
        return;
    }

    cgi.R_ModelBounds(cgs.inlineDrawModel[cent->currentState.modelindex], mins, maxs);

    // Fixed in 2.0
    //  Use cg.refdef.vieworg instead of cg.snap.ps.origin

    vOmins[0] = mins[0] + cent->lerpOrigin[0];
    if (vOmins[0] < cg.refdef.vieworg[0] - cg.rain.min_dist) {
        vOmins[0] = cg.refdef.vieworg[0] - cg.rain.min_dist;
    }

    vOmins[1] = mins[1] + cent->lerpOrigin[1];
    if (vOmins[1] < cg.refdef.vieworg[1] - cg.rain.min_dist) {
        vOmins[1] = cg.refdef.vieworg[1] - cg.rain.min_dist;
    }

    vOmins[2] = mins[2] + cent->lerpOrigin[2];

    vOmaxs[0] = maxs[0] + cent->lerpOrigin[0];
    if (vOmaxs[0] > cg.refdef.vieworg[0] + cg.rain.min_dist) {
        vOmaxs[0] = cg.refdef.vieworg[0] + cg.rain.min_dist;
    }

    vOmaxs[1] = maxs[1] + cent->lerpOrigin[1];
    if (vOmaxs[1] > cg.refdef.vieworg[1] + cg.rain.min_dist) {
        vOmaxs[1] = cg.refdef.vieworg[1] + cg.rain.min_dist;
    }

    vOmaxs[2] = maxs[2] + cent->lerpOrigin[2];

    if (vOmins[0] > vOmaxs[0]) {
        return;
    }

    if (vOmins[1] > vOmaxs[1]) {
        return;
    }

    if (cg_rain_drawcoverage->integer) {
        cgi.R_DebugLine(
            Vector(vOmins[0], vOmins[1], vOmins[2]), Vector(vOmaxs[0], vOmins[1], vOmins[2]), 1.0, 0.0, 0.0, 1.0
        );

        cgi.R_DebugLine(
            Vector(vOmaxs[0], vOmins[1], vOmins[2]), Vector(vOmaxs[0], vOmaxs[1], vOmins[2]), 1.0, 0.0, 0.0, 1.0
        );

        cgi.R_DebugLine(
            Vector(vOmaxs[0], vOmaxs[1], vOmins[2]), Vector(vOmins[0], vOmaxs[1], vOmins[2]), 1.0, 0.0, 0.0, 1.0
        );

        cgi.R_DebugLine(
            Vector(vOmins[0], vOmaxs[1], vOmins[2]), Vector(vOmins[0], vOmins[1], vOmins[2]), 1.0, 0.0, 0.0, 1.0
        );
    }

    // Added: the drops spawn at most every 7 ms, so on every frame at com_maxfps's
    //  default of 125, uneven ones too: what a frame has over counts for the next.
    //  They spawned on every frame, so a higher frame rate made denser rain or snow,
    //  up to MAX_BEAMS drops, each a polygon in every frame
    static int lastFrame, elapsed;

    if (cg.clientFrame != lastFrame) { // once a frame, for all the rain in the map
        lastFrame = cg.clientFrame;
        if (elapsed >= 7) {
            elapsed -= 7;
        }
        elapsed = Q_max(0, Q_min(elapsed + cg.frametime, 2 * 7));
    }
    if (elapsed < 7) {
        return;
    }

    auto clampFiniteInt = [](double val, int minVal, int maxVal) -> int {
        if (!isfinite(val) || val <= (double)minVal) {
            return minVal;
        }
        if (val >= (double)maxVal) {
            return maxVal;
        }
        return (int)val;
    };
    VectorSubtract(vOmaxs, vOmins, vOe);
    fDensity  = cg.rain.density / 200.0;
    iNumSpawn = clampFiniteInt((vOe[0] > 0.0f && vOe[1] > 0.0f) ? sqrt((double)vOe[0] * (double)vOe[1]) * fDensity : 0.0, 0, MAX_BEAMS);

    int rangeX    = clampFiniteInt((double)vOe[0] + 1.0, 1, INT_MAX);
    int rangeY    = clampFiniteInt((double)vOe[1] + 1.0, 1, INT_MAX);
    int rangeZ    = clampFiniteInt((double)vOe[2] + 1.0, 1, INT_MAX);
    int slant     = Q_max(1, cg.rain.slant);
    int speedVary = Q_max(1, cg.rain.speed_vary);

    iRandom = rand();

    if (cg.rain.numshaders > 0 && cg.rain.numshaders <= MAX_RAIN_SHADERS) {
        shadername = cg.rain.shader[iRandom % cg.rain.numshaders];
    } else {
        shadername = cg.rain.shader[0];
    }

    // Cache rain shader handles across frames (reset explicitly in CG_PrepRefresh).
    qhandle_t rainShader = 0;
    {
        qboolean found = qfalse;
        for (int s = 0; s < cg_rainCachedCount; ++s) {
            if (!strcmp(cg_rainCachedNames[s], shadername)) {
                rainShader = cg_rainCachedHandles[s];
                found      = qtrue;
                break;
            }
        }
        if (!found) {
            rainShader = cgi.R_RegisterShader(shadername);
            if (cg_rainCachedCount < 16) {
                Q_strncpyz(cg_rainCachedNames[cg_rainCachedCount], shadername, MAX_QPATH);
                cg_rainCachedHandles[cg_rainCachedCount] = rainShader;
                cg_rainCachedCount++;
            }
        }
    }

    for (i = 0; i < iNumSpawn; ++i) {
        double denom;

        vStart[0] = (float)(iRandom % rangeX) + vOmins[0];
        iRandom   = ((214013u * iRandom + 2531011) >> 16) & 0x7FFF;
        vStart[1] = (float)(iRandom % rangeY) + vOmins[1];
        if (cg_protocol >= PROTOCOL_MOHTA_MIN) {
            // Fixed in 2.0
            //  Use random height instead of the max height to avoid waiting for it to fall down
            iRandom   = ((214013u * iRandom + 2531011) >> 16) & 0x7FFF;
            vStart[2] = (float)(iRandom % rangeZ) + vOmins[2];
        } else {
            vStart[2] = vOmaxs[2];
        }

        VectorSubtract(cg.refdef.vieworg, vStart, vLength);
        vLength[2] = 0;

        if (VectorLengthSquared(vLength) > Square(cg.rain.min_dist)) {
            continue;
        }

        vEnd[0] = (float)(iRandom % slant) + vStart[0] + vss_wind_x->value;
        iRandom = ((214013u * iRandom + 2531011) >> 16) & 0x7FFF;
        vEnd[1] = (float)(iRandom % slant) + vStart[1] + vss_wind_y->value;
        vEnd[2] = vOmins[2];

        // Fixed in 2.0
        //  Use individual particle's origin to determine the life rather than the bounding box
        denom = (double)(iRandom % speedVary) + (double)cg.rain.speed;
        if (!isfinite(denom) || denom <= 0.0) {
            denom = 1.0;
        }
        iLife = clampFiniteInt(
            ((double)vStart[2] - (double)vOmins[2]) / denom * 1000.0,
            0,
            cg_protocol >= PROTOCOL_MOHTA_MIN ? 10000 : INT_MAX
        );

        CG_CreateRainDrop(vStart, vEnd, cg.rain.width, iLife, rainShader, fcolor, cg.rain.length);
    }
}
