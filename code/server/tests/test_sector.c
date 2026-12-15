// SPDX-License-Identifier: GPL-2.0-or-later
#define DEDICATED
#include "../server.h"
#include "../sv_sector.h"

#define CHECK(c) do { if ( !(c) ) { fprintf( stderr, "Line %d failed: %s\n", __LINE__, #c ); return 1; } } while (0)

static worldSector_t nodes[2];
static int owner[MAX_GENTITIES];
static unsigned int linkedAt[MAX_GENTITIES];

int main( void ) {
	worldSector_t *node = &nodes[0];
	unsigned int seed = 1, step, last;
	int i, number, n, expected[2] = { 0, 0 };

	CHECK( !SV_SectorRemove( node, 0 ) );
	for ( i = 0; i < MAX_GENTITIES; i++ ) {
		CHECK( SV_SectorAdd( node, i ) );
	}
	CHECK( node->count == MAX_GENTITIES );
	CHECK( !SV_SectorAdd( node, 0 ) );
	CHECK( SV_SectorRemove( node, 0 ) );
	CHECK( !SV_SectorRemove( node, 0 ) );
	CHECK( SV_SectorRemove( node, MAX_GENTITIES / 2 ) );
	CHECK( SV_SectorRemove( node, MAX_GENTITIES - 1 ) );
	CHECK( node->count == MAX_GENTITIES - 3 );
	for ( i = 0; i < node->count; i++ ) {
		CHECK( node->numbers[i] == i + 1 + (i + 1 >= MAX_GENTITIES / 2) );
	}
	while ( node->count ) {
		CHECK( SV_SectorRemove( node, node->numbers[node->count - 1] ) );
	}

	// Unlink, relink and move entities between sectors. Compare reverse
	// iteration with independent link timestamps. This catches reordering
	// if removal swaps in the last element.
	for ( step = 1; step <= 20000; step++ ) {
		seed = seed * 1664525u + 1013904223u;
		number = (seed >> 8) % MAX_GENTITIES;
		if ( linkedAt[number] ) {
			n = owner[number];
			CHECK( SV_SectorRemove( &nodes[n], number ) );
			expected[n]--;
			linkedAt[number] = 0;
		}
		if ( seed & 0x60000000u ) {
			n = seed >> 31;
			owner[number] = n;
			linkedAt[number] = step;
			expected[n]++;
			CHECK( SV_SectorAdd( &nodes[n], number ) );
		}
		for ( n = 0; n < 2; n++ ) {
			node = &nodes[n];
			CHECK( node->count == expected[n] );
			last = step + 1;
			for ( i = node->count - 1; i >= 0; i-- ) {
				number = node->numbers[i];
				CHECK( number < MAX_GENTITIES && owner[number] == n );
				CHECK( linkedAt[number] && linkedAt[number] < last );
				last = linkedAt[number];
			}
		}
	}
	return 0;
}
