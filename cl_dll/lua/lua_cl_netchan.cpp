// Client-side net.* library and SBoxLuaClEntity handle over native svc_luanet/clc_luanet.

#include "lua_cl_internal.h"
#include "lua_cl_math.h"
#include "lua_net_shared.h"
#include "lua_net_bindings.h"

#include "cl_entity.h"

#include <cstdint>
#include <cstring>
#include <string>
#include <unordered_map>

static const int kLuaClMaxEntities = 4096;
static int g_LuaClEntitySerial[kLuaClMaxEntities];
static bool g_LuaClEntitySerialSet[kLuaClMaxEntities];

static void SBoxLuaClResetEntitySerials( void )
{
	memset( g_LuaClEntitySerial, 0, sizeof( g_LuaClEntitySerial ));
	memset( g_LuaClEntitySerialSet, 0, sizeof( g_LuaClEntitySerialSet ));
}

static void SBoxLuaClRememberEntitySerial( int index, int serial )
{
	if( index > 0 && index < kLuaClMaxEntities )
	{
		g_LuaClEntitySerial[index] = serial;
		g_LuaClEntitySerialSet[index] = true;
	}
}

struct SBoxLuaClEntity
{
	int index;
	int serial;

	SBoxLuaClEntity( void ) : index( 0 ), serial( 0 ) {}
	SBoxLuaClEntity( int i, int s ) : index( i ), serial( s )
	{
		SBoxLuaClRememberEntitySerial( i, s );
	}

	cl_entity_t *Entity( void ) const
	{
		if( index <= 0 || !gEngfuncs.GetEntityByIndex )
			return nullptr;
		cl_entity_t *ent = gEngfuncs.GetEntityByIndex( index );
		if( !ent || ent->index != index )
			return nullptr;
		return ent;
	}

	bool IsValid( void ) const
	{
		// cl_entity_t has no server serial, so remember the serial carried by
		// the last WriteEntity/ReadEntity for this index and use it to reject
		// stale handles after a slot is reused.
		return index > 0 && index < kLuaClMaxEntities &&
			g_LuaClEntitySerialSet[index] && g_LuaClEntitySerial[index] == serial &&
			Entity( ) != nullptr;
	}

	int GetIndex( void ) const { return index; }
	int GetSerial( void ) const { return serial; }

	Vector GetPos( void ) const
	{
		cl_entity_t *ent = Entity( );
		return ent ? Vector( ent->origin ) : Vector( 0, 0, 0 );
	}

	SBoxLuaClQAngle GetAngles( void ) const
	{
		cl_entity_t *ent = Entity( );
		return ent ? SBoxLuaClQAngle( ent->angles.x, ent->angles.y, ent->angles.z ) : SBoxLuaClQAngle( );
	}
};

namespace sboxluacl
{
	static const uint16_t kControlChannel = 0;
	static const uint8_t kCtrlDefineString = 1;
	static const uint8_t kCtrlResetAll = 2;

	static std::unordered_map<std::string, uint16_t> s_NameToId;
	static std::unordered_map<uint16_t, std::string> s_IdToName;
	static std::unordered_map<std::string, sol::protected_function> s_Receivers;
	static bool s_CallbackRegistered = false;

	static bool s_Writing = false;
	static uint16_t s_WriteChannelId = 0;
	static bool s_WriteReliable = true;
	static sboxnet::BitWriter s_Writer;

	static const sboxnet::BitReader *s_Reader = nullptr;

	static void HandleControlPacket( sboxnet::BitReader &r )
	{
		uint8_t op = (uint8_t)r.ReadUInt( 8 );
		if( r.Overflow( ))
			return;

		if( op == kCtrlResetAll )
		{
			s_NameToId.clear( );
			s_IdToName.clear( );
		}
		else if( op == kCtrlDefineString )
		{
			uint16_t id = (uint16_t)r.ReadUInt( 16 );
			std::string name = r.ReadString( );
			if( !r.Overflow( ) && id != kControlChannel && !name.empty( ))
			{
				s_NameToId[name] = id;
				s_IdToName[id] = name;
			}
		}
	}

