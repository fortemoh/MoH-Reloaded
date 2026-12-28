// SPDX-License-Identifier: GPL-2.0-or-later
//
// Added in Reloaded: what a shot hits of a static model's clip.
//
// A static model (a tree, a truck, a bed) has no collision of its own: the map
// compiler copies the brushes of the model's clip file (models/<model>.map) around
// every copy of it, and those are wider than the model drawn, up to 10 units beside a
// tree's trunk and 30 beside a truck. For a shot, each of those brushes is cut into
// slices, each cut down to the model drawn in it; anything else, a player first, is
// tested against the brushes as compiled.

#include "cm_local.h"
#include "../corepp/tiki.h"
#include "../skeletor/skeletor.h"
#include "../tiki/tiki_cache.h"
#include "../tiki/tiki_skel.h"

#define MAX_CLIP_BRUSHES  256  // in a model's clip file
#define MAX_CLIP_PLANES   2048
#define MAX_CLIP_SIDES    ( SHOT_SLICE_MAX_SIDES - 4 ) // a slice keeps a clip brush's past its six bounds
#define MAX_NEAR_BRUSHES  4096 // brushes around a copy of a model
#define MAX_POLY_VERTS    ( 3 + MAX_CLIP_SIDES + 2 ) // a triangle cut by a clip brush's sides, then a slice's bottom and top
#define SHOT_SLICE_HEIGHT 8    // a clip brush is cut into slices this tall,
#define SHOT_SLICE_JOIN   1.0f // then one joins the one below while that widens neither by more than this

typedef struct {
    int    numBrushes;
    int    firstPlane[MAX_CLIP_BRUSHES + 1];
    vec4_t planes[MAX_CLIP_PLANES];
    float  radius; // of the points the planes are given by
} modelClip_t;

typedef struct {
    int     numVerts;
    int     numTriangles;
    vec3_t *verts; // posed and scaled as the renderer draws it
    int    *triangles;
    float   radius;
} modelMesh_t;

// a slice's sides: -x +x -y +y -z +z as CM_BoundBrush orders a brush's, then the
// diagonals (type and signbits as CMod_LoadPlanes sets them)
static const cplane_t shotPlanes[10] = {
    {{-1, 0, 0},                       0, PLANE_NON_AXIAL, 1},
    {{1, 0, 0},                        0, PLANE_X,         0},
    {{0, -1, 0},                       0, PLANE_NON_AXIAL, 2},
    {{0, 1, 0},                        0, PLANE_Y,         0},
    {{0, 0, -1},                       0, PLANE_NON_AXIAL, 4},
    {{0, 0, 1},                        0, PLANE_Z,         0},
    {{0.70710678f, 0.70710678f, 0},    0, PLANE_NON_AXIAL, 0},
    {{0.70710678f, -0.70710678f, 0},   0, PLANE_NON_AXIAL, 2},
    {{-0.70710678f, 0.70710678f, 0},   0, PLANE_NON_AXIAL, 1},
    {{-0.70710678f, -0.70710678f, 0},  0, PLANE_NON_AXIAL, 3}
};

static const cStaticModel_t *sortModels;
static modelClip_t           modelClip;
static cbrush_t             *nearBrushes[MAX_NEAR_BRUSHES];
static cshotslice_t        **brushCells; // a clip brush's slices SHOT_SLICE_HEIGHT tall, as the models fill them

