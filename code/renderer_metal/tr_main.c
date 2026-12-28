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
// tr_main.c -- main control flow for each frame

#include "tr_local.h"
#include "../corepp/tiki.h"

#if defined(__aarch64__) || defined(__ARM_NEON)
#include <arm_neon.h>
#endif

trGlobals_t		tr;

static float	s_flipMatrix[16] = {
	// convert from our coordinate system (looking down X)
	// to the eye coordinate system (looking down -Z)
	0, 0, -1, 0,
	-1, 0, 0, 0,
	0, 1, 0, 0,
	0, 0, 0, 1
};


refimport_t	ri;

// entities that will have procedurally generated surfaces will just
// point at this for their sorting surface
surfaceType_t	entitySurface = SF_ENTITY;

/*
=================
R_CullLocalBox

Returns CULL_IN, CULL_CLIP, or CULL_OUT
=================
*/
int R_CullLocalBox(vec3_t bounds[2]) {
	if ( r_nocull->integer ) {
		return CULL_CLIP;
	}

#if defined(__aarch64__) || defined(__ARM_NEON)
	{
		const frustumSoA_t *f = &tr.viewParms.frustumSoA;
		const float32x4_t nx = vld1q_f32(f->nx);
		const float32x4_t ny = vld1q_f32(f->ny);
		const float32x4_t nz = vld1q_f32(f->nz);
		const float32x4_t nd = vld1q_f32(f->nd);
		const float32x4_t vZero = vdupq_n_f32(0.0f);
		const float32x4_t vEpsF = vdupq_n_f32(1e-5f);

		const float cx = (bounds[0][0] + bounds[1][0]) * 0.5f;
		const float cy = (bounds[0][1] + bounds[1][1]) * 0.5f;
		const float cz = (bounds[0][2] + bounds[1][2]) * 0.5f;
		const float ex = fabsf((bounds[1][0] - bounds[0][0]) * 0.5f);
		const float ey = fabsf((bounds[1][1] - bounds[0][1]) * 0.5f);
		const float ez = fabsf((bounds[1][2] - bounds[0][2]) * 0.5f);

		const float wcx = tr.ori.origin[0] + cx * tr.ori.axis[0][0] + cy * tr.ori.axis[1][0] + cz * tr.ori.axis[2][0];
		const float wcy = tr.ori.origin[1] + cx * tr.ori.axis[0][1] + cy * tr.ori.axis[1][1] + cz * tr.ori.axis[2][1];
		const float wcz = tr.ori.origin[2] + cx * tr.ori.axis[0][2] + cy * tr.ori.axis[1][2] + cz * tr.ori.axis[2][2];

		const float32x4_t dc = vsubq_f32(vfmaq_n_f32(vfmaq_n_f32(vmulq_n_f32(nx, wcx), ny, wcy), nz, wcz), nd);
		const float32x4_t d0 = vabsq_f32(vfmaq_n_f32(vfmaq_n_f32(vmulq_n_f32(nx, tr.ori.axis[0][0]), ny, tr.ori.axis[0][1]), nz, tr.ori.axis[0][2]));
		const float32x4_t d1 = vabsq_f32(vfmaq_n_f32(vfmaq_n_f32(vmulq_n_f32(nx, tr.ori.axis[1][0]), ny, tr.ori.axis[1][1]), nz, tr.ori.axis[1][2]));
		const float32x4_t d2 = vabsq_f32(vfmaq_n_f32(vfmaq_n_f32(vmulq_n_f32(nx, tr.ori.axis[2][0]), ny, tr.ori.axis[2][1]), nz, tr.ori.axis[2][2]));
		const float32x4_t r  = vfmaq_n_f32(vfmaq_n_f32(vmulq_n_f32(d0, ex), d1, ey), d2, ez);
		const float32x4_t rEps = vfmaq_f32(r, r, vEpsF);

		if ( vmaxvq_u32(vcleq_f32(vaddq_f32(dc, rEps), vZero)) != 0 ) {
			return CULL_OUT;
		}
		int anyBack = (vminvq_u32(vcgtq_f32(vsubq_f32(dc, rEps), vZero)) == 0);

		if ( tr.viewParms.fog.extrafrustums > 0 ) {
			const cplane_t *frust = &tr.viewParms.frustum[4];
			const float dc4 = wcx * frust->normal[0] + wcy * frust->normal[1] + wcz * frust->normal[2] - frust->dist;
			const float r4 =
				fabsf(DotProduct(tr.ori.axis[0], frust->normal)) * ex +
				fabsf(DotProduct(tr.ori.axis[1], frust->normal)) * ey +
				fabsf(DotProduct(tr.ori.axis[2], frust->normal)) * ez;
			const float r4Eps = r4 + r4 * 1e-5f;
			if ( dc4 + r4Eps <= 0.0f ) {
				return CULL_OUT;
			}
			if ( dc4 - r4Eps <= 0.0f ) {
				anyBack = 1;
			}
		}

		return anyBack ? CULL_CLIP : CULL_IN;
	}
#else
	{
		int		i, j;
		vec3_t	transformed[8];
		vec3_t	v;
		cplane_t	*frust;
		int			anyBack;
		int			front, back;

		// transform into world space
		for (i = 0 ; i < 8 ; i++) {
			v[0] = bounds[i&1][0];
			v[1] = bounds[(i>>1)&1][1];
			v[2] = bounds[(i>>2)&1][2];

			VectorCopy( tr.ori.origin, transformed[i] );
			VectorMA( transformed[i], v[0], tr.ori.axis[0], transformed[i] );
			VectorMA( transformed[i], v[1], tr.ori.axis[1], transformed[i] );
			VectorMA( transformed[i], v[2], tr.ori.axis[2], transformed[i] );
		}

		// check against frustum planes
		anyBack = 0;
		for (i = 0 ; i < tr.viewParms.fog.extrafrustums + 4 ; i++) {
			frust = &tr.viewParms.frustum[i];

			front = back = 0;
			for (j = 0 ; j < 8 ; j++) {
				const float dist = DotProduct(transformed[j], frust->normal);
				if ( dist > frust->dist ) {
					front = 1;
					if ( back ) {
						break;		// a point is in front
					}
				} else {
					back = 1;
				}
			}
			if ( !front ) {
				// all points were behind one of the planes
				return CULL_OUT;
			}
			anyBack |= back;
		}

		if ( !anyBack ) {
			return CULL_IN;		// completely inside frustum
		}

		return CULL_CLIP;		// partially clipped
	}
#endif
}

/*
** R_CullLocalPointAndRadius
*/
int R_CullLocalPointAndRadius( vec3_t pt, float radius )
{
	vec3_t transformed;

	R_LocalPointToWorld( pt, transformed );

	return R_CullPointAndRadius( transformed, radius );
}

/*
** R_CullPointAndRadius
*/
int R_CullPointAndRadius( vec3_t pt, float radius )
{
	if ( r_nocull->integer ) {
		return CULL_CLIP;
	}

#if defined(__aarch64__) || defined(__ARM_NEON)
	{
		const frustumSoA_t *f = &tr.viewParms.frustumSoA;
		const float32x4_t nx = vld1q_f32(f->nx);
		const float32x4_t ny = vld1q_f32(f->ny);
		const float32x4_t nz = vld1q_f32(f->nz);
		const float32x4_t nd = vld1q_f32(f->nd);

		// Exact left-product FMA order matching DotProduct(pt, frust->normal) - frust->dist
		const float32x4_t dist = vsubq_f32(
			vfmaq_n_f32(vfmaq_n_f32(vmulq_n_f32(ny, pt[1]), nx, pt[0]), nz, pt[2]),
			nd
		);
		float minD = vminvq_f32(dist);
		if ( tr.viewParms.fog.extrafrustums > 0 ) {
			const cplane_t *frust = &tr.viewParms.frustum[4];
			float d4 = DotProduct( pt, frust->normal ) - frust->dist;
			if ( d4 < minD ) {
				minD = d4;
			}
		}
		if ( minD < -radius ) {
			return CULL_OUT;
		}
		if ( minD <= radius ) {
			return CULL_CLIP;
		}
		return CULL_IN;
	}
#else
	{
		int		i;
		float	dist;
		cplane_t	*frust;
		qboolean mightBeClipped = qfalse;

		// check against frustum planes
		for (i = 0 ; i < tr.viewParms.fog.extrafrustums + 4; i++)
		{
			frust = &tr.viewParms.frustum[i];

			dist = DotProduct( pt, frust->normal) - frust->dist;
			if ( dist < -radius )
			{
				return CULL_OUT;
			}
			else if ( dist <= radius ) 
			{
				mightBeClipped = qtrue;
			}
		}

		if ( mightBeClipped )
		{
			return CULL_CLIP;
		}

		return CULL_IN;		// completely inside frustum
	}
#endif
}

