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

// tr_staticmodels.cpp -- static model rendering

#include "tr_local.h"
#include "../corepp/tiki.h"

#if defined(__aarch64__) || defined(__ARM_NEON)
#include <arm_neon.h>
#endif

#define MAX_STATIC_MODELS_SURFS    8192
#define MAX_DISTINCT_STATIC_MODELS 1000

int             g_nStaticSurfaces;
staticSurface_t g_staticSurfaces[MAX_STATIC_MODELS_SURFS];
qboolean        g_bInfostaticmodels = qfalse;

/*
==============
R_InitStaticModels
==============
*/
void R_InitStaticModels(void)
{
    cStaticModelUnpacked_t *pSM;
    char                    szTemp[1024];
    skelBoneCache_t         bones[128];
    float                   radius;
    int                     i, j, k, l;

    g_bInfostaticmodels = qfalse;

    if (tr.overbrightShift) {
        for (i = 0; i < tr.world->numStaticModelData; i++) {
            int r, g, b;

            r = (int)((float)tr.world->staticModelData[i * 4] * tr.overbrightMult);
            g = (int)((float)tr.world->staticModelData[i * 4 + 1] * tr.overbrightMult);
            b = (int)((float)tr.world->staticModelData[i * 4 + 2] * tr.overbrightMult);

            if (r > 0xFF || g > 0xFF || b > 0xFF) {
                float t;

                t = 255.0 / (float)Q_max(r, Q_max(g, b));

                r = (int)((float)r * t);
                g = (int)((float)g * t);
                b = (int)((float)b * t);
            }

            tr.world->staticModelData[i * 4]     = r;
            tr.world->staticModelData[i * 4 + 1] = g;
            tr.world->staticModelData[i * 4 + 2] = b;
        }
    }

    for (i = 0; i < tr.world->numStaticModels; i++) {
        vec3_t mins, maxs;

        pSM = &tr.world->staticModels[i];

        pSM->bRendered = qfalse;
        AngleVectorsLeft(pSM->angles, pSM->axis[0], pSM->axis[1], pSM->axis[2]);

        if (!strnicmp(pSM->model, "models", 6)) {
            Q_strncpyz(szTemp, pSM->model, sizeof(szTemp));
        } else {
            Com_sprintf(szTemp, sizeof(szTemp), "models/%s", pSM->model);
        }

        ri.FS_CanonicalFilename(szTemp);
        pSM->tiki = ri.TIKI_RegisterTikiFlags(szTemp, qfalse);

        if (!pSM->tiki) {
            ri.Printf(PRINT_WARNING, "^~^~^: Warning: Cannot Load Static Model %s\n", szTemp);
            continue;
        }

        //
        // register shaders
        //
        for (j = 0; j < pSM->tiki->num_surfaces; j++) {
            dtikisurface_t *surf = &pSM->tiki->surfaces[j];

            for (k = 0; k < surf->numskins; k++) {
                if (surf->shader[k][0]) {
                    shader_t *sh = R_FindShader(
                        surf->shader[k], -1, !(surf->flags & TIKI_SURF_NOMIPMAPS), r_picmip->integer, qtrue, qtrue
                    );
                    surf->hShader[k] = sh->index;

                    // Changed in Reloaded: static models don't fade with distance (alphaGen distFade,
                    //  oneMinusDistFade, tikiDistFade). Their fade starts past any map, so they're drawn
                    //  as up close and a layer drawn only far away (a tree's flat far sprite) never is.
                    //  The maps' own fade bushes out by 3500 units at the latest (static_tree4_*):
                    //  someone hiding in one stood in plain view of a sniper further away.
                    sh->fDistNear = 2 * WORLD_SIZE;
                } else {
                    surf->hShader[k] = 0;
                }
            }
        }

        // prepare the skeleton frame for the static model
        ri.TIKI_GetSkelAnimFrame(pSM->tiki, bones, &radius, &mins, &maxs);
        pSM->cull_radius = radius * pSM->tiki->load_scale * pSM->scale;

        for (j = 0; j < pSM->tiki->numMeshes; j++) {
            skelHeaderGame_t  *skelmodel = ri.TIKI_GetSkel(pSM->tiki->mesh[j]);
            skelSurfaceGame_t *surf;

            if (!skelmodel) {
                ri.Printf(PRINT_WARNING, "^~^~^: Warning: Missing mesh %d in Static Model %s\n", j, pSM->model);
                continue;
            }

            surf = skelmodel->pSurfaces;

            for (k = 0; k < skelmodel->numSurfaces; k++, surf = surf->pNext) {
                byte             *buf;
                byte             *p;
                skelWeight_t     *weight;
                skeletorVertex_t *vert;

                if (surf->pStaticXyz) {
                    continue;
                }

                // allocate static vectors
                p = buf =
                    (byte *)ri.TIKI_Alloc((sizeof(vec4_t) + sizeof(vec4_t) + sizeof(vec2_t) * 2) * surf->numVerts);
                surf->pStaticXyz = (vec4_t *)p;
                p += sizeof(vec4_t) * surf->numVerts;
                surf->pStaticNormal = (vec4_t *)p;
                p += sizeof(vec4_t) * surf->numVerts;
                surf->pStaticTexCoords = (vec2_t(*)[2])p;

                vert = surf->pVerts;

                for (l = 0; l < surf->numVerts; l++) {
                    int              channel;
                    skelBoneCache_t *bone;

                    weight = (skelWeight_t *)((byte *)vert + sizeof(skeletorVertex_t)
                                              + vert->numMorphs * sizeof(skeletorMorph_t));

                    if (j > 0) {
                        channel = ri.TIKI_GetLocalChannel(pSM->tiki, skelmodel->pBones[weight->boneIndex].channel);
                    } else {
                        channel = weight->boneIndex;
                    }

                    bone = &bones[channel];

                    surf->pStaticXyz[l][0] =
                        ((weight->offset[0] * bone->matrix[0][0] + weight->offset[1] * bone->matrix[1][0]
                          + weight->offset[2] * bone->matrix[2][0])
                         + bone->offset[0])
                        * weight->boneWeight;
                    surf->pStaticXyz[l][1] =
                        ((weight->offset[0] * bone->matrix[0][1] + weight->offset[1] * bone->matrix[1][1]
                          + weight->offset[2] * bone->matrix[2][1])
                         + bone->offset[1])
                        * weight->boneWeight;
                    surf->pStaticXyz[l][2] =
                        ((weight->offset[0] * bone->matrix[0][2] + weight->offset[1] * bone->matrix[1][2]
                          + weight->offset[2] * bone->matrix[2][2])
                         + bone->offset[2])
                        * weight->boneWeight;
                    surf->pStaticXyz[l][3] = 0.f;

                    surf->pStaticNormal[l][0] = vert->normal[0] * bone->matrix[0][0]
                                              + vert->normal[1] * bone->matrix[1][0]
                                              + vert->normal[2] * bone->matrix[2][0];
                    surf->pStaticNormal[l][1] = vert->normal[0] * bone->matrix[0][1]
                                              + vert->normal[1] * bone->matrix[1][1]
                                              + vert->normal[2] * bone->matrix[2][1];
                    surf->pStaticNormal[l][2] = vert->normal[0] * bone->matrix[0][2]
                                              + vert->normal[1] * bone->matrix[1][2]
                                              + vert->normal[2] * bone->matrix[2][2];
                    surf->pStaticNormal[l][3] = 0.f;

                    surf->pStaticTexCoords[l][0][0] = vert->texCoords[0];
                    surf->pStaticTexCoords[l][0][1] = vert->texCoords[1];
                    surf->pStaticTexCoords[l][1][0] = vert->texCoords[0];
                    surf->pStaticTexCoords[l][1][1] = vert->texCoords[1];

                    vert = (skeletorVertex_t *)((byte *)vert + sizeof(skeletorVertex_t)
                                                + sizeof(skeletorMorph_t) * vert->numMorphs
                                                + sizeof(skelWeight_t) * vert->numWeights);
                }
            }
        }

        // Compute exact local-space bounding sphere radius and max normal*st factor for AGEN_DIST_FADE early-out
        {
            float maxRadSq = 0.0f;
            float maxSt    = 1.0f;
            for (j = 0; j < pSM->tiki->numMeshes; j++) {
                skelHeaderGame_t  *skelmodel = ri.TIKI_GetSkel(pSM->tiki->mesh[j]);
                skelSurfaceGame_t *surf;
                if (!skelmodel) {
                    continue;
                }
                for (k = 0, surf = skelmodel->pSurfaces; k < skelmodel->numSurfaces; k++, surf = surf->pNext) {
                    if (!surf->pStaticXyz) {
                        continue;
                    }
                    for (l = 0; l < surf->numVerts; l++) {
                        const float *xyz = surf->pStaticXyz[l];
                        float        r2  = xyz[0] * xyz[0] + xyz[1] * xyz[1] + xyz[2] * xyz[2];
                        if (r2 > maxRadSq) {
                            maxRadSq = r2;
                        }
                        const float *nrm   = surf->pStaticNormal[l];
                        float        nLen  = sqrtf(nrm[0] * nrm[0] + nrm[1] * nrm[1] + nrm[2] * nrm[2]);
                        float        stAbs = fabsf(surf->pStaticTexCoords[l][0][0]);
                        float        tAbs  = fabsf(surf->pStaticTexCoords[l][0][1]);
                        if (tAbs > stAbs) {
                            stAbs = tAbs;
                        }
                        if (stAbs < 1.0f) {
                            stAbs = 1.0f;
                        }
                        float factor = fmaxf(nLen, 1.0f) * stAbs;
                        if (factor > maxSt) {
                            maxSt = factor;
                        }
                    }
                }
            }
            pSM->maxVertRadius = (maxRadSq > 0.0f) ? (sqrtf(maxRadSq) + 0.01f) : 0.0f;
            pSM->maxVertSt     = maxSt + 0.01f;
        }
    }

    // Build 16B-aligned SoA world-sphere arrays for 4-model NEON frustum culling
    if (tr.world->numStaticModels > 0) {
        const int padded = (tr.world->numStaticModels + 3) & ~3;
        float    *soaBuf = (float *)ri.Hunk_Alloc((size_t)padded * 4 * sizeof(float), h_dontcare);
        tr.world->smWorldX      = soaBuf + padded * 0;
        tr.world->smWorldY      = soaBuf + padded * 1;
        tr.world->smWorldZ      = soaBuf + padded * 2;
        tr.world->smWorldRadius = soaBuf + padded * 3;
        for (i = 0; i < tr.world->numStaticModels; i++) {
            pSM = &tr.world->staticModels[i];
            if (pSM->tiki) {
                float  s = pSM->tiki->load_scale * pSM->scale;
                vec3_t local;
                VectorScale(pSM->tiki->load_origin, s, local);
                tr.world->smWorldX[i] =
                    pSM->origin[0] + local[0] * pSM->axis[0][0] + local[1] * pSM->axis[1][0] + local[2] * pSM->axis[2][0];
                tr.world->smWorldY[i] =
                    pSM->origin[1] + local[0] * pSM->axis[0][1] + local[1] * pSM->axis[1][1] + local[2] * pSM->axis[2][1];
                tr.world->smWorldZ[i] =
                    pSM->origin[2] + local[0] * pSM->axis[0][2] + local[1] * pSM->axis[1][2] + local[2] * pSM->axis[2][2];
                tr.world->smWorldRadius[i] = pSM->cull_radius;
            } else {
                tr.world->smWorldX[i]      = 0.0f;
                tr.world->smWorldY[i]      = 0.0f;
                tr.world->smWorldZ[i]      = 0.0f;
                tr.world->smWorldRadius[i] = -1e30f;
            }
        }
        for (; i < padded; i++) {
            tr.world->smWorldX[i]      = 0.0f;
            tr.world->smWorldY[i]      = 0.0f;
            tr.world->smWorldZ[i]      = 0.0f;
            tr.world->smWorldRadius[i] = -1e30f;
        }
    }

    tr.refdef.numStaticModels    = tr.world->numStaticModels;
    tr.refdef.staticModels       = tr.world->staticModels;
    tr.refdef.numStaticModelData = tr.world->numStaticModelData;
    tr.refdef.staticModelData    = tr.world->staticModelData;

    R_UploadStaticModels();
}

