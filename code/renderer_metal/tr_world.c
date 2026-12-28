/*
===========================================================================
Copyright (C) 1999-2005 Id Software, Inc.

This file is part of Quake III Arena source code.

Quake III Arena source code is free software; you can redistribute it
and/or modify it under the terms of the GNU General Public License as
published by the Free Software Foundation; either version 2 of the License,
or (at your option) any later version.

Quake III Arena source code is distributed in the hope that it will be
useful, but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with Foobar; if not, write to the Free Software
Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA  02110-1301  USA
===========================================================================
*/
#include "tr_local.h"

#if defined(__aarch64__) || defined(__ARM_NEON)
#include <arm_neon.h>
#endif



/*
=================
R_CullGrid

Returns true if the grid is completely culled away.
Also sets the clipped hint bit in tess
=================
*/
static qboolean	R_CullGrid( srfGridMesh_t *cv ) {
	int 	boxCull;
	int 	sphereCull;

	if ( r_nocurves->integer ) {
		return qtrue;
	}

	if (!tr.refdef.render_terrain) {
		return qtrue;
	}

	if ( tr.currentEntityNum != ENTITYNUM_WORLD ) {
		sphereCull = R_CullLocalPointAndRadius( cv->localOrigin, cv->meshRadius );
	} else {
		sphereCull = R_CullPointAndRadius( cv->localOrigin, cv->meshRadius );
	}
	// check for trivial reject
	if ( sphereCull == CULL_OUT )
	{
		tr.pc.c_sphere_cull_patch_out++;
		return qtrue;
	}
	// check bounding box if necessary
	else if ( sphereCull == CULL_CLIP )
	{
		tr.pc.c_sphere_cull_patch_clip++;

		boxCull = R_CullLocalBox( cv->meshBounds );

		if ( boxCull == CULL_OUT ) 
		{
			tr.pc.c_box_cull_patch_out++;
			return qtrue;
		}
		else if ( boxCull == CULL_IN )
		{
			tr.pc.c_box_cull_patch_in++;
		}
		else
		{
			tr.pc.c_box_cull_patch_clip++;
		}
	}
	else
	{
		tr.pc.c_sphere_cull_patch_in++;
	}

	return qfalse;
}


/*
================
R_CullSurface

Tries to back face cull surfaces before they are lighted or
added to the sorting list.

This will also allow mirrors on both sides of a model without recursion.
================
*/
static inline qboolean R_CullSurface( surfaceType_t *surface, shader_t *shader ) {
	if ( r_nocull->integer ) {
		return qfalse;
	}

	switch ( *surface ) {
	case SF_GRID:
		return R_CullGrid( (srfGridMesh_t *)surface );
	case SF_TRIANGLES:
		return R_CullLocalBox( ((srfTriangles_t *)surface)->bounds ) == CULL_OUT;
	case SF_FACE:
		break;
	default:
		return qfalse;
	}

	if ( !r_facePlaneCull->integer || shader->cullType == CT_TWO_SIDED ) {
		return qfalse;
	}

	// Keep the tolerance on each side of the plane to avoid gaps from rounding.
	const cplane_t *plane = &((srfSurfaceFace_t *)surface)->plane;
	const float d = DotProduct( tr.ori.viewOrigin, plane->normal );
	return shader->cullType == CT_FRONT_SIDED ? d < plane->dist - 8 : d > plane->dist + 8;
}

/*
======================
R_FastDlightFace
======================
*/
static int R_FastDlightFace( srfSurfaceFace_t *face, int dlightBits ) {
	float		d;
	int			i;
	dlight_t	*dl;

	for ( unsigned bits = dlightBits; bits; bits &= bits - 1 ) {
		i = __builtin_ctz( bits );
		dl = &tr.refdef.dlights[i];
		d = DotProduct( dl->transformed, face->plane.normal ) - face->plane.dist;
		if ( d < -dl->radius || d > dl->radius ) {
			// dlight doesn't reach the plane
			dlightBits &= ~( 1u << i );
		}
	}

	if ( !dlightBits ) {
		tr.pc.c_dlightSurfacesCulled++;
	}

	face->dlightBits = dlightBits;
	return dlightBits;
}