	static void OnClientLuaNetReceive( const void *pData, int iBytes )
	{
		if( !pData || iBytes < 6 )
			return;

		sboxnet::BitReader header( (const uint8_t *)pData, (size_t)iBytes * 8 );
		uint16_t channel_id = (uint16_t)header.ReadUInt( 16 );
		uint32_t payload_bits = header.ReadUInt( 32 );

		if( header.Overflow( ))
			return;

		size_t avail_bits = (size_t)iBytes * 8 - sboxnet::kWireHeaderBits;
		if( (size_t)payload_bits > avail_bits )
			return;

		const uint8_t *payload_ptr = (const uint8_t *)pData + ( sboxnet::kWireHeaderBits / 8 );
		sboxnet::BitReader reader( payload_ptr, (size_t)payload_bits );

		if( channel_id == kControlChannel )
		{
			HandleControlPacket( reader );
			return;
		}

		// LuaSync is server -> client only and must work while the client
		// state is being (re)created for a new batch.
		if( channel_id == sboxnet::kLuaSyncChannel )
		{
			if(( payload_bits & 7 ) == 0 )
				SBox_LuaClHandleSyncPayload( payload_ptr, (int)( payload_bits >> 3 ));
			return;
		}

		if( !IsActive( ) || !g_pState )
			return;

		auto name_it = s_IdToName.find( channel_id );
		if( name_it == s_IdToName.end( ))
			return;

		auto cb_it = s_Receivers.find( name_it->second );
		if( cb_it == s_Receivers.end( ) || !cb_it->second.valid( ))
			return;

		const sboxnet::BitReader *prev_reader = s_Reader;
		s_Reader = &reader;

		std::string ctx = "net.Receive(" + name_it->second + ")";
		// GMod-compatible: the callback receives the payload length in bytes.
		CallProtected( ctx.c_str( ), cb_it->second, (int)( payload_bits / 8 ));

		s_Reader = prev_reader;
	}

	static bool RequireWriter( const char *fn )
	{
		if( !s_Writing )
		{
			Log( "%s: called without active net.Start\n", fn );
			return false;
		}
		return true;
	}

	// net.SendToServer: refuse to emit a corrupted writer and enforce the
	// single-datagram bound for unreliable messages.
	static bool ValidateWriter( const char *fn )
	{
		if( !RequireWriter( fn ))
			return false;

		if( s_Writer.Error( ))
		{
			Log( "%s: write error, message not sent\n", fn );
			s_Writing = false;
			s_Writer.Clear( );
			return false;
		}

		if( !s_WriteReliable && s_Writer.ByteSize( ) > sboxnet::kMaxUnreliablePayloadBytes )
		{
			Log( "%s: unreliable payload too large (%zu > %zu)\n", fn,
				s_Writer.ByteSize( ), sboxnet::kMaxUnreliablePayloadBytes );
			s_Writing = false;
			s_Writer.Clear( );
			return false;
		}

		return true;
	}

	void RegisterNetHook( void )
	{
		if( !s_CallbackRegistered && gEngfuncs.pfnLuaNetRegister )
		{
			gEngfuncs.pfnLuaNetRegister( OnClientLuaNetReceive );
			s_CallbackRegistered = true;
		}
	}

	void ResetNetRegistry( void )
	{
		s_NameToId.clear( );
		s_IdToName.clear( );
		SBoxLuaClResetEntitySerials( );
	}

