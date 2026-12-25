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

// tr_sphere_shade.cpp -- sphere shade

#include "tr_local.h"

typedef struct gatheredLight_s {
    spherel_t       *pLight;
    float            fIntensity;
    gatheredLight_s *pPrev;
    gatheredLight_s *pNext;
} gatheredLight_t;

vec3_t          spheredef[6];
suninfo_t       s_sun;
static vec3_t   ambientlight;
static qboolean bEntityOverbright;
static int      iEntityLightingMax;
static int      light_reference_count = 0; // the front end's (R_SphereLightEntity, R_GatherLightSources)

const float one_half_root  = 0.70710678118654752440084436210485f;
const float one_third_root = 0.57735026918962576450914878050196f;

static vec3_t offsets[26] = {
    {1.0,             0.0,             0.0            },
    {-1.0,            0.0,             0.0            },
    {0.0,             1.0,             0.0            },
    {0.0,             -1.0,            0.0            },
    {0.0,             0.0,             1.0            },
    {0.0,             0.0,             -1.0           },
    {one_half_root,   one_half_root,   0.0            },
    {one_half_root,   -one_half_root,  0.0            },
    {-one_half_root,  one_half_root,   0.0            },
    {-one_half_root,  -one_half_root,  0.0            },
    {one_half_root,   0.0,             one_half_root  },
    {one_half_root,   0.0,             -one_half_root },
    {-one_half_root,  0.0,             one_half_root  },
    {-one_half_root,  0.0,             -one_half_root },
    {0.0,             one_half_root,   one_half_root  },
    {0.0,             one_half_root,   -one_half_root },
    {0.0,             -one_half_root,  one_half_root  },
    {0.0,             -one_half_root,  -one_half_root },
    {one_third_root,  one_third_root,  one_third_root },
    {one_third_root,  one_third_root,  -one_third_root},
    {one_third_root,  -one_third_root, one_third_root },
    {one_third_root,  -one_third_root, -one_third_root},
    {-one_third_root, one_third_root,  one_third_root },
    {-one_third_root, one_third_root,  -one_third_root},
    {-one_third_root, -one_third_root, one_third_root },
    {-one_third_root, -one_third_root, -one_third_root}
};

int compare_light_intensities(const void *p1, const void *p2)
{
    return *(int *)&((const reallightinfo_t *)p2)->fIntensity - *(int *)&((const reallightinfo_t *)p1)->fIntensity;
}

static void RB_OptimizeLights()
{
    static int iCubeBuildInfo[24][9] = {
        {0, 1, 2, 1,  1,  0, 6,  10, 18},
        {0, 1, 2, 1,  -1, 0, 6,  11, 19},
        {0, 1, 2, -1, 1,  0, 7,  10, 20},
        {0, 1, 2, -1, -1, 0, 7,  11, 21},
        {0, 1, 2, -1, -1, 1, 8,  12, 22},
        {0, 1, 2, -1, 1,  1, 8,  13, 23},
        {0, 1, 2, 1,  -1, 1, 9,  12, 24},
        {0, 1, 2, 1,  1,  1, 9,  13, 25},
        {1, 0, 2, 1,  1,  2, 6,  14, 18},
        {1, 0, 2, 1,  -1, 2, 6,  15, 19},
        {1, 0, 2, -1, -1, 3, 7,  16, 20},
        {1, 0, 2, -1, 1,  3, 7,  17, 21},
        {1, 0, 2, -1, 1,  2, 8,  14, 22},
        {1, 0, 2, -1, -1, 2, 8,  15, 23},
        {1, 0, 2, 1,  -1, 3, 9,  16, 24},
        {1, 0, 2, 1,  1,  3, 9,  17, 25},
        {2, 1, 0, 1,  1,  4, 14, 10, 18},
        {2, 1, 0, -1, -1, 5, 15, 11, 19},
        {2, 1, 0, -1, 1,  4, 16, 10, 20},
        {2, 1, 0, 1,  -1, 5, 17, 11, 21},
        {2, 1, 0, 1,  -1, 4, 14, 12, 22},
        {2, 1, 0, -1, 1,  5, 15, 13, 23},
        {2, 1, 0, -1, -1, 4, 16, 12, 24},
        {2, 1, 0, 1,  1,  5, 17, 13, 25}
    };
    int    i, j;
    int    nCubeMapLights;
    float  fMaxIntensity;
    vec3_t cubecolor[26];
    vec3_t colorout;
    float(*cube)[3][4];
    reallightinfo_t *pLight;

    nCubeMapLights = 0;

    // FIXME: re-enable when cubemap light is fixed
#if 0
    if (backEnd.currentSphere->numRealLights > 2) {
        qsort(
            backEnd.currentSphere->light,
            backEnd.currentSphere->numRealLights,
            sizeof(reallightinfo_t),
            compare_light_intensities
        );

        for (i = 0; i < backEnd.currentSphere->numRealLights && i < r_entlight_maxcalc->integer; i++) {
            pLight = &backEnd.currentSphere->light[i];

            if (pLight->fIntensity < r_entlight_cubelevel->value
                || pLight->fIntensity * r_entlight_cubefraction->value > pLight->fIntensity) {
                break;
            }
        }

        nCubeMapLights = backEnd.currentSphere->numRealLights - i;
        if (nCubeMapLights <= 1) {
            nCubeMapLights = 0;
        }
    }
#endif

    backEnd.currentSphere->bUsesCubeMap = nCubeMapLights > 0;
    if (backEnd.currentSphere->bUsesCubeMap) {
        for (i = 0; i < 26; i++) {
            float  fDot;
            vec3_t v;

            colorout[0] = backEnd.currentSphere->ambient.level[0];
            colorout[1] = backEnd.currentSphere->ambient.level[1];
            colorout[2] = backEnd.currentSphere->ambient.level[2];

            for (j = backEnd.currentSphere->numRealLights - nCubeMapLights; j < backEnd.currentSphere->numRealLights;
                 j++) {
                pLight = &backEnd.currentSphere->light[j];

                switch (pLight->eType) {
                case LIGHT_SPOT:
                    {
                        fDot = DotProduct(pLight->vDirection, offsets[i]);
                        if (fDot > 0) {
                            float fProjSquared;
                            float fDistSquared;

                            VectorSubtract(pLight->vOrigin, backEnd.currentSphere->origin, v);
                            fProjSquared  = Square(DotProduct(v, pLight->vDirection));
                            fDistSquared  = VectorLengthSquared(v);
                            fMaxIntensity = (pLight->fSpotConst - fDistSquared / fProjSquared) * pLight->fSpotScale;
                            if (fMaxIntensity > 0) {
                                fDot /= fDistSquared;
                                if (fMaxIntensity < 1) {
                                    fDot *= fMaxIntensity;
                                }

                                VectorMA(colorout, fDot, pLight->color, colorout);
                            }
                        }
                    }
                    break;
                case LIGHT_SPOT_FAST:
                    fDot = DotProduct(pLight->vDirection, offsets[i]);
                    if (fDot > 0) {
                        float fDistSquared;

                        VectorSubtract(pLight->vOrigin, backEnd.currentSphere->origin, v);
                        fDistSquared = VectorLengthSquared(v);

                        fDot /= fDistSquared;
                        VectorMA(colorout, fDot, pLight->color, colorout);
                    }
                    break;
                case LIGHT_DIRECTIONAL:
                    fDot = DotProduct(pLight->vDirection, offsets[i]);
                    if (fDot > 0) {
                        VectorMA(colorout, fDot, pLight->color, colorout);
                    }
                    break;
                case LIGHT_POINT:
                    VectorSubtract(pLight->vOrigin, backEnd.currentSphere->origin, v);
                    fDot = DotProduct(v, offsets[i]);
                    if (fDot > 0) {
                        fDot /= VectorLengthSquared(v);
                        VectorMA(colorout, fDot, pLight->color, colorout);
                    }
                    break;
                default:
                    assert(!"unhandled light type");
                    break;
                }
            }

            cubecolor[i][0] = Q_min(colorout[0], 255);
            cubecolor[i][1] = Q_min(colorout[1], 255);
            cubecolor[i][2] = Q_min(colorout[2], 255);
        }

        cube = backEnd.currentSphere->cubemap;

        for (i = 0; i < 24; i++) {
            for (j = 0; j < 3; j++) {
                vec4_t f;

                f[0] = cubecolor[iCubeBuildInfo[i][5]][j];
                f[1] = cubecolor[iCubeBuildInfo[i][6]][j];
                f[2] = cubecolor[iCubeBuildInfo[i][7]][j];
                f[3] = cubecolor[iCubeBuildInfo[i][8]][j];

                cube[i][j][0] = f[0];
                cube[i][j][1] = (f[1] - f[0]) * iCubeBuildInfo[i][3];
                cube[i][j][2] = (f[2] - f[0]) * iCubeBuildInfo[i][4];
                cube[i][j][3] = (f[0] - f[1] - f[2] + f[3]) * iCubeBuildInfo[i][3] * iCubeBuildInfo[i][4];
            }
        }

        backEnd.currentSphere->numRealLights -= nCubeMapLights;
    }

    for (i = 0; i < backEnd.currentSphere->numRealLights; i++) {
        float  fDistParallel;
        float  fDistPerp;
        float  fDistSquared;
        float  fRadiusSquared;
        float  fSlope;
        vec3_t v;

        pLight = &backEnd.currentSphere->light[i];

        switch (pLight->eType) {
        case LIGHT_SPOT:
            VectorSubtract(pLight->vOrigin, backEnd.currentSphere->origin, v);
            fDistSquared   = VectorLengthSquared(v);
            fSlope         = DotProduct(v, pLight->vDirection);
            fDistPerp      = sqrt(fDistSquared - Square(fSlope));
            fRadiusSquared = Square(backEnd.currentSphere->radius);
            fDistParallel  = fDistPerp + fSlope * (pLight->fSpotSlope * 0.9f);
            if (Square(fDistParallel) >= fRadiusSquared + Square(pLight->fSpotSlope * 0.9f) * fRadiusSquared) {
                pLight->eType = LIGHT_SPOT_FAST;
            }
            break;
        case LIGHT_POINT:
            if ((pLight->fDist - backEnd.currentSphere->radius) * r_entlight_errbound->value * pLight->fDist
                > backEnd.currentSphere->radius * pLight->fIntensity) {
                pLight->eType = LIGHT_DIRECTIONAL;

                VectorScale(pLight->color, 1.0f / pLight->fDist, pLight->color);
                VectorNormalize2(pLight->vOrigin, pLight->vDirection);
            }
            break;
        default:
            break;
        }
    }
}

