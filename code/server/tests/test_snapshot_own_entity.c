// SPDX-License-Identifier: GPL-2.0-or-later
// A client's own entity is in its snapshot once, whatever the game has left in
// its slot (SV_BuildClientSnapshot): twice stops the server for everyone.
#define DEDICATED
#include "../sv_snapshot.c"

#define CHECK(c) do { if ( !(c) ) { fprintf( stderr, "Line %d failed: %s\n", __LINE__, #c ); return 1; } } while (0)

#define SLOTS		3
#define ENTITIES	4		// the slots, then one entity of the map
#define RING		( SLOTS * PACKET_BACKUP * SNAPSHOT_RING_ENTITIES )

server_t		sv;
serverStatic_t	svs;
static cvar_t	zero, one = { .integer = 1, .value = 1 }, protocol = { .integer = PROTOCOL_MOH };
cvar_t	*com_protocol = &protocol, *com_radar_range = &one, *g_gametype = &one, *sv_drawentities = &one;
cvar_t	*g_netoptimize = &zero, *sv_netoptimize = &zero, *sv_netoptimize_vistime = &zero, *sv_fatpvs = &zero;

static gentity_t		ents[ENTITIES];
static gclient_t		states[SLOTS];
static client_t			clients[SLOTS];
static snapshotValue_t	values[RING + 1], *ring[RING];

gentity_t *SV_GentityNum( int num ) { return &ents[num]; }
playerState_t *SV_GameClientNum( int num ) { return &states[num].ps; }
svEntity_t *SV_SvEntityForGentity( gentity_t *ent ) { return &sv.svEntities[ent->s.number]; }
void QDECL Com_Error( int code, const char *fmt, ... ) { fprintf( stderr, "%s\n", fmt ); exit( 1 ); }

// one cluster, which sees itself
static byte pvs[1] = { 1 };
int CM_PointLeafnum( const vec3_t p ) { return 0; }
int CM_LeafArea( int leaf ) { return 0; }
int CM_LeafCluster( int leaf ) { return 0; }
int CM_NumClusters( void ) { return 1; }
int CM_NumAreas( void ) { return 1; }
int CM_NumInlineModels( void ) { return 1; }
int CM_BoxLeafnums( const vec3_t mins, const vec3_t maxs, int *list, int size, int *last ) { return 0; }
byte *CM_ClusterPVS( int cluster ) { return pvs; }
qboolean CM_AreasConnected( int a, int b ) { return qtrue; }
qboolean CM_AreasConnectedSafe( int a, int b, qboolean *outInvalid ) { (void)a; (void)b; if ( outInvalid ) *outInvalid = qfalse; return qtrue; }
int CM_WriteAreaBits( byte *buffer, int area ) { return 0; }
uint32_t CPT_DenormalizePlayerStateFlags( uint32_t flags ) { return flags; }
int CPT_DenormalizeViewModelAnim( int anim ) { return anim; }

// The corner clears when the visibility trace projects its target past x = 26.
void CM_BoxTrace( trace_t *r, const vec3_t a, const vec3_t b, const vec3_t c, const vec3_t d, clipHandle_t m, int k, int y ) {
	r->fraction = b[0] > 26 ? 1.0f : 0.5f;
}
void CM_TransformedBoxTrace( trace_t *r, const vec3_t a, const vec3_t b, const vec3_t c, const vec3_t d, clipHandle_t m, int k, const vec3_t o, const vec3_t g, int y ) {}
void CM_SetParallelActive( qboolean active ) { (void)active; }
qboolean CM_IsParallelActive( void ) { return qfalse; }
qboolean CM_PrepareParallelWorkers( int numWorkers ) { (void)numWorkers; return qtrue; }
void CM_BindParallelWorker( int slot ) { (void)slot; }
void CM_ShutdownParallelWorkers( void ) {}
void MSG_SetParallelWrite( qboolean active ) { (void)active; }
void MSG_ClearParallelError( void ) {}
qboolean MSG_TakeParallelError( int *outCode, char *outMsg, size_t outSize ) { (void)outCode; (void)outMsg; (void)outSize; return qfalse; }
int SV_AreaEntities( const vec3_t mins, const vec3_t maxs, int *list, int max ) { return 0; }
clipHandle_t SV_ClipHandleForEntity( const gentity_t *ent ) { return 0; }
void SV_ClientSound( client_t *c, vec3_t *org, int ent, int channel, int sound, float volume, float mindist, float pitch, float maxdist, qboolean streamed ) {}