/*
==============
R_UploadStaticModels

The static models' vertexes in the static vertex buffer, one staticModelVert_t per static model color (the
index RB_StaticMesh reads the color at): RB_StaticMesh leaves their vertexes there. The surfaces are walked as
R_AddStaticModelSurfaces walks them. A model whose colors are out of range or shared with another model, or
not opaque (the vertex-lit iterator's alphaGen identity would change them), stays on the CPU.
==============
*/
void R_UploadStaticModels(void)
{
    cStaticModelUnpacked_t *pSM;
    staticModelVert_t      *verts;
    byte                   *uses;
    int                     numVerts, offset;
    int                     i, j, l, mesh, ofs, first;

    tr.world->staticModelVerts = 0;
    for (i = 0; i < tr.world->numStaticModels; i++) {
        tr.world->staticModels[i].staticVerts = qfalse;
    }

    numVerts = tr.world->numStaticModelData;
    if (!numVerts || !tr.world->staticModelData) {
        return;
    }

    verts = (staticModelVert_t *)ri.Hunk_AllocateTempMemory(numVerts * sizeof(staticModelVert_t) + numVerts);
    uses  = (byte *)(verts + numVerts);
    memset(verts, 0, numVerts * sizeof(staticModelVert_t) + numVerts);

    // which models' colors are their own: count the users of each color
    for (i = 0; i < tr.world->numStaticModels; i++) {
        pSM = &tr.world->staticModels[i];
        if (!pSM->tiki) {
            continue;
        }

        pSM->staticVerts = qtrue;
        first            = pSM->firstVertexData / sizeof(color4ub_t);
        ofs              = 0;
        for (mesh = 0; mesh < pSM->tiki->numMeshes; mesh++) {
            skelHeaderGame_t  *skelmodel = ri.TIKI_GetSkel(pSM->tiki->mesh[mesh]);
            skelSurfaceGame_t *surface;

            if (!skelmodel) {
                continue;
            }

            surface = skelmodel->pSurfaces;
            for (j = 0; j < skelmodel->numSurfaces; j++, ofs += surface->numVerts, surface = surface->pNext) {
                if (first < 0 || first + ofs + surface->numVerts > numVerts) {
                    pSM->staticVerts = qfalse;
                    continue;
                }
                for (l = 0; l < surface->numVerts; l++) {
                    if (uses[first + ofs + l] < 255) {
                        uses[first + ofs + l]++;
                    }
                }
            }
        }
    }

    // the models whose colors are all their own and opaque: their vertexes
    for (i = 0; i < tr.world->numStaticModels; i++) {
        pSM = &tr.world->staticModels[i];
        if (!pSM->staticVerts) {
            continue;
        }

        first = pSM->firstVertexData / sizeof(color4ub_t);
        ofs   = 0;
        for (mesh = 0; mesh < pSM->tiki->numMeshes && pSM->staticVerts; mesh++) {
            skelHeaderGame_t  *skelmodel = ri.TIKI_GetSkel(pSM->tiki->mesh[mesh]);
            skelSurfaceGame_t *surface;

            if (!skelmodel) {
                continue;
            }

            surface = skelmodel->pSurfaces;
            for (j = 0; j < skelmodel->numSurfaces && pSM->staticVerts; j++, ofs += surface->numVerts, surface = surface->pNext) {
                for (l = 0; l < surface->numVerts; l++) {
                    const int index = first + ofs + l;
                    const byte *color = &tr.world->staticModelData[index * sizeof(color4ub_t)];
                    if (uses[index] != 1 || color[3] != 0xFF) {
                        // A rejected model owns no slots used by an accepted one.
                        pSM->staticVerts = qfalse;
                        break;
                    }
                    if (!surface->pStaticXyz) {
                        continue;
                    }
                    staticModelVert_t *v = &verts[index];
                    VectorCopy(surface->pStaticXyz[l], v->xyz);
                    VectorCopy2D(surface->pStaticTexCoords[l][0], v->st);
                    memcpy(v->color, color, sizeof(v->color));
                }
            }
        }
    }

    offset = mbStaticData(verts, numVerts * sizeof(staticModelVert_t));
    ri.Hunk_FreeTempMemory(verts);

    if (offset <= 0) {
        for (i = 0; i < tr.world->numStaticModels; i++) {
            tr.world->staticModels[i].staticVerts = qfalse;
        }
        return;
    }
    tr.world->staticModelVerts = offset;
}

