/*
===========================================================================
Copyright (C) 2026 the OpenMoHAA team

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

// cg_viewkick.h: the weapon's view kick, on the server's clock (cg_viewkick.c)

#pragma once

#ifdef __cplusplus
extern "C" {
#endif

// a viewkick command's arguments
typedef struct {
    float min[2], max[2]; // pitch, yaw
    float recenter;
    char  pattern; // 'T', 'V' or neither
    float pitchMax, yawMax, scatterPitchMax;
    float minDecay, maxDecay;
} vkParams_t;

void CG_ViewKick_RegisterCvars(void);
void CG_ViewKick_Configure(int init);
// a viewkick command of our weapon
void CG_ViewKick_Event(const vkParams_t *p);
void CG_ViewKick_Transition(const snapshot_t *snap);
void CG_ViewKick_Eyes(float eye[2]);
// once per frame, applied to the view while alive (pitch, yaw)
void CG_ViewKick_Frame(float out[2]);

#ifdef __cplusplus
}
#endif
