// Lua state lifecycle, sandbox setup, allocator, watchdog and console commands.

#include "lua_internal.h"
#include "lua_fs.h"
#include "lua_math.h"
#include "lua_ents.h"
#include "lua_prelude.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace fs = std::filesystem;

cvar_t sbox_lua = { "sbox_lua", "1", FCVAR_ARCHIVE };

namespace sboxlua
{
	sol::state	*g_pState = nullptr;
	Allocator	g_Allocator;
	sol::reference	g_Traceback;
	std::string	g_LuaDir;

	static int	s_InstructionDepth = 0;

	void Log( const char *fmt, ... )
	{
		// Stack traces can be long; keep enough room for the full call chain
		// instead of cutting it off in the middle of a frame list.
		char buffer[8192];
		va_list args;

		va_start( args, fmt );
		vsnprintf( buffer, sizeof( buffer ), fmt, args );
		va_end( args );

		if( g_engfuncs.pfnServerPrint )
			g_engfuncs.pfnServerPrint( buffer );
		ALERT( at_console, "[lua] %s", buffer );
	}

	void *Alloc( void *ud, void *ptr, size_t osize, size_t nsize )
	{
		Allocator *allocator = (Allocator *)ud;
		size_t old = ptr ? osize : 0;

		if( nsize == 0 )
		{
			if( ptr )
			{
				if( osize <= allocator->used )
					allocator->used -= osize;
				else
					allocator->used = 0;

				free( ptr );
			}

			return nullptr;
		}

		if( nsize > old )
		{
			size_t grow = nsize - old;

			if( allocator->used > allocator->limit ||
			    grow > allocator->limit - allocator->used )
				return nullptr;
		}

		void *result = realloc( ptr, nsize );

		if( !result )
			return nullptr;

		if( nsize >= old )
		{
			allocator->used += nsize - old;
		}
		else if( old - nsize > allocator->used )
		{
			allocator->used = 0;
		}
		else
		{
			allocator->used -= old - nsize;
		}

		if( allocator->used > allocator->peak )
			allocator->peak = allocator->used;

		return result;
	}

	static void SBox_LuaWatchdogHook( lua_State *L, lua_Debug *ar )
	{
		(void)ar;
		luaL_error( L, "instruction limit exceeded (%d instructions)", kInstructionLimit );
	}

	void BeginInstructionBudget( lua_State *L )
	{
		if( !L )
			return;

		if( s_InstructionDepth++ > 0 )
			return;

		// A compiled trace can run for a very long time without returning to
		// the interpreter, where count hooks are checked. Disable the engine
		// for controlled execution, then re-arm it afterwards.
		luaJIT_setmode( L, 0, LUAJIT_MODE_ENGINE | LUAJIT_MODE_OFF );
		lua_sethook( L, SBox_LuaWatchdogHook, LUA_MASKCOUNT, kInstructionLimit );
	}

	void EndInstructionBudget( lua_State *L )
	{
		if( !L || s_InstructionDepth <= 0 )
			return;

		if( --s_InstructionDepth > 0 )
			return;

		lua_sethook( L, nullptr, 0, 0 );
		luaJIT_setmode( L, 0, LUAJIT_MODE_ENGINE | LUAJIT_MODE_ON );
	}
}

// ------------------------------------------------------------------ sandbox
static bool SBox_LuaResolveLuaDir( std::string &out )
{
	char gameDir[1024] = { 0 };

	if( !g_engfuncs.pfnGetGameDir )
		return false;

	g_engfuncs.pfnGetGameDir( gameDir );

	return sboxfs::ResolveLuaDir( gameDir, out );
}

static std::string SBox_LuaLuaPath( const std::string &dir )
{
	std::string path = dir;

	std::replace( path.begin( ), path.end( ), '\\', '/' );

	if( !path.empty( ) && path[path.size( ) - 1] == '/' )
		path.erase( path.size( ) - 1 );

	return path;
}

static void SBox_LuaStripOs( void )
{
	sol::object obj = ( *sboxlua::g_pState )["os"];

	if( !obj.is<sol::table>( ))
		return;

	sol::table os = obj.as<sol::table>( );
	std::vector<std::string> remove;

	for( auto &kv : os )
	{
		if( kv.first.is<std::string>( ))
		{
			std::string key = kv.first.as<std::string>( );

			if( key != "time" && key != "clock" )
				remove.push_back( key );
		}
	}

	for( const std::string &key : remove )
		os[key] = sol::nil;
}

