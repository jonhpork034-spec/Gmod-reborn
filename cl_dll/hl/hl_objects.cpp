/***
*
*	Copyright (c) 1996-2002, Valve LLC. All rights reserved.
*	
*	This product contains software technology licensed from Id 
*	Software, Inc. ("Id Technology").  Id Technology (c) 1996 Id Software, Inc. 
*	All Rights Reserved.
*
*   Use, distribution, and modification of this source code and/or resulting
*   object code is restricted to non-commercial enhancements to products from
*   Valve LLC.  All other use, distribution, or modification is prohibited
*   without written permission from Valve LLC.
*
****/

#include "../hud.h"
#include "../cl_util.h"
#include "../demo.h"

#include <math.h>

#include "demo_api.h"
#include "const.h"
#include "entity_state.h"
#include "cl_entity.h"

#include "pm_defs.h"
#include "event_api.h"
#include "entity_types.h"
#include "r_efx.h"
#include "../parsemsg.h"

extern BEAM *pBeam;
extern BEAM *pBeam2;
extern TEMPENTITY *pFlare;	// Vit_amiN: egon's energy flare
void HUD_GetLastOrg( float *org );

// Must match physgun_beam_e on the server.
enum
{
	PHYSGUN_BEAM_OFF = 0,
	PHYSGUN_BEAM_SEARCH = 1,
	PHYSGUN_BEAM_HOLD = 2,
	PHYSGUN_BEAM_FREEZE = 3
};

struct PhysgunBeamState
{
	int	mode;
	int	targetEnt;
	int	distance;
	int	tension;
	vec3_t	endPos;
	vec3_t	localOffset;
	float	lastTime;
	float	flashUntil;
	float	tensionSmooth;
	int	lastMode;
};

static PhysgunBeamState g_PhysgunBeams[33];

int __MsgFunc_PhysgunBeam( const char *pszName, int iSize, void *pbuf )
{
	BEGIN_READ( pbuf, iSize );
	int playerIdx = READ_BYTE( );
	int mode = READ_BYTE( );
	int targetEnt = READ_SHORT( );
	int distance = READ_SHORT( );
	int tension = READ_BYTE( );
	float x = READ_COORD( );
	float y = READ_COORD( );
	float z = READ_COORD( );
	float ox = READ_COORD( );
	float oy = READ_COORD( );
	float oz = READ_COORD( );

	if( playerIdx >= 1 && playerIdx <= 32 )
	{
		PhysgunBeamState *st = &g_PhysgunBeams[playerIdx];
		float now = gEngfuncs.GetClientTime( );

		if( mode == PHYSGUN_BEAM_FREEZE && st->lastMode != PHYSGUN_BEAM_FREEZE )
			st->flashUntil = now + 0.14f;

		if( mode != st->lastMode )
			st->tensionSmooth = tension / 255.0f;

		st->mode = mode;
		st->lastMode = mode;
		st->targetEnt = targetEnt;
		st->distance = distance;
		st->tension = tension;
		st->endPos[0] = x;
		st->endPos[1] = y;
		st->endPos[2] = z;
		st->localOffset[0] = ox;
		st->localOffset[1] = oy;
		st->localOffset[2] = oz;
		st->lastTime = now;
	}
	return 1;
}

static void Physgun_TraceLocalSearch( int localIdx, vec3_t outEnd )
{
	vec3_t angles, forward, src, end;
	pmtrace_t tr;

	gEngfuncs.GetViewAngles( angles );
	HUD_GetLastOrg( src );
	AngleVectors( angles, forward, NULL, NULL );
	VectorMA( src, 2048.0f, forward, end );

	gEngfuncs.pEventAPI->EV_SetUpPlayerPrediction( false, true );
	gEngfuncs.pEventAPI->EV_PushPMStates( );
	gEngfuncs.pEventAPI->EV_SetSolidPlayers( localIdx - 1 );
	gEngfuncs.pEventAPI->EV_SetTraceHull( 2 );
	gEngfuncs.pEventAPI->EV_PlayerTrace( src, end, PM_STUDIO_BOX, -1, &tr );
	gEngfuncs.pEventAPI->EV_PopPMStates( );

	VectorCopy( tr.endpos, outEnd );
}