/*
==============
R_CullStaticModel
==============
*/
static int R_CullStaticModel(dtiki_t *tiki, float fScale, const vec3_t vLocalOrg)
{
    vec3_t bounds[2];
    int    i;
    int    cull;

    for (i = 0; i < 3; i++) {
        bounds[0][i] = vLocalOrg[i] + tiki->a->mins[i] * fScale;
        bounds[1][i] = vLocalOrg[i] + tiki->a->maxs[i] * fScale;
    }

    cull = R_CullLocalBox(bounds);

    if (r_showcull->integer & 4) {
        float  fR, fG, fB;
        vec3_t vAngles;

        switch (cull) {
        case CULL_CLIP:
            fR = 1.0f;
            fG = 1.0f;
            fB = 0.0f;
            break;
        case CULL_IN:
            fR = 0.0f;
            fG = 1.0f;
            fB = 0.0f;
            break;
        case CULL_OUT:
            fR = 1.0f;
            fG = 0.2f;
            fB = 0.2f;
            for (i = 0; i < 2; i++) {
                bounds[0][i] = bounds[0][i] - 16.0;
                bounds[1][i] = bounds[1][i] + 16.0;
            }
            break;
        default:
            return cull;
        }

        MatrixToEulerAngles(tr.ori.axis, vAngles);
        R_DebugRotatedBBox(tr.ori.origin, vAngles, bounds[0], bounds[1], fR, fG, fB, 0.5);
    }

    switch (cull) {
    case CULL_CLIP:
        tr.pc.c_box_cull_md3_clip++;
        break;
    case CULL_IN:
        tr.pc.c_box_cull_md3_in++;
        break;
    case CULL_OUT:
        tr.pc.c_box_cull_md3_out++;
        break;
    }

    return cull;
}

