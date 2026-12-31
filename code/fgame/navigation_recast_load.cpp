/*
===========================================================================
Copyright (C) 2025 the OpenMoHAA team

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

/**
 * @file navigation_recast_load.cpp
 * @brief Modern navigation system using Recast and Detour.
 *
 * Parse BSP file, get surface triangles and rasterize them to create a navigation mesh.
 */

#include "g_local.h"
#include "navigation_recast_load.h"
#include "navigation_recast_load_ext.h"
#include "navigation_recast_obstacle.h"
#include "navigation_recast_path.h"
#include "navigation_recast_config.h"
#include "navigation_recast_config_ext.h"
#include "navigation_recast_helpers.h"
#include "navigation_recast_debug.h"
#include "../script/scriptexception.h"
#include "navigate.h"
#include "debuglines.h"
#include "level.h"
#include "entity.h"
#include "misc.h"
#if !defined(_WIN32)
#    include <fcntl.h>
#    include <sys/stat.h>
#    include <unistd.h>
#endif

#include "Recast.h"
#include "DetourAlloc.h"
#include "DetourNavMesh.h"
#include "DetourNavMeshBuilder.h"
#include "DetourNavMeshQuery.h"
#include "DetourNode.h"

#include <algorithm>
#include <cerrno>
#include <climits>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#ifdef _WIN32
#    include <direct.h>
#    include <process.h>
#    include <windows.h>
#else
#    include <sys/stat.h>
#    include <unistd.h>
#endif

static constexpr uint32_t NAV_CACHE_MAGIC          = 0x4E484F4Du; // "MOHN"
static constexpr uint32_t NAV_CACHE_FORMAT_VERSION = 3u;
static constexpr uint32_t NAV_CACHE_ENDIAN_TAG     = 0x01020304u;
static constexpr uint32_t NAV_CACHE_MAX_TILE_BYTES = 32u * 1024u * 1024u;
static constexpr size_t   NAV_CACHE_MAX_FILE_BYTES = 128u * 1024u * 1024u;

struct navCacheHeader_t {
    uint32_t        magic;
    uint32_t        formatVersion;
    uint32_t        endianTag;
    uint32_t        detourVersion;
    uint32_t        sizeofParams;
    uint32_t        bspChecksum;
    uint64_t        keyHash;
    uint32_t        tileCount;
    uint32_t        reserved;
    uint64_t        payloadHash;
    dtNavMeshParams params;
};

static inline uint64_t NavCache_Align4(uint64_t x)
{
    return (x + 3ull) & ~3ull;
}

static uint64_t NavCache_Fnv1a64(const void *data, size_t len, uint64_t h = 14695981039346656037ull)
{
    const uint8_t *p = static_cast<const uint8_t *>(data);
    for (size_t i = 0; i < len; i++) {
        h ^= p[i];
        h *= 1099511628211ull;
    }
    return h;
}

static uint64_t NavCache_FastHash64(const void *data, size_t len, uint64_t seed = 14695981039346656037ull)
{
    const uint8_t *p = static_cast<const uint8_t *>(data);
    uint64_t       h0 = seed ^ 0x9e3779b97f4a7c15ull;
    uint64_t       h1 = seed ^ 0xbf58476d1ce4e5b9ull;
    size_t         i  = 0;

    for (; i + 16 <= len; i += 16) {
        uint64_t w0, w1;
        memcpy(&w0, p + i, 8);
        memcpy(&w1, p + i + 8, 8);
        h0 = (h0 ^ w0) * 1099511628211ull;
        h1 = (h1 ^ w1) * 1099511628211ull;
    }
    uint64_t h = (h0 ^ (h1 >> 1) ^ (h1 << 7)) * 1099511628211ull;
    for (; i < len; i++) {
        h = (h ^ p[i]) * 1099511628211ull;
    }
    h ^= h >> 33;
    h *= 0xff51afd7ed558ccdull;
    h ^= h >> 33;
    return h;
}

static void NavCache_FillExpectedParams(dtNavMeshParams& params)
{
    memset(&params, 0, sizeof(params));
    params.orig[0]    = MIN_MAP_BOUNDS;
    params.orig[1]    = MIN_MAP_BOUNDS;
    params.orig[2]    = MIN_MAP_BOUNDS;
    params.tileWidth  = MAP_SIZE * NavigationMapConfiguration::recastCellSize;
    params.tileHeight = MAP_SIZE * NavigationMapConfiguration::recastCellSize;
    params.maxTiles   = 32;
    params.maxPolys   = 32768;
}

static bool NavCache_MakeDir(const char *path)
{
#ifdef _WIN32
    if (_mkdir(path) == 0 || errno == EEXIST) {
        return true;
    }
#else
    if (mkdir(path, 0755) == 0 || errno == EEXIST) {
        return true;
    }
#endif
    return false;
}

static bool NavCache_EnsureParentDirs(const char *fullPath)
{
    char   buf[MAX_OSPATH * 2];
    size_t len = strlen(fullPath);
    if (len == 0 || len >= sizeof(buf)) {
        return false;
    }
    memcpy(buf, fullPath, len + 1);
    for (size_t i = 1; i < len; i++) {
        if (buf[i] == '/' || buf[i] == '\\') {
            char saved = buf[i];
            buf[i]     = '\0';
            if (buf[0] != '\0' && !(i == 2 && buf[1] == ':')) {
                NavCache_MakeDir(buf);
            }
            buf[i] = saved;
        }
    }
    return true;
}

static bool NavCache_BuildLocalPath(
    const char *mapname, unsigned int bspChecksum, uint64_t keyHash, char *out, size_t outSize
)
{
    cvar_t     *homeCvar = gi.Cvar_Get("fs_homepath", "", 0);
    const char *homePath = homeCvar ? homeCvar->string : "";
    if (!homePath || !homePath[0]) {
        return false;
    }

    // Strip leading "maps/" and trailing ".bsp" before sanitizing.
    const char *stem = mapname;
    if (!Q_stricmpn(stem, "maps/", 5) || !Q_stricmpn(stem, "maps\\", 5)) {
        stem += 5;
    }
    size_t stemLen = strlen(stem);
    if (stemLen > 4 && !Q_stricmp(stem + stemLen - 4, ".bsp")) {
        stemLen -= 4;
    }

    // Keep sanitized stem strictly [a-zA-Z0-9_-] (zero path traversal risk) and bounded.
    char   sanitized[49];
    size_t n = 0;
    for (size_t i = 0; i < stemLen && n + 1 < sizeof(sanitized); i++) {
        char c = stem[i];
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-') {
            sanitized[n++] = c;
        } else {
            sanitized[n++] = '_';
        }
    }
    if (n == 0) {
        sanitized[n++] = 'm';
    }
    sanitized[n] = '\0';

    size_t homeLen = strlen(homePath);
    while (homeLen > 1 && (homePath[homeLen - 1] == '/' || homePath[homeLen - 1] == '\\')) {
        homeLen--;
    }

    int written = snprintf(
        out,
        outSize,
        "%.*s/cache/navmesh/%s_%08x_%016llx.nav",
        (int)homeLen,
        homePath,
        sanitized,
        bspChecksum,
        (unsigned long long)keyHash
    );
    return written > 0 && (size_t)written < outSize;
}

