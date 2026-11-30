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
#include "physics_world.h"
#include <math.h>

// ------------------------------------------------------------------ tunables
#define SBOX_MAX_SPAWN      160
#define SBOX_UNDO_MAX       128
#define SBOX_EDICT_RESERVE  64
#define SBOX_MAX_PLAYERS    33

cvar_t sbox_maxprops        = { "sbox_maxprops",        "80",   FCVAR_ARCHIVE };
cvar_t sbox_maxnpcs         = { "sbox_maxnpcs",         "15",   FCVAR_ARCHIVE };
cvar_t sbox_spawndelay      = { "sbox_spawndelay",      "0.15", FCVAR_ARCHIVE };
cvar_t sbox_precache_limit  = { "sbox_precache_limit",  "120",  FCVAR_ARCHIVE };

struct SBoxModel
{
	char	name[64];
	int	index;
	Vector	mins;
	Vector	maxs;
};

static SBoxModel	g_Models[SBOX_MAX_SPAWN];
static int		g_iModelCount = 0;

static EHANDLE		g_Undo[SBOX_MAX_PLAYERS][SBOX_UNDO_MAX];
static int		g_iUndoHead[SBOX_MAX_PLAYERS];
static int		g_iUndoCount[SBOX_MAX_PLAYERS];
static int		g_iPropCount[SBOX_MAX_PLAYERS];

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

	if( !pPlayer || !pPlayer->IsAlive( ))
		return false;

	UTIL_MakeVectors( pPlayer->pev->v_angle );
	vecSrc = pPlayer->GetGunPosition( ) + gpGlobals->v_forward * 64.0f;
	vecFloor = vecSrc - Vector( 0, 0, 128 );

	UTIL_TraceHull( vecSrc, vecFloor, ignore_monsters, 1, pPlayer->edict(), &tr );

	if( tr.fStartSolid )
	{
		vecSrc.z += 24.0f;
		vecFloor = vecSrc - Vector( 0, 0, 128 );
		UTIL_TraceHull( vecSrc, vecFloor, ignore_monsters, 1, pPlayer->edict(), &tr );

		if( tr.fStartSolid )
			return false;
	}

	if( tr.flFraction < 1.0f )
		out = tr.vecEndPos + Vector( 0, 0, 1 );
	else
		out = vecSrc;

	if( fabs( out.x ) > limit || fabs( out.y ) > limit || out.z < -4096.0f || out.z > 8192.0f )
		return false;

	// final bbox check against the world/other entities
	UTIL_TraceHull( out, out, ignore_monsters, 1, pPlayer->edict(), &tr );
	if( tr.fStartSolid || tr.fAllSolid )
		return false;

	return true;
}

// ------------------------------------------------------------------ precache
static void SBox_ReadModelBounds( SBoxModel *entry )
{
	int len = 0;
	byte *data = (byte *)g_engfuncs.pfnLoadFileForMe( entry->name, &len );

	entry->mins = Vector( -16, -16, 0 );
	entry->maxs = Vector( 16, 16, 32 );

	if( !data )
		return;

	if( len >= 136 && memcmp( data, "IDST", 4 ) == 0 )
	{
		int version;
		float mn[3], mx[3];

		memcpy( &version, data + 4, sizeof( version ));
		if( version == 10 )
		{
			memcpy( mn, data + 88, sizeof( mn ));
			memcpy( mx, data + 100, sizeof( mx ));

			// some compilers leave min/max zero; fall back to bbmin/bbmax
			if( !( mn[0] < mx[0] && mn[1] < mx[1] && mn[2] < mx[2] ))
			{
				memcpy( mn, data + 112, sizeof( mn ));
				memcpy( mx, data + 124, sizeof( mx ));
			}

			if( mn[0] < mx[0] && mn[1] < mx[1] && mn[2] < mx[2] )
			{
				for( int i = 0; i < 3; i++ )
				{
					if( mn[i] < -64.0f ) mn[i] = -64.0f;
					if( mx[i] >  64.0f ) mx[i] =  64.0f;
				}
				entry->mins = Vector( mn[0], mn[1], mn[2] );
				entry->maxs = Vector( mx[0], mx[1], mx[2] );
			}
		}
	}

	g_engfuncs.pfnFreeFile( data );
}