/*
=================
CM_LoadModelClip

The brushes of a model's clip file, as planes in the model's units
=================
*/
static qboolean CM_LoadModelClip(const char *tikiPath, modelClip_t *clip)
{
    char        path[MAX_QPATH];
    char       *buf;
    char       *p;
    const char *token;
    vec3_t      points[3];
    int         depth = 0, numPlanes = 0;
    int         i, j;

    COM_StripExtension(tikiPath, path, sizeof(path));
    Q_strcat(path, sizeof(path), ".map");
    if (FS_ReadFile(path, (void **)&buf) < 0) {
        return qfalse;
    }

    clip->numBrushes    = 0;
    clip->firstPlane[0] = 0;
    clip->radius        = 0;

    p = buf;
    for (token = COM_Parse(&p); token[0]; token = COM_Parse(&p)) {
        if (!strcmp(token, "{")) {
            depth++;
            continue;
        }

        if (!strcmp(token, "}")) {
            if (depth == 2) {
                if (numPlanes > clip->firstPlane[clip->numBrushes] && clip->numBrushes < MAX_CLIP_BRUSHES) {
                    clip->firstPlane[++clip->numBrushes] = numPlanes;
                } else {
                    numPlanes = clip->firstPlane[clip->numBrushes];
                }
            }
            depth--;
            continue;
        }

        if (depth != 2) {
            continue; // an entity's keys and values
        }

        if (strcmp(token, "(")) {
            SkipBracedSection(&p, 0); // a patch, not a brush
            continue;
        }

        // ( x y z ) ( x y z ) ( x y z ) texture and its flags
        for (i = 0; i < 3; i++) {
            if (i) {
                COM_Parse(&p);
            }
            for (j = 0; j < 3; j++) {
                points[i][j] = atof(COM_Parse(&p));
            }
            COM_Parse(&p);
            clip->radius = Q_max(clip->radius, VectorLength(points[i]));
        }
        SkipRestOfLine(&p);

        if (numPlanes < MAX_CLIP_PLANES && CM_PlaneFromPoints(clip->planes[numPlanes], points[0], points[1], points[2])) {
            numPlanes++;
        }
    }

    FS_FreeFile(buf);

    return clip->numBrushes > 0;
}

/*
=================
CM_LoadModelMesh

The model as tr_staticmodels.cpp R_InitStaticModels poses it, scaled by its TIKI
=================
*/
static qboolean CM_LoadModelMesh(const char *tikiPath, modelMesh_t *mesh)
{
    dtiki_t           *tiki;
    skelBoneCache_t   *bones;
    skelHeaderGame_t  *skelmodel;
    skelSurfaceGame_t *surf;
    skeletorVertex_t  *vert;
    skelWeight_t      *weight;
    skelBoneCache_t   *bone;
    int                i, j, k, l, v, t;

    tiki = TIKI_RegisterTiki(tikiPath);
    if (!tiki) {
        return qfalse;
    }

    mesh->numVerts     = 0;
    mesh->numTriangles = 0;
    for (i = 0; i < tiki->numMeshes; i++) {
        skelmodel = TIKI_GetSkel(tiki->mesh[i]);
        if (!skelmodel) {
            return qfalse;
        }
        for (j = 0, surf = skelmodel->pSurfaces; j < skelmodel->numSurfaces; j++, surf = surf->pNext) {
            mesh->numVerts += surf->numVerts;
            mesh->numTriangles += surf->pTriangles ? surf->numTriangles : 0;
        }
    }

    if (!mesh->numTriangles) {
        return qfalse;
    }

    mesh->verts     = (vec3_t *)Z_Malloc(mesh->numVerts * sizeof(vec3_t));
    mesh->triangles = (int *)Z_Malloc(mesh->numTriangles * 3 * sizeof(int));
    mesh->radius    = 0;

    bones = (skelBoneCache_t *)Z_Malloc(tiki->m_boneList.NumChannels() * sizeof(skelBoneCache_t));
    TIKI_GetSkelAnimFrame(tiki, bones, NULL, NULL, NULL);

    v = t = 0;
    for (i = 0; i < tiki->numMeshes; i++) {
        skelmodel = TIKI_GetSkel(tiki->mesh[i]);
        for (j = 0, surf = skelmodel->pSurfaces; j < skelmodel->numSurfaces; j++, surf = surf->pNext) {
            for (k = 0; surf->pTriangles && k < surf->numTriangles * 3; k++) {
                mesh->triangles[t++] = v + surf->pTriangles[k];
            }

            vert = surf->pVerts;
            for (k = 0; k < surf->numVerts; k++, v++) {
                weight = (skelWeight_t *)((byte *)vert + sizeof(skeletorVertex_t) + vert->numMorphs * sizeof(skeletorMorph_t));
                bone   = &bones[i ? tiki->m_boneList.LocalChannel(skelmodel->pBones[weight->boneIndex].channel)
                                  : weight->boneIndex];

                for (l = 0; l < 3; l++) {
                    mesh->verts[v][l] = ((weight->offset[0] * bone->matrix[0][l] + weight->offset[1] * bone->matrix[1][l]
                                          + weight->offset[2] * bone->matrix[2][l])
                                         + bone->offset[l])
                                      * weight->boneWeight * tiki->load_scale;
                }
                mesh->radius = Q_max(mesh->radius, VectorLength(mesh->verts[v]));

                vert = (skeletorVertex_t *)((byte *)vert + sizeof(skeletorVertex_t)
                                            + vert->numMorphs * sizeof(skeletorMorph_t)
                                            + vert->numWeights * sizeof(skelWeight_t));
            }
        }
    }

    Z_Free(bones);

    return qtrue;
}