static int R_LightsInBounds( const vec3_t mins, const vec3_t maxs, int dlightBits ) {
	unsigned int	bits;
	int				i;
	dlight_t		*dl;

	for ( bits = dlightBits; bits; bits &= bits - 1 ) {
		i = __builtin_ctz( bits );
		dl = &tr.refdef.dlights[i];
		if ( dl->transformed[0] - dl->radius > maxs[0]
			|| dl->transformed[0] + dl->radius < mins[0]
			|| dl->transformed[1] - dl->radius > maxs[1]
			|| dl->transformed[1] + dl->radius < mins[1]
			|| dl->transformed[2] - dl->radius > maxs[2]
			|| dl->transformed[2] + dl->radius < mins[2] ) {
			dlightBits &= ~( 1u << i );
		}
	}

	return dlightBits;
}

static int R_FastDlightGrid( srfGridMesh_t *grid, int dlightBits ) {
	dlightBits = R_LightsInBounds( grid->meshBounds[0], grid->meshBounds[1], dlightBits );

	if ( !dlightBits ) {
		tr.pc.c_dlightSurfacesCulled++;
	}

	grid->dlightBits = dlightBits;
	return dlightBits;
}

/*
======================
R_FastDlightTerrain
======================
*/
static int R_FastDlightTerrain(cTerraPatchUnpacked_t* srf, int dlightBits) {
    dlight_t* dl;
    float* origin;
    int i;

    for (i = 0; i < tr.refdef.num_dlights; i++) {
        dl = &tr.refdef.dlights[i];
        origin = dl->transformed;

        if (srf->x0 - origin[0] > dl->radius
            || srf->x0 - origin[0] < -512.0 - dl->radius
            || srf->y0 - origin[1] > dl->radius
            || srf->y0 - origin[1] < -512.0 - dl->radius
            || srf->z0 - origin[2] > dl->radius
            || srf->z0 - origin[2] < -srf->zmax - dl->radius
            ) {
            // dlight doesn't reach the bounds
            dlightBits &= ~(1u << i);
        }
    }

    if (!dlightBits) {
        tr.pc.c_dlightSurfacesCulled++;
    }

    srf->drawinfo.dlightBits = dlightBits;
    return dlightBits;
}

// Keep the lightmap and projected-light work out of the unlit leaf loop.
// Only lightmapped faces and grids have a reusable lightmap. Projected
// lighting uses the surface mask instead.
static __attribute__((noinline)) int R_CheckDlightSurface(msurface_t *surf, int bits)
{
	const qboolean first = surf->frameCount != tr.frameCount;
	surf->frameCount = tr.frameCount;
	if (*surf->data == SF_FACE) {
		srfSurfaceFace_t *face = (srfSurfaceFace_t *)surf->data;
		if (!r_fastdlights->integer) {
			if (surf->shader->lightmapIndex < 0) return 0;
			return first ? R_RealDlightFace(face, bits) : face->dlightMap;
		}
		bits = R_FastDlightFace(face, bits);
	} else if (*surf->data == SF_GRID) {
		srfGridMesh_t *grid = (srfGridMesh_t *)surf->data;
		if (!r_fastdlights->integer) {
			if (surf->shader->lightmapIndex < 0) return 0;
			return first ? R_RealDlightPatch(grid, bits) : grid->dlightMap;
		}
		bits = R_FastDlightGrid(grid, bits);
	} else {
		return 0;
	}
	if (bits) {
		tr.pc.c_dlightSurfaces++;
		return 1;
	}
	return 0;
}

int R_CheckDlightTerrain(cTerraPatchUnpacked_t *surf, int bits)
{
	srfTerrain_t *patch = &surf->drawinfo;
	if (surf->frameCount == tr.frameCount) {
		return patch->dlightBits ? 1 : patch->dlightMap;
	}
	surf->frameCount = tr.frameCount;
	patch->dlightBits = 0;
	patch->dlightMap = 0;
	if (!bits) {
		return 0;
	}
	if (r_fastdlights->integer) {
		if (!R_FastDlightTerrain(surf, bits)) return 0;
		tr.pc.c_dlightSurfaces++;
		return 1;
	}
	return surf->shader->lightmapIndex < 0 ? 0 : R_RealDlightTerrain(surf, bits);
}

