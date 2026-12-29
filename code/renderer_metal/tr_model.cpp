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

// tr_models.cpp -- model loading and caching

#include "tr_local.h"
#include "../corepp/tiki.h"
#include "../corepp/vector.h"

#define LL(x) x = LittleLong(x)

qboolean   g_bInfoworldtris = qfalse;
static int entityNumIndexes[MAX_ENTITIES];
static int staticModelNumIndexes[1 << (QSORT_STATICMODEL_SHIFT - QSORT_ENTITYNUM_SHIFT)];

#define MODEL_HASH_SIZE 2048
#define MODEL_HASH_MASK (MODEL_HASH_SIZE - 1)
static uint16_t s_modelHash[MODEL_HASH_SIZE];

static inline uint32_t R_ModelNameHash(const char *name)
{
    uint32_t h = 2166136261u;
    for (const unsigned char *p = (const unsigned char *)name; *p; p++) {
        unsigned char c = *p;
        if (c >= 'A' && c <= 'Z') {
            c = (unsigned char)(c + ('a' - 'A'));
        }
        h ^= c;
        h *= 16777619u;
    }
    return h & MODEL_HASH_MASK;
}

void R_ModelHashRegister(int hModel)
{
    if (hModel <= 0 || hModel >= MAX_MOD_KNOWN || !tr.models[hModel].name[0]) {
        return;
    }
    uint32_t slot = R_ModelNameHash(tr.models[hModel].name);
    for (int probe = 0; probe < MODEL_HASH_SIZE; probe++) {
        uint16_t cur = s_modelHash[slot];
        if (cur == 0 || cur == (uint16_t)hModel) {
            s_modelHash[slot] = (uint16_t)hModel;
            return;
        }
        slot = (slot + 1u) & MODEL_HASH_MASK;
    }
}

static void R_ModelHashRemove(int hModel)
{
    if (hModel <= 0 || hModel >= MAX_MOD_KNOWN || !tr.models[hModel].name[0]) {
        return;
    }
    uint32_t slot = R_ModelNameHash(tr.models[hModel].name);
    for (int probe = 0; probe < MODEL_HASH_SIZE; probe++) {
        uint16_t cur = s_modelHash[slot];
        if (cur == 0) {
            return;
        }
        if (cur == (uint16_t)hModel) {
            uint32_t gap = slot;
            for (int shift = 0; shift < MODEL_HASH_SIZE; shift++) {
                slot          = (slot + 1u) & MODEL_HASH_MASK;
                uint16_t next = s_modelHash[slot];
                if (next == 0) {
                    s_modelHash[gap] = 0;
                    return;
                }
                uint32_t home = R_ModelNameHash(tr.models[next].name);
                if (((slot - home) & MODEL_HASH_MASK) >= ((slot - gap) & MODEL_HASH_MASK)) {
                    s_modelHash[gap] = next;
                    gap              = slot;
                }
            }
            s_modelHash[gap] = 0;
            return;
        }
        slot = (slot + 1u) & MODEL_HASH_MASK;
    }
}

/*
** R_GetModelByHandle
*/
model_t *R_GetModelByHandle(qhandle_t hModel)
{
    model_t *mod;

    // out of range gets the default model
    if (hModel < 1 || hModel >= tr.numModels) {
        return &tr.models[0];
    }

    mod = &tr.models[hModel];

    return mod;
}

/*
** R_Model_GetHandle
*/
dtiki_t *R_Model_GetHandle(qhandle_t handle)
{
    model_t *model = R_GetModelByHandle(handle);

    if (model->type == MOD_TIKI) {
        return model->d.tiki;
    }

    return NULL;
}

//===============================================================================

/*
** R_FreeModel
*/
void R_FreeModel(model_t *mod)
{
    R_ModelHashRemove(mod->index);

    if (mod->type == MOD_TIKI) {
        ri.CG_EndTiki(mod->d.tiki);
    }

    memset(mod, 0, sizeof(model_t));
}

/*
** R_AllocModel
*/
model_t *R_AllocModel(void)
{
    int i;

    for (i = 0; i < tr.numModels; i++) {
        if (!tr.models[i].name[0]) {
            break;
        }
    }

    if (i == tr.numModels) {
        if (i == MAX_MOD_KNOWN) {
            return NULL;
        }
        tr.numModels++;
    }

    tr.models[i].index = i;

    return &tr.models[i];
}

/*
** RE_FreeModels
*/
void RE_FreeModels(void)
{
    int hModel;

    for (hModel = 0; hModel < tr.numModels; hModel++) {
        if (!tr.models[hModel].name[0]) {
            continue;
        }

        R_FreeModel(&tr.models[hModel]);
    }

    memset(s_modelHash, 0, sizeof(s_modelHash));
    R_SkinReset();
}

/*
** R_RegisterShaders
*/
void R_RegisterShaders(model_t *mod)
{
    dtiki_t        *tiki;
    int             i, j;
    dtikisurface_t *psurface;
    shader_t       *sh;

    tiki = mod->d.tiki;

    for (i = 0; i < tiki->num_surfaces; i++) {
        psurface = &tiki->surfaces[i];

        assert(psurface->numskins <= MAX_TIKI_SHADER);
        for (j = 0; j < psurface->numskins; j++) {
            if (psurface->shader[j][0]) {
                sh = R_FindShader(
                    psurface->shader[j],
                    LIGHTMAP_NONE,
                    !(psurface->flags & TIKI_SURF_NOMIPMAPS),
                    r_picmip->integer,
                    qtrue,
                    qtrue
                );
                psurface->hShader[j] = sh->index;
            } else {
                psurface->hShader[j] = 0;
            }
        }
    }
}

/*
** RE_UnregisterServerModel
*/
void RE_UnregisterServerModel(qhandle_t hModel)
{
    if (hModel < 0 || hModel >= MAX_MOD_KNOWN) {
        return;
    }

    if (tr.models[hModel].serveronly) {
        R_FreeModel(&tr.models[hModel]);
    }
}

/*
** R_RegisterModelInternal
*/
static qhandle_t R_RegisterModelInternal(const char *name, qboolean bBeginTiki, qboolean use)
{
    model_t    *mod;
    qhandle_t   hModel;
    const char *ptr;

    if (!name || !*name) {
        ri.Printf(PRINT_ALL, "RE_RegisterModel: NULL name\n");
        return 0;
    }

    if (strlen(name) >= 128) {
        ri.Printf(PRINT_ALL, "Model name exceeds MAX_MODEL_NAME\n");
        return 0;
    }

    //
    // search the currently loaded models via 1024-bucket FNV-1a open-addressing hash
    //
    {
        uint32_t slot = R_ModelNameHash(name);
        for (int probe = 0; probe < MODEL_HASH_SIZE; probe++) {
            uint16_t idx = s_modelHash[slot];
            if (idx == 0) {
                break;
            }
            if (idx < tr.numModels) {
                mod = &tr.models[idx];
                if (!Q_stricmp(mod->name, name)) {
                    if (mod->type == MOD_BAD) {
                        return 0;
                    }
                    return (qhandle_t)idx;
                }
            }
            slot = (slot + 1u) & MODEL_HASH_MASK;
        }
    }

    // allocate a new model_t

    if ((mod = R_AllocModel()) == NULL) {
        ri.Printf(PRINT_WARNING, "RE_RegisterModel: R_AllocModel() failed for '%s'\n", name);
        return 0;
    }

    // only set the name after the model has been successfully loaded
    Q_strncpyz(mod->name, name, sizeof(mod->name));
    R_ModelHashRegister(mod->index);

    // make sure the render thread is stopped
    R_IssuePendingRenderCommands();

    mod->serveronly = qtrue;

    //
    // load the files
    //
    ptr = strrchr(name, '.');

    if (ptr) {
        ptr++;

        if (!stricmp(ptr, "spr")) {
            mod->d.sprite = SPR_RegisterSprite(name);
            Q_strncpyz(mod->name, name, sizeof(mod->name));

            if (mod->d.sprite) {
                mod->type = MOD_SPRITE;
                return mod->index;
            }
        } else if (!stricmp(ptr, "tik")) {
            mod->d.tiki = ri.TIKI_RegisterTikiFlags(name, use);
            Q_strncpyz(mod->name, name, sizeof(mod->name));

            if (mod->d.tiki) {
                mod->type = MOD_TIKI;
                R_RegisterShaders(mod);

                if (bBeginTiki) {
                    ri.CG_ProcessInitCommands(mod->d.tiki, NULL);
                }

                return mod->index;
            }
        }
    }

    ri.Printf(PRINT_ERROR, "RE_RegisterModel: Registration failed for '%s'\n", name);
    mod->type = MOD_BAD;

    return 0;
}

/*
** RE_RegisterServerModel
*/
qhandle_t RE_RegisterServerModel(const char *name)
{
    return R_RegisterModelInternal(name, qtrue, qfalse);
}

/*
** RE_SpawnEffectModel
*/
qhandle_t RE_SpawnEffectModel(const char *szModel, vec3_t vPos, vec3_t *axis)
{
    refEntity_t new_entity;

    memset(&new_entity, 0, sizeof(refEntity_t));
    memset(&new_entity.shaderRGBA, 255, sizeof(byte) * 4);

    VectorCopy(vPos, new_entity.origin);
    new_entity.scale = 1.0;

    if (axis) {
        AxisCopy(axis, new_entity.axis);
    }

    new_entity.hModel = R_RegisterModelInternal(szModel, qfalse, qtrue);

    if (new_entity.hModel) {
        tr.models[new_entity.hModel].serveronly = qfalse;
        ri.CG_ProcessInitCommands(tr.models[new_entity.hModel].d.tiki, &new_entity);
    }

    return new_entity.hModel;
}

/*
** RE_RegisterModel
*/
qhandle_t RE_RegisterModel(const char *name)
{
    qhandle_t handle;

    handle = R_RegisterModelInternal(name, qtrue, qtrue);

    if (handle) {
        tr.models[handle].serveronly = qfalse;
    }
    return handle;
}

//=============================================================================

/*
===============
R_ModelInit
===============
*/
void R_ModelInit(void)
{
    model_t *mod;
    int      i;

    memset(s_modelHash, 0, sizeof(s_modelHash));

    // leave a space for NULL model
    tr.numModels = 0;

    mod = R_AllocModel();
    Q_strncpyz(mod->name, "** BAD MODEL **", sizeof(mod->name));
    mod->type = MOD_BAD;

    for (i = 0; i < ARRAY_LEN(tr.skel_index); i++) {
        tr.skel_index[i] = -1;
    }
}

