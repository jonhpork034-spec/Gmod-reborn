// Sandbox prop/NPC spawning, limits, undo and cleanup.
//
// Safety rules:
//  - every spawnable model is precached once in CWorld::Precache (map load);
//  - before SET_MODEL we verify pfnModelIndex() > 0 (no blind model paths);
//  - edict and per-player/cvar limits are checked before creating entities;
//  - undo stores EHANDLE (serial-checked) so removed entities are never touched;
//  - props clamp velocity and self-remove when out of the map.

#include "extdll.h"
#include "util.h"
#include "cbase.h"
#include "player.h"
#include "weapons.h"
#include "cdll_dll.h"
#include "enginecallback.h"
#include "sandbox_system.h"
#include "sandbox_prop.h"
#include "sandbox_events.h"
#include "sandbox_model.h"
#include "sandbox_lua.h"
#include "physics_world.h"
#include "skill.h"
#include <math.h>
#include <stdarg.h>
#include <stdlib.h>

extern int gmsgSboxStats;
extern cvar_t sbox_physics;

// ------------------------------------------------------------------ tunables
#define SBOX_MAX_SPAWN      160
#define SBOX_UNDO_MAX       128
#define SBOX_EDICT_RESERVE  64
#define SBOX_SELFTEST_OWNER 32

cvar_t sbox_debug           = { "sbox_debug",           "0",    FCVAR_ARCHIVE };
cvar_t sbox_test_mode       = { "sbox_test_mode",       "0",    FCVAR_ARCHIVE };
cvar_t sbox_maxprops        = { "sbox_maxprops",        "80",   FCVAR_ARCHIVE };
cvar_t sbox_maxnpcs         = { "sbox_maxnpcs",         "15",   FCVAR_ARCHIVE };
cvar_t sbox_spawndelay      = { "sbox_spawndelay",      "0.15", FCVAR_ARCHIVE };
cvar_t sbox_precache_limit  = { "sbox_precache_limit",  "120",  FCVAR_ARCHIVE };

static SBoxModel	g_Models[SBOX_MAX_SPAWN];
static int		g_iModelCount = 0;

static EHANDLE		g_Undo[SBOX_MAX_PLAYERS][SBOX_UNDO_MAX];
static int		g_iUndoHead[SBOX_MAX_PLAYERS];
static int		g_iUndoCount[SBOX_MAX_PLAYERS];

static float		g_flLastAction[SBOX_MAX_PLAYERS];

struct SBoxNPC
{
	const char	*classname;
	const char	*name;
};

static const SBoxNPC g_NPCs[] =
{
	{ "monster_headcrab",      "Headcrab" },
	{ "monster_zombie",        "Zombie" },
	{ "monster_barney",        "Barney" },
	{ "monster_scientist",     "Scientist" },
	{ "monster_houndeye",      "Houndeye" },
	{ "monster_bullchicken",   "Bullsquid" },
	{ "monster_alien_slave",   "Alien Slave" },
	{ "monster_alien_grunt",   "Alien Grunt" },
	{ "monster_human_grunt",   "Human Grunt" },
	{ "monster_gargantua",     "Gargantua" },
};

static const char *g_Weapons[] =
{
	"weapon_physgun",
	"weapon_crowbar", "weapon_9mmhandgun", "weapon_357", "weapon_9mmAR",
	"weapon_shotgun", "weapon_crossbow", "weapon_rpg", "weapon_gauss",
	"weapon_egon", "weapon_hornetgun", "weapon_handgrenade", "weapon_satchel",
	"weapon_tripmine", "weapon_squeak",
};

#define SBOX_NPC_COUNT    ((int)( sizeof( g_NPCs ) / sizeof( g_NPCs[0] )))
#define SBOX_WEAPON_COUNT ((int)( sizeof( g_Weapons ) / sizeof( g_Weapons[0] )))

// ------------------------------------------------------------------ helpers
static void SBox_ConsolePrint( const char *fmt, ... )
{
	char buffer[1024];
	va_list args;

	va_start( args, fmt );
	vsnprintf( buffer, sizeof( buffer ), fmt, args );
	va_end( args );

	if( g_engfuncs.pfnServerPrint )
		g_engfuncs.pfnServerPrint( buffer );
	ALERT( at_console, "%s", buffer );
}
static void SBox_Print( edict_t *pEntity, const char *msg )
{
	if( !pEntity )
		return;
	ClientPrint( &pEntity->v, HUD_PRINTCONSOLE, msg );
}

static void SBox_Warn( edict_t *pEntity, const char *msg )
{
	if( !pEntity )
		return;
	ClientPrint( &pEntity->v, HUD_PRINTCONSOLE, msg );
	ClientPrint( &pEntity->v, HUD_PRINTCENTER, msg );
}

static bool SBox_IsAllowedModel( const char *model )
{
	size_t len;

	if( !model || !model[0] )
		return false;
	if( strstr( model, ".." ))
		return false;
	if( strncmp( model, "models/", 7 ) != 0 )
		return false;

	len = strlen( model );
	if( len < 11 || len >= 64 )
		return false;
	if( strcmp( model + len - 4, ".mdl" ) != 0 )
		return false;

	return true;
}

static bool SBox_IsNPCClass( const char *cls )
{
	if( !cls )
		return false;
	for( int i = 0; i < SBOX_NPC_COUNT; i++ )
	{
		if( !stricmp( cls, g_NPCs[i].classname ))
			return true;
	}
	return false;
}

static const char *SBox_FindNPCClass( const char *cls )
{
	for( int i = 0; i < SBOX_NPC_COUNT; i++ )
	{
		if( !stricmp( cls, g_NPCs[i].classname ))
			return g_NPCs[i].classname;
	}
	return NULL;
}

static bool SBox_IsAllowedWeapon( const char *name )
{
	for( int i = 0; i < SBOX_WEAPON_COUNT; i++ )
	{
		if( !stricmp( name, g_Weapons[i] ))
			return true;
	}
	return false;
}

static SBoxModel *SBox_FindModel( const char *model )
{
	for( int i = 0; i < g_iModelCount; i++ )
	{
		if( !stricmp( g_Models[i].name, model ))
			return &g_Models[i];
	}
	return NULL;
}

static bool SBox_EdictsAvailable( void )
{
	return ( g_engfuncs.pfnNumberOfEntities() + SBOX_EDICT_RESERVE < gpGlobals->maxEntities );
}

// Sandbox must be able to spawn NPCs even though the stock multiplayer
// default hides them; monster Spawn() checks FAllowMonsters().
static void SBox_EnsureMonstersAllowed( void )
{
	cvar_t *pAllow = CVAR_GET_POINTER( "mp_allowmonsters" );

	if( pAllow && pAllow->value == 0.0f )
		CVAR_SET_FLOAT( "mp_allowmonsters", 1.0f );
}

