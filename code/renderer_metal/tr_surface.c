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
// tr_surf.c
#include "tr_local.h"

#if defined(__aarch64__) || defined(__ARM_NEON)
#include <arm_neon.h>
#endif

/*

  THIS ENTIRE FILE IS BACK END

backEnd.currentEntity will be valid.

Tess_Begin has already been called for the surface's shader.

The modelview matrix will be set.

It is safe to actually issue drawing commands here if you don't want to
use the shader system.
*/


//============================================================================


/*
==============
RB_CheckOverflow
==============
*/
void RB_CheckOverflow( int verts, int indexes ) {
	RB_EndSurface();

	if ( verts >= SHADER_MAX_VERTEXES ) {
		ri.Error(ERR_DROP, "RB_CheckOverflow: verts > MAX (%d > %d)", verts, SHADER_MAX_VERTEXES );
	}
	if ( indexes >= SHADER_MAX_INDEXES ) {
		ri.Error(ERR_DROP, "RB_CheckOverflow: indices > MAX (%d > %d)", indexes, SHADER_MAX_INDEXES );
	}

	RB_BeginSurface(tess.shader);
}


/*
==============
RB_AddQuadStampExt
==============
*/
void RB_AddQuadStampExt( vec3_t origin, vec3_t left, vec3_t up, byte *color, float s1, float t1, float s2, float t2 ) {
	vec3_t		normal;
	int			ndx;

	RB_CHECKOVERFLOW( 4, 6 );

	ndx = tess.numVertexes;

	// triangle indexes for a simple quad
	tess.indexes[ tess.numIndexes ] = ndx;
	tess.indexes[ tess.numIndexes + 1 ] = ndx + 1;
	tess.indexes[ tess.numIndexes + 2 ] = ndx + 3;

	tess.indexes[ tess.numIndexes + 3 ] = ndx + 3;
	tess.indexes[ tess.numIndexes + 4 ] = ndx + 1;
	tess.indexes[ tess.numIndexes + 5 ] = ndx + 2;

	tess.xyz[ndx][0] = origin[0] + left[0] + up[0];
	tess.xyz[ndx][1] = origin[1] + left[1] + up[1];
	tess.xyz[ndx][2] = origin[2] + left[2] + up[2];

	tess.xyz[ndx+1][0] = origin[0] - left[0] + up[0];
	tess.xyz[ndx+1][1] = origin[1] - left[1] + up[1];
	tess.xyz[ndx+1][2] = origin[2] - left[2] + up[2];

	tess.xyz[ndx+2][0] = origin[0] - left[0] - up[0];
	tess.xyz[ndx+2][1] = origin[1] - left[1] - up[1];
	tess.xyz[ndx+2][2] = origin[2] - left[2] - up[2];

	tess.xyz[ndx+3][0] = origin[0] + left[0] - up[0];
	tess.xyz[ndx+3][1] = origin[1] + left[1] - up[1];
	tess.xyz[ndx+3][2] = origin[2] + left[2] - up[2];


	// constant normal all the way around
	VectorSubtract( vec3_origin, backEnd.viewParms.ori.axis[0], normal );

	tess.normal[ndx][0] = tess.normal[ndx+1][0] = tess.normal[ndx+2][0] = tess.normal[ndx+3][0] = normal[0];
	tess.normal[ndx][1] = tess.normal[ndx+1][1] = tess.normal[ndx+2][1] = tess.normal[ndx+3][1] = normal[1];
	tess.normal[ndx][2] = tess.normal[ndx+1][2] = tess.normal[ndx+2][2] = tess.normal[ndx+3][2] = normal[2];
	
	// standard square texture coordinates
	tess.texCoords[ndx][0][0] = tess.texCoords[ndx][1][0] = s1;
	tess.texCoords[ndx][0][1] = tess.texCoords[ndx][1][1] = t1;

	tess.texCoords[ndx+1][0][0] = tess.texCoords[ndx+1][1][0] = s2;
	tess.texCoords[ndx+1][0][1] = tess.texCoords[ndx+1][1][1] = t1;

	tess.texCoords[ndx+2][0][0] = tess.texCoords[ndx+2][1][0] = s2;
	tess.texCoords[ndx+2][0][1] = tess.texCoords[ndx+2][1][1] = t2;

	tess.texCoords[ndx+3][0][0] = tess.texCoords[ndx+3][1][0] = s1;
	tess.texCoords[ndx+3][0][1] = tess.texCoords[ndx+3][1][1] = t2;

	// constant color all the way around
	// should this be identity and let the shader specify from entity?
	* ( unsigned int * ) &tess.vertexColors[ndx] = 
	* ( unsigned int * ) &tess.vertexColors[ndx+1] = 
	* ( unsigned int * ) &tess.vertexColors[ndx+2] = 
	* ( unsigned int * ) &tess.vertexColors[ndx+3] = 
		* ( unsigned int * )color;


	tess.numVertexes += 4;
	tess.numIndexes += 6;
	tess.dlightMap = 0;
}

