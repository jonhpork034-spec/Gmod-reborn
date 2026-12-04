// Client Lua state lifecycle, sandbox, VFS receiver and console commands.
//
// Scripts are received through the LuaSync user message in 180-byte chunks,
// assembled in memory and executed only after a complete BATCH_END frame.
// Nothing is ever written to disk. When no server batch arrives within a
// short grace period the client falls back to <game>/lua/autorun for local
// development. A received batch always wins and replaces a local state.

#include "lua_cl_internal.h"
#include "lua_cl_math.h"

#include "lua/lua_fs.h"
#include "lua/lua_prelude.h"
#include "lua_sync.h"

#include "parsemsg.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace sboxluacl
{
	sol::state	*g_pState = nullptr;
	Allocator	g_Allocator;
	sol::reference	g_Traceback;

	static int		s_InstructionDepth = 0;
	static std::string	s_LuaDir;
	static double		s_Now = 0.0;
	static double		s_LastFrame = 0.0;
	static float		s_FrameDelta = 0.0f;
	static bool		s_Initialized = false;
	static bool		s_Pending = false;
	static bool		s_HasReceived = false;
	static double		s_StartDeadline = 0.0;
	static uint32_t		s_LastGeneration = 0;

	struct PendingScript
	{
		std::string		path;
		uint32_t		size;
		uint16_t		chunks;
		uint16_t		received;
		std::vector<std::string>	data;
		std::vector<unsigned char>	got;

		PendingScript( ) : size( 0 ), chunks( 0 ), received( 0 ) {}
	};

	static std::map<uint16_t, PendingScript>	s_PendingScripts;
	static std::map<std::string, std::string>	s_ReceivedScripts;
	static bool					s_BatchOpen = false;

	void Log( const char *fmt, ... )
	{
		char buffer[8192];
		va_list args;

		va_start( args, fmt );
		vsnprintf( buffer, sizeof( buffer ), fmt, args );
		va_end( args );

		if( gEngfuncs.Con_Printf )
			gEngfuncs.Con_Printf( "[lua_cl] %s", buffer );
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

	static void SBox_LuaClWatchdogHook( lua_State *L, lua_Debug *ar )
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

		// A compiled trace can run without returning to the interpreter,
		// where count hooks are checked. Disable JIT for controlled calls.
		luaJIT_setmode( L, 0, LUAJIT_MODE_ENGINE | LUAJIT_MODE_OFF );
		lua_sethook( L, SBox_LuaClWatchdogHook, LUA_MASKCOUNT, kInstructionLimit );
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
static std::string SBox_LuaClLuaPath( const std::string &dir )
{
	std::string path = dir;

	std::replace( path.begin( ), path.end( ), '\\', '/' );

	if( !path.empty( ) && path[path.size( ) - 1] == '/' )
		path.erase( path.size( ) - 1 );

	return path;
}

static void SBox_LuaClStripOs( void )
{
	sol::object obj = ( *sboxluacl::g_pState )["os"];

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

static bool SBox_LuaClCaptureTraceback( void )
{
	lua_State *L = sboxluacl::State( );

	if( !L )
		return false;

	lua_pushcfunction( L, luaopen_debug );
	lua_pushstring( L, "debug" );

	if( lua_pcall( L, 1, 1, 0 ) != 0 )
	{
		const char *error = lua_tostring( L, -1 );
		sboxluacl::Log( "warning: debug.traceback unavailable: %s\n",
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

	sboxluacl::g_Traceback = sol::reference( L, -1 );
	lua_pop( L, 2 );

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

static void SBox_LuaClSandboxLibraries( void )
{
	lua_State *L = sboxluacl::State( );

	lua_pushcfunction( L, luaopen_bit );
	lua_pushstring( L, "bit" );
	if( lua_pcall( L, 1, 1, 0 ) == 0 )
	{
		lua_setglobal( L, "bit" );
	}
	else
	{
		lua_pop( L, 1 );
		sboxluacl::Log( "warning: bit library failed to load\n" );
	}

	SBox_LuaClCaptureTraceback( );
	SBox_LuaClStripOs( );

	( *sboxluacl::g_pState )["io"] = sol::nil;
	( *sboxluacl::g_pState )["debug"] = sol::nil;
	( *sboxluacl::g_pState )["ffi"] = sol::nil;
	( *sboxluacl::g_pState )["jit"] = sol::nil;
	( *sboxluacl::g_pState )["dofile"] = sol::nil;
	( *sboxluacl::g_pState )["loadfile"] = sol::nil;

	sol::object packageObj = ( *sboxluacl::g_pState )["package"];

	if( !packageObj.is<sol::table>( ))
		return;

	sol::table package = packageObj.as<sol::table>( );

	if( sboxluacl::s_LuaDir.empty( ))
	{
		package["path"] = "";
	}
	else
	{
		std::string root = SBox_LuaClLuaPath( sboxluacl::s_LuaDir );
		package["path"] = root + "/?.lua;" + root + "/?/init.lua";
	}

	package["cpath"] = "";
	package["loadlib"] = sol::nil;

	sol::object loadersObj = package["loaders"];

	if( loadersObj.is<sol::table>( ))
	{
		sol::table loaders = loadersObj.as<sol::table>( );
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

static double SBox_LuaClNow( void )
{
	return gEngfuncs.GetClientTime ? gEngfuncs.GetClientTime( ) : 0.0;
}

static void SBox_LuaClBindGlobals( void )
{
	sol::state &lua = *sboxluacl::g_pState;
	sol::table sbox = lua.create_named_table( "sbox" );

	sbox["version"] = "0.1.0";

	const char *level = gEngfuncs.pfnGetLevelName ? gEngfuncs.pfnGetLevelName( ) : nullptr;
	sbox["mapname"] = level ? level : "";

	sbox.set_function( "log", []( const std::string &msg )
	{
		sboxluacl::Log( "%s\n", msg.c_str( ));
	});

	sbox.set_function( "curtime", []( void ) -> float
	{
		return (float)SBox_LuaClNow( );
	});

	sbox.set_function( "frametime", []( void ) -> float
	{
		return sboxluacl::s_FrameDelta;
	});

	sbox.set_function( "maxentities", []( void ) -> int
	{
		return 0;
	});

	lua["SERVER"] = false;
	lua["CLIENT"] = true;
	lua.set_function( "CurTime", []( void ) -> float
	{
		return (float)SBox_LuaClNow( );
	});

	// Vector/QAngle are bound once by SBox_LuaClCreateState before this call.
	sboxluacl::BindTimers( lua );
}

// ------------------------------------------------------------------ scripts
static bool NormalizeScriptPath( const std::string &input, std::string &out )
{
	std::string path = input;

	while( path.size( ) >= 2 && path[0] == '.' && ( path[1] == '/' || path[1] == '\\' ))
		path.erase( 0, 2 );

	if( path.size( ) >= 4 )
	{
		std::string prefix = path.substr( 0, 4 );

		for( char &c : prefix )
			c = (char)tolower( (unsigned char)c );

		if( prefix == "lua/" || prefix == "lua\\" )
			path.erase( 0, 4 );
	}

	return sboxfs::NormalizeRelative( path, out );
}

static bool CurrentScriptSource( lua_State *L, std::string &source )
{
	lua_Debug ar;

	for( int level = 1; level < 16; level++ )
	{
		if( !lua_getstack( L, level, &ar ))
			break;

		if( !lua_getinfo( L, "S", &ar ) || !ar.source )
			continue;

		if( ar.source[0] == '@' )
		{
			source = ar.source;
			return true;
		}
	}

	return false;
}

static bool CurrentScriptPath( lua_State *L, std::string &relative )
{
	std::string source;

	if( !CurrentScriptSource( L, source ))
		return false;

	if( source.size( ) >= 5 && source.compare( 0, 5, "@lua/" ) == 0 )
	{
		std::string path = source.substr( 5 );
		return sboxfs::NormalizeRelative( path, relative );
	}

	return false;
}

bool sboxluacl::ReadReceivedScript( const std::string &relative, std::string &code )
{
	std::map<std::string, std::string>::const_iterator it = sboxluacl::s_ReceivedScripts.find( relative );

	if( it == sboxluacl::s_ReceivedScripts.end( ))
		return false;

	code = it->second;
	return true;
}

static bool SBox_LuaClReadLocal( const std::string &relative, std::string &code )
{
	if( sboxluacl::s_LuaDir.empty( ))
		return false;

	return sboxfs::ReadExisting( fs::path( sboxluacl::s_LuaDir ), relative, code );
}

static void SBox_LuaClBindScriptSync( sol::state &lua )
{
	lua.set_function( "include", []( sol::this_state ts, const std::string &path ) -> bool
	{
		lua_State *L = ts;
		std::string relative;

		if( !NormalizeScriptPath( path, relative ))
		{
			sboxluacl::Log( "include: rejected path '%s' (outside lua/)\n", path.c_str( ));
			return false;
		}

		std::string caller;
		std::string callerDir;

		if( CurrentScriptPath( L, caller ))
			callerDir = sboxfs::DirName( caller );

		const std::string candidates[2] = {
			sboxfs::JoinRelative( callerDir, relative ),
			relative
		};

		for( const std::string &candidate : candidates )
		{
			if( candidate.empty( ))
				continue;

			std::string code;

			if( sboxluacl::ReadReceivedScript( candidate, code ))
			{
				sboxluacl::RunString( code, "@lua/" + candidate );
				return true;
			}
		}

		for( const std::string &candidate : candidates )
		{
			if( candidate.empty( ))
				continue;

			std::string code;

			if( !SBox_LuaClReadLocal( candidate, code ))
				continue;

			sboxluacl::RunString( code, "@lua/" + candidate );
			return true;
		}

		if( caller.empty( ))
			sboxluacl::Log( "include: cannot open '%s'\n", relative.c_str( ));
		else
			sboxluacl::Log( "include: cannot open '%s' (from %s)\n", relative.c_str( ),
				caller.c_str( ));

		return false;
	});

	// Shared scripts call AddCSLuaFile unconditionally; on the client it is a
	// no-op because the server is the only authority that distributes files.
	lua.set_function( "AddCSLuaFile", []( sol::variadic_args va ) -> bool
	{
		(void)va;
		return true;
	});
}

namespace sboxluacl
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

// ------------------------------------------------------------------ state
static void SBox_LuaClShutdownState( void )
{
	SBox_LuaCl_GuiReset( );
	sboxluacl::ShutdownTimers( );
	sboxluacl::ShutdownNetChannel( );

	if( sboxluacl::g_Traceback.valid( ))
		sboxluacl::g_Traceback.reset( );

	if( sboxluacl::g_pState )
	{
		delete sboxluacl::g_pState;
		sboxluacl::g_pState = nullptr;
	}

	sboxluacl::g_Allocator = sboxluacl::Allocator( );
}

static bool SBox_LuaClCreateState( void )
{
	sboxluacl::g_Allocator = sboxluacl::Allocator( );
	sboxluacl::g_pState = new sol::state( sol::default_at_panic, &sboxluacl::Alloc,
		&sboxluacl::g_Allocator );

	if( !sboxluacl::g_pState->lua_state( ))
	{
		sboxluacl::Log( "failed to create Lua state\n" );
		delete sboxluacl::g_pState;
		sboxluacl::g_pState = nullptr;
		return false;
	}

	sboxluacl::g_pState->open_libraries( sol::lib::base, sol::lib::package,
		sol::lib::coroutine, sol::lib::string, sol::lib::table, sol::lib::math,
		sol::lib::os );

	SBox_LuaClSandboxLibraries( );
	sboxluacl::BindMath( *sboxluacl::g_pState );
	SBox_LuaClBindGlobals( );
	SBox_LuaClBindScriptSync( *sboxluacl::g_pState );
	sboxluacl::BindNetChannel( *sboxluacl::g_pState );
	sboxluacl::BindSurface( *sboxluacl::g_pState );
	sboxluacl::BindGui( *sboxluacl::g_pState );

	if( sboxluacl::g_Traceback.valid( ))
		sboxluacl::g_Traceback.push( sboxluacl::State( ));
	else
		lua_pushnil( sboxluacl::State( ));

	lua_setglobal( sboxluacl::State( ), "__sbox_traceback" );

	sboxluacl::RunString( s_pSBoxLuaPrelude, "=sbox_prelude" );

	lua_pushnil( sboxluacl::State( ));
	lua_setglobal( sboxluacl::State( ), "__sbox_traceback" );

	return true;
}

static bool IsSharedAutorun( const std::string &path )
{
	if( path.compare( 0, 8, "autorun/" ) != 0 )
		return false;

	return path.find( '/', 8 ) == std::string::npos;
}

static bool IsClientAutorun( const std::string &path )
{
	if( path.compare( 0, 15, "autorun/client/" ) != 0 )
		return false;

	return path.find( '/', 15 ) == std::string::npos;
}

static std::vector<std::string> CollectAutoScripts( bool client )
{
	std::vector<std::string> files;

	for( const auto &kv : sboxluacl::s_ReceivedScripts )
	{
		if( client ? IsClientAutorun( kv.first ) : IsSharedAutorun( kv.first ))
			files.push_back( kv.first );
	}

	std::sort( files.begin( ), files.end( ));
	return files;
}

static int SBox_LuaClRunReceivedFiles( const std::vector<std::string> &files )
{
	int loaded = 0;

	for( const std::string &path : files )
	{
		std::string code;

		if( !sboxluacl::ReadReceivedScript( path, code ))
			continue;

		sboxluacl::RunString( code, "@lua/" + path );
		loaded++;
	}

	return loaded;
}

static int SBox_LuaClRunLocalFiles( const std::vector<std::string> &files )
{
	int loaded = 0;

	for( const std::string &path : files )
	{
		std::string code;

		if( !SBox_LuaClReadLocal( path, code ))
		{
			sboxluacl::Log( "failed to read %s\n", path.c_str( ));
			continue;
		}

		sboxluacl::RunString( code, "@lua/" + path );
		loaded++;
	}

	return loaded;
}

static void SBox_LuaClStartLocal( void )
{
	SBox_LuaClShutdownState( );

	const char *gameDir = gEngfuncs.pfnGetGameDirectory ? gEngfuncs.pfnGetGameDirectory( ) : nullptr;
	std::string root;

	sboxluacl::s_LuaDir.clear( );

	if( gameDir && sboxfs::ResolveLuaDir( gameDir, root ))
		sboxluacl::s_LuaDir = root;

	if( !SBox_LuaClCreateState( ))
		return;

	int loaded = 0;

	if( !sboxluacl::s_LuaDir.empty( ))
	{
		fs::path luaDir( sboxluacl::s_LuaDir );
		std::vector<std::string> shared;
		std::vector<std::string> client;

		sboxfs::CollectLuaDir( luaDir, "autorun", shared );
		sboxfs::CollectLuaDir( luaDir, "autorun/client", client );

		loaded += SBox_LuaClRunLocalFiles( shared );
		loaded += SBox_LuaClRunLocalFiles( client );
	}

	sboxluacl::Log( "state ready (%s, memory limit %d MB, source local, %d script(s))\n",
		LUAJIT_VERSION, (int)( sboxluacl::kMemoryLimit / ( 1024 * 1024 )), loaded );
}

static void SBox_LuaClStartReceived( void )
{
	SBox_LuaClShutdownState( );

	if( !SBox_LuaClCreateState( ))
		return;

	int loaded = 0;
	loaded += SBox_LuaClRunReceivedFiles( CollectAutoScripts( false ));
	loaded += SBox_LuaClRunReceivedFiles( CollectAutoScripts( true ));

	sboxluacl::Log( "state ready (%s, memory limit %d MB, source server, %d script(s))\n",
		LUAJIT_VERSION, (int)( sboxluacl::kMemoryLimit / ( 1024 * 1024 )), loaded );
}

// ------------------------------------------------------------------ receiver
static void SBox_LuaClResetBatch( void )
{
	sboxluacl::s_PendingScripts.clear( );
	sboxluacl::s_BatchOpen = false;
}

static bool SBox_LuaClCompleteBatch( int fileCount, uint32_t generation )
{
	if( !sboxluacl::s_BatchOpen )
	{
		sboxluacl::Log( "LuaSync: batch end without files\n" );
		return false;
	}

	if( (int)sboxluacl::s_PendingScripts.size( ) != fileCount )
	{
		sboxluacl::Log( "LuaSync: incomplete batch (%zu/%d files)\n",
			sboxluacl::s_PendingScripts.size( ), fileCount );
		return false;
	}

	std::map<std::string, std::string> received;
	size_t total = 0;

	for( auto &kv : sboxluacl::s_PendingScripts )
	{
		sboxluacl::PendingScript &pending = kv.second;

		if( pending.received != pending.chunks )
		{
			sboxluacl::Log( "LuaSync: incomplete file %s (%u/%u chunks)\n",
				pending.path.c_str( ), (unsigned)pending.received,
				(unsigned)pending.chunks );
			return false;
		}

		std::string code;
		code.reserve( pending.size );

		for( const std::string &chunk : pending.data )
			code += chunk;

		if( code.size( ) != pending.size ||
		    code.size( ) > sboxfs::kMaxLuaFileSize )
		{
			sboxluacl::Log( "LuaSync: size mismatch for %s\n", pending.path.c_str( ));
			return false;
		}

		total += code.size( );

		if( total > sboxfs::kMaxLuaFileSize * 4 )
		{
			sboxluacl::Log( "LuaSync: batch is too large\n" );
			return false;
		}

		if( !received.emplace( pending.path, std::move( code )).second )
		{
			sboxluacl::Log( "LuaSync: duplicate path %s\n", pending.path.c_str( ));
			return false;
		}
	}

	if( generation == sboxluacl::s_LastGeneration &&
	    received == sboxluacl::s_ReceivedScripts )
	{
		sboxluacl::Log( "LuaSync: duplicate generation %u ignored\n", generation );
		return true;
	}

	sboxluacl::s_ReceivedScripts.swap( received );
	sboxluacl::s_LastGeneration = generation;
	sboxluacl::s_HasReceived = true;
	sboxluacl::s_Pending = false;
	SBox_LuaClStartReceived( );
	return true;
}

static void SBox_LuaClReceiveFile( int size )
{
	int id = READ_SHORT( );
	int chunks = READ_SHORT( );
	int total = READ_LONG( );
	char *path = READ_STRING( );

	if( id <= 0 || chunks <= 0 || chunks > 32767 || total < 0 ||
	    total > (int)sboxfs::kMaxLuaFileSize || !path || !*path )
	{
		sboxluacl::Log( "LuaSync: invalid file header\n" );
		SBox_LuaClResetBatch( );
		return;
	}

	std::string relative;

	if( !NormalizeScriptPath( path, relative ))
	{
		sboxluacl::Log( "LuaSync: rejected path '%s' (outside lua/)\n", path );
		SBox_LuaClResetBatch( );
		return;
	}

	if( !sboxluacl::s_BatchOpen )
	{
		sboxluacl::s_PendingScripts.clear( );
		sboxluacl::s_BatchOpen = true;
	}

	if( sboxluacl::s_PendingScripts.find( (uint16_t)id ) != sboxluacl::s_PendingScripts.end( ))
	{
		sboxluacl::Log( "LuaSync: duplicate file id %d\n", id );
		SBox_LuaClResetBatch( );
		return;
	}

	for( const auto &kv : sboxluacl::s_PendingScripts )
	{
		if( kv.second.path == relative )
		{
			sboxluacl::Log( "LuaSync: duplicate file %s\n", relative.c_str( ));
			SBox_LuaClResetBatch( );
			return;
		}
	}

	int expectedChunks = total > 0 ?
		( total + SBOX_LUASYNC_CHUNK_SIZE - 1 ) / SBOX_LUASYNC_CHUNK_SIZE : 1;

	if( chunks != expectedChunks )
	{
		sboxluacl::Log( "LuaSync: chunk count mismatch for %s (%d/%d)\n",
			relative.c_str( ), chunks, expectedChunks );
		SBox_LuaClResetBatch( );
		return;
	}

	sboxluacl::PendingScript pending;
	pending.path = relative;
	pending.size = (uint32_t)total;
	pending.chunks = (uint16_t)chunks;
	pending.data.resize( (size_t)chunks );
	pending.got.assign( (size_t)chunks, 0 );

	sboxluacl::s_PendingScripts[(uint16_t)id] = std::move( pending );

	(void)size;
}

static void SBox_LuaClReceiveChunk( int size )
{
	int id = READ_SHORT( );
	int index = READ_SHORT( );
	int remaining = size - 5;

	std::map<uint16_t, sboxluacl::PendingScript>::iterator it =
		sboxluacl::s_PendingScripts.find( (uint16_t)id );

	if( it == sboxluacl::s_PendingScripts.end( ))
	{
		sboxluacl::Log( "LuaSync: chunk for unknown file id %d\n", id );
		SBox_LuaClResetBatch( );
		return;
	}

	sboxluacl::PendingScript &pending = it->second;

	if( index < 0 || index >= (int)pending.chunks ||
	    remaining < 0 || remaining > SBOX_LUASYNC_CHUNK_SIZE )
	{
		sboxluacl::Log( "LuaSync: invalid chunk %d/%u for %s\n", index,
			(unsigned)pending.chunks, pending.path.c_str( ));
		SBox_LuaClResetBatch( );
		return;
	}

	if( pending.got[(size_t)index] )
	{
		sboxluacl::Log( "LuaSync: duplicate chunk %d for %s\n", index,
			pending.path.c_str( ));
		SBox_LuaClResetBatch( );
		return;
	}

	std::string data;
	data.reserve( (size_t)remaining );

	for( int i = 0; i < remaining; i++ )
	{
		int value = READ_BYTE( );

		if( value < 0 )
		{
			sboxluacl::Log( "LuaSync: truncated chunk for %s\n", pending.path.c_str( ));
			SBox_LuaClResetBatch( );
			return;
		}

		data.push_back( (char)value );
	}

	pending.data[(size_t)index] = std::move( data );
	pending.got[(size_t)index] = 1;
	pending.received++;
}

static int SBox_LuaClUserMessage( const char *pszName, int iSize, void *pbuf )
{
	(void)pszName;

	if( iSize <= 0 || !pbuf )
		return 1;

	BEGIN_READ( pbuf, iSize );

	int type = READ_BYTE( );

	switch( type )
	{
	case SBOX_LUASYNC_FILE:
		SBox_LuaClReceiveFile( iSize );
		break;

	case SBOX_LUASYNC_CHUNK:
		SBox_LuaClReceiveChunk( iSize );
		break;

	case SBOX_LUASYNC_BATCH_END:
	{
		int files = READ_SHORT( );
		int generation = READ_LONG( );

		if( files < 0 || generation < 0 )
		{
			sboxluacl::Log( "LuaSync: invalid batch end\n" );
			SBox_LuaClResetBatch( );
			break;
		}

		if( !SBox_LuaClCompleteBatch( files, (uint32_t)generation ))
		{
			SBox_LuaClResetBatch( );
		}
		else
		{
			sboxluacl::s_PendingScripts.clear( );
			sboxluacl::s_BatchOpen = false;
		}
		break;
	}

	default:
		sboxluacl::Log( "LuaSync: unknown frame type %d\n", type );
		SBox_LuaClResetBatch( );
		break;
	}

	return 1;
}

// LuaSync frames arrive as reliable native luanet payloads on the reserved
// channel; reuse the same frame parser as the legacy user-message path.
namespace sboxluacl
{
	void SBox_LuaClHandleSyncPayload( const void *pData, int iBytes )
	{
		SBox_LuaClUserMessage( "LuaSync", iBytes, const_cast<void *>( pData ));
	}
}

// ------------------------------------------------------------------ commands
static std::string SBox_LuaClCommandArgs( void )
{
	std::string code;
	int argc = gEngfuncs.Cmd_Argc ? gEngfuncs.Cmd_Argc( ) : 0;

	for( int i = 1; i < argc; i++ )
	{
		const char *arg = gEngfuncs.Cmd_Argv ? gEngfuncs.Cmd_Argv( i ) : nullptr;

		if( !arg )
			continue;

		if( !code.empty( ))
			code.push_back( ' ' );

		code += arg;
	}

	return code;
}

static void SBox_LuaClReloadCmd( void )
{
	SBox_LuaClShutdownState( );

	if( sboxluacl::s_HasReceived )
		SBox_LuaClStartReceived( );
	else
		SBox_LuaClStartLocal( );

	sboxluacl::s_Pending = false;
	sboxluacl::Log( "reload complete\n" );
}

static void SBox_LuaClRunCmd( void )
{
	if( !sboxluacl::IsActive( ))
	{
		sboxluacl::Log( "lua_run_cl: state is not active\n" );
		return;
	}

	std::string script = SBox_LuaClCommandArgs( );

	while( !script.empty( ) && ( script.front( ) == ' ' || script.front( ) == '\t' ))
		script.erase( script.begin( ));

	if( script.size( ) >= 2 && script.front( ) == '"' && script.back( ) == '"' )
		script = script.substr( 1, script.size( ) - 2 );

	if( script.empty( ))
	{
		sboxluacl::Log( "usage: lua_run_cl <lua code>\n" );
		return;
	}

	if( script.size( ) > 8192 )
	{
		sboxluacl::Log( "lua_run_cl: code is too long (limit 8192 bytes)\n" );
		return;
	}

	sboxluacl::RunString( script, "=lua_run_cl" );
}

static void SBox_LuaClMemCmd( void )
{
	if( !sboxluacl::IsActive( ))
	{
		sboxluacl::Log( "lua_mem_cl: state is not active\n" );
		return;
	}

	double currentKb = sboxluacl::g_Allocator.used / 1024.0;
	double currentMb = sboxluacl::g_Allocator.used / ( 1024.0 * 1024.0 );
	double peakMb = sboxluacl::g_Allocator.peak / ( 1024.0 * 1024.0 );
	double limitMb = sboxluacl::g_Allocator.limit / ( 1024.0 * 1024.0 );

	sboxluacl::Log( "lua_mem_cl: current %.1f KB (%.2f MB), peak %.2f MB, limit %.0f MB\n",
		currentKb, currentMb, peakMb, limitMb );
}

// ------------------------------------------------------------------ public API
void SBox_LuaCl_Init( void )
{
	if( sboxluacl::s_Initialized )
		return;

	sboxluacl::s_Initialized = true;

	if( gEngfuncs.pfnAddCommand )
	{
		gEngfuncs.pfnAddCommand( "lua_reload_cl", SBox_LuaClReloadCmd );
		gEngfuncs.pfnAddCommand( "lua_run_cl", SBox_LuaClRunCmd );
		gEngfuncs.pfnAddCommand( "lua_mem_cl", SBox_LuaClMemCmd );
	}

	sboxluacl::InitGuiCommands( );

	if( gEngfuncs.pfnHookUserMsg )
		gEngfuncs.pfnHookUserMsg( SBOX_LUASYNC_MESSAGE, SBox_LuaClUserMessage );

	sboxluacl::RegisterNetHook( );
}

void SBox_LuaCl_OnConnect( void )
{
	SBox_LuaClShutdownState( );
	sboxluacl::ResetNetRegistry( );

	sboxluacl::s_PendingScripts.clear( );
	sboxluacl::s_ReceivedScripts.clear( );
	sboxluacl::s_BatchOpen = false;
	sboxluacl::s_LastGeneration = 0;
	sboxluacl::s_HasReceived = false;
	sboxluacl::s_Pending = true;
	sboxluacl::s_LuaDir.clear( );
	sboxluacl::s_FrameDelta = 0.0f;
	sboxluacl::s_Now = SBox_LuaClNow( );
	sboxluacl::s_LastFrame = sboxluacl::s_Now;
	sboxluacl::s_StartDeadline = sboxluacl::s_Now + sboxluacl::kLocalFallbackDelay;
}

void SBox_LuaCl_Shutdown( void )
{
	SBox_LuaClShutdownState( );
	sboxluacl::ResetNetRegistry( );

	sboxluacl::s_PendingScripts.clear( );
	sboxluacl::s_ReceivedScripts.clear( );
	sboxluacl::s_BatchOpen = false;
	sboxluacl::s_Pending = false;
	sboxluacl::s_HasReceived = false;
	sboxluacl::s_LastGeneration = 0;
	sboxluacl::s_LuaDir.clear( );
}

void SBox_LuaCl_Frame( double time )
{
	double now = SBox_LuaClNow( );

	if( now <= 0.0 )
		now = time;

	sboxluacl::s_FrameDelta = (float)std::max( 0.0, now - sboxluacl::s_Now );
	sboxluacl::s_Now = now;

	if( sboxluacl::s_Pending && now > 0.0 && now >= sboxluacl::s_StartDeadline )
	{
		sboxluacl::s_Pending = false;
		SBox_LuaClStartLocal( );
	}

	if( !sboxluacl::IsActive( ))
		return;

	sboxluacl::TickTimers( now );
	sboxluacl::RunHook( "Think" );
}

void SBox_LuaCl_Paint( float time )
{
	(void)time;

	if( !sboxluacl::IsActive( ))
		return;

	SBox_LuaCl_SetInPaint( true );
	sboxluacl::RunHook( "HUDPaint" );
	SBox_LuaCl_SetInPaint( false );
	SBox_LuaCl_ResetScissor( );
}

bool SBox_LuaCl_IsActive( void )
{
	return sboxluacl::IsActive( );
}