// Never allow undoing/cleaning worldspawn, players, disconnected slots or
// entities already queued for removal.
static bool SBox_IsProtectedEntity( edict_t *pent )
{
	if( FNullEnt( pent ) || pent == ENT( 0 ) || pent->free )
		return true;
	if( FBitSet( pent->v.flags, FL_CLIENT | FL_KILLME ))
		return true;
	if( pent->v.classname == 0 )
		return true;
	if( !strcmp( STRING( pent->v.classname ), "worldspawn" ))
		return true;
	return false;
}

static int SBox_EdictIndex( edict_t *pEdict )
{
	int idx;
	if( !pEdict )
		return 0;
	idx = ENTINDEX( pEdict );
	if( idx < 1 || idx >= SBOX_MAX_PLAYERS )
		return 0;
	return idx;
}

static int SBox_PlayerIndex( CBasePlayer *pPlayer )
{
	if( !pPlayer )
		return 0;
	return SBox_EdictIndex( pPlayer->edict() );
}

static bool SBox_RateOk( CBaseEntity *pEntity )
{
	int idx = SBox_EdictIndex( pEntity->edict() );
	if( idx <= 0 )
		return true;

	if( gpGlobals->time - g_flLastAction[idx] < sbox_spawndelay.value )
		return false;

	g_flLastAction[idx] = gpGlobals->time;
	return true;
}

static void SBox_PushUndo( int playerIdx, CBaseEntity *pEntity )
{
	if( playerIdx <= 0 || playerIdx >= SBOX_MAX_PLAYERS || !pEntity )
		return;

	g_Undo[playerIdx][g_iUndoHead[playerIdx]] = pEntity;
	g_iUndoHead[playerIdx] = ( g_iUndoHead[playerIdx] + 1 ) % SBOX_UNDO_MAX;
	if( g_iUndoCount[playerIdx] < SBOX_UNDO_MAX )
		g_iUndoCount[playerIdx]++;
}

static CBaseEntity *SBox_PopUndo( int playerIdx )
{
	if( playerIdx <= 0 || playerIdx >= SBOX_MAX_PLAYERS )
		return NULL;

	while( g_iUndoCount[playerIdx] > 0 )
	{
		CBaseEntity *pEntity;

		g_iUndoHead[playerIdx] = ( g_iUndoHead[playerIdx] - 1 + SBOX_UNDO_MAX ) % SBOX_UNDO_MAX;
		g_iUndoCount[playerIdx]--;
		pEntity = g_Undo[playerIdx][g_iUndoHead[playerIdx]];
		g_Undo[playerIdx][g_iUndoHead[playerIdx]] = (CBaseEntity *)NULL;
		if( pEntity )
			return pEntity;
	}
	return NULL;
}

static int SBox_CountNPCs( edict_t *pOwner )
{
	int count = 0;

	for( int i = 1; i < gpGlobals->maxEntities; i++ )
	{
		edict_t *pent = INDEXENT( i );
		if( FNullEnt( pent ) || pent->free )
			continue;
		if( FBitSet( pent->v.flags, FL_KILLME ))
			continue;
		if( !SBox_IsNPCClass( STRING( pent->v.classname )))
			continue;
		if( pOwner )
		{
			if( pent->v.owner == pOwner )
				count++;
		}
		else if( pent->v.owner && FBitSet( pent->v.owner->v.flags, FL_CLIENT ))
		{
			count++;
		}
	}
	return count;
}

static bool SBox_SpawnOrigin( CBasePlayer *pPlayer, Vector &out )
{
	Vector vecSrc, vecFloor;
	TraceResult tr;
	float limit = 16000.0f;
	bool haveFloor = false;

	if( !pPlayer || !pPlayer->IsAlive( ))
		return false;

	UTIL_MakeVectors( pPlayer->pev->v_angle );
	vecSrc = pPlayer->GetGunPosition( ) + gpGlobals->v_forward * 64.0f;
	vecFloor = vecSrc - Vector( 0, 0, 4096 );

	// Point trace: vecEndPos is the actual surface. A hull trace would
	// return the hull origin (hull 1 is the crouched player, mins.z = -18),
	// which used to place props ~19 units above the floor.
	UTIL_TraceLine( vecSrc, vecFloor, ignore_monsters, pPlayer->edict(), &tr );

	// Looking steeply down can put the forward point under the floor.
	// Retry from eye height at the same horizontal position.
	if( tr.fStartSolid )
	{
		vecSrc.z = pPlayer->GetGunPosition( ).z;
		vecFloor = vecSrc - Vector( 0, 0, 4096 );
		UTIL_TraceLine( vecSrc, vecFloor, ignore_monsters, pPlayer->edict(), &tr );
	}

	if( !tr.fStartSolid && !tr.fAllSolid && tr.flFraction < 1.0f )
	{
		out = tr.vecEndPos;
		haveFloor = true;
	}

	if( !haveFloor )
	{
		// Aim point is inside geometry or there is no floor below the crosshair.
		// Fall back to the floor under the player's feet.
		out = pPlayer->pev->origin;
		out.z = pPlayer->pev->absmin.z;

		if( out.z >= pPlayer->pev->origin.z )
			out.z = pPlayer->pev->origin.z - 36.0f;

		if( sbox_debug.value != 0.0f )
		{
			SBox_ConsolePrint(
				"[sbox] spawn trace fallback: start=%d all=%d frac=%.2f out=(%.0f %.0f %.0f)\n",
				tr.fStartSolid, tr.fAllSolid, tr.flFraction, out.x, out.y, out.z );
		}
	}

	if( fabs( out.x ) > limit || fabs( out.y ) > limit || out.z < -4096.0f || out.z > 8192.0f )
	{
		out = pPlayer->pev->origin;
		out.z = pPlayer->pev->absmin.z;
	}

	// Clearance is best-effort: a tight map corner must not block spawning
	// entirely. Jolt will depenetrate the body on the next step.
	Vector hullOrigin = out + Vector( 0, 0, 19 );
	UTIL_TraceHull( hullOrigin, hullOrigin, ignore_monsters, 1, pPlayer->edict(), &tr );

	if( ( tr.fStartSolid || tr.fAllSolid ) && sbox_debug.value != 0.0f )
	{
		SBox_ConsolePrint( "[sbox] spawn clearance solid at (%.0f %.0f %.0f)\n",
			out.x, out.y, out.z );
	}

	return true;
}