/*
==============
RB_AddQuadStamp
==============
*/
void RB_AddQuadStamp( vec3_t origin, vec3_t left, vec3_t up, byte *color ) {
	RB_AddQuadStampExt( origin, left, up, color, 0, 0, 1, 1 );
}

/*
==============
RB_SurfaceSprite
==============
*/
static void RB_SurfaceSprite( void ) {
	vec3_t		left, up;
	float		radius;

	// calculate the xyz locations for the four corners
	radius = backEnd.currentEntity->e.radius;
	if ( backEnd.currentEntity->e.rotation == 0 ) {
		VectorScale( backEnd.viewParms.ori.axis[1], radius, left );
		VectorScale( backEnd.viewParms.ori.axis[2], radius, up );
	} else {
		float	s, c;
		float	ang;
		
		ang = M_PI * backEnd.currentEntity->e.rotation / 180;
		s = sin( ang );
		c = cos( ang );

		VectorScale( backEnd.viewParms.ori.axis[1], c * radius, left );
		VectorMA( left, -s * radius, backEnd.viewParms.ori.axis[2], left );

		VectorScale( backEnd.viewParms.ori.axis[2], c * radius, up );
		VectorMA( up, s * radius, backEnd.viewParms.ori.axis[1], up );
	}
	if ( backEnd.viewParms.isMirror ) {
		VectorSubtract( vec3_origin, left, left );
	}

	RB_AddQuadStamp( backEnd.currentEntity->e.origin, left, up, backEnd.currentEntity->e.shaderRGBA );
}


/*
=============
RB_SurfacePolychain
=============
*/
void RB_SurfacePolychain( srfPoly_t *p ) {
	int		i;
	int		numv;

	RB_CHECKOVERFLOW( p->numVerts, 3*(p->numVerts - 2) );

	// fan triangles into the tess array
	numv = tess.numVertexes;
	for ( i = 0; i < p->numVerts; i++ ) {
		VectorCopy( p->verts[i].xyz, tess.xyz[numv] );
		tess.texCoords[numv][0][0] = p->verts[i].st[0];
		tess.texCoords[numv][0][1] = p->verts[i].st[1];
		*(int *)&tess.vertexColors[numv] = *(int *)p->verts[ i ].modulate;

		numv++;
	}

	// generate fan indexes into the tess array
	for ( i = 0; i < p->numVerts-2; i++ ) {
		tess.indexes[tess.numIndexes + 0] = tess.numVertexes;
		tess.indexes[tess.numIndexes + 1] = tess.numVertexes + i + 1;
		tess.indexes[tess.numIndexes + 2] = tess.numVertexes + i + 2;
		tess.numIndexes += 3;
	}

	tess.vertexColorValid = qtrue;
	tess.numVertexes = numv;
}

