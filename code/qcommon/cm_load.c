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
along with Quake III Arena source code; if not, write to the Free Software
Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA  02110-1301  USA
===========================================================================
*/
// cmodel.c -- model loading

#include "cm_local.h"
#if !defined(_WIN32)
#include <pthread.h>
#endif
#if defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L && !defined(__STDC_NO_ATOMICS__)
#include <stdatomic.h>
#define CM_HAVE_STDATOMIC 1
#else
#define CM_HAVE_STDATOMIC 0
#endif
#include "cm_patch.h"
#include "../client/client.h"

#ifdef BSPC

#include "../bspc/l_qfiles.h"

void SetPlaneSignbits (cplane_t *out) {
	int	bits, j;

	// for fast box on planeside test
	bits = 0;
	for (j=0 ; j<3 ; j++) {
		if (out->normal[j] < 0) {
			bits |= 1<<j;
		}
	}
	out->signbits = bits;
}
#endif //BSPC

// to allow boxes to be treated as brush models, we allocate
// some extra indexes along with those needed by the map
#define	BOX_BRUSHES		1
#define	BOX_SIDES		6
#define	BOX_LEAFS		2
#define	BOX_PLANES		12

#define	LL(x) x=LittleLong(x)


clipMap_t	cm;
int			c_pointcontents;
int			c_traces, c_brush_traces, c_patch_traces, c_terrain_patch_traces;


byte		*cmod_base;

#ifndef BSPC
cvar_t		*cm_noAreas;
cvar_t		*cm_noCurves;
cvar_t		*cm_playerCurveClip;
cvar_t		*cm_FCMcacheall;
cvar_t		*cm_FCMdebug;
cvar_t		*cm_ter_usesphere;
cvar_t		*cm_debugSurfaceUpdate;
#endif

#if CM_HAVE_STDATOMIC
static _Atomic qboolean		cm_parallelActive = qfalse;
static _Atomic unsigned int	cm_mapGen = 1;
#else
static volatile qboolean	cm_parallelActive = qfalse;
static volatile unsigned int cm_mapGen = 1;
#endif

void CM_SetParallelActive( qboolean active ) {
#if CM_HAVE_STDATOMIC
	atomic_store_explicit( &cm_parallelActive, active, memory_order_release );
#else
	cm_parallelActive = active;
#endif
}

qboolean CM_IsParallelActive( void ) {
#if CM_HAVE_STDATOMIC
	return atomic_load_explicit( &cm_parallelActive, memory_order_acquire );
#else
	return cm_parallelActive;
#endif
}

static void CM_BumpMapGen( void ) {
#if CM_HAVE_STDATOMIC
	unsigned int next = atomic_fetch_add_explicit( &cm_mapGen, 1u, memory_order_acq_rel ) + 1u;
	if ( next == 0u ) {
		atomic_store_explicit( &cm_mapGen, 1u, memory_order_release );
	}
#else
	if ( ++cm_mapGen == 0u ) {
		cm_mapGen = 1u;
	}
#endif
}

#if !defined(_WIN32)
static pthread_key_t	cm_tlsKey;
static pthread_once_t	cm_tlsOnce = PTHREAD_ONCE_INIT;

static void CM_FreeThreadState( void *ptr ) {
	cmThreadState_t *ts = (cmThreadState_t *)ptr;
	if ( !ts ) {
		return;
	}
	free( ts->brushCheck );
	free( ts->patchCheck );
	free( ts->terrainCheck );
	free( ts );
}

static void CM_InitTlsKey( void ) {
	if ( pthread_key_create( &cm_tlsKey, CM_FreeThreadState ) != 0 ) {
		Sys_Error( "CM_InitTlsKey: pthread_key_create failed" );
	}
}

static cmThreadState_t *CM_GetRawThreadState( void ) {
	cmThreadState_t *ts;
	pthread_once( &cm_tlsOnce, CM_InitTlsKey );
	ts = (cmThreadState_t *)pthread_getspecific( cm_tlsKey );
	if ( !ts ) {
		ts = (cmThreadState_t *)calloc( 1, sizeof( *ts ) );
		if ( !ts ) {
			Sys_Error( "CM_GetThreadState: out of memory" );
		}
		if ( pthread_setspecific( cm_tlsKey, ts ) != 0 ) {
			free( ts );
			Sys_Error( "CM_GetThreadState: pthread_setspecific failed" );
		}
	}
	return ts;
}
#else
static __declspec(thread) cmThreadState_t cm_tls;
static cmThreadState_t *CM_GetRawThreadState( void ) {
	return &cm_tls;
}
#endif

static void CM_InitThreadBoxHull( cmThreadState_t *ts ) {
	int i, side;
	cplane_t *p;
	cbrushside_t *s;

	Com_Memset( &ts->box_model, 0, sizeof( ts->box_model ) );
	Com_Memset( &ts->box_brush, 0, sizeof( ts->box_brush ) );
	Com_Memset( ts->box_sides, 0, sizeof( ts->box_sides ) );
	Com_Memset( ts->box_planes, 0, sizeof( ts->box_planes ) );

	ts->box_brush.numsides = 6;
	ts->box_brush.sides = ts->box_sides;
	ts->box_brush.contents = CONTENTS_BBOX;
	ts->box_brush.axialFirst6 = qfalse;

	ts->box_model.leaf.numLeafBrushes = 1;
	ts->box_model.leaf.firstLeafBrush = -1;
	ts->box_model.leaf.numCompactBrushes = -1;
	ts->box_model.leaf.numCompactPatches = -1;

	for ( i = 0; i < 6; i++ ) {
		side = i & 1;

		s = &ts->box_sides[i];
		s->plane = &ts->box_planes[i * 2 + side];
		s->surfaceFlags = 0;

		p = &ts->box_planes[i * 2];
		p->type = i >> 1;
		p->signbits = 0;
		VectorClear( p->normal );
		p->normal[i >> 1] = 1;

		p = &ts->box_planes[i * 2 + 1];
		p->type = 3 + ( i >> 1 );
		p->signbits = 0;
		VectorClear( p->normal );
		p->normal[i >> 1] = -1;

		SetPlaneSignbits( p );
	}
	ts->box_init = qtrue;
}

#define CM_MAX_PARALLEL_WORKERS 8
static cmThreadState_t	cm_parallelWorkers[CM_MAX_PARALLEL_WORKERS];
static int				cm_parallelWorkerCount = 0;
#if defined(_MSC_VER)
static __declspec(thread) int cm_boundWorkerSlot = -1;
#else
static __thread int		cm_boundWorkerSlot = -1;
#endif

static qboolean CM_SyncThreadState( cmThreadState_t *ts, qboolean fatalOnOom ) {
#if CM_HAVE_STDATOMIC
	const unsigned int gen = atomic_load_explicit( &cm_mapGen, memory_order_acquire );
#else
	const unsigned int gen = cm_mapGen;
#endif
	const int needBrushes = cm.numBrushes + 2;
	const int needSurfaces = cm.numSurfaces + 2;
	const int needTerrain = cm.numTerrain + 2;

	if ( ts->mapGen == gen && ts->box_init
		&& ts->brushCap >= needBrushes
		&& ts->surfaceCap >= needSurfaces
		&& ts->terrainCap >= needTerrain ) {
		return qtrue;
	}

	if ( !ts->box_init ) {
		CM_InitThreadBoxHull( ts );
	}

	if ( needBrushes > ts->brushCap ) {
		unsigned int *nb = (unsigned int *)calloc( (size_t)needBrushes, sizeof( unsigned int ) );
		if ( !nb ) {
			if ( fatalOnOom ) {
				Sys_Error( "CM_GetThreadState: out of memory allocating brushCheck (%i)", needBrushes );
			}
			return qfalse;
		}
		free( ts->brushCheck );
		ts->brushCheck = nb;
		ts->brushCap = needBrushes;
	} else if ( ts->brushCheck && ts->brushCap > 0 ) {
		Com_Memset( ts->brushCheck, 0, (size_t)ts->brushCap * sizeof( unsigned int ) );
	}

	if ( needSurfaces > ts->surfaceCap ) {
		unsigned int *ns = (unsigned int *)calloc( (size_t)needSurfaces, sizeof( unsigned int ) );
		if ( !ns ) {
			if ( fatalOnOom ) {
				Sys_Error( "CM_GetThreadState: out of memory allocating patchCheck (%i)", needSurfaces );
			}
			return qfalse;
		}
		free( ts->patchCheck );
		ts->patchCheck = ns;
		ts->surfaceCap = needSurfaces;
	} else if ( ts->patchCheck && ts->surfaceCap > 0 ) {
		Com_Memset( ts->patchCheck, 0, (size_t)ts->surfaceCap * sizeof( unsigned int ) );
	}

	if ( needTerrain > ts->terrainCap ) {
		unsigned int *nt = (unsigned int *)calloc( (size_t)needTerrain, sizeof( unsigned int ) );
		if ( !nt ) {
			if ( fatalOnOom ) {
				Sys_Error( "CM_GetThreadState: out of memory allocating terrainCheck (%i)", needTerrain );
			}
			return qfalse;
		}
		free( ts->terrainCheck );
		ts->terrainCheck = nt;
		ts->terrainCap = needTerrain;
	} else if ( ts->terrainCheck && ts->terrainCap > 0 ) {
		Com_Memset( ts->terrainCheck, 0, (size_t)ts->terrainCap * sizeof( unsigned int ) );
	}

	ts->checkcount = 0;
	ts->mapGen = gen;
	return qtrue;
}