static void RB_Light_CubeMap(unsigned char *colors)
{
    int              i, j;
    float           *normal;
    float           *xyz;
    unsigned char   *color;
    vec3_t           colorout;
    reallightinfo_t *pLight;

    color  = colors;
    normal = (float *)tess.normal;
    xyz    = (float *)tess.xyz;

    for (i = 0; i < tess.numVertexes; i++, xyz += 4, normal += 4, color += 4) {
        unsigned int components[3];

        if (normal[1] == -1) {
            components[0] = 1;
            components[1] = 0;
            components[2] = 2;
        } else if (normal[1] == 1 && !normal[0] && !normal[2]) {
            components[0] = 1;
            components[1] = 0;
            components[2] = 2;
        } else if (Q_fabs(normal[0]) >= Q_fabs(normal[2])) {
            components[0] = 0;
            components[1] = 1;
            components[2] = 2;
        } else {
            components[0] = 2;
            components[1] = 1;
            components[2] = 0;
        }

        unsigned int cubeIndex =
            (normal[2] < 0 ? 1 : 0) | (normal[1] < 0 ? 2 : 0) | (normal[0] < 0 ? 4 : 0) | (components[0] << 3);
        float newnorms[3];
        float mapping[3];
        float(*cube)[3][4];

        newnorms[0] = normal[components[0]];
        newnorms[1] = normal[components[1]];
        newnorms[2] = normal[components[2]];

        mapping[0] = 1.f / newnorms[0] * newnorms[1];
        mapping[1] = 1.f / newnorms[0] * newnorms[2];
        mapping[2] = mapping[0] * mapping[1];

        cube = &backEnd.currentSphere->cubemap[cubeIndex];
        colorout[0] =
            (*cube)[0][0] + (*cube)[0][1] * mapping[0] + (*cube)[0][2] * mapping[1] + (*cube)[0][3] * mapping[2];
        colorout[1] =
            (*cube)[1][0] + (*cube)[1][1] * mapping[0] + (*cube)[1][2] * mapping[1] + (*cube)[1][3] * mapping[2];
        colorout[2] =
            (*cube)[2][0] + (*cube)[2][1] * mapping[0] + (*cube)[2][2] * mapping[1] + (*cube)[2][3] * mapping[2];

        for (j = 0; j < backEnd.currentSphere->numRealLights; j++) {
            float  fDistSquared;
            float  fProjSquared;
            float  fMaxIntensity;
            float  fDot;
            vec3_t v;

            pLight = &backEnd.currentSphere->light[j];

            switch (pLight->eType) {
            case LIGHT_DIRECTIONAL:
                fDot = DotProduct(pLight->vDirection, normal);
                if (fDot > 0) {
                    VectorMA(colorout, fDot, pLight->color, colorout);
                }
                break;
            case LIGHT_SPOT:
                fDot = DotProduct(pLight->vDirection, normal);
                if (fDot > 0) {
                    VectorSubtract(pLight->vOrigin, xyz, v);

                    fProjSquared  = DotProduct(v, pLight->vDirection) * DotProduct(v, pLight->vDirection);
                    fDistSquared  = VectorLengthSquared(v);
                    fMaxIntensity = (pLight->fSpotConst - fDistSquared / fProjSquared) * pLight->fSpotScale;
                    if (fMaxIntensity > 0) {
                        fDot /= fDistSquared;
                        if (fMaxIntensity < 1) {
                            fDot *= fMaxIntensity;
                        }

                        VectorMA(colorout, fDot, pLight->color, colorout);
                    }
                }
                break;
            case LIGHT_SPOT_FAST:
                fDot = DotProduct(pLight->vDirection, normal);
                if (fDot > 0) {
                    VectorSubtract(pLight->vOrigin, xyz, v);
                    fDistSquared = VectorLengthSquared(v);
                    VectorMA(colorout, fDot / fDistSquared, pLight->color, colorout);
                }
                break;
            case LIGHT_POINT:
                VectorSubtract(pLight->vOrigin, xyz, v);
                fDot = DotProduct(v, normal);
                if (fDot > 0) {
                    fDistSquared = VectorLengthSquared(v);
                    VectorMA(colorout, fDot / fDistSquared, pLight->color, colorout);
                }
                break;
            }
        }

        color[0] = Q_min(colorout[0], 255);
        color[1] = Q_min(colorout[1], 255);
        color[2] = Q_min(colorout[2], 255);
        color[3] = 0xff;
    }
}