/*
=============
RB_SurfaceMarkFragment
=============
*/
void RB_SurfaceMarkFragment(srfMarkFragment_t* p) {
	int i;
	int numv;

	RB_CHECKOVERFLOW( p->numVerts, 3*(p->numVerts - 2) );

	if (p->iIndex <= 0 || R_TerrainHeightForPoly(&tr.world->terraPatches[p->iIndex - 1], p->verts, p->numVerts))
	{
		// FIXME: from here on out, it's mostly the same code as in RB_SurfacePolychain,
		// common part could be extracted into an inline func

		// fan triangles into the tess array
		numv = tess.numVertexes;
		for ( i = 0; i < p->numVerts; i++ )
		{
			VectorCopy( p->verts[i].xyz, tess.xyz[numv] );
			tess.texCoords[numv][0][0] = p->verts[i].st[0];
			tess.texCoords[numv][0][1] = p->verts[i].st[1];
			*(int *)&tess.vertexColors[numv] = *(int *)p->verts[ i ].modulate;

			numv++;
		}

		// generate fan indexes into the tess array
		for ( i = 0; i < p->numVerts - 2; i++ ) {
			tess.indexes[tess.numIndexes + 0] = tess.numVertexes;
			tess.indexes[tess.numIndexes + 1] = tess.numVertexes + i + 1;
			tess.indexes[tess.numIndexes + 2] = tess.numVertexes + i + 2;
			tess.numIndexes += 3;
		}

		tess.vertexColorValid = qtrue;
		tess.numVertexes = numv;
	}
}

static inline void RB_AddSurfaceLights(int bits) {
	// Unlit views leave the previous mask in the geometry.
	if (backEnd.refdef.num_dlights && !(tess.shader->surfaceFlags & (SURF_NODLIGHT | SURF_SKY))) {
		tess.dlightBits |= bits;
	}
}

static inline qboolean RB_NeedsNormals(void) {
	// ProjectDlightTexture reads every vertex in the queued batch.
	return tess.shader->needsNormal || tess.shader->needsLSpherical || backEnd.refdef.num_dlights;
}

static inline void RB_CopyDrawVertex(int dst, const drawVert_t *v, qboolean needsNormal, const float *offset) {
	VectorCopy(v->xyz, tess.xyz[dst]);
	if (needsNormal) {
		VectorCopy(v->normal, tess.normal[dst]);
	}
	VectorCopy2D(v->st, tess.texCoords[dst][0]);
	VectorCopy2D(v->lightmap, tess.texCoords[dst][1]);
	if (offset) {
		tess.texCoords[dst][1][0] += offset[0];
		tess.texCoords[dst][1][1] += offset[1];
	}
	memcpy(tess.vertexColors[dst], v->color, sizeof(v->color));
}

void RB_SurfaceTriangles(srfTriangles_t *srf) {
	RB_CHECKOVERFLOW(srf->numVerts, srf->numIndexes);
	RB_AddSurfaceLights(srf->dlightBits);
	const qboolean normals = RB_NeedsNormals();
	for (int i = 0; i < srf->numIndexes; ++i) {
		tess.indexes[tess.numIndexes + i] = tess.numVertexes + srf->indexes[i];
	}
	for (int i = 0; i < srf->numVerts; ++i) {
		RB_CopyDrawVertex(tess.numVertexes + i, &srf->verts[i], normals, NULL);
	}
	tess.numIndexes += srf->numIndexes;
	tess.numVertexes += srf->numVerts;
}