static bool NavCache_ValidateTile(
    const unsigned char *tileData, uint32_t tileSize, const dtNavMeshParams& expectedParams
)
{
    if (!tileData || tileSize < NavCache_Align4(sizeof(dtMeshHeader)) || tileSize > NAV_CACHE_MAX_TILE_BYTES) {
        return false;
    }

    dtMeshHeader th;
    memcpy(&th, tileData, sizeof(th));

    if (th.magic != DT_NAVMESH_MAGIC || th.version != DT_NAVMESH_VERSION) {
        return false;
    }
    if (th.x < -10000 || th.x > 10000 || th.y < -10000 || th.y > 10000) {
        return false;
    }
    if (th.layer < 0 || th.layer >= expectedParams.maxTiles) {
        return false;
    }
    if (th.polyCount <= 0 || th.polyCount > expectedParams.maxPolys) {
        return false;
    }
    if (th.vertCount <= 0 || th.vertCount > 65535) {
        return false;
    }
    if (th.maxLinkCount <= 0 || th.maxLinkCount > 1024 * 1024) {
        return false;
    }
    if (th.detailMeshCount < 0 || th.detailMeshCount > th.polyCount) {
        return false;
    }
    if (th.detailVertCount < 0 || th.detailVertCount > 1024 * 1024) {
        return false;
    }
    if (th.detailTriCount < 0 || th.detailTriCount > 4 * 1024 * 1024) {
        return false;
    }
    if (th.bvNodeCount < 0 || th.bvNodeCount > 4 * 1024 * 1024) {
        return false;
    }
    if (th.offMeshConCount < 0 || th.offMeshConCount > th.polyCount) {
        return false;
    }
    if (th.offMeshBase <= 0 || th.offMeshBase > th.polyCount) {
        return false;
    }
    if ((uint64_t)th.offMeshBase + (uint64_t)th.offMeshConCount != (uint64_t)th.polyCount) {
        return false;
    }
    if (th.detailMeshCount != th.offMeshBase) {
        return false;
    }
    static constexpr float kNavCacheMaxCoord = 1.0e6f;
    static constexpr float kNavCacheMaxDim   = 1.0e5f;
    if (!std::isfinite(th.walkableHeight) || th.walkableHeight < 0.0f || th.walkableHeight > kNavCacheMaxDim
        || !std::isfinite(th.walkableRadius) || th.walkableRadius < 0.0f || th.walkableRadius > kNavCacheMaxDim
        || !std::isfinite(th.walkableClimb) || th.walkableClimb < 0.0f || th.walkableClimb > kNavCacheMaxDim) {
        return false;
    }
    if (!std::isfinite(th.bvQuantFactor) || th.bvQuantFactor < 0.0f || th.bvQuantFactor > kNavCacheMaxCoord) {
        return false;
    }
    if (th.bvNodeCount > 0 && th.bvQuantFactor < 1.0e-6f) {
        return false;
    }
    for (int i = 0; i < 3; i++) {
        if (!std::isfinite(th.bmin[i]) || !std::isfinite(th.bmax[i])
            || fabsf(th.bmin[i]) > kNavCacheMaxCoord || fabsf(th.bmax[i]) > kNavCacheMaxCoord
            || th.bmin[i] > th.bmax[i]) {
            return false;
        }
        // Detour quantizes (p - bmin) * bvQuantFactor + 1 into uint16_t in queryPolygonsInTile.
        if (th.bvNodeCount > 0
            && ((double)th.bmax[i] - (double)th.bmin[i]) * (double)th.bvQuantFactor + 1.0 > 65535.0) {
            return false;
        }
    }

    const uint64_t headerSize       = NavCache_Align4(sizeof(dtMeshHeader));
    const uint64_t vertsSize        = NavCache_Align4(sizeof(float) * 3ull * (uint64_t)th.vertCount);
    const uint64_t polysSize        = NavCache_Align4(sizeof(dtPoly) * (uint64_t)th.polyCount);
    const uint64_t linksSize        = NavCache_Align4(sizeof(dtLink) * (uint64_t)th.maxLinkCount);
    const uint64_t detailMeshesSize = NavCache_Align4(sizeof(dtPolyDetail) * (uint64_t)th.detailMeshCount);
    const uint64_t detailVertsSize  = NavCache_Align4(sizeof(float) * 3ull * (uint64_t)th.detailVertCount);
    const uint64_t detailTrisSize   = NavCache_Align4(sizeof(unsigned char) * 4ull * (uint64_t)th.detailTriCount);
    const uint64_t bvtreeSize       = NavCache_Align4(sizeof(dtBVNode) * (uint64_t)th.bvNodeCount);
    const uint64_t offMeshLinksSize = NavCache_Align4(sizeof(dtOffMeshConnection) * (uint64_t)th.offMeshConCount);

    const uint64_t totalSize = headerSize + vertsSize + polysSize + linksSize + detailMeshesSize + detailVertsSize
                             + detailTrisSize + bvtreeSize + offMeshLinksSize;
    if (totalSize != (uint64_t)tileSize) {
        return false;
    }

    // Validate all tile vertex coordinates are finite and within safe distance-math bounds.
    const unsigned char *vertsBase = tileData + headerSize;
    for (int i = 0; i < th.vertCount * 3; i++) {
        float v;
        memcpy(&v, vertsBase + (size_t)i * sizeof(float), sizeof(float));
        if (!std::isfinite(v) || fabsf(v) > kNavCacheMaxCoord) {
            return false;
        }
    }

    // Validate polygon vertex counts, types, vertex indices, and neighbor indices.
    const unsigned char *polysBase = vertsBase + vertsSize;
    for (int i = 0; i < th.polyCount; i++) {
        dtPoly poly;
        memcpy(&poly, polysBase + (size_t)i * sizeof(dtPoly), sizeof(dtPoly));
        const unsigned char ptype = poly.getType();
        if (i < th.offMeshBase) {
            if (ptype != DT_POLYTYPE_GROUND || poly.vertCount < 3 || poly.vertCount > DT_VERTS_PER_POLYGON) {
                return false;
            }
            for (int k = 0; k < poly.vertCount; k++) {
                if (poly.verts[k] >= (unsigned short)th.vertCount) {
                    return false;
                }
                const unsigned short nei = poly.neis[k];
                if (nei != 0) {
                    if (nei & DT_EXT_LINK) {
                        const unsigned short dir = nei & ~DT_EXT_LINK;
                        if (dir != 0 && dir != 2 && dir != 4 && dir != 6) {
                            return false;
                        }
                    } else {
                        const int neiIdx = (int)(nei - 1);
                        if (neiIdx >= th.offMeshBase || neiIdx == i) {
                            return false;
                        }
                    }
                }
            }
        } else {
            if (ptype != DT_POLYTYPE_OFFMESH_CONNECTION || poly.vertCount != 2) {
                return false;
            }
            if (poly.verts[0] >= (unsigned short)th.vertCount || poly.verts[1] >= (unsigned short)th.vertCount) {
                return false;
            }
        }
    }

    // Validate detail vertices are finite.
    const unsigned char *detailBase      = polysBase + polysSize + linksSize;
    const unsigned char *detailVertsBase = detailBase + detailMeshesSize;
    const unsigned char *detailTrisBase  = detailVertsBase + detailVertsSize;
    for (int i = 0; i < th.detailVertCount * 3; i++) {
        float v;
        memcpy(&v, detailVertsBase + (size_t)i * sizeof(float), sizeof(float));
        if (!std::isfinite(v) || fabsf(v) > kNavCacheMaxCoord) {
            return false;
        }
    }

    // Validate detail mesh slice bounds and every detail triangle vertex index.
    const unsigned char detailBoundaryMask =
        (DT_DETAIL_EDGE_BOUNDARY << 0) | (DT_DETAIL_EDGE_BOUNDARY << 2) | (DT_DETAIL_EDGE_BOUNDARY << 4);
    for (int i = 0; i < th.detailMeshCount; i++) {
        dtPolyDetail dm;
        memcpy(&dm, detailBase + (size_t)i * sizeof(dtPolyDetail), sizeof(dtPolyDetail));
        if (dm.triCount == 0
            || (uint64_t)dm.vertBase + (uint64_t)dm.vertCount > (uint64_t)th.detailVertCount
            || (uint64_t)dm.triBase + (uint64_t)dm.triCount > (uint64_t)th.detailTriCount) {
            return false;
        }
        dtPoly poly;
        memcpy(&poly, polysBase + (size_t)i * sizeof(dtPoly), sizeof(dtPoly));
        const unsigned int maxVertIdx = (unsigned int)poly.vertCount + (unsigned int)dm.vertCount;
        bool hasBoundaryEdge = false;
        for (unsigned int t = 0; t < (unsigned int)dm.triCount; t++) {
            const unsigned char *tri = detailTrisBase + ((size_t)dm.triBase + (size_t)t) * 4u;
            if (tri[0] >= maxVertIdx || tri[1] >= maxVertIdx || tri[2] >= maxVertIdx) {
                return false;
            }
            if ((tri[3] & detailBoundaryMask) != 0) {
                hasBoundaryEdge = true;
            }
        }
        if (!hasBoundaryEdge) {
            return false;
        }
    }

    // Validate BV-tree bounds, leaf indices, and negative escape offsets.
    const unsigned char *bvBase = detailTrisBase + detailTrisSize;
    for (int i = 0; i < th.bvNodeCount; i++) {
        dtBVNode node;
        memcpy(&node, bvBase + (size_t)i * sizeof(dtBVNode), sizeof(dtBVNode));
        if (node.bmin[0] > node.bmax[0] || node.bmin[1] > node.bmax[1] || node.bmin[2] > node.bmax[2]) {
            return false;
        }
        if (node.i >= 0) {
            if (node.i >= th.offMeshBase) {
                return false;
            }
        } else {
            if (node.i == INT_MIN) {
                return false;
            }
            const int64_t target = (int64_t)i + -(int64_t)node.i;
            if (target > (int64_t)th.bvNodeCount) {
                return false;
            }
        }
    }

    // Validate off-mesh connections: polygon mapping, side/flags, radius, and finite endpoints.
    const unsigned char *offMeshBase = bvBase + bvtreeSize;
    for (int i = 0; i < th.offMeshConCount; i++) {
        dtOffMeshConnection oc;
        memcpy(&oc, offMeshBase + (size_t)i * sizeof(dtOffMeshConnection), sizeof(dtOffMeshConnection));
        if (oc.poly != (unsigned short)(th.offMeshBase + i)) {
            return false;
        }
        if ((oc.side > 7 && oc.side != 0xff) || (oc.flags & ~DT_OFFMESH_CON_BIDIR) != 0) {
            return false;
        }
        if (!std::isfinite(oc.rad) || oc.rad < 0.0f || oc.rad > kNavCacheMaxDim) {
            return false;
        }
        for (int k = 0; k < 6; k++) {
            if (!std::isfinite(oc.pos[k]) || fabsf(oc.pos[k]) > kNavCacheMaxCoord) {
                return false;
            }
        }
    }

    return true;
}