qboolean CM_PrepareParallelWorkers( int numWorkers ) {
	int i;
	if ( numWorkers < 0 || numWorkers > CM_MAX_PARALLEL_WORKERS ) {
		return qfalse;
	}
	for ( i = 0; i < numWorkers; i++ ) {
		if ( !CM_SyncThreadState( &cm_parallelWorkers[i], qfalse ) ) {
			return qfalse;
		}
	}
	cm_parallelWorkerCount = numWorkers;
	return qtrue;
}

void CM_BindParallelWorker( int slot ) {
	cm_boundWorkerSlot = ( slot >= 0 && slot < cm_parallelWorkerCount ) ? slot : -1;
}

void CM_ShutdownParallelWorkers( void ) {
	int i;
	for ( i = 0; i < CM_MAX_PARALLEL_WORKERS; i++ ) {
		free( cm_parallelWorkers[i].brushCheck );
		free( cm_parallelWorkers[i].patchCheck );
		free( cm_parallelWorkers[i].terrainCheck );
		Com_Memset( &cm_parallelWorkers[i], 0, sizeof( cm_parallelWorkers[i] ) );
	}
	cm_parallelWorkerCount = 0;
}

cmThreadState_t *CM_GetThreadState( void ) {
	cmThreadState_t *ts;
	if ( cm_boundWorkerSlot >= 0 && cm_boundWorkerSlot < cm_parallelWorkerCount ) {
		return &cm_parallelWorkers[cm_boundWorkerSlot];
	}
	ts = CM_GetRawThreadState();
	CM_SyncThreadState( ts, qtrue );
	return ts;
}

unsigned int CM_NextCheckCount( cmThreadState_t *ts ) {
	if ( ++ts->checkcount == 0 ) {
		if ( ts->brushCheck && ts->brushCap > 0 ) {
			Com_Memset( ts->brushCheck, 0, (size_t)ts->brushCap * sizeof( unsigned int ) );
		}
		if ( ts->patchCheck && ts->surfaceCap > 0 ) {
			Com_Memset( ts->patchCheck, 0, (size_t)ts->surfaceCap * sizeof( unsigned int ) );
		}
		if ( ts->terrainCheck && ts->terrainCap > 0 ) {
			Com_Memset( ts->terrainCheck, 0, (size_t)ts->terrainCap * sizeof( unsigned int ) );
		}
		ts->checkcount = 1;
	}
	return ts->checkcount;
}

static unsigned int numleafbrushes;
static unsigned int g_iNumSideEquations;



void	CM_FloodAreaConnections (void);
static void CM_ValidateLeafReferences( void );
static void CM_BuildTraceCaches( void );


/*
===============================================================================

					MAP LOADING

===============================================================================
*/

/*
=================
CMod_LoadShaders
=================
*/
void CMod_LoadShaders( gamelump_t *l, int **shaderSubdivisions ) {
	dshader_t		*in;
	cshader_t		*out;
	obfuscation_t	*obfuscationList;
	int				i, count;

	*shaderSubdivisions = NULL;

	in = ( dshader_t * )l->buffer;
	if ( l->length % sizeof( dshader_t ) ) {
		Com_Error( ERR_DROP, "CM_LoadMap: funny lump size in %s", cm.name );
	}
	count = l->length / sizeof( dshader_t );

	if (count < 1) {
		Com_Error (ERR_DROP, "Map with no shaders");
	}

	cm.shaders = Hunk_Alloc( count * sizeof( *cm.shaders ), h_dontcare);
	cm.numShaders = count;
	cm.fencemasks = NULL;

	*shaderSubdivisions = Hunk_AllocateTempMemory( count * sizeof( *shaderSubdivisions ) );
	obfuscationList = CM_SetupObfuscationMapping();

	out = cm.shaders;
	for ( i=0 ; i<count ; i++, in++, out++ ) {
		Q_strncpyz( out->shader, in->shader, sizeof( out->shader ) );
		out->contentFlags = LittleLong( in->contentFlags );
		out->surfaceFlags = LittleLong( in->surfaceFlags );
		out->mask = CM_GetFenceMask( in->fenceMaskImage );
		out->obfuscationWidthDensity = 0;
		if (out->contentFlags & CONTENTS_DONOTENTER) {
			CM_ObfuscationForShader(obfuscationList, out->shader, &out->obfuscationWidthDensity, &out->obfuscationHeightDensity);
		}
		( *shaderSubdivisions )[ i ] = LittleLong( in->subdivisions );
	}

	CM_ReleaseObfuscationMapping(obfuscationList);
}


/*
=================
CMod_LoadSubmodels
=================
*/
void CMod_LoadSubmodels( gamelump_t *l ) {
	dmodel_t	*in;
	cmodel_t	*out;
	int			i, j, count;
	int			*indexes;

	in = ( dmodel_t * )l->buffer;
	if (l->length % sizeof(*in))
		Com_Error( ERR_DROP, "CM_LoadMap: funny lump size in %s", cm.name );
	count = l->length / sizeof(*in);

	if (count < 1)
		Com_Error (ERR_DROP, "Map with no models");
	cm.cmodels = Hunk_Alloc( count * sizeof( *cm.cmodels ), h_dontcare);
	cm.numSubModels = count;

	if ( count > MAX_SUBMODELS ) {
		Com_Error( ERR_DROP, "MAX_SUBMODELS exceeded" );
	}

	for ( i=0 ; i<count ; i++, in++, out++)
	{
		out = &cm.cmodels[i];

		for (j=0 ; j<3 ; j++)
		{	// spread the mins / maxs by a pixel
			out->mins[j] = LittleFloat (in->mins[j]) - 1;
			out->maxs[j] = LittleFloat (in->maxs[j]) + 1;
		}

		if ( i == 0 ) {
			continue;	// world model doesn't need other info
		}

		// Only use the model as a broad phase when its bounds actually
		// contain the collision geometry. Inline models have no terrain.
		out->brushBoundsValid = qtrue;
		// make a "leaf" just to hold the model's brushes and surfaces
		out->leaf.numLeafBrushes = LittleLong( in->numBrushes );
		{
			int firstBrush = LittleLong( in->firstBrush );
			if ( out->leaf.numLeafBrushes < 0 || out->leaf.numLeafBrushes > cm.numBrushes || out->leaf.numLeafBrushes > INT_MAX / 4
				|| ( out->leaf.numLeafBrushes > 0 && ( firstBrush < 0 || firstBrush > cm.numBrushes - out->leaf.numLeafBrushes ) ) ) {
				Com_Error( ERR_DROP, "CMod_LoadSubmodels: bad brushes %i+%i (max %i)", firstBrush, out->leaf.numLeafBrushes, cm.numBrushes );
			}
			if( out->leaf.numLeafBrushes )
			{
				indexes = Hunk_Alloc( out->leaf.numLeafBrushes * 4, h_dontcare);
				out->leaf.firstLeafBrush = indexes - cm.leafbrushes;
				for( j = 0; j < out->leaf.numLeafBrushes; j++ ) {
					indexes[ j ] = firstBrush + j;
					const cbrush_t *brush = &cm.brushes[indexes[j]];
					for ( int k = 0; k < 3; ++k ) {
						if ( !( brush->bounds[0][k] >= out->mins[k] && brush->bounds[1][k] <= out->maxs[k] ) ) {
							out->brushBoundsValid = qfalse;
						}
					}
				}
			}
			else
			{
				out->leaf.firstLeafBrush = -1;
			}
		}

		out->leaf.numLeafSurfaces = LittleLong( in->numSurfaces );
		{
			int firstSurface = LittleLong( in->firstSurface );
			if ( out->leaf.numLeafSurfaces < 0 || out->leaf.numLeafSurfaces > cm.numSurfaces || out->leaf.numLeafSurfaces > INT_MAX / 4
				|| ( out->leaf.numLeafSurfaces > 0 && ( firstSurface < 0 || firstSurface > cm.numSurfaces - out->leaf.numLeafSurfaces ) ) ) {
				Com_Error( ERR_DROP, "CMod_LoadSubmodels: bad surfaces %i+%i (max %i)", firstSurface, out->leaf.numLeafSurfaces, cm.numSurfaces );
			}
			if( out->leaf.numLeafSurfaces )
			{
				indexes = Hunk_Alloc( out->leaf.numLeafSurfaces * 4, h_dontcare);
				out->leaf.firstLeafSurface = indexes - cm.leafsurfaces;
				for( j = 0; j < out->leaf.numLeafSurfaces; j++ ) {
					indexes[ j ] = firstSurface + j;
					if ( cm.surfaces[indexes[j]] ) {
						out->brushBoundsValid = qfalse;
					}
				}
			}
			else
			{
				out->leaf.firstLeafSurface = -1;
			}
		}
	}
}