/*
======================
R_AddWorldSurface
======================
*/
static inline __attribute__((always_inline)) void R_AddWorldSurface( msurface_t *surf, int dlightBits, int viewCount ) {
	surf->viewCount = viewCount;
	if ( R_CullSurface( surf->data, surf->shader ) ) {
		return;
	}

	// check for dlighting
	const int dlightMap = dlightBits ? R_CheckDlightSurface(surf, dlightBits) : 0;
	if (surf->shader && surf->shader->isPortalSky) {
		// Sky portal
		R_Sky_AddSurf(surf);
		return;
	}

	R_AddDrawSurf( surf->data, surf->shader, dlightMap );
}

/*
=============================================================

	BRUSH MODELS

=============================================================
*/

/*
=================
R_AddBrushModelSurfaces
=================
*/
void R_AddBrushModelSurfaces ( trRefEntity_t *ent ) {
	bmodel_t	*bmodel;
	int			clip;
	model_t		*pModel;
	int			i;
	int			dlightBits;

	pModel = R_GetModelByHandle( ent->e.hModel );

	bmodel = pModel->d.bmodel;

	clip = R_CullLocalBox( bmodel->bounds );
	if ( clip == CULL_OUT ) {
		return;
	}
	
	// Metal: every light that reaches it, as on the world (needDlights gave the dlight maps the first light only)
	dlightBits = R_DlightBmodel( bmodel );

	for ( i = 0 ; i < bmodel->numSurfaces ; i++ ) {
		R_AddWorldSurface( bmodel->firstSurface + i, dlightBits, tr.viewCount );
	}
}


/*
=============================================================

	WORLD MODEL

=============================================================
*/

void R_GetInlineModelBounds(int iIndex, vec3_t vMins, vec3_t vMaxs)
{
	bmodel_t* bmodel;

	bmodel = &tr.world->bmodels[iIndex];
	VectorCopy(bmodel->bounds[0], vMins);
	VectorCopy(bmodel->bounds[1], vMaxs);
}