// ------------------------------------------------------------------ precache
static void SBox_EnsureMinimumBounds( float &mn, float &mx )
{
	// Engine traces and Jolt boxes need a non-empty volume. Keep thin models
	// (signs, decals, flat gibs) one unit thick around their real centre.
	if( mx - mn >= 1.0f )
		return;

	float center = ( mn + mx ) * 0.5f;
	mn = center - 0.5f;
	mx = center + 0.5f;
}

static void SBox_ReadModelBounds( SBoxModel *entry )
{
	const SBoxModelGeometry *geometry = SBox_GetModelGeometry( entry->name );

	if( !geometry || !geometry->valid )
	{
		entry->mins = Vector( -16, -16, 0 );
		entry->maxs = Vector( 16, 16, 32 );
		return;
	}

	// Real rest-pose vertex bounds, not the tiny movement hull and not the
	// old ±64 clamp that cut lockers, shelves and tanks in half.
	entry->mins = geometry->mins;
	entry->maxs = geometry->maxs;
	SBox_EnsureMinimumBounds( entry->mins.x, entry->maxs.x );
	SBox_EnsureMinimumBounds( entry->mins.y, entry->maxs.y );
	SBox_EnsureMinimumBounds( entry->mins.z, entry->maxs.z );
}

static void SBox_PrecacheList( void )
{
	int len = 0;
	byte *data = (byte *)g_engfuncs.pfnLoadFileForMe( "spawnlist.txt", &len );
	int limit;

	g_iModelCount = 0;

	if( !data )
	{
		SBox_ConsolePrint( "[sbox] spawnlist.txt not found, spawn menu will be empty\n" );
		return;
	}

	limit = (int)sbox_precache_limit.value;
	if( limit < 0 ) limit = 0;
	if( limit > SBOX_MAX_SPAWN ) limit = SBOX_MAX_SPAWN;

	int i = 0;
	while( i < len && g_iModelCount < limit )
	{
		int start = i;
		int n;
		char line[160];
		char *model, *bar;

		while( i < len && data[i] != '\n' && data[i] != '\r' )
			i++;
		n = i - start;
		if( n > 0 )
		{
			if( n > 159 ) n = 159;
			memcpy( line, data + start, n );
			line[n] = 0;

			model = line;
			while( *model == ' ' || *model == '\t' )
				model++;

			if( *model && *model != '#' && *model != ';' )
			{
				bar = strchr( model, '|' );
				if( bar )
				{
					*bar = 0;
					model = bar + 1;
				}

				// trim trailing spaces
				int mlen = strlen( model );
				while( mlen > 0 && ( model[mlen - 1] == ' ' || model[mlen - 1] == '\t' ))
					model[--mlen] = 0;

				if( SBox_IsAllowedModel( model ))
				{
					int index = PRECACHE_MODEL( model );
					// Verify the engine really has the model in its precache
					// table before we ever hand its name to SET_MODEL.
					int verified = ( index > 0 ) ? g_engfuncs.pfnModelIndex( model ) : 0;

					if( verified > 0 )
					{
						SBoxModel *entry = &g_Models[g_iModelCount];
						size_t nameLen = strlen( model );
						if( nameLen >= sizeof( entry->name ))
							nameLen = sizeof( entry->name ) - 1;
						memcpy( entry->name, model, nameLen );
						entry->name[nameLen] = 0;
						entry->index = verified;
						SBox_ReadModelBounds( entry );
						g_iModelCount++;
					}
					else
					{
						SBox_ConsolePrint( "[sbox] skipping %s: precache failed\n", model );
					}
				}
			}
		}

		while( i < len && ( data[i] == '\n' || data[i] == '\r' ))
			i++;
	}

	g_engfuncs.pfnFreeFile( data );

	SBox_ConsolePrint( "[sbox] precached %d prop models (limit %d)\n", g_iModelCount, limit );
}

void SBox_WorldPrecache( void )
{
	SBox_ClearModelGeometryCache( );
	SBox_PropResetCounts( );
	memset( g_iUndoHead, 0, sizeof( g_iUndoHead ));
	memset( g_iUndoCount, 0, sizeof( g_iUndoCount ));
	memset( g_Undo, 0, sizeof( g_Undo ));
	for( int i = 0; i < SBOX_MAX_PLAYERS; i++ )
		g_flLastAction[i] = -1000.0f;

	SBox_PrecacheList( );

	for( int i = 0; i < SBOX_NPC_COUNT; i++ )
		UTIL_PrecacheOther( g_NPCs[i].classname );

	// Lua autorun scripts are loaded after the prop list so ents.SpawnProp can
	// resolve every model during map start.
	SBox_Lua_Start( );
}

// ------------------------------------------------------------------ commands
static void SBox_SpawnProp( CBasePlayer *pPlayer, const char *model )
{
	SBoxModel *entry;
	Vector origin, angles;
	CPropSandbox *pProp;
	int playerIdx;

	if( !pPlayer || !pPlayer->IsAlive( ))
		return;

	playerIdx = SBox_PlayerIndex( pPlayer );
	if( playerIdx <= 0 )
		return;

	entry = SBox_FindModel( model );
	if( !entry )
	{
		SBox_Warn( pPlayer->edict(), "Spawn: model is not in the allowed list\n" );
		return;
	}

	if( entry->index <= 0 )
	{
		SBox_Warn( pPlayer->edict(), "Spawn: model is not in the precache table\n" );
		return;
	}

	int liveIndex = g_engfuncs.pfnModelIndex( entry->name );
	if( liveIndex <= 0 || liveIndex != entry->index )
	{
		SBox_Warn( pPlayer->edict(), "Spawn: model is not precached (raise sbox_precache_limit or check log)\n" );
		return;
	}

	if( SBox_PropCount( playerIdx ) >= (int)Q_max( 0.0f, sbox_maxprops.value ))
	{
		SBox_Warn( pPlayer->edict(), UTIL_VarArgs( "Spawn limit reached (%d props)\n", (int)sbox_maxprops.value ));
		return;
	}

	if( !SBox_EdictsAvailable( ))
	{
		SBox_Warn( pPlayer->edict(), "Spawn: no free edicts left\n" );
		return;
	}

	if( !SBox_RateOk( pPlayer ))
		return;

	if( !SBox_SpawnOrigin( pPlayer, origin ))
	{
		SBox_Warn( pPlayer->edict(), "Spawn: no room here\n" );
		return;
	}

	angles = Vector( 0, pPlayer->pev->v_angle.y, 0 );

	// The trace returns the floor surface; put the model's lowest vertex on it
	// instead of burying half the bbox in the floor.
	origin.z -= entry->mins.z;

	pProp = CPropSandbox::CreateProp( entry, origin, angles, playerIdx );
	if( !pProp )
	{
		SBox_Warn( pPlayer->edict(), "Spawn: failed to create prop\n" );
		return;
	}

	SBox_PushUndo( playerIdx, pProp );
	SBox_Print( pPlayer->edict(), UTIL_VarArgs( "Spawned %s\n", entry->name ));
}

