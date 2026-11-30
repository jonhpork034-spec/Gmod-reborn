#pragma once

struct edict_s;
class CBaseEntity;
class CBasePlayer;

// Sandbox spawn/undo subsystem (server side).
void SBox_RegisterCVars( void );
void SBox_RegisterServerCommands( void );
void SBox_WorldPrecache( void );
bool SBox_HandleClientCommand( struct edict_s *pEntity, const char *pcmd );
void SBox_OnClientDisconnect( struct edict_s *pEntity );
void SBox_UpdateClientStats( void );

// Physgun <-> prop_sandbox interface lives in sandbox_prop.h so consumers
// (physgun controller, physics world) do not include this manager.