/*
==============
RB_SurfaceBeam
==============
*/
void RB_SurfaceBeam( void ) 
{
#define NUM_BEAM_SEGS 6
	refEntity_t *e;
	int	i;
	vec3_t perpvec;
	vec3_t direction, normalized_direction;
	vec3_t	start_points[NUM_BEAM_SEGS], end_points[NUM_BEAM_SEGS];
	vec3_t oldorigin, origin;

	e = &backEnd.currentEntity->e;

	oldorigin[0] = e->oldorigin[0];
	oldorigin[1] = e->oldorigin[1];
	oldorigin[2] = e->oldorigin[2];

	origin[0] = e->origin[0];
	origin[1] = e->origin[1];
	origin[2] = e->origin[2];

	normalized_direction[0] = direction[0] = oldorigin[0] - origin[0];
	normalized_direction[1] = direction[1] = oldorigin[1] - origin[1];
	normalized_direction[2] = direction[2] = oldorigin[2] - origin[2];

	if ( VectorNormalize( normalized_direction ) == 0 )
		return;

	PerpendicularVector( perpvec, normalized_direction );

	VectorScale( perpvec, 4, perpvec );

	for ( i = 0; i < NUM_BEAM_SEGS ; i++ )
	{
		RotatePointAroundVector( start_points[i], normalized_direction, perpvec, (360.0/NUM_BEAM_SEGS)*i );
//		VectorAdd( start_points[i], origin, start_points[i] );
		VectorAdd( start_points[i], direction, end_points[i] );
	}

	R_Bind( tr.whiteImage );

	R_State( GLS_SRCBLEND_ONE | GLS_DSTBLEND_ONE );

	mbColor3f( 1, 0, 0 );

	mbBegin( MB_TRIANGLE_STRIP );
	for ( i = 0; i <= NUM_BEAM_SEGS; i++ ) {
		mbVertex3fv( start_points[ i % NUM_BEAM_SEGS] );
		mbVertex3fv( end_points[ i % NUM_BEAM_SEGS] );
	}
	mbEnd();
}

/*
==============
RB_SurfaceFaceVertexes

The face's vertexes in the tess from firstVertex.
==============
*/
static void RB_SurfaceFaceVertexes(const srfSurfaceFace_t *surf, int firstVertex) {
	const qboolean normals = RB_NeedsNormals();
	for (int i = 0; i < surf->numPoints; ++i) {
		const float *v = surf->points[i];
		const int dst = firstVertex + i;
		VectorCopy(v, tess.xyz[dst]);
		if (normals) {
			VectorCopy(surf->plane.normal, tess.normal[dst]);
		}
		memcpy(tess.texCoords[dst], v + 3, sizeof(tess.texCoords[dst]));
		if (tess.dlightMap) {
			tess.texCoords[dst][1][0] += surf->lightmapOffset[0];
			tess.texCoords[dst][1][1] += surf->lightmapOffset[1];
		}
		memcpy(tess.vertexColors[dst], v + 7, sizeof(tess.vertexColors[dst]));
	}
}

/*
==============
RB_StaticMaterialize

The CPU vertexes and indexes of the batch's surfaces left in the static vertex buffer after all.
==============
*/
void RB_StaticMaterialize( void ) {
	int firstVertex = 0;
	unsigned *indexes = tess.indexes;

	if (tess.numMeshSlices) {
		int slice = 0;
		for (int j = 0; j < tess.numStaticJobs; ++j) {
			staticJob_t *job = &tess.staticJobs[j];
			if (job->numIndexes > 0 && slice < tess.numMeshSlices) {
				tess.meshSlices[slice++].baseVertex = firstVertex;
			}
			RB_StaticMeshVertexes(job->surface, job->staticModel, firstVertex, job->numVertexes);
			firstVertex += job->numVertexes;
		}
		RB_MaterializeMeshIndexes();
		tess.numStaticJobs = 0;
		tess.numStaticVertexes = 0;
		return;
	}

	for (int j = 0; j < tess.numStaticJobs; ++j) {
		staticJob_t *job = &tess.staticJobs[j];
		if (!job->staticModel) {
			// Faces keep these immutable fields on the surface. Read them only on CPU fallback.
			const srfSurfaceFace_t *face = job->surface;
			job->staticBase = face->staticVertex;
			job->numVertexes = face->numPoints;
			job->numIndexes = face->numIndices;
		}
		if (tess.staticIndexes) {
			// The deferred first surface starts at CPU vertex zero.
			for (int i = 0; i < job->numIndexes; ++i) {
				indexes[i] = tess.staticIndexes[i];
			}
			tess.staticIndexes = NULL;
		} else {
			for (int i = 0; i < job->numIndexes; ++i) {
				indexes[i] = indexes[i] - job->staticBase + firstVertex;
			}
		}
		if (job->staticModel) {
			RB_StaticMeshVertexes(job->surface, job->staticModel, firstVertex, job->numVertexes);
		} else {
			RB_SurfaceFaceVertexes(job->surface, firstVertex);
		}
		firstVertex += job->numVertexes;
		indexes += job->numIndexes;
	}
	tess.numStaticJobs = 0;
	tess.numStaticVertexes = 0;
}

