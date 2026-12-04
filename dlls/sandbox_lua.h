// LuaJIT scripting for the Sandbox server.
//
// The Lua state owns no raw pointers to engine entities or Jolt bodies: every
// script-visible entity is a (entindex, serialnumber) handle that is validated
// again on each call. Dangerous libraries (ffi, io, debug, os.* file/process
// functions, package.loadlib) are disabled while the state is created.
//
// This header deliberately does not include sol2 or lua headers: the Lua
// runtime is an implementation detail of dlls/lua/ and unrelated translation
// units must not re-parse the sol2 headers.

#pragma once

class CBasePlayer;
struct edict_s;

// Registration is called once from GameDLLInit.
void SBox_Lua_RegisterCVars( void );
void SBox_Lua_RegisterCommands( void );

// Map lifecycle. Start also implements hot-reload by replacing the whole
// sol::state and rerunning lua/autorun/*.lua.
void SBox_Lua_Start( void );
void SBox_Lua_Shutdown( void );
void SBox_Lua_Reload( void );

// Server frame and player hooks.
void SBox_Lua_Think( void );
void SBox_Lua_PlayerInitialSpawn( CBasePlayer *pPlayer );
void SBox_Lua_PlayerSpawn( CBasePlayer *pPlayer );
void SBox_Lua_PlayerDisconnected( CBasePlayer *pPlayer );

// Fired before an edict is actually removed (UTIL_Remove / REMOVE_ENTITY).
void SBox_Lua_EntityRemoved( struct edict_s *pEdict );

bool SBox_Lua_IsActive( void );