/*
================
R_Modellist_f
================
*/
void R_Modellist_f(void)
{
    int i;

    for (i = 1; i < tr.numModels; i++) {
        ri.Printf(PRINT_ALL, "%s\n", tr.models[i].name);
    }
}

/*
====================
R_ModelRadius
====================
*/
float R_ModelRadius(qhandle_t handle)
{
    int      j;
    vec3_t   bounds[2];
    model_t *model;
    float    radius, maxRadius;
    vec3_t   tmpVec;
    float    w;

    model = R_GetModelByHandle(handle);

    switch (model->type) {
    case MOD_BRUSH:
        maxRadius = 0.0;

        VectorCopy(model->d.bmodel->bounds[0], bounds[0]);
        VectorCopy(model->d.bmodel->bounds[1], bounds[1]);

        for (j = 0; j < 8; j++) {
            tmpVec[0] = bounds[j & 1 ? 1 : 0][0];
            tmpVec[1] = bounds[j & 2 ? 1 : 0][1];
            tmpVec[2] = bounds[j & 4 ? 1 : 0][2];

            radius = VectorLength(tmpVec);

            if (maxRadius < radius) {
                maxRadius = radius;
            }
        }
        break;
    case MOD_TIKI:
        return ri.TIKI_GlobalRadius(model->d.tiki);
    case MOD_SPRITE:
        maxRadius = model->d.sprite->width * model->d.sprite->scale * 0.5;
        w         = model->d.sprite->height * model->d.sprite->scale * 0.5;

        if (maxRadius <= w) {
            maxRadius = w;
        }
        break;
    default:
        maxRadius = 0.0;
    }

    return maxRadius;
}

/*
====================
R_ModelBounds
====================
*/
void R_ModelBounds(qhandle_t handle, vec3_t mins, vec3_t maxs)
{
    model_t *model;

    model = R_GetModelByHandle(handle);

    switch (model->type) {
    default:
    case MOD_BAD:
        VectorClear(mins);
        VectorClear(maxs);
        break;
    case MOD_BRUSH:
        VectorCopy(model->d.bmodel->bounds[0], mins);
        VectorCopy(model->d.bmodel->bounds[1], maxs);
        break;
    case MOD_TIKI:
        ri.TIKI_CalculateBounds(model->d.tiki, 1.0, mins, maxs);
        break;
    case MOD_SPRITE:
        mins[0] = -model->d.sprite->width * model->d.sprite->scale * 0.5;
        mins[1] = -model->d.sprite->height * model->d.sprite->scale * 0.5;
        mins[2] = -0.0;
        maxs[0] = model->d.sprite->width * model->d.sprite->scale * 0.5;
        maxs[1] = model->d.sprite->height * model->d.sprite->scale * 0.5;
        maxs[2] = 0.0;
        break;
    }
}

#if 0
// Replaced by TIKI_FindSkelByHeader
/*
====================
GetModelPath
====================
*/
const char *GetModelPath( skelHeaderGame_t *skelmodel ) {
	int			i;
	int			num;
	skelcache_t	*cache;

	num = cache_numskel;

	for( i = 0; i < TIKI_MAX_SKELCACHE; i++ )
	{
		cache = &skelcache[ i ];

		if( cache->skel )
		{
			if( cache->skel == skelmodel ) {
				return cache->path;
			}

			num--;
			if( num < 0 ) {
				break;
			}
		}
	}

	return NULL;
}
#endif

/*
====================
GetLodCutoff
====================
*/
int GetLodCutoff(skelHeaderGame_t *skelmodel, float lod_val, int renderfx)
{
    lodControl_t *LOD;
    float         f;
    float         fLODCap;

    LOD = skelmodel->pLOD;

    if (renderfx & RF_DEPTHHACK) {
        fLODCap = LOD->maxMetric + (LOD->minMetric - LOD->maxMetric) * r_lodviewmodelcap->value;
    } else {
        f       = (LOD->minMetric - LOD->maxMetric) * r_lodcap->value + LOD->maxMetric;
        fLODCap = (lod_val - LOD->maxMetric) * r_lodscale->value + LOD->maxMetric;

        if (fLODCap > f) {
            fLODCap = f;
        }
    }

    if (fLODCap >= LOD->minMetric || !r_uselod->integer) {
        return LOD->curve[0].val;
    } else if (fLODCap <= LOD->maxMetric) {
        return LOD->curve[4].val;
    } else if (fLODCap <= LOD->consts[3].cutoff) {
        return fLODCap * LOD->consts[3].scale + LOD->consts[3].base;
    } else if (fLODCap <= LOD->consts[2].cutoff) {
        return fLODCap * LOD->consts[2].scale + LOD->consts[2].base;
    } else if (fLODCap <= LOD->consts[1].cutoff) {
        return fLODCap * LOD->consts[1].scale + LOD->consts[1].base;
    } else {
        return fLODCap * LOD->consts[0].scale + LOD->consts[0].base;
    }
}

/*
===============
R_SaveLODFile
===============
*/
static void R_SaveLODFile(const char *path, lodControl_t *LOD)
{
    fileHandle_t file = ri.FS_OpenFileWrite(path);
    if (!file) {
        ri.Printf(PRINT_WARNING, "SaveLODFile: Failed to open file %s\n", path);
        return;
    }

    ri.FS_Write(LOD, sizeof(lodControl_t), file);
}

/*
====================
GetToolLodCutoff
====================
*/
int GetToolLodCutoff(skelHeaderGame_t *skelmodel, float lod_val)
{
    lodControl_t *LOD;
    float         totalRange;
    int           i;
    char          lodPath[256];
    char         *ext;

    LOD        = skelmodel->pLOD;
    totalRange = 0.0;
    for (i = 0; i < 10; i++) {
        if (skelmodel->lodIndex[i] > 0) {
            totalRange = skelmodel->lodIndex[i];
            break;
        }
    }

    if (lod_save->integer == 1) {
        ri.Cvar_Set("lod_save", "0");
        Q_strncpyz(lodPath, ri.TIKI_FindSkelByHeader(skelmodel)->path, sizeof(lodPath));
        ext = strstr(lodPath, "skd");
        strcpy(ext, "lod");
        R_SaveLODFile(lodPath, LOD);
    }

    if (lod_mesh->modified) {
        lod_mesh->modified = qfalse;
        ri.Cvar_Set("lod_minLOD", va("%f", LOD->minMetric));
        ri.Cvar_Set("lod_maxLOD", va("%f", LOD->maxMetric));
        ri.Cvar_Set("lod_LOD_slider", va("%f", 0.5));
        ri.Cvar_Set("lod_curve_0_slider", va("%f", LOD->curve[0].val / totalRange));
        ri.Cvar_Set("lod_curve_1_slider", va("%f", LOD->curve[1].val / totalRange));
        ri.Cvar_Set("lod_curve_2_slider", va("%f", LOD->curve[2].val / totalRange));
        ri.Cvar_Set("lod_curve_3_slider", va("%f", LOD->curve[3].val / totalRange));
        ri.Cvar_Set("lod_curve_4_slider", va("%f", LOD->curve[4].val / totalRange));
    }

    ri.Cvar_Set("lod_curve_0_val", va("%f", lod_curve_0_slider->value * totalRange));
    ri.Cvar_Set("lod_curve_1_val", va("%f", lod_curve_1_slider->value * totalRange));
    ri.Cvar_Set("lod_curve_2_val", va("%f", lod_curve_2_slider->value * totalRange));
    ri.Cvar_Set("lod_curve_3_val", va("%f", lod_curve_3_slider->value * totalRange));
    ri.Cvar_Set("lod_curve_4_val", va("%f", lod_curve_4_slider->value * totalRange));

    LOD->minMetric    = lod_minLOD->value;
    LOD->maxMetric    = lod_maxLOD->value;
    LOD->curve[0].val = lod_curve_0_val->value;
    LOD->curve[1].val = lod_curve_1_val->value;
    LOD->curve[2].val = lod_curve_2_val->value;
    LOD->curve[3].val = lod_curve_3_val->value;
    LOD->curve[4].val = lod_curve_4_val->value;

    ri.TIKI_CalcLodConsts(LOD);
    return GetLodCutoff(skelmodel, lod_val, 0);
}

/*
==============
R_GetTagPositionAndOrientation
==============
*/
orientation_t R_GetTagPositionAndOrientation(refEntity_t *ent, int tagnum)
{
    int           i;
    orientation_t tag_or, new_or;

    tag_or = RE_TIKI_Orientation(ent, tagnum);

    VectorCopy(ent->origin, new_or.origin);

    for (i = 0; i < 3; i++) {
        VectorMA(new_or.origin, tag_or.origin[i], ent->axis[i], new_or.origin);
    }

    MatrixMultiply(tag_or.axis, ent->axis, new_or.axis);
    return new_or;
}