/*
=================
CM_FindClipBrush

The map's brush the compiler made of brush k of the model's clip file, for this copy
of the model: one with a side on each of its planes. The compiler snaps a nearly axial
plane to the axis, which moves it up to a unit and a half. One no other copy has yet
first: two copies of a model in one place have a brush each
=================
*/
static cbrush_t *CM_FindClipBrush(
    int count, const modelClip_t *clip, int k, const vec3_t origin, const vec3_t axis[3], float scale
)
{
    vec4_t    planes[MAX_CLIP_SIDES];
    int       numPlanes = clip->firstPlane[k + 1] - clip->firstPlane[k];
    cbrush_t *taken     = NULL;
    int       i, j, s;

    if (numPlanes > MAX_CLIP_SIDES) {
        return NULL;
    }

    for (j = 0; j < numPlanes; j++) {
        const float *in = clip->planes[clip->firstPlane[k] + j];

        for (i = 0; i < 3; i++) {
            planes[j][i] = in[0] * axis[0][i] + in[1] * axis[1][i] + in[2] * axis[2][i];
        }
        planes[j][3] = in[3] * scale + DotProduct(planes[j], origin);
    }

    for (i = 0; i < count; i++) {
        cbrush_t *b = nearBrushes[i];

        if (!(b->contents & (CONTENTS_SOLID | CONTENTS_WEAPONCLIP)) || (b->contents & CONTENTS_FENCE)
            || b->numsides > MAX_CLIP_SIDES) {
            continue;
        }

        for (j = 0; j < numPlanes; j++) {
            for (s = 0; s < b->numsides; s++) {
                const cplane_t *plane = b->sides[s].plane;

                if (DotProduct(planes[j], plane->normal) > 0.999f && fabs(planes[j][3] - plane->dist) < 2) {
                    break;
                }
            }
            if (s == b->numsides) {
                break;
            }
        }

        if (j == numPlanes) {
            if (!brushCells[b - cm.brushes]) {
                return b;
            }
            if (!taken) {
                taken = b;
            }
        }
    }

    return taken;
}

/*
=================
CM_ClipPolygon

What of the polygon is behind the plane
=================
*/
static int CM_ClipPolygon(const vec3_t *in, int count, const vec3_t normal, float dist, vec3_t *out)
{
    int i, n = 0;

    for (i = 0; i < count; i++) {
        const float *p  = in[i];
        const float *q  = in[(i + 1) % count];
        const float  dp = DotProduct(p, normal) - dist;
        const float  dq = DotProduct(q, normal) - dist;

        if (dp <= 0) {
            VectorCopy(p, out[n]);
            n++;
        }
        if ((dp < 0 && dq > 0) || (dp > 0 && dq < 0)) {
            const float f = dp / (dp - dq);

            out[n][0] = p[0] + f * (q[0] - p[0]);
            out[n][1] = p[1] + f * (q[1] - p[1]);
            out[n][2] = p[2] + f * (q[2] - p[2]);
            n++;
        }
    }

    return n;
}

