// Server-side Lua script registry and LuaSync user-message sender.
//
// Scripts become eligible for client download in three ways:
//   * lua/autorun/*.lua and lua/autorun/client/*.lua are registered
//     automatically when the server state starts;
//   * a script calls AddCSLuaFile("path") explicitly;
//   * a script calls AddCSLuaFile() to register the file it runs from.
//
// The registry stores a snapshot of the source, so later AddCSLuaFile calls
// cannot race with a send. Only paths below the mod's lua/ directory are
// accepted, and every frame fits into a single GoldSrc user message.

#include "lua_internal.h"
#include "lua_fs.h"
#include "lua_net_shared.h"
#include "lua_sync.h"

#include <cctype>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <map>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace sboxlua
{
	struct ScriptEntry
	{
		uint16_t	id;
		std::string	path;
		std::string	code;
		uint16_t	chunks;

		ScriptEntry( ) : id( 0 ), chunks( 0 ) {}
	};

	struct ScriptClient
	{
		int		index;
		int		serial;
		uint32_t	sent_generation;
		uint32_t	pending_generation;
		double		next_send;

		ScriptClient( ) : index( 0 ), serial( 0 ), sent_generation( 0 ),
			pending_generation( 0 ), next_send( 0.0 ) {}
	};

	static std::map<std::string, ScriptEntry>	s_Scripts;
	static std::map<uint64_t, ScriptClient>	s_Clients;
	static uint32_t				s_Generation = 1;
	static uint16_t				s_NextId = 1;
	static bool				s_ResendAll = false;

	static const size_t	kMaxRegistryScripts = 4096;
	static const size_t	kMaxRegistryBytes = 16ull * 1024ull * 1024ull;
	static const double	kFirstSendDelay = 0.75;

	static uint64_t ClientKey( edict_t *pEdict )
	{
		if( !pEdict )
			return 0;

		return ( (uint64_t)(uint32_t)ENTINDEX( pEdict ) << 32 ) |
			(uint32_t)pEdict->serialnumber;
	}

	static void BumpGeneration( void )
	{
		s_Generation++;

		if( s_Generation == 0 )
			s_Generation = 1;
	}

	static size_t RegistryBytes( void )
	{
		size_t total = 0;

		for( const auto &kv : s_Scripts )
			total += kv.second.code.size( );

		return total;
	}

	// Strip an optional "lua/" prefix so both mod-root-relative and lua-root-
	// relative spellings work, then apply the strict shared path rules.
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

	// Walk past C functions and the shared prelude to the first real file
	// chunk. Level 0 is the C function itself; wrapper functions have chunk
	// names starting with '=' and are skipped.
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
		fs::path root( g_LuaDir );

		if( !CurrentScriptSource( L, source ))
			return false;

		return sboxfs::MakeRelativeToLua( root, source.c_str( ), relative );
	}

	static bool RegisterScriptContent( const std::string &relative, const std::string &code )
	{
		if( code.size( ) > sboxfs::kMaxLuaFileSize )
		{
			Log( "AddCSLuaFile: %s is too large (%zu bytes)\n",
				relative.c_str( ), code.size( ));
			return false;
		}

		std::map<std::string, ScriptEntry>::iterator it = s_Scripts.find( relative );

		if( it != s_Scripts.end( ))
		{
			if( it->second.code == code )
				return true;

			it->second.code = code;
			it->second.chunks = (uint16_t)( ( code.size( ) + SBOX_LUASYNC_CHUNK_SIZE - 1 ) /
				SBOX_LUASYNC_CHUNK_SIZE );

			if( it->second.chunks == 0 )
				it->second.chunks = 1;

			BumpGeneration( );
			return true;
		}

		if( s_Scripts.size( ) >= kMaxRegistryScripts )
		{
			Log( "AddCSLuaFile: script registry limit reached (%zu files)\n",
				kMaxRegistryScripts );
			return false;
		}

		if( RegistryBytes( ) + code.size( ) > kMaxRegistryBytes )
		{
			Log( "AddCSLuaFile: script registry size limit reached (%zu bytes)\n",
				kMaxRegistryBytes );
			return false;
		}

		if( s_NextId == 0 )
			return false;

		ScriptEntry entry;
		entry.id = s_NextId++;
		entry.path = relative;
		entry.code = code;
		entry.chunks = (uint16_t)( ( code.size( ) + SBOX_LUASYNC_CHUNK_SIZE - 1 ) /
			SBOX_LUASYNC_CHUNK_SIZE );

		if( entry.chunks == 0 )
			entry.chunks = 1;

		// Lua's short counts are signed on the client side; a 4 MB file needs
		// 23302 chunks, safely below this guard.
		if( entry.chunks > 32767 || s_NextId == 0 )
		{
			Log( "AddCSLuaFile: %s needs too many chunks\n", relative.c_str( ));
			return false;
		}

		s_Scripts[relative] = entry;
		BumpGeneration( );
		return true;
	}

	static bool RegisterScriptFromDisk( const std::string &relative, bool reportError )
	{
		std::string code;
		fs::path root( g_LuaDir );

		if( !sboxfs::ReadExisting( root, relative, code ))
		{
			if( reportError )
				Log( "AddCSLuaFile: cannot read '%s'\n", relative.c_str( ));

			return false;
		}

		return RegisterScriptContent( relative, code );
	}

	static void ScheduleClient( ScriptClient &client, double now )
	{
		if( client.pending_generation == s_Generation )
			return;

		client.pending_generation = s_Generation;
		client.next_send = now + kFirstSendDelay;
	}

	void BindScriptSync( sol::state &lua )
	{
		lua.set_function( "include", []( sol::this_state ts, const std::string &path ) -> bool
		{
			lua_State *L = ts;
			std::string relative;

			if( !NormalizeScriptPath( path, relative ))
			{
				Log( "include: rejected path '%s' (outside lua/)\n", path.c_str( ));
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

			fs::path root( g_LuaDir );

			for( const std::string &candidate : candidates )
			{
				if( candidate.empty( ))
					continue;

				std::string code;
				fs::path absolute;

				if( !sboxfs::ReadExisting( root, candidate, code, &absolute ))
					continue;

				RunString( code, "@" + absolute.string( ));
				return true;
			}

			if( caller.empty( ))
				Log( "include: cannot open '%s'\n", relative.c_str( ));
			else
				Log( "include: cannot open '%s' (from %s)\n", relative.c_str( ),
					caller.c_str( ));

			return false;
		});

		lua.set_function( "AddCSLuaFile", []( sol::this_state ts, sol::variadic_args va ) -> bool
		{
			lua_State *L = ts;
			std::string relative;

			if( va.size( ) == 0 )
			{
				if( !CurrentScriptPath( L, relative ))
				{
					Log( "AddCSLuaFile: no current script; pass a path explicitly\n" );
					return false;
				}
			}
			else if( va.size( ) == 1 && va[0].is<std::string>( ))
			{
				std::string input = va[0].as<std::string>( );

				if( !NormalizeScriptPath( input, relative ))
				{
					Log( "AddCSLuaFile: rejected path '%s' (outside lua/)\n", input.c_str( ));
					return false;
				}
			}
			else
			{
				Log( "AddCSLuaFile: expected a file path or no arguments\n" );
				return false;
			}

			return RegisterScriptFromDisk( relative, true );
		});
	}

	void AutoRegisterScripts( void )
	{
		fs::path root( g_LuaDir );
		std::vector<std::string> shared;
		std::vector<std::string> client;

		sboxfs::CollectLuaDir( root, "autorun", shared );
		sboxfs::CollectLuaDir( root, "autorun/client", client );

		for( const std::string &path : shared )
		{
			if( !RegisterScriptFromDisk( path, false ))
				Log( "warning: cannot auto-register %s\n", path.c_str( ));
		}

		for( const std::string &path : client )
		{
			if( !RegisterScriptFromDisk( path, false ))
				Log( "warning: cannot auto-register %s\n", path.c_str( ));
		}
	}

	// Little-endian serialization of the LuaSync frame formats. The frames are
	// carried as reliable native luanet payloads, so the engine performs
	// fragmentation and netchan backpressure; the game DLL never fills
	// netchan.message with thousands of user messages in one frame.
	static void AppendU8( std::vector<uint8_t> &buf, uint8_t value )
	{
		buf.push_back( value );
	}

	static void AppendU16( std::vector<uint8_t> &buf, uint16_t value )
	{
		buf.push_back( (uint8_t)( value & 0xFF ));
		buf.push_back( (uint8_t)( value >> 8 ));
	}

	static void AppendU32( std::vector<uint8_t> &buf, uint32_t value )
	{
		for( int shift = 0; shift < 32; shift += 8 )
			buf.push_back( (uint8_t)( value >> shift ));
	}

	static void AppendString( std::vector<uint8_t> &buf, const std::string &value )
	{
		buf.insert( buf.end( ), value.begin( ), value.end( ));
		buf.push_back( 0 );
	}

	static void SendSyncFrame( edict_t *pEdict, const std::vector<uint8_t> &buf )
	{
		if( !buf.empty( ))
			SendLuaNetPayload( pEdict, buf.data( ), (int)buf.size( ));
	}

	static void SendFile( edict_t *pEdict, const ScriptEntry &entry )
	{
		std::vector<uint8_t> header;
		header.reserve( 16 + entry.path.size( ));
		AppendU8( header, (uint8_t)SBOX_LUASYNC_FILE );
		AppendU16( header, entry.id );
		AppendU16( header, entry.chunks );
		AppendU32( header, (uint32_t)entry.code.size( ));
		AppendString( header, entry.path );
		SendSyncFrame( pEdict, header );

		for( uint16_t chunk = 0; chunk < entry.chunks; chunk++ )
		{
			size_t offset = (size_t)chunk * SBOX_LUASYNC_CHUNK_SIZE;
			size_t length = entry.code.size( ) - offset;

			if( length > (size_t)SBOX_LUASYNC_CHUNK_SIZE )
				length = SBOX_LUASYNC_CHUNK_SIZE;

			std::vector<uint8_t> frame;
			frame.reserve( 5 + length );
			AppendU8( frame, (uint8_t)SBOX_LUASYNC_CHUNK );
			AppendU16( frame, entry.id );
			AppendU16( frame, chunk );
			frame.insert( frame.end( ), entry.code.begin( ) + offset,
				entry.code.begin( ) + offset + length );
			SendSyncFrame( pEdict, frame );
		}
	}

	static void SendScripts( edict_t *pEdict )
	{
		if( !pEdict || s_Scripts.empty( ))
			return;

		if( s_Scripts.size( ) > 32767 )
		{
			Log( "script sync: too many scripts (%zu)\n", s_Scripts.size( ));
			return;
		}

		for( const auto &kv : s_Scripts )
			SendFile( pEdict, kv.second );

		std::vector<uint8_t> batchEnd;
		batchEnd.reserve( 7 );
		AppendU8( batchEnd, (uint8_t)SBOX_LUASYNC_BATCH_END );
		AppendU16( batchEnd, (uint16_t)s_Scripts.size( ));
		AppendU32( batchEnd, s_Generation );
		SendSyncFrame( pEdict, batchEnd );

		Log( "script sync: sent %zu file(s), generation %u\n",
			s_Scripts.size( ), s_Generation );
	}

	void TickScriptSync( void )
	{
		if( !IsActive( ) || !gpGlobals )
			return;

		double now = gpGlobals->time;

		if( s_ResendAll )
		{
			s_ResendAll = false;

			for( int i = 1; i <= gpGlobals->maxClients; i++ )
			{
				edict_t *pEdict = INDEXENT( i );

				if( !pEdict || pEdict->free || !pEdict->pvPrivateData )
					continue;

				ScriptClient &client = s_Clients[ClientKey( pEdict )];
				client.index = ENTINDEX( pEdict );
				client.serial = pEdict->serialnumber;
				ScheduleClient( client, now );
			}
		}

		for( auto it = s_Clients.begin( ); it != s_Clients.end( ); )
		{
			ScriptClient &client = it->second;
			edict_t *pEdict = INDEXENT( client.index );

			if( !pEdict || pEdict->free || pEdict->serialnumber != client.serial ||
			    !pEdict->pvPrivateData )
			{
				// A spawned player that disconnected without a callback is
				// cleaned up here as well.
				if( !pEdict || pEdict->free || pEdict->serialnumber != client.serial )
					it = s_Clients.erase( it );
				else
					++it;
				continue;
			}

			if( client.pending_generation == 0 && client.sent_generation != s_Generation )
				ScheduleClient( client, now );

			// Scripts changed while a batch was queued: start over with the
			// new generation instead of retrying the stale one.
			if( client.pending_generation != 0 && client.pending_generation != s_Generation )
				ScheduleClient( client, now );

			// One complete batch, exactly once. The reliable luanet transport
			// handles retransmission and fragmentation; the old blind 3x
			// resend only generated duplicate traffic.
			if( client.pending_generation != 0 && now >= client.next_send )
			{
				SendScripts( pEdict );
				client.sent_generation = s_Generation;
				client.pending_generation = 0;
			}

			++it;
		}
	}

	void OnPlayerSpawnSync( edict_t *pEdict )
	{
		if( !IsActive( ) || !pEdict || pEdict->free || !gpGlobals )
			return;

		SyncNetworkStringsToClient( pEdict );

		uint64_t key = ClientKey( pEdict );
		ScriptClient &client = s_Clients[key];

		client.index = ENTINDEX( pEdict );
		client.serial = pEdict->serialnumber;

		if( client.sent_generation != s_Generation )
			ScheduleClient( client, gpGlobals->time );
	}

	void OnPlayerDisconnectedSync( edict_t *pEdict )
	{
		if( pEdict )
			s_Clients.erase( ClientKey( pEdict ));
	}

	void ResendScripts( void )
	{
		s_ResendAll = true;
	}

	void ShutdownScriptSync( void )
	{
		s_Scripts.clear( );
		s_Clients.clear( );
		s_Generation = 1;
		s_NextId = 1;
		s_ResendAll = false;
	}
}