void RB_Light_Real(unsigned char *colors)
{
    int              i, j;
    float           *normal;
    float           *xyz;
    unsigned char   *color;
    vec3_t           v;
    vec3_t           colorout;
    float            fDot;
    reallightinfo_t *pLight;

    color = colors;
    if (backEnd.currentSphere->bUsesCubeMap) {
        RB_Light_CubeMap(colors);
        return;
    }

    if (!backEnd.currentSphere->numRealLights) {
        for (i = 0; i < tess.numVertexes; i++, color += 4) {
            color[0] = backEnd.currentSphere->ambient.level[0];
            color[1] = backEnd.currentSphere->ambient.level[1];
            color[2] = backEnd.currentSphere->ambient.level[2];
            color[3] = backEnd.currentSphere->ambient.level[3];
        }
        return;
    }

    if (backEnd.currentSphere->numRealLights != 1) {
        normal = (float *)tess.normal;
        xyz    = (float *)tess.xyz;

        for (i = 0; i < tess.numVertexes; i++, xyz += 4, normal += 4, color += 4) {
            colorout[0] = colorout[1] = colorout[2] = 0;

            for (j = 0; j < backEnd.currentSphere->numRealLights; j++) {
                float fDistSquared;
                float fProjSquared;
                float fMaxIntensity;

                pLight = &backEnd.currentSphere->light[j];

                switch (pLight->eType) {
                case LIGHT_DIRECTIONAL:
                    fDot = DotProduct(pLight->vDirection, normal);
                    if (fDot > 0) {
                        VectorMA(colorout, fDot, pLight->color, colorout);
                    }
                    break;
                case LIGHT_SPOT:
                    fDot = DotProduct(pLight->vDirection, normal);
                    if (fDot > 0) {
                        VectorSubtract(pLight->vOrigin, xyz, v);

                        fProjSquared  = Square(DotProduct(v, pLight->vDirection));
                        fDistSquared  = VectorLengthSquared(v);
                        fMaxIntensity = (pLight->fSpotConst - fDistSquared / fProjSquared) * pLight->fSpotScale;
                        if (fMaxIntensity > 0) {
                            fDot /= fDistSquared;
                            if (fMaxIntensity < 1) {
                                fDot *= fMaxIntensity;
                            }

                            VectorMA(colorout, fDot, pLight->color, colorout);
                        }
                    }
                    break;
                case LIGHT_SPOT_FAST:
                    fDot = DotProduct(pLight->vDirection, normal);
                    if (fDot > 0) {
                        VectorSubtract(pLight->vOrigin, xyz, v);
                        fDistSquared = VectorLengthSquared(v);
                        VectorMA(colorout, fDot / fDistSquared, pLight->color, colorout);
                    }
                    break;
                case LIGHT_POINT:
                    VectorSubtract(pLight->vOrigin, xyz, v);
                    fDot = DotProduct(v, normal);
                    if (fDot > 0) {
                        fDistSquared = VectorLengthSquared(v);
                        VectorMA(colorout, fDot / fDistSquared, pLight->color, colorout);
                    }
                    break;
                }
            }

            color[0] = Q_clamp_int((int)colorout[0] + backEnd.currentSphere->ambient.level[0], 0, 255);
            color[1] = Q_clamp_int((int)colorout[1] + backEnd.currentSphere->ambient.level[1], 0, 255);
            color[2] = Q_clamp_int((int)colorout[2] + backEnd.currentSphere->ambient.level[2], 0, 255);
            color[3] = 0xff;
        }
    } else {
        normal = (float *)tess.normal;
        xyz    = (float *)tess.xyz;

        pLight = &backEnd.currentSphere->light[0];

        switch (backEnd.currentSphere->light[0].eType) {
        case LIGHT_DIRECTIONAL:
            for (i = 0; i < tess.numVertexes; i++, xyz += 4, normal += 4, color += 4) {
                fDot = DotProduct(pLight->vDirection, normal);
                if (fDot > 0) {
                    VectorScale(pLight->color, fDot, colorout);

                    color[0] = Q_clamp_int((int)colorout[0] + backEnd.currentSphere->ambient.level[0], 0, 255);
                    color[1] = Q_clamp_int((int)colorout[1] + backEnd.currentSphere->ambient.level[1], 0, 255);
                    color[2] = Q_clamp_int((int)colorout[2] + backEnd.currentSphere->ambient.level[2], 0, 255);
                    color[3] = 0xff;
                } else {
                    color[0] = backEnd.currentSphere->ambient.level[0];
                    color[1] = backEnd.currentSphere->ambient.level[1];
                    color[2] = backEnd.currentSphere->ambient.level[2];
                    color[3] = backEnd.currentSphere->ambient.level[3];
                }
            }
            break;
        case LIGHT_SPOT:
            for (i = 0; i < tess.numVertexes; i++, xyz += 4, normal += 4, color += 4) {
                float fDistSquared;
                float fProjSquared;
                float fMaxIntensity;

                color[0] = backEnd.currentSphere->ambient.level[0];
                color[1] = backEnd.currentSphere->ambient.level[1];
                color[2] = backEnd.currentSphere->ambient.level[2];
                color[3] = backEnd.currentSphere->ambient.level[3];

                fDot = DotProduct(pLight->vDirection, normal);
                if (fDot > 0) {
                    VectorSubtract(pLight->vOrigin, xyz, v);

                    fProjSquared  = Square(DotProduct(v, pLight->vDirection));
                    fDistSquared  = VectorLengthSquared(v);
                    fMaxIntensity = (pLight->fSpotConst - fDistSquared / fProjSquared) * pLight->fSpotScale;
                    if (fMaxIntensity > 0) {
                        fDot /= fDistSquared;
                        if (fMaxIntensity < 1) {
                            fDot *= fMaxIntensity;
                        }

                        VectorScale(pLight->color, fDot, colorout);

                        color[0] = Q_clamp_int((int)colorout[0] + backEnd.currentSphere->ambient.level[0], 0, 255);
                        color[1] = Q_clamp_int((int)colorout[1] + backEnd.currentSphere->ambient.level[1], 0, 255);
                        color[2] = Q_clamp_int((int)colorout[2] + backEnd.currentSphere->ambient.level[2], 0, 255);
                        color[3] = 0xff;
                    }
                }
            }
            break;
        case LIGHT_SPOT_FAST:
            for (i = 0; i < tess.numVertexes; i++, xyz += 4, normal += 4, color += 4) {
                color[0] = backEnd.currentSphere->ambient.level[0];
                color[1] = backEnd.currentSphere->ambient.level[1];
                color[2] = backEnd.currentSphere->ambient.level[2];
                color[3] = backEnd.currentSphere->ambient.level[3];

                fDot = DotProduct(pLight->vDirection, normal);
                if (fDot > 0) {
                    float fDistSquared;

                    VectorSubtract(pLight->vOrigin, xyz, v);
                    fDistSquared = VectorLengthSquared(v);
                    VectorScale(pLight->color, fDot / fDistSquared, colorout);

                    color[0] = Q_clamp_int((int)colorout[0] + backEnd.currentSphere->ambient.level[0], 0, 255);
                    color[1] = Q_clamp_int((int)colorout[1] + backEnd.currentSphere->ambient.level[1], 0, 255);
                    color[2] = Q_clamp_int((int)colorout[2] + backEnd.currentSphere->ambient.level[2], 0, 255);
                    color[3] = 0xff;
                }
            }
            break;
        case LIGHT_POINT:
            for (i = 0; i < tess.numVertexes; i++, xyz += 4, normal += 4, color += 4) {
                VectorSubtract(pLight->vOrigin, xyz, v);
                fDot = DotProduct(v, normal);
                if (fDot > 0) {
                    float fDistSquared;

                    fDistSquared = VectorLengthSquared(v);
                    VectorScale(pLight->color, fDot / fDistSquared, colorout);

                    color[0] = Q_clamp_int((int)colorout[0] + backEnd.currentSphere->ambient.level[0], 0, 255);
                    color[1] = Q_clamp_int((int)colorout[1] + backEnd.currentSphere->ambient.level[1], 0, 255);
                    color[2] = Q_clamp_int((int)colorout[2] + backEnd.currentSphere->ambient.level[2], 0, 255);
                    color[3] = 0xff;
                } else {
                    color[0] = backEnd.currentSphere->ambient.level[0];
                    color[1] = backEnd.currentSphere->ambient.level[1];
                    color[2] = backEnd.currentSphere->ambient.level[2];
                    color[3] = backEnd.currentSphere->ambient.level[3];
                }
            }
            break;
        }
    }
}

/*
=============
R_Sphere_TraceSun

Whether the sun is visible from a lighting origin: a trace through the
world model, which doesn't change while a map is loaded. Most entities
don't move from one frame to the next, so the results are kept by origin
and sun direction (cleared by R_Sphere_InitLights at each map load). The
front end's (see THE FRONT END'S PART)
=============
*/
#define SUN_TRACES 1024 // power of 2

typedef struct {
    vec3_t   origin;
    vec3_t   direction;
    vec3_t   endpos;
    qboolean hitSun;
    qboolean valid;
} sunTrace_t;

static sunTrace_t s_sunTraces[SUN_TRACES];

static const sunTrace_t *R_Sphere_TraceSun(const vec3_t origin)
{
    unsigned int bits[3], h;
    sunTrace_t  *st;
    trace_t      trace;
    vec3_t       end;

    // origins on whole units (map entities, network snapped positions)
    // have many low mantissa bits clear, which products with odd constants
    // keep clear: the high bits are mixed in (without that, all of them
    // went to the same entry)
    Com_Memcpy(bits, origin, sizeof(bits));
    h = bits[0] * 73856093u ^ bits[1] * 19349663u ^ bits[2] * 83492791u;
    h ^= h >> 15;
    h *= 2246822519u;
    h ^= h >> 13;
    st = &s_sunTraces[h & (SUN_TRACES - 1)];
    if (st->valid && !memcmp(st->origin, origin, sizeof(vec3_t))
        && !memcmp(st->direction, s_sun.direction, sizeof(vec3_t))) {
        return st;
    }

    VectorMA(origin, 16384.0, s_sun.direction, end);
    ri.CM_BoxTrace(&trace, origin, end, vec3_origin, vec3_origin, 0, MASK_LIGHT, 0);

    VectorCopy(origin, st->origin);
    VectorCopy(s_sun.direction, st->direction);
    VectorCopy(trace.endpos, st->endpos);
    st->hitSun = (trace.surfaceFlags >> 2) & 1;
    st->valid  = qtrue;
    return st;
}

