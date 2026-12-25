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

// g_realismaa.h: realism mode (g_realismmode 1) in Allied Assault, which has
// none of its own. Spearhead and Breakthrough have theirs in their files.

#pragma once

class Entity;
class Weapon;

void  G_InitRealismAA();
void  G_ApplyRealismAA(Entity *ent);
float G_SingleReloadTimeAA(const Weapon *weapon, float time);
