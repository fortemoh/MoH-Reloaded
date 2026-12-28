/*
===========================================================================
Copyright (C) 2015 the OpenMoHAA team

This file is part of OpenMoHAA source code.

OpenMoHAA source code is free software; you can redistribute it
and/or modify it under the terms of the GNU General Public License as
published by the Free Software Foundation; either version 2 of the License,
or (at your option) any later version.

OpenMoHAA source code is distributed in the hope that it will be
useful, but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with OpenMoHAA source code; if not, write to the Free Software
Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA  02110-1301  USA
===========================================================================
*/

// mem_tempalloc.cpp: Fast temporary memory manager

#include "mem_tempalloc.h"

#ifdef GAME_DLL
#    include "../fgame/g_local.h"

#    define MEM_TempAllocate(x) gi.Malloc(x)
#    define MEM_TempFree(x)     gi.Free(x)

#elif defined(CGAME_DLL)

#    include "../cgame/cg_local.h"

#    define MEM_TempAllocate(x) cgi.Malloc(x)
#    define MEM_TempFree(x)     cgi.Free(x)

#else
#    include "../qcommon/qcommon.h"

#    define MEM_TempAllocate(x) Z_Malloc(x)
#    define MEM_TempFree(x)     Z_Free(x)
#endif

class tempBlock_t
{
public:
    void *GetData();
    void *GetData(size_t pos);

public:
    tempBlock_t *prev;
    size_t       blockSize;
};

MEM_TempAlloc::MEM_TempAlloc(size_t blockSize)
{
    m_CurrentMemoryBlock = nullptr;
    m_CurrentMemoryPos   = 0;
    m_BlockSize          = blockSize ? blockSize : 65536;
    m_LastPos            = 0;
}

void *MEM_TempAlloc::Alloc(size_t len)
{
    return Alloc(len, 16);
}

void *MEM_TempAlloc::Alloc(size_t len, size_t alignment)
{
    if (alignment < 1) {
        alignment = 1;
    }

    if (m_CurrentMemoryBlock) {
        const uintptr_t baseAddr = (uintptr_t)m_CurrentMemoryBlock->GetData();
        const uintptr_t curAddr  = baseAddr + m_CurrentMemoryPos;
        const size_t    rem      = (size_t)(curAddr % alignment);
        const size_t    pad      = rem ? (alignment - rem) : 0;

        if (pad <= m_CurrentMemoryBlock->blockSize - m_CurrentMemoryPos
            && len <= m_CurrentMemoryBlock->blockSize - m_CurrentMemoryPos - pad) {
            const size_t pos   = m_CurrentMemoryPos + pad;
            void        *data  = m_CurrentMemoryBlock->GetData(pos);
            m_LastPos          = pos;
            m_CurrentMemoryPos = pos + len;
            return data;
        }
    }

    // Always align against physical (uintptr_t) addresses and reserve alignment-1
    // slack bytes so both ZONE_DEBUG (56B memblock_t -> 8-byte aligned) and
    // over-aligned (>16B) requests are strictly aligned without header alignas UB.
    {
        const size_t       pad        = (alignment > 1) ? (alignment - 1) : 0;
        if (len > SIZE_MAX - pad) {
            return NULL;
        }
        tempBlock_t *const prevActive = m_CurrentMemoryBlock;
        uint8_t           *base       = (uint8_t *)CreateBlock(len + pad);
        const uintptr_t    addr       = (uintptr_t)base;
        const uintptr_t    rem        = addr % alignment;
        const size_t       delta      = rem ? (size_t)(alignment - rem) : 0;
        if (m_CurrentMemoryBlock != prevActive) {
            m_LastPos          = delta;
            m_CurrentMemoryPos = delta + len;
        }
        return base + delta;
    }
}

void MEM_TempAlloc::FreeAll(void)
{
    while (m_CurrentMemoryBlock) {
        tempBlock_t *prev_block = m_CurrentMemoryBlock->prev;
        MEM_TempFree(m_CurrentMemoryBlock);
        m_CurrentMemoryBlock = prev_block;
    }
    m_CurrentMemoryPos = 0;
    m_LastPos          = 0;
}

void *MEM_TempAlloc::CreateBlock(size_t len)
{
    if (len > m_BlockSize && m_CurrentMemoryBlock) {
        // Oversize allocation: keep the active chunk intact for subsequent small allocs.
        tempBlock_t *bigBlock      = (tempBlock_t *)MEM_TempAllocate(sizeof(tempBlock_t) + len);
        bigBlock->prev             = m_CurrentMemoryBlock->prev;
        bigBlock->blockSize        = len;
        m_CurrentMemoryBlock->prev = bigBlock;
        return bigBlock->GetData();
    }

    const size_t allocSize = Q_max(m_BlockSize, len);

    // allocate a new block
    tempBlock_t *prev_block         = m_CurrentMemoryBlock;
    m_CurrentMemoryBlock            = (tempBlock_t *)MEM_TempAllocate(sizeof(tempBlock_t) + allocSize);
    m_CurrentMemoryBlock->prev      = prev_block;
    m_CurrentMemoryBlock->blockSize = allocSize;
    m_LastPos                       = 0;
    m_CurrentMemoryPos              = len;
    return m_CurrentMemoryBlock->GetData();
}

void *tempBlock_t::GetData()
{
    return (void *)(this + 1);
}

void *tempBlock_t::GetData(size_t pos)
{
    return (uint8_t *)(this + 1) + pos;
}
