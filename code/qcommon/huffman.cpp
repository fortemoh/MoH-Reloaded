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

/* This is based on the Adaptive Huffman algorithm described in Sayood's Data
 * Compression book.  The ranks are not actually stored, but implicitly defined
 * by the location of a node within a doubly-linked list */

#include "q_shared.h"
#include "qcommon.h"

#if defined(_MSC_VER)
static __declspec(thread) int bloc = 0;
#else
static thread_local int bloc = 0;
#endif

void	Huff_putBit( int bit, byte *fout, int *offset) {
	int b = *offset;
	if ((b&7) == 0) {
		fout[(b>>3)] = 0;
	}
	fout[(b>>3)] |= bit << (b&7);
	*offset = b + 1;
}

/* Write the low n bits of value at bit b, lowest bit first, up to a byte at
   a time. Same buffer contents as n single-bit writes: a byte is cleared when
   writing starts at its bit 0, then bits are OR'd in. */
static inline int put_bits(unsigned int value, int n, byte *fout, int b) {
	while (n > 0) {
		int pos = b & 7;
		int take = 8 - pos;

		if (take > n) {
			take = n;
		}
		if (pos == 0) {
			fout[b >> 3] = 0;
		}
		fout[b >> 3] |= (byte)((value & ((1u << take) - 1)) << pos);
		value >>= take;
		b += take;
		n -= take;
	}
	return b;
}

void	Huff_putBits( unsigned int value, int n, byte *fout, int *offset) {
	*offset = put_bits(value, n, fout, *offset);
}

int		Huff_getBloc(void)
{
	return bloc;
}

void	Huff_setBloc(int _bloc)
{
	bloc = _bloc;
}

int		Huff_getBit( byte *fin, int *offset) {
	int b = *offset;
	int t = (fin[(b>>3)] >> (b&7)) & 0x1;
	*offset = b + 1;
	return t;
}

static inline void add_bit_offset(char bit, byte *fout, int *pbloc) {
	int b = *pbloc;
	if ((b&7) == 0) {
		fout[(b>>3)] = 0;
	}
	fout[(b>>3)] |= bit << (b&7);
	*pbloc = b + 1;
}

static inline int get_bit_offset(byte *fin, int *pbloc) {
	int b = *pbloc;
	int t = (fin[(b>>3)] >> (b&7)) & 0x1;
	*pbloc = b + 1;
	return t;
}

/* Add a bit to the output file (buffered) */
static void add_bit (char bit, byte *fout) {
	if ((bloc&7) == 0) {
		fout[(bloc>>3)] = 0;
	}
	fout[(bloc>>3)] |= bit << (bloc&7);
	bloc++;
}

/* Receive one bit from the input file (buffered) */
static int get_bit (byte *fin) {
	int t;
	t = (fin[(bloc>>3)] >> (bloc&7)) & 0x1;
	bloc++;
	return t;
}

static node_t **get_ppnode(huff_t* huff) {
	node_t **tppnode;
	if (!huff->freelist) {
		return &(huff->nodePtrs[huff->blocPtrs++]);
	} else {
		tppnode = huff->freelist;
		huff->freelist = (node_t **)*tppnode;
		return tppnode;
	}
}

static void free_ppnode(huff_t* huff, node_t **ppnode) {
	*ppnode = (node_t *)huff->freelist;
	huff->freelist = ppnode;
}

/* Swap the location of these two nodes in the tree */
static void swap (huff_t* huff, node_t *node1, node_t *node2) { 
	node_t *par1, *par2;

	par1 = node1->parent;
	par2 = node2->parent;

	if (par1) {
		if (par1->left == node1) {
			par1->left = node2;
		} else {
	      par1->right = node2;
		}
	} else {
		huff->tree = node2;
	}

	if (par2) {
		if (par2->left == node2) {
			par2->left = node1;
		} else {
			par2->right = node1;
		}
	} else {
		huff->tree = node1;
	}
  
	node1->parent = par2;
	node2->parent = par1;
}