/*
==============
RB_DrawSkeletor
==============
*/
void RB_DrawSkeletor(trRefEntity_t *ent)
{
    int         i;
    dtiki_t    *tiki;
    skeletor_c *skeletor;

    tiki     = R_Model_GetHandle(ent->e.hModel);
    skeletor = (skeletor_c *)ri.TIKI_GetSkeletor(tiki, ENTITYNUM_NONE);

    if (r_showSkeleton->integer == 1) {
        //vec3_t vForward, vRight, vUp;
        orientation_t ori;
        orientation_t parent_or;
        int           iParentBone;

        mbBegin(MB_LINES);

        for (i = 0; i < ri.TIKI_GetNumChannels(tiki); i++) { // draw a skeleton

            ori         = R_GetTagPositionAndOrientation(&ent->e, i);
            iParentBone = ri.SKEL_GetBoneParent(skeletor, i);

            if (iParentBone != -1) {
                parent_or = R_GetTagPositionAndOrientation(&ent->e, iParentBone);
            } else {
                VectorCopy(ent->e.origin, parent_or.origin);
                AxisCopy(ent->e.axis, parent_or.axis);
            }

            mbColor3f(1, 1, 1);
            mbVertex3fv(parent_or.origin);
            mbVertex3fv(ori.origin);

            // draw bone axis
            /*glColor3f( 1, 0, 0 );
			glVertex3fv( parent_or.origin );
			VectorAdd( parent_or.origin, parent_or.axis[ 0 ], vForward );
			glVertex3fv( vForward );
			glVertex3fv( vForward );
			glVertex3fv( ori.origin );

			glColor3f( 0, 1, 0 );
			glVertex3fv( parent_or.origin );
			VectorAdd( parent_or.origin, parent_or.axis[ 1 ], vRight );
			glVertex3fv( vRight );
			glVertex3fv( vRight );
			glVertex3fv( ori.origin );

			glColor3f( 0, 0, 1 );
			glVertex3fv( parent_or.origin );
			VectorAdd( parent_or.origin, parent_or.axis[ 2 ], vUp );
			glVertex3fv( vUp );
			glVertex3fv( vUp );
			glVertex3fv( ori.origin );*/
        }
        mbEnd();
    } else if (r_showSkeleton->integer == 2) { // draw skeleton with bones
        orientation_t ori;
        orientation_t parent_or;
        int           iParentBone;

        mbBegin(MB_LINES);
        for (i = 0; i < ri.TIKI_GetNumChannels(tiki); i++) {
            iParentBone = ri.SKEL_GetBoneParent(skeletor, i);

            if (iParentBone > 0) {
                ori       = R_GetTagPositionAndOrientation(&ent->e, i);
                parent_or = R_GetTagPositionAndOrientation(&ent->e, iParentBone);
                mbColor3f(1, 1, 1);
                mbVertex3fv(parent_or.origin);
                mbVertex3fv(ori.origin);
            }
        }
        mbEnd();

        mbBegin(MB_LINES);
        for (i = 0; i < ri.TIKI_GetNumChannels(tiki); i++) {
            vec3_t up, down, front;
            ori = R_GetTagPositionAndOrientation(&ent->e, i);

            VectorCopy(ori.origin, up);
            up[1] += 5;
            VectorCopy(ori.origin, down);
            down[1] += 5;
            VectorCopy(ori.origin, front);
            front[0] += 5;

            mbColor3f(1, 0, 1);
            mbVertex3fv(front);
            mbVertex3fv(ori.origin);
            mbVertex3fv(down);
            mbVertex3fv(ori.origin);
            mbVertex3fv(up);
            mbVertex3fv(ori.origin);
        }

        mbEnd();
    }
}

surfaceType_t skelSurface = SF_TIKI_SKEL;

/*
==============
R_AddSkelSurfaces
==============
*/
void R_AddSkelSurfaces(trRefEntity_t *ent)
{
    dtiki_t         *tiki;
    qboolean         personalModel;
    float            tiki_scale;
    vec3_t           tiki_localorigin;
    vec3_t           tiki_worldorigin;
    skelBoneCache_t *outbones;
    //int tikiSurfNumOffset;
    static cvar_t   *vmEntity = NULL;
    skeletor_c      *skeletor;
    float            radius;
    SkelVec3         centroid;
    int              added;
    shader_t        *shader;
    dtikisurface_t  *dsurf;
    byte            *bsurf;
    //float range;
    //int render_count, total_tris;
    skelSurfaceGame_t *surface;
    //int skinnum;
    //float target;
    Vector newDistance;
    //vec3_t org;
    int i;
    int mesh;
    int iRadiusCull = 0;
    int num_tags;

    tiki = ent->e.tiki;

    if (!vmEntity) {
        vmEntity = ri.Cvar_Get("viewmodelentity", "", 0);
    }

    R_UpdatePoseInternal(&ent->e);

    // don't add third_person objects if in a portal
    personalModel = (ent->e.renderfx & RF_THIRD_PERSON) && !tr.viewParms.isPortal;

    outbones = &TIKI_Skel_Bones[TIKI_Skel_Bones_Index];

    num_tags = ri.TIKI_GetNumChannels(tiki);

    if (num_tags + TIKI_Skel_Bones_Index > MAX_SKELBONES) {
        ri.Printf(PRINT_DEVELOPER, "R_AddSkelSurfaces: too many skeleton models visible on '%s'\n", tiki->a->name);
        return;
    }

    tiki_scale = tiki->load_scale * ent->e.scale;
    VectorScale(tiki->load_origin, tiki_scale, tiki_localorigin);
    R_LocalPointToWorld(tiki_localorigin, tiki_worldorigin);

    // The pose above supplies both the culling radius and this scene's bones.
    skeletor = (skeletor_c *)ri.TIKI_GetSkeletor(tiki, ent->e.entityNumber);
    radius = skeletor->GetRadius() * tiki->load_scale * ent->e.scale;

    if (!lod_tool->integer) {
        iRadiusCull = R_CullPointAndRadius(tiki_worldorigin, radius);
        if (r_showcull->integer & 2) {
            switch (iRadiusCull) {
            case CULL_IN:
                R_DebugCircle(tiki_worldorigin, radius * 1.2f, 0, 1, 0, 0.5f, qfalse);
                break;
            case CULL_CLIP:
                R_DebugCircle(tiki_worldorigin, radius * 1.2f, 0, 1, 0, 0.5f, qfalse);
                break;
            case CULL_OUT:
                R_DebugCircle(tiki_worldorigin, radius * 1.2f + 32.f, 1, 0.2f, 0.2f, 0.5f, qfalse);
                break;
            }
        }

        switch (iRadiusCull) {
        case CULL_IN:
            tr.pc.c_sphere_cull_md3_in++;
            break;
        case CULL_CLIP:
            tr.pc.c_sphere_cull_md3_clip++;
            break;
        case CULL_OUT:
            tr.pc.c_sphere_cull_md3_out++;
            break;
        }
    }

    if (tiki->a->bIsCharacter) {
        if (tr.viewParms.isPortal) {
            ent->lodpercentage[1] = R_CalcLod(tiki_worldorigin, 92.f / ent->e.scale);
        } else {
            ent->lodpercentage[0] = R_CalcLod(tiki_worldorigin, 92.f / ent->e.scale);
        }
    } else {
        if (tr.viewParms.isPortal) {
            ent->lodpercentage[1] = R_CalcLod(tiki_worldorigin, radius / ent->e.scale);
        } else {
            ent->lodpercentage[0] = R_CalcLod(tiki_worldorigin, radius / ent->e.scale);
        }
    }

    if (iRadiusCull == CULL_OUT && radius != 2.0f * tiki->load_scale * ent->e.scale) {
        //
        // outside a side plane of the view, with a margin for the vertexes that the blends and the bone controllers
        // move past the animation's radius (up to 6.5 units, 7.6% of it, on the retail data's soldiers): nothing of
        // the model is in this view, so it needs no frame, bones, morphs or surfaces here (tags and radius come
        // from the skeletor, and a view that draws it copies its own bones). A model past the far plane alone is
        // still drawn, fogged, as before, and so is one whose radius is the skeletor's 2 for no animation.
        //
        for (i = 0; i < 4; i++) {
            if (DotProduct(tiki_worldorigin, tr.viewParms.frustum[i].normal) - tr.viewParms.frustum[i].dist
                < -(radius * 1.1f + 16)) {
                return;
            }
        }
    }

    skeletor->GetBoneCache(outbones, num_tags);
    outbones += num_tags;

    ent->e.bonestart = TIKI_Skel_Bones_Index;
    TIKI_Skel_Bones_Index += num_tags;
    ent->e.hasMorph = qfalse;

    //
    // add morphs
    //
    added = 0;
    if (skeletorMorphCacheIndex < MAX_SKELMORPH) {
        added = ri.SKEL_GetMorphWeightFrame(
            skeletor,
            ent->e.frameInfo[0].index,
            ent->e.frameInfo[0].time,
            &skeletorMorphCache[skeletorMorphCacheIndex],
            MAX_SKELMORPH - skeletorMorphCacheIndex
        );
    }
    ent->e.morphstart = skeletorMorphCacheIndex;

    if (added) {
        // found morphs
        skeletorMorphCacheIndex += added;
        ent->e.hasMorph = qtrue;
    }

    //
    // draw all meshes
    //
    dsurf = tiki->surfaces;
    bsurf = &ent->e.surfaces[0];
    for (mesh = 0; mesh < tiki->numMeshes; mesh++) {
        skelHeaderGame_t *skelmodel = ri.TIKI_GetSkel(tiki->mesh[mesh]);

        if (!skelmodel) {
            ri.Printf(PRINT_DEVELOPER, "R_AddSkelSurfaces: couldn't get skel model in '%s'\n", tiki->a->name);
            return;
        }

        if (lod_tool->integer && !stricmp(ent->e.tiki->a->name, lod_tikiname->string)) {
            if (lod_mesh->integer > tiki->numMeshes - 1) {
                ri.Cvar_Set("lod_mesh", va("%d", tiki->numMeshes - 1));
            }

            if (mesh == lod_mesh->integer) {
                if (skelmodel->pLOD) {
                    break;
                }
            }
        }

        //
        // draw all surfaces
        //
        surface = skelmodel->pSurfaces;
        for (i = 0; i < skelmodel->numSurfaces; i++, dsurf++, bsurf++, surface = surface->pNext) {
            if (*bsurf & 4) {
                continue;
            }

            shader         = NULL;
            surface->ident = SF_TIKI_SKEL;

            // use a custom shader if specified
            if (!(ent->e.customShader) || (ent->e.renderfx & RF_CUSTOMSHADERPASS)) {
                int iShaderNum = ent->e.skinNum + (*bsurf & 3);

                if (iShaderNum < 0 || iShaderNum >= dsurf->numskins) {
                    iShaderNum = 0;
                }
                shader = tr.shaders[dsurf->hShader[iShaderNum]];
            } else {
                shader = R_GetShaderByHandle(ent->e.customShader);
            }

            if (!personalModel) {
                if ((*bsurf & 0x40) && (dsurf->numskins > 1)) {
                    int iShaderNum = ent->e.skinNum + (*bsurf & 2);

                    if (iShaderNum < 0 || iShaderNum + 1 >= dsurf->numskins) {
                        iShaderNum = 0;
                    }
                    R_AddDrawSurf((surfaceType_t *)surface, tr.shaders[dsurf->hShader[iShaderNum]], 0);
                    R_AddDrawSurf((surfaceType_t *)surface, tr.shaders[dsurf->hShader[iShaderNum + 1]], 0);
                } else {
                    R_AddDrawSurf((surfaceType_t *)surface, shader, 0);
                }
            }

            if ((ent->e.customShader) && (ent->e.renderfx & RF_CUSTOMSHADERPASS)) {
                shader = R_GetShaderByHandle(ent->e.customShader);
                R_AddDrawSurf((surfaceType_t *)surface, shader, 0);
            }
        }
    }

    // FIXME: setup LOD
}