/*
==============
RB_FaceStatic

Whether the face's vertexes can stay in the static vertex buffer: only for the lightmapped iterator (it reads
nothing else of them), and only while the surfaces left there hold every vertex of the batch. Anything that
needs them on the CPU after all gets them from RB_StaticMaterialize.
==============
*/
static qboolean RB_FaceStatic(const srfSurfaceFace_t *surf) {
	if (surf->staticVertex < 0 || tess.numStaticJobs >= MAX_STATIC_JOBS || tess.numStaticVertexes != tess.numVertexes) {
		return qfalse;
	}
	// The shader and lightmap are constant across a batch.
	if (tess.numStaticJobs) {
		return !tess.staticJobs[0].staticModel;
	}
	return r_metalStaticWorld->integer && tr.world && tr.world->staticFaces > 0
		&& tess.currentStageIteratorFunc == RB_StageIteratorLightmappedMultitextureUnfogged && !tess.dlightMap
		&& (r_primitives->integer == 0 || r_primitives->integer == 2)
		&& !(r_developer->integer && (r_showtris->integer || r_shownormals->integer));
}

static inline void RB_FaceIndexesCopy(unsigned *restrict out, const unsigned *restrict indices, int count) {
#if defined(__aarch64__) || defined(__ARM_NEON)
	if (count == 6) {
		vst1q_u32(out, vld1q_u32(indices));
		vst1_u32(out + 4, vld1_u32(indices + 4));
		return;
	}
	if (__builtin_expect(count >= 4, 1)) {
		int i = 0;
		for (; i + 4 < count; i += 4) {
			vst1q_u32(out + i, vld1q_u32(indices + i));
		}
		// Unconditional overlapping 16B tail store (exact [count-4..count-1], zero OOB, zero tail branches)
		vst1q_u32(out + count - 4, vld1q_u32(indices + count - 4));
		return;
	}
#endif
	for (int i = 0; i < count; ++i) {
		out[i] = indices[i];
	}
}

static inline void RB_FaceIndexes(unsigned *restrict out, const unsigned *restrict indices, int count, unsigned base) {
#if defined(__aarch64__) || defined(__ARM_NEON)
	const uint32x4_t vbase = vdupq_n_u32(base);
	if (count == 6) {
		vst1q_u32(out, vaddq_u32(vld1q_u32(indices), vbase));
		vst1_u32(out + 4, vadd_u32(vld1_u32(indices + 4), vget_low_u32(vbase)));
		return;
	}
	if (__builtin_expect(count >= 4, 1)) {
		int i = 0;
		for (; i + 4 < count; i += 4) {
			vst1q_u32(out + i, vaddq_u32(vld1q_u32(indices + i), vbase));
		}
		vst1q_u32(out + count - 4, vaddq_u32(vld1q_u32(indices + count - 4), vbase));
		return;
	}
#endif
	for (int i = 0; i < count; ++i) {
		out[i] = indices[i] + base;
	}
}