NavigationMap navigationMap;

/// Recast build context.
class RecastBuildContext : public rcContext
{
protected:
    virtual void doResetLog() override {}

    virtual void doLog(const rcLogCategory category, const char *msg, const int len) override
    {
        gi.DPrintf("Recast (category %d): %s\n", (int)category, msg);
    }
};

/**
 * @brief Added in Reloaded: takes everyone alive out of the world while the mesh is built.
 *
 * They don't stay where they are, but the traces for the ladders, the jumps and the falls hit them.
 */
class SentientsUnlinker
{
public:
    SentientsUnlinker()
    {
        for (int i = 1; i <= SentientList.NumObjects(); i++) {
            Sentient *sentient = SentientList.ObjectAt(i);
            if (sentient->edict->r.linked) {
                sentient->unlink();
                sentients.AddObject(sentient);
            }
        }
    }

    ~SentientsUnlinker()
    {
        for (int i = 1; i <= sentients.NumObjects(); i++) {
            sentients.ObjectAt(i)->link();
        }
    }

private:
    Container<Sentient *> sentients;
};

/*
============
NavigationMap::GatherOffMeshPoints
============
*/
void NavigationMap::GatherOffMeshPoints(Container<offMeshNavigationPoint>& points, const rcPolyMesh *polyMesh)
{
    size_t i;

    //
    // Look for extensions and extend the navigation map
    //

    for (i = 1; i <= extensions.NumObjects(); i++) {
        INavigationMapExtension *navExtension = extensions.ObjectAt(i);
        navExtension->Handle(points, polyMesh);
    }
}

/*
============
NavigationMap::InitializeNavMesh
============
*/
void NavigationMap::InitializeNavMesh(RecastBuildContext& buildContext, const navMap_t& navMap)
{
    dtNavMeshParams params;
    dtStatus        status;

    NavCache_FillExpectedParams(params);

    navMeshDt = dtAllocNavMesh();
    status    = navMeshDt->init(&params);

    if (dtStatusFailed(status)) {
        buildContext.log(RC_LOG_ERROR, "Failed to initialize the navigation mesh");
        return;
    }

    //
    // Create the nav mesh query
    //
    navMeshQuery = dtAllocNavMeshQuery();
    status       = navMeshQuery->init(navMeshDt, MAX_PATHNODES);

    if (dtStatusFailed(status)) {
        buildContext.log(RC_LOG_ERROR, "Could not init Detour navmesh query");
        return;
    }
}

/*
============
NavigationMap::InitializeFilter
============
*/
void NavigationMap::InitializeFilter()
{
    size_t i, j;

    queryFilter = new dtQueryFilter();
    queryFilter->setExcludeFlags(RECAST_POLYFLAG_BUSY);

    for (i = 1; i <= extensions.NumObjects(); i++) {
        INavigationMapExtension *navExtension = extensions.ObjectAt(i);

        Container<ExtensionArea> areas = navExtension->GetSupportedAreas();
        for (j = 1; j <= areas.NumObjects(); j++) {
            const ExtensionArea& area = areas.ObjectAt(j);

            queryFilter->setAreaCost(area.number, area.cost);
        }
    }
}

/*
============
NavigationMap::InitializeExtensions
============
*/
void NavigationMap::InitializeExtensions()
{
    for (const ClassDef *c = ClassDef::classlist; c; c = c->next) {
        if (c != INavigationMapExtension::classinfostatic()
            && checkInheritance(INavigationMapExtension::classinfostatic(), c)) {
            extensions.AddObject(static_cast<INavigationMapExtension *>(c->newInstance()));
        }
    }
}

/*
============
NavigationMap::ClearExtensions
============
*/
void NavigationMap::ClearExtensions()
{
    size_t i;

    for (i = 1; i <= extensions.NumObjects(); i++) {
        delete extensions.ObjectAt(i);
    }

    extensions.FreeObjectList();
}

