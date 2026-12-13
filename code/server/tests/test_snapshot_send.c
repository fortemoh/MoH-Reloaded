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
	return 0;
}
