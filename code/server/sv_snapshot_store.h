// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "../qcommon/q_shared.h"

// A ring slot owns one reference. Only identical states can share a value:
// even in one frame, portal flags can differ between viewers. No changes to
// the ring size, delta base selection or lifetime of a client's history.
typedef struct snapshotValue_s {
	entityState_t state;
	int refs;
	struct snapshotValue_s *nextFree;
} snapshotValue_t;

typedef struct {
	snapshotValue_t **slots;
	snapshotValue_t *latest[MAX_GENTITIES];
	snapshotValue_t *freeList;
	snapshotValue_t *unused;
} snapshotStore_t;

static inline void SV_StoreSnapshotEntity( snapshotStore_t *store, int slot, const entityState_t *state ) {
	snapshotValue_t *value = store->slots[slot];
	snapshotValue_t **latest;

	// Evict before allocating. Even if no two states ever match, we
	// cannot need more values than there are slots in the ring.
	if ( value && --value->refs == 0 ) {
		latest = &store->latest[value->state.number];
		if ( *latest == value ) {
			*latest = NULL;
		}
		value->nextFree = store->freeList;
		store->freeList = value;
	}

	latest = &store->latest[state->number];
	value = *latest;
	if ( !value || memcmp( &value->state, state, sizeof( *state ) ) ) {
		if ( store->freeList ) {
			value = store->freeList;
			store->freeList = value->nextFree;
		} else {
			value = store->unused++;
		}
		memcpy( &value->state, state, sizeof( *state ) );
		value->refs = 0;
		*latest = value;
	}
	value->refs++;
	store->slots[slot] = value;
}

// The delta cache can borrow states as long as both owning slots survive.
// A full update starts from a fixed baseline and needs only the new slot.
typedef struct {
	int oldestSlot;
	const entityState_t *from;
	const entityState_t *to;
} snapshotDeltaKey_t;

static inline qboolean SV_SameSnapshotState( const entityState_t *a, const entityState_t *b ) {
	return a == b || !memcmp( a, b, sizeof( *a ) ) ? qtrue : qfalse;
}

static inline qboolean SV_DeltaStatesMatch( const snapshotDeltaKey_t *key, int firstValidSlot,
                                          const entityState_t *from, const entityState_t *to ) {
	// A freed value may already have been reused at the very same address.
	if ( key->oldestSlot < firstValidSlot ) {
		return qfalse;
	}
	return SV_SameSnapshotState( key->to, to ) && SV_SameSnapshotState( key->from, from ) ? qtrue : qfalse;
}
