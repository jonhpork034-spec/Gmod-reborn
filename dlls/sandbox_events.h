// Decoupled sandbox events.
//
// physics_world, HUD/debug consumers and other subsystems subscribe here
// instead of including sandbox_system.cpp internals. This keeps the prop
// lifecycle and player-disconnect paths independent from the spawn/undo
// manager.

#pragma once

class CPropSandbox;
class CBasePlayer;

class ISandboxEventListener
{
public:
	virtual ~ISandboxEventListener() {}

	// A sandbox prop is being removed (UTIL_Remove / Killed / map change).
	virtual void OnPropRemoved( CPropSandbox *pProp, int ownerIndex )
	{
		(void)pProp;
		(void)ownerIndex;
	}

	// Prop freeze state changed (true = frozen, false = unfrozen/grabbed).
	virtual void OnPropFrozen( CPropSandbox *pProp, bool frozen, CBasePlayer *pPlayer )
	{
		(void)pProp;
		(void)frozen;
		(void)pPlayer;
	}

	// A player slot is going away; ownerIndex is 1..SBOX_MAX_PLAYERS-1.
	virtual void OnPlayerDisconnect( int playerIndex )
	{
		(void)playerIndex;
	}
};

void SBoxEvents_Init( void );
void SBoxEvents_Shutdown( void );
void SBoxEvents_Register( ISandboxEventListener *pListener );
void SBoxEvents_Unregister( ISandboxEventListener *pListener );

void SBoxEvents_PropRemoved( CPropSandbox *pProp, int ownerIndex );
void SBoxEvents_PropFrozen( CPropSandbox *pProp, bool frozen, CBasePlayer *pPlayer );
void SBoxEvents_PlayerDisconnect( int playerIndex );