/*
=============
SkelVertGetNormal
=============
*/
inline static void SkelVertGetNormal(skeletorVertex_t *vert, skelBoneCache_t *bone, vec3_t out)
{
    out[0] = vert->normal[0] * bone->matrix[0][0] + vert->normal[1] * bone->matrix[1][0]
           + vert->normal[2] * bone->matrix[2][0];

    out[1] = vert->normal[0] * bone->matrix[0][1] + vert->normal[1] * bone->matrix[1][1]
           + vert->normal[2] * bone->matrix[2][1];

    out[2] = vert->normal[0] * bone->matrix[0][2] + vert->normal[1] * bone->matrix[1][2]
           + vert->normal[2] * bone->matrix[2][2];
}

/*
=============
SkelMorphGetXyz
=============
*/
inline static void SkelMorphGetXyz(skeletorMorph_t *morph, int *morphcache, vec3_t out)
{
    VectorMA(out, *morphcache, morph->offset, out);
}

/*
=============
SkelWeightGetXyz
=============
*/
inline static void SkelWeightGetXyz(skelWeight_t *weight, skelBoneCache_t *bone, vec3_t out)
{
    out[0] += ((weight->offset[0] * bone->matrix[0][0] + weight->offset[1] * bone->matrix[1][0]
                + weight->offset[2] * bone->matrix[2][0])
               + bone->offset[0])
            * weight->boneWeight;

    out[1] += ((weight->offset[0] * bone->matrix[0][1] + weight->offset[1] * bone->matrix[1][1]
                + weight->offset[2] * bone->matrix[2][1])
               + bone->offset[1])
            * weight->boneWeight;

    out[2] += ((weight->offset[0] * bone->matrix[0][2] + weight->offset[1] * bone->matrix[1][2]
                + weight->offset[2] * bone->matrix[2][2])
               + bone->offset[2])
            * weight->boneWeight;
}

/*
=============
SkelWeightMorphGetXyz
=============
*/
inline static void SkelWeightMorphGetXyz(skelWeight_t *weight, skelBoneCache_t *bone, vec3_t totalmorph, vec3_t out)
{
    vec3_t point;

    VectorAdd(totalmorph, weight->offset, point);

    out[0] += ((point[0] * bone->matrix[0][0] + point[1] * bone->matrix[1][0] + point[2] * bone->matrix[2][0])
               + bone->offset[0])
            * weight->boneWeight;

    out[1] += ((point[0] * bone->matrix[0][1] + point[1] * bone->matrix[1][1] + point[2] * bone->matrix[2][1])
               + bone->offset[1])
            * weight->boneWeight;

    out[2] += ((point[0] * bone->matrix[0][2] + point[1] * bone->matrix[1][2] + point[2] * bone->matrix[2][2])
               + bone->offset[2])
            * weight->boneWeight;
}

/*
=============
RB_SkelMeshVertexes

The CPU skinning of RB_SkelMesh: positions, normals and texcoords of the first render_count vertexes of the
surface, into tess from baseVertex. Also used for the surfaces left to the GPU when the CPU needs their
vertexes after all (RB_SkinMaterialize).
=============
*/
static void RB_SkelMeshVertexes(
    skelSurfaceGame_t *sf, skelHeaderGame_t *skelmodel, int mesh, trRefEntity_t *ent, int baseVertex, int render_count
)
{
    float            *outXyz;
    vec4_t           *outNormal;
    skeletorVertex_t *newVerts;
    skeletorMorph_t  *morph;
    skelWeight_t     *weight;
    int               vertNum;
    int               morphNum;
    int               weightNum;
    skelBoneCache_t  *bones;
    skelBoneCache_t  *bone;
    int              *morphs;
    int              *morphcache;
    float             scale;
    dtiki_t          *tiki;

    tiki  = ent->e.tiki;
    scale = tiki->load_scale * ent->e.scale;

    outXyz    = tess.xyz[baseVertex];
    outNormal = &tess.normal[baseVertex];
    newVerts  = sf->pVerts;

    //
    // just copy the vertexes
    //
    bones  = &TIKI_Skel_Bones[ent->e.bonestart];
    morphs = &skeletorMorphCache[ent->e.morphstart];

    if (ent->e.hasMorph) {
        if (mesh > 0) {
            for (vertNum = 0; vertNum < render_count; vertNum++) {
                vec3_t normal;
                vec3_t out;
                vec3_t totalmorph;
                int    channelNum;
                int    boneNum;

                VectorClear(out);
                VectorClear(outXyz);
                VectorClear(totalmorph);

                weight = (skelWeight_t *)((byte *)newVerts + sizeof(skeletorVertex_t)
                                          + sizeof(skeletorMorph_t) * newVerts->numMorphs);
                morph  = (skeletorMorph_t *)((byte *)newVerts + sizeof(skeletorVertex_t));

                for (morphNum = 0; morphNum < newVerts->numMorphs; morphNum++) {
                    morphcache = &morphs[morph->morphIndex];

                    if (*morphcache) {
                        SkelMorphGetXyz(morph, morphcache, totalmorph);
                    }

                    morph++;
                }

                if (newVerts->numMorphs) {
                    channelNum = skelmodel->pBones[morph->morphIndex].channel;
                } else {
                    channelNum = skelmodel->pBones[weight->boneIndex].channel;
                }

                boneNum = ri.TIKI_GetLocalChannel(tiki, channelNum);
                bone    = &bones[boneNum];

                SkelVertGetNormal(newVerts, bone, normal);

                for (weightNum = 0; weightNum < newVerts->numWeights; weightNum++) {
                    channelNum = skelmodel->pBones[weight->boneIndex].channel;
                    boneNum    = ri.TIKI_GetLocalChannel(tiki, channelNum);
                    bone       = &bones[boneNum];

                    if (!weightNum) {
                        SkelWeightMorphGetXyz(weight, bone, totalmorph, out);
                    } else {
                        SkelWeightGetXyz(weight, bone, out);
                    }

                    weight++;
                }

                VectorCopy(normal, *outNormal);
                VectorScale(out, scale, outXyz);

                tess.texCoords[baseVertex + vertNum][0][0] = newVerts->texCoords[0];
                tess.texCoords[baseVertex + vertNum][0][1] = newVerts->texCoords[1];
                // FIXME: fill in lightmapST for completeness?

                newVerts = (skeletorVertex_t *)((byte *)newVerts + sizeof(skeletorVertex_t)
                                                + sizeof(skeletorMorph_t) * newVerts->numMorphs
                                                + sizeof(skelWeight_t) * newVerts->numWeights);
                outXyz += 4;
                outNormal++;
            }
        } else {
            for (vertNum = 0; vertNum < render_count; vertNum++) {
                vec3_t normal;
                vec3_t out;
                vec3_t totalmorph;

                VectorClear(out);
                VectorClear(outXyz);
                VectorClear(totalmorph);

                weight = (skelWeight_t *)((byte *)newVerts + sizeof(skeletorVertex_t)
                                          + sizeof(skeletorMorph_t) * newVerts->numMorphs);
                morph  = (skeletorMorph_t *)((byte *)newVerts + sizeof(skeletorVertex_t));

                for (morphNum = 0; morphNum < newVerts->numMorphs; morphNum++) {
                    morphcache = &morphs[morph->morphIndex];

                    if (*morphcache) {
                        SkelMorphGetXyz(morph, morphcache, totalmorph);
                    }

                    morph++;
                }

                if (newVerts->numMorphs) {
                    bone = &bones[morph->morphIndex];
                } else {
                    bone = &bones[weight->boneIndex];
                }

                SkelVertGetNormal(newVerts, bone, normal);

                for (weightNum = 0; weightNum < newVerts->numWeights; weightNum++) {
                    bone = &bones[weight->boneIndex];

                    if (!weightNum) {
                        SkelWeightMorphGetXyz(weight, bone, totalmorph, out);
                    } else {
                        SkelWeightGetXyz(weight, bone, out);
                    }

                    weight++;
                }

                VectorCopy(normal, *outNormal);
                VectorScale(out, scale, outXyz);

                tess.texCoords[baseVertex + vertNum][0][0] = newVerts->texCoords[0];
                tess.texCoords[baseVertex + vertNum][0][1] = newVerts->texCoords[1];
                // FIXME: fill in lightmapST for completeness?

                newVerts = (skeletorVertex_t *)((byte *)newVerts + sizeof(skeletorVertex_t)
                                                + sizeof(skeletorMorph_t) * newVerts->numMorphs
                                                + sizeof(skelWeight_t) * newVerts->numWeights);
                outXyz += 4;
                outNormal++;
            }
        }
    } else {
        if (mesh > 0) {
            for (vertNum = 0; vertNum < render_count; vertNum++) {
                vec3_t normal;
                vec3_t out;
                int    channelNum;
                int    boneNum;

                VectorClear(out);
                VectorClear(outXyz);

                weight = (skelWeight_t *)((byte *)newVerts + sizeof(skeletorVertex_t)
                                          + sizeof(skeletorMorph_t) * newVerts->numMorphs);

                channelNum = skelmodel->pBones[weight->boneIndex].channel;
                boneNum    = ri.TIKI_GetLocalChannel(tiki, channelNum);
                bone       = &bones[boneNum];

                SkelVertGetNormal(newVerts, bone, normal);

                for (weightNum = 0; weightNum < newVerts->numWeights; weightNum++) {
                    channelNum = skelmodel->pBones[weight->boneIndex].channel;
                    boneNum    = ri.TIKI_GetLocalChannel(tiki, channelNum);
                    bone       = &bones[boneNum];

                    SkelWeightGetXyz(weight, bone, out);

                    weight++;
                }

                VectorCopy(normal, *outNormal);
                VectorScale(out, scale, outXyz);

                tess.texCoords[baseVertex + vertNum][0][0] = newVerts->texCoords[0];
                tess.texCoords[baseVertex + vertNum][0][1] = newVerts->texCoords[1];
                // FIXME: fill in lightmapST for completeness?

                newVerts = (skeletorVertex_t *)((byte *)newVerts + sizeof(skeletorVertex_t)
                                                + sizeof(skeletorMorph_t) * newVerts->numMorphs
                                                + sizeof(skelWeight_t) * newVerts->numWeights);
                outXyz += 4;
                outNormal++;
            }
        } else {
            for (vertNum = 0; vertNum < render_count; vertNum++) {
                vec3_t normal;
                vec3_t out;

                VectorClear(out);
                VectorClear(outXyz);

                weight = (skelWeight_t *)((byte *)newVerts + sizeof(skeletorVertex_t)
                                          + sizeof(skeletorMorph_t) * newVerts->numMorphs);

                bone = &bones[weight->boneIndex];
                SkelVertGetNormal(newVerts, bone, normal);

                for (weightNum = 0; weightNum < newVerts->numWeights; weightNum++) {
                    bone = &bones[weight->boneIndex];

                    SkelWeightGetXyz(weight, bone, out);

                    weight++;
                }

                VectorCopy(normal, *outNormal);
                VectorScale(out, scale, outXyz);

                tess.texCoords[baseVertex + vertNum][0][0] = newVerts->texCoords[0];
                tess.texCoords[baseVertex + vertNum][0][1] = newVerts->texCoords[1];
                // FIXME: fill in lightmapST for completeness?

                newVerts = (skeletorVertex_t *)((byte *)newVerts + sizeof(skeletorVertex_t)
                                                + sizeof(skeletorMorph_t) * newVerts->numMorphs
                                                + sizeof(skelWeight_t) * newVerts->numWeights);
                outXyz += 4;
                outNormal++;
            }
        }
    }
}

