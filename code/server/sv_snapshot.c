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

#include "server.h"
#include "../fgame/g_playermove.h"
#include "../qcommon/bg_compat.h"
#include "sv_farplane.h"

#ifdef __APPLE__
#include <dispatch/dispatch.h>
#include <stdatomic.h>

#if defined(__cplusplus)
#define SV_TLS thread_local
#elif defined(_MSC_VER)
#define SV_TLS __declspec(thread)
#else
#define SV_TLS _Thread_local
#endif
#endif

cvar_t	*sv_parallelSnapshots;
cvar_t	*sv_parallelSnapshotsThreads;

#define MAX_SNAP_WORKERS	8

#define	CULL_IN		0		// completely unclipped
#define	CULL_CLIP	1		// clipped by one or more planes
#define	CULL_OUT	2		// completely outside the clipping planes

/*
=============================================================================

Delta encode a client frame onto the network channel

A normal server packet will look like:

4	sequence number (high bit set if an oversize fragment)
<optional reliable commands>
1	svc_snapshot
4	last client reliable command
4	serverTime
1	lastframe for delta compression
1	snapFlags
1	areaBytes
<areabytes>
<playerstate>
<packetentities>

=============================================================================
*/

/*
=============
Shared delta encodings

MSG_WriteDeltaEntity's bits depend only on (from, to, force, frame time,
protocol), and each Huffman code is the same at any bit position. Clients
that delta the same entity between byte-identical states therefore get the
same bits. Borrow the states from the snapshot ring instead of copying
both into every entry. A slot pins its state until overwritten. The older
slot suffices to check the lifetime of both states. Forced deltas use the
per-map baseline, so only their destination needs a slot. A message close
to full falls back to the normal call, so overflow behaves as before.
=============
*/
#define DELTA_CACHE_ENTRIES		2048
#define DELTA_CACHE_ARENA		( 512 * 1024 )
#define DELTA_SCRATCH_SIZE		4096
#define DELTA_ROOM_MARGIN		64		// bits kept free so no overflow check can trigger

typedef struct {
	int				next;
	qboolean		force;
	float			frameTime;
	int				protocol;
	int				ofs;
	int				nbits;
	snapshotDeltaKey_t	states;
} deltaCacheEntry_t;

typedef struct {
	unsigned			frameGen;
	unsigned			stamp;
	int					count;
	int					arenaUsed;
	deltaCacheEntry_t	entries[DELTA_CACHE_ENTRIES];
	int					head[MAX_GENTITIES];
	unsigned			headStamp[MAX_GENTITIES];
	byte				arena[DELTA_CACHE_ARENA];
} svDeltaCache_t;

static svDeltaCache_t		sv_mainDeltaCache;
static unsigned				sv_deltaFrameGen = 1;
#ifdef __APPLE__
static qboolean				sv_parallelDeltaActive = qfalse;
static svDeltaCache_t		*sv_workerDeltaCaches[MAX_SNAP_WORKERS];
static SV_TLS int			sv_workerSlot = -1;
#endif

static svDeltaCache_t *SV_GetDeltaCache( void ) {
	svDeltaCache_t *dc;
	const unsigned gen = sv_deltaFrameGen;

#ifdef __APPLE__
	if ( sv_parallelDeltaActive ) {
		int slot = sv_workerSlot;
		if ( slot < 0 || slot >= MAX_SNAP_WORKERS ) {
			return NULL;
		}
		dc = sv_workerDeltaCaches[slot];
		if ( !dc ) {
			dc = (svDeltaCache_t *)calloc( 1, sizeof( *dc ) );
			sv_workerDeltaCaches[slot] = dc;
			if ( !dc ) {
				return NULL;
			}
		}
	} else
#endif
	{
		dc = &sv_mainDeltaCache;
	}

	if ( dc->frameGen != gen ) {
		if ( ++dc->stamp == 0 ) {
			Com_Memset( dc->headStamp, 0, sizeof( dc->headStamp ) );
			dc->stamp = 1;
		}
		dc->count = 0;
		dc->arenaUsed = 0;
		dc->frameGen = gen;
	}
	return dc;
}

static void SV_DeltaCacheNewFrame( void ) {
	if ( ++sv_deltaFrameGen == 0 ) {
		sv_deltaFrameGen = 1;
		sv_mainDeltaCache.frameGen = 0;
#ifdef __APPLE__
		{
			int i;
			for ( i = 0; i < MAX_SNAP_WORKERS; i++ ) {
				if ( sv_workerDeltaCaches[i] ) {
					sv_workerDeltaCaches[i]->frameGen = 0;
				}
			}
		}
#endif
	}
}

static qboolean SV_DeltaHasRoom( const msg_t *msg, int nbits ) {
	return !msg->overflowed && !msg->oob
		&& (size_t)msg->bit + (size_t)nbits + DELTA_ROOM_MARGIN < ( msg->maxsize << 3 );
}

static void SV_AppendDeltaBits( msg_t *msg, const byte *src, int nbits ) {
	int k = 0;

	if ( nbits <= 0 ) {
		return;
	}
	while ( nbits > 0 ) {
		int n = nbits < 8 ? nbits : 8;

		Huff_putBits( src[k++], n, msg->data, &msg->bit );
		nbits -= n;
	}
	msg->cursize = ( msg->bit >> 3 ) + 1;
}

static void SV_WriteDeltaEntityShared( msg_t *msg, entityState_t *from, entityState_t *to, qboolean force, int oldestSlot ) {
	byte				scratchBuf[DELTA_SCRATCH_SIZE];
	msg_t				scratch;
	deltaCacheEntry_t	*entry;
	svDeltaCache_t		*dc;
	int					num, i, bytes;

	if ( !from || !to || msg->oob || msg->overflowed ) {
		MSG_WriteDeltaEntity( msg, from, to, force, sv.frameTime );
		return;
	}
	if ( !force && SV_SameSnapshotState( from, to ) ) {
		return;		// MSG_WriteDeltaEntity writes nothing for this case
	}

	num = to->number;
	if ( num < 0 || num >= MAX_GENTITIES ) {
		MSG_WriteDeltaEntity( msg, from, to, force, sv.frameTime );	// stock error path
		return;
	}

	dc = SV_GetDeltaCache();
	if ( !dc ) {
		MSG_WriteDeltaEntity( msg, from, to, force, sv.frameTime );
		return;
	}

	if ( dc->headStamp[num] == dc->stamp ) {
		for ( i = dc->head[num]; i >= 0; i = entry->next ) {
			entry = &dc->entries[i];
			if ( entry->force == force && entry->frameTime == sv.frameTime && entry->protocol == com_protocol->integer
				&& SV_DeltaStatesMatch( &entry->states, svs.nextSnapshotEntities - svs.numSnapshotEntities, from, to ) ) {
				if ( !SV_DeltaHasRoom( msg, entry->nbits ) ) {
					break;
				}
				SV_AppendDeltaBits( msg, dc->arena + entry->ofs, entry->nbits );
				return;
			}
		}
	}

	// encode once into a scratch message
	MSG_Init( &scratch, scratchBuf, sizeof( scratchBuf ) );
	MSG_WriteDeltaEntity( &scratch, from, to, force, sv.frameTime );
	if ( scratch.overflowed || !SV_DeltaHasRoom( msg, scratch.bit ) ) {
		MSG_WriteDeltaEntity( msg, from, to, force, sv.frameTime );
		return;
	}
	SV_AppendDeltaBits( msg, scratchBuf, scratch.bit );

	bytes = ( scratch.bit + 7 ) >> 3;
	if ( dc->count < DELTA_CACHE_ENTRIES && dc->arenaUsed + bytes <= DELTA_CACHE_ARENA ) {
		entry = &dc->entries[dc->count];
		entry->force = force;
		entry->frameTime = sv.frameTime;
		entry->protocol = com_protocol->integer;
		entry->ofs = dc->arenaUsed;
		entry->nbits = scratch.bit;
		entry->states.oldestSlot = oldestSlot;
		entry->states.from = from;
		entry->states.to = to;
		Com_Memcpy( dc->arena + dc->arenaUsed, scratchBuf, bytes );
		dc->arenaUsed += bytes;

		if ( dc->headStamp[num] != dc->stamp ) {
			dc->headStamp[num] = dc->stamp;
			dc->head[num] = -1;
		}
		entry->next = dc->head[num];
		dc->head[num] = dc->count;
		dc->count++;
	}
}

static entityState_t *SV_SnapshotEntity( int index ) {
	static entityState_t empty;
	snapshotValue_t *value = svs.snapshotEntities.slots[index % svs.numSnapshotEntities];

	// Match the zero-filled old ring for a slot not yet written on this map.
	return value ? &value->state : &empty;
}

/*
=============
SV_EmitPacketEntities

Writes a delta update of an entityState_t list to the message.
=============
*/
static void SV_EmitPacketEntities( clientSnapshot_t *from, clientSnapshot_t *to, msg_t *msg ) {
	entityState_t	*oldent, *newent;
	int		oldindex, newindex;
	int		oldnum, newnum;
	int		from_num_entities;

	// generate the delta update
	if ( !from ) {
		from_num_entities = 0;
	} else {
		from_num_entities = from->num_entities;
	}

	newent = NULL;
	oldent = NULL;
	newindex = 0;
	oldindex = 0;
	while ( newindex < to->num_entities || oldindex < from_num_entities ) {
		if ( newindex >= to->num_entities ) {
			newnum = 9999;
		} else {
			newent = SV_SnapshotEntity( to->first_entity + newindex );
			newnum = newent->number;
		}

		if ( oldindex >= from_num_entities ) {
			oldnum = 9999;
		} else {
			oldent = SV_SnapshotEntity( from->first_entity + oldindex );
			oldnum = oldent->number;
		}

		if ( newnum == oldnum ) {
			// delta update from old position
			// because the force parm is qfalse, this will not result
			// in any bytes being emitted if the entity has not changed at all
			SV_WriteDeltaEntityShared( msg, oldent, newent, qfalse, from->first_entity + oldindex );
			oldindex++;
			newindex++;
			continue;
		}

		if ( newnum < oldnum ) {
			// this is a new entity, send it from the baseline
			SV_WriteDeltaEntityShared( msg, &sv.svEntities[newnum].baseline, newent, qtrue, to->first_entity + newindex );
			newindex++;
			continue;
		}

		if ( newnum > oldnum ) {
			// the old entity isn't present in the new message
			MSG_WriteDeltaEntity (msg, oldent, NULL, qtrue, sv.frameTime);
			oldindex++;
			continue;
		}
	}

	MSG_WriteEntityNum(msg, (MAX_GENTITIES - 1));	// end of packetentities
}



/*
==================
SV_WriteSnapshotToClient
==================
*/
#define SNAP_DPRINTF_OUTDATED_PKT	1
#define SNAP_DPRINTF_OUTDATED_ENTS	2
#define SNAP_DPRINTF_AREA_BYTES		4