static void Physgun_BeamPoint( int startEnt, const float *end, int beamModel,
	float width, float amp, float brightness, float speed, float r, float g, float b )
{
	gEngfuncs.pEfxAPI->R_BeamEntPoint( startEnt, (float *)end, beamModel,
		0.025f, width, amp, brightness, speed, 0, 0, r, g, b );
}

static void UpdatePhysgunBeams( void )
{
	cl_entity_t *local = gEngfuncs.GetLocalPlayer( );
	if( !local )
		return;

	float now = gEngfuncs.GetClientTime( );
	int beamModel = gEngfuncs.pEventAPI->EV_FindModelIndex( "sprites/laserbeam.spr" );
	if( beamModel <= 0 )
		return;

	for( int i = 1; i <= 32; i++ )
	{
		PhysgunBeamState *st = &g_PhysgunBeams[i];
		bool flash = now < st->flashUntil;

		if( st->mode <= 0 && !flash )
			continue;

		if( now - st->lastTime > 0.25f && now >= st->flashUntil )
		{
			st->mode = PHYSGUN_BEAM_OFF;
			st->lastMode = PHYSGUN_BEAM_OFF;
			continue;
		}

		vec3_t end;
		int mode = st->mode;

		VectorCopy( st->endPos, end );

		// Held props: attach the beam to the actual grab point using the
		// prop-local offset. The interpolated entity origin makes it smooth
		// between the 30 Hz server updates.
		if( mode == PHYSGUN_BEAM_HOLD && st->targetEnt > 0 )
		{
			cl_entity_t *target = gEngfuncs.GetEntityByIndex( st->targetEnt );

			if( target && target->curstate.messagenum != 0 )
			{
				vec3_t forward, right, up;

				AngleVectors( target->angles, forward, right, up );

				for( int axis = 0; axis < 3; axis++ )
				{
					end[axis] = target->origin[axis] +
						forward[axis] * st->localOffset[0] +
						right[axis] * st->localOffset[1] +
						up[axis] * st->localOffset[2];
				}
			}
		}

		// The local search beam is traced every render frame instead of
		// waiting for the next 30 Hz update.
		if( mode == PHYSGUN_BEAM_SEARCH && i == local->index )
			Physgun_TraceLocalSearch( i, end );

		if( flash )
		{
			float strength = ( st->flashUntil - now ) / 0.14f;
			if( strength < 0.0f ) strength = 0.0f;

			Physgun_BeamPoint( i == local->index ? ( i | 0x1000 ) : i, end, beamModel,
				3.2f, 0.22f * strength, 0.95f, 45.0f, 0.90f, 0.98f, 1.0f );
		}

		if( mode <= 0 )
			continue;

		// FREEZE is a one-shot flash; the normal beam is drawn on the next
		// SEARCH/HOLD update.
		if( mode == PHYSGUN_BEAM_FREEZE )
			continue;

		float pulse = 0.85f + 0.15f * sinf( now * 20.0f );

		if( mode == PHYSGUN_BEAM_HOLD )
		{
			st->tensionSmooth += ( st->tension / 255.0f - st->tensionSmooth ) * 0.25f;

			float tension = st->tensionSmooth;
			float r = 0.20f + 0.65f * tension;
			float g = 0.85f + 0.12f * tension;
			float b = 1.0f;
			float amp = ( 0.055f + 0.060f * tension ) * pulse;
			float width = 2.2f + 2.0f * tension;

			int startEnt = ( i == local->index ) ? ( i | 0x1000 ) : i;

			Physgun_BeamPoint( startEnt, end, beamModel, width, amp,
				0.82f + 0.18f * tension, 45.0f + 110.0f * tension, r, g, b );

			// Taut core: a thin white line that only appears when the prop
			// lags behind the cursor and the spring is stretched.
			if( tension > 0.12f )
			{
				Physgun_BeamPoint( startEnt, end, beamModel,
					0.9f + 0.8f * tension, 0.015f, 1.0f,
					60.0f + 150.0f * tension, 0.92f, 0.98f, 1.0f );
			}

			continue;
		}

		Physgun_BeamPoint( ( i == local->index ) ? ( i | 0x1000 ) : i, end, beamModel,
			2.2f, 0.12f * pulse, 0.85f, 45.0f, 0.55f, 0.75f, 1.0f );
	}
}