	void BindNetChannel( sol::state &lua )
	{
		RegisterNetHook( );

		// Bind Entity before net.* so sol2 registers the metatable cleanly
		lua.new_usertype<SBoxLuaClEntity>( "Entity",
			sol::no_constructor,
			"IsValid", &SBoxLuaClEntity::IsValid,
			"GetIndex", &SBoxLuaClEntity::GetIndex,
			"GetSerial", &SBoxLuaClEntity::GetSerial,
			"GetPos", &SBoxLuaClEntity::GetPos,
			"GetAngles", &SBoxLuaClEntity::GetAngles,
			sol::meta_function::equal_to, []( const SBoxLuaClEntity &a, const SBoxLuaClEntity &b ) -> bool
			{
				return a.index == b.index && a.serial == b.serial;
			},
			sol::meta_function::to_string, []( const SBoxLuaClEntity &e ) -> std::string
			{
				char buf[64];
				snprintf( buf, sizeof( buf ), "Entity(%d:%d)", e.index, e.serial );
				return std::string( buf );
			}
		);

		sol::table util = lua["util"].get<sol::object>( ).is<sol::table>( )
			? lua["util"].get<sol::table>( )
			: lua.create_named_table( "util" );

		util.set_function( "NetworkStringToID", []( const std::string &name ) -> uint16_t
		{
			auto it = s_NameToId.find( name );
			return ( it != s_NameToId.end( )) ? it->second : 0;
		});

		util.set_function( "NetworkIDToString", []( uint16_t id ) -> sol::object
		{
			if( !g_pState )
				return sol::nil;
			auto it = s_IdToName.find( id );
			if( it == s_IdToName.end( ))
				return sol::nil;
			return sol::make_object( *g_pState, it->second );
		});

		sol::table net = lua.create_named_table( "net" );

		net.set_function( "Start", []( sol::this_state s, const std::string &name, sol::optional<bool> unreliable )
		{
			lua_State *L = s.lua_state( );
			auto it = s_NameToId.find( name );
			if( it == s_NameToId.end( ))
			{
				s_Writing = false;
				luaL_error( L, "net.Start: unregistered network string '%s'", name.c_str( ));
				return;
			}

			s_Writing = true;
			s_WriteChannelId = it->second;
			s_WriteReliable = !unreliable.value_or( false );
			s_Writer.Clear( );
		});

		net.set_function( "SendToServer", []( void )
		{
			if( !ValidateWriter( "net.SendToServer" ))
				return;

			if( gEngfuncs.pfnLuaNetSend )
			{
				uint32_t payload_bits = (uint32_t)s_Writer.BitPos( );
				sboxnet::BitWriter frame( 8 + s_Writer.ByteSize( ));
				frame.WriteUInt( s_WriteChannelId, 16 );
				frame.WriteUInt( payload_bits, 32 );
				if( s_Writer.ByteSize( ) > 0 )
					frame.WriteData( s_Writer.Data( ), s_Writer.ByteSize( ));

				if( !gEngfuncs.pfnLuaNetSend( frame.Data( ), (int)frame.ByteSize( ),
					s_WriteReliable ? 1 : 0 ))
				{
					Log( "net: transport rejected %d-byte frame on channel %u\n",
						(int)frame.ByteSize( ), (unsigned)s_WriteChannelId );
				}
			}

			s_Writing = false;
			s_Writer.Clear( );
		});

		net.set_function( "Receive", []( const std::string &name, sol::object fn )
		{
			if( !fn.valid( ) || fn.get_type( ) == sol::type::nil )
			{
				s_Receivers.erase( name );
				return;
			}
			if( fn.is<sol::protected_function>( ))
				s_Receivers[name] = fn.as<sol::protected_function>( );
		});

		sboxnet::NetIOContext io = { s_Writer, s_Reader, s_Writing, Log };
		sboxnet::BindNetIO<SBoxLuaClQAngle, SBoxLuaClEntity>( net, io );
	}

	void ShutdownNetChannel( void )
	{
		s_Receivers.clear( );
		s_Writing = false;
		s_WriteChannelId = 0;
		s_Writer.Clear( );
		s_Reader = nullptr;
		// Name -> id mappings intentionally survive a Lua state reload; only
		// ResetNetRegistry() (disconnect / explicit reset) clears them.
		SBoxLuaClResetEntitySerials( );
	}
}