/*
=============
RB_Sphere_Light_Sun

The sun's light, as the front end found it (R_SphereLights): out of the
sun's leaves, or seen or not
=============
*/
static void RB_Sphere_Light_Sun()
{
    qboolean             hitSun;
    const trRefEntity_t *ent = backEnd.currentEntity;

    if (!s_sun.exists || !ent->sphereLit) {
        return;
    }

    if (!ent->sunTraced) {
        if (r_light_sun_line->integer) {
            vec3_t transpos;
            vec3_t temppos;

            VectorCopy(backEnd.currentEntity->e.origin, temppos);
            MatrixTransformVectorRight(backEnd.currentEntity->e.axis, temppos, transpos);

            R_State(GLS_POLYMODE_LINE | GLS_DEPTHMASK_TRUE);

            float savedModelview[16];

            Com_Memcpy(savedModelview, glState.modelview, sizeof(savedModelview));

            RB_SetModelview(backEnd.ori.modelMatrix);
            // Clear the depth range
            vk_set_depth_range(0.0, 0.0);

            R_EnableTexture( qfalse );

            RB_ImmBegin( IMM_LINES );
            RB_SetColor3f(0.0, 0.0, 0.0);
            RB_ImmVertex3fv(backEnd.currentSphere->origin);
            RB_SetColor3f(0.5, 0.5, 0.5);
            RB_ImmVertex3fv(transpos);
            RB_ImmEnd();

            R_EnableTexture( qtrue );

            // Bring the depth range back
            vk_set_depth_range(0.0, 1.0);

            RB_SetModelview(savedModelview);
        }

        return;
    }

    hitSun = ent->sunVisible;
    if (r_light_sun_line->integer) {
        vec3_t transpos;
        vec3_t temppos;

        VectorSubtract(ent->sunEnd, backEnd.currentEntity->e.origin, temppos);
        MatrixTransformVectorRight(backEnd.currentEntity->e.axis, temppos, transpos);

        R_State(GLS_POLYMODE_LINE | GLS_DEPTHMASK_TRUE);

        float savedModelview[16];

        Com_Memcpy(savedModelview, glState.modelview, sizeof(savedModelview));

        RB_SetModelview(backEnd.ori.modelMatrix);
        // Clear the depth range
        vk_set_depth_range(0.0, 0.0);

        R_EnableTexture( qfalse );

        RB_ImmBegin( IMM_LINES );

        if (hitSun) {
            RB_SetColor3f(1.0, 1.0, 0.0);
        } else {
            RB_SetColor3f(0.0, 0.0, 0.0);
        }

        RB_ImmVertex3fv(backEnd.currentSphere->origin);
        RB_SetColor3f(0.5, 0.5, 0.5);
        RB_ImmVertex3fv(transpos);
        RB_ImmEnd();

        R_EnableTexture( qtrue );

        // Bring the depth range back
        vk_set_depth_range(0.0, 1.0);

        RB_SetModelview(savedModelview);
    }

    if (hitSun) {
        vec3_t           sunnormal;
        sphereor_t      *pSphere;
        reallightinfo_t *pLight;

        pSphere = backEnd.currentSphere;

        MatrixTransformVectorRight(backEnd.currentEntity->e.axis, s_sun.direction, sunnormal);

        pLight = &pSphere->light[pSphere->numRealLights];
        VectorScale(s_sun.color, r_entlight_scale->value, pLight->color);
        if (r_targetGame->integer <= TG_MOH) {
            // Removed in 2.0
            VectorScale(pLight->color, tr.overbrightMult, pLight->color);
        }

        VectorCopy(sunnormal, pLight->vDirection);
        pLight->eType      = LIGHT_DIRECTIONAL;
        pLight->fIntensity = pLight->color[0] * 0.299f + pLight->color[1] * 0.587f + pLight->color[2] * 0.114f;

        pSphere->numRealLights++;
    }
}

/*
=============
R_LightingRoot

The entity an entity's lighting is traced from: the one it is attached to,
at the root (a weapon its holder's)
=============
*/
static const trRefEntity_t *R_LightingRoot(const trRefdef_t *rd, const trRefEntity_t *ent)
{
    const trRefEntity_t *newref;

    for (;; ent = newref) {
        if (ent->e.parentEntity == ENTITYNUM_NONE) {
            break;
        }

        newref = &rd->entities[ent->e.parentEntity];
        if (ent == newref) {
            break;
        }
    }

    return ent;
}

/*
=============
R_Sphere_EntityOrigins

Where an entity lit by sphere is lit: its lighting origin in the world
(worldOrigin) and in its own space (origin), and the radius around it. The
back end's lighting (RB_Sphere_SetupGlobals) and the front end's choice of
its lights (R_SphereLightEntity) take them from here
=============
*/
static void R_Sphere_EntityOrigins(
    const trRefdef_t *rd, const trRefEntity_t *ent, vec3_t worldOrigin, vec3_t origin, float *radius
)
{
    if (rd->sphereLighting == SPHERE_LIGHTING_HUD) {
        // at the eyes
        VectorCopy(rd->vieworg, worldOrigin);
        VectorClear(origin);
        *radius = 2.0;
    } else {
        vec3_t sphereOrigin;

        *radius = ent->e.radius;
        VectorCopy(ent->e.lightingOrigin, worldOrigin);
        VectorSubtract(worldOrigin, ent->e.origin, sphereOrigin);
        MatrixTransformVectorRight(ent->e.axis, sphereOrigin, origin);
    }
}

/*
=============
R_Sphere_TraceOrigin

Where an entity's lines of sight to the sun and its lights are traced from:
the lighting origin of the entity it is attached to, at the root (a weapon
its holder's). In a HUD scene the world's origin, the original's (its HUD
sphere's trace origin, which nothing set), kept
=============
*/
static void R_Sphere_TraceOrigin(const trRefdef_t *rd, const trRefEntity_t *ent, vec3_t traceOrigin)
{
    if (rd->sphereLighting == SPHERE_LIGHTING_HUD) {
        VectorClear(traceOrigin);
    } else {
        VectorCopy(R_LightingRoot(rd, ent)->e.lightingOrigin, traceOrigin);
    }
}

/*
=================
RB_Sphere_Studio

A HUD scene with RDF_STUDIOLIGHT (the Reloaded weapon menu's figure): its
model stands at the player's eyes, where the world's light would change with
the map behind the menu; it is lit instead as in a studio, by lights fixed
to the view: a soft ambient, a warm key from the upper left in front, a cool
fill from the right and a rim from above behind. In the units of the game's
own entity lighting (overbright, r_entlight_scale), so it is as bright in a
window as fullscreen
=================
*/
static void RB_Sphere_Studio()
{
    static const struct {
        float toward[3]; // toward the light: the view's forward, left, up
        float color[3];
    } rig[] = {
        {{-0.80f, 0.40f, 0.45f},  {64, 59, 51}}, // key
        {{-0.75f, -0.65f, 0.10f}, {14, 16, 19}}, // fill
        {{0.55f, -0.30f, 0.78f},  {24, 22, 18}}, // rim
    };
    static const float ambient[3] = {33, 32, 30};
    sphereor_t        *sphere     = backEnd.currentSphere;
    const float        scale      = tr.overbrightMult * r_entlight_scale->value;
    int                i;

    for (i = 0; i < 3; i++) {
        sphere->ambient.level[i] = (unsigned char)Q_min(ambient[i] * scale, 255.0f);
    }
    sphere->ambient.level[3] = 0xff;
    sphere->numRealLights    = (int)ARRAY_LEN(rig);
    sphere->bUsesCubeMap     = qfalse;
    for (i = 0; i < (int)ARRAY_LEN(rig); i++) {
        reallightinfo_t *light = &sphere->light[i];
        vec3_t           dir;

        VectorScale(backEnd.refdef.viewaxis[0], rig[i].toward[0], dir);
        VectorMA(dir, rig[i].toward[1], backEnd.refdef.viewaxis[1], dir);
        VectorMA(dir, rig[i].toward[2], backEnd.refdef.viewaxis[2], dir);
        VectorNormalize(dir);
        MatrixTransformVectorRight(backEnd.currentEntity->e.axis, dir, light->vDirection);
        VectorScale(rig[i].color, scale, light->color);
        light->eType      = LIGHT_DIRECTIONAL;
        light->fIntensity = light->color[0] * 0.299f + light->color[1] * 0.587f + light->color[2] * 0.114f;
    }
    sphere->TessFunction = &RB_Light_Real;
}