CPropSandbox *SBox_CreatePropByName( const char *model, const Vector &origin, const Vector &angles, int ownerIndex )
{
	SBoxModel *entry;

	if( !model || !model[0] )
		return NULL;

	entry = SBox_FindModel( model );
	if( !entry || entry->index <= 0 )
		return NULL;

	// Re-check the live precache table: map changes and failed downloads can
	// invalidate a name that was valid during world precache.
	if( g_engfuncs.pfnModelIndex( entry->name ) != entry->index )
		return NULL;

	if( !SBox_EdictsAvailable( ))
		return NULL;

	return CPropSandbox::CreateProp( entry, origin, angles, ownerIndex );
}

static void SBox_SpawnNPC( CBasePlayer *pPlayer, const char *cls )
{
	const char *classname;
	CBaseEntity *pNPC;
	Vector origin, angles;
	int playerIdx;

	if( !pPlayer || !pPlayer->IsAlive( ))
		return;

	playerIdx = SBox_PlayerIndex( pPlayer );
	if( playerIdx <= 0 )
		return;

	classname = SBox_FindNPCClass( cls );
	if( !classname )
	{
		SBox_Warn( pPlayer->edict(), "NPC: class is not allowed\n" );
		return;
	}

	if( SBox_CountNPCs( pPlayer->edict() ) >= (int)Q_max( 0.0f, sbox_maxnpcs.value ))
	{
		SBox_Warn( pPlayer->edict(), UTIL_VarArgs( "NPC limit reached (%d)\n", (int)sbox_maxnpcs.value ));
		return;
	}

	if( !SBox_EdictsAvailable( ))
	{
		SBox_Warn( pPlayer->edict(), "NPC: no free edicts left\n" );
		return;
	}

	if( !SBox_RateOk( pPlayer ))
		return;

	if( !SBox_SpawnOrigin( pPlayer, origin ))
	{
		SBox_Warn( pPlayer->edict(), "NPC: no room here\n" );
		return;
	}

	angles = Vector( 0, pPlayer->pev->v_angle.y, 0 );
	SBox_EnsureMonstersAllowed( );
	pNPC = CBaseEntity::Create( classname, origin, angles, pPlayer->edict( ));
	if( !pNPC )
	{
		SBox_Warn( pPlayer->edict(), "NPC: failed to create\n" );
		return;
	}

	pNPC->pev->owner = pPlayer->edict( );
	SBox_PushUndo( playerIdx, pNPC );
	SBox_Print( pPlayer->edict(), UTIL_VarArgs( "Spawned %s\n", classname ));
}

static void SBox_Give( CBasePlayer *pPlayer, const char *weapon )
{
	if( !pPlayer || !pPlayer->IsAlive( ))
		return;

	if( !SBox_IsAllowedWeapon( weapon ))
	{
		SBox_Warn( pPlayer->edict(), "Give: weapon is not allowed\n" );
		return;
	}

	if( !SBox_RateOk( pPlayer ))
		return;

	pPlayer->GiveNamedItem( weapon );
	pPlayer->SelectItem( weapon );
	SBox_Print( pPlayer->edict(), UTIL_VarArgs( "Gave %s\n", weapon ));
}

static void SBox_Stress( CBasePlayer *pPlayer, int requested )
{
	int playerIdx;

	if( !pPlayer || !pPlayer->IsAlive( ) || g_iModelCount <= 0 )
		return;

	playerIdx = SBox_PlayerIndex( pPlayer );
	if( playerIdx <= 0 )
		return;

	if( requested <= 0 )
		requested = 50;
	if( requested > 200 )
		requested = 200;

	int maxProps = (int)Q_max( 0.0f, sbox_maxprops.value );
	int spawned = 0;
	Vector base = pPlayer->pev->origin;

	for( int i = 0; i < requested && spawned < requested; i++ )
	{
		SBoxModel *entry;
		Vector origin;
		TraceResult tr;
		CPropSandbox *pProp;
		float ang, rad;

		if( SBox_PropCount( playerIdx ) >= maxProps )
			break;
		if( !SBox_EdictsAvailable( ))
			break;

		entry = &g_Models[( i * 13 ) % g_iModelCount];
		if( entry->index <= 0 || g_engfuncs.pfnModelIndex( entry->name ) != entry->index )
			continue;

		ang = (float)i * 0.9f;
		rad = 72.0f + (float)( i % 5 ) * 24.0f;
		origin = base + Vector( cosf( ang ) * rad, sinf( ang ) * rad, 24.0f + (float)( i % 3 ) * 12.0f );

		UTIL_TraceHull( origin, origin, ignore_monsters, 1, pPlayer->edict(), &tr );
		if( tr.fStartSolid || tr.fAllSolid )
			continue;

		pProp = CPropSandbox::CreateProp( entry, origin, Vector( 0, 0, 0 ), playerIdx );
		if( pProp )
		{
			SBox_PushUndo( playerIdx, pProp );
			spawned++;
		}
	}

	SBox_Print( pPlayer->edict(), UTIL_VarArgs( "Stress: spawned %d props (max %d)\n", spawned, maxProps ));
}

static void SBox_UndoIndex( int playerIdx, edict_t *pNotify )
{
	CBaseEntity *pEntity;

	if( playerIdx <= 0 || playerIdx >= SBOX_MAX_PLAYERS )
		return;

	pEntity = SBox_PopUndo( playerIdx );
	if( !pEntity )
	{
		if( pNotify )
			SBox_Print( pNotify, "Undo: nothing to undo\n" );
		return;
	}

	if( !pEntity->pev || !pEntity->edict( ) || SBox_IsProtectedEntity( pEntity->edict( )))
	{
		if( pNotify )
			SBox_Print( pNotify, "Undo: object is no longer valid\n" );
		return;
	}

	if( !SBox_IsPropSandbox( pEntity ) && !SBox_IsNPCClass( STRING( pEntity->pev->classname )))
	{
		if( pNotify )
			SBox_Print( pNotify, "Undo: refusing to remove non-sandbox entity\n" );
		return;
	}

	UTIL_Remove( pEntity );
	if( pNotify )
		SBox_Print( pNotify, "Undo: removed last spawned object\n" );
}