/*
============
NavigationMap::BuildDetourData
============
*/
void NavigationMap::BuildDetourData(
    RecastBuildContext&                      buildContext,
    rcPolyMesh                              *polyMesh,
    rcPolyMeshDetail                        *polyMeshDetail,
    int                                      index,
    const Container<offMeshNavigationPoint>& points
)
{
    unsigned char *navData     = NULL;
    int            navDataSize = 0;
    dtStatus       status;

    if (polyMesh->npolys < 2) {
        // Useless mesh
        return;
    }

    dtNavMeshCreateParams dtParams {0};

    dtParams.verts            = polyMesh->verts;
    dtParams.vertCount        = polyMesh->nverts;
    dtParams.polys            = polyMesh->polys;
    dtParams.polyAreas        = polyMesh->areas;
    dtParams.polyFlags        = polyMesh->flags;
    dtParams.polyCount        = polyMesh->npolys;
    dtParams.nvp              = polyMesh->nvp;
    dtParams.detailMeshes     = polyMeshDetail->meshes;
    dtParams.detailVerts      = polyMeshDetail->verts;
    dtParams.detailVertsCount = polyMeshDetail->nverts;
    dtParams.detailTris       = polyMeshDetail->tris;
    dtParams.detailTriCount   = polyMeshDetail->ntris;
    dtParams.walkableHeight   = NavigationMapConfiguration::agentHeight;
    dtParams.walkableRadius   = NavigationMapConfiguration::agentRadius;
    dtParams.walkableClimb    = NavigationMapConfiguration::agentMaxClimb;
    rcVcopy(dtParams.bmin, polyMesh->bmin);
    rcVcopy(dtParams.bmax, polyMesh->bmax);
    dtParams.cs          = NavigationMapConfiguration::recastCellSize;
    dtParams.ch          = NavigationMapConfiguration::recastCellHeight;
    dtParams.tileX       = 0;
    dtParams.tileY       = 0;
    dtParams.tileLayer   = index;
    dtParams.buildBvTree = true;

    if (points.NumObjects()) {
        dtParams.offMeshConCount = offMeshConCount = points.NumObjects();

        offMeshConVerts  = new float[6 * dtParams.offMeshConCount];
        offMeshConRad    = new float[dtParams.offMeshConCount];
        offMeshConFlags  = new unsigned short[dtParams.offMeshConCount];
        offMeshConAreas  = new unsigned char[dtParams.offMeshConCount];
        offMeshConDir    = new unsigned char[dtParams.offMeshConCount];
        offMeshConUserID = new unsigned int[dtParams.offMeshConCount];

        for (int i = 0; i < dtParams.offMeshConCount; i++) {
            const offMeshNavigationPoint& point = points.ObjectAt(i + 1);

            ConvertGameToRecastCoord(point.start, &offMeshConVerts[i * 6]);
            ConvertGameToRecastCoord(point.end, &offMeshConVerts[i * 6 + 3]);

            offMeshConRad[i]    = point.radius;
            offMeshConFlags[i]  = point.flags;
            offMeshConAreas[i]  = point.area;
            offMeshConDir[i]    = point.bidirectional ? DT_OFFMESH_CON_BIDIR : 0;
            offMeshConUserID[i] = i;
        }

        dtParams.offMeshConVerts  = offMeshConVerts;
        dtParams.offMeshConRad    = offMeshConRad;
        dtParams.offMeshConFlags  = offMeshConFlags;
        dtParams.offMeshConAreas  = offMeshConAreas;
        dtParams.offMeshConDir    = offMeshConDir;
        dtParams.offMeshConUserID = offMeshConUserID;
    }

    dtCreateNavMeshData(&dtParams, &navData, &navDataSize);

    if (points.NumObjects()) {
        delete[] offMeshConVerts;
        delete[] offMeshConRad;
        delete[] offMeshConFlags;
        delete[] offMeshConAreas;
        delete[] offMeshConDir;
        delete[] offMeshConUserID;
    }

    status = navMeshDt->addTile(navData, navDataSize, DT_TILE_FREE_DATA, 0, NULL);
    if (!dtStatusSucceed(status)) {
        buildContext.log(RC_LOG_ERROR, "Failed to create tile for navigation mesh");
    }
}

/*
============
NavigationMap::GeneratePolyMesh
============
*/
void NavigationMap::GeneratePolyMesh(
    RecastBuildContext& buildContext,
    float              *vertsBuffer,
    int                 numVertices,
    int                *indexesBuffer,
    int                 numIndexes,
    rcPolyMesh       *&       outPolyMesh,
    rcPolyMeshDetail *& outPolyMeshDetail
)
{
    Vector             minBounds, maxBounds;
    int                gridSizeX, gridSizeZ;
    const unsigned int walkableHeight =
        (int)ceilf(NavigationMapConfiguration::agentHeight / NavigationMapConfiguration::recastCellHeight);
    const unsigned int walkableClimb =
        (int)floorf(NavigationMapConfiguration::agentMaxClimb / NavigationMapConfiguration::recastCellHeight);
    const unsigned int walkableRadius =
        (int)ceilf(NavigationMapConfiguration::agentRadius / NavigationMapConfiguration::recastCellSize);
    const unsigned int maxEdgeLen =
        (int)(NavigationMapConfiguration::edgeMaxLen / NavigationMapConfiguration::recastCellSize);
    const unsigned int numTris = numIndexes / 3;

    //
    // Calculate the grid size
    //
    rcCalcBounds(vertsBuffer, numVertices, minBounds, maxBounds);
    rcCalcGridSize(minBounds, maxBounds, NavigationMapConfiguration::recastCellSize, &gridSizeX, &gridSizeZ);

    rcHeightfield *heightfield = rcAllocHeightfield();

    //
    // Rasterize polygons
    //

    rcCreateHeightfield(
        &buildContext,
        *heightfield,
        gridSizeX,
        gridSizeZ,
        minBounds,
        maxBounds,
        NavigationMapConfiguration::recastCellSize,
        NavigationMapConfiguration::recastCellHeight
    );

    unsigned char *triAreas = new unsigned char[numTris];
    memset(triAreas, 0, sizeof(unsigned char) * numTris);

    rcMarkWalkableTriangles(
        &buildContext,
        NavigationMapConfiguration::agentMaxSlope,
        vertsBuffer,
        numVertices,
        indexesBuffer,
        numTris,
        triAreas
    );
    rcRasterizeTriangles(
        &buildContext, vertsBuffer, numVertices, indexesBuffer, triAreas, numTris, *heightfield, walkableClimb
    );

    delete[] triAreas;

    //
    // Filter walkable surfaces
    //

    rcFilterLowHangingWalkableObstacles(&buildContext, walkableClimb, *heightfield);

    //rcFilterLedgeSpans(&buildContext, walkableHeight, walkableClimb, *heightfield);
    rcFilterWalkableLowHeightSpans(&buildContext, walkableHeight, *heightfield);

    // Partition walkable surfaces

    rcCompactHeightfield *compactedHeightfield = rcAllocCompactHeightfield();

    rcBuildCompactHeightfield(&buildContext, walkableHeight, walkableClimb, *heightfield, *compactedHeightfield);

    // The heightfield is not needed anymore
    rcFreeHeightField(heightfield);

    rcErodeWalkableArea(&buildContext, walkableRadius, *compactedHeightfield);

    rcBuildDistanceField(&buildContext, *compactedHeightfield);
    rcBuildRegions(
        &buildContext,
        *compactedHeightfield,
        0,
        Square(NavigationMapConfiguration::regionMinSize),
        Square(NavigationMapConfiguration::regionMergeSize)
    );

    //rcBuildRegionsMonotone(&buildContext, *compactedHeightfield, 0, Square(NavigationMapConfiguration::regionMinSize), Square(NavigationMapConfiguration::regionMergeSize));

    //
    // Simplify region contours
    //

    rcContourSet *contourSet = rcAllocContourSet();

    rcBuildContours(
        &buildContext, *compactedHeightfield, NavigationMapConfiguration::edgeMaxError, maxEdgeLen, *contourSet
    );

    //
    // Build polygon mesh from contours
    //

    rcPolyMesh *polyMesh = rcAllocPolyMesh();

    rcBuildPolyMesh(&buildContext, *contourSet, NavigationMapConfiguration::vertsPerPoly, *polyMesh);

    //
    // Create detail mesh to access approximate height for each polygon
    //

    rcPolyMeshDetail *polyMeshDetail = rcAllocPolyMeshDetail();

    rcBuildPolyMeshDetail(
        &buildContext,
        *polyMesh,
        *compactedHeightfield,
        NavigationMapConfiguration::recastCellSize * NavigationMapConfiguration::detailSampleDist,
        NavigationMapConfiguration::detailSampleMaxError,
        *polyMeshDetail
    );

    rcFreeCompactHeightfield(compactedHeightfield);
    rcFreeContourSet(contourSet);

    outPolyMesh       = polyMesh;
    outPolyMeshDetail = polyMeshDetail;
}