// by how the front end found the scene lit (R_SphereSetupScene)
static bool RB_Sphere_SetupGlobals()
{
    switch (backEnd.refdef.sphereLighting) {
    case SPHERE_LIGHTING_FULLBRIGHT:
        backEnd.currentSphere->TessFunction = &RB_Light_Fullbright;
        return false;
    case SPHERE_LIGHTING_STUDIO:
        RB_Sphere_Studio();
        return false;
    case SPHERE_LIGHTING_HUD:
    case SPHERE_LIGHTING_WORLD:
        break;
    }

    R_Sphere_EntityOrigins(
        &backEnd.refdef,
        backEnd.currentEntity,
        backEnd.currentSphere->worldOrigin,
        backEnd.currentSphere->origin,
        &backEnd.currentSphere->radius
    );

    backEnd.currentSphere->TessFunction = &RB_Light_Real;
    return true;
}

static bool RB_Sphere_ResetPointColors()
{
    vec3_t light_offset, amb;

    R_GetLightingGridValue(backEnd.currentSphere->worldOrigin, light_offset);
    light_offset[0] = ambientlight[0] + light_offset[0] * 0.18;
    light_offset[1] = ambientlight[1] + light_offset[1] * 0.18;
    light_offset[2] = ambientlight[2] + light_offset[2] * 0.18;
    if (backEnd.refdef.rdflags & RDF_FULLBRIGHT) {
        float fMin = tr.identityLight * 20.0;

        if (fMin <= light_offset[0] || fMin <= light_offset[1] || fMin <= light_offset[2]) {
            light_offset[0] += fMin;
            light_offset[1] += fMin;
            light_offset[2] += fMin;
        }
    }

    VectorScale(light_offset, tr.overbrightMult * r_entlight_scale->value, amb);
    backEnd.currentSphere->ambient.level[0] = Q_min(amb[0], 0xff);
    backEnd.currentSphere->ambient.level[1] = Q_min(amb[1], 0xff);
    backEnd.currentSphere->ambient.level[2] = Q_min(amb[2], 0xff);
    backEnd.currentSphere->ambient.level[3] = 0xff;

    return true;
}

static void RB_Sphere_DrawDebugLine(const spherel_t *thislight, float falloff, const vec3_t origin)
{
    int    i;
    vec3_t newColor;
    vec3_t fakeLine, fakeLine2;

    if (!r_light_lines->integer) {
        return;
    }

    float savedModelview[16];

    Com_Memcpy(savedModelview, glState.modelview, sizeof(savedModelview));

    RB_SetModelview(backEnd.ori.modelMatrix);
    // Clear the depth range
    vk_set_depth_range(0.0, 0.0);

    R_EnableTexture( qfalse );

    if (r_light_lines->integer == 2) {
        newColor[0] = thislight->color[0] * (falloff * r_entlight_scale->value / 255.0);
        newColor[1] = thislight->color[1] * (falloff * r_entlight_scale->value / 255.0);
        newColor[2] = thislight->color[2] * (falloff * r_entlight_scale->value / 255.0);

        if (newColor[0] > 1 || newColor[1] > 1 || newColor[2] > 1) {
            NormalizeColor(newColor, newColor);
        }
    } else if (thislight->spot_light) {
        newColor[0] = 1.0;
        newColor[1] = 0.7;
        newColor[2] = 0.7;
    } else {
        newColor[0] = 1.0;
        newColor[1] = 1.0;
        newColor[2] = 1.0;
    }

    RB_SetColor3f(newColor[0], newColor[1], newColor[2]);

    RB_ImmBegin( IMM_LINES );
    RB_ImmVertex3fv(origin);
    RB_ImmVertex3fv(backEnd.currentSphere->origin);

    for (i = 0; i < 5; i += 2) {
        VectorMA(origin, 16.0, spheredef[i], fakeLine);
        VectorMA(origin, -16.0, spheredef[i], fakeLine2);

        RB_ImmVertex3fv(fakeLine);
        RB_ImmVertex3fv(fakeLine2);
    }

    if (thislight->spot_light) {
        RB_SetColor3f(0.7, 1.0, 0.7);

        MatrixTransformVectorRight(backEnd.currentEntity->e.axis, thislight->spot_dir, fakeLine);
        VectorMA(origin, 32.0, fakeLine, fakeLine);

        RB_ImmVertex3fv(origin);
        RB_ImmVertex3fv(fakeLine);
    }

    RB_ImmEnd();
    R_EnableTexture( qtrue );
    // Restore depth
    vk_set_depth_range(0.0, 1.0);
    RB_SetModelview(savedModelview);
}

/*
=============
R_Sphere_LightLine

The line a light reaches an entity lit by sphere along, from its lighting
origin (worldOrigin; origin in the entity's space, R_Sphere_EntityOrigins):
the light in the entity's space (lightline), the lighting origin to it
(newlight) and its falloff there, and for a spot light its axis in the
entity's space (newdir), how far along it the origin is (dot) and how wide
its cone gets (slope). The front end's choice of the entity's lights
(R_Sphere_LightLights) and the back end's lighting with them
(RB_Sphere_AddLight) take it from here
=============
*/
typedef struct {
    vec3_t lightline;
    vec3_t newlight;
    vec3_t newdir;
    float  falloff;
    float  dot;
    float  slope;
} sphereLightLine_t;

static void R_Sphere_LightLine(
    const trRefEntity_t *ent, const vec3_t worldOrigin, const vec3_t origin, const spherel_t *light, sphereLightLine_t *r
)
{
    vec3_t lightorigin;
    float  radiusByDistance;

    if (!light->spot_light) {
        float intensity;

        VectorSubtract(light->origin, ent->e.origin, lightorigin);
        MatrixTransformVectorRight(ent->e.axis, lightorigin, r->lightline);
        VectorSubtract(r->lightline, origin, r->newlight);

        intensity  = fabs(light->intensity) * 7500.0;
        r->falloff = 1.f / VectorLengthSquared(r->newlight) * intensity;
        return;
    }

    radiusByDistance = r->slope = light->spot_radiusbydistance;
    if (radiusByDistance < 0) {
        vec3_t proj;
        vec3_t delta;
        float  dot;
        float  distfromcentroid;

        dot = -(DotProduct(worldOrigin, light->spot_dir) - DotProduct(light->origin, light->spot_dir));
        VectorMA(worldOrigin, dot, light->spot_dir, proj);
        VectorSubtract(proj, light->origin, delta);

        distfromcentroid = VectorLengthSquared(delta);
        if (distfromcentroid > radiusByDistance * radiusByDistance) {
            VectorScale(delta, -radiusByDistance / sqrt(distfromcentroid), delta);
        }

        VectorSubtract(light->origin, ent->e.origin, lightorigin);
        VectorAdd(lightorigin, delta, lightorigin);
        r->slope = 1.25f;
    } else {
        VectorSubtract(light->origin, ent->e.origin, lightorigin);
    }

    MatrixTransformVectorRight(ent->e.axis, lightorigin, r->lightline);
    VectorSubtract(r->lightline, origin, r->newlight);

    r->falloff = light->intensity * 7500.0 / VectorLengthSquared(r->newlight);
    MatrixTransformVectorRight(ent->e.axis, light->spot_dir, r->newdir);
    r->dot = -DotProduct(r->newlight, r->newdir);
}

/*
=============
R_Sphere_LightLights

Whether a light lights the entity along its line (R_Sphere_LightLine), as
the back end always took it: a point light from a falloff of 5, a spot light
from there when the lighting origin is in front of it and in its cone
=============
*/
static qboolean R_Sphere_LightLights(const spherel_t *light, const sphereLightLine_t *r)
{
    float fMinDist;

    if (!(r->falloff >= 5.0)) {
        return qfalse;
    }
    if (!light->spot_light) {
        return qtrue;
    }
    if (!(r->dot > 0)) {
        return qfalse;
    }

    fMinDist = sqrt(
        Square(r->newlight[0] + r->newdir[0] * r->dot) + Square(r->newlight[1] + r->newdir[1] * r->dot)
        + Square(r->newlight[2] + r->newdir[2] * r->dot)
    );
    return fMinDist < r->slope * r->dot ? qtrue : qfalse;
}