static void SBox_Undo( CBasePlayer *pPlayer )
{
	if( !pPlayer )
		return;

	SBox_UndoIndex( SBox_PlayerIndex( pPlayer ), pPlayer->edict( ));
}

static int SBox_CleanupIndex( int playerIdx, edict_t *pNotify )
{
	EHANDLE props[SBOX_UNDO_MAX];
	int propCount = 0;
	int removed = 0;
	edict_t *pent = NULL;

	if( playerIdx <= 0 || playerIdx >= SBOX_MAX_PLAYERS )
		return 0;

	// collect this player's props first; Xash returns the world edict (not NULL) when done
	while(( pent = FIND_ENTITY_BY_STRING( pent, "classname", "prop_sandbox" )) != NULL )
	{
		CPropSandbox *pProp;
		if( FNullEnt( pent ) || pent == ENT( 0 ))
			break;
		if( SBox_IsProtectedEntity( pent ))
			continue;
		pProp = (CPropSandbox *)CBaseEntity::Instance( pent );
		if( !pProp || pProp->m_iOwnerIndex != playerIdx )
			continue;
		if( propCount >= SBOX_UNDO_MAX )
			break;
		props[propCount++] = pProp;
	}

	for( int i = 0; i < propCount; i++ )
	{
		CBaseEntity *pProp = props[i];
		if( pProp )
		{
			UTIL_Remove( pProp );
			removed++;
		}
	}

	// player-spawned NPCs belonging to this player
	for( int i = 1; i < gpGlobals->maxEntities; i++ )
	{
		edict_t *ent = INDEXENT( i );
		if( SBox_IsProtectedEntity( ent ))
			continue;
		if( !SBox_IsNPCClass( STRING( ent->v.classname )))
			continue;
		if( SBox_EdictIndex( ent->v.owner ) != playerIdx )
			continue;

		UTIL_Remove( CBaseEntity::Instance( ent ));
		removed++;
	}

	// sweep NPCs tracked in this player's undo ring too (AI may clear pev->owner)
	for( int i = 0; i < SBOX_UNDO_MAX; i++ )
	{
		CBaseEntity *pEntity = g_Undo[playerIdx][i];
		if( !pEntity || !pEntity->pev || !pEntity->edict( ))
			continue;
		if( SBox_IsProtectedEntity( pEntity->edict( )))
			continue;
		if( !SBox_IsNPCClass( STRING( pEntity->pev->classname )))
			continue;

		UTIL_Remove( pEntity );
		removed++;
	}

	g_iUndoHead[playerIdx] = g_iUndoCount[playerIdx] = 0;
	memset( g_Undo[playerIdx], 0, sizeof( g_Undo[playerIdx] ));

	if( pNotify )
		SBox_Print( pNotify, UTIL_VarArgs( "Cleanup: removed %d objects\n", removed ));

	return removed;
}

static void SBox_Cleanup( CBasePlayer *pPlayer )
{
	if( !pPlayer )
		return;

	SBox_CleanupIndex( SBox_PlayerIndex( pPlayer ), pPlayer->edict( ));
}

void SBox_OnClientDisconnect( edict_t *pEntity )
{
	int playerIdx = SBox_EdictIndex( pEntity );

	if( playerIdx <= 0 )
		return;

	g_iUndoHead[playerIdx] = g_iUndoCount[playerIdx] = 0;
	memset( g_Undo[playerIdx], 0, sizeof( g_Undo[playerIdx] ));
	g_flLastAction[playerIdx] = -1000.0f;

	// Release held props and detach ownership in one place (sandbox_prop.cpp).
	SBox_PropOnPlayerDisconnect( playerIdx );
	SBoxEvents_PlayerDisconnect( playerIdx );
}


// ------------------------------------------------------------------ diagnostics
static int SBox_CountAllNPCs( void )
{
	int count = 0;

	for( int i = 1; i < gpGlobals->maxEntities; i++ )
	{
		edict_t *pent = INDEXENT( i );
		if( FNullEnt( pent ) || pent->free )
			continue;
		if( FBitSet( pent->v.flags, FL_KILLME ))
			continue;
		if( SBox_IsNPCClass( STRING( pent->v.classname )))
			count++;
	}
	return count;
}

static int SBox_FreeEdicts( void )
{
	int used = g_engfuncs.pfnNumberOfEntities();
	int freeEdicts = gpGlobals->maxEntities - used;
	return freeEdicts > 0 ? freeEdicts : 0;
}

static float SBox_MinPropZ( void )
{
	float minZ = 0.0f;
	bool found = false;

	for( int i = 1; i < gpGlobals->maxEntities; i++ )
	{
		edict_t *pent = INDEXENT( i );
		if( FNullEnt( pent ) || pent->free || FBitSet( pent->v.flags, FL_KILLME ))
			continue;
		if( !SBox_IsPropSandbox( CBaseEntity::Instance( pent )))
			continue;
		if( !found || pent->v.origin.z < minZ )
		{
			minZ = pent->v.origin.z;
			found = true;
		}
	}
	return minZ;
}

static void SBox_PrintStats( const char *tag )
{
	int props = SBox_PropCountTotal( );
	int npcs = SBox_CountAllNPCs( );
	int bodies = Phys_GetBodyCount( );

	SBox_ConsolePrint( "[sbox] %s props=%d npcs=%d free_edicts=%d physics_bodies=%d phys_ms=%.2f prop_min_z=%.0f\n",
		tag, props, npcs, SBox_FreeEdicts( ), bodies, Phys_GetLastStepMs( ), SBox_MinPropZ( ));
}

static void SBox_ServerStatsCmd( void )
{
	SBox_PrintStats( "stats" );
}

static void SBox_SelfTestCmd( void );
static void SBox_StressServer( int requestedProps, int requestedNPCs );
static void SBox_RunTestMode( void );

void SBox_UpdateClientStats( void )
{
	if( sbox_test_mode.value >= 0.5f )
	{
		SBox_RunTestMode( );
		return;
	}

	static float nextUpdate = 0.0f;
	int props, npcs, bodies;
	bool anyClient = false;

	if( !gmsgSboxStats )
		return;
	if( gpGlobals->time < nextUpdate )
		return;
	nextUpdate = gpGlobals->time + 0.5f;

	for( int i = 1; i <= gpGlobals->maxClients; i++ )
	{
		edict_t *pent = INDEXENT( i );
		if( !FNullEnt( pent ) && !pent->free )
		{
			anyClient = true;
			break;
		}
	}

	if( !anyClient )
		return;

	props = SBox_PropCountTotal( );
	npcs = SBox_CountAllNPCs( );
	bodies = Phys_GetBodyCount( );

	if( props > 65535 ) props = 65535;
	if( npcs > 65535 ) npcs = 65535;
	if( bodies > 65535 ) bodies = 65535;

	// Metrics are cosmetic: unreliable, so a slow client never builds a
	// reliable backlog of stale stats.
	MESSAGE_BEGIN( MSG_BROADCAST, gmsgSboxStats, NULL );
		WRITE_SHORT( props );
		WRITE_SHORT( npcs );
		WRITE_SHORT( bodies );
		WRITE_FLOAT( Phys_GetLastStepMs( ));
	MESSAGE_END( );
}