/*
============
NavigationMap::BuildRecastMesh
============
*/
void NavigationMap::BuildRecastMesh(
    RecastBuildContext& buildContext,
    const navModel_t&   model,
    const Vector&       origin,
    const Vector&       angles,
    rcPolyMesh       *&       outPolyMesh,
    rcPolyMeshDetail *& outPolyMeshDetail
)
{
    int numIndexes  = 0;
    int numVertices = 0;
    int baseVertice, baseIndice;
    int i, j;

    for (i = 1; i <= model.surfaces.NumObjects(); i++) {
        const navSurface_t& surface = model.surfaces.ObjectAt(i);

        numIndexes += surface.indices.NumObjects();
        numVertices += surface.vertices.NumObjects();
    }

    //
    // Recreate the vertice buffer so it's compatible
    // with Recast's right-handed Y-up coordinate system
    float *vertsBuffer = new float[numVertices * 3];

    baseIndice  = 0;
    baseVertice = 0;

    if (angles != vec_zero) {
        float axis[3][3];

        AnglesToAxis(angles, axis);
        for (i = 1; i <= model.surfaces.NumObjects(); i++) {
            const navSurface_t& surface = model.surfaces.ObjectAt(i);

            for (j = 0; j < surface.vertices.NumObjects(); j++) {
                const navVertice_t& inVertice = surface.vertices.ObjectAt(j + 1);
                Vector              offset;

                MatrixTransformVector(inVertice.xyz, axis, offset);
                offset += origin;

                ConvertGameToRecastCoord(offset, &vertsBuffer[baseVertice * 3 + j * 3]);
            }

            baseVertice += surface.vertices.NumObjects();
        }
    } else {
        for (i = 1; i <= model.surfaces.NumObjects(); i++) {
            const navSurface_t& surface = model.surfaces.ObjectAt(i);

            for (j = 0; j < surface.vertices.NumObjects(); j++) {
                const navVertice_t& inVertice = surface.vertices.ObjectAt(j + 1);
                const Vector        offset    = inVertice.xyz + origin;

                ConvertGameToRecastCoord(offset, &vertsBuffer[baseVertice * 3 + j * 3]);
            }

            baseVertice += surface.vertices.NumObjects();
        }
    }

    baseIndice  = 0;
    baseVertice = 0;

    int *indexesBuffer = new int[numIndexes];
    for (i = 1; i <= model.surfaces.NumObjects(); i++) {
        const navSurface_t& surface = model.surfaces.ObjectAt(i);

        const int numTris = surface.indices.NumObjects() / 3;

        for (j = 0; j < numTris; j++) {
            indexesBuffer[baseIndice + j * 3 + 0] = baseVertice + surface.indices[j * 3 + 2].indice;
            indexesBuffer[baseIndice + j * 3 + 1] = baseVertice + surface.indices[j * 3 + 1].indice;
            indexesBuffer[baseIndice + j * 3 + 2] = baseVertice + surface.indices[j * 3 + 0].indice;
        }

        baseIndice += surface.indices.NumObjects();
        baseVertice += surface.vertices.NumObjects();
    }

    //
    // Generate the mesh
    //

    rcPolyMesh       *polyMesh;
    rcPolyMeshDetail *polyMeshDetail;

    GeneratePolyMesh(buildContext, vertsBuffer, numVertices, indexesBuffer, numIndexes, polyMesh, polyMeshDetail);

    // Update poly flags from areas.
    for (int i = 0; i < polyMesh->npolys; ++i) {
        if (polyMesh->areas[i] == RC_WALKABLE_AREA) {
            polyMesh->flags[i] = RECAST_POLYFLAG_WALKABLE;
        }
    }

    delete[] indexesBuffer;
    delete[] vertsBuffer;

    outPolyMesh       = polyMesh;
    outPolyMeshDetail = polyMeshDetail;
}

/*
============
G_Navigation_Frame
============
*/
void G_Navigation_Frame()
{
    pathMaster.Update();
    navigationMap.Update();
    navigationObstacleMap.Update();
    G_Navigation_DebugDraw();
}

/*
============
NavigationMap::NavigationMap
============
*/
NavigationMap::NavigationMap()
    : navMeshDt(NULL)
    , navMeshQuery(NULL)
    , queryFilter(NULL)
{
    validNavigation = false;
    buildKey        = 0;
}

/*
============
NavigationMap::~NavigationMap
============
*/
NavigationMap::~NavigationMap()
{
    ClearNavigation();
}

/*
============
NavigationMap::GetNavMesh
============
*/
dtNavMesh *NavigationMap::GetNavMesh() const
{
    return navMeshDt;
}

/*
============
NavigationMap::GetNavMeshQuery
============
*/
dtNavMeshQuery *NavigationMap::GetNavMeshQuery() const
{
    return navMeshQuery;
}

/*
============
NavigationMap::GetQueryFilter
============
*/
const dtQueryFilter *NavigationMap::GetQueryFilter() const
{
    return queryFilter;
}

/*
============
NavigationMap::GetNavigationData
============
*/
const navMap_t& NavigationMap::GetNavigationData() const
{
    return navigationData.navMap;
}

void NavigationMap::EnsureNavigationData()
{
    if (navigationData.navMap.GetWorldMap().surfaces.NumObjects() == 0 && currentMap.length() > 0) {
        try {
            navigationData.ProcessBSPForNavigation(currentMap.c_str());
        } catch (const ScriptException& e) {
            gi.Printf("Failed to load BSP debug navigation data: %s\n", e.string.c_str());
        }
    }
}

/*
============
NavigationMap::Update
============
*/
void NavigationMap::Update() {}

/*
============
NavigationMap::ClearNavigation
============
*/
void NavigationMap::ClearNavigation()
{
    size_t i;

    validNavigation = false;

    pathMaster.ClearNavigation();
    navigationObstacleMap.Clear();

    if (navMeshQuery) {
        dtFreeNavMeshQuery(navMeshQuery);
        navMeshQuery = NULL;
    }

    if (navMeshDt) {
        dtFreeNavMesh(navMeshDt);
        navMeshDt = NULL;
    }

    if (queryFilter) {
        delete queryFilter;
        queryFilter = NULL;
    }

    navigationData.navMap.worldMap.surfaces.FreeObjectList();
    navigationData.navMap.subModels.FreeObjectList();

    ClearExtensions();
}

bool NavigationMap::IsValid() const
{
    return navMeshDt != NULL;
}

/*
============
NavigationMap::BuildWorldMesh
============
*/
void NavigationMap::BuildWorldMesh(RecastBuildContext& buildContext, const navMap_t& navigationMap)
{
    rcPolyMesh       *polyMesh;
    rcPolyMeshDetail *polyMeshDetail;

    BuildRecastMesh(buildContext, navigationMap.GetWorldMap(), vec_origin, vec_zero, polyMesh, polyMeshDetail);

    //
    // Create detour data
    //

    Container<offMeshNavigationPoint> points;
    GatherOffMeshPoints(points, polyMesh);

    BuildDetourData(buildContext, polyMesh, polyMeshDetail, 0, points);

    rcFreePolyMeshDetail(polyMeshDetail);
    rcFreePolyMesh(polyMesh);
}