static void SV_WriteSnapshotToClientEx( client_t *client, msg_t *msg, int *outDprintfFlags ) {
	clientSnapshot_t	*frame, *oldframe;
	int					lastframe;
	int					i;
	int					snapFlags;

	// this is the snapshot we are creating
	frame = &client->frames[ client->netchan.outgoingSequence & PACKET_MASK ];

	// try to use a previous frame as the source for delta compressing the snapshot
	if ( client->deltaMessage <= 0 || client->state != CS_ACTIVE ) {
		// client is asking for a retransmit
		oldframe = NULL;
		lastframe = 0;
	} else if ( client->netchan.outgoingSequence - client->deltaMessage 
		>= SNAPSHOT_DELTA_LIMIT ) {
		// client hasn't gotten a good message through in a long time
		if ( outDprintfFlags ) {
			*outDprintfFlags |= SNAP_DPRINTF_OUTDATED_PKT;
		} else {
			Com_DPrintf ("%s: Delta request from out of date packet.\n", client->name);
		}
		oldframe = NULL;
		lastframe = 0;
	} else {
		// we have a valid snapshot to delta from
		oldframe = &client->frames[ client->deltaMessage & PACKET_MASK ];
		lastframe = client->netchan.outgoingSequence - client->deltaMessage;

		// the snapshot's entities may still have rolled off the buffer, though
		if ( oldframe->first_entity <= svs.nextSnapshotEntities - svs.numSnapshotEntities ) {
			if ( outDprintfFlags ) {
				*outDprintfFlags |= SNAP_DPRINTF_OUTDATED_ENTS;
			} else {
				Com_DPrintf ("%s: Delta request from out of date entities.\n", client->name);
			}
			oldframe = NULL;
			lastframe = 0;
		} else if ( !SV_ClientHasEntityHistory( client, lastframe, frame->num_entities ) ) {
			// the client's own history no longer reaches the base
			oldframe = NULL;
			lastframe = 0;
		}
	}

	MSG_WriteSVC(msg, svc_snapshot);

	// NOTE, MRE: now sent at the start of every message from server to client
	// let the client know which reliable clientCommands we have received
	//MSG_WriteLong( msg, client->lastClientCommand );

	// send over the current server time so the client can drift
	// its view of time to try to match
	if( client->oldServerTime ) {
		// The server has not yet got an acknowledgement of the
		// new gamestate from this client, so continue to send it
		// a time as if the server has not restarted. Note from
		// the client's perspective this time is strictly speaking
		// incorrect, but since it'll be busy loading a map at
		// the time it doesn't really matter.
		MSG_WriteLong (msg, svs.time + client->oldServerTime);
	} else {
		// WOMBAT: note that MOHAA always goes into this else.
		// therefore we are deviating from the MOHAA protocol but i don't think this is a problem
		MSG_WriteLong (msg, svs.time);
	}

	if ( sv.timeResidual > 254 )
		MSG_WriteByte( msg, 255 );
	else MSG_WriteByte( msg, sv.timeResidual );

	// what we are delta'ing from
	MSG_WriteByte (msg, lastframe);

	snapFlags = svs.snapFlagServerBit;
	if ( client->rateDelayed ) {
		snapFlags |= SNAPFLAG_RATE_DELAYED;
	}
	if ( client->state != CS_ACTIVE ) {
		snapFlags |= SNAPFLAG_NOT_ACTIVE;
	}

	MSG_WriteByte (msg, snapFlags);

	// send over the areabits
	if ( frame->areabytes > 255 ) {
		if ( outDprintfFlags ) {
			*outDprintfFlags |= SNAP_DPRINTF_AREA_BYTES;
		} else {
			Com_DPrintf( "WARNING: area bytes exceeds 255!  Bad!  Bad!" ); // 2015 actually had humour
		}
		MSG_WriteByte( msg, 0 );
	} else {
		MSG_WriteByte (msg, frame->areabytes);
		MSG_WriteData (msg, frame->areabits, frame->areabytes);
	}

	// delta encode the playerstate
	if ( oldframe ) {
		MSG_WriteDeltaPlayerstate( msg, &oldframe->ps, &frame->ps, sv.frameTime);
	} else {
		MSG_WriteDeltaPlayerstate( msg, NULL, &frame->ps, sv.frameTime);
	}

	// delta encode the entities
	SV_EmitPacketEntities (oldframe, frame, msg);

	MSG_WriteSounds( msg, client->server_sounds, client->number_of_server_sounds );

	if ( client->stringToPrint[0] ) {
		if ( client->locprint ) {
			MSG_WriteSVC( msg, svc_locprint );
			MSG_WriteShort( msg, client->XOffset );
			MSG_WriteShort( msg, client->YOffset );
			MSG_WriteScrambledString( msg, client->stringToPrint );
			client->locprint = qfalse;
		}
		else {
			MSG_WriteSVC( msg, svc_centerprint );
			MSG_WriteScrambledString( msg, client->stringToPrint);
		}
	}

	// padding for rate debugging
	if ( sv_padPackets->integer ) {
		for ( i = 0 ; i < sv_padPackets->integer ; i++ ) {
			MSG_WriteSVC(msg, svc_nop);
		}
	}
}


/*
==================
SV_UpdateServerCommandsToClient

(re)send all server commands the client hasn't acknowledged yet
==================
*/
void SV_UpdateServerCommandsToClient( client_t *client, msg_t *msg ) {
	int		i;
	size_t  cmdLen = 0;

	// write any unacknowledged serverCommands
	for ( i = client->reliableAcknowledge + 1 ; i <= client->reliableSequence ; i++ ) {
		MSG_WriteSVC( msg, svc_serverCommand );
		MSG_WriteLong( msg, i );
		MSG_WriteScrambledString( msg, client->reliableCommands[ i & (MAX_RELIABLE_COMMANDS-1) ] );

        // Added in OPM
        //  Defer commands if it would saturate the whole message buffer
		cmdLen += strlen(client->reliableCommands[ i & (MAX_RELIABLE_COMMANDS-1) ]) + 1;
		if (cmdLen > msg->maxsize / 2) {
			break;
		}
	}
	client->reliableSent = client->reliableSequence;
}

/*
=============================================================================

Build a client snapshot structure

=============================================================================
*/

#define	MAX_SNAPSHOT_ENTITIES	1024
typedef struct {
	int		numSnapshotEntities;
	int		snapshotEntities[MAX_SNAPSHOT_ENTITIES];	
} snapshotEntityNumbers_t;

#define SNAP_RF_SHADOW_PLANE	1
#define SNAP_RF_WRAP_FRAMES		2
#define SNAP_RF_SKYENTITY		4

typedef struct {
	byte		seen[MAX_GENTITIES];
	byte		rfBits[MAX_GENTITIES];
	byte		fatpvs[MAX_MAP_LEAFS / 8];
	qboolean	hasError;
	int			errorCode;
	char		errorMsg[128];
} svSnapBuildCtx_t;

static int QDECL SV_QsortEntityNumbersSafe( const void *a, const void *b ) {
	int ea = *(const int *)a;
	int eb = *(const int *)b;
	return ( ea > eb ) - ( ea < eb );
}

/*
=======================
SV_QsortEntityNumbers
=======================
*/
static int QDECL SV_QsortEntityNumbers( const void *a, const void *b ) {
	int	*ea, *eb;

	ea = (int *)a;
	eb = (int *)b;

	if ( *ea == *eb ) {
		Com_Error( ERR_DROP, "SV_QsortEntityStates: duplicated entity" );
	}

	if ( *ea < *eb ) {
		return -1;
	}

	return 1;
}

/*
=======================
SV_SortSnapshotEntities

Same result as the qsort: the list is usually ascending already, except the
client's own entity, which is added first. Anything else, including a
duplicate (which the qsort comparator reports), goes through qsort.
=======================
*/
static void SV_SortSnapshotEntitiesCtx( snapshotEntityNumbers_t *eNums, svSnapBuildCtx_t *ctx ) {
	int		*list = eNums->snapshotEntities;
	int		count = eNums->numSnapshotEntities;
	int		i, first, pos;

	for ( i = 2; i < count; i++ ) {
		if ( list[i - 1] >= list[i] ) {
			if ( ctx ) {
				qsort( list, count, sizeof( list[0] ), SV_QsortEntityNumbersSafe );
				for ( i = 1; i < count; i++ ) {
					if ( list[i] == list[i - 1] ) {
						ctx->hasError = qtrue;
						ctx->errorCode = ERR_DROP;
						snprintf( ctx->errorMsg, sizeof( ctx->errorMsg ), "%s", "SV_QsortEntityStates: duplicated entity" );
						return;
					}
				}
			} else {
				qsort( list, count, sizeof( list[0] ), SV_QsortEntityNumbers );
			}
			return;
		}
	}

	if ( count < 2 || list[0] < list[1] ) {
		return;		// already ascending
	}

	first = list[0];
	for ( pos = 1; pos < count && list[pos] < first; pos++ ) {
	}
	if ( pos < count && list[pos] == first ) {
		if ( ctx ) {
			ctx->hasError = qtrue;
			ctx->errorCode = ERR_DROP;
			snprintf( ctx->errorMsg, sizeof( ctx->errorMsg ), "%s", "SV_QsortEntityStates: duplicated entity" );
		} else {
			qsort( list, count, sizeof( list[0] ), SV_QsortEntityNumbers );
		}
		return;
	}

	memmove( list, list + 1, ( pos - 1 ) * sizeof( list[0] ) );
	list[pos - 1] = first;
}

/*
===============
SV_AddNonPVSSound
===============
*/
static void SV_AddNonPVSSound(client_t* client, gentity_t* ent) {
	int i;

    for (i = 0; i < ent->r.num_nonpvs_sounds; i++) {
		nonpvs_sound_t *npvs = &ent->r.nonpvs_sounds[i];

        SV_ClientSound(
            client,
            &ent->s.origin,
            ENTITYNUM_NONE,
            1,
            npvs->index,
            npvs->volume,
            npvs->minDist,
            npvs->pitch,
            npvs->maxDist,
            qfalse
        );
	}
}