/*
=================
CM_PointInBrush
=================
*/
static qboolean CM_PointInBrush(const vec3_t p, const cbrush_t *b)
{
    int i;

    for (i = 0; i < b->numsides; i++) {
        if (DotProduct(p, b->sides[i].plane->normal) > b->sides[i].plane->dist) {
            return qfalse;
        }
    }

    return qtrue;
}

/*
=================
CM_NumCells
=================
*/
static int CM_NumCells(const cbrush_t *b)
{
    return Q_max(1, (int)ceil((b->bounds[1][2] - b->bounds[0][2]) / SHOT_SLICE_HEIGHT));
}

/*
=================
CM_FillCells

Adds what of the model's solid triangles is drawn inside the brush to its slices
=================
*/
static void CM_FillCells(const cbrush_t *b, const modelMesh_t *mesh, const vec3_t *verts, const byte *solid)
{
    static const vec3_t up = {0, 0, 1}, down = {0, 0, -1};
    const float         bottom   = b->bounds[0][2];
    const int           numCells = CM_NumCells(b);
    cshotslice_t      **cells    = &brushCells[b - cm.brushes];
    vec3_t              poly[2][MAX_POLY_VERTS], cut[2][MAX_POLY_VERTS];
    vec3_t              mins, maxs;
    int                 i, j, k, n, s, first, last, m;

    if (!*cells) {
        *cells = (cshotslice_t *)Z_Malloc(numCells * sizeof(**cells));
        for (s = 0; s < numCells; s++) {
            for (k = 0; k < 10; k++) {
                (*cells)[s].dist[k] = -WORLD_SIZE;
            }
        }
    }

    for (i = 0; i < mesh->numTriangles; i++) {
        if (!solid[i]) {
            continue;
        }

        ClearBounds(mins, maxs);
        for (j = 0; j < 3; j++) {
            VectorCopy(verts[mesh->triangles[i * 3 + j]], poly[0][j]);
            AddPointToBounds(poly[0][j], mins, maxs);
        }
        if (!CM_BoundsIntersect(mins, maxs, b->bounds[0], b->bounds[1])) {
            continue;
        }

        n = 3;
        for (j = 0; j < b->numsides && n; j++) {
            n = CM_ClipPolygon(poly[j & 1], n, b->sides[j].plane->normal, b->sides[j].plane->dist, poly[~j & 1]);
        }
        if (!n) {
            continue;
        }

        ClearBounds(mins, maxs);
        for (j = 0; j < n; j++) {
            AddPointToBounds(poly[b->numsides & 1][j], mins, maxs);
        }
        first = Q_bound(0, (int)floor((mins[2] - bottom) / SHOT_SLICE_HEIGHT), numCells - 1);
        last  = Q_bound(0, (int)floor((maxs[2] - bottom) / SHOT_SLICE_HEIGHT), numCells - 1);

        for (s = first; s <= last; s++) {
            cshotslice_t *cell = &(*cells)[s];

            m = CM_ClipPolygon(poly[b->numsides & 1], n, up, bottom + (s + 1) * SHOT_SLICE_HEIGHT, cut[0]);
            m = CM_ClipPolygon(cut[0], m, down, -(bottom + s * SHOT_SLICE_HEIGHT), cut[1]);

            for (j = 0; j < m; j++) {
                for (k = 0; k < 10; k++) {
                    cell->dist[k] = Q_max(cell->dist[k], DotProduct(cut[1][j], shotPlanes[k].normal));
                }
            }
        }
    }
}