/*
================
R_RecursiveWorldNode
================
*/
static void R_RecursiveWorldNode( mnode_t *node, int planeBits, int dlightBits ) {

	do {
		// Clear planes that contain this box for both children.
#if defined(__aarch64__) || defined(__ARM_NEON)
		if ( planeBits & 0xF ) {
			const frustumSoA_t *f = &tr.viewParms.frustumSoA;
			const float32x4_t nx = vld1q_f32(f->nx);
			const float32x4_t ny = vld1q_f32(f->ny);
			const float32x4_t nz = vld1q_f32(f->nz);
			const float32x4_t nd = vld1q_f32(f->nd);
			const uint32x4_t  sx = vld1q_u32(f->sx);
			const uint32x4_t  sy = vld1q_u32(f->sy);
			const uint32x4_t  sz = vld1q_u32(f->sz);
			const uint32x4_t  bitWeights = { 1u, 2u, 4u, 8u };
			const uint32x4_t  activeMask = vtstq_u32(vdupq_n_u32((unsigned)planeBits), bitWeights);

			const float32x4_t minx = vdupq_n_f32(node->mins[0]);
			const float32x4_t miny = vdupq_n_f32(node->mins[1]);
			const float32x4_t minz = vdupq_n_f32(node->mins[2]);
			const float32x4_t maxx = vdupq_n_f32(node->maxs[0]);
			const float32x4_t maxy = vdupq_n_f32(node->maxs[1]);
			const float32x4_t maxz = vdupq_n_f32(node->maxs[2]);

			// p-vertex (max dot): exact left-product FMA order matching BoxOnPlaneSide
			const float32x4_t px = vbslq_f32(sx, minx, maxx);
			const float32x4_t py = vbslq_f32(sy, miny, maxy);
			const float32x4_t pz = vbslq_f32(sz, minz, maxz);
			const float32x4_t dmax = vfmaq_f32(vfmaq_f32(vmulq_f32(ny, py), nx, px), nz, pz);
			if ( vmaxvq_u32(vandq_u32(vcltq_f32(dmax, nd), activeMask)) != 0 ) {
				return;
			}

			// n-vertex (min dot): clear planes where box is strictly inside
			const float32x4_t qx = vbslq_f32(sx, maxx, minx);
			const float32x4_t qy = vbslq_f32(sy, maxy, miny);
			const float32x4_t qz = vbslq_f32(sz, maxz, minz);
			const float32x4_t dmin = vfmaq_f32(vfmaq_f32(vmulq_f32(ny, qy), nx, qx), nz, qz);
			const uint32x4_t  clipMask = vandq_u32(vcltq_f32(dmin, nd), activeMask);
			planeBits = (planeBits & ~0xF) | (int)vaddvq_u32(vandq_u32(clipMask, bitWeights));
		}
		if ( planeBits & 16 ) {
			const int side = BoxOnPlaneSide(node->mins, node->maxs, &tr.viewParms.frustum[4]);
			if (side == 2) return;
			if (side == 1) planeBits &= ~16;
		}
#else
		for (unsigned active = planeBits; active; active &= active - 1) {
			const int i = __builtin_ctz(active);
			const int side = BoxOnPlaneSide(node->mins, node->maxs, &tr.viewParms.frustum[i]);
			if (side == 2) return;
			if (side == 1) planeBits &= ~(1u << i);
		}
#endif

		if ( dlightBits && !r_fastdlights->integer ) {
			// Node bounds cover the lightmap texels of all descendant surfaces.
			dlightBits = R_LightsInBounds( node->dlightMins, node->dlightMaxs, dlightBits );
		}

		if ( node->contents != -1 ) {
			break;
		}

		// Visit the front child first. Recurse only if both children are visible.
		mnode_t *front = node->children[0], *back = node->children[1];
		if (back->visframe == tr.visCount) {
			if (front->visframe == tr.visCount) {
				R_RecursiveWorldNode(front, planeBits, dlightBits);
			}
			node = back;
		} else {
			if (front->visframe != tr.visCount) return;
			node = front;
		}
	} while ( 1 );

	tr.pc.c_leafs++;

	// Enlarge the visible bounds with this leaf.
	for (int i = 0; i < 3; ++i) {
		float *lo = &tr.viewParms.visBounds[0][i];
		float *hi = &tr.viewParms.visBounds[1][i];
		*lo = node->mins[i] < *lo ? node->mins[i] : *lo;
		*hi = node->maxs[i] > *hi ? node->maxs[i] : *hi;
	}

	if (r_drawbrushes->integer) {
		// A surface can belong to several leaves. Visit it once per view.
		const int viewCount = tr.viewCount;
		msurface_t **mark = node->firstmarksurface;
		for (int i = node->nummarksurfaces; i > 0; --i) {
			msurface_t *surf = *mark++;
			if (surf->viewCount != viewCount) {
				R_AddWorldSurface(surf, dlightBits, viewCount);
			}
		}
	}

	if (node->numTerraPatches && r_drawterrain->integer && tr.refdef.render_terrain && !tr.viewParms.isPortalSky) {
		for (int i = 0; i < node->numTerraPatches; ++i) {
			R_MarkTerrainPatch(tr.world->visTerraPatches[node->firstTerraPatch + i]);
		}
	}

	if (node->pFirstMarkFragment && r_drawstaticdecals->integer) {
		R_AddPermanentMarkFragmentSurfaces(node->pFirstMarkFragment, node->iNumMarkFragment);
	}
}

int R_SphereInLeafs(const vec3_t p, float r, mnode_t** nodes, int nMaxNodes) {
	mnode_t* nodestack[1024];
	int iNodeStackPos;
	mnode_t* pCurNode;
	int nFoundNodes;

	iNodeStackPos = 0;
	pCurNode = tr.world->nodes;
	nFoundNodes = 0;

	while (1)
    {
        cplane_t* plane;
		float d;

		while (pCurNode->contents == -1)
		{
			plane = pCurNode->plane;
			if (plane->type >= PLANE_NON_AXIAL) {
				d = DotProduct(p, plane->normal) - plane->dist;
			} else {
				d = p[plane->type] - plane->dist;
			}

            if (d < r) {
                if (d > -r) {
                    nodestack[iNodeStackPos++] = pCurNode->children[0];
                }
                pCurNode = pCurNode->children[1];
            } else {
                pCurNode = pCurNode->children[0];
			}
		}

		nodes[nFoundNodes++] = pCurNode;
		if (!iNodeStackPos || nFoundNodes == nMaxNodes) {
			break;
		}

		iNodeStackPos--;
        pCurNode = nodestack[iNodeStackPos];
	}

	return nFoundNodes;
}
/*
===============
R_PointInLeaf
===============
*/
mnode_t *R_PointInLeaf( const vec3_t p ) {
	mnode_t		*node;
	float		d;
	cplane_t	*plane;
	
	if ( !tr.world ) {
		ri.Error (ERR_DROP, "R_PointInLeaf: bad model");
	}
	
	node = tr.world->nodes;
	while( 1 ) {
		if (node->contents != -1) {
			break;
		}
		plane = node->plane;
		d = DotProduct (p,plane->normal) - plane->dist;
		if (d > 0) {
			node = node->children[0];
		} else {
			node = node->children[1];
		}
	}
	
	return node;
}