/*
====================
SV_ClipMoveToBSPEntities

====================
*/
static qboolean SV_ClipMoveToBSPEntities(const vec3_t start, const vec3_t end, int mask, svSnapBuildCtx_t *ctx) {
	int				i, num;
	int				touchlist[MAX_GENTITIES];
	gentity_t		*touch;
	trace_t			trace;
	clipHandle_t	clipHandle;
	vec3_t			boxmins, boxmaxs;

	for (i = 0; i < 3; i++) {
		if (end[i] > start[i]) {
			boxmins[i] = start[i] - 1;
			boxmaxs[i] = end[i] + 1;
		}
		else {
			boxmins[i] = end[i] - 1;
			boxmaxs[i] = start[i] + 1;
		}
	}

	num = SV_AreaEntities(boxmins, boxmaxs, touchlist, MAX_GENTITIES);

	for (i = 0; i < num; i++) {
		touch = SV_GentityNum(touchlist[i]);

		// skip non-solids and triggers
		if (touch->solid != SOLID_BSP) {
			continue;
		}

		// if it doesn't have any brushes of a type we
		// are looking for, ignore it
		if (!(mask & touch->r.contents)) {
			continue;
		}

		// might intersect, so do an exact clip
		if (ctx && touch->r.bmodel && touch->solid != SOLID_BBOX) {
			if (touch->s.modelindex < 0 || touch->s.modelindex >= CM_NumInlineModels()) {
				ctx->hasError = qtrue;
				ctx->errorCode = ERR_DROP;
				snprintf(ctx->errorMsg, sizeof(ctx->errorMsg), "%s", "CM_InlineModel: bad number");
				return qfalse;
			}
		}
		clipHandle = SV_ClipHandleForEntity(touch);

		CM_TransformedBoxTrace(&trace, start, end,
			vec3_origin, vec3_origin, clipHandle, mask,
			touch->s.origin, touch->r.currentAngles, qfalse);

		if (trace.allsolid || trace.startsolid || (trace.fraction != 1 && !(trace.contents & CONTENTS_FENCE))) {
			return qfalse;
		}
	}

	return qtrue;
}

/*
===============
SV_WorldTrace
===============
*/
static qboolean SV_WorldTraceCtx(const vec3_t start, const vec3_t end, int mask, svSnapBuildCtx_t *ctx)
{
	trace_t trace = { 0 };

    CM_BoxTrace(&trace, start, end, vec3_origin, vec3_origin, 0, mask, qfalse);
	// a fence's bars, which stop it in Allied Assault, hide nobody
	if (trace.fraction != 1 && !(trace.contents & CONTENTS_FENCE)) {
		return qfalse;
	}

	// Also test against brush models
	return SV_ClipMoveToBSPEntities(start, end, mask, ctx);
}

qboolean SV_WorldTrace(const vec3_t start, const vec3_t end, int mask)
{
	return SV_WorldTraceCtx(start, end, mask, NULL);
}

/*
===============
SV_ClientIsVisibleTrace
===============
*/
static qboolean SV_ClientIsVisibleTraceCtx(const vec3_t fromOrigin, const vec3_t toOrigin, float height, float dot, svSnapBuildCtx_t *ctx) {
	vec3_t dir;
	vec3_t end;

	VectorSubtract(toOrigin, fromOrigin, dir);
    VectorNormalize(dir);
    //VectorMA(toOrigin, -height, dir, end);
	VectorCopy(toOrigin, end);

	if (SV_WorldTraceCtx(fromOrigin, end, (CONTENTS_SLIME | CONTENTS_LAVA | CONTENTS_SOLID), ctx)) {
		return qtrue;
	}
	if (ctx && ctx->hasError) {
		return qfalse;
	}

	if (dot < 0) {
		return qfalse;
    }

	end[2] -= height;
	return SV_WorldTraceCtx(fromOrigin, end, (CONTENTS_SLIME | CONTENTS_LAVA | CONTENTS_SOLID), ctx);
}

qboolean SV_ClientIsVisibleTrace(const vec3_t fromOrigin, const vec3_t toOrigin, float height, float dot) {
	return SV_ClientIsVisibleTraceCtx(fromOrigin, toOrigin, height, dot, NULL);
}

/*
===============
SV_ClientIsVisible
===============
*/
static qboolean SV_ClientIsVisibleCtx(int toNum, int fromNum, int distCheck, const vec3_t forward, const vec3_t right, svSnapBuildCtx_t *ctx) {
	client_t* fromClient;
	playerState_t *fromPs, *toPs;
	vec3_t dir;
	vec3_t fromOrigin, toOrigin;
	vec3_t toRight;
	float dot;
	float speed;
	
	if (!g_netoptimize->integer || !sv_netoptimize->integer) {
		return qtrue;
	}

	if (toNum >= svs.iNumClients) {
		return qtrue;
	}

	fromClient = &svs.clients[fromNum];
	if (sv_netoptimize->integer == NETO_CULLED && distCheck == CULL_IN) {
		fromClient->lastVisCheckTime[toNum] = svs.time + sv_netoptimize_vistime->integer;
		return qtrue;
	}

	if (fromClient->lastVisCheckTime[toNum] > svs.time) {
		return qtrue;
	}

    fromPs = SV_GameClientNum(fromNum);
    toPs = SV_GameClientNum(toNum);

	if (fromPs->fLeanAngle == 0) {
		VectorCopy(fromPs->vEyePos, fromOrigin);
	} else if (fromPs->fLeanAngle >= 0) {
		VectorMA(fromPs->vEyePos, 30, right, fromOrigin);
	} else {
		VectorMA(fromPs->vEyePos, -30, right, fromOrigin);
    }

	if (toPs->fLeanAngle == 0) {
		VectorCopy(toPs->vEyePos, toOrigin);
	} else if (toPs->fLeanAngle >= 0) {
		AngleVectors(toPs->viewangles, toRight, NULL, NULL);
		VectorMA(toPs->vEyePos, 30, toRight, toOrigin);
	} else {
		AngleVectors(toPs->viewangles, toRight, NULL, NULL);
		VectorMA(toPs->vEyePos, -30, toRight, toOrigin);
    }
    VectorCopy(toPs->vEyePos, toOrigin);

	VectorSubtract(toOrigin, fromOrigin, dir);
	VectorNormalize(dir);

	dot = DotProduct(forward, dir);
	if (SV_ClientIsVisibleTraceCtx(fromOrigin, toOrigin, toPs->viewheight / 2, dot, ctx)) {
		fromClient->lastVisCheckTime[toNum] = svs.time + sv_netoptimize_vistime->integer;
		return qtrue;
	}
	if (ctx && ctx->hasError) {
		return qfalse;
	}

	speed = VectorLength(toPs->velocity);
	if (speed <= 0) {
		return qfalse;
	}

	//
	// check with velocity prediction
	//
	VectorMA(fromOrigin, sv.frameTime * 3, fromPs->velocity, fromOrigin);
	VectorMA(toOrigin, sv.frameTime * 3, toPs->velocity, toOrigin);

	if (SV_ClientIsVisibleTraceCtx(fromOrigin, toOrigin, toPs->viewheight / 2, dot, ctx)) {
        fromClient->lastVisCheckTime[toNum] = svs.time + sv_netoptimize_vistime->integer;
        return qtrue;
	}

	// not visible
	return qfalse;
}

qboolean SV_ClientIsVisible(int toNum, int fromNum, int distCheck, const vec3_t forward, const vec3_t right) {
	return SV_ClientIsVisibleCtx(toNum, fromNum, distCheck, forward, right, NULL);
}

static svEntity_t *SV_SvEntityForGentityCtx( gentity_t *gEnt, svSnapBuildCtx_t *ctx ) {
	if ( ctx ) {
		if ( !gEnt || (unsigned)gEnt->s.number >= MAX_GENTITIES ) {
			ctx->hasError = qtrue;
			ctx->errorCode = ERR_DROP;
			snprintf( ctx->errorMsg, sizeof( ctx->errorMsg ), "%s", "SV_SvEntityForGentity: bad gEnt" );
			return NULL;
		}
		return &sv.svEntities[ gEnt->s.number ];
	}
	return SV_SvEntityForGentity( gEnt );
}

/*
===============
SV_AddEntToSnapshot
===============
*/
static void SV_AddEntToSnapshot( svEntity_t *svEnt, gentity_t *gEnt, snapshotEntityNumbers_t *eNums, svEntity_t* portalEnt, qboolean portalsky, svSnapBuildCtx_t *ctx) {
	if ( ctx ) {
		int num = gEnt->s.number;
		if ( (unsigned)num >= MAX_GENTITIES ) {
			ctx->hasError = qtrue;
			ctx->errorCode = ERR_FATAL;
			snprintf( ctx->errorMsg, sizeof( ctx->errorMsg ), "Invalid snapshot entity number %i", num );
			return;
		}
		if ( ctx->seen[num] ) {
			ctx->rfBits[num] = (byte)( ( ctx->rfBits[num] & ~( SNAP_RF_SHADOW_PLANE | SNAP_RF_WRAP_FRAMES ) ) | SNAP_RF_WRAP_FRAMES );
			return;
		}
		ctx->seen[num] = 1;
		if ( eNums->numSnapshotEntities == MAX_SNAPSHOT_ENTITIES ) {
			return;
		}
		if ( portalEnt ) {
			ctx->rfBits[num] = SNAP_RF_SHADOW_PLANE;
		} else if ( portalsky ) {
			ctx->rfBits[num] = SNAP_RF_SKYENTITY;
		} else {
			ctx->rfBits[num] = 0;
		}
		eNums->snapshotEntities[ eNums->numSnapshotEntities++ ] = num;
		return;
	}

	// if we have already added this entity to this snapshot, don't add again
	if ( svEnt->snapshotCounter == sv.snapshotCounter ) {
		gEnt->s.renderfx &= ~(RF_SHADOW_PLANE | RF_WRAP_FRAMES);
		gEnt->s.renderfx |= RF_WRAP_FRAMES;
		return;
	}
	svEnt->snapshotCounter = sv.snapshotCounter;

	// if we are full, silently discard entities
	if ( eNums->numSnapshotEntities == MAX_SNAPSHOT_ENTITIES ) {
		return;
	}

	gEnt->s.renderfx &= ~(RF_SHADOW_PLANE | RF_WRAP_FRAMES | RF_SKYENTITY);

	if ( portalEnt ) {
		gEnt->s.renderfx |= RF_SHADOW_PLANE;
	} else if ( portalsky ) {
		gEnt->s.renderfx |= RF_SKYENTITY;
	}

	gEnt->r.lastNetTime = svs.time - svs.startTime;
	eNums->snapshotEntities[ eNums->numSnapshotEntities ] = gEnt->s.number;
	eNums->numSnapshotEntities++;
}

/*
===============
EntityDistCheck
===============
*/
int EntityDistCheck(const vec3_t origin, const vec3_t forward, const gentity_t* ent, float farplane, float fov) {
	vec3_t dir;
	float farplaneMax;
	float length;
	float fovCheck;
	float dot;

	VectorSubtract(origin, ent->r.centroid, dir);
	length = VectorNormalize(dir) - ent->r.radius;

	farplaneMax = farplane + 128;
	if (length >= farplaneMax) {
		return CULL_OUT;
	}

	fovCheck = fov / 80 * length;

	if (ent->s.number < svs.iNumClients && VectorLength(ent->s.pos.trDelta) < 5) {
		fovCheck *= 0.25f;
	}

	if (fovCheck <= 640) {
		return CULL_IN;
	}

	dot = DotProduct(forward, dir) + 0.5f;
	if (dot < 0) {
		dot = 0;
	}

	if (fovCheck * (dot * 2.f + 1.f) >= farplaneMax) {
		// outside the farplane
		return CULL_OUT;
	}

	return CULL_CLIP;
}