int R_DistanceCullLocalPointAndRadius(float fDist, const vec3_t pt, float radius) {
	vec3_t transformed;

	R_LocalPointToWorld(pt, transformed);

	return R_DistanceCullPointAndRadius(fDist, transformed, radius);
}

int R_DistanceCullPointAndRadius(float fDist, const vec3_t pt, float radius) {
	if (!r_nocull->integer)
	{
		vec3_t vDelta;
		float fLengthSquared;
		float fTotalDistSquared;

		VectorSubtract(pt, tr.viewParms.ori.origin, vDelta);
		fLengthSquared = VectorLengthSquared(vDelta);
		fTotalDistSquared = Square(fDist + radius);

		if (Square(fDist + radius) < Square(vDelta[2]) + fLengthSquared) {
			return CULL_OUT;
		} else if (Square(fDist - radius) > Square(vDelta[2]) + fLengthSquared) {
			return CULL_IN;
		}
	}

	return CULL_CLIP;
}

/*
=================
R_LocalNormalToWorld

=================
*/
void R_LocalNormalToWorld (const vec3_t local, vec3_t world) {
	world[0] = local[0] * tr.ori.axis[0][0] + local[1] * tr.ori.axis[1][0] + local[2] * tr.ori.axis[2][0];
	world[1] = local[0] * tr.ori.axis[0][1] + local[1] * tr.ori.axis[1][1] + local[2] * tr.ori.axis[2][1];
	world[2] = local[0] * tr.ori.axis[0][2] + local[1] * tr.ori.axis[1][2] + local[2] * tr.ori.axis[2][2];
}

/*
=================
R_LocalPointToWorld

=================
*/
void R_LocalPointToWorld (const vec3_t local, vec3_t world) {
	world[0] = local[0] * tr.ori.axis[0][0] + local[1] * tr.ori.axis[1][0] + local[2] * tr.ori.axis[2][0] + tr.ori.origin[0];
	world[1] = local[0] * tr.ori.axis[0][1] + local[1] * tr.ori.axis[1][1] + local[2] * tr.ori.axis[2][1] + tr.ori.origin[1];
	world[2] = local[0] * tr.ori.axis[0][2] + local[1] * tr.ori.axis[1][2] + local[2] * tr.ori.axis[2][2] + tr.ori.origin[2];
}

/*
=================
R_WorldToLocal

=================
*/
void R_WorldToLocal (vec3_t world, vec3_t local) {
	local[0] = DotProduct(world, tr.ori.axis[0]);
	local[1] = DotProduct(world, tr.ori.axis[1]);
	local[2] = DotProduct(world, tr.ori.axis[2]);
}

/*
==========================
R_TransformModelToClip

==========================
*/
void R_TransformModelToClip( const vec3_t src, const float *modelMatrix, const float *projectionMatrix,
							vec4_t eye, vec4_t dst ) {
	int i;

	for ( i = 0 ; i < 4 ; i++ ) {
		eye[i] = 
			src[0] * modelMatrix[ i + 0 * 4 ] +
			src[1] * modelMatrix[ i + 1 * 4 ] +
			src[2] * modelMatrix[ i + 2 * 4 ] +
			1 * modelMatrix[ i + 3 * 4 ];
	}

	for ( i = 0 ; i < 4 ; i++ ) {
		dst[i] = 
			eye[0] * projectionMatrix[ i + 0 * 4 ] +
			eye[1] * projectionMatrix[ i + 1 * 4 ] +
			eye[2] * projectionMatrix[ i + 2 * 4 ] +
			eye[3] * projectionMatrix[ i + 3 * 4 ];
	}
}

/*
==========================
R_TransformClipToWindow

==========================
*/
void R_TransformClipToWindow( const vec4_t clip, const viewParms_t *view, vec4_t normalized, vec4_t window ) {
	normalized[0] = clip[0] / clip[3];
	normalized[1] = clip[1] / clip[3];
	normalized[2] = ( clip[2] + clip[3] ) / ( 2 * clip[3] );

	window[0] = 0.5f * ( 1.0f + normalized[0] ) * view->viewportWidth;
	window[1] = 0.5f * ( 1.0f + normalized[1] ) * view->viewportHeight;
	window[2] = normalized[2];

	window[0] = (int) ( window[0] + 0.5 );
	window[1] = (int) ( window[1] + 0.5 );
}


/*
==========================
myGlMultMatrix

==========================
*/
void myGlMultMatrix( const float *a, const float *b, float *out ) {
#if defined(__aarch64__) || defined(__ARM_NEON)
	float32x4_t b0 = vld1q_f32(b + 0);
	float32x4_t b1 = vld1q_f32(b + 4);
	float32x4_t b2 = vld1q_f32(b + 8);
	float32x4_t b3 = vld1q_f32(b + 12);

	float32x4_t a0 = vld1q_f32(a + 0);
	float32x4_t a1 = vld1q_f32(a + 4);
	float32x4_t a2 = vld1q_f32(a + 8);
	float32x4_t a3 = vld1q_f32(a + 12);

	float32x4_t r0 = vfmaq_laneq_f32(vfmaq_laneq_f32(vfmaq_laneq_f32(vmulq_laneq_f32(b0, a0, 0), b1, a0, 1), b2, a0, 2), b3, a0, 3);
	float32x4_t r1 = vfmaq_laneq_f32(vfmaq_laneq_f32(vfmaq_laneq_f32(vmulq_laneq_f32(b0, a1, 0), b1, a1, 1), b2, a1, 2), b3, a1, 3);
	float32x4_t r2 = vfmaq_laneq_f32(vfmaq_laneq_f32(vfmaq_laneq_f32(vmulq_laneq_f32(b0, a2, 0), b1, a2, 1), b2, a2, 2), b3, a2, 3);
	float32x4_t r3 = vfmaq_laneq_f32(vfmaq_laneq_f32(vfmaq_laneq_f32(vmulq_laneq_f32(b0, a3, 0), b1, a3, 1), b2, a3, 2), b3, a3, 3);

	vst1q_f32(out + 0, r0);
	vst1q_f32(out + 4, r1);
	vst1q_f32(out + 8, r2);
	vst1q_f32(out + 12, r3);
#else
	int		i, j;

	for ( i = 0 ; i < 4 ; i++ ) {
		for ( j = 0 ; j < 4 ; j++ ) {
			out[ i * 4 + j ] =
				a [ i * 4 + 0 ] * b [ 0 * 4 + j ]
				+ a [ i * 4 + 1 ] * b [ 1 * 4 + j ]
				+ a [ i * 4 + 2 ] * b [ 2 * 4 + j ]
				+ a [ i * 4 + 3 ] * b [ 3 * 4 + j ];
		}
	}
#endif
}

void R_AdjustVisBoundsForSprite(refSprite_t* ent, viewParms_t* viewParms, orientationr_t* or )
{
	if (tr.viewParms.visBounds[0][0] > ent->origin[0] - ent->scale) {
		tr.viewParms.visBounds[0][0] = ent->origin[0] - ent->scale;
    }
    if (tr.viewParms.visBounds[0][1] > ent->origin[1] - ent->scale) {
        tr.viewParms.visBounds[0][1] = ent->origin[1] - ent->scale;
    }
    if (tr.viewParms.visBounds[0][2] > ent->origin[2] - ent->scale) {
        tr.viewParms.visBounds[0][2] = ent->origin[2] - ent->scale;
    }

	if (tr.viewParms.visBounds[1][0] < ent->origin[0] + ent->scale) {
        tr.viewParms.visBounds[1][0] = ent->origin[0] + ent->scale;
    }
    if (tr.viewParms.visBounds[1][1] < ent->origin[1] + ent->scale) {
        tr.viewParms.visBounds[1][1] = ent->origin[1] + ent->scale;
    }
    if (tr.viewParms.visBounds[1][2] < ent->origin[2] + ent->scale) {
        tr.viewParms.visBounds[1][2] = ent->origin[2] + ent->scale;
    }
}

