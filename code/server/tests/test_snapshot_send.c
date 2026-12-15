// SPDX-License-Identifier: GPL-2.0-or-later
#define DEDICATED
#include "../server.h"

#define CHECK(c) do { if ( !(c) ) { fprintf( stderr, "Line %d failed: %s\n", __LINE__, #c ); return 1; } } while (0)

static client_t client;
static serverStatic_t server;

int main( void ) {
	server.time = 5000;
	server.lastTime = 4950;
	client.state = CS_ACTIVE;
	client.lastPacketTime = 4000;
	client.netchan.outgoingSequence = 100;

	// Delta requests keep their existing cutoff, even if a later
	// non-movement packet acknowledged something more recent.
	client.messageAcknowledge = 99;
	client.deltaMessage = 72;
	CHECK( SV_IsValidSnapshotClient( &client, &server ) );
	client.deltaMessage = 71;
	CHECK( !SV_IsValidSnapshotClient( &client, &server ) );
	client.lastPacketTime = 4900;
	CHECK( !SV_IsValidSnapshotClient( &client, &server ) );
	client.lastPacketTime = server.lastTime;
	CHECK( SV_IsValidSnapshotClient( &client, &server ) );

	// An explicit request for a full snapshot has no delta base.
	client.deltaMessage = -1;
	client.lastPacketTime = 4000;
	client.messageAcknowledge = 72;
	CHECK( SV_IsValidSnapshotClient( &client, &server ) );
	client.messageAcknowledge = 71;
	CHECK( !SV_IsValidSnapshotClient( &client, &server ) );
	client.lastPacketTime++;
	CHECK( SV_IsValidSnapshotClient( &client, &server ) );
	client.lastPacketTime = server.lastTime;
	CHECK( SV_IsValidSnapshotClient( &client, &server ) );
	CHECK( client.deltaMessage == -1 );

	client.lastPacketTime = 3000;
	client.messageAcknowledge = 0;
	CHECK( SV_IsValidSnapshotClient( &client, &server ) );
	client.messageAcknowledge = 1;
	client.state = CS_CONNECTED;
	CHECK( SV_IsValidSnapshotClient( &client, &server ) );
	client.state = CS_PRIMED;
	CHECK( SV_IsValidSnapshotClient( &client, &server ) );
	client.state = CS_ZOMBIE;
	CHECK( SV_IsValidSnapshotClient( &client, &server ) );

	// The client's own entity history. The base always counts, the pending
	// frame never does, and the sum crosses the wrap from slot 31 to slot 0.
	client.state = CS_ACTIVE;
	client.ping = 50;
	client.lastPacketTime = 1000;		// silent since: everything sent later may have arrived
	client.netchan.outgoingSequence = PACKET_BACKUP + 1;
	for ( int i = 0; i < PACKET_BACKUP; i++ ) {
		client.frames[i].messageSent = 2000;
	}
	client.frames[PACKET_MASK - 1].num_entities = 900;
	client.frames[PACKET_MASK].num_entities = 960;
	client.frames[0].num_entities = 960;
	client.frames[1].num_entities = 1000;
	CHECK( SV_ClientHasEntityHistory( &client, 2, 128 ) );
	CHECK( !SV_ClientHasEntityHistory( &client, 2, 129 ) );
	client.frames[PACKET_MASK].num_entities++;
	CHECK( !SV_ClientHasEntityHistory( &client, 2, 1 ) );
	CHECK( SV_ClientHasEntityHistory( &client, 1, 1024 ) );

	// A busy scene uses the ring up well before 29 packets.
	client.netchan.outgoingSequence = 2 * PACKET_BACKUP;
	for ( int i = 0; i < PACKET_BACKUP; i++ ) {
		client.frames[i].num_entities = 80;
	}
	CHECK( SV_ClientHasEntityHistory( &client, 24, 80 ) );
	CHECK( !SV_ClientHasEntityHistory( &client, 25, 80 ) );
	CHECK( !SV_ClientHasEntityHistory( &client, SNAPSHOT_DELTA_LIMIT - 1, 80 ) );

	// Their packets keep arriving and still name the old base: what was
	// sent before the last one could have been named did not get there.
	client.lastPacketTime = 2000;
	for ( int i = 0; i < PACKET_BACKUP; i++ ) {
		// sequence 63 down to 32, one every 50 ms, the newest at 1950
		client.frames[i].messageSent = 1950 - ( PACKET_MASK - i ) * 50;
	}
	// heard from 1850: 1950, 1900 and 1850 count, plus the base
	CHECK( SV_ClientHasEntityHistory( &client, SNAPSHOT_DELTA_LIMIT - 1, 80 ) );
	for ( int i = 0; i < PACKET_BACKUP; i++ ) {
		client.frames[i].num_entities = 480;
	}
	CHECK( SV_ClientHasEntityHistory( &client, 4, 128 ) );		// 3 * 480 + base 480 = 1920
	CHECK( !SV_ClientHasEntityHistory( &client, 4, 129 ) );
	CHECK( SV_ClientHasEntityHistory( &client, 20, 128 ) );		// the base moved back, the count did not
	client.ping = 100;											// heard from 1800: one more counts
	CHECK( !SV_ClientHasEntityHistory( &client, 20, 128 ) );
	client.ping = 999;											// unknown: capped at 500 ms
	for ( int i = 0; i < PACKET_BACKUP; i++ ) {
		client.frames[i].num_entities = 100;
	}
	CHECK( SV_ClientHasEntityHistory( &client, 20, 128 ) );		// 12 sent since 1400, plus the base
	for ( int i = 0; i < PACKET_BACKUP; i++ ) {
		client.frames[i].num_entities = 150;
	}
	CHECK( !SV_ClientHasEntityHistory( &client, 20, 128 ) );

	return 0;
}