/*
=============================================================

GPU SKINNING

A vertex-lit skeletal surface (RB_StageIteratorVertexLitTextureUnfogged, nearly every character surface) is
skinned and lit by the vertex shader (tr_mtl.h mbSkin*, tr_mtl_stage.metal mb_skin_vs): RB_SkelMesh still
builds the indexes, but leaves the vertexes to the GPU as a job of the batch. The shader computes the same
bits as RB_SkelMeshVertexes and RB_Light_Real. Whatever needs the vertexes on the CPU after all (another color
function, dlights, the debug views) gets them from RB_SkinMaterialize.

The surfaces' vertex records and the (tiki, mesh) bone maps are copied to the GPU once, until the models are
freed (R_SkinReset).

=============================================================
*/

#define SKIN_SURFACES 4096 // power of two
#define SKIN_BONEMAPS 1024 // power of two

typedef struct {
    const skelSurfaceGame_t *surface; // NULL: empty slot
    const void              *verts;   // sf->pVerts and numVerts when it was copied
    int                      numVerts;
    int                      handle;   // mbSkinStatic handle, -1: CPU only
    int                      maxBone;  // largest weight bone index
    int                      maxMorph; // largest morph index, -1: no morphs
} skinCopySurface_t;

typedef struct {
    const dtiki_t          *tiki; // NULL: empty slot
    const skelHeaderGame_t *skelmodel;
    int                     mesh;
    int                     handle; // mbSkinStatic handle, -1: CPU only
    int                     numBones;
} skinCopyBoneMap_t;

static skinCopySurface_t skinSurfaces[SKIN_SURFACES];
static skinCopyBoneMap_t skinBoneMaps[SKIN_BONEMAPS];

static unsigned R_SkinHash(const void *p)
{
    return (unsigned)(((uintptr_t)p >> 4) * 2654435761u);
}

static void R_CollapsedReset(void);

/*
=============
R_SkinReset

The models are freed (or the renderer restarts): forget every surface copied to the GPU.
=============
*/
void R_SkinReset(void)
{
    memset(skinSurfaces, 0, sizeof(skinSurfaces));
    memset(skinBoneMaps, 0, sizeof(skinBoneMaps));
    mbSkinReset();
    R_CollapsedReset();
}

/*
=============
R_SkinCopySurface

The surface's vertex records to the GPU: one word per vertex (the word offset of its record), then the records.
=============
*/
static void R_SkinCopySurface(skinCopySurface_t *s, const skelSurfaceGame_t *sf)
{
    const byte *rec;
    uint32_t   *data;
    int         words, bytes;
    int         i, j;

    s->surface  = sf;
    s->verts    = sf->pVerts;
    s->numVerts = sf->numVerts;
    s->handle   = -1;
    s->maxBone  = -1;
    s->maxMorph = -1;

    if (sf->numVerts <= 0 || sf->numVerts > TIKI_MAX_VERTEXES) {
        return;
    }

    // the records, checked: every vertex has a weight, no index is negative
    rec   = (const byte *)sf->pVerts;
    words = 0;
    for (i = 0; i < sf->numVerts; i++) {
        const skeletorVertex_t *v       = (const skeletorVertex_t *)rec;
        const skeletorMorph_t  *morphs  = (const skeletorMorph_t *)(rec + sizeof(skeletorVertex_t));
        const skelWeight_t     *weights = (const skelWeight_t *)(morphs + v->numMorphs);

        if (v->numWeights < 1 || v->numWeights > 256 || v->numMorphs < 0 || v->numMorphs > 256) {
            return;
        }
        for (j = 0; j < v->numMorphs; j++) {
            if (morphs[j].morphIndex < 0) {
                return;
            }
            s->maxMorph = Q_max(s->maxMorph, morphs[j].morphIndex);
        }
        for (j = 0; j < v->numWeights; j++) {
            if (weights[j].boneIndex < 0) {
                return;
            }
            s->maxBone = Q_max(s->maxBone, weights[j].boneIndex);
        }

        bytes = sizeof(skeletorVertex_t) + sizeof(skeletorMorph_t) * v->numMorphs + sizeof(skelWeight_t) * v->numWeights;
        rec += bytes;
        words += bytes / 4;
    }

    bytes = (sf->numVerts + words) * 4;
    data  = (uint32_t *)ri.Hunk_AllocateTempMemory(bytes);

    rec   = (const byte *)sf->pVerts;
    words = sf->numVerts;
    for (i = 0; i < sf->numVerts; i++) {
        const skeletorVertex_t *v = (const skeletorVertex_t *)rec;

        data[i] = words;
        words += (sizeof(skeletorVertex_t) + sizeof(skeletorMorph_t) * v->numMorphs + sizeof(skelWeight_t) * v->numWeights) / 4;
        rec += sizeof(skeletorVertex_t) + sizeof(skeletorMorph_t) * v->numMorphs + sizeof(skelWeight_t) * v->numWeights;
    }
    memcpy(data + sf->numVerts, sf->pVerts, (words - sf->numVerts) * 4);

    s->handle = mbSkinStatic(data, bytes);
    ri.Hunk_FreeTempMemory(data);
}

static const skinCopySurface_t *R_SkinSurface(const skelSurfaceGame_t *sf)
{
    unsigned i = R_SkinHash(sf) & (SKIN_SURFACES - 1);
    int      n;

    for (n = 0; n < SKIN_SURFACES; n++, i = (i + 1) & (SKIN_SURFACES - 1)) {
        skinCopySurface_t *s = &skinSurfaces[i];

        if (s->surface == sf) {
            if (s->verts != sf->pVerts || s->numVerts != sf->numVerts) {
                R_SkinCopySurface(s, sf); // another surface at the same address
            }
            return s;
        }
        if (!s->surface) {
            R_SkinCopySurface(s, sf);
            return s;
        }
    }
    return NULL;
}

/*
=============
R_SkinBoneMap

The bone of every weight bone index of a mesh > 0 (RB_SkelMeshVertexes looks it up per weight).
=============
*/
static const skinCopyBoneMap_t *R_SkinBoneMap(dtiki_t *tiki, int mesh, skelHeaderGame_t *skelmodel)
{
    unsigned i = (R_SkinHash(tiki) + mesh) & (SKIN_BONEMAPS - 1);
    int      n, b;

    for (n = 0; n < SKIN_BONEMAPS; n++, i = (i + 1) & (SKIN_BONEMAPS - 1)) {
        skinCopyBoneMap_t *m = &skinBoneMaps[i];

        if (m->tiki == tiki && m->mesh == mesh && m->skelmodel == skelmodel) {
            return m;
        }
        if (!m->tiki) {
            int  numChannels = ri.TIKI_GetNumChannels(tiki);
            int *map;

            m->tiki      = tiki;
            m->skelmodel = skelmodel;
            m->mesh      = mesh;
            m->handle    = -1;
            m->numBones  = skelmodel->numBones;
            if (m->numBones <= 0) {
                return m;
            }

            map = (int *)ri.Hunk_AllocateTempMemory(m->numBones * sizeof(int));
            for (b = 0; b < m->numBones; b++) {
                map[b] = ri.TIKI_GetLocalChannel(tiki, skelmodel->pBones[b].channel);
                if (map[b] < 0 || map[b] >= numChannels) {
                    break;
                }
            }
            if (b == m->numBones) {
                m->handle = mbSkinStatic(map, m->numBones * sizeof(int));
            }
            ri.Hunk_FreeTempMemory(map);
            return m;
        }
    }
    return NULL;
}