static bool SBox_LuaCaptureTraceback( void )
{
	lua_State *L = sboxlua::State( );

	if( !L )
		return false;

	// The debug library is opened only long enough to retain its traceback
	// function. The global table is removed again before any script runs.
	lua_pushcfunction( L, luaopen_debug );
	lua_pushstring( L, "debug" );

	if( lua_pcall( L, 1, 1, 0 ) != 0 )
	{
		const char *error = lua_tostring( L, -1 );
		sboxlua::Log( "warning: debug.traceback unavailable: %s\n",
			error ? error : "unknown error" );
		lua_pop( L, 1 );
		return false;
	}

	lua_getfield( L, -1, "traceback" );

	if( !lua_isfunction( L, -1 ))
	{
		lua_pop( L, 2 );
		return false;
	}

	sboxlua::g_Traceback = sol::reference( L, -1 );
	lua_pop( L, 2 );

	// Keep the sandbox invariant: debug is not visible to scripts and cannot
	// be reloaded through require("debug") either.
	lua_pushnil( L );
	lua_setglobal( L, "debug" );

	lua_getglobal( L, "package" );

	if( lua_istable( L, -1 ))
	{
		lua_getfield( L, -1, "loaded" );

		if( lua_istable( L, -1 ))
		{
			lua_pushnil( L );
			lua_setfield( L, -2, "debug" );
		}

		lua_pop( L, 1 );

		lua_getfield( L, -1, "preload" );

		if( lua_istable( L, -1 ))
		{
			lua_pushnil( L );
			lua_setfield( L, -2, "debug" );
		}

		lua_pop( L, 1 );
	}

	lua_pop( L, 1 );
	return true;
}

static void SBox_LuaSandboxLibraries( void )
{
	lua_State *L = sboxlua::State( );

	// LuaJIT's bit library is not exposed through sol::lib (it is not the
	// Lua 5.2 bit32 module), so register it manually.
	lua_pushcfunction( L, luaopen_bit );
	lua_pushstring( L, "bit" );
	if( lua_pcall( L, 1, 1, 0 ) == 0 )
	{
		lua_setglobal( L, "bit" );
	}
	else
	{
		lua_pop( L, 1 );
		sboxlua::Log( "warning: bit library failed to load\n" );
	}

	SBox_LuaCaptureTraceback( );
	SBox_LuaStripOs( );

	( *sboxlua::g_pState )["io"] = sol::nil;
	( *sboxlua::g_pState )["debug"] = sol::nil;
	( *sboxlua::g_pState )["ffi"] = sol::nil;
	( *sboxlua::g_pState )["jit"] = sol::nil;
	// The autorun loader is C++; scripts never need direct file access.
	( *sboxlua::g_pState )["dofile"] = sol::nil;
	( *sboxlua::g_pState )["loadfile"] = sol::nil;

	sol::object packageObj = ( *sboxlua::g_pState )["package"];

	if( !packageObj.is<sol::table>( ))
		return;

	sol::table package = packageObj.as<sol::table>( );

	package["path"] = SBox_LuaLuaPath( sboxlua::g_LuaDir ) + "/?.lua;" +
		SBox_LuaLuaPath( sboxlua::g_LuaDir ) + "/?/init.lua";
	package["cpath"] = "";
	package["loadlib"] = sol::nil;

	sol::object loadersObj = package["loaders"];

	if( loadersObj.is<sol::table>( ))
	{
		sol::table loaders = loadersObj.as<sol::table>( );
		// Lua 5.1: 1=preload, 2=Lua path, 3=C path, 4=all-in-one C.
		loaders[3] = sol::nil;
		loaders[4] = sol::nil;
	}

	sol::object preloadObj = package["preload"];

	if( preloadObj.is<sol::table>( ))
	{
		sol::table preload = preloadObj.as<sol::table>( );
		preload["ffi"] = sol::nil;
		preload["debug"] = sol::nil;
	}

	sol::object loadedObj = package["loaded"];

	if( loadedObj.is<sol::table>( ))
	{
		sol::table loaded = loadedObj.as<sol::table>( );
		loaded["ffi"] = sol::nil;
		loaded["debug"] = sol::nil;
	}
}