/*
===============
SV_FatPVS

Added in Reloaded
  The union of the PVS of the eye's cluster and of every other cluster
  within sv_fatpvs units of the eye (a "fat" PVS), or the eye's cluster's
  PVS alone when there is no other. A map's PVS can leave out what an eye
  right by a cluster's edge sees: on obj_team4, leaning left by the door to
  the alley with the door open, a crack by the frame shows the alley's far
  end, which the eye's cluster's PVS doesn't hold, so a player standing
  there in plain sight wasn't sent; a cluster 32 units off holds it. The
  client's renderer draws the world from the same union (r_fatpvs).
  The result stays valid until the next call.
===============
*/
#define MAX_FATPVS_LEAFS 128

static byte *SV_FatPVS(const vec3_t origin, int cluster, byte *pvs, byte *fatpvsBuf) {
	static byte	staticFatpvs[MAX_MAP_LEAFS / 8];
	byte		*fatpvs = fatpvsBuf ? fatpvsBuf : staticFatpvs;
	vec3_t		mins, maxs;
	int			leafs[MAX_FATPVS_LEAFS], clusters[MAX_FATPVS_LEAFS];
	int			numLeafs, numClusters, lastLeaf, bytes, i, j;

	bytes = (CM_NumClusters() + 7) >> 3;
	if (sv_fatpvs->value <= 0 || cluster < 0 || bytes > (int)sizeof(staticFatpvs)) {
		return pvs;
	}

	for (i = 0; i < 3; i++) {
		mins[i] = origin[i] - sv_fatpvs->value;
		maxs[i] = origin[i] + sv_fatpvs->value;
	}
	numLeafs = CM_BoxLeafnums(mins, maxs, leafs, MAX_FATPVS_LEAFS, &lastLeaf);

	// the other clusters, each once
	numClusters = 0;
	for (i = 0; i < numLeafs; i++) {
		const int c = CM_LeafCluster(leafs[i]);

		if (c < 0 || c == cluster) {
			continue;
		}
		for (j = 0; j < numClusters && clusters[j] != c; j++) {
		}
		if (j == numClusters) {
			clusters[numClusters++] = c;
		}
	}
	if (!numClusters) {
		return pvs;
	}

	Com_Memcpy(fatpvs, pvs, bytes);
	for (i = 0; i < numClusters; i++) {
		const byte *vis = CM_ClusterPVS(clusters[i]);

		for (j = 0; j < bytes; j++) {
			fatpvs[j] |= vis[j];
		}
	}
	return fatpvs;
}

/*
===============
SV_AddEntitiesVisibleFromPoint
===============
*/
/*
===============
Snapshot entity pre-pass

Within one SV_SendClientMessages pass no game code runs, so the checks of
SV_AddEntitiesVisibleFromPoint that do not depend on the client give the
same answer for every client. The first snapshot built in the pass collects
the entities that survive them (in entity order) and marks every in-use
entity SVF_SENT, exactly when the full loop would have; later snapshots in
the pass walk only that list. Snapshots built elsewhere use the full loop.
===============
*/
static qboolean	snapshotListActive;		// inside SV_SendClientMessages
static qboolean	snapshotListBuilt;
static int		snapshotListCount;
static int		snapshotList[MAX_GENTITIES];
#ifdef __APPLE__
static snapshotValue_t *sv_commitCachedVal[MAX_GENTITIES];
static unsigned         sv_commitCachedStamp[MAX_GENTITIES];
static unsigned         sv_commitStamp = 1;
#endif

// Called when a pass may have been cut short (an error drop longjmps out of
// SV_SendClientMessages) so later snapshots never walk a stale list.
void SV_SnapshotListReset( void ) {
	snapshotListActive = qfalse;
	snapshotListBuilt = qfalse;
#ifdef __APPLE__
	Com_Memset( sv_commitCachedStamp, 0, sizeof( sv_commitCachedStamp ) );
#endif
}

static void SV_BuildSnapshotEntityList( void ) {
	gentity_t	*ent;
	int			e;

	snapshotListCount = 0;
	for ( e = 0 ; e < sv.num_entities ; e++ ) {
		ent = SV_GentityNum( e );

		if ( !ent->inuse ) {
			continue;
		}
		ent->r.svFlags |= SVF_SENT;

		if ( !ent->r.linked || ( ent->r.svFlags & SVF_NOCLIENT ) ) {
			continue;
		}

		if ( ent->s.parent != ENTITYNUM_NONE ) {
			if ( ent->s.parent >= 0 && ent->s.parent < MAX_GENTITIES ) {
				gentity_t *parentEnt = SV_GentityNum( ent->s.parent );

				if ( parentEnt && parentEnt->r.svFlags & SVF_NOCLIENT ) {
					continue;
				}
			}
		} else if ( !( ent->s.renderfx & RF_SKYORIGIN )
			&& !( ent->r.svFlags & ( SVF_BROADCAST | SVF_SENDONCE ) )
			&& !( ent->r.svFlags & SVF_SENDPVS ) && !ent->s.modelindex && !ent->s.loopSound ) {
			continue;	// nothing to draw: the full loop drops it too
		}

		snapshotList[snapshotListCount++] = e;
	}
	snapshotListBuilt = qtrue;
}