/*
==============
R_AddStaticModelSurfaces
==============
*/
void R_AddStaticModelSurfaces(void)
{
    cStaticModelUnpacked_t *SM;
    int                     i, j, k;
    int                     ofsStaticData;
    int                     iRadiusCull;
    dtiki_t                *tiki;
    float                   tiki_scale;
    vec3_t                  tiki_localorigin;
    vec3_t                  tiki_worldorigin;
    cStaticModelUnpacked_t *lastModel = NULL;

    if (!tr.world->numStaticModels) {
        return;
    }

    tr.shiftedIsStatic = (1 << QSORT_STATICMODEL_SHIFT);

#if defined(__aarch64__) || defined(__ARM_NEON)
    const qboolean useNeonBatch =
        (tr.world->smWorldX && !r_nocull->integer && !(r_showcull->integer & 8)) ? qtrue : qfalse;
    const float32x4_t n0x = vdupq_n_f32(tr.viewParms.frustum[0].normal[0]);
    const float32x4_t n0y = vdupq_n_f32(tr.viewParms.frustum[0].normal[1]);
    const float32x4_t n0z = vdupq_n_f32(tr.viewParms.frustum[0].normal[2]);
    const float32x4_t d0  = vdupq_n_f32(tr.viewParms.frustum[0].dist);
    const float32x4_t n1x = vdupq_n_f32(tr.viewParms.frustum[1].normal[0]);
    const float32x4_t n1y = vdupq_n_f32(tr.viewParms.frustum[1].normal[1]);
    const float32x4_t n1z = vdupq_n_f32(tr.viewParms.frustum[1].normal[2]);
    const float32x4_t d1  = vdupq_n_f32(tr.viewParms.frustum[1].dist);
    const float32x4_t n2x = vdupq_n_f32(tr.viewParms.frustum[2].normal[0]);
    const float32x4_t n2y = vdupq_n_f32(tr.viewParms.frustum[2].normal[1]);
    const float32x4_t n2z = vdupq_n_f32(tr.viewParms.frustum[2].normal[2]);
    const float32x4_t d2  = vdupq_n_f32(tr.viewParms.frustum[2].dist);
    const float32x4_t n3x = vdupq_n_f32(tr.viewParms.frustum[3].normal[0]);
    const float32x4_t n3y = vdupq_n_f32(tr.viewParms.frustum[3].normal[1]);
    const float32x4_t n3z = vdupq_n_f32(tr.viewParms.frustum[3].normal[2]);
    const float32x4_t d3  = vdupq_n_f32(tr.viewParms.frustum[3].dist);
    const qboolean    hasExtra = (tr.viewParms.fog.extrafrustums > 0) ? qtrue : qfalse;
    const float32x4_t n4x = hasExtra ? vdupq_n_f32(tr.viewParms.frustum[4].normal[0]) : vdupq_n_f32(0.0f);
    const float32x4_t n4y = hasExtra ? vdupq_n_f32(tr.viewParms.frustum[4].normal[1]) : vdupq_n_f32(0.0f);
    const float32x4_t n4z = hasExtra ? vdupq_n_f32(tr.viewParms.frustum[4].normal[2]) : vdupq_n_f32(0.0f);
    const float32x4_t d4  = hasExtra ? vdupq_n_f32(tr.viewParms.frustum[4].dist) : vdupq_n_f32(0.0f);
    int               batchCull[4];
#endif

    for (i = 0; i < tr.world->numStaticModels; i++) {
#if defined(__aarch64__) || defined(__ARM_NEON)
        if (useNeonBatch) {
            if ((i & 3) == 0) {
                float32x4_t x  = vld1q_f32(tr.world->smWorldX + i);
                float32x4_t y  = vld1q_f32(tr.world->smWorldY + i);
                float32x4_t z  = vld1q_f32(tr.world->smWorldZ + i);
                float32x4_t r  = vld1q_f32(tr.world->smWorldRadius + i);
                float32x4_t nr = vnegq_f32(r);

                float32x4_t s0   = vsubq_f32(vfmaq_f32(vfmaq_f32(vmulq_f32(y, n0y), x, n0x), z, n0z), d0);
                float32x4_t s1   = vsubq_f32(vfmaq_f32(vfmaq_f32(vmulq_f32(y, n1y), x, n1x), z, n1z), d1);
                float32x4_t s2   = vsubq_f32(vfmaq_f32(vfmaq_f32(vmulq_f32(y, n2y), x, n2x), z, n2z), d2);
                float32x4_t s3   = vsubq_f32(vfmaq_f32(vfmaq_f32(vmulq_f32(y, n3y), x, n3x), z, n3z), d3);
                float32x4_t minD = vminq_f32(vminq_f32(s0, s1), vminq_f32(s2, s3));
                if (hasExtra) {
                    float32x4_t s4 = vsubq_f32(vfmaq_f32(vfmaq_f32(vmulq_f32(y, n4y), x, n4x), z, n4z), d4);
                    minD           = vminq_f32(minD, s4);
                }

                uint32x4_t isOut  = vcltq_f32(minD, nr);
                uint32x4_t isClip = vcleq_f32(minD, r);
                uint32x4_t res =
                    vbslq_u32(isOut, vdupq_n_u32(CULL_OUT), vbslq_u32(isClip, vdupq_n_u32(CULL_CLIP), vdupq_n_u32(CULL_IN)));
                vst1q_s32(batchCull, vreinterpretq_s32_u32(res));
                if (vminvq_u32(isOut) != 0) {
                    i += 3;
                    continue;
                }
            }
            iRadiusCull = batchCull[i & 3];
            if (iRadiusCull == CULL_OUT) {
                continue;
            }
            SM   = &tr.world->staticModels[i];
            tiki = SM->tiki;
            if (!tiki) {
                continue;
            }
            tr.currentEntityNum = i;
            tr.shiftedEntityNum = i << QSORT_ENTITYNUM_SHIFT;
            VectorCopy(SM->origin, tr.ori.origin);
            AxisCopy(SM->axis, tr.ori.axis);
            lastModel        = SM;
            ofsStaticData    = 0;
            tiki_scale       = tiki->load_scale * SM->scale;
            VectorScale(tiki->load_origin, tiki_scale, tiki_localorigin);
            tiki_worldorigin[0] = tr.world->smWorldX[i];
            tiki_worldorigin[1] = tr.world->smWorldY[i];
            tiki_worldorigin[2] = tr.world->smWorldZ[i];
        } else
#endif
        {
            SM = &tr.world->staticModels[i];

            tiki = SM->tiki;

            if (!tiki) {
                continue;
            }

            tr.currentEntityNum = i;
            tr.shiftedEntityNum = i << QSORT_ENTITYNUM_SHIFT;

            // Culling needs only the origin and axes. The backend builds the
            // model-view matrix when it draws the surface.
            VectorCopy(SM->origin, tr.ori.origin);
            AxisCopy(SM->axis, tr.ori.axis);
            lastModel = SM;

            ofsStaticData = 0;

            // get the world position
            tiki_scale = tiki->load_scale * SM->scale;
            VectorScale(tiki->load_origin, tiki_scale, tiki_localorigin);
            R_LocalPointToWorld(tiki_localorigin, tiki_worldorigin);

            iRadiusCull = R_CullPointAndRadius(tiki_worldorigin, SM->cull_radius);

            if (r_showcull->integer & 8) {
                switch (iRadiusCull) {
                case CULL_IN:
                    R_DebugCircle(tiki_worldorigin, SM->cull_radius * 1.2, 0.0, 1.0, 0.0, 0.5, 0);
                    break;
                case CULL_OUT:
                    R_DebugCircle(tiki_worldorigin, SM->cull_radius * 1.4 + 16.0, 1.0, 0.2, 0.2, 0.5, 0);
                    break;
                }
            }
        }

        if (iRadiusCull != CULL_OUT
            && (iRadiusCull != CULL_CLIP || R_CullStaticModel(SM->tiki, tiki_scale, tiki_localorigin) != CULL_OUT)) {
            dtikisurface_t *dsurf;

            if (tr.viewParms.isPortal) {
                SM->lodpercentage[1] = R_CalcLod(tiki_worldorigin, SM->cull_radius / SM->scale);
            } else {
                SM->lodpercentage[0] = R_CalcLod(tiki_worldorigin, SM->cull_radius / SM->scale);
            }

            //
            // draw all meshes
            //
            dsurf = tiki->surfaces;
            for (int mesh = 0; mesh < tiki->numMeshes; mesh++) {
                skelHeaderGame_t  *skelmodel = ri.TIKI_GetSkel(tiki->mesh[mesh]);
                skelSurfaceGame_t *surface;
                staticSurface_t   *s_surface;
                shader_t          *shader;
                float              fDist;
                vec3_t             vDelta;

                if (!skelmodel) {
                    continue;
                }

                //
                // draw all surfaces
                //
                surface = skelmodel->pSurfaces;
                for (j = 0; j < skelmodel->numSurfaces;
                     j++, ofsStaticData += surface->numVerts, surface = surface->pNext, dsurf++) {
                    if (g_nStaticSurfaces >= MAX_STATIC_MODELS_SURFS) {
                        ri.Printf(
                            PRINT_DEVELOPER,
                            "^~^~^ ERROR: MAX_STATIC_MODELS_SURFS exceeded - surface of '%s' skipped\n",
                            tiki->a->name
                        );
                        continue;
                    }

                    s_surface                = &g_staticSurfaces[g_nStaticSurfaces++];
                    s_surface->ident         = SF_TIKI_STATIC;
                    s_surface->ofsStaticData = ofsStaticData;
                    s_surface->surface       = surface;
                    s_surface->meshNum       = mesh;

                    shader = tr.shaders[dsurf->hShader[0]];

                    if (shader->numUnfoggedPasses == 1 && !r_nocull->integer) {
                        switch (shader->unfoggedStages[0]->alphaGen) {
                        case AGEN_DIST_FADE:
                            if (R_DistanceCullPointAndRadius(
                                    shader->fDistNear + shader->fDistRange, tiki_worldorigin, SM->cull_radius
                                )
                                == CULL_OUT) {
                                continue;
                            }
                            break;
                        case AGEN_ONE_MINUS_DIST_FADE:
                            if (R_DistanceCullPointAndRadius(shader->fDistNear, tiki_worldorigin, SM->cull_radius)
                                == CULL_IN) {
                                continue;
                            }
                            break;
                        case AGEN_TIKI_DIST_FADE:
                            fDist = (shader->fDistNear + shader->fDistRange);
                            VectorSubtract(tiki_worldorigin, tr.viewParms.ori.origin, vDelta);
                            if (VectorLengthSquared(vDelta) >= Square(fDist)) {
                                continue;
                            }
                            break;
                        case AGEN_ONE_MINUS_TIKI_DIST_FADE:
                            VectorSubtract(tiki_worldorigin, tr.viewParms.ori.origin, vDelta);
                            if (VectorLengthSquared(vDelta) <= Square(shader->fDistNear)) {
                                continue;
                            }
                            break;
                        default:
                            break;
                        }
                    }

                    SM->bRendered = qtrue;
                    R_AddDrawSurf((surfaceType_t *)s_surface, shader, 0);

                    if (r_showstaticlod->integer) {
                        vec3_t org;
                        int    render_count, total_tris;

                        VectorCopy(SM->origin, org);
                        org[2] += 100.0;
                        R_DrawDebugNumber(org, SM->lodpercentage[0], r_showstaticlod->value * 2, 1.0, 1.0, 0.0, 3);

                        org[2] += 125.0;
                        R_CountTikiLodTris(tiki, SM->lodpercentage[0], &render_count, &total_tris);
                        R_DrawDebugNumber(org, render_count, r_showstaticlod->value * 2, 1.0, 1.0, 0.0, 0);
                    }

                    if (r_showstaticbboxes->integer) {
                        vec3_t vMins, vMaxs;

                        for (k = 0; k < 3; k++) {
                            vMins[k] = tiki->a->mins[k] * tiki->load_scale * SM->scale;
                            vMaxs[k] = tiki->a->maxs[k] * tiki->load_scale * SM->scale;
                        }

                        R_DebugRotatedBBox(SM->origin, SM->angles, vMins, vMaxs, 1.0, 0.0, 1.0, 0.75);
                    }
                }
            }
        }
    }

    // Preserve the final orientation for callers (matching last valid static model).
    for (i = tr.world->numStaticModels - 1; i >= 0; i--) {
        if (tr.world->staticModels[i].tiki) {
            lastModel = &tr.world->staticModels[i];
            break;
        }
    }
    if (lastModel) {
        R_RotateForStaticModel(lastModel, &tr.viewParms, &tr.ori);
    }

    tr.shiftedIsStatic = 0;
}