static void SBox_SelfCheck( bool condition, const char *what, int &checks, int &failures )
{
	checks++;
	if( condition )
		return;

	failures++;
	SBox_ConsolePrint( "[sbox] selftest check failed: %s\n", what );
}

static void SBox_SelfTestCmd( void )
{
	const int count = 8;
	CPropSandbox *props[count];
	int checks = 0;
	int failures = 0;

	for( int i = 0; i < count; i++ )
		props[i] = NULL;

	SBox_PrintStats( "selftest-before" );

	// Missing skill.cfg leaves every sk_* cvar at zero: medkits heal 0,
	// weapons deal 0 damage and monsters spawn with 0 health.
	SBox_SelfCheck( gSkillData.healthkitCapacity > 0.0f, "skill.cfg loaded", checks, failures );

	if( g_iModelCount <= 0 )
	{
		SBox_ConsolePrint( "[sbox] selftest FAIL no precached prop models\n" );
		return;
	}

	// Start from a clean test slot even if a previous run was interrupted.
	SBox_CleanupIndex( SBOX_SELFTEST_OWNER, NULL );

	CBaseEntity *pStart = UTIL_FindEntityByClassname( NULL, "info_player_start" );
	Vector base = pStart ? pStart->pev->origin : Vector( 0, 0, 64 );
	base.z += 48.0f;

	for( int i = 0; i < count; i++ )
	{
		SBoxModel *entry = &g_Models[i % g_iModelCount];
		Vector origin = base + Vector( (float)( i % 4 ) * 40.0f, (float)( i / 4 ) * 40.0f, 16.0f );

		props[i] = CPropSandbox::CreateProp( entry, origin, Vector( 0, 0, 0 ), SBOX_SELFTEST_OWNER );
		SBox_SelfCheck( props[i] != NULL, "spawn prop", checks, failures );
		if( props[i] )
			SBox_PushUndo( SBOX_SELFTEST_OWNER, props[i] );
	}

	SBox_SelfCheck( SBox_PropCount( SBOX_SELFTEST_OWNER ) == count, "prop counter after spawn", checks, failures );

	CPropSandbox *pProp = props[0];
	SBox_SelfCheck( pProp && !SBox_PropIsFrozen( pProp ), "new prop is not frozen", checks, failures );

	if( pProp )
	{
		Vector startOrigin = pProp->pev->origin;
		SBox_PropOnPhysgunGrab( pProp, NULL );
		SBox_SelfCheck( pProp->m_bHeld, "physgun grabs prop", checks, failures );

		float target[3] = { startOrigin.x + 200.0f, startOrigin.y, startOrigin.z };
		SBox_PropOnPhysgunMove( pProp, NULL, target, 0.016f );
		SBox_SelfCheck( pProp->pev->velocity.Length( ) > 0.1f, "physgun moves prop", checks, failures );

		// Pull it clear of the other selftest props so contacts do not mask
		// the rotation test, then verify the spring actually moves the body.
		for( int i = 0; i < 30; i++ )
			Phys_Step( 1.0f / 60.0f );

		// With Jolt the spring moves the body inside Phys_Step. The GoldSrc
		// fallback is integrated by the engine between frames, so only assert
		// convergence when the physics backend owns the transform.
		if( Phys_IsEnabled( ))
		{
			SBox_SelfCheck( ( pProp->pev->origin - startOrigin ).Length( ) > 25.0f,
				"physgun spring pulls prop", checks, failures );
		}

		float oldYaw = pProp->pev->angles.y;
		SBox_PropOnPhysgunRotate( pProp, NULL, 0.0f, 45.0f );
		// A zero delta must not cancel the rotation requested above.
		SBox_PropOnPhysgunRotate( pProp, NULL, 0.0f, 0.0f );
		for( int i = 0; i < 6; i++ )
			Phys_Step( 1.0f / 60.0f );
		SBox_SelfCheck( fabs( pProp->pev->angles.y - oldYaw ) > 5.0f, "physgun rotates prop", checks, failures );

		// Continuous mouse movement: every frame adds a small target delta.
		float yawBefore = pProp->pev->angles.y;
		for( int i = 0; i < 8; i++ )
		{
			SBox_PropOnPhysgunRotate( pProp, NULL, 0.0f, 10.0f );
			Phys_Step( 1.0f / 60.0f );
		}
		SBox_SelfCheck( fabs( pProp->pev->angles.y - yawBefore ) > 20.0f, "physgun continuous rotation", checks, failures );

		SBox_PropOnPhysgunFreeze( pProp, NULL );
		Phys_Step( 1.0f / 60.0f );
		SBox_SelfCheck( SBox_PropIsFrozen( pProp ), "physgun freezes prop", checks, failures );
		SBox_SelfCheck( Phys_IsEnabled( ) ? Phys_PropIsStatic( pProp ) : ( pProp->pev->movetype == MOVETYPE_NONE ), "frozen prop is static", checks, failures );

		SBox_PropOnPhysgunGrab( pProp, NULL );
		SBox_SelfCheck( !SBox_PropIsFrozen( pProp ), "grab unfreezes prop", checks, failures );
		SBox_PropOnPhysgunRelease( pProp, NULL );
		SBox_SelfCheck( !pProp->m_bHeld, "physgun releases prop", checks, failures );
	}

	SBox_UndoIndex( SBOX_SELFTEST_OWNER, NULL );
	SBox_SelfCheck( SBox_PropCount( SBOX_SELFTEST_OWNER ) == count - 1, "undo removes one prop", checks, failures );

	SBox_CleanupIndex( SBOX_SELFTEST_OWNER, NULL );
	SBox_SelfCheck( SBox_PropCount( SBOX_SELFTEST_OWNER ) == 0, "cleanup removes test props", checks, failures );

	SBox_PrintStats( "selftest-after" );

	if( failures == 0 )
		SBox_ConsolePrint( "[sbox] selftest PASS checks=%d\n", checks );
	else
		SBox_ConsolePrint( "[sbox] selftest FAIL checks=%d failures=%d\n", checks, failures );
}