/*
=================
R_RotateForEntity

Generates an orientation for an entity and viewParms
Does NOT produce any GL calls
Called by both the front end and the back end
=================
*/
void R_RotateForEntity( const trRefEntity_t *ent, const viewParms_t *viewParms,
					   orientationr_t *ori ) {
	float	glMatrix[16];
	vec3_t	delta;
	float	axisLength;

	if ( ent->e.reType != RT_MODEL ) {
		*ori = viewParms->world;
		return;
	}

	VectorCopy( ent->e.origin, ori->origin );

	VectorCopy( ent->e.axis[0], ori->axis[0] );
	VectorCopy( ent->e.axis[1], ori->axis[1] );
	VectorCopy( ent->e.axis[2], ori->axis[2] );

	glMatrix[0] = ori->axis[0][0];
	glMatrix[4] = ori->axis[1][0];
	glMatrix[8] = ori->axis[2][0];
	glMatrix[12] = ori->origin[0];

	glMatrix[1] = ori->axis[0][1];
	glMatrix[5] = ori->axis[1][1];
	glMatrix[9] = ori->axis[2][1];
	glMatrix[13] = ori->origin[1];

	glMatrix[2] = ori->axis[0][2];
	glMatrix[6] = ori->axis[1][2];
	glMatrix[10] = ori->axis[2][2];
	glMatrix[14] = ori->origin[2];

	glMatrix[3] = 0;
	glMatrix[7] = 0;
	glMatrix[11] = 0;
	glMatrix[15] = 1;

	myGlMultMatrix( glMatrix, viewParms->world.modelMatrix, ori->modelMatrix );

	// calculate the viewer origin in the model's space
	// needed for fog, specular, and environment mapping
	VectorSubtract( viewParms->ori.origin, ori->origin, delta );

	// compensate for scale in the axes if necessary
	if ( ent->e.nonNormalizedAxes ) {
		axisLength = VectorLength( ent->e.axis[0] );
		if ( !axisLength ) {
			axisLength = 0;
		} else {
			axisLength = 1.0f / axisLength;
		}
	} else {
		axisLength = 1.0f;
	}

	ori->viewOrigin[0] = DotProduct( delta, ori->axis[0] ) * axisLength;
	ori->viewOrigin[1] = DotProduct( delta, ori->axis[1] ) * axisLength;
	ori->viewOrigin[2] = DotProduct( delta, ori->axis[2] ) * axisLength;
}

/*
=================
R_RotateForStaticModel

Generates an orientation for a static model and viewParms
=================
*/
void R_RotateForStaticModel( cStaticModelUnpacked_t *SM, const viewParms_t *viewParms,
					   orientationr_t *ori ) {
	float	glMatrix[16];
	vec3_t	delta;
	float	tiki_scale;

	tiki_scale = SM->tiki->load_scale * SM->scale;

	VectorCopy( SM->origin, ori->origin );

	VectorCopy( SM->axis[0], ori->axis[0] );
	VectorCopy( SM->axis[1], ori->axis[1] );
	VectorCopy( SM->axis[2], ori->axis[2] );

	glMatrix[0]  = ori->axis[0][0] * tiki_scale;
	glMatrix[4]  = ori->axis[1][0] * tiki_scale;
	glMatrix[8]  = ori->axis[2][0] * tiki_scale;
	glMatrix[12] = ori->origin[0];

	glMatrix[1]  = ori->axis[0][1] * tiki_scale;
	glMatrix[5]  = ori->axis[1][1] * tiki_scale;
	glMatrix[9]  = ori->axis[2][1] * tiki_scale;
	glMatrix[13] = ori->origin[1];

	glMatrix[2]  = ori->axis[0][2] * tiki_scale;
	glMatrix[6]  = ori->axis[1][2] * tiki_scale;
	glMatrix[10] = ori->axis[2][2] * tiki_scale;
	glMatrix[14] = ori->origin[2];

	glMatrix[3]  = 0;
	glMatrix[7]  = 0;
	glMatrix[11] = 0;
	glMatrix[15] = 1;

	myGlMultMatrix( glMatrix, viewParms->world.modelMatrix, ori->modelMatrix );

	// calculate the viewer origin in the model's space
	// needed for fog, specular, and environment mapping
	VectorSubtract( viewParms->ori.origin, ori->origin, delta );

	ori->viewOrigin[0] = DotProduct( delta, ori->axis[0] );
	ori->viewOrigin[1] = DotProduct( delta, ori->axis[1] );
	ori->viewOrigin[2] = DotProduct( delta, ori->axis[2] );
}

/*
=================
R_RotateForViewer

Sets up the modelview matrix for a given viewParm
=================
*/
void R_RotateForViewer (void) 
{
	float	viewerMatrix[16];
	vec3_t	origin;

	Com_Memset (&tr.ori, 0, sizeof(tr.ori));
	tr.ori.axis[0][0] = 1;
	tr.ori.axis[1][1] = 1;
	tr.ori.axis[2][2] = 1;
	VectorCopy (tr.viewParms.ori.origin, tr.ori.viewOrigin);

	// transform by the camera placement
	VectorCopy( tr.viewParms.ori.origin, origin );

	viewerMatrix[0] = tr.viewParms.ori.axis[0][0];
	viewerMatrix[4] = tr.viewParms.ori.axis[0][1];
	viewerMatrix[8] = tr.viewParms.ori.axis[0][2];
	viewerMatrix[12] = -origin[0] * viewerMatrix[0] + -origin[1] * viewerMatrix[4] + -origin[2] * viewerMatrix[8];

	viewerMatrix[1] = tr.viewParms.ori.axis[1][0];
	viewerMatrix[5] = tr.viewParms.ori.axis[1][1];
	viewerMatrix[9] = tr.viewParms.ori.axis[1][2];
	viewerMatrix[13] = -origin[0] * viewerMatrix[1] + -origin[1] * viewerMatrix[5] + -origin[2] * viewerMatrix[9];

	viewerMatrix[2] = tr.viewParms.ori.axis[2][0];
	viewerMatrix[6] = tr.viewParms.ori.axis[2][1];
	viewerMatrix[10] = tr.viewParms.ori.axis[2][2];
	viewerMatrix[14] = -origin[0] * viewerMatrix[2] + -origin[1] * viewerMatrix[6] + -origin[2] * viewerMatrix[10];

	viewerMatrix[3] = 0;
	viewerMatrix[7] = 0;
	viewerMatrix[11] = 0;
	viewerMatrix[15] = 1;

	// convert from our coordinate system (looking down X)
	// to the eye coordinate system (looking down -Z)
	myGlMultMatrix( viewerMatrix, s_flipMatrix, tr.ori.modelMatrix );

	tr.viewParms.world = tr.ori;

}

/*
** SetFarClip
*/
static void SetFarClip( void )
{
	float	farthestCornerDistance = 0;
	int		i;

	// if not rendering the world (icons, menus, etc)
	// set a 2k far clip plane
	if ( tr.refdef.rdflags & RDF_NOWORLDMODEL ) {
		tr.viewParms.zFar = 2048;
		return;
	}

	//
	// set far clipping planes dynamically
	//
	farthestCornerDistance = 0;
	for ( i = 0; i < 8; i++ )
	{
		vec3_t v;
		vec3_t vecTo;
		float distance;

		if ( i & 1 )
		{
			v[0] = tr.viewParms.visBounds[0][0];
		}
		else
		{
			v[0] = tr.viewParms.visBounds[1][0];
		}

		if ( i & 2 )
		{
			v[1] = tr.viewParms.visBounds[0][1];
		}
		else
		{
			v[1] = tr.viewParms.visBounds[1][1];
		}

		if ( i & 4 )
		{
			v[2] = tr.viewParms.visBounds[0][2];
		}
		else
		{
			v[2] = tr.viewParms.visBounds[1][2];
		}

		VectorSubtract( v, tr.viewParms.ori.origin, vecTo );

		distance = vecTo[0] * vecTo[0] + vecTo[1] * vecTo[1] + vecTo[2] * vecTo[2];

		if ( distance > farthestCornerDistance )
		{
			farthestCornerDistance = distance;
		}
	}
	tr.viewParms.zFar = sqrt( farthestCornerDistance );
}


