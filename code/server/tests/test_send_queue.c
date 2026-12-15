// SPDX-License-Identifier: GPL-2.0-or-later
#define DEDICATED
#include "../server.h"

#define CHECK(c) do { if ( !(c) ) { fprintf( stderr, "Line %d failed: %s\n", __LINE__, #c ); return 1; } } while (0)

static client_t original, moved;
static netchan_buffer_t first, second, third;

int main( void ) {
	CHECK( !SV_Netchan_HasPending( &original ) );
	CHECK( SV_Netchan_Pop( &original ) == NULL );

	// A partially sent packet can have an empty queue of later messages.
	// Moving this client to a larger slot array must not leave a reference
	// back into the old slot when the first message gets queued.
	original.netchan.unsentFragments = qtrue;
	CHECK( SV_Netchan_HasPending( &original ) );
	moved = original;
	memset( &original, 0, sizeof( original ) );
	SV_Netchan_Append( &moved, &first );
	CHECK( moved.netchan_start_queue == &first );
	CHECK( moved.netchan_end_queue == &first );
	CHECK( !SV_Netchan_HasPending( &original ) );

	SV_Netchan_Append( &moved, &second );
	moved.netchan.unsentFragments = qfalse;
	CHECK( SV_Netchan_HasPending( &moved ) );

	// Move again with a nonempty queue, then append and drain in order.
	original = moved;
	memset( &moved, 0, sizeof( moved ) );
	SV_Netchan_Append( &original, &third );
	CHECK( SV_Netchan_Pop( &original ) == &first );
	CHECK( SV_Netchan_Pop( &original ) == &second );
	CHECK( original.netchan_end_queue == &third );
	CHECK( SV_Netchan_Pop( &original ) == &third );
	CHECK( original.netchan_end_queue == NULL );
	CHECK( !SV_Netchan_HasPending( &original ) );

	// Reuse after draining. The last queued send can itself fragment.
	SV_Netchan_Append( &original, &first );
	CHECK( SV_Netchan_Pop( &original ) == &first );
	original.netchan.unsentFragments = qtrue;
	CHECK( SV_Netchan_HasPending( &original ) );
	CHECK( SV_Netchan_Pop( &original ) == NULL );
	original.netchan.unsentFragments = qfalse;
	CHECK( !SV_Netchan_HasPending( &original ) );
	return 0;
}