/*
=================
CMod_LoadNodes

=================
*/
void CMod_LoadNodes( gamelump_t *l ) {
	dnode_t		*in;
	int			child;
	cNode_t		*out;
	int			i, j, count;

	in = ( dnode_t * )l->buffer;
	if (l->length % sizeof(*in))
		Com_Error( ERR_DROP, "CM_LoadMap: funny lump size in %s", cm.name );
	count = l->length / sizeof(*in);

	if (count < 1)
		Com_Error (ERR_DROP, "Map has no nodes");
	cm.nodes = Hunk_Alloc( count * sizeof( *cm.nodes ), h_dontcare);
	cm.numNodes = count;

	out = cm.nodes;

	for (i=0 ; i<count ; i++, out++, in++)
	{
		int planeNum = LittleLong( in->planeNum );
		if ( planeNum < 0 || planeNum >= cm.numPlanes ) {
			Com_Error( ERR_DROP, "CMod_LoadNodes: bad planeNum %i", planeNum );
		}
		out->plane = cm.planes + planeNum;
		for (j=0 ; j<2 ; j++)
		{
			child = LittleLong (in->children[j]);
			if ( child >= 0 ) {
				if ( child >= count ) {
					Com_Error( ERR_DROP, "CMod_LoadNodes: bad child node %i", child );
				}
			} else {
				int leaf = -1 - child;
				if ( leaf < 0 || leaf >= cm.numLeafs ) {
					Com_Error( ERR_DROP, "CMod_LoadNodes: bad child leaf %i", leaf );
				}
			}
			out->children[j] = child;
		}
	}
}

/*
=================
CM_BoundBrush

=================
*/
void CM_BoundBrush( cbrush_t *b ) {
	b->bounds[0][0] = -b->sides[0].plane->dist;
	b->bounds[1][0] = b->sides[1].plane->dist;

	b->bounds[0][1] = -b->sides[2].plane->dist;
	b->bounds[1][1] = b->sides[3].plane->dist;

	b->bounds[0][2] = -b->sides[4].plane->dist;
	b->bounds[1][2] = b->sides[5].plane->dist;
}


/*
=================
CMod_LoadBrushes

=================
*/
void CMod_LoadBrushes( gamelump_t *l ) {
	dbrush_t	*in;
	cbrush_t	*out;
	int			i, count;

	in = ( dbrush_t * )l->buffer;
	if (l->length % sizeof(*in)) {
		Com_Error( ERR_DROP, "CM_LoadMap: funny lump size in %s", cm.name );
	}
	count = l->length / sizeof(*in);

	cm.brushes = Hunk_Alloc( ( BOX_BRUSHES + count ) * sizeof( *cm.brushes ), h_dontcare);
	cm.numBrushes = count;

	out = cm.brushes;

	for ( i=0 ; i<count ; i++, out++, in++ ) {
		int firstSide = LittleLong(in->firstSide);
		int numSides = LittleLong(in->numSides);

		if ( firstSide < 0 || numSides < 6 || firstSide > cm.numBrushSides || numSides > cm.numBrushSides - firstSide ) {
			Com_Error( ERR_DROP, "CMod_LoadBrushes: bad brush sides %i+%i (max %i)", firstSide, numSides, cm.numBrushSides );
		}

		out->sides = cm.brushsides + firstSide;
		out->numsides = numSides;

		out->shaderNum = LittleLong( in->shaderNum );
		if ( out->shaderNum < 0 || out->shaderNum >= cm.numShaders ) {
			Com_Error( ERR_DROP, "CMod_LoadBrushes: bad shaderNum: %i", out->shaderNum );
		}
		out->contents = cm.shaders[out->shaderNum].contentFlags;

		CM_BoundBrush( out );
	}

}

/*
=================
CMod_LoadLeafs
=================
*/
void CMod_LoadLeafs( gamelump_t *l )
{
	int			i;
	cLeaf_t		*out;
	dleaf_t 	*in;
	int			count;

	in = ( dleaf_t * )l->buffer;
	if( l->length % sizeof( *in ) )
		Com_Error( ERR_DROP, "CM_LoadMap: funny lump size in %s", cm.name );
	count = l->length / sizeof(*in);

	if (count < 1)
		Com_Error (ERR_DROP, "Map with no leafs");

	cm.leafs = Hunk_Alloc( ( BOX_LEAFS + count ) * sizeof( *cm.leafs ), h_dontcare);
	cm.numLeafs = count;

	out = cm.leafs;
	for( i = 0; i<count; i++, in++, out++ )
	{
		out->cluster = LittleLong( in->cluster );
		out->area = LittleLong( in->area );
		out->firstLeafBrush = LittleLong( in->firstLeafBrush );
		out->numLeafBrushes = LittleLong( in->numLeafBrushes );
		out->firstLeafSurface = LittleLong( in->firstLeafSurface );
		out->numLeafSurfaces = LittleLong( in->numLeafSurfaces );
		out->firstLeafTerrain = LittleLong( in->firstTerraPatch );
		out->numLeafTerrains = LittleLong( in->numTerraPatches );

		if ( out->cluster < -1 || out->cluster >= 0x100000 )
			Com_Error( ERR_DROP, "CMod_LoadLeafs: bad cluster %i", out->cluster );
		if ( out->area < -1 || out->area >= MAX_MAP_AREAS )
			Com_Error( ERR_DROP, "CMod_LoadLeafs: bad area %i", out->area );

		if( out->cluster >= cm.numClusters )
			cm.numClusters = out->cluster + 1;
		if( out->area >= cm.numAreas )
			cm.numAreas = out->area + 1;
	}

	cm.areas = Hunk_Alloc( cm.numAreas * sizeof( *cm.areas ), h_dontcare);
	cm.areaPortals = Hunk_Alloc( cm.numAreas * cm.numAreas * sizeof( *cm.areaPortals ), h_dontcare);
}

/*
=================
CMod_LoadLeafsOld
=================
*/
void CMod_LoadLeafsOld( gamelump_t *l )
{
	int				i;
	cLeaf_t			*out;
	dleaf_t_ver17 	*in;
	int				count;

	in = ( dleaf_t_ver17 * )l->buffer;
	if( l->length % sizeof( *in ) )
		Com_Error( ERR_DROP, "CM_LoadMap: funny lump size in %s", cm.name );
	count = l->length / sizeof( *in );

	if( count < 1 )
		Com_Error( ERR_DROP, "Map with no leafs" );

	cm.leafs = Hunk_Alloc( ( BOX_LEAFS + count ) * sizeof( *cm.leafs ), h_dontcare);
	cm.numLeafs = count;

	out = cm.leafs;
	for( i = 0; i<count; i++, in++, out++ )
	{
		out->cluster = LittleLong( in->cluster );
		out->area = LittleLong( in->area );
		out->firstLeafBrush = LittleLong( in->firstLeafBrush );
		out->numLeafBrushes = LittleLong( in->numLeafBrushes );
		out->firstLeafSurface = LittleLong( in->firstLeafSurface );
		out->numLeafSurfaces = LittleLong( in->numLeafSurfaces );

		if ( out->cluster < -1 || out->cluster >= 0x100000 )
			Com_Error( ERR_DROP, "CMod_LoadLeafsOld: bad cluster %i", out->cluster );
		if ( out->area < -1 || out->area >= MAX_MAP_AREAS )
			Com_Error( ERR_DROP, "CMod_LoadLeafsOld: bad area %i", out->area );

		if( out->cluster >= cm.numClusters )
			cm.numClusters = out->cluster + 1;
		if( out->area >= cm.numAreas )
			cm.numAreas = out->area + 1;
	}

	cm.areas = Hunk_Alloc( cm.numAreas * sizeof( *cm.areas ), h_dontcare);
	cm.areaPortals = Hunk_Alloc( cm.numAreas * cm.numAreas * sizeof( *cm.areaPortals ), h_dontcare);
}