/*
===============
R_PerspectiveMatrix

A projection matrix of fields of view fovX x fovY (degrees)
===============
*/
static void R_PerspectiveMatrix( float fovX, float fovY, float zNear, float zFar, float *m ) {
	float	xmin, xmax, ymin, ymax;
	float	width, height, depth;

	ymax = zNear * tan( fovY * M_PI / 360.0f );
	ymin = -ymax;

	xmax = zNear * tan( fovX * M_PI / 360.0f );
	xmin = -xmax;

	width = xmax - xmin;
	height = ymax - ymin;
	depth = zFar - zNear;

	m[0] = 2 * zNear / width;
	m[4] = 0;
	m[8] = ( xmax + xmin ) / width;	// normally 0
	m[12] = 0;

	m[1] = 0;
	m[5] = 2 * zNear / height;
	m[9] = ( ymax + ymin ) / height;	// normally 0
	m[13] = 0;

	m[2] = 0;
	m[6] = 0;
	m[10] = -( zFar + zNear ) / depth;
	m[14] = -2 * zFar * zNear / depth;

	m[3] = 0;
	m[7] = 0;
	m[11] = -1;
	m[15] = 0;
}

/*
===============
R_SetupProjection
===============
*/
void R_SetupProjection( void ) {
	float	zNear, zFar;

	// dynamically compute far clip plane distance
	SetFarClip();

	//
	// set up projection matrix
	//
	zNear	= r_znear->value;
	zFar	= tr.viewParms.zFar;

	R_PerspectiveMatrix( tr.refdef.fov_x, tr.refdef.fov_y, zNear, zFar, tr.viewParms.projectionMatrix );

	// the first-person weapon's own (refdef_t viewmodel_fov_x/y), the same
	// depths: only where it differs from the scene's
	tr.viewParms.vmProjection = !tr.viewParms.isPortal && !tr.viewParms.isPortalSky && tr.refdef.viewmodel_fov_x > 0 && tr.refdef.viewmodel_fov_x < 180
		&& tr.refdef.viewmodel_fov_y > 0 && tr.refdef.viewmodel_fov_y < 180
		&& ( tr.refdef.viewmodel_fov_x != tr.refdef.fov_x || tr.refdef.viewmodel_fov_y != tr.refdef.fov_y );
	if ( tr.viewParms.vmProjection ) {
		R_PerspectiveMatrix( tr.refdef.viewmodel_fov_x, tr.refdef.viewmodel_fov_y, zNear, zFar, tr.viewParms.vmProjectionMatrix );
	}
}

/*
=================
R_SetupFrustum

Setup that culling frustum planes for the current view
=================
*/
void R_SetupFrustum (void) {
	int		i;
	float	xs, xc;
	float	ang;

	ang = tr.viewParms.fovX / 180 * M_PI * 0.5f;
	xs = sin( ang );
	xc = cos( ang );

	VectorScale( tr.viewParms.ori.axis[0], xs, tr.viewParms.frustum[0].normal );
	VectorMA( tr.viewParms.frustum[0].normal, xc, tr.viewParms.ori.axis[1], tr.viewParms.frustum[0].normal );

	VectorScale( tr.viewParms.ori.axis[0], xs, tr.viewParms.frustum[1].normal );
	VectorMA( tr.viewParms.frustum[1].normal, -xc, tr.viewParms.ori.axis[1], tr.viewParms.frustum[1].normal );

	ang = tr.viewParms.fovY / 180 * M_PI * 0.5f;
	xs = sin( ang );
	xc = cos( ang );

	VectorScale( tr.viewParms.ori.axis[0], xs, tr.viewParms.frustum[2].normal );
	VectorMA( tr.viewParms.frustum[2].normal, xc, tr.viewParms.ori.axis[2], tr.viewParms.frustum[2].normal );

	VectorScale( tr.viewParms.ori.axis[0], xs, tr.viewParms.frustum[3].normal );
	VectorMA( tr.viewParms.frustum[3].normal, -xc, tr.viewParms.ori.axis[2], tr.viewParms.frustum[3].normal );

	for (i=0 ; i<4 ; i++) {
		tr.viewParms.frustum[i].type = PLANE_NON_AXIAL;
		tr.viewParms.frustum[i].dist = DotProduct (tr.viewParms.ori.origin, tr.viewParms.frustum[i].normal);
		SetPlaneSignbits( &tr.viewParms.frustum[i] );

		tr.viewParms.frustumSoA.nx[i] = tr.viewParms.frustum[i].normal[0];
		tr.viewParms.frustumSoA.ny[i] = tr.viewParms.frustum[i].normal[1];
		tr.viewParms.frustumSoA.nz[i] = tr.viewParms.frustum[i].normal[2];
		tr.viewParms.frustumSoA.nd[i] = tr.viewParms.frustum[i].dist;
		tr.viewParms.frustumSoA.sx[i] = (tr.viewParms.frustum[i].normal[0] < 0.0f) ? 0xFFFFFFFFu : 0u;
		tr.viewParms.frustumSoA.sy[i] = (tr.viewParms.frustum[i].normal[1] < 0.0f) ? 0xFFFFFFFFu : 0u;
		tr.viewParms.frustumSoA.sz[i] = (tr.viewParms.frustum[i].normal[2] < 0.0f) ? 0xFFFFFFFFu : 0u;
	}

	if (tr.viewParms.isPortalSky) {
		// Added in 2.0
        //  skybox farplane
		if (r_skybox_farplane->integer) {
			tr.viewParms.farplane_distance = r_skybox_farplane->value;

            sscanf(
                r_farplane_color->string,
                "%f %f %f",
                &tr.viewParms.farplane_color[0],
                &tr.viewParms.farplane_color[1],
                &tr.viewParms.farplane_color[2]
			);

			if (r_farplane_nocull->integer > 0) {
				tr.viewParms.farplane_cull = FARPLANE_CULL_NONE;
			} else if (r_farplane_nocull->integer == 0) {
				tr.viewParms.farplane_cull = FARPLANE_CULL_STANDARD;
            } else {
                tr.viewParms.farplane_cull = FARPLANE_CULL_PORTALSKY;
            }
		}
	}
	else if (r_farplane->integer)
	{
		tr.viewParms.farplane_distance = r_farplane->value;
		tr.viewParms.farplane_bias = r_farplane_bias->value;

		sscanf(
			r_farplane_color->string,
			"%f %f %f",
			&tr.viewParms.farplane_color[0],
			&tr.viewParms.farplane_color[1],
			&tr.viewParms.farplane_color[2]);

			if (r_farplane_nocull->integer > 0) {
				tr.viewParms.farplane_cull = FARPLANE_CULL_NONE;
			} else if (r_farplane_nocull->integer == 0) {
				tr.viewParms.farplane_cull = FARPLANE_CULL_STANDARD;
            } else {
                tr.viewParms.farplane_cull = FARPLANE_CULL_PORTALSKY;
            }
	}

	if (tr.viewParms.farplane_distance)
	{
		vec3_t farPoint;
		float realPlaneLen;
		float tmp;
		vec4_t fogColor;

		tr.viewParms.fog.len = tr.viewParms.farplane_distance;
		tr.viewParms.fog.oolen = 1.0 / tr.viewParms.farplane_distance;
		VectorMA(tr.viewParms.ori.origin, tr.viewParms.farplane_distance, tr.viewParms.ori.axis[0], farPoint);

		VectorNegate(tr.viewParms.ori.axis[0], tr.viewParms.frustum[4].normal);
		tr.viewParms.frustum[4].type = PLANE_NON_AXIAL;
		tr.viewParms.frustum[4].dist = DotProduct(farPoint, tr.viewParms.frustum[4].normal);
		SetPlaneSignbits(&tr.viewParms.frustum[4]);

		tr.viewParms.fog.enabled = r_farplane_nofog->integer == 0;
		if (tr.viewParms.farplane_cull != FARPLANE_CULL_NONE) {
			// extra fustum for culling
			tr.viewParms.fog.extrafrustums = 1;
		} else {
			tr.viewParms.fog.extrafrustums = 0;
		}
	}
	else
	{
		tr.viewParms.fog.enabled = 0;
		tr.viewParms.fog.extrafrustums = 0;
	}
}


/*
=================
R_MirrorPoint
=================
*/
void R_MirrorPoint (vec3_t in, orientation_t *surface, orientation_t *camera, vec3_t out) {
	int		i;
	vec3_t	local;
	vec3_t	transformed;
	float	d;

	VectorSubtract( in, surface->origin, local );

	VectorClear( transformed );
	for ( i = 0 ; i < 3 ; i++ ) {
		d = DotProduct(local, surface->axis[i]);
		VectorMA( transformed, d, camera->axis[i], transformed );
	}

	VectorAdd( transformed, camera->origin, out );
}