// a light the front end chose for the entity (R_SphereLights): one that
// lights it and that it sees, and that it has room for after the sun's
static void RB_Sphere_AddLight(const spherel_t *thislight)
{
    sphereor_t       *sphere = backEnd.currentSphere;
    reallightinfo_t  *pLight;
    sphereLightLine_t r;

    R_Sphere_LightLine(backEnd.currentEntity, sphere->worldOrigin, sphere->origin, thislight, &r);
    RB_Sphere_DrawDebugLine(thislight, r.falloff, r.lightline);

    assert(sphere->numRealLights < MAX_REAL_LIGHTS);
    pLight = &sphere->light[sphere->numRealLights++];

    if (!thislight->spot_light) {
        float fDist;
        float fRadius;

        fDist = VectorLength(r.newlight);
        VectorScale(thislight->color, r.falloff * tr.overbrightMult * r_entlight_scale->value * fDist, pLight->color);

        VectorCopy(r.lightline, pLight->vOrigin);
        pLight->fDist      = fDist;
        pLight->eType      = LIGHT_POINT;
        pLight->fIntensity = pLight->color[0] * 0.299f + pLight->color[1] * 0.587f + pLight->color[2] * 0.114f;

        fRadius = fDist - sphere->radius;
        if (fRadius > 0) {
            pLight->fIntensity /= fRadius;
        }
    } else {
        float radiusByDistance = r.slope;
        float sampleRadius;
        float fRadByDistSquared;

        pLight->eType = LIGHT_SPOT;
        VectorScale(thislight->color, thislight->intensity * 7500.0 * tr.overbrightMult, pLight->color);
        pLight->fDist      = VectorLength(r.newlight);
        pLight->fIntensity = (thislight->color[0] * 0.299f + thislight->color[1] * 0.587f + thislight->color[2] * 0.114f)
                           * (thislight->intensity * 7500.0 * tr.overbrightMult);

        sampleRadius = pLight->fDist - sphere->radius;
        if (sampleRadius > 0) {
            pLight->fIntensity /= (sampleRadius * sampleRadius);
        }

        VectorCopy(r.lightline, pLight->vOrigin);
        VectorNegate(r.newdir, pLight->vDirection);
        fRadByDistSquared  = radiusByDistance * radiusByDistance;
        pLight->fSpotConst = fRadByDistSquared + 1.0;
        pLight->fSpotScale = 1.0 / (fRadByDistSquared * 0.19);
        pLight->fSpotSlope = radiusByDistance;
    }
}

// the lights the front end chose for the entity, in their order (R_SphereLights)
static void RB_Sphere_BuildStaticLights()
{
    const trRefEntity_t *ent = backEnd.currentEntity;
    int                  i;

    if (!ent->sphereLit) {
        return;
    }

    for (i = 0; i < ent->numSphereLights; i++) {
        RB_Sphere_AddLight(&tr.sLights[ent->sphereLights[i]]);
    }
}

void RB_Sphere_BuildDLights()
{
    int              i;
    float            length;
    vec3_t           lightorigin;
    vec3_t           delta;
    float            scale;
    float            fRadius;
    sphereor_t      *pSphere;
    reallightinfo_t *pLight;

    pSphere                             = backEnd.currentSphere;
    backEnd.currentSphere->TessFunction = RB_Light_Real;

    for (i = 0; i < backEnd.refdef.num_dlights && pSphere->numRealLights < MAX_REAL_LIGHTS; i++) {
        VectorSubtract(backEnd.refdef.dlights[i].origin, pSphere->worldOrigin, delta);
        length = VectorLength(delta);

        fRadius = backEnd.refdef.dlights[i].radius + pSphere->radius;
        if (fRadius < length) {
            continue;
        }

        VectorSubtract(backEnd.refdef.dlights[i].origin, backEnd.currentEntity->e.origin, lightorigin);
        scale  = r_entlight_scale->value * tr.overbrightMult * 7500.0 * backEnd.refdef.dlights[i].radius / Q_max(length, 1.0f);
        pLight = &pSphere->light[pSphere->numRealLights];
        pLight->color[0] = scale * backEnd.refdef.dlights[i].color[0];
        pLight->color[1] = scale * backEnd.refdef.dlights[i].color[1];
        pLight->color[2] = scale * backEnd.refdef.dlights[i].color[2];
        MatrixTransformVectorRight(backEnd.currentEntity->e.axis, lightorigin, pLight->vOrigin);

        pLight->eType      = LIGHT_POINT;
        pLight->fDist      = length;
        pLight->fIntensity = pLight->color[0] * 0.299f + pLight->color[1] * 0.587f + pLight->color[2] * 0.114f;

        if (pLight->fDist - backEnd.currentSphere->radius >= 0.f) {
            pLight->fIntensity /= pLight->fDist - backEnd.currentSphere->radius;
        }

        backEnd.currentSphere->numRealLights++;
    }
}

void RB_Sphere_SetupEntity()
{
    if (RB_Sphere_SetupGlobals() && RB_Sphere_ResetPointColors()) {
        backEnd.currentSphere->numRealLights = 0;
        RB_Sphere_Light_Sun();
        RB_Sphere_BuildStaticLights();
        RB_Sphere_BuildDLights();
        backEnd.pc.c_characterlights += backEnd.currentSphere->numRealLights;
        RB_OptimizeLights();
    }
}

/*
====================================================================

THE FRONT END'S PART

Which lights light each entity by sphere is chosen here, on the main
thread, as the view's draw surfaces are made (R_RenderView): the sun when it
is in the sun's leaves, and the lights of the leaves around it that light
it, those that need it seen with a trace. Here because of the traces:
CM_BoxTrace keeps its counters in the clipmap, which the game traces with on
the main thread, and r_smp runs the back end on the render thread. The back
end lights the entity with them (RB_Sphere_SetupEntity), and both go by how
the scene is lit as the front end fixed it with the scene

====================================================================
*/

/*
=================
R_SphereSetupScene

How a scene's entities are lit by sphere (RE_RenderScene): which of them
are, how and with which lights is decided once, so the front end's choice
of their lights and the back end's lighting with them see the same
=================
*/
void R_SphereSetupScene(trRefdef_t *rd)
{
    rd->sphereLitShaders = r_drawspherelights->integer && !r_fastentlight->integer ? qtrue : qfalse;

    if (r_light_nolight->integer || ((rd->rdflags & RDF_NOWORLDMODEL) && !(rd->rdflags & RDF_HUD))) {
        rd->sphereLighting = SPHERE_LIGHTING_FULLBRIGHT;
    } else if (!(rd->rdflags & RDF_HUD)) {
        rd->sphereLighting = SPHERE_LIGHTING_WORLD;
    } else if (rd->rdflags & RDF_STUDIOLIGHT) {
        rd->sphereLighting = SPHERE_LIGHTING_STUDIO;
    } else if (!tr.world || (!rd->vieworg[0] && !rd->vieworg[1] && !rd->vieworg[2])) {
        rd->sphereLighting = SPHERE_LIGHTING_FULLBRIGHT;
    } else {
        rd->sphereLighting = SPHERE_LIGHTING_HUD;
    }
}

/*
=================
R_SphereLitSurface

Whether a surface of an entity is lit by sphere in the scene
(RB_RenderDrawSurfList): else by the light grid, or not lit
=================
*/
qboolean R_SphereLitSurface(const trRefdef_t *rd, const shader_t *shader, const trRefEntity_t *ent)
{
    return ent->e.tiki && rd->sphereLitShaders && shader->needsLSpherical && !shader->needsLGrid ? qtrue : qfalse;
}

// a light by its index in tr.sLights in an entity's lights (trRefEntity_t
// sphereLights)
static_assert(ARRAY_LEN(tr.sLights) <= 0x10000, "a light's index is an unsigned short");

/*
=================
R_SphereAddLight

A light of the entity's leaves: after its others when it lights the entity
(a negative light lights the invisible ones only; R_Sphere_LightLights) and,
when it needs a trace, is seen from where the entity's lighting is traced
from. The trace last: a light that doesn't light the entity takes none. The
back end takes MAX_REAL_LIGHTS at most, the sun first when the entity sees
it, so no more are chosen
=================
*/

static void R_SphereAddLight(
    trRefEntity_t   *ent,
    const vec3_t     worldOrigin,
    const vec3_t     origin,
    const vec3_t     traceOrigin,
    const spherel_t *light
)
{
    sphereLightLine_t r;

    if (ent->numSphereLights == MAX_REAL_LIGHTS - (ent->sunVisible ? 1 : 0)) {
        return;
    }
    if (light->intensity > 0 && (ent->e.renderfx & RF_INVISIBLE)) {
        return;
    }
    if (light->intensity < 0 && !(ent->e.renderfx & RF_INVISIBLE)) {
        return;
    }
    R_Sphere_LightLine(ent, worldOrigin, origin, light, &r);
    if (!R_Sphere_LightLights(light, &r)) {
        return;
    }
    if (light->needs_trace) {
        trace_t trace;

        ri.CM_BoxTrace(&trace, traceOrigin, light->origin, vec3_origin, vec3_origin, 0, MASK_LIGHT, 0);
        if (trace.fraction < 1) {
            return;
        }
    }

    ent->sphereLights[ent->numSphereLights++] = (unsigned short)(light - tr.sLights);
}