/*
=================
CM_JoinCells

The brush's slices, from its cells: one the models aren't drawn in is left out, and
one joins the one below while that widens neither by more than SHOT_SLICE_JOIN. Each
reaches SURFACE_CLIP_EPSILON past the models, as far as a trace stays from a brush, so
a shot that touches them hits, but not past the brush. A brush with none drawn in,
inside a model made of several, stays whole
=================
*/
static void CM_JoinCells(cbrush_t *b, const cshotslice_t *cells)
{
    const int           numCells = CM_NumCells(b);
    cshotslice_t       *slices   = (cshotslice_t *)Z_Malloc(numCells * sizeof(*slices));
    cshotslice_t       *narrowest = (cshotslice_t *)Z_Malloc(numCells * sizeof(*narrowest));
    const cshotslice_t *c;
    qboolean            join;
    int                 n = 0, s, k;

    for (s = 0, c = cells; s < numCells; s++, c++) {
        if (c->dist[5] < -c->dist[4]) {
            continue;
        }

        join = n && -c->dist[4] - slices[n - 1].dist[5] <= SHOT_SLICE_JOIN;
        for (k = 0; k < 10 && join; k++) {
            join = k == 4 || k == 5
                || Q_max(slices[n - 1].dist[k], c->dist[k]) - Q_min(narrowest[n - 1].dist[k], c->dist[k])
                       <= SHOT_SLICE_JOIN;
        }

        if (join) {
            for (k = 0; k < 10; k++) {
                slices[n - 1].dist[k]    = Q_max(slices[n - 1].dist[k], c->dist[k]);
                narrowest[n - 1].dist[k] = Q_min(narrowest[n - 1].dist[k], c->dist[k]);
            }
        } else {
            slices[n]    = *c;
            narrowest[n] = *c;
            n++;
        }
    }

    for (s = 0; s < n; s++) {
        for (k = 0; k < 10; k++) {
            slices[s].dist[k] += SURFACE_CLIP_EPSILON;
        }
        for (k = 0; k < 6; k++) {
            slices[s].dist[k] = Q_min(slices[s].dist[k], (k & 1) ? b->bounds[1][k >> 1] : -b->bounds[0][k >> 1]);
        }
    }

    if (n) {
        b->numShotSlices = n;
        b->shotSlices    = (cshotslice_t *)Hunk_Alloc(n * sizeof(*slices), h_dontcare);
        Com_Memcpy(b->shotSlices, slices, n * sizeof(*slices));
    }

    Z_Free(narrowest);
    Z_Free(slices);
}

/*
=================
CM_AddStaticModel

Adds this copy of the model to the brushes made of its clip file around it: the
triangles the clip was made around, those centered in one of them. Not the leaves
around a trunk, or a tree's far sprite: flat cards, drawn see-through or facing the
viewer, that the clip leaves out
=================
*/
static void CM_AddStaticModel(
    const cStaticModel_t *sm, const modelClip_t *clip, const modelMesh_t *mesh, vec3_t *verts, byte *solid
)
{
    cbrush_t *brushes[MAX_CLIP_BRUSHES];
    vec3_t    origin, angles, axis[3], mins, maxs, center;
    float     scale, reach;
    int       i, j, k, count, numBrushes = 0;

    for (i = 0; i < 3; i++) {
        origin[i] = LittleFloat(sm->origin[i]);
        angles[i] = LittleFloat(sm->angles[i]);
    }
    scale = LittleFloat(sm->scale);
    AngleVectorsLeft(angles, axis[0], axis[1], axis[2]);

    reach = scale * Q_max(clip->radius, mesh->radius) + 1;
    for (i = 0; i < 3; i++) {
        mins[i] = origin[i] - reach;
        maxs[i] = origin[i] + reach;
    }
    count = CM_BoxBrushes(mins, maxs, nearBrushes, MAX_NEAR_BRUSHES);

    for (k = 0; k < clip->numBrushes; k++) {
        brushes[numBrushes] = CM_FindClipBrush(count, clip, k, origin, axis, scale);
        if (brushes[numBrushes]) {
            numBrushes++;
        }
    }
    if (!numBrushes) {
        return;
    }

    for (i = 0; i < mesh->numVerts; i++) {
        for (j = 0; j < 3; j++) {
            verts[i][j] = origin[j]
                        + scale
                              * (mesh->verts[i][0] * axis[0][j] + mesh->verts[i][1] * axis[1][j]
                                 + mesh->verts[i][2] * axis[2][j]);
        }
    }

    for (i = 0; i < mesh->numTriangles; i++) {
        VectorAdd(verts[mesh->triangles[i * 3]], verts[mesh->triangles[i * 3 + 1]], center);
        VectorAdd(center, verts[mesh->triangles[i * 3 + 2]], center);
        VectorScale(center, 1.0f / 3, center);

        solid[i] = qfalse;
        for (k = 0; k < numBrushes && !solid[i]; k++) {
            solid[i] = CM_PointInBrush(center, brushes[k]);
        }
    }

    for (k = 0; k < numBrushes; k++) {
        CM_FillCells(brushes[k], mesh, verts, solid);
    }
}