/* Swap these two nodes in the linked list (update ranks) */
static void swaplist(node_t *node1, node_t *node2) {
	node_t *par1;

	par1 = node1->next;
	node1->next = node2->next;
	node2->next = par1;

	par1 = node1->prev;
	node1->prev = node2->prev;
	node2->prev = par1;

	if (node1->next == node1) {
		node1->next = node2;
	}
	if (node2->next == node2) {
		node2->next = node1;
	}
	if (node1->next) {
		node1->next->prev = node1;
	}
	if (node2->next) {
		node2->next->prev = node2;
	}
	if (node1->prev) {
		node1->prev->next = node1;
	}
	if (node2->prev) {
		node2->prev->next = node2;
	}
}

/* Do the increments */
static void increment(huff_t* huff, node_t *node) {
	node_t *lnode;

	if (!node) {
		return;
	}

	if (node->next != NULL && node->next->weight == node->weight) {
	    lnode = *node->head;
		if (lnode != node->parent) {
			swap(huff, lnode, node);
		}
		swaplist(lnode, node);
	}
	if (node->prev && node->prev->weight == node->weight) {
		*node->head = node->prev;
	} else {
	    *node->head = NULL;
		free_ppnode(huff, node->head);
	}
	node->weight++;
	if (node->next && node->next->weight == node->weight) {
		node->head = node->next->head;
	} else { 
		node->head = get_ppnode(huff);
		*node->head = node;
	}
	if (node->parent) {
		increment(huff, node->parent);
		if (node->prev == node->parent) {
			swaplist(node, node->parent);
			if (*node->head == node) {
				*node->head = node->parent;
			}
		}
	}
}

void Huff_addRef(huff_t* huff, byte ch) {
	node_t *tnode, *tnode2;
	if (huff->loc[ch] == NULL) { /* if this is the first transmission of this node */
		tnode = &(huff->nodeList[huff->blocNode++]);
		tnode2 = &(huff->nodeList[huff->blocNode++]);

		tnode2->symbol = INTERNAL_NODE;
		tnode2->weight = 1;
		tnode2->next = huff->lhead->next;
		if (huff->lhead->next) {
			huff->lhead->next->prev = tnode2;
			if (huff->lhead->next->weight == 1) {
				tnode2->head = huff->lhead->next->head;
			} else {
				tnode2->head = get_ppnode(huff);
				*tnode2->head = tnode2;
			}
		} else {
			tnode2->head = get_ppnode(huff);
			*tnode2->head = tnode2;
		}
		huff->lhead->next = tnode2;
		tnode2->prev = huff->lhead;
 
		tnode->symbol = ch;
		tnode->weight = 1;
		tnode->next = huff->lhead->next;
		if (huff->lhead->next) {
			huff->lhead->next->prev = tnode;
			if (huff->lhead->next->weight == 1) {
				tnode->head = huff->lhead->next->head;
			} else {
				/* this should never happen */
				tnode->head = get_ppnode(huff);
				*tnode->head = tnode2;
		    }
		} else {
			/* this should never happen */
			tnode->head = get_ppnode(huff);
			*tnode->head = tnode;
		}
		huff->lhead->next = tnode;
		tnode->prev = huff->lhead;
		tnode->left = tnode->right = NULL;
 
		if (huff->lhead->parent) {
			if (huff->lhead->parent->left == huff->lhead) { /* lhead is guaranteed to by the NYT */
				huff->lhead->parent->left = tnode2;
			} else {
				huff->lhead->parent->right = tnode2;
			}
		} else {
			huff->tree = tnode2; 
		}
 
		tnode2->right = tnode;
		tnode2->left = huff->lhead;
 
		tnode2->parent = huff->lhead->parent;
		huff->lhead->parent = tnode->parent = tnode2;
     
		huff->loc[ch] = tnode;
 
		increment(huff, tnode2->parent);
	} else {
		increment(huff, huff->loc[ch]);
	}
}