void R_MirrorVector (vec3_t in, orientation_t *surface, orientation_t *camera, vec3_t out) {
	int		i;
	float	d;

	VectorClear( out );
	for ( i = 0 ; i < 3 ; i++ ) {
		d = DotProduct(in, surface->axis[i]);
		VectorMA( out, d, camera->axis[i], out );
	}
}


/*
=============
R_PlaneForSurface
=============
*/
void R_PlaneForSurface (surfaceType_t *surfType, cplane_t *plane) {
	srfTriangles_t	*tri;
	srfPoly_t		*poly;
	drawVert_t		*v1, *v2, *v3;
	vec4_t			plane4;

	if (!surfType) {
		Com_Memset (plane, 0, sizeof(*plane));
		plane->normal[0] = 1;
		return;
	}
	switch (*surfType) {
	case SF_FACE:
		*plane = ((srfSurfaceFace_t *)surfType)->plane;
		return;
	case SF_TRIANGLES:
		tri = (srfTriangles_t *)surfType;
		v1 = tri->verts + tri->indexes[0];
		v2 = tri->verts + tri->indexes[1];
		v3 = tri->verts + tri->indexes[2];
		PlaneFromPoints( plane4, v1->xyz, v2->xyz, v3->xyz );
		VectorCopy( plane4, plane->normal ); 
		plane->dist = plane4[3];
		return;
	case SF_POLY:
		poly = (srfPoly_t *)surfType;
		PlaneFromPoints( plane4, poly->verts[0].xyz, poly->verts[1].xyz, poly->verts[2].xyz );
		VectorCopy( plane4, plane->normal ); 
		plane->dist = plane4[3];
		return;
	default:
		Com_Memset (plane, 0, sizeof(*plane));
		plane->normal[0] = 1;		
		return;
	}
}

/*
=================
R_GetPortalOrientation

entityNum is the entity that the portal surface is a part of, which may
be moving and rotating.

Returns qtrue if it should be mirrored
=================
*/
qboolean R_GetPortalOrientations( drawSurf_t *drawSurf, int entityNum, 
							 orientation_t *surface, orientation_t *camera,
							 vec3_t pvsOrigin, qboolean *mirror ) {
	int			i;
	cplane_t	originalPlane, plane;
	trRefEntity_t	*e;
	float		d;
	vec3_t		transformed;

	// create plane axis for the portal we are seeing
	R_PlaneForSurface( drawSurf->surface, &originalPlane );

	// rotate the plane if necessary
	if ( entityNum != ENTITYNUM_WORLD ) {
		tr.currentEntityNum = entityNum;
		tr.currentEntity = &tr.refdef.entities[entityNum];

		// get the orientation of the entity
		R_RotateForEntity( tr.currentEntity, &tr.viewParms, &tr.ori );

		// rotate the plane, but keep the non-rotated version for matching
		// against the portalSurface entities
		R_LocalNormalToWorld( originalPlane.normal, plane.normal );
		plane.dist = originalPlane.dist + DotProduct( plane.normal, tr.ori.origin );

		// translate the original plane
		originalPlane.dist = originalPlane.dist + DotProduct( originalPlane.normal, tr.ori.origin );
	} else {
		plane = originalPlane;
	}

	VectorCopy( plane.normal, surface->axis[0] );
	PerpendicularVector( surface->axis[1], surface->axis[0] );
	CrossProduct( surface->axis[0], surface->axis[1], surface->axis[2] );

	// locate the portal entity closest to this plane.
	// origin will be the origin of the portal, origin2 will be
	// the origin of the camera
	for ( i = 0 ; i < tr.refdef.num_entities ; i++ ) {
		e = &tr.refdef.entities[i];
		if ( e->e.reType != RT_PORTALSURFACE ) {
			continue;
		}

		d = DotProduct( e->e.origin, originalPlane.normal ) - originalPlane.dist;
		if ( d > 64 || d < -64) {
			continue;
		}

		// get the pvsOrigin from the entity
		VectorCopy( e->e.oldorigin, pvsOrigin );

		// if the entity is just a mirror, don't use as a camera point
		if ( e->e.oldorigin[0] == e->e.origin[0] && 
			e->e.oldorigin[1] == e->e.origin[1] && 
			e->e.oldorigin[2] == e->e.origin[2] ) {
			VectorScale( plane.normal, plane.dist, surface->origin );
			VectorCopy( surface->origin, camera->origin );
			VectorSubtract( vec3_origin, surface->axis[0], camera->axis[0] );
			VectorCopy( surface->axis[1], camera->axis[1] );
			VectorCopy( surface->axis[2], camera->axis[2] );

			*mirror = qtrue;
			return qtrue;
		}

		// project the origin onto the surface plane to get
		// an origin point we can rotate around
		d = DotProduct( e->e.origin, plane.normal ) - plane.dist;
		VectorMA( e->e.origin, -d, surface->axis[0], surface->origin );
			
		// now get the camera origin and orientation
		VectorCopy( e->e.oldorigin, camera->origin );
		AxisCopy( e->e.axis, camera->axis );
		VectorSubtract( vec3_origin, camera->axis[0], camera->axis[0] );
		VectorSubtract( vec3_origin, camera->axis[1], camera->axis[1] );

		// optionally rotate
		if ( e->e.skinNum ) {
			d = e->e.skinNum;
			VectorCopy( camera->axis[1], transformed );
			RotatePointAroundVector( camera->axis[1], camera->axis[0], transformed, d );
			CrossProduct( camera->axis[0], camera->axis[1], camera->axis[2] );
		}
		*mirror = qfalse;
		return qtrue;
	}

	// if we didn't locate a portal entity, don't render anything.
	// We don't want to just treat it as a mirror, because without a
	// portal entity the server won't have communicated a proper entity set
	// in the snapshot

	// unfortunately, with local movement prediction it is easily possible
	// to see a surface before the server has communicated the matching
	// portal surface entity, so we don't want to print anything here...

	//ri.Printf( PRINT_ALL, "Portal surface without a portal entity\n" );

	return qfalse;
}

static qboolean IsMirror( const drawSurf_t *drawSurf, int entityNum )
{
	int			i;
	cplane_t	originalPlane, plane;
	trRefEntity_t	*e;
	float		d;

	// create plane axis for the portal we are seeing
	R_PlaneForSurface( drawSurf->surface, &originalPlane );

	// rotate the plane if necessary
	if ( entityNum != ENTITYNUM_WORLD ) 
	{
		tr.currentEntityNum = entityNum;
		tr.currentEntity = &tr.refdef.entities[entityNum];

		// get the orientation of the entity
		R_RotateForEntity( tr.currentEntity, &tr.viewParms, &tr.ori );

		// rotate the plane, but keep the non-rotated version for matching
		// against the portalSurface entities
		R_LocalNormalToWorld( originalPlane.normal, plane.normal );
		plane.dist = originalPlane.dist + DotProduct( plane.normal, tr.ori.origin );

		// translate the original plane
		originalPlane.dist = originalPlane.dist + DotProduct( originalPlane.normal, tr.ori.origin );
	} 
	else 
	{
		plane = originalPlane;
	}

	// locate the portal entity closest to this plane.
	// origin will be the origin of the portal, origin2 will be
	// the origin of the camera
	for ( i = 0 ; i < tr.refdef.num_entities ; i++ ) 
	{
		e = &tr.refdef.entities[i];
		if ( e->e.reType != RT_PORTALSURFACE ) {
			continue;
		}

		d = DotProduct( e->e.origin, originalPlane.normal ) - originalPlane.dist;
		if ( d > 64 || d < -64) {
			continue;
		}

		// if the entity is just a mirror, don't use as a camera point
		if ( e->e.oldorigin[0] == e->e.origin[0] && 
			e->e.oldorigin[1] == e->e.origin[1] && 
			e->e.oldorigin[2] == e->e.origin[2] ) 
		{
			return qtrue;
		}

		return qfalse;
	}
	return qfalse;
}