void RB_SurfaceFace(srfSurfaceFace_t *surf) {
	const int numPoints = surf->numPoints;
	const int numIndices = surf->numIndices;
	RB_CHECKOVERFLOW(numPoints, numIndices);
	RB_AddSurfaceLights(surf->dlightBits);

	unsigned *out = tess.indexes + tess.numIndexes;
	if (RB_FaceStatic(surf)) {
		staticJob_t *job = &tess.staticJobs[tess.numStaticJobs++];
		job->surface = surf;
		job->staticModel = NULL;
		tess.numStaticVertexes += numPoints;
		if (__builtin_expect(surf->ofsStaticIndices > 0, 1)) {
			const unsigned *staticIndices = (const unsigned *)((const byte *)surf + surf->ofsStaticIndices);
			RB_FaceIndexesCopy(out, staticIndices, numIndices);
		} else {
			const unsigned *indices = (const unsigned *)((const byte *)surf + surf->ofsIndices);
			RB_FaceIndexes(out, indices, numIndices, (unsigned)surf->staticVertex);
		}
	} else {
		const unsigned base = (unsigned)tess.numVertexes;
		RB_SurfaceFaceVertexes(surf, (int)base);
		const unsigned *indices = (const unsigned *)((const byte *)surf + surf->ofsIndices);
		RB_FaceIndexes(out, indices, numIndices, base);
	}
	tess.numIndexes += numIndices;
	tess.numVertexes += numPoints;
}

static float	LodErrorForVolume( vec3_t local, float radius ) {
	vec3_t		world;
	float		d;

	// never let it go negative
	if ( r_lodCurveError->value < 0 ) {
		return 0;
	}

	world[0] = local[0] * backEnd.ori.axis[0][0] + local[1] * backEnd.ori.axis[1][0] + 
		local[2] * backEnd.ori.axis[2][0] + backEnd.ori.origin[0];
	world[1] = local[0] * backEnd.ori.axis[0][1] + local[1] * backEnd.ori.axis[1][1] + 
		local[2] * backEnd.ori.axis[2][1] + backEnd.ori.origin[1];
	world[2] = local[0] * backEnd.ori.axis[0][2] + local[1] * backEnd.ori.axis[1][2] + 
		local[2] * backEnd.ori.axis[2][2] + backEnd.ori.origin[2];

	VectorSubtract( world, backEnd.viewParms.ori.origin, world );
	d = DotProduct( world, backEnd.viewParms.ori.axis[0] );

	if ( d < 0 ) {
		d = -d;
	}
	d -= radius;
	if ( d < 1 ) {
		d = 1;
	}

	return r_lodCurveError->value / d;
}