static void SBox_PrecacheList( void )
{
	int len = 0;
	byte *data = (byte *)g_engfuncs.pfnLoadFileForMe( "spawnlist.txt", &len );
	int limit;

	g_iModelCount = 0;

	if( !data )
	{
		ALERT( at_console, "[sbox] spawnlist.txt not found, spawn menu will be empty\n" );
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
						strncpy( entry->name, model, sizeof( entry->name ) - 1 );
						entry->name[sizeof( entry->name ) - 1] = 0;
						entry->index = verified;
						SBox_ReadModelBounds( entry );
						g_iModelCount++;
					}
					else
					{
						ALERT( at_console, "[sbox] skipping %s: precache failed\n", model );
					}
				}
			}
		}

		while( i < len && ( data[i] == '\n' || data[i] == '\r' ))
			i++;
	}

	g_engfuncs.pfnFreeFile( data );

	ALERT( at_console, "[sbox] precached %d prop models (limit %d)\n", g_iModelCount, limit );
}

void SBox_WorldPrecache( void )
{
	memset( g_iPropCount, 0, sizeof( g_iPropCount ));
	memset( g_iUndoHead, 0, sizeof( g_iUndoHead ));
	memset( g_iUndoCount, 0, sizeof( g_iUndoCount ));
	memset( g_Undo, 0, sizeof( g_Undo ));
	for( int i = 0; i < SBOX_MAX_PLAYERS; i++ )
		g_flLastAction[i] = -1000.0f;

	SBox_PrecacheList( );

	for( int i = 0; i < SBOX_NPC_COUNT; i++ )
		UTIL_PrecacheOther( g_NPCs[i].classname );
}

// ------------------------------------------------------------------ prop entity
class CPropSandbox : public CBaseAnimating
{
public:
	void Spawn( void );
	void Precache( void ) {}
	void Think( void );
	void Killed( entvars_t *pevAttacker, int iGib );
	void UpdateOnRemove( void );
	int TakeDamage( entvars_t *pevInflictor, entvars_t *pevAttacker, float flDamage, int bitsDamageType );

	// Physgun hooks (Stage 2: replace internals with Jolt Physics)
	void OnPhysgunGrab( CBasePlayer *pPlayer );
	void OnPhysgunMove( CBasePlayer *pPlayer, const Vector &vecTarget, float flDeltaTime );
	void OnPhysgunRotate( CBasePlayer *pPlayer, float flPitchDelta, float flYawDelta );
	void OnPhysgunRelease( CBasePlayer *pPlayer );
	void OnPhysgunFreeze( CBasePlayer *pPlayer );

	static CPropSandbox *CreateProp( const SBoxModel *model, const Vector &origin, const Vector &angles, int ownerIndex );

	string_t	m_iszModel;
	Vector		m_vecMins;
	Vector		m_vecMaxs;
	bool		m_bCounted;
	int		m_iOwnerIndex;
	int		m_iHolderIndex;
	bool		m_bFrozen;
	bool		m_bHeld;
	PhysBody	*m_pPhysBody;
};

LINK_ENTITY_TO_CLASS( prop_sandbox, CPropSandbox )

CPropSandbox *CPropSandbox::CreateProp( const SBoxModel *model, const Vector &origin, const Vector &angles, int ownerIndex )
{
	edict_t *pent;
	CPropSandbox *pProp;

	if( !model )
		return NULL;

	pent = CREATE_NAMED_ENTITY( MAKE_STRING( "prop_sandbox" ));
	if( FNullEnt( pent ))
		return NULL;

	pProp = (CPropSandbox *)GET_PRIVATE( pent );
	if( !pProp )
		return NULL;

	pProp->m_iszModel = ALLOC_STRING( model->name );
	pProp->m_vecMins = model->mins;
	pProp->m_vecMaxs = model->maxs;
	pProp->m_bCounted = false;
	pProp->m_iOwnerIndex = ownerIndex;
	pProp->m_iHolderIndex = 0;
	pProp->m_bFrozen = false;
	pProp->m_bHeld = false;
	pProp->m_pPhysBody = NULL;
	// Keep pev->owner NULL so traces (physgun/bullets) and player collisions hit this prop.
	pProp->pev->owner = NULL;
	pProp->pev->origin = origin;
	pProp->pev->angles = angles;

	DispatchSpawn( pent );
	return pProp;
}