/*
==============
R_ClusterPVS
==============
*/
static const byte *R_ClusterPVS (int cluster) {
	if (!tr.world || !tr.world->vis || cluster < 0 || cluster >= tr.world->numClusters ) {
		return tr.world->novis;
	}

	return tr.world->vis + cluster * tr.world->clusterBytes;
}

/*
=================
R_inPVS
=================
*/
qboolean R_inPVS( const vec3_t p1, const vec3_t p2 ) {
	mnode_t *leaf;
	byte	*vis;

	leaf = R_PointInLeaf( p1 );
	vis = ri.CM_ClusterPVS( leaf->cluster );
	leaf = R_PointInLeaf( p2 );

	if ( !(vis[leaf->cluster>>3] & (1<<(leaf->cluster&7))) ) {
		return qfalse;
	}
	return qtrue;
}

/*
===============
R_FatPVSClusters

Added: the clusters of the leaves in the box (see R_MarkLeaves), up to
MAX_FATPVS_CLUSTERS of them, in no order
===============
*/
#define MAX_FATPVS_CLUSTERS 32

static int R_FatPVSClusters( mnode_t *node, const vec3_t mins, const vec3_t maxs, int *list, int count ) {
	int i;

	while ( node->contents == -1 ) {
		const int side = BoxOnPlaneSide( mins, maxs, node->plane );

		if ( side == 1 ) {
			node = node->children[0];
		} else if ( side == 2 ) {
			node = node->children[1];
		} else {
			count = R_FatPVSClusters( node->children[0], mins, maxs, list, count );
			if ( count == MAX_FATPVS_CLUSTERS ) {
				return count;
			}
			node = node->children[1];
		}
	}

	if ( node->cluster < 0 ) {
		return count;
	}
	for ( i = 0; i < count && list[i] != node->cluster; i++ ) {
	}
	if ( i == count ) {
		list[count++] = node->cluster;
	}
	return count;
}