// ------------------------------------------------------------------ globals
static void SBox_LuaBindGlobals( void )
{
	sol::state &lua = *sboxlua::g_pState;
	sol::table sbox = lua.create_named_table( "sbox" );

	sbox["version"] = "0.1.0";
	sbox["mapname"] = ( gpGlobals && gpGlobals->mapname ) ? STRING( gpGlobals->mapname ) : "";

	sbox.set_function( "log", []( const std::string &msg )
	{
		sboxlua::Log( "%s\n", msg.c_str( ));
	});

	sbox.set_function( "curtime", []( void ) -> float
	{
		return gpGlobals ? gpGlobals->time : 0.0f;
	});

	sbox.set_function( "frametime", []( void ) -> float
	{
		return gpGlobals ? gpGlobals->frametime : 0.0f;
	});

	sbox.set_function( "maxentities", []( void ) -> int
	{
		return gpGlobals ? gpGlobals->maxEntities : 0;
	});

	lua["SERVER"] = true;
	lua["CLIENT"] = false;
	lua.set_function( "CurTime", []( void ) -> float
	{
		return gpGlobals ? gpGlobals->time : 0.0f;
	});

	sboxlua::BindEnts( lua );
	sboxlua::BindTimers( lua );
	sboxlua::BindScriptSync( lua );
	sboxlua::BindNetChannel( lua );
}

// ------------------------------------------------------------------ loading
namespace sboxlua
{
	void RunString( const std::string &code, const std::string &chunk )
	{
		lua_State *L = State( );

		if( !L )
			return;

		if( luaL_loadbuffer( L, code.data( ), code.size( ), chunk.c_str( )) != 0 )
		{
			const char *error = lua_tostring( L, -1 );
			Log( "%s: %s\n", chunk.c_str( ), error ? error : "compile error" );
			lua_pop( L, 1 );
			return;
		}

		sol::protected_function fn( L, -1 );
		lua_pop( L, 1 );
		CallProtected( chunk.c_str( ), fn );
	}
}

static void SBox_LuaRunFiles( const fs::path &root, const std::vector<std::string> &files )
{
	for( const std::string &relative : files )
	{
		std::string code;
		fs::path absolute;

		if( !sboxfs::ReadExisting( root, relative, code, &absolute ))
		{
			sboxlua::Log( "failed to read %s\n", relative.c_str( ));
			continue;
		}

		sboxlua::RunString( code, "@" + absolute.string( ));
	}
}

static void SBox_LuaLoadAutorun( void )
{
	fs::path luaDir( sboxlua::g_LuaDir );
	std::vector<std::string> shared;
	std::vector<std::string> server;

	sboxfs::CollectLuaDir( luaDir, "autorun", shared );
	sboxfs::CollectLuaDir( luaDir, "autorun/server", server );

	SBox_LuaRunFiles( luaDir, shared );
	SBox_LuaRunFiles( luaDir, server );

	sboxlua::Log( "loaded %d autorun file(s) from %s\n",
		(int)( shared.size( ) + server.size( )), luaDir.string( ).c_str( ));
}

// ------------------------------------------------------------------ lifecycle
void SBox_Lua_Shutdown( void )
{
	sboxlua::ShutdownTimers( );
	sboxlua::ShutdownNetChannel( );
	sboxlua::ShutdownScriptSync( );

	if( sboxlua::g_Traceback.valid( ))
		sboxlua::g_Traceback.reset( );

	if( sboxlua::g_pState )
	{
		delete sboxlua::g_pState;
		sboxlua::g_pState = nullptr;
	}

	sboxlua::g_Allocator = sboxlua::Allocator( );
	sboxlua::g_LuaDir.clear( );
}