/*
=============
RB_SkinDefer

RB_SkelMesh built the indexes of the surface's first render_count vertexes from baseVertex: leave the vertexes
to the GPU if it can do them.
=============
*/
static qboolean RB_SkinDefer(skelSurfaceGame_t *sf, skelHeaderGame_t *skelmodel, int mesh, int baseVertex, int render_count)
{
    trRefEntity_t       *ent  = backEnd.currentEntity;
    dtiki_t             *tiki = ent->e.tiki;
    const skinCopySurface_t *s;
    const skinCopyBoneMap_t *map = NULL;
    mbSkinJob_t         *job;
    int                  numBones;

    if (!r_metalSkinning->integer || tess.currentStageIteratorFunc != RB_StageIteratorVertexLitTextureUnfogged
        || (r_primitives->integer != 0 && r_primitives->integer != 2)
        || (r_developer->integer && (r_showtris->integer || r_shownormals->integer))) {
        return qfalse;
    }

    // only while the jobs hold every vertex of the batch
    if (tess.numSkinJobs == MB_SKIN_MAX_JOBS
        || baseVertex
               != (tess.numSkinJobs ? tess.skinDraw[tess.numSkinJobs - 1].firstVertex
                                          + tess.skinDraw[tess.numSkinJobs - 1].numVertexes
                                    : 0)) {
        return qfalse;
    }

    s = R_SkinSurface(sf);
    if (!s || s->handle < 0) {
        return qfalse;
    }

    // the bones (and morph weights) the CPU would read
    numBones = ri.TIKI_GetNumChannels(tiki);
    if (ent->e.bonestart < 0 || numBones <= 0 || ent->e.bonestart + numBones > MAX_SKELBONES) {
        return qfalse;
    }
    if (mesh > 0) {
        map = R_SkinBoneMap(tiki, mesh, skelmodel);
        if (!map || map->handle < 0 || s->maxBone >= map->numBones) {
            return qfalse;
        }
    } else if (s->maxBone >= numBones) {
        return qfalse;
    }
    if (ent->e.hasMorph && (ent->e.morphstart < 0 || ent->e.morphstart + Q_max(s->maxMorph, 0) >= MAX_SKELMORPH)) {
        return qfalse;
    }

    job              = &tess.skinDraw[tess.numSkinJobs];
    job->firstVertex = baseVertex;
    job->numVertexes = render_count;
    job->surface     = s->handle;
    job->boneMap     = map ? map->handle : -1;
    job->bones       = &TIKI_Skel_Bones[ent->e.bonestart];
    job->numBones    = numBones;
    if (ent->e.hasMorph) {
        job->morphs    = &skeletorMorphCache[ent->e.morphstart];
        job->numMorphs = Q_max(s->maxMorph, 0) + 1;
    } else {
        job->morphs    = NULL;
        job->numMorphs = 0;
    }
    job->scale = tiki->load_scale * ent->e.scale;

    tess.skinJobs[tess.numSkinJobs].surface   = sf;
    tess.skinJobs[tess.numSkinJobs].skelmodel = skelmodel;
    tess.skinJobs[tess.numSkinJobs].mesh      = mesh;
    tess.skinJobs[tess.numSkinJobs].entity    = ent;
    tess.numSkinJobs++;
    return qtrue;
}

/*
=============
RB_SkinMaterialize

The CPU vertexes of the batch's deferred surfaces after all.
=============
*/
void RB_SkinMaterialize(void)
{
    int i;

    for (i = 0; i < tess.numSkinJobs; i++) {
        RB_SkelMeshVertexes(
            tess.skinJobs[i].surface,
            tess.skinJobs[i].skelmodel,
            tess.skinJobs[i].mesh,
            tess.skinJobs[i].entity,
            tess.skinDraw[i].firstVertex,
            tess.skinDraw[i].numVertexes
        );
    }
    tess.numSkinJobs = 0;
}

/*
=============================================================

COLLAPSED INDEX LISTS

The index list of a LOD-collapsed surface (RB_SkelMesh, RB_StaticMesh) depends only on the surface and
render_count: it is built once per (surface, render_count) and then copied with the base vertex added, instead
of collapsing the surface every frame. Same values, same order. Forgotten with the models (R_SkinReset), and
all at once when the table or the pool is full.

=============================================================
*/

#define COLLAPSED_LISTS 4096    // power of two
#define COLLAPSED_POOL  1048576 // indexes
#define MESH_INDEXES    4096    // power of two

typedef struct {
    const skelSurfaceGame_t *surface; // NULL: empty slot
    const skelIndex_t       *triangles; // the surface's when the list was built
    const skelIndex_t       *collapse;
    int                      numVerts;
    int                      numTriangles;
    int                      render_count;
    int                      numIndexes; // up to the first degenerate triangle
    int                      offset;     // in collapsedPool
    int                      gpuOffset;  // byte offset in mb_indexBuffer, -1: not uploaded
} collapsedList_t;

typedef struct {
    const skelSurfaceGame_t *surface; // NULL: empty slot
    const skelIndex_t       *triangles;
    int                      numTriangles;
    int                      gpuOffset; // byte offset in mb_indexBuffer, -1: not uploaded
} meshIndexEntry_t;

static collapsedList_t  collapsedLists[COLLAPSED_LISTS];
static int              collapsedNumLists;
static skelIndex_t      collapsedPool[COLLAPSED_POOL];
static int              collapsedPoolUsed;
static meshIndexEntry_t meshIndexes[MESH_INDEXES];
static int              meshNumIndexes;

static void R_CollapsedReset(void)
{
    memset(collapsedLists, 0, sizeof(collapsedLists));
    collapsedNumLists = 0;
    collapsedPoolUsed = 0;
    memset(meshIndexes, 0, sizeof(meshIndexes));
    meshNumIndexes = 0;
    for (int s = 0; s < tess.numMeshSlices; s++) {
        tess.meshSlices[s].offset = -1;
    }
    mbIndexReset();
}

static int R_StaticMeshIndexOffset(const skelSurfaceGame_t *sf)
{
    if (!sf->pTriangles || sf->numTriangles <= 0) {
        return -1;
    }
    unsigned i = R_SkinHash(sf) & (MESH_INDEXES - 1);
    int      n;

    for (n = 0; n < MESH_INDEXES; n++, i = (i + 1) & (MESH_INDEXES - 1)) {
        meshIndexEntry_t *e = &meshIndexes[i];
        if (!e->surface) {
            break;
        }
        if (e->surface == sf && e->triangles == sf->pTriangles && e->numTriangles == sf->numTriangles) {
            return e->gpuOffset;
        }
        if (e->surface == sf) {
            // another surface at the same address
            e->triangles    = sf->pTriangles;
            e->numTriangles = sf->numTriangles;
            e->gpuOffset    = mbIndexStatic(sf->pTriangles, sf->numTriangles * 3);
            return e->gpuOffset;
        }
    }

    if (meshNumIndexes >= MESH_INDEXES / 2) {
        R_CollapsedReset();
    }
    i = R_SkinHash(sf) & (MESH_INDEXES - 1);
    while (meshIndexes[i].surface) {
        i = (i + 1) & (MESH_INDEXES - 1);
    }
    meshIndexEntry_t *e = &meshIndexes[i];
    e->surface          = sf;
    e->triangles        = sf->pTriangles;
    e->numTriangles     = sf->numTriangles;
    e->gpuOffset        = mbIndexStatic(sf->pTriangles, sf->numTriangles * 3);
    meshNumIndexes++;
    return e->gpuOffset;
}

/*
=============
R_CollapsedIndexes

The surface's triangles over its first render_count vertexes, as RB_SkelMesh collapsed them (vertex numbers
from 0), and how many indexes there are. NULL if the surface can't be cached.
=============
*/
static const skelIndex_t *R_CollapsedIndexes(const skelSurfaceGame_t *sf, int render_count, int *numIndexes, int *gpuOffset = NULL)
{
    unsigned         i = (R_SkinHash(sf) + render_count * 40503u) & (COLLAPSED_LISTS - 1);
    collapsedList_t *list;
    skelIndex_t     *out;
    int              indexes = sf->numTriangles * 3;
    int              n;
    short            collapse[TIKI_MAX_VERTEXES];

    for (n = 0; n < COLLAPSED_LISTS; n++, i = (i + 1) & (COLLAPSED_LISTS - 1)) {
        list = &collapsedLists[i];
        if (!list->surface) {
            break;
        }
        if (list->surface == sf && list->render_count == render_count && list->triangles == sf->pTriangles
            && list->collapse == sf->pCollapse && list->numVerts == sf->numVerts
            && list->numTriangles == sf->numTriangles) {
            *numIndexes = list->numIndexes;
            if (gpuOffset) {
                if (list->gpuOffset < 0 && list->numIndexes > 0) {
                    list->gpuOffset = mbIndexStatic(collapsedPool + list->offset, list->numIndexes);
                }
                *gpuOffset = list->gpuOffset;
            }
            return collapsedPool + list->offset;
        }
    }

    if (sf->numVerts > TIKI_MAX_VERTEXES || render_count > sf->numVerts || indexes <= 0 || indexes > COLLAPSED_POOL) {
        return NULL;
    }
    if (collapsedNumLists >= COLLAPSED_LISTS / 2 || collapsedPoolUsed + indexes > COLLAPSED_POOL) {
        R_CollapsedReset();
    }
    i = (R_SkinHash(sf) + render_count * 40503u) & (COLLAPSED_LISTS - 1);
    while (collapsedLists[i].surface) {
        i = (i + 1) & (COLLAPSED_LISTS - 1);
    }

    out = collapsedPool + collapsedPoolUsed;

    for (n = 0; n < render_count; n++) {
        collapse[n] = n;
    }
    for (n = render_count; n < sf->numVerts; n++) {
        collapse[n] = collapse[sf->pCollapse[n]];
    }
    for (n = 0; n < indexes; n += 3) {
        const int c0 = collapse[sf->pTriangles[n]];
        const int c1 = collapse[sf->pTriangles[n + 1]];
        const int c2 = collapse[sf->pTriangles[n + 2]];

        if (c0 == c1 || c1 == c2 || c2 == c0) {
            break;
        }

        out[n]     = c0;
        out[n + 1] = c1;
        out[n + 2] = c2;
    }

    list               = &collapsedLists[i];
    list->surface      = sf;
    list->triangles    = sf->pTriangles;
    list->collapse     = sf->pCollapse;
    list->numVerts     = sf->numVerts;
    list->numTriangles = sf->numTriangles;
    list->render_count = render_count;
    list->numIndexes   = n;
    list->offset       = collapsedPoolUsed;
    list->gpuOffset    = (gpuOffset && n > 0) ? mbIndexStatic(out, n) : -1;
    collapsedPoolUsed += n;
    collapsedNumLists++;

    *numIndexes = n;
    if (gpuOffset) {
        *gpuOffset = list->gpuOffset;
    }
    return out;
}

static const skelIndex_t *R_MeshIndexes(const skelSurfaceGame_t *sf, int count, int *numIndexes, int *gpuOffset)
{
    int n = sf->numTriangles * 3;
    if (count == sf->numVerts || !n) {
        *numIndexes = n;
        *gpuOffset  = n ? R_StaticMeshIndexOffset(sf) : -1;
        return sf->pTriangles;
    }
    const skelIndex_t *indexes = R_CollapsedIndexes(sf, count, &n, gpuOffset);
    if (!indexes) {
        ri.Error(ERR_DROP, "Invalid LOD surface (%d vertices, %d triangles)", sf->numVerts, sf->numTriangles);
        *numIndexes = 0;
        *gpuOffset  = -1;
        return NULL;
    }
    *numIndexes = n;
    return indexes;
}