/*
==============
RB_Static_BuildDLights
==============
*/
void RB_Static_BuildDLights(void)
{
    const cStaticModelUnpacked_t *sm = backEnd.currentStaticModel;
    backEnd.numStaticLights = 0;
    if (!r_drawspherelights->integer) {
        return;
    }

    for (int i = 0; i < backEnd.refdef.num_dlights && backEnd.numStaticLights < MAX_DLIGHTS; i++) {
        const dlight_t *light = &backEnd.refdef.dlights[i];
        vec3_t delta;
        VectorSubtract(light->origin, sm->origin, delta);
        if (VectorLength(delta) <= light->radius + ri.TIKI_GlobalRadius(sm->tiki)) {
            sphere_dlight_t *local = &backEnd.staticLights[backEnd.numStaticLights++];
            MatrixTransformVectorRight(sm->axis, delta, local->transformed);
            local->index = i;
        }
    }
}

/*
==============
R_InfoStaticModels_f
==============
*/
void R_InfoStaticModels_f(void)
{
    g_bInfostaticmodels = qtrue;
}

/*
==============
R_PrintInfoStaticModels
==============
*/
void R_PrintInfoStaticModels()
{
    int                     iRenderCount;
    int                     i, j;
    cStaticModelUnpacked_t *SM;
    dtiki_t                *tikis[MAX_DISTINCT_STATIC_MODELS];
    int                     tiki_count[MAX_DISTINCT_STATIC_MODELS];
    cStaticModelUnpacked_t *pSM[MAX_DISTINCT_STATIC_MODELS];
    int                     count;

    ri.Printf(PRINT_ALL, "Static model info:\n");
    ri.Printf(PRINT_ALL, "------------------\n");

    count        = 0;
    iRenderCount = 0;

    for (i = 0; i < tr.world->numStaticModels; i++) {
        SM = &tr.world->staticModels[i];
        if (!SM->bRendered) {
            continue;
        }

        SM->bRendered = qfalse;
        iRenderCount++;

        if (!SM->tiki) {
            ri.Printf(PRINT_ALL, "ERROR: static model with no tiki\n");
            continue;
        }

        for (j = 0; j < count; j++) {
            if (SM->tiki == tikis[j]) {
                tiki_count[j]++;
                break;
            }
        }

        if (count >= MAX_DISTINCT_STATIC_MODELS) {
            ri.Printf(PRINT_ALL, "R_PrintInfoStaticModels: MAX_DISTINCT_STATIC_MODELS exceeded - increase and recompile\n");
            break;
        }

        if (j == count) {
            tikis[count]      = SM->tiki;
            pSM[count]        = SM;
            tiki_count[count] = 1;

            count++;
        }
    }

    ri.Printf(PRINT_ALL, "Total static models rendered: %d\n", iRenderCount);

    for (i = 0; i < count; i++) {
        skelHeaderGame_t *skelmodel = ri.TIKI_GetSkel(tikis[i]->mesh[0]);

        ri.Printf(PRINT_ALL, 
            "model: %s, version: %d, count: %d,\n culling min %.1f %.1f %.1f, max %.1f %.1f %.1f, radius %.1f\n",
            tikis[i]->a->name,
            skelmodel ? skelmodel->version : -1,
            tiki_count[i],
            tikis[i]->a->mins[0],
            tikis[i]->a->mins[1],
            tikis[i]->a->mins[2],
            tikis[i]->a->maxs[0],
            tikis[i]->a->maxs[1],
            tikis[i]->a->maxs[2],
            pSM[i]->cull_radius
        );
    }
}