/*
=================
CM_CompareStaticModels
=================
*/
static int CM_CompareStaticModels(const void *a, const void *b)
{
    return Q_stricmpn(sortModels[*(const int *)a].model, sortModels[*(const int *)b].model, sizeof(sortModels->model));
}

/*
=================
CMod_LoadStaticModels

Cuts every static model's clip brushes into slices for shots, a model at a time
=================
*/
void CMod_LoadStaticModels(gamelump_t *l)
{
    const cStaticModel_t *in = (const cStaticModel_t *)l->buffer;
    char                  name[sizeof(in->model)];
    char                  path[MAX_QPATH];
    modelMesh_t           mesh;
    vec3_t               *verts;
    byte                 *solid;
    int                  *order;
    int                   count, i, j, k;

    if (l->length % sizeof(*in)) {
        Com_Error(ERR_DROP, "CM_LoadMap: funny lump size in %s", cm.name);
    }
    count = l->length / sizeof(*in);
    if (!count) {
        return;
    }

    order = (int *)Z_Malloc(count * sizeof(*order));
    for (i = 0; i < count; i++) {
        order[i] = i;
    }
    sortModels = in;
    qsort(order, count, sizeof(*order), CM_CompareStaticModels);

    brushCells = (cshotslice_t **)Z_Malloc(cm.numBrushes * sizeof(*brushCells));

    for (i = 0; i < count; i = j) {
        Q_strncpyz(name, in[order[i]].model, sizeof(name));
        for (j = i + 1; j < count && !Q_stricmpn(in[order[j]].model, in[order[i]].model, sizeof(in->model)); j++) {}

        // as tr_staticmodels.cpp R_InitStaticModels names it
        if (!Q_stricmpn(name, "models", 6)) {
            Q_strncpyz(path, name, sizeof(path));
        } else {
            Com_sprintf(path, sizeof(path), "models/%s", name);
        }
        FS_CanonicalFilename(path);

        if (!CM_LoadModelClip(path, &modelClip) || !CM_LoadModelMesh(path, &mesh)) {
            continue;
        }

        verts = (vec3_t *)Z_Malloc(mesh.numVerts * sizeof(vec3_t));
        solid = (byte *)Z_Malloc(mesh.numTriangles);
        for (k = i; k < j; k++) {
            CM_AddStaticModel(&in[order[k]], &modelClip, &mesh, verts, solid);
        }
        Z_Free(solid);
        Z_Free(verts);
        Z_Free(mesh.triangles);
        Z_Free(mesh.verts);
    }

    for (i = 0; i < cm.numBrushes; i++) {
        if (brushCells[i]) {
            CM_JoinCells(&cm.brushes[i], brushCells[i]);
            Z_Free(brushCells[i]);
        }
    }

    Z_Free(brushCells);
    brushCells = NULL;
    Z_Free(order);
}

