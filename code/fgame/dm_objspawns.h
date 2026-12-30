/*
===========================================================================
Copyright (C) 2024 the OpenMoHAA team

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

// dm_objspawns.h: spawns for free-for-all and team deathmatch on objective maps, whose own are at the two bases
//
// obj_team1's are spread over the ground that can be walked to from both bases. obj_team2's are its own for
// free-for-all. obj_team4 is the same map as mohdm4, these are mohdm4's for free-for-all.

#pragma once

static const struct objspawn_t {
    const char *map;
    float       origin[3];
    float       yaw;
} objSpawns[] = {
    {"obj/obj_team1", {-209, 5552, -172}, 195},
    {"obj/obj_team1", {1775, 4464, -236}, 120},
    {"obj/obj_team1", {1994, 3464, -237}, 0},
    {"obj/obj_team1", {3007, 4316, -239}, 300},
    {"obj/obj_team1", {4120, 3903, -253}, 300},
    {"obj/obj_team1", {3513, 3109, -253}, 0},
    {"obj/obj_team1", {4864, 3098, -303}, 285},
    {"obj/obj_team1", {4053, 2008, -294}, 225},
    {"obj/obj_team1", {4284, 833, -286}, 330},
    {"obj/obj_team1", {2868, 643, -340}, 15},
    {"obj/obj_team1", {5231, 225, -317}, 75},
    {"obj/obj_team1", {3876, -408, -317}, 45},
    {"obj/obj_team1", {1504, -422, -279}, 180},
    {"obj/obj_team1", {2743, -1127, -359}, 180},
    {"obj/obj_team1", {250, -463, -338}, 315},
    {"obj/obj_team1", {1121, -1429, -336}, 0},
    {"obj/obj_team2", {1164, 1344, -194}, 270},
    {"obj/obj_team2", {487, 788, -210}, 0},
    {"obj/obj_team2", {1304, 1768, -440}, 180},
    {"obj/obj_team2", {2792, 824, -508}, 135},
    {"obj/obj_team2", {1456, 464, 4}, 135},
    {"obj/obj_team2", {2912, 2576, 4}, 135},
    {"obj/obj_team2", {1124, 1984, 4}, 0},
    {"obj/obj_team2", {900, 1928, 24}, 180},
    {"obj/obj_team2", {-1680, 368, -424}, 45},
    {"obj/obj_team2", {912, 1520, 4}, 270},
    {"obj/obj_team2", {688, 1536, 4}, 180},
    {"obj/obj_team2", {444, 1352, 4}, 180},
    {"obj/obj_team2", {208, 1008, 4}, 0},
    {"obj/obj_team2", {348, 576, -230}, 180},
    {"obj/obj_team4", {128, -2944, 240}, 135},
    {"obj/obj_team4", {872, -1304, 256}, 90},
    {"obj/obj_team4", {-1256, 2736, 448}, 0},
    {"obj/obj_team4", {1552, 1168, 256}, 90},
    {"obj/obj_team4", {-488, 2008, 256}, 110},
    {"obj/obj_team4", {328, 2694, 28}, 180},
    {"obj/obj_team4", {-780, 2484, 248}, 45},
    {"obj/obj_team4", {-688, 3568, 658}, 0},
    {"obj/obj_team4", {-356, 1468, 736}, 225},
    {"obj/obj_team4", {-1030, 2348, 482}, 315},
    {"obj/obj_team4", {616, 3140, 926}, 180},
    {"obj/obj_team4", {-1040, -1168, 256}, 90},
    {"obj/obj_team4", {672, 2580, 280}, 135},
    {"obj/obj_team4", {-802, 3868, 544}, 270},
    {"obj/obj_team4", {-1712, 3106, 194}, 0},
    {"obj/obj_team4", {-1488, 4116, 248}, 0},
    {"obj/obj_team4", {-1104, 3504, 456}, 0},
    {"obj/obj_team4", {1240, 1352, 80}, 225},
    {"obj/obj_team4", {-486, -1896, 256}, 45},
    {"obj/obj_team4", {-832, -2032, 256}, 270},
    {"obj/obj_team4", {-1326, 880, 256}, 135},
    {"obj/obj_team4", {1284, -770, 194}, 180},
    {"obj/obj_team4", {802, -1064, 486}, 180},
    {"obj/obj_team4", {864, 2978, 248}, 45},
    {"obj/obj_team4", {766, 4702, 248}, 225},
    {"obj/obj_team4", {-1358, 2254, 252}, 315},
    {"obj/obj_team4", {816, -2480, 244}, 135},
    {"obj/obj_team4", {648, 2896, 708}, 270},
    {"obj/obj_team4", {1384, 824, 70}, 225},
    {"obj/obj_team4", {-1016, 1064, 736}, 270},
    {"obj/obj_team4", {-632, 1064, 736}, 270},
};