/* Get a symbol */
void Huff_offsetReceive (node_t *node, int *ch, byte *fin, int *offset, int maxoffset) {
	int b = *offset;
	if ( b < 0 || maxoffset < 0 ) {
		*ch = 0;
		*offset = ( maxoffset >= 0 ) ? maxoffset + 1 : 0;
		return;
	}
	while (node && node->symbol == INTERNAL_NODE) {
		if (b >= maxoffset) {
			*ch = 0;
			*offset = maxoffset + 1;
			return;
		}
		if (get_bit_offset(fin, &b)) {
			node = node->right;
		} else {
			node = node->left;
		}
	}
	if (!node) {
		*ch = 0;
		return;
//		Com_Error(ERR_DROP, "Illegal tree!");
	}
	*ch = node->symbol;
	*offset = b;
}

/* Send the prefix code for this node */
static void send_offset(node_t *node, node_t *child, byte *fout, int *pbloc, int maxoffset) {
	if (node->parent) {
		send_offset(node->parent, node, fout, pbloc, maxoffset);
	}
	if (child) {
		if (*pbloc >= maxoffset) {
			*pbloc = maxoffset + 1;
			return;
		}
		if (node->right == child) {
			add_bit_offset(1, fout, pbloc);
		} else {
			add_bit_offset(0, fout, pbloc);
		}
	}
}

/* Send the prefix code for this node */
static void send(node_t *node, node_t *child, byte *fout, int maxoffset) {
	send_offset(node, child, fout, &bloc, maxoffset);
}

/* Send a symbol */
void Huff_transmit (huff_t *huff, int ch, byte *fout, int maxoffset) {
	int i;
	if (huff->loc[ch] == NULL) {
		/* node_t hasn't been transmitted, send a NYT, then the symbol */
		Huff_transmit(huff, NYT, fout, maxoffset);
		for (i = 7; i >= 0; i--) {
			if (bloc >= maxoffset) {
				bloc = maxoffset + 1;
				return;
			}
			add_bit((char)((ch >> i) & 0x1), fout);
		}
	} else {
		send(huff->loc[ch], NULL, fout, maxoffset);
	}
}

void Huff_offsetTransmit (huff_t *huff, int ch, byte *fout, int *offset, int maxoffset) {
	int b = *offset;
	if ( b < 0 || maxoffset < 0 ) {
		*offset = ( maxoffset >= 0 ) ? maxoffset + 1 : 0;
		return;
	}
	send_offset(huff->loc[ch], NULL, fout, &b, maxoffset);
	*offset = b;
}

void Huff_BuildCodeTable (const huff_t *huff, huffCodeTable_t *table) {
	int ch;

	Com_Memset(table->decode, 0, sizeof(table->decode));
	for (ch = 0; ch < HMAX; ch++) {
		const node_t	*node = huff->loc[ch];
		unsigned int	leafFirst = 0;
		int				depth = 0;
		int				i;

		table->length[ch] = -1;
		table->bits[ch] = 0;

		if (!node) {
			continue;
		}

		// collect the branch bits from the leaf up to the root
		for (; node->parent; node = node->parent) {
			if (depth >= 32) {
				break;
			}
			if (node->parent->right == node) {
				leafFirst |= 1u << depth;
			}
			depth++;
		}

		if (node->parent) {
			continue;	// deeper than 32 bits: keep the tree walk
		}

		// send() emits root first, so reverse the order
		for (i = 0; i < depth; i++) {
			if (leafFirst & (1u << (depth - 1 - i))) {
				table->bits[ch] |= 1u << i;
			}
		}
		table->length[ch] = depth;

		// The first bit goes in the low bit. All suffixes decode identically.
		if (depth > 0 && depth <= HUFF_PREFIX_BITS) {
			for (i = table->bits[ch]; i < (1 << HUFF_PREFIX_BITS); i += 1 << depth) {
				table->decode[i].symbol = (byte)ch;
				table->decode[i].length = (byte)depth;
			}
		}
	}
	table->built = qtrue;
}

