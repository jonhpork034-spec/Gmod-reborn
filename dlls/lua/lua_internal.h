// Internal shared declarations for the Sandbox Lua runtime.
//
// This is the only header in the Lua module that knows about sol2. Public
// engine headers (sandbox_lua.h) stay sol-free so unrelated translation units
// do not pay the sol2 parsing cost.

#pragma once

#include "extdll.h"
#include "util.h"
#include "cbase.h"
#include "player.h"
#include "sandbox_lua.h"

#include <cstdarg>
#include <cstddef>
#include <string>
#include <utility>

#ifndef SOL_NO_EXCEPTIONS
#define SOL_NO_EXCEPTIONS 1
#endif

#ifndef SOL_NO_RTTI
#define SOL_NO_RTTI 1
#endif

#include <lua.hpp>
#include <luajit.h>
#include <sol/sol.hpp>

namespace sboxlua
{
	const size_t	kMemoryLimit = 256ull * 1024ull * 1024ull;
	const int	kInstructionLimit = 2000000;

	struct Allocator
	{
		size_t used;
		size_t peak;
		size_t limit;

		Allocator( ) : used( 0 ), peak( 0 ), limit( kMemoryLimit ) {}
	};

	extern sol::state	*g_pState;
	extern Allocator	g_Allocator;
	extern sol::reference	g_Traceback;
	extern std::string	g_LuaDir;

	inline bool IsActive( void )
	{
		return g_pState != nullptr;
	}

	inline lua_State *State( void )
	{
		return g_pState ? g_pState->lua_state( ) : nullptr;
	}

	void Log( const char *fmt, ... );
	void *Alloc( void *ud, void *ptr, size_t osize, size_t nsize );

	// The watchdog is armed for every engine -> Lua entry point. While it is
	// armed the JIT is disabled so count hooks are guaranteed to run inside
	// interpreted loops (a compiled trace can otherwise never check them).
	void BeginInstructionBudget( lua_State *L );
	void EndInstructionBudget( lua_State *L );

	class InstructionBudget
	{
	public:
		explicit InstructionBudget( lua_State *L ) : m_L( L )
		{
			BeginInstructionBudget( m_L );
		}

		~InstructionBudget( )
		{
			EndInstructionBudget( m_L );
		}

		InstructionBudget( const InstructionBudget & ) = delete;
		InstructionBudget &operator=( const InstructionBudget & ) = delete;

	private:
		lua_State	*m_L;
	};

	void RunString( const std::string &code, const std::string &chunk );

	// Calls a protected function with the retained debug.traceback reference
	// installed as the Lua message handler.
	template <typename... Args>
	bool CallProtected( const char *context, sol::protected_function fn, Args &&...args )
	{
		lua_State *L = fn.lua_state( );

		if( !fn.valid( ) || !L )
			return false;

		if( g_Traceback.valid( ))
			fn.set_error_handler( g_Traceback );

		InstructionBudget budget( L );
		sol::protected_function_result result = fn( std::forward<Args>( args )... );

		if( !result.valid( ))
		{
			sol::error error = result;
			Log( "%s: %s\n", context, error.what( ));
			return false;
		}

		return true;
	}

	// Module binders.
	void BindMath( sol::state &lua );
	void BindEnts( sol::state &lua );
	void BindTimers( sol::state &lua );
	void BindScriptSync( sol::state &lua );
	void BindNetChannel( sol::state &lua );

	// Server -> client script registry and LuaSync transport.
	void AutoRegisterScripts( void );
	void TickScriptSync( void );
	void OnPlayerSpawnSync( edict_t *pEdict );
	void OnPlayerDisconnectedSync( edict_t *pEdict );
	void ResendScripts( void );
	void ShutdownScriptSync( void );

	// Native binary Lua networking (svc_luanet / clc_luanet).
	void SendLuaNetPayload( edict_t *pClient, const void *pData, int iBytes );
	void SyncNetworkStringsToClient( edict_t *pEdict );
	void ShutdownNetChannel( void );

	// Server frame / lifecycle callbacks.
	void TickTimers( double now );
	void ShutdownTimers( void );

	// Hook dispatch.
	void RunHook( const char *event );
	void RunPlayerHook( const char *event, edict_t *pEdict );
	void RunEntityHook( const char *event, edict_t *pEdict );

	// True while the EntityRemoved callback for this edict is on the stack.
	// Entity handles consult this to reject recursive removal of the same
	// entity without blocking removal of other entities from the callback.
	bool IsEntityRemovalActive( edict_t *pEdict );
}