void RB_MaterializeMeshIndexes(void)
{
    if (!tess.numMeshSlices) {
        return;
    }
    glIndex_t *out = tess.indexes;
    for (int s = 0; s < tess.numMeshSlices; s++) {
        const mbIndexSlice_t *sl = &tess.meshSlices[s];
        const int             base = sl->baseVertex;
        const int             n    = sl->count;
        const short          *src  = sl->indices;
        for (int i = 0; i < n; i++) {
            out[i] = base + src[i];
        }
        out += n;
    }
    tess.numMeshSlices = 0;
}

/*
=============
RB_SkinBegin

For RB_StageIteratorVertexLitTextureUnfogged, before the colors: 0 = no GPU skinning (the vertexes are on the
CPU), 1 = GPU skinning, the colors from the CPU (they don't depend on the vertexes), 2 = GPU skinning and
lighting (the sphere's lights, RB_Light_Real). Unless 0, the caller ends with mbSkinEnd after its draw.
=============
*/
int RB_SkinBegin(void)
{
    static mbSkinDraw_t draw;
    sphereor_t         *sphere = backEnd.currentSphere;
    int                 last, i;

    if (!tess.numSkinJobs) {
        return 0;
    }

    last = tess.numSkinJobs - 1;
    if (tess.skinDraw[last].firstVertex + tess.skinDraw[last].numVertexes != tess.numVertexes || tess.dlightBits
        || (r_primitives->integer != 0 && r_primitives->integer != 2)) {
        RB_SkinMaterialize();
        return 0;
    }

    draw.numJobs   = tess.numSkinJobs;
    draw.jobs      = tess.skinDraw;
    draw.numLights = -1;
    draw.lights    = NULL;
    draw.scene     = backEnd.viewParms.frameSceneNum;
    memset(draw.ambient, 0, sizeof(draw.ambient));

    if (sphere->TessFunction && r_drawspherelights->integer) {
        if (sphere->TessFunction == RB_Light_Real && !sphere->bUsesCubeMap && sphere->numRealLights >= 0
            && sphere->numRealLights <= MB_SKIN_MAX_LIGHTS) {
            for (i = 0; i < sphere->numRealLights; i++) {
                if (sphere->light[i].eType < LIGHT_POINT || sphere->light[i].eType > LIGHT_SPOT_FAST) {
                    break;
                }
            }
            if (i < sphere->numRealLights) {
                RB_SkinMaterialize();
                return 0;
            }
            draw.numLights = sphere->numRealLights;
            draw.lights    = sphere->light;
            memcpy(draw.ambient, sphere->ambient.level, sizeof(draw.ambient));
        } else if (sphere->TessFunction == RB_CalcLightGridColor && !backEnd.currentStaticModel
                   && backEnd.currentEntity && backEnd.currentEntity != &tr.worldEntity) {
            // Grid lighting is one RGBA value for the entire draw. The zero-light
            // shader already takes that value directly from the ambient bytes.
            draw.numLights = 0;
            memcpy(draw.ambient, &backEnd.currentEntity->iGridLighting, sizeof(draw.ambient));
        } else if (sphere->TessFunction != RB_Light_Fullbright && sphere->TessFunction != RB_CalcLightGridColor) {
            RB_SkinMaterialize();
            return 0;
        }
    } else if (backEnd.currentStaticModel) {
        RB_SkinMaterialize();
        return 0;
    }

    if (!mbSkinBegin(&draw)) {
        RB_SkinMaterialize();
        return 0;
    }
    return draw.numLights >= 0 ? 2 : 1;
}

// Collapse indices are ordered from most to least important. Keep all
// vertices through the cutoff, or skip the surface below one triangle.
static int R_LodVertexCount(const skelSurfaceGame_t *sf, int cutoff)
{
    if (sf->numVerts <= 3) {
        return sf->numVerts;
    }
    if (sf->pCollapseIndex[sf->numVerts - 1] >= cutoff) {
        return sf->numVerts;
    }
    if (sf->pCollapseIndex[2] < cutoff) {
        return 0;
    }
    int lo = 3, hi = sf->numVerts - 1;
    while (lo < hi) {
        int mid = lo + (hi - lo) / 2;
        if (sf->pCollapseIndex[mid] < cutoff) {
            hi = mid;
        } else {
            lo = mid + 1;
        }
    }
    return lo;
}

static int RB_MeshVertexCount(const skelSurfaceGame_t *sf, skelHeaderGame_t *model, const dtiki_t *tiki,
                              int mesh, float lod, int renderfx)
{
    if (!model->pLOD || sf->numVerts <= 3) {
        return sf->numVerts;
    }
    const bool tool = lod_tool->integer && mesh == lod_mesh->integer && !strcmp(tiki->a->name, lod_tikiname->string);
    return R_LodVertexCount(sf, tool ? GetToolLodCutoff(model, lod) : GetLodCutoff(model, lod, renderfx));
}

// Both static and animated models use the same triangle order. Cache
// exhaustion resets the pool inside R_CollapsedIndexes and retries there.
static int RB_AppendMeshIndexes(const skelSurfaceGame_t *sf, int count, int base)
{
    int n = sf->numTriangles * 3;
    const skelIndex_t *indexes = sf->pTriangles;
    if (count != sf->numVerts && n) {
        indexes = R_CollapsedIndexes(sf, count, &n);
        if (!indexes) {
            ri.Error(ERR_DROP, "Invalid LOD surface (%d vertices, %d triangles)", sf->numVerts, sf->numTriangles);
            return 0;
        }
    }
    glIndex_t *out = tess.indexes + tess.numIndexes;
    for (int i = 0; i < n; i++) {
        out[i] = base + indexes[i];
    }
    tess.numIndexes += n;
    return n;
}

/*
=============
RB_SkelMesh
=============
*/
void RB_SkelMesh(skelSurfaceGame_t *sf)
{
    dtiki_t           *tiki;
    int                mesh;
    int                surf;
    skelHeaderGame_t  *skelmodel;
    skelSurfaceGame_t *psurface;
    qboolean           bFound;

    if (!r_drawentitypoly->integer) {
        return;
    }

    tiki = backEnd.currentEntity->e.tiki;

    //
    // get the mesh associated with the surface
    //
    bFound = qfalse;
    for (mesh = 0; mesh < tiki->numMeshes; mesh++) {
        skelmodel = ri.TIKI_GetSkel(tiki->mesh[mesh]);

        if (!skelmodel) {
            continue;
        }
        // a model's surfaces are one block right before its bones (TIKI_CacheFileSkel): a range test
        // instead of following the surfaces' list, which jumps over each surface's vertexes
        if (skelmodel->pBones) {
            if ((byte *)sf >= (byte *)skelmodel->pSurfaces && (byte *)sf < (byte *)skelmodel->pBones) {
                bFound = qtrue;
                break;
            }
            continue;
        }

        psurface = skelmodel->pSurfaces;

        // find the surface
        for (surf = 0; surf < skelmodel->numSurfaces; surf++) {
            if (psurface == sf) {
                bFound = qtrue;
                break;
            }
            psurface = psurface->pNext;
        }

        if (bFound) {
            break;
        }
    }

    if (!bFound) {
        return;
    }

    const int render_count = RB_MeshVertexCount(sf, skelmodel, tiki, mesh,
                                                backEnd.currentEntity->lodpercentage[0], backEnd.currentEntity->e.renderfx);
    if (!render_count) {
        return;
    }

    RB_CHECKOVERFLOW(render_count, sf->numTriangles * 3);
    if (tess.numSkinJobs == MB_SKIN_MAX_JOBS) {
        // one draw skins at most MB_SKIN_MAX_JOBS surfaces on the GPU
        RB_EndSurface();
        RB_BeginSurface(tess.shader);
    }

    const int baseIndex  = tess.numIndexes;
    const int baseVertex = tess.numVertexes;
    tess.numVertexes += render_count;
    int indexes;
    if ((tess.numMeshSlices > 0 || !baseIndex) && tess.numMeshSlices < MAX_STATIC_JOBS) {
        int                gpuOffset = -1;
        const skelIndex_t *meshIdx   = R_MeshIndexes(sf, render_count, &indexes, &gpuOffset);
        if (indexes > 0 && meshIdx) {
            mbIndexSlice_t *sl = &tess.meshSlices[tess.numMeshSlices++];
            sl->indices        = meshIdx;
            sl->count          = indexes;
            sl->offset         = gpuOffset;
            sl->baseVertex     = baseVertex;
            tess.numIndexes += indexes;
        }
    } else {
        RB_MaterializeMeshIndexes();
        indexes = RB_AppendMeshIndexes(sf, render_count, baseVertex);
    }
    if (g_bInfoworldtris) {
        entityNumIndexes[backEnd.currentEntity - backEnd.refdef.entities] += indexes;
    }

    if (RB_SkinDefer(sf, skelmodel, mesh, baseVertex, render_count)) {
        return;
    }
    RB_SkelMeshVertexes(sf, skelmodel, mesh, backEnd.currentEntity, baseVertex, render_count);
}

/*
=============
RB_StaticMeshBase

The static vertex buffer index of the surface's first vertex, if RB_StaticMesh can leave its vertexes there: only
for the vertex-lit iterator or a generic one-stage shader that reads them as they are (RB_StaticGenericShader),
and only while the surfaces left there hold every vertex of the batch (the iterator decides about the colors).
-1: on the CPU.
=============
*/
static int RB_StaticMeshBase(const staticSurface_t *staticSurf)
{
    const cStaticModelUnpacked_t *sm = backEnd.currentStaticModel;

    if (!r_metalStaticWorld->integer || !sm->staticVerts || !tr.world || tr.world->staticModelVerts <= 0
        || !backEndData->staticModelData || backEndData->staticModelData != tr.world->staticModelData
        || (tess.currentStageIteratorFunc != RB_StageIteratorVertexLitTextureUnfogged
            && (tess.currentStageIteratorFunc != RB_StageIteratorGeneric || !RB_StaticGenericShader()))
        || (r_primitives->integer != 0 && r_primitives->integer != 2)
        || (r_developer->integer && (r_showtris->integer || r_shownormals->integer))
        || tess.numStaticJobs >= MAX_STATIC_JOBS || tess.numStaticVertexes != tess.numVertexes) {
        return -1;
    }
    return sm->firstVertexData / sizeof(color4ub_t) + staticSurf->ofsStaticData;
}