void Huff_offsetReceiveCodeSlow (const huffCodeTable_t *table, node_t *tree, int *ch, byte *fin, int *offset, int maxoffset) {
	if ( *offset < 0 || maxoffset < 0 ) {
		*ch = 0;
		*offset = ( maxoffset >= 0 ) ? maxoffset + 1 : 0;
		return;
	}
	if (table->built && *offset <= maxoffset && maxoffset - *offset >= HUFF_PREFIX_BITS) {
		const int idx = *offset;
		const int r = idx & 7;
		const byte *p = fin + (idx >> 3);
		// Proven ASan-safe 24-bit tail peek for 11 <= rem < 32:
		// r in 0..5 -> highest bit = r + 10 <= 15 (strictly within p[0..1])
		// r in 6..7 -> highest bit = r + 10 <= 17 (strictly within p[0..2])
		uint32_t bits = (uint32_t)p[0] | ((uint32_t)p[1] << 8);
		if (r >= 6) {
			bits |= (uint32_t)p[2] << 16;
		}
		{
			const huffPrefix_t code = table->decode[(bits >> r) & ((1 << HUFF_PREFIX_BITS) - 1)];
			if (code.length) {
				*ch = code.symbol;
				*offset = idx + code.length;
				return;
			}
		}
	}

	// Preserve NYT, long codes and the precise end-of-message behaviour.
	Huff_offsetReceive(tree, ch, fin, offset, maxoffset);
}

void Huff_offsetTransmitCode (const huffCodeTable_t *table, huff_t *huff, int ch, byte *fout, int *offset, int maxoffset) {
	int				length = table->length[ch];
	unsigned int	bits = table->bits[ch];
	int				off;

	if ( *offset < 0 || maxoffset < 0 ) {
		*offset = ( maxoffset >= 0 ) ? maxoffset + 1 : 0;
		return;
	}

	if (!table->built || length < 0) {
		Huff_offsetTransmit(huff, ch, fout, offset, maxoffset);
		return;
	}

	off = *offset;
	if (length > 0) {
		// send() checks the limit before every bit, so it writes the bits
		// that fit and then parks the offset at maxoffset + 1
		if (off >= maxoffset) {
			off = maxoffset + 1;
		} else {
			int avail = maxoffset - off;

			if (avail >= length) {
				off = put_bits(bits, length, fout, off);
			} else {
				off = put_bits(bits, avail, fout, off);
				off = maxoffset + 1;
			}
		}
	}
	*offset = off;
}

void Huff_Decompress(msg_t *mbuf, int offset) {
	int			ch, i, j;
	size_t		cch;
	int			size;	// signed, as ioq3's: a packet shorter than offset must return below
	int			bitpos, maxbits;
	byte		seq[65536];
	byte*		buffer;
	huff_t		huff;

	if ( offset < 0 || (size_t)offset >= mbuf->maxsize || (size_t)offset > mbuf->cursize || mbuf->cursize - (size_t)offset < 2 ) {
		return;
	}

	size = (int)(mbuf->cursize - (size_t)offset);
	buffer = mbuf->data + offset;

	Com_Memset(&huff, 0, sizeof(huff_t));
	// Initialize the tree & list with the NYT node
	huff.tree = huff.lhead = huff.ltail = huff.loc[NYT] = &(huff.nodeList[huff.blocNode++]);
	huff.tree->symbol = NYT;
	huff.tree->weight = 0;
	huff.lhead->next = huff.lhead->prev = NULL;
	huff.tree->parent = huff.tree->left = huff.tree->right = NULL;

	cch = (size_t)buffer[0]*256 + buffer[1];
	// don't overflow with bad messages
	if ( cch > (size_t)(mbuf->maxsize - offset) ) {
		cch = (size_t)(mbuf->maxsize - offset);
	}
	if ( cch > sizeof(seq) ) {
		cch = sizeof(seq);
	}
	bitpos = 16;
	maxbits = size << 3;

	for ( j = 0; (size_t)j < cch; j++ ) {
		ch = 0;
		if ( bitpos >= maxbits ) {
			break;
		}
		Huff_offsetReceive(huff.tree, &ch, buffer, &bitpos, maxbits);
		if ( bitpos > maxbits ) {
			break;
		}
		if ( ch == NYT ) {								/* We got a NYT, get the symbol associated with it */
			if ( bitpos + 8 > maxbits ) {
				break;
			}
			bloc = bitpos;
			ch = 0;
			for ( i = 0; i < 8; i++ ) {
				ch = (ch<<1) + get_bit(buffer);
			}
			bitpos = bloc;
		}

		seq[j] = (byte)ch;								/* Write symbol */

		Huff_addRef(&huff, (byte)ch);								/* Increment node */
	}
	mbuf->cursize = (size_t)j + (size_t)offset;
	Com_Memcpy(mbuf->data + offset, seq, (size_t)j);
}