void CPropSandbox::Spawn( void )
{
	pev->solid = SOLID_BBOX;
	pev->movetype = MOVETYPE_TOSS;
	pev->takedamage = DAMAGE_YES;
	pev->health = 35;
	pev->gravity = 1.0f;
	pev->friction = 0.8f;
	pev->dmgtime = 0;

	SET_MODEL( ENT( pev ), STRING( m_iszModel ));
	UTIL_SetSize( pev, m_vecMins, m_vecMaxs );
	UTIL_SetOrigin( pev, pev->origin );

	m_pPhysBody = Phys_CreatePropBody( this );

	SetThink( &CPropSandbox::Think );
	pev->nextthink = gpGlobals->time + 0.5f;

	if( !m_bCounted && m_iOwnerIndex > 0 && m_iOwnerIndex < SBOX_MAX_PLAYERS )
	{
		m_bCounted = true;
		g_iPropCount[m_iOwnerIndex]++;
	}
}

void CPropSandbox::Think( void )
{
	if( !m_bHeld && !m_bFrozen )
	{
		Vector vel = pev->velocity;
		float speed = vel.Length( );

		if( speed > 1000.0f )
			pev->velocity = vel * ( 1000.0f / speed );

		if( pev->avelocity.x >  360.0f ) pev->avelocity.x =  360.0f;
		if( pev->avelocity.x < -360.0f ) pev->avelocity.x = -360.0f;
		if( pev->avelocity.y >  360.0f ) pev->avelocity.y =  360.0f;
		if( pev->avelocity.y < -360.0f ) pev->avelocity.y = -360.0f;
		if( pev->avelocity.z >  360.0f ) pev->avelocity.z =  360.0f;
		if( pev->avelocity.z < -360.0f ) pev->avelocity.z = -360.0f;
	}

	if( pev->origin.z < -4096.0f || pev->origin.z > 16384.0f ||
	    fabs( pev->origin.x ) > 20000.0f || fabs( pev->origin.y ) > 20000.0f )
	{
		UTIL_Remove( this );
		return;
	}

	pev->nextthink = gpGlobals->time + 0.5f;
}

void CPropSandbox::Killed( entvars_t *pevAttacker, int iGib )
{
	UTIL_Remove( this );
}

void CPropSandbox::UpdateOnRemove( void )
{
	if( m_bCounted )
	{
		m_bCounted = false;
		if( m_iOwnerIndex > 0 && m_iOwnerIndex < SBOX_MAX_PLAYERS && g_iPropCount[m_iOwnerIndex] > 0 )
			g_iPropCount[m_iOwnerIndex]--;
	}

	Phys_BreakConstraints( this );
	Phys_DestroyPropBody( this );
	m_iHolderIndex = 0;
	m_bHeld = false;

	CBaseEntity::UpdateOnRemove( );
}

int CPropSandbox::TakeDamage( entvars_t *pevInflictor, entvars_t *pevAttacker, float flDamage, int bitsDamageType )
{
	if( flDamage <= 0.0f || !pev->takedamage )
		return 0;

	if( flDamage > 1000.0f )
		flDamage = 1000.0f;

	pev->health -= flDamage;
	if( pev->health <= 0.0f )
		Killed( pevAttacker, 0 );

	return 1;
}

void CPropSandbox::OnPhysgunGrab( CBasePlayer *pPlayer )
{
	m_bFrozen = false;
	m_bHeld = true;
	m_iHolderIndex = pPlayer ? ENTINDEX( pPlayer->edict() ) : 0;
	if( m_iHolderIndex < 0 || m_iHolderIndex >= SBOX_MAX_PLAYERS )
		m_iHolderIndex = 0;
	pev->movetype = MOVETYPE_FLY;
	pev->gravity = 0.0f;
	pev->avelocity = g_vecZero;
	pev->flags &= ~FL_ONGROUND;

	ALERT( at_console, "[physgun] grabbed %s (player %d)\n", STRING( pev->classname ), m_iHolderIndex );
}