static void SV_AddEntitiesVisibleFromPoint(const vec3_t origin, clientSnapshot_t* frame, snapshotEntityNumbers_t* eNums, svEntity_t* portalEnt, qboolean portalsky, client_t* client, const vec3_t angles, svSnapBuildCtx_t *ctx ) {
	int		e, i;
	int		k, count;
	const int	*list;
	gentity_t *ent;
	gentity_t *parentEnt;
	playerState_t *ps;
	svEntity_t	*svEnt, *svCheckEnt;
	int		l;
	int		clientarea, clientcluster;
	int		leafnum;
	int		c_fullsend;
	byte	*clientpvs;
	byte	*bitvector;
	gentity_t* skyorigin = NULL;
	int		num;
	int		check = 0;
	vec3_t	forward, right;

	// during an error shutdown message we may need to transmit
	// the shutdown message after the server has shutdown, so
	// specfically check for it
	if ( !sv.state ) {
		return;
	}

	ps = SV_GameClientNum(client - svs.clients);

	num = 1;
	if (sv_drawentities->integer) {
		num = sv.num_entities;
	}

	leafnum = CM_PointLeafnum (origin);
	clientarea = CM_LeafArea (leafnum);
	clientcluster = CM_LeafCluster (leafnum);

	// calculate the visible areas
	frame->areabytes = CM_WriteAreaBits( frame->areabits, clientarea );

	clientpvs = CM_ClusterPVS (clientcluster);

	// Added in Reloaded
	//  The client's own eye sees from a fat PVS (SV_FatPVS); not the views
	//  through portals or the sky portal, which this calls itself for
	if (!portalEnt && !portalsky) {
		clientpvs = SV_FatPVS(origin, clientcluster, clientpvs, ctx ? ctx->fatpvs : NULL);
	}

	AngleVectors(angles, forward, right, NULL);

	c_fullsend = 0;

	list = NULL;
	count = sv.num_entities;
	if ( snapshotListActive ) {
		if ( !snapshotListBuilt ) {
			SV_BuildSnapshotEntityList();
		}
		list = snapshotList;
		count = snapshotListCount;
	}

	for ( k = 0 ; k < count ; k++ ) {
		e = list ? list[k] : k;
		ent = SV_GentityNum(e);

		if ( !list ) {
			// never send unused entities
			if (!ent->inuse) {
				continue;
			}

			// mark the entity as sent
			ent->r.svFlags |= SVF_SENT;

			// never send entities that aren't linked in
			if ( !ent->r.linked ) {
				continue;
			}
			// entities can be flagged to explicitly not be sent to the client
			if ( ent->r.svFlags & SVF_NOCLIENT ) {
				continue;
			}
		}
		// entities can be flagged to be sent to only one client
		if ( ent->r.svFlags & SVF_SINGLECLIENT ) {
			if ( ent->r.singleClient != frame->ps.clientNum ) {
				continue;
			}
		}
		// entities can be flagged to be sent to everyone but one client
		if ( ent->r.svFlags & SVF_NOTSINGLECLIENT ) {
			if ( ent->r.singleClient == frame->ps.clientNum ) {
				continue;
			}
		}
		// entities can be flagged to be sent to a given mask of clients
		// Removed in OPM
		//  This doesn't make sense it it only supports half of the client
		/*
		if ( ent->r.svFlags & SVF_CLIENTMASK ) {
			if (frame->ps.clientNum >= 32)
				Com_Error( ERR_DROP, "SVF_CLIENTMASK: clientNum > 32\n" );
			if (~ent->r.singleClient & (1 << frame->ps.clientNum))
				continue;
		}
		*/

		parentEnt = NULL;
		if (ent->s.parent != ENTITYNUM_NONE) {
			if (ent->s.parent < 0 || ent->s.parent >= MAX_GENTITIES) {
				if ( ctx ) {
					ctx->hasError = qtrue;
					ctx->errorCode = ERR_DROP;
					snprintf( ctx->errorMsg, sizeof( ctx->errorMsg ), "SV_AddEntitiesVisibleFromPoint: bad parent entity %i", ent->s.parent );
					return;
				}
				Com_Error( ERR_DROP, "SV_AddEntitiesVisibleFromPoint: bad parent entity %i", ent->s.parent );
			}
			parentEnt = SV_GentityNum(ent->s.parent);
			// parents that will not send to clients will be skipped
			if (parentEnt && parentEnt->r.svFlags & SVF_NOCLIENT) {
				continue;
			}
		}

		svEnt = SV_SvEntityForGentityCtx( ent, ctx );
		if ( ctx && ctx->hasError ) {
			return;
		}

		//
		// Changed in OPM
		//  No early skip of an entity already in this snapshot (Quake 3's
		//  "don't double add an entity through portals"). Stock goes on
		//  (Linux 0x808e196 to the sky-origin test at 0x808e1a4), and each
		//  add path handles a repeat: SV_AddEntToSnapshot and the check
		//  after the leaf test mark it RF_WRAP_FRAMES (drawn in the main
		//  view and in portal views). The skip left a client's own entity
		//  out of portal views, and an entity first reached through a
		//  portal out of the main view (SD-092).
		//

		if (ent->s.renderfx & RF_SKYORIGIN) {
			if (sv.skyportal && !portalsky && !portalEnt) {
				if (skyorigin) {
					if ( ctx ) {
						ctx->hasError = qtrue;
						ctx->errorCode = ERR_DROP;
						snprintf( ctx->errorMsg, sizeof( ctx->errorMsg ), "%s", "SV_AddEntitiesVisibleFromPoint: duplicate sky origin" );
						return;
					}
					Com_Error(ERR_DROP, "SV_AddEntitiesVisibleFromPoint: duplicate sky origin");
				}
				skyorigin = ent;
				SV_AddEntToSnapshot(svEnt, ent, eNums, NULL, qfalse, ctx);
				if ( ctx && ctx->hasError ) {
					return;
				}
			}
			continue;
		}

		// broadcast entities are always sent
		// or broadcast entities that are sent once
		if ( (ent->r.svFlags & SVF_BROADCAST) || (ent->r.svFlags & SVF_SENDONCE)  ) {
			SV_AddEntToSnapshot( svEnt, ent, eNums, portalEnt, portalsky, ctx);
			if ( ctx && ctx->hasError ) {
				return;
			}
			continue;
		}

		if (parentEnt) {
			svEntity_t* parentSvEnt = SV_SvEntityForGentityCtx( parentEnt, ctx );
			if ( ctx && ctx->hasError ) {
				return;
			}
			qboolean parentSeen = ctx
				? ( (unsigned)parentEnt->s.number < MAX_GENTITIES && ctx->seen[parentEnt->s.number] )
				: ( parentSvEnt->snapshotCounter == sv.snapshotCounter );
			if (parentSeen) {
				SV_AddEntToSnapshot(svEnt, ent, eNums, portalEnt, portalsky, ctx);
				if ( ctx && ctx->hasError ) {
					return;
				}
				continue;
			} else if (g_gametype->integer != GT_SINGLE_PLAYER && ent->s.parent < svs.iNumClients) {
				SV_AddNonPVSSound(client, ent);
				continue;
			}

			svCheckEnt = parentSvEnt;
		} else {
			svCheckEnt = svEnt;
		}

		if (!(ent->r.svFlags & SVF_SENDPVS) && !ent->s.modelindex && !ent->s.loopSound) {
			// don't send entities that have nothing to draw
			continue;
		}

		if ((ent->s.loopSound && ent->s.loopSoundMinDist == LEVEL_WIDE_MIN_DIST) || ent->s.renderfx & RF_ALWAYSDRAW) {
            // loopsound entities should be sent regardless
			SV_AddEntToSnapshot(svEnt, ent, eNums, portalEnt, portalsky, ctx);
			if ( ctx && ctx->hasError ) {
				return;
			}
            continue;
		}

		// ignore if not touching a PV leaf
		// check area
		if ( ctx ) {
			qboolean invalidArea = qfalse;
			qboolean connected = CM_AreasConnectedSafe( clientarea, svCheckEnt->areanum, &invalidArea );
			if ( invalidArea ) {
				ctx->hasError = qtrue;
				ctx->errorCode = ERR_DROP;
				snprintf( ctx->errorMsg, sizeof( ctx->errorMsg ), "%s", "area >= cm.numAreas" );
				return;
			}
			if ( !connected ) {
				connected = CM_AreasConnectedSafe( clientarea, svCheckEnt->areanum2, &invalidArea );
				if ( invalidArea ) {
					ctx->hasError = qtrue;
					ctx->errorCode = ERR_DROP;
					snprintf( ctx->errorMsg, sizeof( ctx->errorMsg ), "%s", "area >= cm.numAreas" );
					return;
				}
				if ( !connected ) {
					continue;		// blocked by a door
				}
			}
		} else if ( !CM_AreasConnected( clientarea, svCheckEnt->areanum ) ) {
			// doors can legally straddle two areas, so
			// we may need to check another one
			if ( !CM_AreasConnected( clientarea, svCheckEnt->areanum2 ) ) {
				continue;		// blocked by a door
			}
		}

		if (com_protocol->integer < PROTOCOL_MOHTA_MIN) {
			//
			// Changed in OPM
			//  AA 1.11's own cull, read in all three stock engines (see
			//  sv_farplane.h): with a farplane set, drop the entity, or its
			//  parent, when its distance squared less its radius squared passes
			//  sv.farplane, (farplane + 32) squared. No facing, FOV or 12000
			//  clamp, no SVF_NOFARPLANE exception, in every game type, and in
			//  the same place in the loop, after the area check. The
			//  Spearhead/Breakthrough cull below read the squared farplane as a
			//  distance, so on AA it was 12000 on every map and dropped players
			//  about 3030 units behind you even on maps without fog
			//  (openmohaa-server's docs/stock-differences.md, SD-056).
			//
			const gentity_t *distEnt = parentEnt ? parentEnt : ent;

			if (SV_StockFarplaneCulls(distEnt->r.centroid, distEnt->r.radius, origin, sv.farplane)) {
				continue;
			}
		} else if (g_gametype->integer != GT_SINGLE_PLAYER && !(ent->r.svFlags & SVF_NOFARPLANE)) {
			float farplane = sv.farplane;

			if (farplane < 1) farplane = 12000;
			if (farplane > 12000) farplane = 12000;

			check = EntityDistCheck(origin, forward, parentEnt ? parentEnt : ent, farplane, ps->fov);
			if (check == CULL_OUT) {
				continue;
			}
		}

		// check individual leafs
		if( !svEnt->numClusters ) {
			continue;
		}

		bitvector = clientpvs;

		l = 0;
		for ( i=0 ; i < svCheckEnt->numClusters ; i++ ) {
			l = svCheckEnt->clusternums[i];
			if ( bitvector[l >> 3] & (1 << (l&7) ) ) {
				break;
			}
		}

		// if we haven't found it to be visible,
		// check overflow clusters that coudln't be stored
		if ( i == svCheckEnt->numClusters ) {
			if ( svCheckEnt->lastCluster ) {
				for ( ; l <= svCheckEnt->lastCluster ; l++ ) {
					if ( bitvector[l >> 3] & (1 << (l&7) ) ) {
						break;
					}
				}
				if ( l == svCheckEnt->lastCluster ) {
					continue;	// not visible
				}
			} else {
				continue;
			}
		}

		if ( ctx ? ( (unsigned)ent->s.number < MAX_GENTITIES && ctx->seen[ent->s.number] ) : (svEnt->snapshotCounter == sv.snapshotCounter) ) {
			if ( ctx ) {
				ctx->rfBits[ent->s.number] = (byte)( ( ctx->rfBits[ent->s.number] & ~( SNAP_RF_WRAP_FRAMES | SNAP_RF_SHADOW_PLANE ) ) | SNAP_RF_WRAP_FRAMES );
			} else {
				ent->s.renderfx &= ~(RF_WRAP_FRAMES | RF_SHADOW_PLANE);
				ent->s.renderfx |= RF_WRAP_FRAMES;
			}
			continue;
		}

		if (g_gametype->integer != GT_SINGLE_PLAYER && ent->s.number < svs.iNumClients) {
			if (!SV_ClientIsVisibleCtx(ent->s.number, client - svs.clients, check, forward, right, ctx)) {
				if ( ctx && ctx->hasError ) {
					return;
				}
				SV_AddNonPVSSound(client, ent);
				continue;
			}
		}

		// add it
		SV_AddEntToSnapshot( svEnt, ent, eNums, portalEnt, portalsky, ctx);
		if ( ctx && ctx->hasError ) {
			return;
		}

		// if its a portal entity, add everything visible from its camera position
		if ( ent->r.svFlags & SVF_PORTAL && svEnt != portalEnt ) {
			SV_AddEntitiesVisibleFromPoint( ent->s.origin2, frame, eNums, svEnt, qfalse, client, angles, ctx );
			if ( ctx && ctx->hasError ) {
				return;
			}
		}
	}

	if (!portalsky && skyorigin && !portalEnt) {
		SV_AddEntitiesVisibleFromPoint(skyorigin->s.origin, frame, eNums, NULL, qtrue, client, angles, ctx);
	}
}

/*
=============
SV_ClearNonPVSClient

Clears the client's radar.
=============
*/
void SV_ClearNonPVSClient(client_t* client) {
	client->radarInfo = client - svs.clients;
}

/*
=============
SV_InitRadar

Initializes radar for all clients.
=============
*/
void SV_InitRadar() {
	int i;

	for (i = 0; i < svs.iNumClients; i++) {
		SV_ClearNonPVSClient(&svs.clients[i]);
	}
}

/*
=============
SV_PackNonPVSClient

Pack radar information into a 32-bit integer for a client.
=============
*/
void SV_PackNonPVSClient(radarUnpacked_t* unpacked, int* packed) {
	float inv;
	float x, y;
	float length;
	int packedX, packedY;
	int valid;

	if (com_radar_range && com_radar_range->value) {
		inv = 1.f / com_radar_range->value;
	} else {
		inv = 0;
	}

	x = inv * unpacked->x;
	y = inv * unpacked->y;

	length = sqrt(x * x + y * y);
	if (length > 1.f) {
		valid = 1;
		x *= 1.f / length;
		y *= 1.f / length;
	} else {
		valid = 0;
	}

	packedX = (int)((x * 63.f) + 63.5f);
	packedY = (int)((y * 63.f) + 63.5f);
	if (packedX < 0) {
		packedX = 0;
	} else if (packedX > 126) {
		packedX = 126;
	}

	if (packedY < 0) {
		packedY = 0;
	} else if (packedY > 126) {
		packedY = 126;
	}

	*packed = (packedY << 13) | unpacked->clientNum | (packedX << 6) | (((valid << 5) | (int)(unpacked->yaw
		* (32.f / 360.f)
		+ 32.5f) & 0x1F) << 20);
}

/*
=============
SV_SetNonPVSClient

Pack an invisible client (other) into the client's radar information.
=============
*/
void SV_SetNonPVSClient(client_t* client, client_t* other) {
	radarUnpacked_t radar;

	radar.clientNum = other - svs.clients;
	radar.x = other->gentity->s.origin[0] - client->gentity->s.origin[0];
	radar.y = other->gentity->s.origin[1] - client->gentity->s.origin[1];
	radar.yaw = other->gentity->s.angles[1];

	SV_PackNonPVSClient(&radar, &client->radarInfo);
	client->lastRadarTime[radar.clientNum] = svs.time;
}

/*
=============
SV_InTeamGame

Returns true if the client is in game and joined a team.
=============
*/
qboolean SV_InTeamGame(client_t* client) {
	return (client->state != CS_FREE && client->gentity && client->gentity->s.solid && client->gentity->s.eFlags & EF_ANY_TEAM);
}

/*
=============
SV_SameTeam

Returns true if both clients are on the same team.
=============
*/
qboolean SV_SameTeam(client_t* client1, client_t* client2) {
	return (client1->gentity->s.eFlags & EF_ANY_TEAM) == (client2->gentity->s.eFlags & EF_ANY_TEAM);
}

/*
=============
SV_IsTeamGame

Returns true if it's a team game.
=============
*/
qboolean SV_IsTeamGame() {
	return g_gametype->integer >= GT_TEAM;
}