/*
===============
R_MarkLeaves

Mark the leaves and nodes that are in the PVS for the current
cluster

Changed: the PVS is the union of those of the clusters within r_fatpvs units
of the view (a "fat" PVS). A map's PVS can leave out what a view right by
a cluster's edge sees: obj_team4, leaning left by the door to the alley with
the door open, a crack by the frame shows the alley's far end, which the
view's cluster's PVS doesn't hold, so its end wall went undrawn and the trees
behind it showed through; a cluster 32 units off holds it
===============
*/
static void R_MarkLeaves (void) {
	const byte	*vis;
	mnode_t	*leaf, *parent;
	int		i, j;
	int		cluster;
	static int	fat[MAX_FATPVS_CLUSTERS], lastFat[MAX_FATPVS_CLUSTERS];
	static int	numFat, numLastFat;
	static byte	fatVis[8192];
	qboolean	fatChanged;

	// lockpvs lets designers walk around to determine the
	// extent of the current pvs
	if ( r_lockpvs->integer ) {
		return;
	}

	// current viewcluster
	leaf = R_PointInLeaf( tr.viewParms.pvsOrigin );
	cluster = leaf->cluster;

	// Added: the clusters within r_fatpvs units, sorted to compare with the last ones
	numFat = 0;
	if ( r_fatpvs->value > 0 && cluster >= 0 && tr.world->vis && tr.world->clusterBytes <= (int)sizeof( fatVis ) ) {
		vec3_t mins, maxs;

		for ( i = 0; i < 3; i++ ) {
			mins[i] = tr.viewParms.pvsOrigin[i] - r_fatpvs->value;
			maxs[i] = tr.viewParms.pvsOrigin[i] + r_fatpvs->value;
		}
		// The union replaces the eye's PVS, even when the box covers more clusters than fit.
		fat[0] = cluster;
		numFat = R_FatPVSClusters( tr.world->nodes, mins, maxs, fat, 1 );
		for ( i = 1; i < numFat; i++ ) {
			const int c = fat[i];

			for ( j = i; j > 0 && fat[j - 1] > c; j-- ) {
				fat[j] = fat[j - 1];
			}
			fat[j] = c;
		}
	}
	fatChanged = numFat != numLastFat || memcmp( fat, lastFat, numFat * sizeof( fat[0] ) );

	// if the cluster is the same and the area visibility matrix
	// hasn't changed, we don't need to mark everything again

	// if r_showcluster was just turned on, remark everything 
	if ( tr.viewCluster == cluster && !tr.refdef.areamaskModified 
		&& !r_showcluster->modified && !r_novis->modified && !fatChanged ) {
		return;
	}
	r_novis->modified = qfalse;
	numLastFat = numFat;
	memcpy( lastFat, fat, numFat * sizeof( fat[0] ) );

	if ( r_showcluster->modified || r_showcluster->integer ) {
		r_showcluster->modified = qfalse;
		if ( r_showcluster->integer ) {
			ri.Printf( PRINT_ALL, "cluster:%i  area:%i\n", cluster, leaf->area );
		}
	}

	tr.visCount++;
	tr.viewCluster = cluster;

	if ( r_novis->integer || tr.viewCluster == -1 ) {
		for (i=0 ; i<tr.world->numnodes ; i++) {
			if (tr.world->nodes[i].contents != CONTENTS_SOLID) {
				tr.world->nodes[i].visframe = tr.visCount;
			}
		}
		return;
	}

	vis = R_ClusterPVS (tr.viewCluster);

	// Added: the union of the fat PVS's clusters' PVS (NEON vorrq_u8 without over-read)
	if ( numFat > 1 ) {
		const int cbytes = tr.world->clusterBytes;
		memcpy( fatVis, R_ClusterPVS( fat[0] ), cbytes );
		for ( i = 1; i < numFat; i++ ) {
			const byte *more = R_ClusterPVS( fat[i] );
			j = 0;
#if defined(__aarch64__) || defined(__ARM_NEON)
			for ( ; j + 16 <= cbytes; j += 16 ) {
				vst1q_u8( fatVis + j, vorrq_u8( vld1q_u8( fatVis + j ), vld1q_u8( more + j ) ) );
			}
#endif
			for ( ; j < cbytes; j++ ) {
				fatVis[j] |= more[j];
			}
		}
		vis = fatVis;
	}

	// Count visible clusters to gate sparse CSR traversal vs dense linear leaf scan
	if ( tr.world->clusterLeafOffsets && tr.world->clusterLeafIndices ) {
		const int cbytes = tr.world->clusterBytes;
		int visPopcount = 0;
		j = 0;
#if defined(__aarch64__) || defined(__ARM_NEON)
		for ( ; j + 16 <= cbytes; j += 16 ) {
			visPopcount += (int)vaddlvq_u8( vcntq_u8( vld1q_u8( vis + j ) ) );
		}
#endif
		for ( ; j < cbytes; j++ ) {
			visPopcount += __builtin_popcount( vis[j] );
		}

		if ( visPopcount * 100 < tr.world->numClusters * 45 ) {
			const int *offsets = tr.world->clusterLeafOffsets;
			const int *indices = tr.world->clusterLeafIndices;
			const int numClusters = tr.world->numClusters;
			mnode_t *const nodes = tr.world->nodes;
			const int visCount = tr.visCount;
			int byteIdx = 0;

			for ( ; byteIdx + 8 <= cbytes; byteIdx += 8 ) {
				uint64_t word;
				memcpy( &word, vis + byteIdx, sizeof( word ) );
				while ( word ) {
					int bit = __builtin_ctzll( word );
					int c = (byteIdx << 3) + bit;
					word &= word - 1;
					if ( c >= numClusters ) {
						break;
					}
					for ( int k = offsets[c], ke = offsets[c + 1]; k < ke; k++ ) {
						leaf = &nodes[indices[k]];
						if ( tr.refdef.areamask[leaf->area >> 3] & (1 << (leaf->area & 7)) ) {
							continue;
						}
						parent = leaf;
						do {
							if ( parent->visframe == visCount ) {
								break;
							}
							parent->visframe = visCount;
							parent = parent->parent;
						} while ( parent );
					}
				}
			}
			for ( ; byteIdx < cbytes; byteIdx++ ) {
				unsigned b = vis[byteIdx];
				while ( b ) {
					int bit = __builtin_ctz( b );
					int c = (byteIdx << 3) + bit;
					b &= b - 1;
					if ( c >= numClusters ) {
						break;
					}
					for ( int k = offsets[c], ke = offsets[c + 1]; k < ke; k++ ) {
						leaf = &nodes[indices[k]];
						if ( tr.refdef.areamask[leaf->area >> 3] & (1 << (leaf->area & 7)) ) {
							continue;
						}
						parent = leaf;
						do {
							if ( parent->visframe == visCount ) {
								break;
							}
							parent->visframe = visCount;
							parent = parent->parent;
						} while ( parent );
					}
				}
			}
			return;
		}
	}
	
	// Only leaves have clusters. The parent walk marks the decision nodes.
	i = tr.world->numDecisionNodes;
	for (leaf = tr.world->nodes + i; i < tr.world->numnodes; i++, leaf++) {
		cluster = leaf->cluster;
		if ( cluster < 0 || cluster >= tr.world->numClusters ) {
			continue;
		}

		// check general pvs
		if ( !(vis[cluster>>3] & (1<<(cluster&7))) ) {
			continue;
		}

		// check for door connection
		if ( (tr.refdef.areamask[leaf->area>>3] & (1<<(leaf->area&7)) ) ) {
			continue;		// not visible
		}

		parent = leaf;
		do {
			if (parent->visframe == tr.visCount)
				break;
			parent->visframe = tr.visCount;
			parent = parent->parent;
		} while (parent);
	}
}