/*
=============
RB_SurfaceGrid

Just copy the grid of points and triangulate
=============
*/
void RB_SurfaceGrid(srfGridMesh_t *cv) {
	int i;
	int widthTable[MAX_GRID_SIZE], heightTable[MAX_GRID_SIZE];
	int lodWidth, lodHeight;
	float lodError;

	// determine the allowable discrepance
	lodError = LodErrorForVolume( cv->lodOrigin, cv->lodRadius );

	// determine which rows and columns of the subdivision
	// we are actually going to use
	widthTable[0] = 0;
	lodWidth = 1;
	for ( i = 1 ; i < cv->width-1 ; i++ ) {
		if ( cv->widthLodError[i] <= lodError ) {
			widthTable[lodWidth] = i;
			lodWidth++;
		}
	}
	widthTable[lodWidth] = cv->width-1;
	lodWidth++;

	heightTable[0] = 0;
	lodHeight = 1;
	for ( i = 1 ; i < cv->height-1 ; i++ ) {
		if ( cv->heightLodError[i] <= lodError ) {
			heightTable[lodHeight] = i;
			lodHeight++;
		}
	}
	heightTable[lodHeight] = cv->height-1;
	lodHeight++;


	// A strip needs two vertex rows and six indices per quad. Keep the final
	// slot of each array free for the overflow checks in RB_EndSurface.
	const int stripIndexes = 6 * (lodWidth - 1);
	const qboolean normals = RB_NeedsNormals();
	for (int used = 0; used < lodHeight - 1; ) {
		const int vrows = (SHADER_MAX_VERTEXES - 1 - tess.numVertexes) / lodWidth;
		const int strips = (SHADER_MAX_INDEXES - 1 - tess.numIndexes) / stripIndexes;
		if (vrows < 2 || strips < 1) {
			RB_EndSurface();
			RB_BeginSurface(tess.shader);
			continue;
		}

		int rows = lodHeight - used;
		if (rows > vrows) rows = vrows;
		if (rows > strips + 1) rows = strips + 1;
		RB_AddSurfaceLights(cv->dlightBits);
		const float *offset = tess.dlightMap ? cv->lightmapOffset : NULL;
		const int base = tess.numVertexes;
		for (int row = 0; row < rows; ++row) {
			const drawVert_t *src = cv->verts + heightTable[used + row] * cv->width;
			for (int col = 0; col < lodWidth; ++col) {
				RB_CopyDrawVertex(base + row * lodWidth + col, &src[widthTable[col]], normals, offset);
			}
		}

		tess.numVertexes += rows * lodWidth;

		glIndex_t *out = tess.indexes + tess.numIndexes;
		for (int row = 0; row < rows - 1; ++row) {
			for (int col = 0; col < lodWidth - 1; ++col) {
				const int a = base + row * lodWidth + col;
				const int b = a + lodWidth;
				out[0] = a;     out[1] = b; out[2] = a + 1;
				out[3] = a + 1; out[4] = b; out[5] = b + 1;
				out += 6;
			}
		}
		tess.numIndexes += (rows - 1) * stripIndexes;
		used += rows - 1;
	}
}

/*
===========================================================================

NULL MODEL

===========================================================================
*/

/*
===================
RB_SurfaceAxis

Draws x/y/z lines from the origin for orientation debugging
===================
*/
void RB_SurfaceAxis( void ) {
	R_Bind( tr.whiteImage );
	mbBegin( MB_LINES );
	mbColor3f( 1,0,0 );
	mbVertex3f( 0,0,0 );
	mbVertex3f( 16,0,0 );
	mbColor3f( 0,1,0 );
	mbVertex3f( 0,0,0 );
	mbVertex3f( 0,16,0 );
	mbColor3f( 0,0,1 );
	mbVertex3f( 0,0,0 );
	mbVertex3f( 0,0,16 );
	mbEnd();
}

//===========================================================================

/*
====================
RB_SurfaceEntity

Entities that have a single procedurally generated surface
====================
*/
void RB_SurfaceEntity( surfaceType_t *surfType ) {
	switch( backEnd.currentEntity->e.reType ) {
	case RT_SPRITE:
		RB_SurfaceSprite();
		break;
	case RT_BEAM:
		RB_SurfaceBeam();
		break;
	default:
		RB_SurfaceAxis();
		break;
	}
	return;
}

void RB_SurfaceBad( surfaceType_t *surfType ) {
	ri.Printf( PRINT_ALL, "Bad surface tesselated.\n" );
}

void RB_SurfaceDisplayList( srfDisplayList_t *surf ) {
	// all apropriate state must be set in RB_BeginSurface
	// this isn't implemented yet... (GL1 called glCallList; display lists don't exist in Metal)
}

void RB_SurfaceSkip( void *surf ) {
}