/*
=================
CMod_LoadPlanes
=================
*/
void CMod_LoadPlanes( gamelump_t *l )
{
	int			i, j;
	cplane_t	*out;
	dplane_t 	*in;
	int			count;
	int			bits;

	in = ( dplane_t * )l->buffer;
	if( l->length % sizeof( *in ) )
		Com_Error( ERR_DROP, "CM_LoadMap: funny lump size in %s", cm.name );
	count = l->length / sizeof( *in );

	if (count < 1)
		Com_Error (ERR_DROP, "Map with no planes");
	cm.planes = Hunk_Alloc( ( BOX_PLANES + count ) * sizeof( *cm.planes ), h_dontcare);
	cm.numPlanes = count;

	out = cm.planes;

	for ( i=0 ; i<count ; i++, in++, out++)
	{
		bits = 0;
		for (j=0 ; j<3 ; j++)
		{
			out->normal[j] = LittleFloat (in->normal[j]);
			if (out->normal[j] < 0)
				bits |= 1<<j;
		}

		out->dist = LittleFloat (in->dist);
		out->type = PlaneTypeForNormal( out->normal );
		out->signbits = bits;
	}
}

/*
=================
CMod_LoadLeafBrushes
=================
*/
void CMod_LoadLeafBrushes( gamelump_t *l )
{
	int			i;
	int			*out;
	int		 	*in;
	int			count;

	in = ( int * )l->buffer;
	if( l->length % sizeof( *in ) )
		Com_Error( ERR_DROP, "CM_LoadMap: funny lump size in %s", cm.name );
	count = l->length / sizeof(*in);

	cm.leafbrushes = Hunk_Alloc( (count + BOX_BRUSHES) * sizeof( *cm.leafbrushes ), h_dontcare);
	cm.numLeafBrushes = count;

	out = cm.leafbrushes;

	for ( i=0 ; i<count ; i++, in++, out++) {
		*out = LittleLong( *in );
	}
}

/*
=================
CMod_LoadLeafSurfaces
=================
*/
void CMod_LoadLeafSurfaces( gamelump_t *l )
{
	int			i;
	int			*out;
	int		 	*in;
	int			count;

	in = ( int * )l->buffer;
	if( l->length % sizeof( *in ) )
		Com_Error( ERR_DROP, "CM_LoadMap: funny lump size in %s", cm.name );
	count = l->length / sizeof(*in);

	cm.leafsurfaces = Hunk_Alloc( count * sizeof( *cm.leafsurfaces ), h_dontcare);
	cm.numLeafSurfaces = count;

	out = cm.leafsurfaces;

	for ( i=0 ; i<count ; i++, in++, out++) {
		*out = LittleLong (*in);
	}
}

/*
=================
CMod_LoadSideEquations
=================
*/
void CMod_LoadSideEquations( gamelump_t *l )
{
	int					i, j;
	int					count;
	dsideequation_t		*out;
	dsideequation_t		*in;

	in = ( dsideequation_t * )l->buffer;
	if( l->length % sizeof( *in ) ) {
		Com_Error( ERR_DROP, "CM_LoadMap: funny lump size in %s", cm.name );
	}
	count = l->length / sizeof( *in );

	if( !count )
	{
		cm.numSideEquations = 0;
		cm.sideequations = NULL;
		return;
	}

	cm.sideequations = Hunk_Alloc( count * sizeof( *cm.sideequations ), h_dontcare);
	cm.numSideEquations = count;

	out = cm.sideequations;

	for( i = 0; i<count; i++, in++, out++ ) {
		for( j = 0; j < 4; j++ ) {
			out->fSeq[ j ] = LittleFloat( in->fSeq[ j ] );
			out->fTeq[ j ] = LittleFloat( in->fTeq[ j ] );
		}
	}
}

/*
=================
CMod_LoadBrushSides
=================
*/
void CMod_LoadBrushSides( gamelump_t *l )
{
	int				i;
	cbrushside_t	*out;
	dbrushside_t 	*in;
	int				count;
	int				num;

	in = ( dbrushside_t * )l->buffer;
	if( l->length % sizeof( *in ) ) {
		Com_Error( ERR_DROP, "CM_LoadMap: funny lump size in %s", cm.name );
	}
	count = l->length / sizeof(*in);

	cm.brushsides = Hunk_Alloc( ( BOX_SIDES + count ) * sizeof( *cm.brushsides ), h_dontcare);
	cm.numBrushSides = count;

	out = cm.brushsides;

	for ( i=0 ; i<count ; i++, in++, out++) {
		num = LittleLong( in->planeNum );
		if ( num < 0 || num >= cm.numPlanes ) {
			Com_Error( ERR_DROP, "CMod_LoadBrushSides: bad planeNum: %i", num );
		}
		out->plane = &cm.planes[num];
		out->shaderNum = LittleLong( in->shaderNum );
		if ( out->shaderNum < 0 || out->shaderNum >= cm.numShaders ) {
			Com_Error( ERR_DROP, "CMod_LoadBrushSides: bad shaderNum: %i", out->shaderNum );
		}
		out->surfaceFlags = cm.shaders[out->shaderNum].surfaceFlags;

		num = LittleLong( in->equationNum );
		if( num ) {
			if ( num < 0 || num >= cm.numSideEquations ) {
				Com_Error( ERR_DROP, "CMod_LoadBrushSides: bad equationNum: %i", num );
			}
			out->pEq = &cm.sideequations[ num ];
		} else {
			out->pEq = NULL;
		}
	}
}


/*
=================
CMod_LoadEntityString
=================
*/
void CMod_LoadEntityString( gamelump_t *l ) {
	cm.entityString = Hunk_Alloc( l->length, h_dontcare);
	cm.numEntityChars = l->length;
	Com_Memcpy( cm.entityString, l->buffer, l->length );
}

/*
=================
CMod_LoadVisibility
=================
*/
#define	VIS_HEADER	8
void CMod_LoadVisibility( gamelump_t *l ) {
	int		len;
	int		leafClusters;
	size_t	minClusterBytes;
	byte	*buf;

	leafClusters = cm.numClusters;
    len = l->length;
	if ( !len ) {
		cm.clusterBytes = ( cm.numClusters + 31 ) & ~31;
		if ( cm.clusterBytes < ( ( cm.numClusters + 7 ) >> 3 ) ) {
			cm.clusterBytes = ( cm.numClusters + 7 ) >> 3;
		}
		cm.visibility = Hunk_Alloc( cm.clusterBytes > 0 ? cm.clusterBytes : 1, h_dontcare);
		Com_Memset( cm.visibility, 255, cm.clusterBytes > 0 ? cm.clusterBytes : 1 );
		return;
	}
	if ( len < VIS_HEADER ) {
		Com_Error( ERR_DROP, "CMod_LoadVisibility: lump too small (%i)", len );
	}
	buf = ( byte * )l->buffer;

	cm.vised = qtrue;
	cm.visibility = Hunk_Alloc( len, h_dontcare);
	cm.numClusters = LittleLong( ( ( int * )buf )[ 0 ] );
	cm.clusterBytes = LittleLong( ( ( int * )buf )[ 1 ] );
	minClusterBytes = ( cm.numClusters > 0 ) ? ( ( (size_t)cm.numClusters + 7u ) >> 3 ) : 0u;
	if ( cm.numClusters < 0 || cm.numClusters > 0x100000 || cm.numClusters < leafClusters
		|| cm.clusterBytes < 0 || (size_t)cm.clusterBytes < minClusterBytes
		|| ( cm.clusterBytes > 0 && (size_t)cm.numClusters > (size_t)( len - VIS_HEADER ) / (size_t)cm.clusterBytes ) ) {
		Com_Error( ERR_DROP, "CMod_LoadVisibility: bad visibility header (%i x %i, leafClusters %i, len %i)",
			cm.numClusters, cm.clusterBytes, leafClusters, len );
	}
	Com_Memcpy( cm.visibility, buf + VIS_HEADER, len - VIS_HEADER );
}

//==================================================================


/*
=================
CMod_LoadPatches
=================
*/
#define	MAX_PATCH_VERTS		1024
// Added in Reloaded: the finest a curve only bullets collide with is built, and what else
// a curve can stop (players, monsters, vehicles, triggers)
#define	SHOT_CURVE_SUBDIVISIONS	4
#define	CURVE_MOVE_CONTENTS		( CONTENTS_SOLID | CONTENTS_PLAYERCLIP | CONTENTS_MONSTERCLIP | CONTENTS_VEHICLECLIP \
								| CONTENTS_FENCE | CONTENTS_BBOX | CONTENTS_UNKNOWN2 | CONTENTS_NOBOTCLIP | CONTENTS_TRIGGER )
