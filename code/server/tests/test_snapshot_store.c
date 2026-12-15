// SPDX-License-Identifier: GPL-2.0-or-later
#include "../sv_snapshot_store.h"

#define CHECK(c) do { if ( !(c) ) { fprintf( stderr, "Line %d failed: %s\n", __LINE__, #c ); return 1; } } while (0)

static int checkRing( int size ) {
	snapshotStore_t store = {0};
	snapshotValue_t values[97], *slots[97] = {0};
	entityState_t source = {0}, reference[97] = {0};
	unsigned seed = 1;
	int i, j, slot, count;

	store.slots = slots;
	store.unused = values;
	memset( values, 0xa5, sizeof( values ) );

	// Fill the entire pool with distinct states, then wrap repeatedly
	// with identical viewers, differing render flags and older versions.
	for ( i = 0; i < 30000; ++i ) {
		slot = i % size;
		seed = seed * 1664525u + 1013904223u;
		source.number = i < size ? MAX_GENTITIES - 1 : (int)((seed >> 24) % 5);
		source.renderfx = i < size ? i : (int)((seed >> 20) % 3);
		memcpy( &reference[slot], &source, sizeof( source ) );
		SV_StoreSnapshotEntity( &store, slot, &source );
		CHECK( store.unused <= values + size );
		if ( i == size - 1 ) {
			CHECK( store.unused == values + size );
		}
		count = i + 1 < size ? i + 1 : size;
		for ( j = 0; j < count; j++ ) {
			CHECK( slots[j] && slots[j]->refs > 0 );
			CHECK( !memcmp( &slots[j]->state, &reference[j], sizeof( source ) ) );
		}
	}

	// A ring of identical states should have a single owner with size refs.
	for ( i = 0; i < size; ++i ) {
		SV_StoreSnapshotEntity( &store, i, &source );
	}
	CHECK( slots[0]->refs == size );
	return 0;
}

static int checkDeltaKey( void ) {
	snapshotStore_t store = {0};
	snapshotValue_t values[2], *slots[2] = {0};
	entityState_t from = {0}, to = {0}, other;
	snapshotDeltaKey_t key;

	store.slots = slots;
	store.unused = values;
	to.renderfx = 1;
	SV_StoreSnapshotEntity( &store, 0, &from );
	SV_StoreSnapshotEntity( &store, 1, &to );
	key.oldestSlot = 0;
	key.from = &slots[0]->state;
	key.to = &slots[1]->state;

	// Equal bytes at different addresses still match. Both ends matter.
	CHECK( SV_DeltaStatesMatch( &key, 0, &from, &to ) );
	CHECK( !SV_DeltaStatesMatch( &key, 0, &to, &to ) );
	CHECK( !SV_DeltaStatesMatch( &key, 0, &from, &from ) );

	other = from;
	other.renderfx = 2;
	SV_StoreSnapshotEntity( &store, 0, &other );
	CHECK( key.from == &slots[0]->state );
	CHECK( !SV_DeltaStatesMatch( &key, 1, &slots[0]->state, &slots[1]->state ) );

	// A baseline is stable. Only its destination can expire.
	key.oldestSlot = 1;
	key.from = &from;
	CHECK( SV_DeltaStatesMatch( &key, 1, &from, &to ) );
	SV_StoreSnapshotEntity( &store, 1, &from );
	CHECK( key.to == &slots[1]->state );
	CHECK( !SV_DeltaStatesMatch( &key, 2, &from, &slots[1]->state ) );
	return 0;
}

int main( void ) {
	return checkDeltaKey() || checkRing( 1 ) || checkRing( 2 ) || checkRing( 7 ) || checkRing( 97 );
}