/*
============
NavigationMap::BuildMeshesForEntities
============
*/
void NavigationMap::BuildMeshesForEntities(RecastBuildContext& buildContext, const navMap_t& navigationMap)
{
    gentity_t        *edict;
    rcPolyMesh       *polyMesh;
    rcPolyMeshDetail *polyMeshDetail;

    for (edict = active_edicts.next; edict != &active_edicts; edict = edict->next) {
        if (!edict->entity || edict->entity == world) {
            continue;
        }

        switch (edict->solid) {
        case SOLID_TRIGGER:
        default:
            continue;
        case SOLID_BSP:
            break;
        }

        if (edict->s.modelindex < 1 || edict->s.modelindex > navigationMap.GetNumSubmodels()) {
            continue;
        }

        const navModel_t& submodel = navigationMap.GetSubmodel(edict->s.modelindex - 1);
        if (!submodel.surfaces.NumObjects()) {
            // Could be a trigger
            continue;
        }

        BuildRecastMesh(buildContext, submodel, edict->entity->origin, edict->entity->angles, polyMesh, polyMeshDetail);

        BuildDetourData(buildContext, polyMesh, polyMeshDetail, edict->s.modelindex, {});

        rcFreePolyMeshDetail(polyMeshDetail);
        rcFreePolyMesh(polyMesh);
    }
}

/*
============
NavigationMap::ComputeCacheKey
============
*/
bool NavigationMap::ComputeCacheKey(const char *mapname, unsigned int& outBspChecksum, uint64_t& outKeyHash) const
{
    qhandle_t h      = 0;
    int       length = gi.FS_FOpenFile(mapname, &h, qtrue, qtrue);
    if (length < (int)sizeof(dheader_t) || !h) {
        if (h) {
            gi.FS_FCloseFile(h);
        }
        return false;
    }

    dheader_t hdr;
    size_t    got = gi.FS_Read(&hdr, sizeof(hdr), h);
    if (got != sizeof(hdr)) {
        gi.FS_FCloseFile(h);
        return false;
    }

    const uint32_t bspChecksum = (uint32_t)LittleLong(hdr.checksum);
    const uint32_t bspVersion  = (uint32_t)LittleLong(hdr.version);
    const uint32_t bspLength   = (uint32_t)length;

    // Hash the FULL BSP contents (fast RAM-backed read when fs_bspCache is warm) so
    // any geometry/entity modification invalidates stale caches even without checksum changes.
    uint64_t bspContentHash = NavCache_FastHash64(&hdr, sizeof(hdr));
    {
        uint8_t chunk[65536];
        int     remaining = length - (int)sizeof(hdr);
        while (remaining > 0) {
            const int toRead = remaining < (int)sizeof(chunk) ? remaining : (int)sizeof(chunk);
            const int nRead  = (int)gi.FS_Read(chunk, toRead, h);
            if (nRead <= 0) {
                gi.FS_FCloseFile(h);
                return false;
            }
            bspContentHash = NavCache_FastHash64(chunk, (size_t)nRead, bspContentHash);
            remaining -= nRead;
        }
    }
    gi.FS_FCloseFile(h);

    uint64_t kh = NavCache_Fnv1a64(&NAV_CACHE_MAGIC, sizeof(NAV_CACHE_MAGIC));
    kh          = NavCache_Fnv1a64(&NAV_CACHE_FORMAT_VERSION, sizeof(NAV_CACHE_FORMAT_VERSION), kh);
    kh          = NavCache_Fnv1a64(&NAV_CACHE_ENDIAN_TAG, sizeof(NAV_CACHE_ENDIAN_TAG), kh);
    const uint32_t dtVer = DT_NAVMESH_VERSION;
    kh          = NavCache_Fnv1a64(&dtVer, sizeof(dtVer), kh);
    kh          = NavCache_Fnv1a64(mapname, strlen(mapname), kh);
    kh          = NavCache_Fnv1a64(&bspChecksum, sizeof(bspChecksum), kh);
    kh          = NavCache_Fnv1a64(&bspVersion, sizeof(bspVersion), kh);
    kh          = NavCache_Fnv1a64(&bspLength, sizeof(bspLength), kh);
    kh          = NavCache_Fnv1a64(&bspContentHash, sizeof(bspContentHash), kh);

    outBspChecksum = bspChecksum;
    outKeyHash     = ComputeBuildKey(kh);
    return true;
}

/*
============
NavigationMap::ComputeBuildKey

Adds to kh what the mesh is built from besides the BSP: the settings and the map's objects.
============
*/
uint64_t NavigationMap::ComputeBuildKey(uint64_t kh) const
{
    // Hash gameplay/collision cvars that affect Recast build or collision traces.
    cvar_t   *cmNoCurves        = gi.Cvar_Get("cm_noCurves", "0", 0);
    cvar_t   *cmPlayerCurveClip = gi.Cvar_Get("cm_playerCurveClip", "1", 0);
    const int cvarState[]       = {
        cmNoCurves ? cmNoCurves->integer : 0,
        cmPlayerCurveClip ? cmPlayerCurveClip->integer : 1,
        g_gametype ? g_gametype->integer : 0,
    };
    kh = NavCache_Fnv1a64(cvarState, sizeof(cvarState), kh);

    const float cfgFloats[] = {
        NavigationMapConfiguration::recastCellSize,
        NavigationMapConfiguration::recastCellHeight,
        NavigationMapConfiguration::agentHeight,
        NavigationMapConfiguration::agentMaxClimb,
        NavigationMapConfiguration::agentMaxSlope,
        NavigationMapConfiguration::agentRadius,
        NavigationMapConfiguration::edgeMaxLen,
        NavigationMapConfiguration::edgeMaxError,
        NavigationMapConfiguration::detailSampleDist,
        NavigationMapConfiguration::detailSampleMaxError,
        NavigationMapExtensionConfiguration::agentJumpHeight,
        NavigationMapExtensionConfiguration::smallFallHeight,
        NavigationMapExtensionConfiguration::mediumFallHeight,
        NavigationMapExtensionConfiguration::maxFallHeight,
        (float)MIN_MAP_BOUNDS,
        (float)MAP_SIZE,
        (float)MINS_X,
        (float)MINS_Y,
        (float)MAXS_X,
        (float)MAXS_Y,
        (float)STEPSIZE,
    };
    const int cfgInts[] = {
        NavigationMapConfiguration::regionMinSize,
        NavigationMapConfiguration::regionMergeSize,
        NavigationMapConfiguration::vertsPerPoly,
    };
    kh = NavCache_Fnv1a64(cfgFloats, sizeof(cfgFloats), kh);
    kh = NavCache_Fnv1a64(cfgInts, sizeof(cfgInts), kh);

    // Hash all ladders & static SOLID_BSP/SOLID_BBOX entities (including full origin/angles transforms
    // and modelindex) in deterministic sorted order.
    struct EntSig {
        uint32_t kind;
        int32_t  modelindex;
        int32_t  contents;
        int32_t  solid;
        float    v[12];
    };
    std::vector<EntSig> sigs;
    for (gentity_t *edict = active_edicts.next; edict != &active_edicts; edict = edict->next) {
        if (!edict->entity || edict->entity == world) {
            continue;
        }
        if (edict->entity->isSubclassOf(FuncLadder)) {
            const FuncLadder *ladder = static_cast<FuncLadder *>(edict->entity);
            const Vector&     dir    = ladder->getFacingDir();
            EntSig            s;
            memset(&s, 0, sizeof(s));
            s.kind       = 1u;
            s.modelindex = edict->s.modelindex;
            s.contents   = edict->r.contents;
            s.solid      = edict->solid;
            s.v[0]       = edict->entity->origin.x;
            s.v[1]       = edict->entity->origin.y;
            s.v[2]       = edict->entity->origin.z;
            s.v[3]       = edict->entity->mins.z;
            s.v[4]       = edict->entity->maxs.z;
            s.v[5]       = dir.x;
            s.v[6]       = dir.y;
            s.v[7]       = dir.z;
            s.v[8]       = edict->entity->angles.x;
            s.v[9]       = edict->entity->angles.y;
            s.v[10]      = edict->entity->angles.z;
            sigs.push_back(s);
        } else if (edict->solid == SOLID_BSP || edict->solid == SOLID_BBOX) {
            if (!edict->entity->IsSubclassOfSentient()) {
                EntSig s;
                memset(&s, 0, sizeof(s));
                s.kind       = 2u;
                // As in SV_ClipHandleForEntity: all but brush models are boxes to the traces,
                // and the number of such a model can change over a restart
                s.modelindex = (edict->r.bmodel && edict->solid != SOLID_BBOX) ? edict->s.modelindex : 0;
                s.contents   = edict->r.contents;
                s.solid      = edict->solid;
                s.v[0]       = edict->r.absmin[0];
                s.v[1]       = edict->r.absmin[1];
                s.v[2]       = edict->r.absmin[2];
                s.v[3]       = edict->r.absmax[0];
                s.v[4]       = edict->r.absmax[1];
                s.v[5]       = edict->r.absmax[2];
                s.v[6]       = edict->entity->origin.x;
                s.v[7]       = edict->entity->origin.y;
                s.v[8]       = edict->entity->origin.z;
                s.v[9]       = edict->entity->angles.x;
                s.v[10]      = edict->entity->angles.y;
                s.v[11]      = edict->entity->angles.z;
                sigs.push_back(s);
            }
        }
    }

    std::sort(sigs.begin(), sigs.end(), [](const EntSig& a, const EntSig& b) {
        return memcmp(&a, &b, sizeof(EntSig)) < 0;
    });

    const uint32_t sigCount = (uint32_t)sigs.size();
    kh                      = NavCache_Fnv1a64(&sigCount, sizeof(sigCount), kh);
    if (!sigs.empty()) {
        kh = NavCache_Fnv1a64(sigs.data(), sigs.size() * sizeof(EntSig), kh);
    }

    return kh;
}