static float SBox_TraceFloorZ( const Vector &origin )
{
	TraceResult tr;
	Vector start = origin + Vector( 0, 0, 32 );
	Vector end = origin - Vector( 0, 0, 4096 );

	UTIL_TraceLine( start, end, ignore_monsters, NULL, &tr );

	if( tr.flFraction < 1.0f && !tr.fAllSolid && !tr.fStartSolid )
		return tr.vecEndPos.z;

	return origin.z;
}

// Lowest point of the rendered model (not Jolt's conservative AABB) after
// applying the entity transform. Used by sbox_modelcheck to distinguish a
// real visual gap from the AABB padding of a tilted body.
static float SBox_PropVisualBottom( CPropSandbox *pProp, const SBoxModelGeometry *geometry )
{
	const float d2r = 3.14159265f / 180.0f;
	float minZ;
	float sp, cp, sy, cy, sr, cr;
	float row0[3], row1[3], row2[3];

	if( !pProp || !pProp->pev || !geometry || !geometry->points || geometry->pointCount <= 0 )
		return pProp && pProp->pev ? pProp->pev->origin.z + pProp->pev->mins.z : 0.0f;

	sp = sinf( pProp->pev->angles.x * d2r );
	cp = cosf( pProp->pev->angles.x * d2r );
	sy = sinf( pProp->pev->angles.y * d2r );
	cy = cosf( pProp->pev->angles.y * d2r );
	sr = sinf( pProp->pev->angles.z * d2r );
	cr = cosf( pProp->pev->angles.z * d2r );

	// Same matrix as Matrix4x4_CreateFromEntity in the engine.
	row0[0] = cp * cy;
	row0[1] = sr * sp * cy - cr * sy;
	row0[2] = cr * sp * cy + sr * sy;
	row1[0] = cp * sy;
	row1[1] = sr * sp * sy + cr * cy;
	row1[2] = cr * sp * sy - sr * cy;
	row2[0] = -sp;
	row2[1] = sr * cp;
	row2[2] = cr * cp;

	minZ = 1.0e30f;

	for( int i = 0; i < geometry->pointCount; i++ )
	{
		const Vector &p = geometry->points[i];
		float z = pProp->pev->origin.z
			+ p.x * row0[2]
			+ p.y * row1[2]
			+ p.z * row2[2];

		if( z < minZ )
			minZ = z;
	}

	if( minZ > 1.0e29f )
		minZ = pProp->pev->origin.z + pProp->pev->mins.z;

	return minZ;
}
static void SBox_ModelCheckCmd( void )
{
	int total = 0;
	int ok = 0;
	int bad = 0;
	CBaseEntity *pStart;
	Vector base;
	float floorZ;

	if( g_iModelCount <= 0 )
	{
		SBox_ConsolePrint( "[phys] modelcheck: no precached prop models\n" );
		return;
	}

	pStart = UTIL_FindEntityByClassname( NULL, "info_player_start" );
	base = pStart ? pStart->pev->origin : Vector( 0, 0, 64 );
	floorZ = SBox_TraceFloorZ( base );

	SBox_CleanupIndex( SBOX_SELFTEST_OWNER, NULL );

	for( int i = 0; i < g_iModelCount; i++ )
	{
		SBoxModel *entry = &g_Models[i];
		Vector origin = base;
		CPropSandbox *pProp;
		float bottom, gap;
		bool verbose = sbox_physics_debug.value != 0.0f;

		origin.z = floorZ - entry->mins.z;

		pProp = CPropSandbox::CreateProp( entry, origin, Vector( 0, 0, 0 ), SBOX_SELFTEST_OWNER );
		total++;

		if( !pProp )
		{
			bad++;
			SBox_ConsolePrint( "[phys] modelcheck FAIL spawn %s\n", entry->name );
			continue;
		}

		for( int step = 0; step < 120; step++ )
			Phys_Step( 1.0f / 60.0f );

		{
			const SBoxModelGeometry *geometry =
				SBox_GetModelGeometry( entry->name, pProp->pev->body );
			float visualBottom = SBox_PropVisualBottom( pProp, geometry );
			float visualGap = visualBottom - floorZ;

			bottom = pProp->pev->origin.z + pProp->pev->mins.z;
			gap = bottom - floorZ;

			if( fabsf( visualGap ) <= 2.0f )
				ok++;
			else
				bad++;

			if( verbose || fabsf( visualGap ) > 2.0f )
			{
				float localFloor = SBox_TraceFloorZ( pProp->pev->origin );

				SBox_ConsolePrint(
					"[phys] modelcheck %-40s x=%.1f y=%.1f z=%.1f pitch=%.1f yaw=%.1f roll=%.1f localfloor=%.1f mins=%.1f modelmin=%.1f visualbottom=%.1f visualgap=%.1f aabbgap=%.1f sleeping=%d\n",
					entry->name, pProp->pev->origin.x, pProp->pev->origin.y,
					pProp->pev->origin.z, pProp->pev->angles.x, pProp->pev->angles.y,
					pProp->pev->angles.z, localFloor, pProp->pev->mins.z, entry->mins.z,
					visualBottom, visualGap, gap,
					Phys_PropIsSleeping( pProp ) ? 1 : 0 );
			}
		}

		UTIL_Remove( pProp );
	}

	SBox_CleanupIndex( SBOX_SELFTEST_OWNER, NULL );
	SBox_ConsolePrint( "[phys] modelcheck: models=%d ok=%d bad=%d floor=%.1f\n",
		total, ok, bad, floorZ );
}

