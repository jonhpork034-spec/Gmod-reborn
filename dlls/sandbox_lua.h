// LuaJIT scripting for the Sandbox server.
//
// The Lua state owns no raw pointers to engine entities or Jolt bodies: every
// script-visible entity is a (entindex, serialnumber) handle that is validated
// again on each call. Dangerous libraries (ffi, io, debug, os.* file/process
// functions, package.loadlib) are disabled while the state is created.

#pragma once

class CBasePlayer;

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

bool SBox_Lua_IsActive( void );