/*
============
NavigationMap::LoadFromCache

Loads ONLY from a verified local filesystem path inside fs_homepath/cache/navmesh/
(never via FS_FOpenFile / untrusted server PK3 searchpaths) and strictly validates
all headers, Detour params, tile counts, and Detour tile layouts before addTile().
============
*/
bool NavigationMap::LoadFromCache(const char *cachePath, unsigned int bspChecksum, uint64_t keyHash)
{
#if !defined(_WIN32)
    int fd = open(cachePath, O_RDONLY | O_NOFOLLOW);
    if (fd < 0) {
        return false;
    }
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)
        || st.st_size < (off_t)sizeof(navCacheHeader_t)
        || (uint64_t)st.st_size > (uint64_t)NAV_CACHE_MAX_FILE_BYTES) {
        close(fd);
        return false;
    }
    FILE *fp = fdopen(fd, "rb");
    if (!fp) {
        close(fd);
        return false;
    }
    const size_t fileLen = (size_t)st.st_size;
#else
    FILE *fp = fopen(cachePath, "rb");
    if (!fp) {
        return false;
    }

    if (fseek(fp, 0, SEEK_END) != 0) {
        fclose(fp);
        return false;
    }
    long fileLenLong = ftell(fp);
    if (fileLenLong < (long)sizeof(navCacheHeader_t) || (size_t)fileLenLong > NAV_CACHE_MAX_FILE_BYTES
        || fseek(fp, 0, SEEK_SET) != 0) {
        fclose(fp);
        return false;
    }
    const size_t fileLen = (size_t)fileLenLong;
#endif

    navCacheHeader_t hdr;
    if (fread(&hdr, 1, sizeof(hdr), fp) != sizeof(hdr)) {
        fclose(fp);
        return false;
    }

    dtNavMeshParams expectedParams;
    NavCache_FillExpectedParams(expectedParams);

    if (hdr.magic != NAV_CACHE_MAGIC || hdr.formatVersion != NAV_CACHE_FORMAT_VERSION
        || hdr.endianTag != NAV_CACHE_ENDIAN_TAG || hdr.detourVersion != DT_NAVMESH_VERSION
        || hdr.sizeofParams != (uint32_t)sizeof(dtNavMeshParams) || hdr.bspChecksum != bspChecksum
        || hdr.keyHash != keyHash || hdr.tileCount == 0 || hdr.tileCount > (uint32_t)expectedParams.maxTiles
        || memcmp(&hdr.params, &expectedParams, sizeof(dtNavMeshParams)) != 0) {
        fclose(fp);
        return false;
    }

    uint64_t calcHash = NavCache_FastHash64(&hdr.params, sizeof(hdr.params));

    // Read and strictly validate each tile directly into dtAlloc buffers.
    std::vector<unsigned char *> tileBufs;
    std::vector<uint32_t>        tileSizes;
    tileBufs.reserve(hdr.tileCount);
    tileSizes.reserve(hdr.tileCount);

    auto cleanupTiles = [&]() {
        for (unsigned char *buf : tileBufs) {
            dtFree(buf);
        }
        tileBufs.clear();
    };

    size_t consumed = sizeof(navCacheHeader_t);
    for (uint32_t t = 0; t < hdr.tileCount; t++) {
        uint32_t tileSize = 0;
        if (consumed + sizeof(uint32_t) > fileLen || fread(&tileSize, 1, sizeof(tileSize), fp) != sizeof(tileSize)) {
            fclose(fp);
            cleanupTiles();
            return false;
        }
        consumed += sizeof(uint32_t);
        if (tileSize < NavCache_Align4(sizeof(dtMeshHeader)) || tileSize > NAV_CACHE_MAX_TILE_BYTES
            || consumed + tileSize > fileLen) {
            fclose(fp);
            cleanupTiles();
            return false;
        }

        unsigned char *tileData = static_cast<unsigned char *>(dtAlloc((size_t)tileSize, DT_ALLOC_PERM));
        if (!tileData) {
            fclose(fp);
            cleanupTiles();
            return false;
        }
        if (fread(tileData, 1, tileSize, fp) != tileSize) {
            dtFree(tileData);
            fclose(fp);
            cleanupTiles();
            return false;
        }
        consumed += tileSize;

        if (!NavCache_ValidateTile(tileData, tileSize, expectedParams)) {
            dtFree(tileData);
            fclose(fp);
            cleanupTiles();
            return false;
        }

        calcHash = NavCache_FastHash64(&tileSize, sizeof(tileSize), calcHash);
        calcHash = NavCache_FastHash64(tileData, tileSize, calcHash);
        tileBufs.push_back(tileData);
        tileSizes.push_back(tileSize);
    }

    fclose(fp);

    if (consumed != fileLen || calcHash != hdr.payloadHash) {
        cleanupTiles();
        return false;
    }

    InitializeExtensions();

    navMeshDt = dtAllocNavMesh();
    if (!navMeshDt || dtStatusFailed(navMeshDt->init(&expectedParams))) {
        cleanupTiles();
        ClearNavigation();
        return false;
    }

    for (uint32_t t = 0; t < hdr.tileCount; t++) {
        dtStatus st = navMeshDt->addTile(tileBufs[t], (int)tileSizes[t], DT_TILE_FREE_DATA, 0, NULL);
        if (dtStatusFailed(st)) {
            for (uint32_t k = t; k < hdr.tileCount; k++) {
                dtFree(tileBufs[k]);
            }
            tileBufs.clear();
            ClearNavigation();
            return false;
        }
    }
    tileBufs.clear();

    navMeshQuery = dtAllocNavMeshQuery();
    if (!navMeshQuery || dtStatusFailed(navMeshQuery->init(navMeshDt, MAX_PATHNODES))) {
        ClearNavigation();
        return false;
    }

    InitializeFilter();
    pathMaster.PostLoadNavigation(*this);
    navigationObstacleMap.Init();
    ClearExtensions();

    return true;
}