static void SBox_StressServer( int requestedProps, int requestedNPCs )
{
	if( g_iModelCount <= 0 )
	{
		SBox_ConsolePrint( "[sbox] stress FAIL no precached prop models\n" );
		return;
	}

	if( requestedProps <= 0 ) requestedProps = 80;
	if( requestedNPCs <= 0 ) requestedNPCs = 15;

	int maxProps = (int)Q_max( 0.0f, sbox_maxprops.value );
	if( requestedProps > maxProps ) requestedProps = maxProps;
	if( requestedNPCs > 200 ) requestedNPCs = 200;

	SBox_CleanupIndex( SBOX_SELFTEST_OWNER, NULL );

	CBaseEntity *pStart = UTIL_FindEntityByClassname( NULL, "info_player_start" );
	Vector base = pStart ? pStart->pev->origin : Vector( 0, 0, 64 );
	base.z += 64.0f;

	int spawnedProps = 0;
	for( int i = 0; i < requestedProps; i++ )
	{
		SBoxModel *entry = &g_Models[( i * 13 ) % g_iModelCount];
		// 20 columns x 4 rows keeps all 80 props inside the narrow test
		// corridor with a generous gap between neighbours.
		int column = i % 20;
		int row = i / 20;
		Vector spot = base + Vector(
			32.0f + (float)column * 60.0f,
			(float)( row * 2 - 3 ) * 20.0f,
			0.0f );
		Vector origin = spot;

		// Rest each prop's bbox on the floor at its grid cell. Starting with
		// geometry inside the one-sided BSP mesh makes Jolt resolve the
		// overlap downward, straight through the map.
		origin.z = SBox_TraceFloorZ( spot ) + 16.0f;
		if( entry->mins.z < 0.0f )
			origin.z -= entry->mins.z;

		CPropSandbox *pProp = CPropSandbox::CreateProp( entry, origin, Vector( 0, 0, 0 ), SBOX_SELFTEST_OWNER );
		if( pProp )
		{
			SBox_PushUndo( SBOX_SELFTEST_OWNER, pProp );
			spawnedProps++;
		}
	}

	int spawnedNPCs = 0;
	SBox_EnsureMonstersAllowed( );
	for( int i = 0; i < requestedNPCs; i++ )
	{
		Vector origin = base + Vector(
			112.0f + (float)( i % 5 ) * 48.0f,
			(float)( i / 5 ) * 48.0f,
			8.0f );

		CBaseEntity *pNPC = CBaseEntity::Create( g_NPCs[i % SBOX_NPC_COUNT].classname, origin, Vector( 0, 0, 0 ), NULL );
		if( pNPC )
			spawnedNPCs++;
	}

	SBox_ConsolePrint( "[sbox] stress props=%d/%d npcs=%d/%d\n",
		spawnedProps, requestedProps, spawnedNPCs, requestedNPCs );
	SBox_PrintStats( "stress" );
}

static void SBox_RunTestMode( void )
{
	static int phase = 0;

	if( phase >= 2 || gpGlobals->time <= 0.0f )
		return;

	if( phase == 0 )
	{
		phase = 1;
		SBox_ConsolePrint( "[sbox] test mode start (selftest + stress)\n" );
		SBox_SelfTestCmd( );
		SBox_StressServer( (int)Q_max( 0.0f, sbox_maxprops.value ), (int)Q_max( 0.0f, sbox_maxnpcs.value ));
		// Give Jolt one second to settle the stress props before metrics.
		for( int i = 0; i < 120; i++ )
			Phys_Step( 1.0f / 60.0f );
		return;
	}

	// Let Phys_Step advance the stress bodies once before collecting metrics.
	phase = 2;
	SBox_PrintStats( "test-final" );
	SBox_ConsolePrint( "[sbox] test mode done\n" );
	SERVER_COMMAND( "quit\n" );
}

static void SBox_ServerStressCmd( void )
{
	int props = ( CMD_ARGC( ) > 1 ) ? atoi( CMD_ARGV( 1 )) : 80;
	int npcs = ( CMD_ARGC( ) > 2 ) ? atoi( CMD_ARGV( 2 )) : 15;
	SBox_StressServer( props, npcs );
}

// ------------------------------------------------------------------ entry points
void SBox_RegisterCVars( void )
{
	CVAR_REGISTER( &sbox_debug );
	CVAR_REGISTER( &sbox_physics );
	CVAR_REGISTER( &sbox_physics_debug );
	CVAR_REGISTER( &sbox_test_mode );
	CVAR_REGISTER( &sbox_maxprops );
	CVAR_REGISTER( &sbox_maxnpcs );
	CVAR_REGISTER( &sbox_spawndelay );
	CVAR_REGISTER( &sbox_precache_limit );
	SBox_Lua_RegisterCVars( );

	// Headless CI hook: run selftest + stress once after map load.
	if( getenv( "SBOX_TEST_MODE" ))
		sbox_test_mode.value = 1.0f;
}

void SBox_RegisterServerCommands( void )
{
	if( !g_engfuncs.pfnAddServerCommand )
		return;

	g_engfuncs.pfnAddServerCommand( "sbox_stats", SBox_ServerStatsCmd );
	g_engfuncs.pfnAddServerCommand( "sbox_selftest", SBox_SelfTestCmd );
	g_engfuncs.pfnAddServerCommand( "sbox_stress", SBox_ServerStressCmd );
	g_engfuncs.pfnAddServerCommand( "sbox_modelcheck", SBox_ModelCheckCmd );
	SBox_Lua_RegisterCommands( );
}

bool SBox_HandleClientCommand( edict_t *pEntity, const char *pcmd )
{
	CBasePlayer *pPlayer;

	if( !pEntity || !pcmd )
		return false;

	pPlayer = (CBasePlayer *)CBaseEntity::Instance( pEntity );
	if( !pPlayer )
		return false;

	if( !stricmp( pcmd, "gmod_spawn" ))
	{
		if( CMD_ARGC( ) > 1 )
			SBox_SpawnProp( pPlayer, CMD_ARGV( 1 ));
		return true;
	}
	if( !stricmp( pcmd, "gmod_spawn_npc" ))
	{
		if( CMD_ARGC( ) > 1 )
			SBox_SpawnNPC( pPlayer, CMD_ARGV( 1 ));
		return true;
	}
	if( !stricmp( pcmd, "gmod_give" ))
	{
		if( CMD_ARGC( ) > 1 )
			SBox_Give( pPlayer, CMD_ARGV( 1 ));
		return true;
	}
	if( !stricmp( pcmd, "gmod_undo" ))
	{
		SBox_Undo( pPlayer );
		return true;
	}
	if( !stricmp( pcmd, "gmod_stress" ))
	{
		// Dev-only: never expose the stress spawner in normal play.
		if( sbox_debug.value < 1.0f )
		{
			SBox_Warn( pEntity, "gmod_stress: dev command (set sbox_debug 1)\n" );
			return true;
		}

		int count = ( CMD_ARGC( ) > 1 ) ? atoi( CMD_ARGV( 1 )) : 50;
		SBox_Stress( pPlayer, count );
		return true;
	}
	if( !stricmp( pcmd, "gmod_cleanup" ))
	{
		SBox_Cleanup( pPlayer );
		return true;
	}
	if( !stricmp( pcmd, "physgun_dist" ))
	{
		if( CMD_ARGC( ) > 1 && pPlayer->m_pActiveItem && pPlayer->m_pActiveItem->m_iId == WEAPON_PHYSGUN )
			((CPhysgun *)pPlayer->m_pActiveItem)->AdjustDistance( atoi( CMD_ARGV( 1 )));
		return true;
	}

	return false;
}
