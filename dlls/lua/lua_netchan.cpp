// Server-side net.* library and util.AddNetworkString over native svc_luanet/clc_luanet.

#include "lua_internal.h"
#include "lua_ents.h"
#include "lua_net_shared.h"
#include "lua_net_bindings.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

namespace sboxlua
{
	static const uint16_t kControlChannel = 0;
	static const uint8_t kCtrlDefineString = 1;
	static const uint8_t kCtrlResetAll = 2;

	static std::unordered_map<std::string, uint16_t> s_NameToId;
	static std::unordered_map<uint16_t, std::string> s_IdToName;
	static uint16_t s_NextChannelId = 1;

	static std::unordered_map<std::string, sol::protected_function> s_Receivers;
	static bool s_CallbackRegistered = false;

	// Active outgoing message builder
	static bool s_Writing = false;
	static uint16_t s_WriteChannelId = 0;
	static bool s_WriteReliable = true;
	static sboxnet::BitWriter s_Writer;

	// Active incoming message reader (valid during net.Receive callback)
	static const sboxnet::BitReader *s_Reader = nullptr;

	static void SendRawPacket( edict_t *pClient, uint16_t channel_id, const sboxnet::BitWriter &payload, bool reliable )
	{
		if( !g_engfuncs.pfnLuaNetSend )
			return;

		uint32_t payload_bits = (uint32_t)payload.BitPos( );
		sboxnet::BitWriter frame( 8 + payload.ByteSize( ));
		frame.WriteUInt( channel_id, 16 );
		frame.WriteUInt( payload_bits, 32 );
		if( payload.ByteSize( ) > 0 )
			frame.WriteData( payload.Data( ), payload.ByteSize( ));

		if( !g_engfuncs.pfnLuaNetSend( pClient, frame.Data( ), (int)frame.ByteSize( ),
			reliable ? 1 : 0 ))
		{
			Log( "net: transport rejected %d-byte frame on channel %u\n",
				(int)frame.ByteSize( ), (unsigned)channel_id );
		}
	}

	// LuaSync frames ride the same native transport as net.*, so the engine
	// handles fragmentation and netchan backpressure instead of the game DLL
	// writing thousands of user messages into netchan.message at once.
	void SendLuaNetPayload( edict_t *pClient, const void *pData, int iBytes )
	{
		if( !pData || iBytes <= 0 || !g_engfuncs.pfnLuaNetSend )
			return;

		sboxnet::BitWriter payload( (size_t)iBytes );
		payload.WriteData( pData, (size_t)iBytes );
		SendRawPacket( pClient, sboxnet::kLuaSyncChannel, payload, true );
	}

	static void SendStringDef( edict_t *pClient, uint16_t id, const std::string &name )
	{
		sboxnet::BitWriter w( 64 );
		w.WriteUInt( kCtrlDefineString, 8 );
		w.WriteUInt( id, 16 );
		w.WriteString( name );
		SendRawPacket( pClient, kControlChannel, w, true );
	}

	static void SendResetControl( edict_t *pClient )
	{
		sboxnet::BitWriter w( 16 );
		w.WriteUInt( kCtrlResetAll, 8 );
		SendRawPacket( pClient, kControlChannel, w, true );
	}

	static uint16_t RegisterNetworkString( const std::string &name )
	{
		if( name.empty( ) || name.size( ) > 256 ||
		    s_NextChannelId >= sboxnet::kMaxNetworkStringId )
			return 0;

		auto it = s_NameToId.find( name );
		if( it != s_NameToId.end( ))
			return it->second;

		if( s_NextChannelId == 0 )
			return 0;

		uint16_t id = s_NextChannelId++;
		s_NameToId[name] = id;
		s_IdToName[id] = name;

		SendStringDef( nullptr, id, name );
		return id;
	}

	void SyncNetworkStringsToClient( edict_t *pEdict )
	{
		if( !pEdict || pEdict->free )
			return;

		SendResetControl( pEdict );
		for( const auto &kv : s_IdToName )
			SendStringDef( pEdict, kv.first, kv.second );
	}