// HUD crosshair state for the local player. Returns 0 when idle.
int Physgun_LocalBeamState( int *distance )
{
	cl_entity_t *local = gEngfuncs.GetLocalPlayer( );
	if( !local )
		return 0;

	PhysgunBeamState *st = &g_PhysgunBeams[local->index];

	if( distance )
		*distance = st->distance;

	if( st->mode != PHYSGUN_BEAM_OFF )
		return st->mode;

	return gEngfuncs.GetClientTime( ) < st->flashUntil ? PHYSGUN_BEAM_FREEZE : 0;
}

void UpdateBeams( void )
{
	vec3_t forward, vecSrc, vecEnd, origin, angles, right, up;
	vec3_t view_ofs;
	pmtrace_t tr;
	cl_entity_t *pthisplayer = gEngfuncs.GetLocalPlayer();
	int idx = pthisplayer->index;
		
	// Get our exact viewangles from engine
	gEngfuncs.GetViewAngles( (float *)angles );

	// Determine our last predicted origin
	HUD_GetLastOrg( (float *)&origin );

	AngleVectors( angles, forward, right, up );

	VectorCopy( origin, vecSrc );

	VectorMA( vecSrc, 2048, forward, vecEnd );

	gEngfuncs.pEventAPI->EV_SetUpPlayerPrediction( false, true );	
					
	// Store off the old count
	gEngfuncs.pEventAPI->EV_PushPMStates();

	// Now add in all of the players.
	gEngfuncs.pEventAPI->EV_SetSolidPlayers( idx - 1 );	

	gEngfuncs.pEventAPI->EV_SetTraceHull( 2 );
	gEngfuncs.pEventAPI->EV_PlayerTrace( vecSrc, vecEnd, PM_STUDIO_BOX, -1, &tr );

	gEngfuncs.pEventAPI->EV_PopPMStates();

	if( pBeam )
	{
		pBeam->target = tr.endpos;
		pBeam->die = gEngfuncs.GetClientTime() + 0.1f; // We keep it alive just a little bit forward in the future, just in case.
	}

	if( pBeam2 )
	{
		pBeam2->target = tr.endpos;
		pBeam2->die = gEngfuncs.GetClientTime() + 0.1f; // We keep it alive just a little bit forward in the future, just in case.
	}

	if( pFlare )	// Vit_amiN: beam flare
	{
		pFlare->entity.origin = tr.endpos;
		pFlare->die = gEngfuncs.GetClientTime() + 0.1f; // We keep it alive just a little bit forward in the future, just in case.

		if( gEngfuncs.GetMaxClients() != 1 )	// Singleplayer always draws the egon's energy beam flare
		{
			pFlare->flags |= FTENT_NOMODEL;

			if( !( tr.allsolid || tr.ent <= 0 || tr.fraction == 1.0f ) )	// Beam hit some non-world entity
			{
				physent_t *pEntity = gEngfuncs.pEventAPI->EV_GetPhysent( tr.ent );

				// Not the world, let's assume that we hit something organic ( dog, cat, uncle joe, etc )
				if( pEntity && !( pEntity->solid == SOLID_BSP || pEntity->movetype == MOVETYPE_PUSHSTEP ) )
				{
					pFlare->flags &= ~FTENT_NOMODEL;
				}
			}
		}
	}
}

/*
=====================
Game_AddObjects

Add game specific, client-side objects here
=====================
*/
void Game_AddObjects( void )
{
	if( pBeam || pBeam2 || pFlare )	// Vit_amiN: egon flare added
		UpdateBeams();

	UpdatePhysgunBeams();
}