extern 	int oldsize;

qboolean Huff_Compress(msg_t *mbuf, int offset) {
	int			i, ch;
	int			size, maxout, maxbits, outlen;
	byte		seq[65536];
	byte*		buffer;
	huff_t		huff;

	if ( offset < 0 || (size_t)offset > mbuf->cursize || (size_t)offset > mbuf->maxsize ) {
		return qfalse;
	}
	if ( mbuf->cursize == (size_t)offset ) {
		return qtrue;
	}

	if ( mbuf->cursize - (size_t)offset > 0xffff ) {
		return qfalse;
	}
	size = (int)(mbuf->cursize - (size_t)offset);
	buffer = mbuf->data + offset;

	if ( mbuf->maxsize - (size_t)offset > sizeof(seq) ) {
		maxout = (int)sizeof(seq);
	} else {
		maxout = (int)(mbuf->maxsize - (size_t)offset);
	}
	if ( maxout < 3 ) {
		return qfalse;
	}

	Com_Memset(&huff, 0, sizeof(huff_t));
	// Add the NYT (not yet transmitted) node into the tree/list */
	huff.tree = huff.lhead = huff.loc[NYT] =  &(huff.nodeList[huff.blocNode++]);
	huff.tree->symbol = NYT;
	huff.tree->weight = 0;
	huff.lhead->next = huff.lhead->prev = NULL;
	huff.tree->parent = huff.tree->left = huff.tree->right = NULL;

	seq[0] = (byte)(size>>8);
	seq[1] = (byte)(size&0xff);

	bloc = 16;
	maxbits = (maxout - 1) << 3;

	for (i=0; i<size; i++ ) {
		ch = buffer[i];
		Huff_transmit(&huff, ch, seq, maxbits);						/* Transmit symbol */
		if (bloc > maxbits) {
			return qfalse;
		}
		Huff_addRef(&huff, (byte)ch);								/* Do update */
	}

	if ( (bloc & 7) == 0 ) {
		seq[bloc >> 3] = 0;
	}
	bloc += 8;												// next byte
	outlen = bloc >> 3;

	mbuf->cursize = outlen + offset;
	Com_Memcpy(mbuf->data+offset, seq, outlen);
	return qtrue;
}

void Huff_InitTree(huff_t *tree) {
	Com_Memset(tree, 0, sizeof(*tree));
	tree->tree = tree->lhead = tree->loc[NYT] = &tree->nodeList[tree->blocNode++];
	tree->tree->symbol = NYT;
}

void Huff_Init(huffman_t *huff) {
	Huff_InitTree(&huff->compressor);
	Huff_InitTree(&huff->decompressor);
	huff->decompressor.ltail = huff->decompressor.lhead;
}