/*
=============
SV_UpdateRadar

Updates the radar information for the specified client.
=============
*/
void SV_UpdateRadar(client_t* client) {
	client_t* other;
	client_t* mate;
	float deltaX, deltaY;
	float dist;
	int deltaTime;
	int bestTime;
	int i;

	mate = NULL;

	if (!SV_IsTeamGame()) {
		SV_ClearNonPVSClient(client);
		return;
	}

	if (!SV_InTeamGame(client)) {
		SV_ClearNonPVSClient(client);
		return;
	}

	bestTime = svs.time;

	for (i = 0; i < svs.iNumClients; i++) {
		other = &svs.clients[i];

		if (other == client) {
			continue;
		}

		if (!SV_InTeamGame(other)) {
			continue;
		}

		if (!SV_SameTeam(client, other)) {
			continue;
		}

		deltaX = other->gentity->s.origin[0] - client->gentity->s.origin[0];
		deltaY = other->gentity->s.origin[1] - client->gentity->s.origin[1];
		deltaTime = svs.time - client->lastRadarTime[i];
		dist = sqrt(deltaX * deltaX + deltaY * deltaY);

		if (dist > com_radar_range->value) {
			if (deltaTime < 1000) {
				continue;
			}

			deltaTime /= 2;
		}

		if (deltaTime > svs.time - bestTime) {
			bestTime = client->lastRadarTime[i];
			mate = other;
		}
	}

	if (!mate) {
		SV_ClearNonPVSClient(client);
		return;
	}

	SV_SetNonPVSClient(client, mate);
}

/*
=============
SV_BuildClientSnapshot

Decides which entities are going to be visible to the client, and
copies off the playerstate and areabits.

This properly handles multiple recursive portals, but the render
currently doesn't.

For viewing through other player's eyes, clent can be something other than client->gentity
=============
*/
static qboolean SV_BuildClientSnapshotCore( client_t *client, clientSnapshot_t *frame, snapshotEntityNumbers_t *entityNumbers, svSnapBuildCtx_t *ctx ) {
	vec3_t			org, ang;
	gentity_t		*clent, *ent;
	svEntity_t		*svEnt;
	int				viewEntNum, i;
	playerState_t	*ps;

	// clear everything in this snapshot
	entityNumbers->numSnapshotEntities = 0;
	Com_Memset( frame->areabits, 0, sizeof( frame->areabits ) );
	// https://zerowing.idsoftware.com/bugzilla/show_bug.cgi?id=62
	frame->num_entities = 0;

	clent = client->gentity;
	if ( !clent || client->state == CS_ZOMBIE ) {
		return qfalse;
	}

	if ( ctx ) {
		Com_Memset( ctx->seen, 0, sizeof( ctx->seen ) );
	} else {
		sv.snapshotCounter++;
	}

	// grab the current playerState_t
	ps = SV_GameClientNum( client - svs.clients );
	frame->ps = *ps;
	if ( ( clent->r.svFlags & SVF_NEWESTMOVE ) && clent->client && clent->client->newestMove.commandTime ) {
		PlayerMove_Report( &frame->ps, &clent->client->newestMove );
	}
	frame->ps.net_pm_flags = CPT_DenormalizePlayerStateFlags( ps->pm_flags );
	frame->ps.iNetViewModelAnim = CPT_DenormalizeViewModelAnim( ps->iViewModelAnim );

	// Added in Reloaded: first-person spectating through another client's eyes.
	viewEntNum = client - svs.clients;
	if ( clent->r.svFlags & SVF_VIEWCLIENT ) {
		int viewClient = clent->r.viewClient;

		// bots have no server client, they use game client slots after sv_maxclients,
		// so check the game entity rather than svs.clients
		if ( viewClient >= 0 && viewClient < MAX_CLIENTS && viewClient != viewEntNum ) {
			gentity_t *viewEnt = SV_GentityNum( viewClient );

			if ( viewEnt->inuse && viewEnt->s.eType == ET_PLAYER ) {
				frame->ps.clientNum = viewClient;
				viewEntNum = viewClient;
			}
		}
	}

	svEnt = SV_SvEntityForGentityCtx( SV_GentityNum( viewEntNum ), ctx );
	if ( ctx && ctx->hasError ) {
		return qfalse;
	}

	// find the client's viewpoint
	if ( ps->pm_flags & PMF_CAMERA_VIEW ) {
		VectorCopy( ps->camera_origin, org );
		VectorCopy( ps->camera_angles, ang );
	} else {
		VectorCopy( ps->vEyePos, org );
		VectorCopy( ps->viewangles, ang );
	}

	// Added in Reloaded: rotate usageIndex salt on first-person view switch.
	if ( viewEntNum != client->lastViewEntNum ) {
		if ( client->lastViewEntNum >= 0 && client->lastViewEntNum < MAX_CLIENTS ) {
			client->viewUsageSalt[client->lastViewEntNum] = client->viewUsageSalt[client->lastViewEntNum] % 65534 + 1;
		}
		client->viewUsageSalt[viewEntNum] = client->viewUsageSalt[viewEntNum] % 65534 + 1;
		client->lastViewEntNum = viewEntNum;
	}

	SV_AddEntToSnapshot( svEnt, SV_GentityNum( viewEntNum ), entityNumbers, NULL, qfalse, ctx );
	if ( ctx && ctx->hasError ) {
		return qfalse;
	}

	// add all the entities directly visible to the eye, which
	// may include portal entities that merge other viewpoints
	SV_AddEntitiesVisibleFromPoint( org, frame, entityNumbers, NULL, qfalse, client, ang, ctx );
	if ( ctx && ctx->hasError ) {
		return qfalse;
	}

	// if there were portals visible, there may be out of order entities
	// in the list which will need to be resorted for the delta compression
	// to work correctly.  This also catches the error condition
	// of an entity being included twice.
	SV_SortSnapshotEntitiesCtx( entityNumbers, ctx );
	if ( ctx && ctx->hasError ) {
		return qfalse;
	}

	// now that all viewpoint's areabits have been OR'd together, invert
	// all of them to make it a mask vector, which is what the renderer wants
	for ( i = 0; i < MAX_MAP_AREA_BYTES / 4; i++ ) {
		((int *)frame->areabits)[i] = ((int *)frame->areabits)[i] ^ -1;
	}

	for ( i = 0; i < entityNumbers->numSnapshotEntities; i++ ) {
		ent = SV_GentityNum( entityNumbers->snapshotEntities[i] );
		if ( (unsigned)ent->s.number >= MAX_GENTITIES ) {
			if ( ctx ) {
				ctx->hasError = qtrue;
				ctx->errorCode = ERR_FATAL;
				snprintf( ctx->errorMsg, sizeof( ctx->errorMsg ), "Invalid snapshot entity number %i", ent->s.number );
				return qfalse;
			}
			Com_Error( ERR_FATAL, "Invalid snapshot entity number %i", ent->s.number );
		}
		if ( ent->client && ent->s.number < svs.iNumClients ) {
			assert( ent->s.number < MAX_CLIENTS );
			client->lastRadarTime[ent->s.number] = svs.time;
		}
	}

	return qtrue;
}

static void SV_BuildClientSnapshot( client_t *client ) {
	clientSnapshot_t			*frame;
	snapshotEntityNumbers_t		entityNumbers;
	int							i;
	gentity_t					*ent;

	// this is the frame we are creating
	frame = &client->frames[ client->netchan.outgoingSequence & PACKET_MASK ];
	if ( !SV_BuildClientSnapshotCore( client, frame, &entityNumbers, NULL ) ) {
		return;
	}

	// copy the entity states out
	frame->num_entities = 0;
	frame->first_entity = svs.nextSnapshotEntities;
	for ( i = 0 ; i < entityNumbers.numSnapshotEntities ; i++ ) {
		ent = SV_GentityNum(entityNumbers.snapshotEntities[i]);

		// Added in Reloaded
		//  a usageIndex of this client's own after a first-person view change (see above),
		//  in [1, 65535] like the server's (0 is what the cgame resets entities to).
		//  The store shares identical states only, so a salted copy gets a value of its own.
		if (ent->s.number < MAX_CLIENTS && client->viewUsageSalt[ent->s.number] && ent->s.usageIndex > 0) {
			entityState_t salted;

			memcpy( &salted, &ent->s, sizeof( salted ) );
			salted.usageIndex = (salted.usageIndex - 1 + client->viewUsageSalt[ent->s.number]) % 65535 + 1;
			SV_StoreSnapshotEntity( &svs.snapshotEntities, svs.nextSnapshotEntities % svs.numSnapshotEntities, &salted );
		} else {
			SV_StoreSnapshotEntity( &svs.snapshotEntities, svs.nextSnapshotEntities % svs.numSnapshotEntities, &ent->s );
		}
		svs.nextSnapshotEntities++;
		// this should never hit, map should always be restarted first in SV_Frame
		if ( svs.nextSnapshotEntities >= 0x7FFFFFFE ) {
			Com_Error(ERR_FATAL, "svs.nextSnapshotEntities wrapped");
		}
		frame->num_entities++;
	}

	SV_UpdateRadar(client);
    frame->ps.radarInfo = client->radarInfo;
}

#ifdef USE_VOIP
/*
==================
SV_WriteVoipToClient

Check to see if there is any VoIP queued for a client, and send if there is.
==================
*/
static void SV_WriteVoipToClient(client_t *cl, msg_t *msg)
{
	int totalbytes = 0;
	int i;
	voipServerPacket_t *packet;

	if(cl->queuedVoipPackets)
	{
		// Write as many VoIP packets as we reasonably can...
		for(i = 0; i < cl->queuedVoipPackets; i++)
		{
			packet = cl->voipPacket[(i + cl->queuedVoipIndex) % ARRAY_LEN(cl->voipPacket)];

			if(!*cl->downloadName)
			{
        			totalbytes += packet->len;
	        		if (totalbytes > (msg->maxsize - msg->cursize) / 2)
		        		break;

        			MSG_WriteByte(msg, svc_voipOpus);
        			MSG_WriteShort(msg, packet->sender);
	        		MSG_WriteByte(msg, (byte) packet->generation);
		        	MSG_WriteLong(msg, packet->sequence);
		        	MSG_WriteByte(msg, packet->frames);
        			MSG_WriteShort(msg, packet->len);
        			MSG_WriteBits(msg, packet->flags, VOIP_FLAGCNT);
	        		MSG_WriteData(msg, packet->data, packet->len);
                        }

			Z_Free(packet);
		}

		cl->queuedVoipPackets -= i;
		cl->queuedVoipIndex += i;
		cl->queuedVoipIndex %= ARRAY_LEN(cl->voipPacket);
	}
}
#endif

/*
=======================
SV_SendMessageToClient

Called by SV_SendClientSnapshot and SV_SendClientGameState
=======================
*/
void SV_SendMessageToClient(msg_t *msg, client_t *client)
{
	// record information about the message
	client->frames[client->netchan.outgoingSequence & PACKET_MASK].messageSize = msg->cursize;
	client->frames[client->netchan.outgoingSequence & PACKET_MASK].messageSent = svs.time;
	client->frames[client->netchan.outgoingSequence & PACKET_MASK].messageAcked = -1;

	// send the datagram
	SV_Netchan_Transmit(client, msg);
}