void SBox_Lua_Start( void )
{
	std::string luaDir;

	SBox_Lua_Shutdown( );

	if( sbox_lua.value == 0.0f )
	{
		sboxlua::Log( "disabled (sbox_lua 0)\n" );
		return;
	}

	if( !gpGlobals || !gpGlobals->mapname )
		return;

	if( !SBox_LuaResolveLuaDir( luaDir ))
	{
		sboxlua::Log( "cannot resolve the mod directory; scripting disabled\n" );
		return;
	}

	sboxlua::g_LuaDir = luaDir;
	sboxlua::g_Allocator = sboxlua::Allocator( );
	sboxlua::g_pState = new sol::state( sol::default_at_panic, &sboxlua::Alloc,
		&sboxlua::g_Allocator );

	if( !sboxlua::g_pState->lua_state( ))
	{
		sboxlua::Log( "failed to create Lua state\n" );
		delete sboxlua::g_pState;
		sboxlua::g_pState = nullptr;
		return;
	}

	sboxlua::g_pState->open_libraries( sol::lib::base, sol::lib::package,
		sol::lib::coroutine, sol::lib::string, sol::lib::table, sol::lib::math,
		sol::lib::os );

	SBox_LuaSandboxLibraries( );
	sboxlua::BindMath( *sboxlua::g_pState );
	SBox_LuaBindGlobals( );

	// The prelude captures this in a local and immediately clears the global,
	// so scripts cannot reach the debug library through it.
	if( sboxlua::g_Traceback.valid( ))
		sboxlua::g_Traceback.push( sboxlua::State( ));
	else
		lua_pushnil( sboxlua::State( ));

	lua_setglobal( sboxlua::State( ), "__sbox_traceback" );

	sboxlua::RunString( s_pSBoxLuaPrelude, "=sbox_prelude" );

	// Safety net: if the prelude failed before consuming the temporary
	// traceback reference, scripts must still not be able to reach it.
	lua_pushnil( sboxlua::State( ));
	lua_setglobal( sboxlua::State( ), "__sbox_traceback" );

	SBox_LuaLoadAutorun( );
	sboxlua::AutoRegisterScripts( );
	sboxlua::ResendScripts( );

	sboxlua::Log( "state ready (%s, memory limit %d MB)\n",
		LUAJIT_VERSION, (int)( sboxlua::kMemoryLimit / ( 1024 * 1024 )));
}

void SBox_Lua_Reload( void )
{
	SBox_Lua_Start( );
	sboxlua::Log( "reload complete\n" );
}

void SBox_Lua_Think( void )
{
	if( !sboxlua::IsActive( ))
		return;

	sboxlua::TickScriptSync( );
	sboxlua::TickTimers( gpGlobals ? gpGlobals->time : 0.0 );
	sboxlua::RunHook( "Think" );
}

bool SBox_Lua_IsActive( void )
{
	return sboxlua::IsActive( );
}

// ------------------------------------------------------------------ commands
static void SBox_LuaReloadCmd( void )
{
	SBox_Lua_Reload( );
}

static void SBox_LuaRunCmd( void )
{
	const char *code;
	std::string script;

	if( !sboxlua::IsActive( ))
	{
		sboxlua::Log( "lua_run: state is not active\n" );
		return;
	}

	code = CMD_ARGS( );

	if( !code )
		code = "";

	while( *code == ' ' || *code == '\t' )
		code++;

	if( !*code )
	{
		sboxlua::Log( "usage: lua_run <lua code>\n" );
		return;
	}

	script = code;

	// Xash splits console commands on ';'. Wrapping the snippet in double
	// quotes keeps it on one line; strip the quotes before compilation.
	if( script.size( ) >= 2 && script.front( ) == '"' && script.back( ) == '"' )
		script = script.substr( 1, script.size( ) - 2 );

	if( script.empty( ))
	{
		sboxlua::Log( "usage: lua_run <lua code>\n" );
		return;
	}

	if( script.size( ) > 8192 )
	{
		sboxlua::Log( "lua_run: code is too long (limit 8192 bytes)\n" );
		return;
	}

	sboxlua::RunString( script, "=lua_run" );
}

static void SBox_LuaMemCmd( void )
{
	if( !sboxlua::IsActive( ))
	{
		sboxlua::Log( "lua_mem: state is not active\n" );
		return;
	}

	double currentKb = sboxlua::g_Allocator.used / 1024.0;
	double currentMb = sboxlua::g_Allocator.used / ( 1024.0 * 1024.0 );
	double peakMb = sboxlua::g_Allocator.peak / ( 1024.0 * 1024.0 );
	double limitMb = sboxlua::g_Allocator.limit / ( 1024.0 * 1024.0 );

	sboxlua::Log( "lua_mem: current %.1f KB (%.2f MB), peak %.2f MB, limit %.0f MB\n",
		currentKb, currentMb, peakMb, limitMb );
}

void SBox_Lua_RegisterCVars( void )
{
	CVAR_REGISTER( &sbox_lua );
}

void SBox_Lua_RegisterCommands( void )
{
	if( !g_engfuncs.pfnAddServerCommand )
		return;

	g_engfuncs.pfnAddServerCommand( "lua_reload", SBox_LuaReloadCmd );
	g_engfuncs.pfnAddServerCommand( "lua_run", SBox_LuaRunCmd );
	g_engfuncs.pfnAddServerCommand( "lua_mem", SBox_LuaMemCmd );
}