/*
=================
R_SphereLightEntity

An entity's sun and lights, from where the back end lights it
(R_Sphere_EntityOrigins): the sun when the entity is in the sun's leaves,
traced; the lights of the leaves around its lighting origin (all of them
in a map without vis) in the areas the view sees, each once
=================
*/
static void R_SphereLightEntity(trRefdef_t *rd, trRefEntity_t *ent)
{
    mnode_t *leaves[8];
    vec3_t   worldOrigin, origin, traceOrigin;
    float    radius;
    int      i, j;

    ent->sphereLit        = qtrue;
    ent->sunTraced        = qfalse;
    ent->sunVisible       = qfalse;
    ent->numSphereLights  = 0;
    VectorClear(ent->sunEnd);

    R_Sphere_EntityOrigins(rd, ent, worldOrigin, origin, &radius);
    R_Sphere_TraceOrigin(rd, ent, traceOrigin);

    Com_Memset(leaves, 0, sizeof(leaves));
    if (tr.world->vis) {
        R_SphereInLeafs(worldOrigin, radius, leaves, ARRAY_LEN(leaves));
    }

    if (s_sun.exists) {
        qboolean inSun = qtrue;

        // a sun in some leaves only (in their lights, first): the entity
        // has to be in one of them
        if (leaves[0] && tr.sSunLight.leaf == (mnode_t *)-1) {
            const mnode_t *leaf = NULL;

            for (i = 0; i < (int)ARRAY_LEN(leaves); i++) {
                leaf = leaves[i];
                if (!leaf) {
                    break;
                }

                if (leaf->numlights && leaf->lights[0] == &tr.sSunLight) {
                    break;
                }
            }

            if (!leaf || !leaf->numlights || leaf->lights[0] != &tr.sSunLight) {
                inSun = qfalse;
            }
        }

        if (inSun) {
            const sunTrace_t *st = R_Sphere_TraceSun(traceOrigin);

            ent->sunTraced  = qtrue;
            ent->sunVisible = st->hitSun;
            VectorCopy(st->endpos, ent->sunEnd);
        }
    }

    if (tr.world->vis) {
        // each once: a light can be in several of the leaves
        light_reference_count++;

        for (i = 0; i < (int)ARRAY_LEN(leaves) && leaves[i]; i++) {
            const mnode_t *leaf = leaves[i];

            if (!leaf->numlights) {
                continue;
            }

            for (j = (leaf->lights[0] == &tr.sSunLight ? 1 : 0); j < leaf->numlights; j++) {
                spherel_t *light = leaf->lights[j];
                byte       mask  = rd->areamask[light->leaf->area >> 3];

                if (!(mask & (1 << (light->leaf->area & 7))) && light->reference_count != light_reference_count) {
                    R_SphereAddLight(ent, worldOrigin, origin, traceOrigin, light);
                    light->reference_count = light_reference_count;
                }
            }
        }
    } else {
        for (i = 0; i < tr.numSLights; i++) {
            R_SphereAddLight(ent, worldOrigin, origin, traceOrigin, &tr.sLights[i]);
        }
    }
}

/*
=================
R_SphereLights

The sun and lights of the entities the view being built lights by sphere
(R_RenderView: its draw surfaces from firstDrawSurf), once an entity a
scene, for the back end (RB_Sphere_SetupEntity)
=================
*/
void R_SphereLights(int firstDrawSurf)
{
    trRefdef_t *rd = &tr.refdef;
    int         numDrawSurfs;
    int         i;

    // the other kinds of lighting take no lights
    if (rd->sphereLighting != SPHERE_LIGHTING_WORLD && rd->sphereLighting != SPHERE_LIGHTING_HUD) {
        return;
    }
    if (!rd->sphereLitShaders) {
        return;
    }

    // the surfaces that were kept: past MAX_DRAWSURFS, R_AddDrawSurf counts
    // on but wraps around (R_SortDrawSurfs)
    numDrawSurfs = rd->numDrawSurfs < MAX_DRAWSURFS ? rd->numDrawSurfs : MAX_DRAWSURFS;
    for (i = firstDrawSurf; i < numDrawSurfs; i++) {
        shader_t      *shader;
        int            entityNum;
        int            dlightMap;
        qboolean       bStaticModel;
        trRefEntity_t *ent;

        R_DecomposeSort(rd->drawSurfs[i].sort, &entityNum, &shader, &dlightMap, &bStaticModel);
        if (bStaticModel || entityNum >= rd->num_entities) {
            continue;
        }

        ent = &rd->entities[entityNum];
        if (ent->sphereLit || !R_SphereLitSurface(rd, shader, ent)) {
            continue;
        }

        R_SphereLightEntity(rd, ent);
    }
}

void RB_Grid_SetupEntity()
{
    VectorCopy(
        R_LightingRoot(&backEnd.refdef, backEnd.currentEntity)->e.lightingOrigin, backEnd.currentSphere->traceOrigin
    );
    RB_SetupEntityGridLighting();
}

void RB_Grid_SetupStaticModel()
{
    RB_SetupStaticModelGridLighting(&backEnd.refdef, backEnd.currentStaticModel, backEnd.currentStaticModel->origin);
}

void RB_Light_Fullbright(unsigned char *colors)
{
    int i;

    for (i = 0; i < tess.numVertexes; i++) {
        colors[i * 4]     = 0xFF;
        colors[i * 4 + 1] = 0xFF;
        colors[i * 4 + 2] = 0xFF;
        colors[i * 4 + 3] = 0xFF;
    }
}

void R_Sphere_InitLights()
{
    const char *ents;
    const char *ret;
    qboolean    bFlareDirSet;
    qboolean    bIsWorld;
    qboolean    bWorldProcessed;

    ents            = ri.CM_EntityString();
    bFlareDirSet    = qfalse;
    bIsWorld        = qfalse;
    bWorldProcessed = qfalse;

    s_sun.szFlareName[0] = 0;
    s_sun.exists         = qfalse;
    Com_Memset(s_sunTraces, 0, sizeof(s_sunTraces));

    for (int i = 0; i < MAX_SPHERE_LIGHTS; i++) {
        backEnd.spheres[i].TessFunction = &RB_Light_Real;
    }

    VectorClear(ambientlight);
    backEnd.spareSphere.TessFunction = &RB_Light_Real;
    backEnd.currentSphere            = &backEnd.spareSphere;
    bEntityOverbright                = qfalse;
    iEntityLightingMax               = tr.identityLightByte;
    s_sun.color[0] = s_sun.color[1] = s_sun.color[2] = tr.overbrightMult * 70;

    while (ents) {
        ret = COM_Parse((char **)&ents);
        if (*ret == '{' || *ret == '}') {
            continue;
        }

        if (!bWorldProcessed && !strcmp(ret, "classname")) {
            //
            // Added in 2.0
            //  Make sure that the world's properties are not overridden
            //  by some random entities
            //
            if (!strcmp(COM_Parse((char **)&ents), "worldspawn")) {
                bIsWorld = qtrue;
            } else {
                bWorldProcessed = qtrue;
            }

            continue;
        }

        if (!strcmp(ret, "suncolor") || !strcmp(ret, "sunlight")) {
            if (bWorldProcessed) {
                ri.Printf(PRINT_WARNING, "Multiple suncolors defined in map\n");
                continue;
            }

            sscanf(COM_Parse((char **)&ents), "%f %f %f", &s_sun.color[0], &s_sun.color[1], &s_sun.color[2]);
            s_sun.color[0] *= tr.overbrightMult;
            s_sun.color[1] *= tr.overbrightMult;
            s_sun.color[2] *= tr.overbrightMult;
            s_sun.exists = qtrue;
        } else if (!strcmp(ret, "sundirection")) {
            vec3_t dir;

            if (bWorldProcessed) {
                ri.Printf(PRINT_WARNING, "Multiple sundirections defined in map\n");
                continue;
            }

            sscanf(COM_Parse((char **)&ents), "%f %f %f", &dir[0], &dir[1], &dir[2]);
            AngleVectorsLeft(dir, s_sun.direction, 0, 0);

            s_sun.exists = qtrue;
            if (!bFlareDirSet) {
                s_sun.flaredirection[0] = s_sun.direction[0];
                s_sun.flaredirection[1] = s_sun.direction[1];
                s_sun.flaredirection[2] = s_sun.direction[2];
            }
        } else if (!strcmp(ret, "sunflaredirection")) {
            vec3_t dir;

            if (bWorldProcessed) {
                continue;
            }

            sscanf(COM_Parse((char **)&ents), "%f %f %f", &dir[0], &dir[1], &dir[2]);
            AngleVectorsLeft(dir, s_sun.flaredirection, 0, 0);
            bFlareDirSet = qtrue;
        } else if (!strcmp(ret, "sunflarename")) {
            if (bWorldProcessed) {
                continue;
            }

            Q_strncpyz(s_sun.szFlareName, COM_Parse((char **)&ents), sizeof(s_sun.szFlareName));
        } else if (!strcmp(ret, "ambientlight")) {
            if (bWorldProcessed) {
                ri.Printf(PRINT_WARNING, "Multiple ambientlights defined in map\n");
                continue;
            }
            sscanf(COM_Parse((char **)&ents), "%f %f %f", &ambientlight[0], &ambientlight[1], &ambientlight[2]);
        } else if (!strcmp(ret, "overbright")) {
            if (bWorldProcessed) {
                continue;
            }

            ret = COM_Parse((char **)&ents);
            if (strcmp(ret, "world") || strcmp(ret, "none")) {
                bEntityOverbright  = qtrue;
                iEntityLightingMax = 0xFF;
            }
        } else {
            COM_Parse((char **)&ents);
        }
    }

    if (s_sun.exists && !s_sun.szFlareName[0]) {
        Q_strncpyz(s_sun.szFlareName, "sun", sizeof(s_sun.szFlareName));
    }
}