void RB_StaticMesh(staticSurface_t *staticSurf)
{
    if (!r_drawstaticmodelpoly->integer) {
        return;
    }

    assert(backEnd.currentStaticModel);
    const cStaticModelUnpacked_t *sm = backEnd.currentStaticModel;
    skelSurfaceGame_t *surf = staticSurf->surface;
    if (!surf->pStaticXyz) {
        return;
    }

    int render_count = surf->numVerts;
    if (r_staticlod->integer) {
        const int mesh = staticSurf->meshNum;
        skelHeaderGame_t *model = ri.TIKI_GetSkel(sm->tiki->mesh[mesh]);
        render_count = RB_MeshVertexCount(surf, model, sm->tiki, mesh, sm->lodpercentage[0], 0);
    }
    if (!render_count) {
        return;
    }

    RB_CHECKOVERFLOW(render_count, surf->numTriangles * 3);
    const int baseIndex = tess.numIndexes;
    const int baseVertex = tess.numVertexes;
    const int staticBase = RB_StaticMeshBase(staticSurf);
    tess.numVertexes += render_count;
    // Defer single-surface 16-bit index lists (full-detail or cached LOD) for GPU baseVertex draws.
    // Multi-surface static models stay in a single draw so coincident faces preserve intra-draw depth ties.
    int indexes;
    if (!baseIndex) {
        int                gpuOffset = -1;
        const skelIndex_t *meshIdx   = R_MeshIndexes(surf, render_count, &indexes, &gpuOffset);
        if (indexes > 0 && meshIdx) {
            mbIndexSlice_t *sl = &tess.meshSlices[tess.numMeshSlices++];
            sl->indices        = meshIdx;
            sl->count          = indexes;
            sl->offset         = gpuOffset;
            sl->baseVertex     = staticBase >= 0 ? staticBase : baseVertex;
            tess.numIndexes += indexes;
        }
    } else {
        RB_MaterializeMeshIndexes();
        indexes = RB_AppendMeshIndexes(surf, render_count, staticBase >= 0 ? staticBase : baseVertex);
    }
    if (g_bInfoworldtris) {
        staticModelNumIndexes[sm - backEnd.refdef.staticModels] += indexes;
    }

    if (staticBase >= 0) {
        tess.staticJobs[tess.numStaticJobs++] = {staticSurf, backEnd.currentStaticModel, staticBase, render_count, indexes};
        tess.numStaticVertexes = tess.numVertexes;
    } else {
        RB_StaticMeshVertexes(staticSurf, backEnd.currentStaticModel, baseVertex, render_count);
    }

    tess.vertexColorValid = qtrue;
}

/*
=============
RB_StaticMeshVertexes

The surface's first render_count vertexes in the tess from baseVertex.
=============
*/
void RB_StaticMeshVertexes(staticSurface_t *staticSurf, cStaticModelUnpacked_t *staticModel, int baseVertex, int render_count)
{
    skelSurfaceGame_t *surf = staticSurf->surface;

    memcpy(tess.xyz + baseVertex, surf->pStaticXyz, render_count * sizeof(tess.xyz[0]));
    memcpy(tess.normal + baseVertex, surf->pStaticNormal, render_count * sizeof(tess.normal[0]));
    memcpy(tess.texCoords + baseVertex, surf->pStaticTexCoords, render_count * sizeof(tess.texCoords[0]));

    const size_t bytes = render_count * sizeof(color4ub_t);
    if (backEndData->staticModelData) {
        const size_t offset = staticModel->firstVertexData + staticSurf->ofsStaticData * sizeof(color4ub_t);
        assert(offset + bytes <= tr.world->numStaticModelData * sizeof(color4ub_t));
        memcpy(tess.vertexColors + baseVertex, backEndData->staticModelData + offset, bytes);
    } else {
        memset(tess.vertexColors + baseVertex, 255, bytes);
    }
}

/*
=============
R_InfoWorldTris_f
=============
*/
void R_InfoWorldTris_f(void)
{
    g_bInfoworldtris = qtrue;
    memset(entityNumIndexes, 0, sizeof(entityNumIndexes));
    memset(staticModelNumIndexes, 0, sizeof(staticModelNumIndexes));
}

/*
=============
R_PrintInfoWorldtris
=============
*/
void R_PrintInfoWorldtris(void)
{
    int               i;
    int               numTris;
    int               totalNumTris;
    dtiki_t          *tiki;
    skelHeaderGame_t *skelmodel;

    totalNumTris = 0;

    for (i = 0; i < ARRAY_LEN(entityNumIndexes); i++) {
        numTris = entityNumIndexes[i] / 3;
        if (!numTris) {
            continue;
        }

        totalNumTris += numTris;
        tiki      = backEnd.refdef.entities[i].e.tiki;
        skelmodel = ri.TIKI_GetSkel(tiki->mesh[0]);
        ri.Printf(PRINT_ALL, "ent: %i, tris: %i, %s, version: %i\n", i, numTris, tiki->a->name, skelmodel->version);
    }

    ri.Printf(PRINT_ALL, "total entity tris: %i\n\n", totalNumTris);

    totalNumTris = 0;

    for (i = 0; i < ARRAY_LEN(staticModelNumIndexes); i++) {
        numTris = staticModelNumIndexes[i] / 3;
        if (!numTris) {
            continue;
        }

        totalNumTris += numTris;
        tiki      = backEnd.refdef.staticModels[i].tiki;
        skelmodel = ri.TIKI_GetSkel(tiki->mesh[0]);
        ri.Printf(PRINT_ALL, "sm: %i, tris: %i, %s, version: %i\n", i, numTris, tiki->a->name, skelmodel->version);
    }

    ri.Printf(PRINT_ALL, "total static model tris: %i\n\n", totalNumTris);
}

/*
=============
RE_SetFrameNumber
=============
*/
void RE_SetFrameNumber(int frameNumber)
{
    tr.frame_skel_index = frameNumber;
}

/*
=============
R_UpdatePoseInternal
=============
*/
void R_UpdatePoseInternal(refEntity_t *model)
{
    if (model->entityNumber != ENTITYNUM_NONE) {
        if (tr.skel_index[model->entityNumber] == tr.frame_skel_index) {
            return;
        }
        tr.skel_index[model->entityNumber] = tr.frame_skel_index;
    }

    ri.TIKI_SetPoseInternal(
        ri.TIKI_GetSkeletor(model->tiki, model->entityNumber),
        model->frameInfo,
        model->bone_tag,
        model->bone_quat,
        model->actionWeight
    );
}

/*
=============
RE_ForceUpdatePose
=============
*/
void RE_ForceUpdatePose(refEntity_t *model)
{
    if (model->entityNumber != ENTITYNUM_NONE) {
        tr.skel_index[model->entityNumber] = tr.frame_skel_index;
    }

    ri.TIKI_SetPoseInternal(
        ri.TIKI_GetSkeletor(model->tiki, model->entityNumber),
        model->frameInfo,
        model->bone_tag,
        model->bone_quat,
        model->actionWeight
    );
}

/*
=============
RE_TIKI_Orientation
=============
*/
orientation_t RE_TIKI_Orientation(refEntity_t *model, int tagnum)
{
    R_UpdatePoseInternal(model);
    return ri.TIKI_OrientationInternal(model->tiki, model->entityNumber, tagnum, model->scale);
}

/*
=============
RE_TIKI_IsOnGround
=============
*/
qboolean RE_TIKI_IsOnGround(refEntity_t *model, int tagnum, float threshold)
{
    R_UpdatePoseInternal(model);
    return ri.TIKI_IsOnGroundInternal(model->tiki, model->entityNumber, tagnum, threshold);
}

/*
=============
R_DebugSkeleton
=============
*/
void R_DebugSkeleton(void)
{
    int            i;
    trRefEntity_t *ent;
    model_t       *model;

    if (!r_showSkeleton->integer) {
        return;
    }

    R_IssuePendingRenderCommands();

    R_Bind(tr.whiteImage);
    R_State(GLS_POLYMODE_LINE);

    for (i = 0; i < tr.refdef.num_entities; i++) {
        ent = &tr.refdef.entities[i];

        if (ent->e.reType == RT_MODEL) {
            model = R_GetModelByHandle(ent->e.hModel);

            if (model->type == MOD_TIKI) {
                RE_ForceUpdatePose(&ent->e);
                RB_DrawSkeletor(ent);
            }
        }
    }
}

/*
=============
ProjectRadius
=============
*/
static float ProjectRadius(float r, const vec3_t location)
{
    Vector separation;
    float  projectedRadius;

    separation      = Vector(tr.viewParms.ori.origin) - Vector(location);
    projectedRadius = separation.length();

    return fabs(r) * (100.0 / tr.viewParms.fovX) / projectedRadius;
}

/*
=============
R_CalcLod
=============
*/
float R_CalcLod(const vec3_t origin, float radius)
{
    return ProjectRadius(radius, origin);
}

/*
==================
R_CountTikiLodTris

Debug counts use the same LOD threshold and first degenerate triangle as the draw.
==================
*/
void R_CountTikiLodTris(dtiki_t *tiki, float lodpercentage, int *render_tris, int *total_tris)
{
    *render_tris = 0;
    *total_tris  = 0;
    for (int i = 0; i < tiki->numMeshes; i++) {
        skelHeaderGame_t *model = ri.TIKI_GetSkel(tiki->mesh[i]);
        if (!model) {
            continue;
        }
        const int cutoff = model->pLOD && r_staticlod->integer ? GetLodCutoff(model, lodpercentage, 0) : 0;
        skelSurfaceGame_t *sf = model->pSurfaces;
        for (int j = 0; j < model->numSurfaces; j++, sf = sf->pNext) {
            *total_tris += sf->numTriangles;
            const int count = model->pLOD && r_staticlod->integer ? R_LodVertexCount(sf, cutoff) : sf->numVerts;
            if (count == sf->numVerts) {
                *render_tris += sf->numTriangles;
            } else if (count) {
                int n;
                if (R_CollapsedIndexes(sf, count, &n)) {
                    *render_tris += n / 3;
                }
            }
        }
    }
}

/*
==================
R_LerpTag
==================
*/
int R_LerpTag(orientation_t *tag, qhandle_t handle, int startFrame, int endFrame, float frac, const char *tagName)
{
    // stub
    return 0;
}