void CMod_LoadPatches( gamelump_t *surfs, gamelump_t *verts, int *shaderSubdivisions ) {
	drawVert_t	*dv, *dv_p;
	dsurface_t	*in;
	int			count;
	int			i, j;
	int			c;
	cPatch_t	*patch;
	vec3_t		points[MAX_PATCH_VERTS];
	int			width, height;
	int			shaderNum;
	int			numVerts, firstVert;
	char		tempName[MAX_QPATH + 1];

	in = ( dsurface_t * )surfs->buffer;
	if( surfs->length % sizeof( *in ) )
		Com_Error( ERR_DROP, "CM_LoadMap: funny lump size in %s", cm.name );
	cm.numSurfaces = count = surfs->length / sizeof(*in);
	cm.surfaces = Hunk_Alloc( cm.numSurfaces * sizeof( cm.surfaces[0] ), h_dontcare);
	memset( cm.surfaces, 0, cm.numSurfaces * sizeof( cm.surfaces[ 0 ] ) );

	dv = ( drawVert_t * )verts->buffer;
	if( verts->length % sizeof( *dv ) )
		Com_Error( ERR_DROP, "CM_LoadMap: funny lump size in %s", cm.name );
	numVerts = verts->length / sizeof( *dv );

	// scan through all the surfaces, but only load patches,
	// not planar faces
	for ( i = 0 ; i < count ; i++, in++ ) {
		if ( LittleLong( in->surfaceType ) != MST_PATCH ) {
			assert(cm.surfaces[ i ] == 0);
			continue;		// ignore other surfaces
		}

		shaderNum = LittleLong( in->shaderNum );
		if ( shaderNum < 0 || shaderNum >= cm.numShaders ) {
			Com_Error( ERR_DROP, "CMod_LoadPatches: bad shaderNum %i", shaderNum );
		}
		if( !( cm.shaders[ shaderNum ].contentFlags & CONTENTS_SOLID ) &&
			!( cm.shaders[ shaderNum ].contentFlags & MASK_CLICK ) )
		{
			cm.surfaces[ i ] = NULL;
			continue;
		}

		cm.surfaces[ i ] = patch = Hunk_Alloc( sizeof( *patch ), h_dontcare);
		assert( cm.surfaces[ i ] != ( cPatch_t * )0 );
		assert( cm.surfaces[ i ] != ( cPatch_t * )0x4 );

		// load the full drawverts onto the stack
		width = LittleLong( in->patchWidth );
		height = LittleLong( in->patchHeight );
		if ( width <= 0 || height <= 0 || width > MAX_PATCH_VERTS || height > MAX_PATCH_VERTS ) {
			Com_Error( ERR_DROP, "ParseMesh: bad patch dimensions %ix%i", width, height );
		}
		c = width * height;
		if ( c > MAX_PATCH_VERTS ) {
			Com_Error( ERR_DROP, "ParseMesh: MAX_PATCH_VERTS" );
		}

		firstVert = LittleLong( in->firstVert );
		if ( firstVert < 0 || firstVert > numVerts || c > numVerts - firstVert ) {
			Com_Error( ERR_DROP, "CMod_LoadPatches: bad vertex range %i+%i (max %i)", firstVert, c, numVerts );
		}

		dv_p = dv + firstVert;
		for ( j = 0 ; j < c ; j++, dv_p++ ) {
			points[j][0] = LittleFloat( dv_p->xyz[0] );
			points[j][1] = LittleFloat( dv_p->xyz[1] );
			points[j][2] = LittleFloat( dv_p->xyz[2] );
		}

		shaderNum = LittleLong( in->shaderNum );
		patch->shaderNum = shaderNum;
		patch->contents = cm.shaders[ shaderNum ].contentFlags;
		patch->surfaceFlags = cm.shaders[ shaderNum ].surfaceFlags;

		patch->subdivisions = shaderSubdivisions[ shaderNum ];
		if( patch->subdivisions < MIN_MAP_SUBDIVISIONS ) {
			// Changed in Reloaded
			//  A curve only bullets collide with (weapon clip) is built as finely as its shader
			//  asks, to SHOT_CURVE_SUBDIVISIONS, when that fits the collision limits: at 16 its
			//  straight pieces cut up to 13 units inside the curve drawn, and The Bridge's arches
			//  stopped bullets in the opening they show. Curves that block a player stay stock.
			const float fine = Q_max( patch->subdivisions, SHOT_CURVE_SUBDIVISIONS );

			if( ( patch->contents & CONTENTS_WEAPONCLIP ) && !( patch->contents & CURVE_MOVE_CONTENTS )
				&& CM_PatchSubdivisionsFit( width, height, points, fine ) ) {
				patch->subdivisions = fine;
			} else {
				patch->subdivisions = MIN_MAP_SUBDIVISIONS;
			}
		}

		// create the internal facet structure
		patch->pc = CM_GeneratePatchCollide( width, height, points, patch->subdivisions );

		Com_sprintf(tempName, sizeof(tempName), "s%d", i);
		UI_LoadResource(tempName);
	}

	Hunk_FreeTempMemory( shaderSubdivisions );
}

/*
=================
CMod_LoadTerrain
=================
*/
void CMod_LoadTerrain( gamelump_t *lump ) {
	int				numTerraPatches;
	int				i;
	cTerraPatch_t	*terraPatches;

	if( !lump->length )
		return;

	terraPatches = ( cTerraPatch_t * )lump->buffer;
	if( lump->length % sizeof( *terraPatches ) )
		Com_Error( ERR_DROP, "CM_LoadMap: funny lump size in %s", cm.name );
	numTerraPatches = lump->length / sizeof( *terraPatches );
	cm.numTerrain = numTerraPatches;
	cm.terrain = ( cTerrain_t * )Hunk_Alloc( cm.numTerrain * sizeof( cm.terrain[ 0 ] ), h_dontcare);

	// Prepare collision
	CM_PrepareGenerateTerrainCollide();

	for( i = 0; i < numTerraPatches; i++ ) {
		CM_SwapTerraPatch(&terraPatches[i]);
		if ( terraPatches[ i ].iShader < 0 || terraPatches[ i ].iShader >= cm.numShaders ) {
			Com_Error( ERR_DROP, "CMod_LoadTerrain: bad shaderNum %i", terraPatches[ i ].iShader );
		}
		// Generate collision
		CM_GenerateTerrainCollide( &terraPatches[ i ], &cm.terrain[ i ].tc );
		cm.terrain[ i ].contents = cm.shaders[ terraPatches[ i ].iShader ].contentFlags;
		cm.terrain[ i ].surfaceFlags = cm.shaders[ terraPatches[ i ].iShader ].surfaceFlags;
		cm.terrain[ i ].shaderNum = terraPatches[ i ].iShader;
	}
}

/*
=================
CMod_LoadTerrainIndexes
=================
*/
void CMod_LoadTerrainIndexes( gamelump_t *lump ) {
	int		i;
	short	*in;

	if( !lump->length ) {
		cm.numLeafTerrains = 0;
		cm.leafterrains = NULL;
		return;
	}

	if( lump->length % sizeof( short ) ) {
		Com_Error( ERR_DROP, "CMod_LoadTerrainIndexes: funny lump size" );
	}

	cm.numLeafTerrains = lump->length / sizeof( short );
	cm.leafterrains = ( cTerrain_t ** )Hunk_Alloc( cm.numLeafTerrains * sizeof( cTerrain_t * ), h_dontcare);

	in = ( short * )lump->buffer;

	for( i = 0; i < cm.numLeafTerrains; i++, in++ )
	{
		int idx = LittleShort( *in );
		if ( idx < 0 || idx >= cm.numTerrain ) {
			Com_Error( ERR_DROP, "CMod_LoadTerrainIndexes: bad terrain index %i (max %i)", idx, cm.numTerrain );
		}
		cm.leafterrains[ i ] = &cm.terrain[ idx ];
	}
}

//==================================================================

unsigned CM_Checksum( dheader_t *header ) {
	/*
	unsigned checksums[16];
	checksums[0] = CM_LumpChecksum(&header->lumps[LUMP_SHADERS]);
	checksums[1] = CM_LumpChecksum(&header->lumps[LUMP_LEAFS]);
	checksums[2] = CM_LumpChecksum(&header->lumps[LUMP_LEAFBRUSHES]);
	checksums[3] = CM_LumpChecksum(&header->lumps[LUMP_LEAFSURFACES]);
	checksums[4] = CM_LumpChecksum(&header->lumps[LUMP_PLANES]);
	checksums[5] = CM_LumpChecksum(&header->lumps[LUMP_BRUSHSIDES]);
	checksums[6] = CM_LumpChecksum(&header->lumps[LUMP_BRUSHES]);
	checksums[7] = CM_LumpChecksum(&header->lumps[LUMP_MODELS]);
	checksums[8] = CM_LumpChecksum(&header->lumps[LUMP_NODES]);
	checksums[9] = CM_LumpChecksum(&header->lumps[LUMP_SURFACES]);
	checksums[10] = CM_LumpChecksum(&header->lumps[LUMP_DRAWVERTS]);

	return LittleLong(Com_BlockChecksum(checksums, 11 * 4));
	*/
	return LittleLong(header->checksum);
}

/*
==================
CM_LoadLump

Loads a lump from the BSP file
==================
*/
static int cm_fileLength;

