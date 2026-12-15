// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef SV_SECTOR_H
#define SV_SECTOR_H

typedef struct worldSector_s {
	int		axis;		// -1 = leaf node
	float	dist;
	struct worldSector_s	*children[2];
	int count;
	unsigned short numbers[MAX_GENTITIES];
} worldSector_t;

#define	AREA_DEPTH	4
#define	AREA_NODES	((1 << (AREA_DEPTH + 1)) - 1)

// Append on link and scan backwards to preserve newest-first query order.
// Store only entity numbers. Bounds and other game state are always read live.
static qboolean SV_SectorAdd( worldSector_t *node, int number ) {
	if ( node->count >= MAX_GENTITIES ) {
		return qfalse;
	}
	node->numbers[node->count++] = (unsigned short)number;
	return qtrue;
}

static qboolean SV_SectorRemove( worldSector_t *node, int number ) {
	int i;

	for ( i = node->count - 1; i >= 0; i-- ) {
		if ( node->numbers[i] == number ) {
			node->count--;
			if ( i < node->count ) {
				memmove( &node->numbers[i], &node->numbers[i + 1],
					(node->count - i) * sizeof( node->numbers[0] ) );
			}
			return qtrue;
		}
	}
	return qfalse;
}

#endif