static qboolean R_CheckAddLightToList(spherel_t *pLight, const vec3_t vPos, float *pfFalloff)
{
    vec3_t vDelta;

    if (pLight->intensity < 0) {
        return qfalse;
    }

    VectorSubtract(pLight->origin, vPos, vDelta);
    *pfFalloff = pLight->intensity * 7500.0 / VectorLengthSquared(vDelta);

    return *pfFalloff >= 5.0;
}

static void R_InsertLightIntoList(spherel_t *pLight, float fIntensity, gatheredLight_t **pLightsList)
{
    gatheredLight_t *pCurrLight;
    gatheredLight_t *pLastLight;

    if (pLightsList[0]->pPrev->fIntensity >= fIntensity) {
        return;
    }

    if (fIntensity > pLightsList[0]->fIntensity) {
        pLightsList[0]             = pLightsList[0]->pPrev;
        pLightsList[0]->pLight     = pLight;
        pLightsList[0]->fIntensity = fIntensity;
        return;
    }

    pCurrLight = pLightsList[0]->pNext;
    if (!pCurrLight) {
        return;
    }

    while (pCurrLight->fIntensity >= fIntensity) {
        pCurrLight = pCurrLight->pNext;
        if (!pCurrLight) {
            return;
        }
    }

    pLastLight                   = pLightsList[0]->pPrev->pPrev;
    pCurrLight->pPrev->pNext     = pLightsList[0]->pPrev;
    pLightsList[0]->pPrev->pPrev = pCurrLight->pPrev;
    pLightsList[0]->pPrev->pNext = pCurrLight;
    pCurrLight->pPrev            = pLightsList[0]->pPrev;
    pLastLight->pNext            = pLightsList[0];
    pLightsList[0]->pPrev        = pLastLight;
    pCurrLight                   = pCurrLight->pPrev;
    pCurrLight->fIntensity       = fIntensity;
    pCurrLight->pLight           = pLight;
}

#define MAX_GATHERED_LIGHTS 8

int R_GatherLightSources(const vec3_t vPos, vec3_t *pvLightPos, vec3_t *pvLightIntensity, int iMaxLights)
{
    int              i, j;
    int              iLightCount;
    vec3_t           vEnd;
    vec3_t           vDelta;
    spherel_t       *pCurrLight;
    gatheredLight_t  lights[MAX_GATHERED_LIGHTS];
    gatheredLight_t *pLightsHead;
    gatheredLight_t *pLightsCurr;
    float            fFalloff;
    trace_t          trace;
    mnode_t         *leaf;

    fFalloff = 0;
    leaf     = NULL;

    if (iMaxLights <= 0 || !r_drawspherelights->integer) {
        return 0;
    }

    memset(lights, 0, sizeof(lights));

    for (j = 0; j < MAX_GATHERED_LIGHTS - 2; j++) {
        lights[j + 1].pNext = &lights[j + 2];
        lights[j + 1].pPrev = &lights[j];
    }

    lights[0].pNext                       = &lights[1];
    lights[0].pPrev                       = &lights[MAX_GATHERED_LIGHTS - 1];
    lights[MAX_GATHERED_LIGHTS - 1].pNext = &lights[0];
    lights[MAX_GATHERED_LIGHTS - 1].pPrev = &lights[MAX_GATHERED_LIGHTS - 2];
    pLightsHead                           = &lights[0];

    if (tr.world->vis) {
        leaf = R_PointInLeaf(vPos);
        if (leaf->area == -1 || !leaf->numlights) {
            leaf = NULL;
        }
    }

    if (leaf) {
        if (leaf->numlights) {
            light_reference_count++;

            for (i = (leaf->lights[0] == &tr.sSunLight ? 1 : 0); i < leaf->numlights; i++) {
                pCurrLight = leaf->lights[i];
                if (pCurrLight->leaf != (mnode_t *)-1) {
                    // the front end's: the last scene with the world's (the back
                    // end's refdef is the render thread's with r_smp)
                    byte mask = tr.refdef.areamask[pCurrLight->leaf->area >> 3];

                    if (!(mask & (1 << (pCurrLight->leaf->area & 7)))
                        && pCurrLight->reference_count != light_reference_count) {
                        if (R_CheckAddLightToList(pCurrLight, vPos, &fFalloff)) {
                            R_InsertLightIntoList(pCurrLight, fFalloff, &pLightsHead);
                        }

                        pCurrLight->reference_count = light_reference_count;
                    }
                }
            }
        }
    } else {
        for (i = 0; i < tr.numSLights; i++) {
            pCurrLight = &tr.sLights[i];

            if (R_CheckAddLightToList(pCurrLight, vPos, &fFalloff)) {
                R_InsertLightIntoList(pCurrLight, fFalloff, &pLightsHead);
            }
        }
    }

    iLightCount = 0;

    if (s_sun.exists) {
        if (leaf && leaf->numlights && leaf->lights[0] == &tr.sSunLight) {
            VectorMA(vPos, 16384.0, s_sun.direction, vEnd);
            ri.CM_BoxTrace(&trace, vPos, vEnd, vec3_origin, vec3_origin, 0, MASK_LIGHT, 0);

            if (trace.surfaceFlags & SURF_SKY) {
                VectorMA(vPos, 16384.0, s_sun.direction, pvLightPos[0]);
                pvLightIntensity[0][0] = s_sun.color[0] * (1.0 / 510.0);
                pvLightIntensity[0][1] = s_sun.color[1] * (1.0 / 510.0);
                pvLightIntensity[0][2] = s_sun.color[2] * (1.0 / 510.0);
                iLightCount            = 1;
            }
        }
    }

    pLightsCurr = pLightsHead;

    for (; iLightCount < iMaxLights && iLightCount < MAX_GATHERED_LIGHTS && pLightsCurr->pLight; iLightCount++) {
        VectorCopy(pLightsCurr->pLight->origin, pvLightPos[iLightCount]);
        vDelta[0] = pLightsCurr->fIntensity / 200.0 * pLightsCurr->pLight->color[0];
        vDelta[1] = pLightsCurr->fIntensity / 200.0 * pLightsCurr->pLight->color[1];
        vDelta[2] = pLightsCurr->fIntensity / 200.0 * pLightsCurr->pLight->color[2];

        if (vDelta[0] > 1.0 || vDelta[1] > 1.0 || vDelta[2] > 1.0) {
            NormalizeColor(vDelta, vDelta);
        }

        VectorCopy(vDelta, pvLightIntensity[iLightCount]);
        pLightsCurr = pLightsCurr->pNext;
        if (pLightsCurr == pLightsHead) {
            break;
        }
    }

    return iLightCount;
}
