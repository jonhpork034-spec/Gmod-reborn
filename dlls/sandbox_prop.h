// Sandbox prop entity and its physgun hooks.
//
// CPropSandbox is deliberately isolated from the spawn/undo manager
// (sandbox_system.cpp) and from the concrete physics backend. Lifecycle
// notifications go through sandbox_events.h.

#pragma once

#include "cbase.h"

#define SBOX_MAX_PLAYERS 33

struct PhysBody;

struct SBoxModel
{
	char	name[64];
	int	index;
	Vector	mins;
	Vector	maxs;
};

class CPropSandbox : public CBaseAnimating
{
public:
	void Spawn( void );
	void Precache( void ) {}
	void Think( void );
	void Killed( entvars_t *pevAttacker, int iGib );
	void UpdateOnRemove( void );
	void TraceAttack( entvars_t *pevAttacker, float flDamage, Vector vecDir, TraceResult *ptr, int bitsDamageType );
	int TakeDamage( entvars_t *pevInflictor, entvars_t *pevAttacker, float flDamage, int bitsDamageType );

	// Physgun hooks (Stage 2: replace internals with Jolt Physics).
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

// Type-safe helpers used by the spawn manager, physgun and physics world.
bool SBox_IsPropSandbox( CBaseEntity *pEntity );
bool SBox_PropIsFrozen( CBaseEntity *pEntity );
void SBox_PropOnPhysgunGrab( CBaseEntity *pEntity, CBasePlayer *pPlayer );
void SBox_PropOnPhysgunMove( CBaseEntity *pEntity, CBasePlayer *pPlayer, const float *vecTarget, float flDeltaTime );
void SBox_PropOnPhysgunRotate( CBaseEntity *pEntity, CBasePlayer *pPlayer, float flPitchDelta, float flYawDelta );
void SBox_PropOnPhysgunRelease( CBaseEntity *pEntity, CBasePlayer *pPlayer );
void SBox_PropOnPhysgunFreeze( CBaseEntity *pEntity, CBasePlayer *pPlayer );

// Physics-body accessors live with the entity; physics_world only needs
// this header (never sandbox_system.cpp).
PhysBody *SBox_GetPropBody( CPropSandbox *pProp );
void SBox_SetPropBody( CPropSandbox *pProp, PhysBody *pBody );

// Per-player and global counters.
int SBox_PropCount( int playerIdx );
int SBox_PropCountTotal( void );
void SBox_PropResetCounts( void );

// Release/detach props owned or held by a disconnecting player slot.
void SBox_PropOnPlayerDisconnect( int playerIdx );