int CM_LoadLump( fileHandle_t handle, lump_t *lump, gamelump_t *glump, int size )
{
	glump->buffer = NULL;
	glump->length = lump->filelen;

	if ( lump->filelen < 0 ||
		(lump->filelen > 0 && (lump->fileofs < 0 || lump->fileofs > cm_fileLength || lump->filelen > cm_fileLength - lump->fileofs)) ) {
		Com_Error( ERR_DROP, "CM_LoadLump: lump out of bounds (%i+%i > %i)", lump->fileofs, lump->filelen, cm_fileLength );
	}

	if( lump->filelen ) {
		glump->buffer = Hunk_AllocateTempMemory( lump->filelen );

		if( FS_Seek( handle, lump->fileofs, FS_SEEK_SET ) < 0 ) {
			Com_Error( ERR_DROP, "CM_LoadLump: Error seeking to lump." );
		}

		if( FS_Read( glump->buffer, lump->filelen, handle ) != (size_t)lump->filelen ) {
			Com_Error( ERR_DROP, "CM_LoadLump: short read for lump." );
		}

		if( size ) {
			return lump->filelen / size;
		}
	}

	return 0;
}

/*
==================
CM_FreeLump

Free a previously allocated lump
==================
*/
void CM_FreeLump( gamelump_t *lump )
{
	if( lump->buffer )
	{
		Hunk_FreeTempMemory( lump->buffer );
		lump->buffer = NULL;
		lump->length = 0;
	}
}

#define _R( id ) UI_LoadResource( "*" #id )

/*
==================
CM_LoadMap

Loads in the map and all submodels
==================
*/
void CM_LoadMap( const char *name, qboolean clientload, int *checksum ) {
	gamelump_t		lump, lump2;
	int				*shaderSubdivisions;
	int				i;
	dheader_t		header;
	int				length;
	fileHandle_t	h;
	static unsigned	last_checksum;

	if ( !name || !name[0] ) {
		Com_Error( ERR_DROP, "CM_LoadMap: NULL name" );
	}

#ifndef BSPC
	cm_noAreas = Cvar_Get( "cm_noAreas", "0", CVAR_CHEAT );
	cm_noCurves = Cvar_Get( "cm_noCurves", "0", CVAR_CHEAT );
	cm_playerCurveClip = Cvar_Get( "cm_playerCurveClip", "1", CVAR_ARCHIVE | CVAR_CHEAT );
	cm_FCMcacheall = Cvar_Get( "cm_FCMcacheall", "0", CVAR_CHEAT );
	cm_FCMdebug = Cvar_Get( "cm_FCMdebug", "0", CVAR_CHEAT );
	cm_ter_usesphere = Cvar_Get( "cm_ter_usesphere", "1", CVAR_CHEAT );
	cm_debugSurfaceUpdate = Cvar_Get( "r_debugSurfaceUpdate", "1", 0 );
#endif
	Com_DPrintf( "CM_LoadMap( %s, %i )\n", name, clientload );

	if ( !strcmp( cm.name, name ) && clientload ) {
		*checksum = last_checksum;
		return;
	}

	// free old stuff
	Com_Memset( &cm, 0, sizeof( cm ) );
	CM_ClearLevelPatches();
	CM_BumpMapGen();

	if ( !name[0] ) {
		cm.numLeafs = 1;
		cm.numClusters = 1;
		cm.numAreas = 1;
		cm.cmodels = Hunk_Alloc( sizeof( *cm.cmodels ), h_dontcare);
		*checksum = 0;
		return;
	}

	// clear aliases
	Alias_Clear();

	//
	// load the file
	//
#ifndef BSPC
	length = FS_FOpenFileRead( name, &h, qtrue, qtrue );
#else
	length = LoadQuakeFile((quakefile_t *) name, (void **)&buf);
#endif

	if( length < (int)sizeof( dheader_t ) ) {
		if ( length >= 0 ) {
			FS_FCloseFile( h );
		}
		Com_Error( ERR_DROP, "Couldn't load %s", name );
	}
	cm_fileLength = length;

	if ( FS_Read( &header, sizeof( dheader_t ), h ) != sizeof( dheader_t ) ) {
		FS_FCloseFile( h );
		Com_Error( ERR_DROP, "Couldn't read header of %s", name );
	}

	last_checksum = LittleLong(header.checksum);
	*checksum = last_checksum;

	for (i=0 ; i<sizeof(dheader_t)/4 ; i++) {
		((int *)&header)[i] = LittleLong ( ((int *)&header)[i]);
	}

	if ( header.version < BSP_MIN_VERSION || header.version > BSP_MAX_VERSION ) {
		Com_Error (ERR_DROP, "CM_LoadMap: %s has wrong version number (%i should be between %i and %i)"
		, name, header.version, BSP_MIN_VERSION, BSP_MAX_VERSION );
	}

	cmod_base = ( byte * )&header;

	// load into heap
	_R( 0 );
	CM_LoadLump( h, Q_GetLumpByVersion( &header, LUMP_SHADERS ), &lump, 0);
	_R( 1 );
	CMod_LoadShaders( &lump, &shaderSubdivisions );
	_R( 2 );
	CM_FreeLump( &lump );
	_R( 3 );
	CM_LoadLump( h, Q_GetLumpByVersion( &header, LUMP_PLANES ), &lump, 0 );
	_R( 4 );
	CMod_LoadPlanes( &lump );
	_R( 5 );
	CM_FreeLump( &lump );
	_R( 6 );
	CM_LoadLump( h, Q_GetLumpByVersion( &header, LUMP_SURFACES ), &lump, 0 );
	_R( 7 );
	CM_LoadLump( h, Q_GetLumpByVersion( &header, LUMP_DRAWVERTS ), &lump2, 0 );
	_R( 8 );
	CMod_LoadPatches( &lump, &lump2, shaderSubdivisions );
	_R( 9 );
	CM_FreeLump( &lump2 );
	_R( 10 );
	CM_FreeLump( &lump );
	_R( 11 );
	cm.numLeafBrushes = CM_LoadLump( h, Q_GetLumpByVersion( &header, LUMP_LEAFBRUSHES ), &lump, sizeof( int ) );
	_R( 12 );
	CMod_LoadLeafBrushes( &lump );
	_R( 13 );
	CM_FreeLump( &lump );
	_R( 14 );
	CM_LoadLump( h, Q_GetLumpByVersion( &header, LUMP_LEAFSURFACES ), &lump, 0 );
	_R( 15 );
	CMod_LoadLeafSurfaces( &lump );
	_R( 16 );
	CM_FreeLump( &lump );
	_R( 17 );
	CM_LoadLump( h, Q_GetLumpByVersion( &header, LUMP_LEAFS ), &lump, 0 );
	_R( 18 );
	if( header.version >= 18 ) {
		CMod_LoadLeafs( &lump );
	} else {
		CMod_LoadLeafsOld( &lump );
	}
	_R( 19 );
	CM_FreeLump( &lump );
	_R( 20 );
	CM_LoadLump( h, Q_GetLumpByVersion( &header, LUMP_NODES ), &lump, 0 );
	_R( 21 );
	CMod_LoadNodes( &lump );
	_R( 22 );
	CM_FreeLump( &lump );
	_R( 23 );
	g_iNumSideEquations = CM_LoadLump( h, Q_GetLumpByVersion( &header, LUMP_SIDEEQUATIONS ), &lump, 32 );
	_R( 24 );
	CMod_LoadSideEquations( &lump );
	_R( 25 );
	CM_FreeLump( &lump );
	_R( 26 );
	CM_LoadLump( h, Q_GetLumpByVersion( &header, LUMP_BRUSHSIDES ), &lump, 0 );
	_R( 27 );
	CMod_LoadBrushSides( &lump );
	_R( 28 );
	CM_FreeLump( &lump );
	_R( 29 );
	CM_LoadLump( h, Q_GetLumpByVersion( &header, LUMP_BRUSHES ), &lump, 0 );
	_R( 30 );
	CMod_LoadBrushes( &lump );
	_R( 31 );
	CM_FreeLump( &lump );
	_R( 32 );
	CM_LoadLump( h, Q_GetLumpByVersion( &header, LUMP_MODELS ), &lump, 0 );
	_R( 33 );
	CMod_LoadSubmodels( &lump );
	_R( 34 );
	CM_FreeLump( &lump );
	_R( 35 );
	CM_LoadLump( h, Q_GetLumpByVersion( &header, LUMP_ENTITIES ), &lump, 0 );
	_R( 36 );
	CMod_LoadEntityString( &lump );
	_R( 37 );
	CM_FreeLump( &lump );
	_R( 38 );
	CM_LoadLump( h, Q_GetLumpByVersion( &header, LUMP_VISIBILITY ), &lump, 0 );
	_R( 39 );
	CMod_LoadVisibility( &lump );
	_R( 40 );
	CM_FreeLump( &lump );
	_R( 41 );
	CM_LoadLump( h, Q_GetLumpByVersion( &header, LUMP_TERRAIN ), &lump, 0 );
	_R( 42 );
	CMod_LoadTerrain( &lump );
	_R( 43 );
	CM_FreeLump( &lump );
	_R( 44 );
	CM_LoadLump( h, Q_GetLumpByVersion( &header, LUMP_TERRAININDEXES ), &lump, 0 );
	_R( 45 );
	CMod_LoadTerrainIndexes( &lump );
	_R( 46 );
	CM_FreeLump( &lump );
	// Validate all leaf spans and brush/surface/terrain indices before static-model processing or caching.
	CM_ValidateLeafReferences();
	// Added in Reloaded
	CM_BumpMapGen();
	CM_LoadLump( h, Q_GetLumpByVersion( &header, LUMP_STATICMODELDEF ), &lump, 0 );
	CMod_LoadStaticModels( &lump );
	CM_FreeLump( &lump );
	_R( 47 );
	FS_FCloseFile( h );
	_R( 48 );
	CM_BumpMapGen();
	CM_BuildTraceCaches();
	_R( 49 );
	CM_FloodAreaConnections();
	_R( 50 );

	// allow this to be cached if it is loaded by the server
	if ( !clientload ) {
		Q_strncpyz( cm.name, name, sizeof( cm.name ) );
	}

	_R( 51 );
}