static qboolean SV_EncodeClientSnapshotBody( client_t *client, msg_t *msg, byte *buf, size_t bufSize, int *outDprintfFlags, qboolean includeVoip ) {
	MSG_Init( msg, buf, bufSize );
	msg->allowoverflow = qtrue;

	// NOTE, MRE: all server->client messages now acknowledge
	// let the client know which reliable clientCommands we have received
	MSG_WriteLong( msg, client->lastClientCommand );

	if ( g_gametype->integer <= GT_SINGLE_PLAYER
		|| ( client->serverIdAcknowledge >= sv.restartedServerId && client->serverIdAcknowledge <= sv.serverId ) ) {
		// (re)send any reliable server commands
		SV_UpdateServerCommandsToClient( client, msg );

		// send over all the relevant entityState_t and the playerState_t
		SV_WriteSnapshotToClientEx( client, msg, outDprintfFlags );

		// clear the sounds on the client, preventing them to be sent each packet
		SV_ClearSounds( client );

		// clear center print, preventing it to be sent each packet
		client->stringToPrint[0] = 0;

		// su44: write any pending MoHAA cg messages
		SV_WriteCGMToClient( client, msg );

#ifdef USE_VOIP
		if ( includeVoip ) {
			SV_WriteVoipToClient( client, msg );
		}
#else
		(void)includeVoip;
#endif
		return qtrue;
	}

	// Fixed in 2.0: don't send snapshots until the player has acknowledged the server id.
	MSG_WriteSVC( msg, svc_nop );
	return qfalse;
}

/*
=======================
SV_SendClientSnapshot

Also called by SV_FinalMessage

=======================
*/
void SV_SendClientSnapshot( client_t *client ) {
	byte		msg_buf[MAX_MSGLEN];
	msg_t		msg;

	// Standalone sends must not borrow states from a previous pass or map.
	if ( !snapshotListActive ) {
		SV_DeltaCacheNewFrame();
	}

	// build the snapshot
	SV_BuildClientSnapshot( client );

	// bots need to have their snapshots build, but
	// the query them directly without needing to be sent
	if ( client->gentity && client->gentity->r.svFlags & SVF_MONSTER ) {
		return;
	}

	SV_EncodeClientSnapshotBody( client, &msg, msg_buf, sizeof( msg_buf ), NULL, qtrue );

	// check for overflow
	if ( msg.overflowed ) {
		Com_Printf ("WARNING: msg overflowed for %s\n", client->name);
		MSG_Clear (&msg);
	}

	SV_SendMessageToClient( &msg, client );
}

#ifdef __APPLE__
typedef struct {
	qboolean				valid;
	qboolean				isMonster;
	qboolean				ackSnapshot;
	qboolean				hasEncodeError;
	int						encodeErrorCode;
	char					encodeErrorMsg[128];
	int						dprintfFlags;
	snapshotEntityNumbers_t	entityNumbers;
	svSnapBuildCtx_t		ctx;
	msg_t					msg;
	byte					msgBuf[MAX_MSGLEN];
} __attribute__((aligned(128))) svSnapParallelWork_t;

static svSnapParallelWork_t *sv_snapWork = NULL;

void SV_ShutdownParallelSnapshots( void ) {
	int i;
	if ( sv_snapWork ) {
		free( sv_snapWork );
		sv_snapWork = NULL;
	}
	for ( i = 0; i < MAX_SNAP_WORKERS; i++ ) {
		if ( sv_workerDeltaCaches[i] ) {
			free( sv_workerDeltaCaches[i] );
			sv_workerDeltaCaches[i] = NULL;
		}
	}
	CM_ShutdownParallelWorkers();
	Com_Memset( sv_commitCachedStamp, 0, sizeof( sv_commitCachedStamp ) );
}

static void SV_BuildClientSnapshot_Parallel( client_t *client, svSnapParallelWork_t *work ) {
	clientSnapshot_t *frame = &client->frames[ client->netchan.outgoingSequence & PACKET_MASK ];
	gentity_t *clent = client->gentity;

	work->valid = qfalse;
	work->isMonster = ( clent && ( clent->r.svFlags & SVF_MONSTER ) ) ? qtrue : qfalse;
	work->ackSnapshot = qfalse;
	work->hasEncodeError = qfalse;
	work->encodeErrorCode = 0;
	work->encodeErrorMsg[0] = 0;
	work->dprintfFlags = 0;
	work->ctx.hasError = qfalse;
	work->ctx.errorCode = 0;
	work->ctx.errorMsg[0] = 0;

	if ( !SV_BuildClientSnapshotCore( client, frame, &work->entityNumbers, &work->ctx ) ) {
		return;
	}

	SV_UpdateRadar( client );
	frame->ps.radarInfo = client->radarInfo;
	work->valid = qtrue;
}

static inline void SV_StoreSnapshotEntityCached( snapshotStore_t *store, int slot, snapshotValue_t *cached ) {
	snapshotValue_t *old = store->slots[slot];
	if ( old == cached ) {
		return;
	}
	if ( old && --old->refs == 0 ) {
		snapshotValue_t **latest = &store->latest[old->state.number];
		if ( *latest == old ) {
			*latest = NULL;
		}
		old->nextFree = store->freeList;
		store->freeList = old;
	}
	cached->refs++;
	store->slots[slot] = cached;
}

static void SV_CommitClientSnapshot_Seq( client_t *client, svSnapParallelWork_t *work ) {
	clientSnapshot_t	*frame;
	gentity_t			*ent;
	int					i;
	const int			netTime = svs.time - svs.startTime;

	if ( work->ctx.hasError ) {
		Com_Error( work->ctx.errorCode, "%s", work->ctx.errorMsg );
	}
	if ( !work->valid ) {
		return;
	}

	frame = &client->frames[ client->netchan.outgoingSequence & PACKET_MASK ];
	frame->num_entities = 0;
	frame->first_entity = svs.nextSnapshotEntities;

	for ( i = 0; i < work->entityNumbers.numSnapshotEntities; i++ ) {
		int num = work->entityNumbers.snapshotEntities[i];
		byte rf = work->ctx.rfBits[num];
		int ringSlot = svs.nextSnapshotEntities % svs.numSnapshotEntities;

		ent = SV_GentityNum( num );
		ent->r.lastNetTime = netTime;

		if ( rf == 0 && !( num < MAX_CLIENTS && client->viewUsageSalt[num] && ent->s.usageIndex > 0 ) ) {
			if ( sv_commitCachedStamp[num] == sv_commitStamp
				&& sv_commitCachedVal[num]
				&& svs.snapshotEntities.latest[num] == sv_commitCachedVal[num] ) {
				SV_StoreSnapshotEntityCached( &svs.snapshotEntities, ringSlot, sv_commitCachedVal[num] );
			} else {
				ent->s.renderfx &= ~( RF_SHADOW_PLANE | RF_WRAP_FRAMES | RF_SKYENTITY );
				SV_StoreSnapshotEntity( &svs.snapshotEntities, ringSlot, &ent->s );
				sv_commitCachedVal[num] = svs.snapshotEntities.slots[ringSlot];
				sv_commitCachedStamp[num] = sv_commitStamp;
			}
		} else {
			ent->s.renderfx = ( ent->s.renderfx & ~( RF_SHADOW_PLANE | RF_WRAP_FRAMES | RF_SKYENTITY ) )
				| ( ( rf & SNAP_RF_SHADOW_PLANE ) ? RF_SHADOW_PLANE : 0 )
				| ( ( rf & SNAP_RF_WRAP_FRAMES ) ? RF_WRAP_FRAMES : 0 )
				| ( ( rf & SNAP_RF_SKYENTITY ) ? RF_SKYENTITY : 0 );
			sv_commitCachedStamp[num] = 0;

			if ( ent->s.number < MAX_CLIENTS && client->viewUsageSalt[ent->s.number] && ent->s.usageIndex > 0 ) {
				entityState_t salted;

				memcpy( &salted, &ent->s, sizeof( salted ) );
				salted.usageIndex = ( salted.usageIndex - 1 + client->viewUsageSalt[ent->s.number] ) % 65535 + 1;
				SV_StoreSnapshotEntity( &svs.snapshotEntities, ringSlot, &salted );
			} else {
				SV_StoreSnapshotEntity( &svs.snapshotEntities, ringSlot, &ent->s );
			}
		}
		svs.nextSnapshotEntities++;
		if ( svs.nextSnapshotEntities >= 0x7FFFFFFE ) {
			Com_Error( ERR_FATAL, "svs.nextSnapshotEntities wrapped" );
		}
		frame->num_entities++;
	}
}

static void SV_EncodeClientSnapshot_Parallel( client_t *client, svSnapParallelWork_t *work ) {
	if ( work->isMonster ) {
		return;
	}
	MSG_ClearParallelError();
	work->ackSnapshot = SV_EncodeClientSnapshotBody( client, &work->msg, work->msgBuf, sizeof( work->msgBuf ), &work->dprintfFlags, qfalse );
	if ( MSG_TakeParallelError( &work->encodeErrorCode, work->encodeErrorMsg, sizeof( work->encodeErrorMsg ) ) ) {
		work->hasEncodeError = qtrue;
	}
}

static qboolean SV_ParallelBatchWouldEvictDelta( const int *activeIdx, int nActive ) {
	int64_t batchEnd = svs.nextSnapshotEntities;
	int64_t simNext = svs.nextSnapshotEntities;
	int i;

	for ( i = 0; i < nActive; i++ ) {
		if ( sv_snapWork[i].ctx.hasError ) {
			return qtrue;	// preserve exact serial commit/error point on main thread
		}
		if ( sv_snapWork[i].valid ) {
			batchEnd += sv_snapWork[i].entityNumbers.numSnapshotEntities;
		}
	}

	for ( i = 0; i < nActive; i++ ) {
		const client_t *c = &svs.clients[activeIdx[i]];
		if ( sv_snapWork[i].valid ) {
			simNext += sv_snapWork[i].entityNumbers.numSnapshotEntities;
		}
		if ( sv_snapWork[i].isMonster || c->deltaMessage <= 0 || c->state != CS_ACTIVE ) {
			continue;
		}
		if ( c->netchan.outgoingSequence - c->deltaMessage >= SNAPSHOT_DELTA_LIMIT ) {
			continue;
		}
		{
			const clientSnapshot_t *oldframe = &c->frames[ c->deltaMessage & PACKET_MASK ];
			const int64_t serialCutoff = simNext - svs.numSnapshotEntities;
			const int64_t batchCutoff = batchEnd - svs.numSnapshotEntities;
			if ( (int64_t)oldframe->first_entity > serialCutoff
				&& (int64_t)oldframe->first_entity <= batchCutoff ) {
				return qtrue;
			}
		}
	}

	return qfalse;
}
#else
void SV_ShutdownParallelSnapshots( void ) {}
#endif