void CPropSandbox::OnPhysgunMove( CBasePlayer *pPlayer, const Vector &vecTarget, float flDeltaTime )
{
	Vector vecDelta = vecTarget - pev->origin;
	float dist = vecDelta.Length( );

	if( dist < 0.5f )
	{
		pev->velocity = g_vecZero;
		return;
	}

	Vector vel = vecDelta * 12.0f;
	float speed = vel.Length( );
	if( speed > 2000.0f )
		vel = vel * ( 2000.0f / speed );

	pev->velocity = vel;
	pev->flags &= ~FL_ONGROUND;
}

void CPropSandbox::OnPhysgunRotate( CBasePlayer *pPlayer, float flPitchDelta, float flYawDelta )
{
	pev->angles.x = UTIL_AngleMod( pev->angles.x + flPitchDelta );
	pev->angles.y = UTIL_AngleMod( pev->angles.y + flYawDelta );
}

void CPropSandbox::OnPhysgunRelease( CBasePlayer *pPlayer )
{
	bool wasHeld = m_bHeld;
	m_bHeld = false;
	m_iHolderIndex = 0;
	if( !m_bFrozen )
	{
		pev->movetype = MOVETYPE_TOSS;
		pev->gravity = 1.0f;
		float speed = pev->velocity.Length( );
		if( speed > 1000.0f )
			pev->velocity = pev->velocity * ( 1000.0f / speed );
	}
	if( wasHeld )
		ALERT( at_console, "[physgun] released %s\n", STRING( pev->classname ));
}

void CPropSandbox::OnPhysgunFreeze( CBasePlayer *pPlayer )
{
	bool wasHeld = m_bHeld;
	m_bHeld = false;
	m_iHolderIndex = 0;
	m_bFrozen = true;
	pev->movetype = MOVETYPE_NONE;
	pev->velocity = g_vecZero;
	pev->avelocity = g_vecZero;
	pev->gravity = 0.0f;
	if( wasHeld )
		ALERT( at_console, "[physgun] froze %s\n", STRING( pev->classname ));
}

bool SBox_IsPropSandbox( CBaseEntity *pEntity )
{
	return pEntity && FClassnameIs( pEntity->pev, "prop_sandbox" );
}

bool SBox_PropIsFrozen( CBaseEntity *pEntity )
{
	if( !SBox_IsPropSandbox( pEntity ))
		return false;
	return ((CPropSandbox *)pEntity)->m_bFrozen;
}

void SBox_PropOnPhysgunGrab( CBaseEntity *pEntity, CBasePlayer *pPlayer )
{
	if( SBox_IsPropSandbox( pEntity ))
		((CPropSandbox *)pEntity)->OnPhysgunGrab( pPlayer );
}

void SBox_PropOnPhysgunMove( CBaseEntity *pEntity, CBasePlayer *pPlayer, const float *vecTarget, float flDeltaTime )
{
	if( SBox_IsPropSandbox( pEntity ) && vecTarget )
		((CPropSandbox *)pEntity)->OnPhysgunMove( pPlayer, Vector( vecTarget[0], vecTarget[1], vecTarget[2] ), flDeltaTime );
}

void SBox_PropOnPhysgunRotate( CBaseEntity *pEntity, CBasePlayer *pPlayer, float flPitchDelta, float flYawDelta )
{
	if( SBox_IsPropSandbox( pEntity ))
		((CPropSandbox *)pEntity)->OnPhysgunRotate( pPlayer, flPitchDelta, flYawDelta );
}

void SBox_PropOnPhysgunRelease( CBaseEntity *pEntity, CBasePlayer *pPlayer )
{
	if( SBox_IsPropSandbox( pEntity ))
		((CPropSandbox *)pEntity)->OnPhysgunRelease( pPlayer );
}

void SBox_PropOnPhysgunFreeze( CBaseEntity *pEntity, CBasePlayer *pPlayer )
{
	if( SBox_IsPropSandbox( pEntity ))
		((CPropSandbox *)pEntity)->OnPhysgunFreeze( pPlayer );
}

// --- physics_world accessors (class is private to this translation unit) ---
PhysBody *SBox_GetPropBody( CPropSandbox *pProp )
{
	return pProp ? pProp->m_pPhysBody : NULL;
}