/*
** SurfIsOffscreen
**
** Determines if a surface is completely offscreen.
*/
qboolean SurfIsOffscreen(const srfSurfaceFace_t* surface, shader_t* shader, int entityNum) {
	float shortest = 100000000;
	int numTriangles;
	qboolean doRange;
	orientationr_t surfOr;
	unsigned int* indices;
	vec4_t clip, eye;
	int i;
	unsigned int pointAnd = (unsigned int)~0;

	if (surface->surfaceType != SF_FACE) {
		ri.Printf(PRINT_WARNING, "WARNING: SurfIsOffscreen called on non-bmodel!\n");
		return qfalse;
	}
	
	if ( glConfig.smpActive ) {		// FIXME!  we can't do RB_BeginSurface/RB_EndSurface stuff with smp!
		return qfalse;
	}

	if (entityNum == ENTITYNUM_WORLD) {
		surfOr = tr.viewParms.world;
	} else {
		R_RotateForEntity(&tr.refdef.entities[entityNum], &tr.viewParms, &surfOr);
	}

	for ( i = 0; i < surface->numPoints; i++ )
	{
		int j;
		unsigned int pointFlags = 0;

		R_TransformModelToClip( surface->points[i], surfOr.modelMatrix, tr.viewParms.projectionMatrix, eye, clip );

		for ( j = 0; j < 3; j++ )
		{
			if ( clip[j] >= clip[3] )
			{
				pointFlags |= (1 << (j*2));
			}
			else if ( clip[j] <= -clip[3] )
			{
				pointFlags |= ( 1 << (j*2+1));
			}
		}
		pointAnd &= pointFlags;
	}

	// trivially reject
	if ( pointAnd )
	{
		return qtrue;
	}

	// determine if this surface is backfaced and also determine the distance
	// to the nearest vertex so we can cull based on portal range.  Culling
	// based on vertex distance isn't 100% correct (we should be checking for
	// range to the surface), but it's good enough for the types of portals
	// we have in the game right now.
	numTriangles = surface->numIndices / 3;

	for ( i = 0; i < surface->numIndices; i += 3 )
	{
		vec3_t normal;
		float dot;
		float len;
		unsigned* indices;

		indices = (unsigned*)(((char*)surface) + surface->ofsIndices);

		VectorSubtract( surface->points[indices[i]], surfOr.viewOrigin, normal);

		if (shader->fDistRange > 0) {
			len = VectorLengthSquared(normal);			// lose the sqrt
			if (len < shortest)
			{
				shortest = len;
			}
		}

		if ( ( dot = DotProduct( normal, surface->plane.normal ) ) >= 0 )
		{
			numTriangles--;
		}
	}
	if ( !numTriangles )
	{
		return qtrue;
	}

	if (shader->fDistRange > 0.0)
	{
		if (shortest > Square(shader->fDistRange))
		{
			return qtrue;
		}
	}

	return qfalse;
}

static qboolean DrawSurfIsOffscreen(drawSurf_t* drawSurf) {
	int entityNum;
	shader_t* shader;
	int dlighted;
	qboolean bStaticModel;

	R_DecomposeSort(drawSurf->sort, &entityNum, &shader, &dlighted, &bStaticModel);
	return SurfIsOffscreen((srfSurfaceFace_t*)drawSurf->surface, shader, entityNum);
}

/*
========================
R_MirrorViewBySurface

Returns qtrue if another view has been rendered
========================
*/
qboolean R_MirrorViewBySurface (drawSurf_t *drawSurf, int entityNum) {
	viewParms_t		newParms;
	viewParms_t		oldParms;
	orientation_t	surface, camera;

	// don't recursively mirror
	if (tr.viewParms.isPortal) {
		ri.Printf( PRINT_DEVELOPER, "WARNING: recursive mirror/portal found\n" );
		return qfalse;
	}

	if ( r_noportals->integer || (r_fastsky->integer == 1) ) {
		return qfalse;
	}

	// trivially reject portal/mirror
	if (DrawSurfIsOffscreen( drawSurf ) ) {
		return qfalse;
	}

	// save old viewParms so we can return to it after the mirror view
	oldParms = tr.viewParms;

	newParms = tr.viewParms;
	newParms.isPortal = qtrue;
	if ( !R_GetPortalOrientations( drawSurf, entityNum, &surface, &camera, 
		newParms.pvsOrigin, &newParms.isMirror ) ) {
		return qfalse;		// bad portal, no portalentity
	}

	R_MirrorPoint (oldParms.ori.origin, &surface, &camera, newParms.ori.origin );

	VectorSubtract( vec3_origin, camera.axis[0], newParms.portalPlane.normal );
	newParms.portalPlane.dist = DotProduct( camera.origin, newParms.portalPlane.normal );
	
	R_MirrorVector (oldParms.ori.axis[0], &surface, &camera, newParms.ori.axis[0]);
	R_MirrorVector (oldParms.ori.axis[1], &surface, &camera, newParms.ori.axis[1]);
	R_MirrorVector (oldParms.ori.axis[2], &surface, &camera, newParms.ori.axis[2]);

	// OPTIMIZE: restrict the viewport on the mirrored view

	// render the mirror view
	R_RenderView (&newParms);

	tr.viewParms = oldParms;

	return qtrue;
}

/*
==========================================================================================

DRAWSURF SORTING

==========================================================================================
*/

/*
===============
R_RadixSort

Surfaces often arrive in runs of equal keys. Sort one (key, length, start) record
per run, then copy each run back in order. Stable least-significant-digit
passes preserve the order of separate runs with the same key.
===============
*/
static void R_RadixSort( drawSurf_t *source, int size )
{
  static drawSurf_t copy[ MAX_DRAWSURFS ];
  static uint64_t   runs[ 2 ][ MAX_DRAWSURFS ];
  static int        count[ 256 ];
  uint64_t          *in, *out, *swap;
  const drawSurf_t  *s, *e;
  unsigned          sort, prev, varying, mask;
  int               i, first, numRuns, shift, digit, sum, c;

  // Store each run in one word. Both its start and length minus one fit in 16 bits.
  _Static_assert( MAX_DRAWSURFS <= 65536 && MAX_SPRITESURFS <= MAX_DRAWSURFS, "run index overflow" );

  if( size < 2 )
    return;

  // copy the surfaces aside and find the runs of equal keys, and the key bits that vary
  prev = source[ 0 ].sort;
  varying = 0;
  copy[ 0 ] = source[ 0 ];
  first = numRuns = 0;
  for( i = 1; i < size; ++i )
  {
    sort = source[ i ].sort;
    copy[ i ] = source[ i ];
    if( sort != prev )
    {
      varying |= sort ^ prev;
      runs[ 0 ][ numRuns++ ] = (uint64_t)prev << 32 | (uint64_t)( i - first - 1 ) << 16 | first;
      first = i;
      prev = sort;
    }
  }
  if( !numRuns )
    return;
  runs[ 0 ][ numRuns++ ] = (uint64_t)prev << 32 | (uint64_t)( size - first - 1 ) << 16 | first;

  // sort the runs by those bits; a stable pass per digit keeps equal keys' runs in their order
  in = runs[ 0 ];
  out = runs[ 1 ];
  while( varying )
  {
    // Constant bits cannot change ordering. Start each digit at the next differing bit.
    shift = __builtin_ctz( varying );
    mask = ( varying >> shift ) & ( ARRAY_LEN( count ) - 1 );
    varying &= ~( mask << shift );

    memset( count, 0, ( mask + 1 ) * sizeof( int ) );
    for( i = 0; i < numRuns; ++i )
      ++count[ ( in[ i ] >> ( 32 + shift ) ) & mask ];

    for( sum = 0, digit = 0; digit <= (int)mask; ++digit )
    {
      c = count[ digit ];
      count[ digit ] = sum;
      sum += c;
    }

    for( i = 0; i < numRuns; ++i )
      out[ count[ ( in[ i ] >> ( 32 + shift ) ) & mask ]++ ] = in[ i ];

    swap = in;
    in = out;
    out = swap;
  }

  // the surfaces back, run by run in the sorted order
  for( i = 0; i < numRuns; ++i )
  {
    s = copy + (uint16_t)in[ i ];
    e = s + (uint16_t)( in[ i ] >> 16 ) + 1;
    do
      *source++ = *s++;
    while( s < e );
  }
}

//==========================================================================================

/*
=================
R_AddSpriteSurf
=================
*/
void R_AddSpriteSurf(surfaceType_t* surface, shader_t* shader, float zDistance)
{
	int index;

	if (zDistance > MAX_SPRITE_DIST_SQUARED) {
		zDistance = MAX_SPRITE_DIST_SQUARED;
	}

	index = tr.refdef.numSpriteSurfs % MAX_SPRITESURFS;	// the array's size, which R_SortDrawSurfs clamps the count to
	// Preserve the original sprite distance ordering. The sprite pass
	// reads shaderNum directly, never by unpacking this key.
	tr.refdef.spriteSurfs[index].sort = (unsigned)(MAX_SPRITE_DIST_SQUARED - zDistance)
		| ((unsigned)shader->sortedIndex << 21);
    tr.refdef.spriteSurfs[index].surface = surface;
    tr.refdef.numSpriteSurfs++;
}