/*
=================
CM_ShotHeights

From how low to how high the shot's swept box is while it's inside the brush's bounds;
qfalse if it never is. All the way for a capsule, which can reach past its box
=================
*/
static qboolean CM_ShotHeights(const traceWork_t *tw, const cbrush_t *b, float *bottom, float *top)
{
    const float margin = SURFACE_CLIP_EPSILON + 1.0f;
    float       enter = 0, leave = 1, t0, t1, z0, z1;
    int         i;

    if (tw->sphere.use) {
        *bottom = -WORLD_SIZE;
        *top    = WORLD_SIZE;
        return qtrue;
    }

    for (i = 0; i < 3; i++) {
        const float lo = b->bounds[0][i] - tw->size[1][i] - margin;
        const float hi = b->bounds[1][i] - tw->size[0][i] + margin;
        const float d  = tw->end[i] - tw->start[i];

        if (!d) {
            if (tw->start[i] < lo || tw->start[i] > hi) {
                return qfalse;
            }
            continue;
        }

        t0    = (lo - tw->start[i]) / d;
        t1    = (hi - tw->start[i]) / d;
        enter = Q_max(enter, Q_min(t0, t1));
        leave = Q_min(leave, Q_max(t0, t1));
        if (enter > leave) {
            return qfalse;
        }
    }

    z0      = tw->start[2] + enter * (tw->end[2] - tw->start[2]);
    z1      = tw->start[2] + leave * (tw->end[2] - tw->start[2]);
    *bottom = Q_min(z0, z1) + tw->size[0][2] - margin;
    *top    = Q_max(z0, z1) + tw->size[1][2] + margin;
    return qtrue;
}

/*
=================
CM_NextShotSlice

The next slice of a static model's clip brush the shot's swept box can reach, as a
brush of its own: the slice's bounds as its first six sides (CM_BoundBrush's order),
then the four diagonals and the clip brush's own slanted sides
=================
*/
qboolean CM_NextShotSlice(const traceWork_t *tw, const cbrush_t *b, cshotslicebrush_t *out)
{
    const cshotslice_t *s;
    cplane_t           *plane;
    cbrushside_t       *side;
    float               bottom;
    int                 low, high, i;

    if (out->slice < 0) {
        if (!CM_ShotHeights(tw, b, &bottom, &out->top)) {
            return qfalse;
        }

        // the lowest that reaches up to the shot
        low  = 0;
        high = b->numShotSlices;
        while (low < high) {
            i = (low + high) / 2;
            if (b->shotSlices[i].dist[5] < bottom) {
                low = i + 1;
            } else {
                high = i;
            }
        }
        out->slice = low;
    } else {
        out->slice++;
    }

    if (out->slice >= b->numShotSlices || -b->shotSlices[out->slice].dist[4] > out->top) {
        return qfalse;
    }

    s     = &b->shotSlices[out->slice];
    plane = out->planes;
    side  = out->sides;
    for (i = 0; i < 10; i++, plane++, side++) {
        *plane      = shotPlanes[i];
        plane->dist = s->dist[i];

        side->plane        = plane;
        side->surfaceFlags = b->sides[0].surfaceFlags;
        side->shaderNum    = b->sides[0].shaderNum;
        side->pEq          = NULL;
    }
    for (i = 6; i < b->numsides; i++) {
        *side++ = b->sides[i];
    }

    out->brush               = *b;
    out->brush.numsides      = side - out->sides;
    out->brush.sides         = out->sides;
    out->brush.numShotSlices = 0;
    out->brush.shotSlices    = NULL;
    VectorSet(out->brush.bounds[0], -s->dist[0], -s->dist[2], -s->dist[4]);
    VectorSet(out->brush.bounds[1], s->dist[1], s->dist[3], s->dist[5]);

    return qtrue;
}