static void CM_ValidateLeafReferences( void ) {
	int i, k;

	for ( i = 0; i < cm.numLeafs; i++ ) {
		cLeaf_t *leaf = &cm.leafs[i];

		if ( leaf->numLeafBrushes < 0 || ( leaf->numLeafBrushes > 0
			&& ( leaf->firstLeafBrush < 0 || leaf->firstLeafBrush > cm.numLeafBrushes
				|| leaf->numLeafBrushes > cm.numLeafBrushes - leaf->firstLeafBrush ) ) ) {
			Com_Error( ERR_DROP, "CM_ValidateLeafReferences: leaf %i bad brush span %lld+%i (max %i)",
				i, (long long)leaf->firstLeafBrush, leaf->numLeafBrushes, cm.numLeafBrushes );
		}
		for ( k = 0; k < leaf->numLeafBrushes; k++ ) {
			int bi = cm.leafbrushes[ leaf->firstLeafBrush + k ];
			if ( (unsigned)bi >= (unsigned)cm.numBrushes ) {
				Com_Error( ERR_DROP, "CM_ValidateLeafReferences: leaf %i bad brush index %i (max %i)",
					i, bi, cm.numBrushes );
			}
		}

		if ( leaf->numLeafSurfaces < 0 || ( leaf->numLeafSurfaces > 0
			&& ( leaf->firstLeafSurface < 0 || leaf->firstLeafSurface > cm.numLeafSurfaces
				|| leaf->numLeafSurfaces > cm.numLeafSurfaces - leaf->firstLeafSurface ) ) ) {
			Com_Error( ERR_DROP, "CM_ValidateLeafReferences: leaf %i bad surface span %lld+%i (max %i)",
				i, (long long)leaf->firstLeafSurface, leaf->numLeafSurfaces, cm.numLeafSurfaces );
		}
		for ( k = 0; k < leaf->numLeafSurfaces; k++ ) {
			int si = cm.leafsurfaces[ leaf->firstLeafSurface + k ];
			if ( (unsigned)si >= (unsigned)cm.numSurfaces ) {
				Com_Error( ERR_DROP, "CM_ValidateLeafReferences: leaf %i bad surface index %i (max %i)",
					i, si, cm.numSurfaces );
			}
		}

		if ( leaf->numLeafTerrains < 0 || ( leaf->numLeafTerrains > 0
			&& ( leaf->firstLeafTerrain < 0 || leaf->firstLeafTerrain > cm.numLeafTerrains
				|| leaf->numLeafTerrains > cm.numLeafTerrains - leaf->firstLeafTerrain ) ) ) {
			Com_Error( ERR_DROP, "CM_ValidateLeafReferences: leaf %i bad terrain span %i+%i (max %i)",
				i, leaf->firstLeafTerrain, leaf->numLeafTerrains, cm.numLeafTerrains );
		}
	}
}

/*
==================
CM_BuildTraceCaches

Precompute per-brush axial-first-6 fast-path flags and flat per-leaf
compact brush/patch AABB slices so leaf trace paths share one validated
representation and avoid pointer chasing during culling.
==================
*/
#define CM_MAX_COMPACT_CACHE_BYTES (64u * 1024u * 1024u)

static void CM_BuildTraceCaches( void ) {
	const size_t maxCompactBrushes = CM_MAX_COMPACT_CACHE_BYTES / sizeof( cLeafBrushCompact_t );
	const size_t maxCompactPatches = CM_MAX_COMPACT_CACHE_BYTES / sizeof( cLeafPatchCompact_t );
	size_t totalB = 0, totalP = 0;
	int i, k;

	for ( i = 0; i < cm.numBrushes; i++ ) {
		cbrush_t *b = &cm.brushes[i];
		b->axialFirst6 = qfalse;
		if ( b->numsides >= 6 ) {
			const cplane_t *p0 = b->sides[0].plane, *p1 = b->sides[1].plane;
			const cplane_t *p2 = b->sides[2].plane, *p3 = b->sides[3].plane;
			const cplane_t *p4 = b->sides[4].plane, *p5 = b->sides[5].plane;
			if ( p0->normal[0] == -1.0f && p0->normal[1] == 0.0f && p0->normal[2] == 0.0f &&
				 p0->signbits == 1 && p0->dist == -b->bounds[0][0] &&
				 p1->normal[0] ==  1.0f && p1->normal[1] == 0.0f && p1->normal[2] == 0.0f &&
				 p1->signbits == 0 && p1->dist ==  b->bounds[1][0] &&
				 p2->normal[0] ==  0.0f && p2->normal[1] == -1.0f && p2->normal[2] == 0.0f &&
				 p2->signbits == 2 && p2->dist == -b->bounds[0][1] &&
				 p3->normal[0] ==  0.0f && p3->normal[1] ==  1.0f && p3->normal[2] == 0.0f &&
				 p3->signbits == 0 && p3->dist ==  b->bounds[1][1] &&
				 p4->normal[0] ==  0.0f && p4->normal[1] ==  0.0f && p4->normal[2] == -1.0f &&
				 p4->signbits == 4 && p4->dist == -b->bounds[0][2] &&
				 p5->normal[0] ==  0.0f && p5->normal[1] ==  0.0f && p5->normal[2] ==  1.0f &&
				 p5->signbits == 0 && p5->dist ==  b->bounds[1][2] ) {
				b->axialFirst6 = qtrue;
			}
		}
	}

	for ( i = 0; i < cm.numLeafs; i++ ) {
		cLeaf_t *leaf = &cm.leafs[i];
		if ( (size_t)leaf->numLeafBrushes > maxCompactBrushes - totalB ) {
			Com_Error( ERR_DROP, "CM_BuildTraceCaches: compact brush cache exceeds limit" );
		}
		totalB += (size_t)leaf->numLeafBrushes;
		for ( k = 0; k < leaf->numLeafSurfaces; k++ ) {
			int si = cm.leafsurfaces[ leaf->firstLeafSurface + k ];
			if ( cm.surfaces[si] && cm.surfaces[si]->pc ) {
				if ( totalP >= maxCompactPatches ) {
					Com_Error( ERR_DROP, "CM_BuildTraceCaches: compact patch cache exceeds limit" );
				}
				totalP++;
			}
		}
	}
	for ( i = 0; i < cm.numSubModels; i++ ) {
		cLeaf_t *leaf = &cm.cmodels[i].leaf;
		if ( (size_t)leaf->numLeafBrushes > maxCompactBrushes - totalB ) {
			Com_Error( ERR_DROP, "CM_BuildTraceCaches: compact brush cache exceeds limit" );
		}
		totalB += (size_t)leaf->numLeafBrushes;
		for ( k = 0; k < leaf->numLeafSurfaces; k++ ) {
			int si = cm.leafsurfaces[ leaf->firstLeafSurface + k ];
			if ( cm.surfaces[si] && cm.surfaces[si]->pc ) {
				if ( totalP >= maxCompactPatches ) {
					Com_Error( ERR_DROP, "CM_BuildTraceCaches: compact patch cache exceeds limit" );
				}
				totalP++;
			}
		}
	}

	cm.compactLeafBrushes = totalB ? Hunk_Alloc( (int)( totalB * sizeof( cLeafBrushCompact_t ) ), h_dontcare ) : NULL;
	cm.compactLeafPatches = totalP ? Hunk_Alloc( (int)( totalP * sizeof( cLeafPatchCompact_t ) ), h_dontcare ) : NULL;
	cm.numCompactLeafBrushes = 0;
	cm.numCompactLeafPatches = 0;

	for ( i = 0; i < cm.numLeafs; i++ ) {
		cLeaf_t *leaf = &cm.leafs[i];
		leaf->firstCompactBrush = cm.numCompactLeafBrushes;
		for ( k = 0; k < leaf->numLeafBrushes; k++ ) {
			int bi = cm.leafbrushes[ leaf->firstLeafBrush + k ];
			const cbrush_t *b = &cm.brushes[bi];
			cLeafBrushCompact_t *dst = &cm.compactLeafBrushes[cm.numCompactLeafBrushes++];
			VectorCopy( b->bounds[0], dst->mins );
			VectorCopy( b->bounds[1], dst->maxs );
			dst->contents = b->contents;
			dst->brushIdx = bi;
		}
		leaf->numCompactBrushes = cm.numCompactLeafBrushes - leaf->firstCompactBrush;

		leaf->firstCompactPatch = cm.numCompactLeafPatches;
		for ( k = 0; k < leaf->numLeafSurfaces; k++ ) {
			int si = cm.leafsurfaces[ leaf->firstLeafSurface + k ];
			cPatch_t *patch = cm.surfaces[si];
			if ( !patch || !patch->pc ) {
				continue;
			}
			cLeafPatchCompact_t *dst = &cm.compactLeafPatches[cm.numCompactLeafPatches++];
			VectorCopy( patch->pc->bounds[0], dst->mins );
			VectorCopy( patch->pc->bounds[1], dst->maxs );
			dst->contents = patch->contents;
			dst->surfIdx = si;
			dst->patch = patch;
		}
		leaf->numCompactPatches = cm.numCompactLeafPatches - leaf->firstCompactPatch;
	}

	for ( i = 0; i < cm.numSubModels; i++ ) {
		cLeaf_t *leaf = &cm.cmodels[i].leaf;
		leaf->firstCompactBrush = cm.numCompactLeafBrushes;
		for ( k = 0; k < leaf->numLeafBrushes; k++ ) {
			int bi = cm.leafbrushes[ leaf->firstLeafBrush + k ];
			const cbrush_t *b = &cm.brushes[bi];
			cLeafBrushCompact_t *dst = &cm.compactLeafBrushes[cm.numCompactLeafBrushes++];
			VectorCopy( b->bounds[0], dst->mins );
			VectorCopy( b->bounds[1], dst->maxs );
			dst->contents = b->contents;
			dst->brushIdx = bi;
		}
		leaf->numCompactBrushes = cm.numCompactLeafBrushes - leaf->firstCompactBrush;

		leaf->firstCompactPatch = cm.numCompactLeafPatches;
		for ( k = 0; k < leaf->numLeafSurfaces; k++ ) {
			int si = cm.leafsurfaces[ leaf->firstLeafSurface + k ];
			cPatch_t *patch = cm.surfaces[si];
			if ( !patch || !patch->pc ) {
				continue;
			}
			cLeafPatchCompact_t *dst = &cm.compactLeafPatches[cm.numCompactLeafPatches++];
			VectorCopy( patch->pc->bounds[0], dst->mins );
			VectorCopy( patch->pc->bounds[1], dst->maxs );
			dst->contents = patch->contents;
			dst->surfIdx = si;
			dst->patch = patch;
		}
		leaf->numCompactPatches = cm.numCompactLeafPatches - leaf->firstCompactPatch;
	}
}