	static void OnServerLuaNetReceive( edict_t *pClient, const void *pData, int iBytes )
	{
		if( !IsActive( ) || !g_pState || !pClient || pClient->free || !pData || iBytes < 6 )
			return;

		sboxnet::BitReader header( (const uint8_t *)pData, (size_t)iBytes * 8 );
		uint16_t channel_id = (uint16_t)header.ReadUInt( 16 );
		uint32_t payload_bits = header.ReadUInt( 32 );

		// The LuaSync channel is server -> client only.
		if( header.Overflow( ) || channel_id == kControlChannel ||
		    channel_id == sboxnet::kLuaSyncChannel )
			return;

		size_t avail_bits = (size_t)iBytes * 8 - sboxnet::kWireHeaderBits;
		if( (size_t)payload_bits > avail_bits )
			return;

		auto name_it = s_IdToName.find( channel_id );
		if( name_it == s_IdToName.end( ))
			return;

		auto cb_it = s_Receivers.find( name_it->second );
		if( cb_it == s_Receivers.end( ) || !cb_it->second.valid( ))
			return;

		const uint8_t *payload_ptr = (const uint8_t *)pData + ( sboxnet::kWireHeaderBits / 8 );
		sboxnet::BitReader reader( payload_ptr, (size_t)payload_bits );
		const sboxnet::BitReader *prev_reader = s_Reader;
		s_Reader = &reader;

		std::string ctx = "net.Receive(" + name_it->second + ")";
		SBoxLuaEntity ply( ENTINDEX( pClient ), pClient->serialnumber );
		// GMod-compatible: the callback receives the payload length in bytes.
		CallProtected( ctx.c_str( ), cb_it->second, (int)( payload_bits / 8 ), ply );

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

	// net.Send/SendOmit/Broadcast: refuse to emit a corrupted writer and
	// enforce the single-datagram bound for unreliable messages.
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

	static std::vector<edict_t *> CollectTargetEdicts( const sol::object &target )
	{
		std::vector<edict_t *> out;

		if( target.is<SBoxLuaEntity>( ))
		{
			edict_t *e = target.as<const SBoxLuaEntity &>( ).Edict( );
			if( e && FBitSet( e->v.flags, FL_CLIENT ))
				out.push_back( e );
		}
		else if( target.is<sol::table>( ))
		{
			sol::table tbl = target.as<sol::table>( );
			for( const auto &kv : tbl )
			{
				if( kv.second.is<SBoxLuaEntity>( ))
				{
					edict_t *e = kv.second.as<const SBoxLuaEntity &>( ).Edict( );
					if( e && FBitSet( e->v.flags, FL_CLIENT ) &&
					    std::find( out.begin( ), out.end( ), e ) == out.end( ))
						out.push_back( e );
				}
			}
		}

		return out;
	}

	void BindNetChannel( sol::state &lua )
	{
		if( !s_CallbackRegistered && g_engfuncs.pfnLuaNetRegister )
		{
			g_engfuncs.pfnLuaNetRegister( OnServerLuaNetReceive );
			s_CallbackRegistered = true;
		}

		sol::table util = lua["util"].get<sol::object>( ).is<sol::table>( )
			? lua["util"].get<sol::table>( )
			: lua.create_named_table( "util" );

		util.set_function( "AddNetworkString", []( const std::string &name ) -> uint16_t
		{
			return RegisterNetworkString( name );
		});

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

		net.set_function( "Send", []( const sol::object &target )
		{
			if( !ValidateWriter( "net.Send" ))
				return;

			std::vector<edict_t *> clients = CollectTargetEdicts( target );
			for( edict_t *e : clients )
				SendRawPacket( e, s_WriteChannelId, s_Writer, s_WriteReliable );

			s_Writing = false;
			s_Writer.Clear( );
		});

		net.set_function( "SendOmit", []( const sol::object &omit )
		{
			if( !ValidateWriter( "net.SendOmit" ) || !gpGlobals )
				return;

			std::vector<edict_t *> omitted = CollectTargetEdicts( omit );
			for( int i = 1; i <= gpGlobals->maxClients; i++ )
			{
				edict_t *e = INDEXENT( i );
				if( !e || e->free || !e->pvPrivateData )
					continue;

				bool skip = false;
				for( edict_t *o : omitted )
				{
					if( o == e )
					{
						skip = true;
						break;
					}
				}
				if( !skip )
					SendRawPacket( e, s_WriteChannelId, s_Writer, s_WriteReliable );
			}

			s_Writing = false;
			s_Writer.Clear( );
		});

		net.set_function( "Broadcast", []( void )
		{
			if( !ValidateWriter( "net.Broadcast" ))
				return;

			SendRawPacket( nullptr, s_WriteChannelId, s_Writer, s_WriteReliable );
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
		sboxnet::BindNetIO<SBoxLuaQAngle, SBoxLuaEntity>( net, io );
	}

	void ShutdownNetChannel( void )
	{
		s_Receivers.clear( );
		s_NameToId.clear( );
		s_IdToName.clear( );
		s_NextChannelId = 1;
		s_Writing = false;
		s_WriteChannelId = 0;
		s_Writer.Clear( );
		s_Reader = nullptr;
		SendResetControl( nullptr );
	}
}