// Store vertex IDs followed by patch-local indices. Splits and merges invalidate
// the order, but height morphing and dynamic lighting still use live vertex data.
static const terraInt *RB_TerrainOrder(srfTerrain_t *p) {
	static terraInt orders[65536];
	static uint64_t tail = ARRAY_LEN(orders);

	// Absolute offsets let old entries expire as the ring wraps. Keep each
	// order contiguous, including room for triangles skipped by the draw mask.
	if (p->orderStart && tail - p->orderStart <= ARRAY_LEN(orders)) {
		return orders + p->orderStart % ARRAY_LEN(orders);
	}

	const int size = p->nVerts + 3 * p->nTris;
	const int remaining = ARRAY_LEN(orders) - tail % ARRAY_LEN(orders);
	if (size > remaining) {
		tail += remaining;
	}

	terraInt *order = orders + tail % ARRAY_LEN(orders);
	p->orderStart = tail;
	tail += size;

	int n = 0;
	for (int i = p->iVertHead; i; i = g_pVert[i].iNext) {
		g_pVert[i].iVertArray = n;
		order[n++] = i;
	}
	assert(n == p->nVerts);
	for (int i = p->iTriHead; i; i = g_pTris[i].iNext) {
		const terraTri_t *tri = &g_pTris[i];
		if (tri->byConstChecks & 4) {
			for (int j = 0; j < 3; j++) {
				order[n++] = g_pVert[tri->iPt[j]].iVertArray;
			}
		}
	}
	assert(n <= size);
	p->orderIndexes = n - p->nVerts;
	return order;
}

void RB_DrawTerrainTris(srfTerrain_t *p) {
	RB_CHECKOVERFLOW(p->nVerts, p->nTris * 3);

	const terraInt *order = RB_TerrainOrder(p);
	const int base = tess.numVertexes;
	const int dlightBits = p->dlightBits;
	const int dlightMap = p->dlightMap;
	const float lmScale = dlightMap ? (1.0 / LIGHTMAP_SIZE) / p->lmapStep : 0;
	tess.dlightBits |= dlightBits;

	for (int i = 0; i < p->nVerts; i++) {
		const terrainVert_t *v = &g_pVert[order[i]];
		const int dst = base + i;
		VectorCopy(v->xyz, tess.xyz[dst]);
		VectorSet(tess.normal[dst], 0, 0, 1);
		memset(tess.vertexColors[dst], 255, sizeof(tess.vertexColors[dst]));
		if (dlightMap) {
			VectorCopy2D(v->texCoords[0], tess.texCoords[dst][0]);
			tess.texCoords[dst][1][0] = v->xyz[0] * lmScale + p->lmapX;
			tess.texCoords[dst][1][1] = v->xyz[1] * lmScale + p->lmapY;
		} else {
			memcpy(tess.texCoords[dst], v->texCoords, sizeof(v->texCoords));
		}
	}
	tess.numVertexes += p->nVerts;

	const terraInt *restrict indexes = order + p->nVerts;
	glIndex_t *out = tess.indexes + tess.numIndexes;
	for (int i = 0; i < p->orderIndexes; i++) {
		out[i] = base + indexes[i];
	}
	tess.numIndexes += p->orderIndexes;
}

void (*rb_surfaceTable[SF_NUM_SURFACE_TYPES])( void *) = {
	(void(*)(void*))RB_SurfaceBad,			// SF_BAD, 
	(void(*)(void*))RB_SurfaceSkip,			// SF_SKIP, 
	(void(*)(void*))RB_SurfaceFace,			// SF_FACE,
    (void(*)(void*))RB_SurfaceGrid,			// SF_GRID,
    (void(*)(void*))RB_SurfacePolychain,	// SF_POLY,
	(void(*)(void*))RB_SurfaceMarkFragment, // SF_MARK_FRAG
    RB_SurfaceSkip,                         // SF_FLARE (legacy BSP surface, never drawn)
    (void(*)(void*))RB_SurfaceEntity,		// SF_ENTITY
    (void(*)(void*))RB_SurfaceDisplayList,	// SF_DISPLAY_LIST
	(void(*)(void*))RB_SkelMesh,			// SF_TIKI_SKEL
	(void(*)(void*))RB_StaticMesh,			// SF_TIKI_STATIC
	(void(*)(void*))RB_DrawSwipeSurface,	// SF_SWIPE
	(void(*)(void*))RB_DrawSprite,			// SF_SPRITE
	(void(*)(void*))RB_DrawTerrainTris,		// SF_TERRAIN_PATCH
	(void(*)(void*))RB_SurfaceTriangles,	// SF_TRIANGLES,
};