/*
=================
R_SortDrawSurfs
=================
*/
void R_SortDrawSurfs( drawSurf_t *drawSurfs, int numDrawSurfs, drawSurf_t *spriteSurfs, int numSpriteSurfs ) {
	shader_t		*shader;
	int				entityNum;
	int				dlighted;
	int				i;
	qboolean		bStaticModel;

	// it is possible for some views to not have any surfaces
	if ( numDrawSurfs < 1 ) {
		// we still need to add it for hyperspace cases
		R_AddDrawSurfCmd( drawSurfs, numDrawSurfs );
		return;
	}

	// if we overflowed MAX_DRAWSURFS, the drawsurfs
	// wrapped around in the buffer and we will be missing
    // the first surfaces, not the last ones
    if (numDrawSurfs > MAX_DRAWSURFS) {
        numDrawSurfs = MAX_DRAWSURFS;
    }
    if (numSpriteSurfs > MAX_SPRITESURFS) {
		numSpriteSurfs = MAX_SPRITESURFS;
    }

	// sort the drawsurfs by sort type, then orientation, then shader
	R_RadixSort (drawSurfs, numDrawSurfs );
	R_RadixSort (spriteSurfs, numSpriteSurfs );

	R_Sky_Render();

	if (!tr.viewParms.isPortal)
	{
		// check for any pass through drawing, which
		// may cause another view to be rendered first
		for (i = 0; i < numDrawSurfs; i++) {
			R_DecomposeSort((drawSurfs + i)->sort, &entityNum, &shader, &dlighted, &bStaticModel);

			if (shader->sort > SS_PORTAL) {
				break;
			}

			// no shader should ever have this sort type
			if (shader->sort == SS_BAD) {
				ri.Error(ERR_DROP, "Shader '%s'with sort == SS_BAD", shader->name);
			}

			// if the mirror was completely clipped away, we may need to check another surface
			if (R_MirrorViewBySurface((drawSurfs + i), entityNum)) {
				// this is a debug option to see exactly what is being mirrored
				if (r_portalOnly->integer) {
					return;
				}
				break;		// only one mirror view at a time
			}
		}
	}

    R_AddDrawSurfCmd(drawSurfs, numDrawSurfs);
    R_AddSpriteSurfCmd(spriteSurfs, numSpriteSurfs);
}

/*
=============
R_AddEntitySurfaces
=============
*/
void R_AddEntitySurfaces (void) {
	trRefEntity_t	*ent;
	shader_t		*shader;

	tr.shiftedIsStatic = 0;

	for ( tr.currentEntityNum = 0; 
	      tr.currentEntityNum < tr.refdef.num_entities; 
		  tr.currentEntityNum++ ) {
		ent = tr.currentEntity = &tr.refdef.entities[tr.currentEntityNum];

		ent->needDlights = qfalse;

		// preshift the value we are going to OR into the drawsurf sort
		tr.shiftedEntityNum = tr.currentEntityNum << QSORT_ENTITYNUM_SHIFT;

		//
		// the weapon model must be handled special --
		// we don't want the hacked weapon position showing in 
		// mirrors, because the true body position will already be drawn
		//
		if ( (ent->e.renderfx & RF_FIRST_PERSON) && tr.viewParms.isPortal) {
			continue;
		}

		if (tr.viewParms.isPortalSky) {
			// Expecting a sky entity in a sky portal
			if (!(ent->e.renderfx & RF_SKYENTITY)) {
				continue;
			}
		} else {
			if (ent->e.renderfx & RF_SKYENTITY) {
				continue;
			}
		}

		if (tr.viewParms.isPortal) {
			if (!(ent->e.renderfx & (RF_WRAP_FRAMES | RF_SHADOW_PLANE))) {
				continue;
			}
		} else {
			if (ent->e.renderfx & RF_SHADOW_PLANE) {
				continue;
			}
		}

		// simple generated models, like sprites and beams, are not culled
		switch ( ent->e.reType ) {
		case RT_PORTALSURFACE:
			break;		// don't draw anything
		case RT_SPRITE:
		case RT_BEAM:
			// self blood sprites, talk balloons, etc should not be drawn in the primary
			// view.  We can't just do this check for all entities, because md3
			// entities may still want to cast shadows from them
			if ( (ent->e.renderfx & RF_THIRD_PERSON) && !tr.viewParms.isPortal) {
				continue;
			}
			shader = R_GetShaderByHandle( ent->e.customShader );
			R_AddDrawSurf( &entitySurface, shader, 0 );
			break;

		case RT_MODEL:
			// we must set up parts of tr.ori for model culling
			R_RotateForEntity( ent, &tr.viewParms, &tr.ori );

			tr.currentModel = R_GetModelByHandle( ent->e.hModel );
			if (!tr.currentModel) {
				R_AddDrawSurf( &entitySurface, tr.defaultShader, 0 );
			} else {
				switch ( tr.currentModel->type ) {
				case MOD_SPRITE:
					ri.Printf(PRINT_ALL, "sprite model '%s' being added to renderer!\n", tr.currentModel->name);
					break;
				case MOD_TIKI:
					R_AddSkelSurfaces( ent );
					break;
				case MOD_BRUSH:
					R_AddBrushModelSurfaces( ent );
					break;
				case MOD_BAD:		// null model axis
					if ( (ent->e.renderfx & RF_THIRD_PERSON) && !tr.viewParms.isPortal) {
						break;
					}
					shader = R_GetShaderByHandle( ent->e.customShader );
					R_AddDrawSurf( &entitySurface, tr.defaultShader, 0 );
					break;
				default:
					ri.Error( ERR_DROP, "R_AddEntitySurfaces: Bad modeltype" );
					break;
				}
			}
			break;
		default:
			ri.Error( ERR_DROP, "R_AddEntitySurfaces: Bad reType" );
		}
	}
}

void R_AddSpriteSurfaces()
{
	refSprite_t* sprite;
	vec3_t delta;

	if (!r_drawsprites->integer) {
		return;
	}

	for (tr.currentSpriteNum = 0; tr.currentSpriteNum < tr.refdef.num_sprites; ++tr.currentSpriteNum)
	{
		sprite = &tr.refdef.sprites[tr.currentSpriteNum];

        if (tr.viewParms.isPortalSky) {
			if (!(sprite->renderfx & RF_SKYENTITY)) {
				continue;
			}
        } else {
			if (sprite->renderfx & RF_SKYENTITY) {
				continue;
			}
		}
        
		if (tr.viewParms.isPortal) {
			if (!(sprite->renderfx & (RF_SHADOW_PLANE | RF_WRAP_FRAMES))) {
				continue;
			}
		} else {
			if (sprite->renderfx & RF_SHADOW_PLANE) {
				continue;
			}
		}

		tr.currentEntityNum = ENTITYNUM_WORLD;
        tr.shiftedEntityNum = tr.currentEntityNum << QSORT_ENTITYNUM_SHIFT;
		if (sprite->hModel && sprite->hModel < tr.numModels) {
			tr.currentModel = &tr.models[sprite->hModel];
		} else {
			tr.currentModel = &tr.models[0];
		}

		// Pre-sort 4-plane frustum culling for non-depthhack, non-oriented sprites avoids inflating
		// visBounds and sorting offscreen smoke/particle puffs.
		if (!r_nocull->integer && !(sprite->renderfx & RF_DEPTHHACK) && tr.currentModel->d.sprite
			&& tr.currentModel->d.sprite->shader && !(tr.currentModel->d.sprite->shader->sprite.type == SPRITE_ORIENTED)) {
			const sprite_t *spr = tr.currentModel->d.sprite;
			const float     s   = fabsf(sprite->scale * spr->scale);
			const float     ox  = fabsf(spr->origin_x) * s;
			const float     oy  = fabsf(spr->origin_y) * s;
			const float     rad = sqrtf(ox * ox + oy * oy) * 1.001f + 0.5f;
			int             p;

			for (p = 0; p < 4; p++) {
				if (DotProduct(sprite->origin, tr.viewParms.frustum[p].normal) - tr.viewParms.frustum[p].dist < -rad) {
					break;
				}
			}
			if (p < 4) {
				continue;
			}
		}

		R_AdjustVisBoundsForSprite(&tr.refdef.sprites[tr.currentSpriteNum], &tr.viewParms, &tr.ori );
		sprite->shaderNum = tr.currentModel->d.sprite->shader->sortedIndex;

		VectorSubtract(sprite->origin, tr.refdef.vieworg, delta);
		R_AddSpriteSurf(&sprite->surftype, tr.currentModel->d.sprite->shader, VectorLengthSquared(delta));
	}
}