static void SV_SendClientMessages_Serial( void ) {
	int			i;
	int			rate;
	client_t	*c;

	// send a message to each connected client (exact stock eligibility and rate timing)
	for ( i = 0; i < sv_maxclients->integer; i++ ) {
		c = &svs.clients[i];

		if ( !c->state )
			continue;		// not connected

		if ( svs.time - c->lastSnapshotTime < c->snapshotMsec * com_timescale->value )
			continue;		// It's not time yet

		if ( !SV_IsValidSnapshotClient( c, &svs ) ) {
			// Don't fill the effects buffer with old events during an outage.
			// Keep reliable commands and queued packets for normal delivery.
			if ( svs.time - c->lastPacketTime >= SNAPSHOT_SILENCE_MSEC ) {
				SV_DiscardCGMessages( i );
			}
			continue;
		}

		if ( *c->downloadName )
			continue;		// Client is downloading, don't send snapshots

		if ( SV_Netchan_HasPending( c ) ) {
			c->rateDelayed = qtrue;
			continue;		// Drop this snapshot if the packet queue is still full or delta compression will break
		}

		rate = SV_RateMsec( c );

		if ( !( c->netchan.remoteAddress.type == NA_LOOPBACK ||
		        ( sv_lanForceRate->integer && Sys_IsLANAddress( c->netchan.remoteAddress ) ) ) ) {
			// rate control for clients not on LAN
			if ( rate > 0 ) {
				// Not enough time since last packet passed through the line
				c->rateDelayed = qtrue;
				continue;
			}
		}

		// generate and send a new message
		SV_SendClientSnapshot( c );
		c->lastSnapshotTime = svs.time;
		c->rateDelayed = qfalse;
	}
}

/*
=======================
SV_SendClientMessages
=======================
*/
void SV_SendClientMessages(void)
{
	SV_DeltaCacheNewFrame();
	snapshotListActive = qtrue;
	snapshotListBuilt = qfalse;

#ifdef __APPLE__
	{
		const int mode = sv_parallelSnapshots ? sv_parallelSnapshots->integer : 0;
		const qboolean allowParallel = ( mode >= 2 ) || ( mode == 1 && com_dedicated && com_dedicated->integer );
		const int minParallel = ( sv_netoptimize && sv_netoptimize->integer >= NETO_ALWAYS
			&& g_netoptimize && g_netoptimize->integer ) ? 4 : 8;
		int nWorkers = sv_parallelSnapshotsThreads ? sv_parallelSnapshotsThreads->integer : 4;

		if ( nWorkers < 1 ) {
			nWorkers = 1;
		} else if ( nWorkers > MAX_SNAP_WORKERS ) {
			nWorkers = MAX_SNAP_WORKERS;
		}

		if ( allowParallel && nWorkers >= 2 && sv.state == SS_GAME ) {
			int i;
			int eligibleNonBot = 0;

			// Side-effect-free pre-check so serial mode never alters rate evaluation timing.
			for ( i = 0; i < sv_maxclients->integer; i++ ) {
				const client_t *c = &svs.clients[i];
				if ( !c->state ) {
					continue;
				}
				if ( svs.time - c->lastSnapshotTime < c->snapshotMsec * com_timescale->value ) {
					continue;
				}
				if ( !SV_IsValidSnapshotClient( c, &svs ) || *c->downloadName || SV_Netchan_HasPending( c ) ) {
					continue;
				}
				if ( !( c->netchan.remoteAddress.type == NA_LOOPBACK ||
				        ( sv_lanForceRate->integer && Sys_IsLANAddress( c->netchan.remoteAddress ) ) ) ) {
					if ( SV_RateMsec( c ) > 0 ) {
						continue;
					}
				}
				if ( c->netchan.remoteAddress.type != NA_BOT
					&& !( c->gentity && ( c->gentity->r.svFlags & SVF_MONSTER ) ) ) {
					eligibleNonBot++;
				}
			}

			if ( eligibleNonBot >= minParallel ) {
				int activeIdx[MAX_CLIENTS];
				int nActive = 0;
				qboolean hasLiveClient = qfalse;

				if ( !sv_snapWork ) {
					void *mem = NULL;
					if ( posix_memalign( &mem, 128, MAX_CLIENTS * sizeof( svSnapParallelWork_t ) ) == 0 ) {
						sv_snapWork = (svSnapParallelWork_t *)mem;
						Com_Memset( sv_snapWork, 0, MAX_CLIENTS * sizeof( svSnapParallelWork_t ) );
					}
				}

				if ( sv_snapWork && CM_PrepareParallelWorkers( nWorkers ) ) {
					for ( i = 0; i < sv_maxclients->integer; i++ ) {
						client_t *c = &svs.clients[i];
						if ( !c->state ) {
							continue;
						}
						if ( svs.time - c->lastSnapshotTime < c->snapshotMsec * com_timescale->value ) {
							continue;
						}
						if ( !SV_IsValidSnapshotClient( c, &svs ) ) {
							if ( svs.time - c->lastPacketTime >= SNAPSHOT_SILENCE_MSEC ) {
								SV_DiscardCGMessages( i );
							}
							continue;
						}
						if ( *c->downloadName ) {
							continue;
						}
						if ( SV_Netchan_HasPending( c ) ) {
							c->rateDelayed = qtrue;
							continue;
						}
						if ( !( c->netchan.remoteAddress.type == NA_LOOPBACK ||
						        ( sv_lanForceRate->integer && Sys_IsLANAddress( c->netchan.remoteAddress ) ) ) ) {
							if ( SV_RateMsec( c ) > 0 ) {
								c->rateDelayed = qtrue;
								continue;
							}
						}
						if ( nActive < MAX_CLIENTS ) {
							activeIdx[nActive++] = i;
							if ( c->gentity && c->state != CS_ZOMBIE ) {
								hasLiveClient = qtrue;
							}
						}
					}

					if ( nActive > 0 ) {
						const int *activePtr = activeIdx;
						int useWorkers = nWorkers > nActive ? nActive : nWorkers;
						dispatch_queue_t q = dispatch_get_global_queue( QOS_CLASS_USER_INTERACTIVE, 0 );

						// Hoist shared entity pre-pass once on main thread (only when a live client will use it)
						if ( hasLiveClient ) {
							SV_BuildSnapshotEntityList();
						}

						// Phase 1: Parallel snapshot visibility, PVS/FatPVS, anti-wallhack traces, sort & radar
						CM_SetParallelActive( qtrue );
						{
							__block _Atomic int nextSlot = 0;
							dispatch_apply( (size_t)useWorkers, q, ^(size_t workerIdx) {
								CM_BindParallelWorker( (int)workerIdx );
								for ( ;; ) {
									int slot = atomic_fetch_add_explicit( &nextSlot, 1, memory_order_relaxed );
									if ( slot >= nActive ) {
										break;
									}
									SV_BuildClientSnapshot_Parallel( &svs.clients[activePtr[slot]], &sv_snapWork[slot] );
								}
								CM_BindParallelWorker( -1 );
							} );
						}
						CM_SetParallelActive( qfalse );

						if ( ++sv_commitStamp == 0 ) {
							Com_Memset( sv_commitCachedStamp, 0, sizeof( sv_commitCachedStamp ) );
							sv_commitStamp = 1;
						}

						if ( SV_ParallelBatchWouldEvictDelta( activeIdx, nActive ) ) {
							// Preserve bit-exact serial delta selection & error ordering: commit and encode
							// each client before advancing svs.nextSnapshotEntities for later clients.
							for ( i = 0; i < nActive; i++ ) {
								client_t *c = &svs.clients[activeIdx[i]];
								SV_CommitClientSnapshot_Seq( c, &sv_snapWork[i] );
								if ( !sv_snapWork[i].isMonster ) {
									SV_EncodeClientSnapshotBody( c, &sv_snapWork[i].msg, sv_snapWork[i].msgBuf, sizeof( sv_snapWork[i].msgBuf ), NULL, qtrue );
									if ( sv_snapWork[i].msg.overflowed ) {
										Com_Printf( "WARNING: msg overflowed for %s\n", c->name );
										MSG_Clear( &sv_snapWork[i].msg );
									}
									SV_SendMessageToClient( &sv_snapWork[i].msg, c );
								}
								c->lastSnapshotTime = svs.time;
								c->rateDelayed = qfalse;
							}
						} else {
							// Sequential Bridge: Commit entity states into deduplicating ring in exact client order
							for ( i = 0; i < nActive; i++ ) {
								SV_CommitClientSnapshot_Seq( &svs.clients[activePtr[i]], &sv_snapWork[i] );
							}

							// Phase 2: Parallel delta compression + Huffman packet encoding into per-client buffers
							sv_parallelDeltaActive = qtrue;
							MSG_SetParallelWrite( qtrue );
							{
								__block _Atomic int nextSlot = 0;
								dispatch_apply( (size_t)useWorkers, q, ^(size_t workerIdx) {
									sv_workerSlot = (int)workerIdx;
									for ( ;; ) {
										int slot = atomic_fetch_add_explicit( &nextSlot, 1, memory_order_relaxed );
										if ( slot >= nActive ) {
											break;
										}
										SV_EncodeClientSnapshot_Parallel( &svs.clients[activePtr[slot]], &sv_snapWork[slot] );
									}
									sv_workerSlot = -1;
								} );
							}
							MSG_SetParallelWrite( qfalse );
							sv_parallelDeltaActive = qfalse;

							// Phase 3: Sequential deferred error/DPrintf + UDP send + stats in exact client order
							for ( i = 0; i < nActive; i++ ) {
								client_t *c = &svs.clients[activeIdx[i]];
								if ( sv_snapWork[i].hasEncodeError ) {
									Com_Error( sv_snapWork[i].encodeErrorCode, "%s", sv_snapWork[i].encodeErrorMsg );
								}
								if ( sv_snapWork[i].dprintfFlags & SNAP_DPRINTF_OUTDATED_PKT ) {
									Com_DPrintf( "%s: Delta request from out of date packet.\n", c->name );
								}
								if ( sv_snapWork[i].dprintfFlags & SNAP_DPRINTF_OUTDATED_ENTS ) {
									Com_DPrintf( "%s: Delta request from out of date entities.\n", c->name );
								}
								if ( sv_snapWork[i].dprintfFlags & SNAP_DPRINTF_AREA_BYTES ) {
									Com_DPrintf( "WARNING: area bytes exceeds 255!  Bad!  Bad!" );
								}
								if ( !sv_snapWork[i].isMonster ) {
#ifdef USE_VOIP
									if ( sv_snapWork[i].ackSnapshot ) {
										SV_WriteVoipToClient( c, &sv_snapWork[i].msg );
									}
#endif
									if ( sv_snapWork[i].msg.overflowed ) {
										Com_Printf( "WARNING: msg overflowed for %s\n", c->name );
										MSG_Clear( &sv_snapWork[i].msg );
									}
									SV_SendMessageToClient( &sv_snapWork[i].msg, c );
								}
								c->lastSnapshotTime = svs.time;
								c->rateDelayed = qfalse;
							}
						}
					}

					snapshotListActive = qfalse;
					return;
				}
			}
		}
	}
#endif

	SV_SendClientMessages_Serial();
	snapshotListActive = qfalse;
}
