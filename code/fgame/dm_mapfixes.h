/*
===========================================================================
Copyright (C) 2026 the OpenMoHAA team

This file is part of OpenMoHAA source code.

OpenMoHAA source code is free software; you can redistribute it
and/or modify it under the terms of the GNU General Public License as
published by the Free Software Foundation; either version 2 of the License,
or (at your option) any later version.
===========================================================================
*/

// dm_mapfixes.h: places outside the stock multiplayer maps that players get to (g_mapfixes), and mines

#pragma once

class Entity;

void G_SpawnMines();
void G_SpawnMapFixes();
bool G_TakeOverMines(Entity *trigger);
bool G_IsStockScript(const char *name, long size, int crc);