/*
====================
R_GenerateDrawSurfs
====================
*/
void R_GenerateDrawSurfs( void ) {
	R_AddWorldSurfaces ();
	if (!(tr.refdef.rdflags & RDF_NOWORLDMODEL)) {
		R_AddSwipeSurfaces();
	}

	R_AddPolygonSurfaces();

    R_AddTerrainMarkSurfaces();

    R_AddEntitySurfaces();

	R_AddSpriteSurfaces();

	// set the projection matrix with the minimum zfar
	// now that we have the world bounded
	// this needs to be done before entities are
	// added, because they use the projection
	// matrix for lod calculation
	R_SetupProjection ();
}

/*
================
R_DebugPolygon
================
*/
void R_DebugPolygon( int color, int numPoints, float *points ) {
	int		i;

	R_State( GLS_DEPTHMASK_TRUE | GLS_SRCBLEND_ONE | GLS_DSTBLEND_ONE );

	// draw solid shade

	mbColor3f( color&1, (color>>1)&1, (color>>2)&1 );
	mbBegin( MB_POLYGON );
	for ( i = 0 ; i < numPoints ; i++ ) {
		mbVertex3fv( points + i * 3 );
	}
	mbEnd();

	// draw wireframe outline
	R_State( GLS_POLYMODE_LINE | GLS_DEPTHMASK_TRUE | GLS_SRCBLEND_ONE | GLS_DSTBLEND_ONE );
	mbDepthRange( 0, 0 );
	mbColor3f( 1, 1, 1 );
	mbBegin( MB_POLYGON );
	for ( i = 0 ; i < numPoints ; i++ ) {
		mbVertex3fv( points + i * 3 );
	}
	mbEnd();
	mbDepthRange( 0, 1 );
}

/*
====================
R_DebugGraphics

Visualization aid for movement clipping debugging
====================
*/
void R_DebugGraphics( void ) {
	if ( !r_debugSurface->integer ) {
		return;
	}

	// the render thread can't make callbacks to the main thread
	R_IssuePendingRenderCommands();

	R_Bind( tr.whiteImage);
	R_Cull( CT_FRONT_SIDED );
	ri.CM_DrawDebugSurface( R_DebugPolygon );
}

#define CIRCLE_LENGTH		25

/*
================
R_DebugCircle
================
*/
void R_DebugCircle(const vec3_t org, float radius, float r, float g, float b, float alpha, qboolean horizontal) {
    int				i;
    float			ang;
	debugline_t* line;
	vec3_t			forward, right;
	vec3_t			pos, lastpos;

	if (!ri.DebugLines || !ri.numDebugLines) {
		return;
	}

	if (horizontal)
	{
		VectorSet(forward, 1, 0, 0);
		VectorSet(right, 0, 1, 0);
	}
	else
	{
		VectorCopy(tr.refdef.viewaxis[1], right);
		VectorCopy(tr.refdef.viewaxis[2], forward);
	}

	VectorClear(pos);
	VectorClear(lastpos);

	for (i = 0; i < CIRCLE_LENGTH; i++) {
		VectorCopy(pos, lastpos);

		ang = DEG2RAD((float)(i * 15));
		pos[0] = (org[0] + sin(ang) * radius * forward[0]) +
			cos(ang) * radius * right[0];
		pos[1] = (org[1] + sin(ang) * radius * forward[1]) +
			cos(ang) * radius * right[1];
		pos[2] = (org[2] + sin(ang) * radius * forward[2]) +
			cos(ang) * radius * right[2];

		if (i > 0)
		{
			if (*ri.numDebugLines >= r_numdebuglines->integer) {
				ri.Printf(PRINT_ALL, "R_DebugCircle: Exceeded MAX_DEBUG_LINES\n");
				return;
			}

			line = &(*ri.DebugLines)[*ri.numDebugLines];
			(*ri.numDebugLines)++;
			VectorCopy(lastpos, line->start);
			VectorCopy(pos, line->end);
			VectorSet(line->color, r, g, b);
			line->alpha = alpha;
			line->width = 1.0;
			line->factor = 1;
			line->pattern = -1;
		}
	}
}

/*
================
R_DebugLine
================
*/
void R_DebugLine(const vec3_t start, const vec3_t end, float r, float g, float b, float alpha) {
	debugline_t* line;

	if (!ri.DebugLines || !ri.numDebugLines) {
		return;
	}

	if (*ri.numDebugLines >= r_numdebuglines->integer) {
		ri.Printf(PRINT_ALL, "R_DebugLine: Exceeded MAX_DEBUG_LINES\n");
		return;
	}

	line = &(*ri.DebugLines)[*ri.numDebugLines];
	(*ri.numDebugLines)++;
	VectorCopy(start, line->start);
	VectorCopy(end, line->end);
	VectorSet(line->color, r, g, b);
	line->alpha = alpha;
	line->width = 1.0;
	line->factor = 1;
	line->pattern = -1;
}

/*
================
R_DrawDebugLines
================
*/
void R_DrawDebugLines(void) {
	debugline_t* line;
	int i;

	if (!ri.DebugLines || !ri.numDebugLines) {
		return;
	}

	if (!*ri.numDebugLines) {
		return;
	}

	if (tr.refdef.rdflags & RDF_NOWORLDMODEL) {
		return;
	}

	if (tr.viewParms.isPortalSky) {
		return;
	}

	R_IssuePendingRenderCommands();
    R_Bind(tr.whiteImage);
	if (r_debuglines_depthmask->integer) {
		R_State(GLS_POLYMODE_LINE | GLS_DEPTHMASK_TRUE);
	} else {
		R_State(GLS_POLYMODE_LINE);
	}

	// Metal draws debug lines solid and one pixel wide. Keep them in one batch.
	mbBegin(MB_LINES);

	for (i = 0; i < *ri.numDebugLines; i++) {
		line = &(*ri.DebugLines)[i];

		mbColor4f(line->color[0], line->color[1], line->color[2], line->alpha);
        mbVertex3fv(line->start);
        mbVertex3fv(line->end);
	}

    mbEnd();

    mbDepthRange(0.0, 1.0);
}

/*
================
R_DrawDebugLines
================
*/
void R_DrawDebugStrings(void) {
	int i;
	debugstring_t* string;

	if (!ri.DebugStrings || !ri.numDebugStrings) {
		return;
	}

	if (!*ri.numDebugStrings) {
		return;
	}

    if (tr.refdef.rdflags & RDF_NOWORLDMODEL) {
        return;
    }

    if (tr.viewParms.isPortalSky) {
        return;
    }

	for (i = 0; i < *ri.numDebugStrings; i++) {
		string = &(*ri.DebugStrings)[i];

		R_DrawFloatingString(
			tr.pFontDebugStrings,
			string->szText,
			string->pos,
			string->color,
			string->scale,
			64
		);
	}
}

/*
================
R_RenderView

A view may be either the actual camera view,
or a mirror / remote location
================
*/
void R_RenderView (viewParms_t *parms) {
	int		firstDrawSurf;
	int		firstSpriteSurf;

	if ( parms->viewportWidth <= 0 || parms->viewportHeight <= 0 ) {
		return;
	}

	tr.viewCount++;

	tr.viewParms = *parms;
	tr.viewParms.frameSceneNum = tr.frameSceneNum;
	tr.viewParms.frameCount = tr.frameCount;

	firstDrawSurf = tr.refdef.numDrawSurfs;
	firstSpriteSurf = tr.refdef.numSpriteSurfs;

	tr.viewCount++;

	// set viewParms.world
	R_RotateForViewer ();

	R_SetupFrustum ();

	R_Sky_Reset();

	R_DrawDebugStrings();

	R_GenerateDrawSurfs();

    R_SortDrawSurfs(
		tr.refdef.drawSurfs + firstDrawSurf, tr.refdef.numDrawSurfs - firstDrawSurf,
		tr.refdef.spriteSurfs + firstSpriteSurf, tr.refdef.numSpriteSurfs - firstSpriteSurf
	);

	R_DrawDebugLines();
    R_DebugSkeleton();

	// draw main system development information (surface outlines, etc)
	R_DebugGraphics();
}



