#pragma once

struct edict_s;
class CBaseEntity;
class CBasePlayer;

// Sandbox spawn/undo subsystem (server side).
void SBox_RegisterCVars( void );
void SBox_WorldPrecache( void );
bool SBox_HandleClientCommand( struct edict_s *pEntity, const char *pcmd );
void SBox_OnClientDisconnect( struct edict_s *pEntity );

// Physgun <-> prop_sandbox interface (Stage 2: Jolt Physics hooks).
bool SBox_IsPropSandbox( CBaseEntity *pEntity );
bool SBox_PropIsFrozen( CBaseEntity *pEntity );
void SBox_PropOnPhysgunGrab( CBaseEntity *pEntity, CBasePlayer *pPlayer );
void SBox_PropOnPhysgunMove( CBaseEntity *pEntity, CBasePlayer *pPlayer, const float *vecTarget, float flDeltaTime );
void SBox_PropOnPhysgunRotate( CBaseEntity *pEntity, CBasePlayer *pPlayer, float flPitchDelta, float flYawDelta );
void SBox_PropOnPhysgunRelease( CBaseEntity *pEntity, CBasePlayer *pPlayer );
void SBox_PropOnPhysgunFreeze( CBaseEntity *pEntity, CBasePlayer *pPlayer );
