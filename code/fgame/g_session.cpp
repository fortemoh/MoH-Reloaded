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
//
#include "g_local.h"
#include "game.h"
#include "entity.h"


/*
=======================================================================

  SESSION DATA

Session data is the only data that stays persistant across level loads
and tournament restarts.
=======================================================================
*/

bool g_bNewSession = false;

/*
================
G_WriteClientSessionData

Called on game shutdown
================
*/
void G_WriteClientSessionData( gclient_t *client )
{
	const int clientNum = client - game.clients;
	const Entity *ent = g_entities[ clientNum ].entity;

	gi.cvar_set( va( "session%i", clientNum ),
		va( "%s %i %i %i", client->pers.dm_primary[ 0 ] ? client->pers.dm_primary : "-",
		client->pers.teamnum,
		client->pers.round_kills,
		ent && ( ent->flags & FL_GODMODE ) ? 1 : 0 ) );
}

/*
================
G_ReadSessionData

Called on a reconnect
================
*/
void G_ReadClientSessionData( gclient_t *client )
{
	cvar_t *session;
    int teamnum = 0;

	if( g_bNewSession ) {
		return;
	}

	session = gi.Cvar_Get(va("session%zi", client - game.clients), "", 0);
	
	sscanf( session->string, "%255s %i %i", client->pers.dm_primary, &teamnum, &client->pers.round_kills);
	if( client->pers.dm_primary[ 0 ] == '-' )
	{
		client->pers.dm_primary[ 0 ] = 0;
	}
    client->pers.teamnum = (teamtype_t)teamnum;
}

/*
================
G_SessionGodMode

Added in Reloaded
 Whether the client had god mode as its session data was written, for its new
 player after a map change or a restart. Only while cheats are on
================
*/
bool G_SessionGodMode( const gclient_t *client )
{
	int godMode = 0;

	if( sv_cheats->integer ) {
		sscanf( gi.Cvar_Get( va( "session%i", ( int )( client - game.clients ) ), "", 0 )->string,
			"%*s %*i %*i %i", &godMode );
	}

	return godMode != 0;
}


/*
================
G_InitSessionData

Called on a first-time connect
================
*/
void G_InitClientPersistant( gclient_t *client, const char *userinfo )
{
	// Clear the persistent data
	client->pers = {};

	// Added in OPM
	//  Reset the persistent session data.
	//  This fixes some bugs like the player getting score
	//  from previous maps
	G_WriteClientSessionData( client );
}


/*
==================
G_InitWorldSession

==================
*/
void G_InitWorldSession( void ) {
	int gt;

	cvar_t *v = gi.Cvar_Get( "session", "-1", 0 );

    g_bNewSession = false;
	
	// if the gametype changed since the last session, don't use any
	// client sessions
	if ( g_gametype->integer != v->integer ) {
		G_Printf( "Gametype changed, clearing session data.\n" );
        g_bNewSession = true;
	}
}

/*
==================
G_WriteSessionData

==================
*/
void G_WriteSessionData( void ) {
	int		i;

	gi.cvar_set( "session", va( "%i", g_gametype->integer ) );

	for ( i = 0 ; i < game.maxclients ; i++ )
	{
		if ( game.clients[i].pers.enterTime != 0.0f )
		{
			G_WriteClientSessionData( &game.clients[i] );
		}
	}
}