static void spawn( int num, int type ) {
	ents[num].s.number = num;
	ents[num].s.parent = ENTITYNUM_NONE;
	ents[num].s.eType = type;
	ents[num].s.modelindex = 1;
	ents[num].inuse = ents[num].r.linked = qtrue;
	sv.svEntities[num].numClusters = 1;
}

// The numbers in the client's snapshot, in order, as one decimal ("0 1 3" is 1013).
static int snapshot( int num ) {
	const clientSnapshot_t *frame = &clients[num].frames[0];
	int i, list = 1;

	SV_BuildClientSnapshot( &clients[num] );
	for ( i = 0; i < frame->num_entities; i++ ) {
		list = list * 10 + ring[frame->first_entity + i]->state.number;
	}
	return list;
}

int main( void ) {
	int i;

	sv.state = SS_GAME;
	sv.num_entities = ENTITIES;
	svs.clients = clients;
	svs.iNumClients = SLOTS;
	svs.numSnapshotEntities = RING;
	svs.snapshotEntities.slots = ring;
	svs.snapshotEntities.unused = values;
	for ( i = 0; i < SLOTS; i++ ) {
		ents[i].client = &states[i];
		clients[i].gentity = &ents[i];
		clients[i].state = CS_ACTIVE;
	}

	// Player 0 plays while client 1 loads the map in a slot nobody used on
	// it: its entity still has number 0, player 0's.
	spawn( 0, ET_PLAYER );
	spawn( 3, ET_GENERAL );
	clients[1].state = CS_PRIMED;
	CHECK( snapshot( 0 ) == 103 );
	CHECK( snapshot( 1 ) == 103 );

	// In the world, everyone has their own number.
	spawn( 1, ET_PLAYER );
	spawn( 2, ET_PLAYER );
	clients[1].state = CS_ACTIVE;
	states[1].ps.clientNum = 1;
	states[2].ps.clientNum = 2;
	for ( i = 0; i < SLOTS; i++ ) {
		CHECK( snapshot( i ) == 10123 );
	}

	// A private preview would clear the corner at 189 units/s. The clock at
	// 157 does not. Only changing the clock should make player 1 visible.
	{
		static cvar_t always = { .integer = NETO_ALWAYS };
		playerState_t *ps = &states[1].ps, *move = &states[1].newestMove;
		const playerState_t *sent = &clients[1].frames[0].ps;

		sv_netoptimize = &always;
		g_netoptimize = &one;
		sv.frameTime = 0.05f;
		svs.time = 2100;
		ps->vEyePos[1] = 200;
		ps->commandTime = 2000;
		ps->velocity[0] = ps->speed = 157;
		*move = *ps;
		move->commandTime = 2030;
		move->velocity[0] = 189;
		move->speed = 262;
		CHECK( snapshot( 0 ) == 103 );
		ents[1].r.svFlags |= SVF_NEWESTMOVE;
		snapshot( 1 );
		CHECK( sent->commandTime == 2030 && sent->velocity[0] == 189 && sent->speed == 262 );
		CHECK( ps->commandTime == 2000 && ps->velocity[0] == 157 && ps->speed == 157 );
		CHECK( snapshot( 0 ) == 103 );
		ps->velocity[0] = 189;
		CHECK( snapshot( 0 ) == 1013 );
		ps->speed = 262;
		move->speed = 157;
		snapshot( 1 );
		CHECK( sent->speed == 157 );
		move->groundEntityNum = ENTITYNUM_NONE;
		snapshot( 1 );
		CHECK( sent->speed == 262 && sent->groundEntityNum == ps->groundEntityNum );
		ents[1].r.svFlags &= ~SVF_NEWESTMOVE;
		sv_netoptimize = g_netoptimize = &zero;
	}

	// Client 2 reconnects into its slot: its playerstate is cleared while its
	// old player is still linked.
	states[2].ps.clientNum = 0;
	clients[2].state = CS_CONNECTED;
	CHECK( snapshot( 2 ) == 10123 );

	// Client 1 watches player 2 in first person, its own body hidden.
	ents[1].r.svFlags = SVF_NOCLIENT | SVF_VIEWCLIENT;
	ents[1].r.viewClient = 2;
	CHECK( snapshot( 1 ) == 1023 );
	return 0;
}