/*
============
NavigationMap::SaveToCache

Writes atomically to the local fs_homepath/cache/navmesh/ directory via direct OS
fopen/rename (never touching VFS searchpaths).
============
*/
void NavigationMap::SaveToCache(const char *cachePath, unsigned int bspChecksum, uint64_t keyHash) const
{
    if (!navMeshDt || !cachePath || !cachePath[0]) {
        return;
    }

    const dtNavMesh *cnm        = navMeshDt;
    const int        maxTiles   = cnm->getMaxTiles();
    uint32_t         tileCount  = 0;
    size_t           totalBytes = sizeof(navCacheHeader_t);

    for (int i = 0; i < maxTiles; i++) {
        const dtMeshTile *tile = cnm->getTile(i);
        if (tile && tile->header && tile->data && tile->dataSize > 0) {
            tileCount++;
            totalBytes += sizeof(uint32_t) + (size_t)tile->dataSize;
        }
    }

    if (tileCount == 0 || totalBytes > NAV_CACHE_MAX_FILE_BYTES) {
        return;
    }

    std::vector<uint8_t> out(totalBytes);
    navCacheHeader_t     hdr;
    memset(&hdr, 0, sizeof(hdr));
    hdr.magic         = NAV_CACHE_MAGIC;
    hdr.formatVersion = NAV_CACHE_FORMAT_VERSION;
    hdr.endianTag     = NAV_CACHE_ENDIAN_TAG;
    hdr.detourVersion = DT_NAVMESH_VERSION;
    hdr.sizeofParams  = (uint32_t)sizeof(dtNavMeshParams);
    hdr.bspChecksum   = bspChecksum;
    hdr.keyHash       = keyHash;
    hdr.tileCount     = tileCount;
    hdr.params        = *cnm->getParams();

    uint64_t payloadHash = NavCache_FastHash64(&hdr.params, sizeof(hdr.params));
    size_t   pos         = sizeof(navCacheHeader_t);
    for (int i = 0; i < maxTiles; i++) {
        const dtMeshTile *tile = cnm->getTile(i);
        if (tile && tile->header && tile->data && tile->dataSize > 0) {
            uint32_t sz = (uint32_t)tile->dataSize;
            memcpy(out.data() + pos, &sz, sizeof(sz));
            pos += sizeof(sz);
            memcpy(out.data() + pos, tile->data, sz);
            pos += sz;
            payloadHash = NavCache_FastHash64(&sz, sizeof(sz), payloadHash);
            payloadHash = NavCache_FastHash64(tile->data, sz, payloadHash);
        }
    }

    hdr.payloadHash = payloadHash;
    memcpy(out.data(), &hdr, sizeof(hdr));

    if (!NavCache_EnsureParentDirs(cachePath)) {
        return;
    }

    char tmpPath[MAX_OSPATH * 2 + 32];
#ifdef _WIN32
    const int pid = _getpid();
#else
    const int pid = (int)getpid();
#endif
    int tmpLen = snprintf(tmpPath, sizeof(tmpPath), "%s.tmp.%d", cachePath, pid);
    if (tmpLen <= 0 || (size_t)tmpLen >= sizeof(tmpPath)) {
        return;
    }

    FILE *fp = fopen(tmpPath, "wb");
    if (!fp) {
        return;
    }
    const bool ok = (fwrite(out.data(), 1, out.size(), fp) == out.size()) && (fflush(fp) == 0);
    if (fclose(fp) != 0 || !ok) {
        remove(tmpPath);
        return;
    }
#ifdef _WIN32
    if (!MoveFileExA(tmpPath, cachePath, MOVEFILE_REPLACE_EXISTING)) {
        remove(tmpPath);
    }
#else
    if (rename(tmpPath, cachePath) != 0) {
        remove(tmpPath);
    }
#endif
}

/*
============
NavigationMap::LoadWorldMap
============
*/
void NavigationMap::LoadWorldMap(const char *mapname)
{
    RecastBuildContext buildContext;
    int                start, end;
    unsigned int       bspChecksum = 0;
    uint64_t           cacheKey    = 0;
    char               cachePath[MAX_OSPATH * 2];
    bool               hasCachePath = false;

    gi.Printf("---- Recast Navigation ----\n");

    //
    // Free up existing navigation if there is one
    //

    if (currentMap != mapname) {
        currentMap = mapname;
        ClearNavigation();
    }

    // Changed in Reloaded: shared bots don't need slots of their own
    if (!sv_maxbots->integer && !sv_sharedbots->integer) {
        gi.Printf("No bots, skipping navigation\n");
        return;
    }

    // Changed in Reloaded
    //  After a restart, the mesh is kept only if it would be built the same again.
    //  The BSP isn't looked at, as a restart doesn't load it again either
    const uint64_t newBuildKey = ComputeBuildKey(NavCache_Fnv1a64(mapname, strlen(mapname)));

    if (validNavigation) {
        if (buildKey == newBuildKey) {
            gi.Printf("Same map and objects, keeping the navigation mesh\n");
            return;
        }

        ClearNavigation();
    }

    buildKey = newBuildKey;

    cvar_t    *aiNavCache   = gi.Cvar_Get("ai_navcache", "0", CVAR_ARCHIVE);
    const bool useNavCache  = (aiNavCache && aiNavCache->integer != 0);

    if (useNavCache && ComputeCacheKey(mapname, bspChecksum, cacheKey)) {
        hasCachePath = NavCache_BuildLocalPath(mapname, bspChecksum, cacheKey, cachePath, sizeof(cachePath));
    }

    // Bypass cache when BSP wireframe debug view (ai_showroutes 2) is already active
    // so navigationData.navMap is populated directly.
    if (hasCachePath && (!ai_showroutes || ai_showroutes->integer != 2)) {
        start = gi.Milliseconds();
        if (LoadFromCache(cachePath, bspChecksum, cacheKey)) {
            end = gi.Milliseconds();
            gi.Printf("Recast navigation mesh loaded from cache in %.03f seconds\n", (float)((end - start) / 1000.0));
            validNavigation = true;
            return;
        }
        // Self-heal if an existing cache file was corrupt or mismatched.
        remove(cachePath);
    }

    //
    // Parse the BSP file into triangles
    //

    try {
        start = gi.Milliseconds();

        navigationData.ProcessBSPForNavigation(mapname);
    } catch (const ScriptException& e) {
        gi.Printf("Failed to load BSP for navigation: %s\n", e.string.c_str());
        ClearNavigation();
        return;
    }

    end = gi.Milliseconds();

    gi.Printf("BSP file loaded and parsed in %.03f seconds\n", (float)((end - start) / 1000.0));

    //
    // Build and create the navigation mesh
    //

    InitializeExtensions();

    InitializeNavMesh(buildContext, navigationData.navMap);
    InitializeFilter();

    gi.Printf("Building the navigation mesh...\n");

    try {
        start = gi.Milliseconds();

        SentientsUnlinker unlinker;

        gi.Printf("  Building the world mesh...\n");
        BuildWorldMesh(buildContext, navigationData.navMap);

        gi.Printf("  Building meshes for entities...\n");
        // FIXME: TODO
        //  Split everything into chunks and use a tile-based approach
        //BuildMeshesForEntities(buildContext, navigationData.navMap);

    } catch (const ScriptException& e) {
        gi.Printf("Couldn't build recast navigation mesh: %s\n", e.string.c_str());
        ClearNavigation();
        return;
    }

    pathMaster.PostLoadNavigation(*this);
    navigationObstacleMap.Init();

    // Finished processing the map with extensions
    ClearExtensions();

    end = gi.Milliseconds();

    gi.Printf("Recast navigation mesh(es) generated in %.03f seconds\n", (float)((end - start) / 1000.0));

    if (hasCachePath) {
        SaveToCache(cachePath, bspChecksum, cacheKey);
    }

    validNavigation = true;
}
