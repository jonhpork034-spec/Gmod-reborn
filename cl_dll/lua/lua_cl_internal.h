// Internal shared declarations for the Sandbox client Lua runtime.
//
// The namespace is deliberately different from the server's sboxlua: a listen
// server loads both game libraries into one process, so identically named
// non-inline symbols must not be interposed between them.

#pragma once

#include "cl_dll.h"
#include "sandbox_lua_cl.h"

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

namespace sboxluacl
{
	const size_t	kMemoryLimit = 256ull * 1024ull * 1024ull;
	const int	kInstructionLimit = 2000000;
	const double	kLocalFallbackDelay = 4.0;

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

	void BindMath( sol::state &lua );
	void BindTimers( sol::state &lua );
	void BindNetChannel( sol::state &lua );
	void BindSurface( sol::state &lua );
	void BindGui( sol::state &lua );
	void InitGuiCommands( void );

	void RegisterNetHook( void );
	void ResetNetRegistry( void );
	void ShutdownNetChannel( void );
	void SBox_LuaClHandleSyncPayload( const void *pData, int iBytes );

	void TickTimers( double now );
	void ShutdownTimers( void );

	void RunHook( const char *event );
	void RunHook( const char *event, int arg );

	// Script VFS populated from LuaSync batches.
	bool ReadReceivedScript( const std::string &relative, std::string &code );
}