void SBox_SetPropBody( CPropSandbox *pProp, PhysBody *pBody )
{
	if( pProp )
		pProp->m_pPhysBody = pBody;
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

	if( g_iPropCount[playerIdx] >= (int)Q_max( 0.0f, sbox_maxprops.value ))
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
	pProp = CPropSandbox::CreateProp( entry, origin, angles, playerIdx );
	if( !pProp )
	{
		SBox_Warn( pPlayer->edict(), "Spawn: failed to create prop\n" );
		return;
	}

	SBox_PushUndo( playerIdx, pProp );
	SBox_Print( pPlayer->edict(), UTIL_VarArgs( "Spawned %s\n", entry->name ));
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

		if( g_iPropCount[playerIdx] >= maxProps )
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

static void SBox_Undo( CBasePlayer *pPlayer )
{
	CBaseEntity *pEntity;
	int playerIdx;

	if( !pPlayer )
		return;

	playerIdx = SBox_PlayerIndex( pPlayer );
	if( playerIdx <= 0 )
		return;

	pEntity = SBox_PopUndo( playerIdx );
	if( !pEntity )
	{
		SBox_Print( pPlayer->edict(), "Undo: nothing to undo\n" );
		return;
	}

	if( !pEntity->pev || !pEntity->edict( ) || SBox_IsProtectedEntity( pEntity->edict( )))
	{
		SBox_Print( pPlayer->edict(), "Undo: object is no longer valid\n" );
		return;
	}

	if( !SBox_IsPropSandbox( pEntity ) && !SBox_IsNPCClass( STRING( pEntity->pev->classname )))
	{
		SBox_Print( pPlayer->edict(), "Undo: refusing to remove non-sandbox entity\n" );
		return;
	}

	UTIL_Remove( pEntity );
	SBox_Print( pPlayer->edict(), "Undo: removed last spawned object\n" );
}

static void SBox_Cleanup( CBasePlayer *pPlayer )
{
	EHANDLE props[SBOX_UNDO_MAX];
	int propCount = 0;
	int removed = 0;
	int playerIdx;
	edict_t *pent = NULL;

	if( !pPlayer )
		return;

	playerIdx = SBox_PlayerIndex( pPlayer );
	if( playerIdx <= 0 )
		return;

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
		if( ent->v.owner != pPlayer->edict() )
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

	SBox_Print( pPlayer->edict(), UTIL_VarArgs( "Cleanup: removed %d objects\n", removed ));
}

void SBox_OnClientDisconnect( edict_t *pEntity )
{
	int playerIdx = SBox_EdictIndex( pEntity );
	edict_t *pent = NULL;

	if( playerIdx <= 0 )
		return;

	g_iUndoHead[playerIdx] = g_iUndoCount[playerIdx] = 0;
	memset( g_Undo[playerIdx], 0, sizeof( g_Undo[playerIdx] ));
	g_iPropCount[playerIdx] = 0;
	g_flLastAction[playerIdx] = -1000.0f;

	// Detach ownership on remaining props so a future player in this slot starts at 0.
	while(( pent = FIND_ENTITY_BY_STRING( pent, "classname", "prop_sandbox" )) != NULL )
	{
		CPropSandbox *pProp;
		if( FNullEnt( pent ) || pent == ENT( 0 ))
			break;
		if( SBox_IsProtectedEntity( pent ))
			continue;
		pProp = (CPropSandbox *)CBaseEntity::Instance( pent );
		if( !pProp )
			continue;

		// The player cannot keep holding a prop after leaving the server.
		if( pProp->m_bHeld && pProp->m_iHolderIndex == playerIdx )
			pProp->OnPhysgunRelease( NULL );

		if( pProp->m_iOwnerIndex == playerIdx )
		{
			pProp->m_iOwnerIndex = 0;
			pProp->m_bCounted = false;
		}
	}
}

// ------------------------------------------------------------------ entry points
void SBox_RegisterCVars( void )
{
	CVAR_REGISTER( &sbox_maxprops );
	CVAR_REGISTER( &sbox_maxnpcs );
	CVAR_REGISTER( &sbox_spawndelay );
	CVAR_REGISTER( &sbox_precache_limit );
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