/*
==================
CM_ClearMap
==================
*/
void CM_ClearMap( void ) {
	Com_Memset( &cm, 0, sizeof( cm ) );
	CM_ClearLevelPatches();
	CM_BumpMapGen();
}

/*
==================
CM_ClipHandleToModel
==================
*/
cmodel_t	*CM_ClipHandleToModel( clipHandle_t handle ) {
	if ( handle < 0 ) {
		Com_Error( ERR_DROP, "CM_ClipHandleToModel: bad handle %i", handle );
	}
	if ( handle < cm.numSubModels ) {
		return &cm.cmodels[handle];
	}
	if ( handle == BOX_MODEL_HANDLE ) {
		return &CM_GetThreadState()->box_model;
	}
	if ( handle < MAX_SUBMODELS ) {
		Com_Error( ERR_DROP, "CM_ClipHandleToModel: bad handle %i < %i < %i",
			cm.numSubModels, handle, MAX_SUBMODELS );
	}
	Com_Error( ERR_DROP, "CM_ClipHandleToModel: bad handle %i", handle + MAX_SUBMODELS );

	return NULL;

}

/*
==================
CM_InlineModel
==================
*/
clipHandle_t	CM_InlineModel( int index ) {
	if ( index < 0 || index >= cm.numSubModels ) {
		Com_Error (ERR_DROP, "CM_InlineModel: bad number");
	}
	return index;
}

int		CM_NumClusters( void ) {
	return cm.numClusters;
}

int		CM_NumAreas( void ) {
	return cm.numAreas;
}

int		CM_NumInlineModels( void ) {
	return cm.numSubModels;
}

char	*CM_EntityString( void ) {
	return cm.entityString;
}

const char	*CM_MapTime( void ) {
	const char *com_token;
	char *data;

	data = CM_EntityString();
	if( !data || *data != '{' ) {
		return NULL;
	}

	while( 1 )
	{
		com_token = COM_Parse( &data );
		if( !data || *com_token == '}' ) {
			break;
		}

		if( !strcmp( com_token, "map_time" ) )
		{
			com_token = COM_Parse( &data );
			if( com_token && *com_token != '}' ) {
				return com_token;
			} else {
				return "";
			}
		}
	}

	return "";
}

int		CM_LeafCluster( int leafnum ) {
	if (leafnum < 0 || leafnum >= cm.numLeafs) {
		Com_Error (ERR_DROP, "CM_LeafCluster: bad number");
	}
	return cm.leafs[leafnum].cluster;
}

int		CM_LeafArea( int leafnum ) {
	if ( leafnum < 0 || leafnum >= cm.numLeafs ) {
		Com_Error (ERR_DROP, "CM_LeafArea: bad number");
	}
	return cm.leafs[leafnum].area;
}

//=======================================================================


/*
===================
CM_TempBoxModel

To keep everything totally uniform, bounding boxes are turned into small
BSP trees instead of being compared directly.
Capsules are handled differently though.
===================
*/
clipHandle_t CM_TempBoxModel( const vec3_t mins, const vec3_t maxs, int contents ) {
	cmThreadState_t *ts = CM_GetThreadState();

	ts->box_planes[0].dist = maxs[0];
	ts->box_planes[1].dist = -maxs[0];
	ts->box_planes[2].dist = mins[0];
	ts->box_planes[3].dist = -mins[0];
	ts->box_planes[4].dist = maxs[1];
	ts->box_planes[5].dist = -maxs[1];
	ts->box_planes[6].dist = mins[1];
	ts->box_planes[7].dist = -mins[1];
	ts->box_planes[8].dist = maxs[2];
	ts->box_planes[9].dist = -maxs[2];
	ts->box_planes[10].dist = mins[2];
	ts->box_planes[11].dist = -mins[2];

	VectorCopy( mins, ts->box_brush.bounds[0] );
	VectorCopy( maxs, ts->box_brush.bounds[1] );
	VectorCopy( mins, ts->box_model.mins );
	VectorCopy( maxs, ts->box_model.maxs );
	ts->box_brush.contents = contents;

	return BOX_MODEL_HANDLE;
}

/*
===================
CM_ModelBounds
===================
*/
void CM_ModelBounds( clipHandle_t model, vec3_t mins, vec3_t maxs ) {
	cmodel_t	*cmod;

	cmod = CM_ClipHandleToModel( model );
	VectorCopy( cmod->mins, mins );
	VectorCopy( cmod->maxs, maxs );
}

/*
===================
CM_InlineModelBounds

Added: qfalse when what the model collides with can reach past them
===================
*/
qboolean CM_InlineModelBounds( clipHandle_t model, vec3_t mins, vec3_t maxs ) {
	CM_ModelBounds( model, mins, maxs );
	return CM_ClipHandleToModel( model )->brushBoundsValid;
}

/*
===================
CM_ModelBoundsFromName
===================
*/
void CM_ModelBoundsFromName( const char *name, vec3_t mins, vec3_t maxs ) {
	clipHandle_t h;

	if( !name ) {
		Com_Error( ERR_DROP, "SV_SetBrushModel: NULL" );
	}

	if( *name != '*' ) {
		Com_Error( ERR_DROP, "SV_SetBrushModel: %s isn't a brush model", name );
	}

	h = CM_InlineModel( atoi( name + 1 ) );
	CM_ModelBounds( h, mins, maxs );
}

/*
===================
CM_VisibilityPointer
===================
*/
byte *CM_VisibilityPointer( void )
{
	if( cm.vised ) {
		return cm.visibility;
	} else {
		return NULL;
	}
}

/*
===================
CM_PrintBSPFileSizes
===================
*/
void CM_PrintBSPFileSizes( void )
{
	Com_Printf("%6u   sideequations         %7zu\n", g_iNumSideEquations, g_iNumSideEquations * sizeof(dsideequation_t));
	Com_Printf("%6u   leafbrushes           %7zu\n", numleafbrushes, numleafbrushes * sizeof(int));
}