/*
=============
R_AddWorldSurfaces
=============
*/
void R_AddWorldSurfaces (void) {
	if (!r_drawworld->integer) {
		return;
	}

	if (tr.refdef.rdflags & RDF_NOWORLDMODEL) {
		return;
	}

	tr.currentEntityNum = ENTITYNUM_WORLD;
	tr.shiftedEntityNum = tr.currentEntityNum << QSORT_ENTITYNUM_SHIFT;

	if (r_drawterrain->integer && tr.refdef.render_terrain && !tr.viewParms.isPortalSky) {
		R_TerrainPrepareFrame();
	}

	// determine which leaves are in the PVS / areamask
	R_MarkLeaves();

	// clear out the visible min/max
	ClearBounds(tr.viewParms.visBounds[0], tr.viewParms.visBounds[1]);

	// perform frustum culling and add all the potentially visible surfaces
	if (tr.refdef.num_dlights > 32) {
		tr.refdef.num_dlights = 32;
	}
	R_TransformDlights(tr.refdef.num_dlights, tr.refdef.dlights, &tr.viewParms.world);
	// Metal: with 32 lights, all 32 (1 << 32 is 1 << 0 on arm64: none)
	const int lights = (int)((1ull << tr.refdef.num_dlights) - 1);
	const qboolean farPlane = tr.viewParms.fog.extrafrustums
		&& (tr.viewParms.farplane_cull < FARPLANE_CULL_PORTALSKY || tr.viewParms.isPortalSky);
	const int planes = r_nocull->integer ? 0 : (farPlane ? 31 : 15);
	if (tr.world->nodes->visframe == tr.visCount) {
		R_RecursiveWorldNode(tr.world->nodes, planes, lights);
	}

	if (r_drawterrain->integer && tr.refdef.render_terrain && !tr.viewParms.isPortalSky) {
		R_AddTerrainSurfaces();
	}
	if (r_drawstaticmodels->integer) {
		R_AddStaticModelSurfaces();
	}

	if (g_bInfostaticmodels) {
		g_bInfostaticmodels = 0;
		R_PrintInfoStaticModels();
	}

	R_UpdateLevelMarksSystem();
}
