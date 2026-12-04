// Shared sol2 binding helpers for Sandbox Lua net.* bitbuffer API.
//
// Each realm (server: sboxlua, client: sboxluacl) includes this header with its
// own Entity/QAngle types and Log function.

#pragma once

#include "lua_bitbuf.h"

#include <cstdint>
#include <string>
#include <vector>

namespace sboxnet
{
	enum : uint8_t
	{
		kTagNil = 0,
		kTagBool = 1,
		kTagNumber = 2,
		kTagString = 3,
		kTagVector = 4,
		kTagAngle = 5,
		kTagEntity = 6,
		kTagTable = 7,
	};

	const int kMaxTableDepth = 16;
	const int kMaxTableElements = 4096;

	// Wire packet header:
	//   uint16_t channelId (0 = control: network string registry sync)
	//   uint32_t payloadBits (exact bit length of payload following this header)
	//   ...payload bits...
	const size_t kWireHeaderBits = 16 + 32;

	// Reserved channel used by the LuaSync script transfer. It never appears
	// in the network-string registry, so the registry is capped below it.
	const uint16_t kLuaSyncChannel = 0xFFFF;
	const uint16_t kMaxNetworkStringId = 0xFFFE;

	// Sanity bounds for the Lua net.* API. A payload is length-prefixed with
	// 16 bits, so 65535 bytes is the hard maximum; unreliable frames must fit
	// a single netchan datagram.
	const size_t kMaxLuaNetPayloadBytes = 65535;
	const size_t kMaxUnreliablePayloadBytes = 1100;

	template <typename AngleT, typename EntityT>
	bool WriteLuaValue( BitWriter &w, const sol::object &obj, int depth, int &elements,
		void (*log_fn)( const char *fmt, ... ))
	{
		if( elements >= kMaxTableElements )
		{
			if( log_fn )
				log_fn( "net.WriteTable: element limit (%d) exceeded\n", kMaxTableElements );
			w.SetError( );
			return false;
		}

		if( !obj.valid( ) || obj.get_type( ) == sol::type::nil )
		{
			w.WriteUInt( kTagNil, 4 );
			return true;
		}

		if( obj.is<bool>( ))
		{
			w.WriteUInt( kTagBool, 4 );
			w.WriteBool( obj.as<bool>( ));
			return true;
		}

		if( obj.is<double>( ))
		{
			w.WriteUInt( kTagNumber, 4 );
			w.WriteDouble( obj.as<double>( ));
			return true;
		}

		if( obj.is<std::string>( ))
		{
			w.WriteUInt( kTagString, 4 );
			w.WriteString( obj.as<std::string>( ));
			return true;
		}

		if( obj.is<Vector>( ))
		{
			const Vector &v = obj.as<const Vector &>( );
			w.WriteUInt( kTagVector, 4 );
			w.WriteVector( v.x, v.y, v.z );
			return true;
		}

		if( obj.is<AngleT>( ))
		{
			const AngleT &a = obj.as<const AngleT &>( );
			w.WriteUInt( kTagAngle, 4 );
			w.WriteAngle( a.x, a.y, a.z );
			return true;
		}

		if( obj.is<EntityT>( ))
		{
			const EntityT &ent = obj.as<const EntityT &>( );
			w.WriteUInt( kTagEntity, 4 );
			w.WriteEntity( ent.index, ent.serial );
			return true;
		}

		if( obj.is<sol::table>( ))
		{
			if( depth >= kMaxTableDepth )
			{
				if( log_fn )
					log_fn( "net.WriteTable: depth limit (%d) exceeded\n", kMaxTableDepth );
				w.SetError( );
				return false;
			}

			sol::table tbl = obj.as<sol::table>( );
			w.WriteUInt( kTagTable, 4 );

			for( const auto &kv : tbl )
			{
				if( elements >= kMaxTableElements )
				{
					if( log_fn )
						log_fn( "net.WriteTable: element limit (%d) exceeded\n", kMaxTableElements );
					w.SetError( );
					return false;
				}

				// Skip unsupported key/value types cleanly rather than corrupting the stream
				sol::type kt = kv.first.get_type( );
				sol::type vt = kv.second.get_type( );
				if( kt == sol::type::function || kt == sol::type::thread ||
				    vt == sol::type::function || vt == sol::type::thread )
					continue;

				elements++;
				w.WriteBit( true );
				if( !WriteLuaValue<AngleT, EntityT>( w, kv.first, depth + 1, elements, log_fn ))
					return false;
				if( !WriteLuaValue<AngleT, EntityT>( w, kv.second, depth + 1, elements, log_fn ))
					return false;
			}

			w.WriteBit( false );
			return true;
		}

		w.WriteUInt( kTagNil, 4 );
		return true;
	}

	template <typename AngleT, typename EntityT>
	sol::object ReadLuaValue( lua_State *L, BitReader &r, int depth, int &elements )
	{
		if( r.Overflow( ) || elements > kMaxTableElements )
			return sol::make_object( L, sol::nil );

		uint32_t tag = r.ReadUInt( 4 );
		if( r.Overflow( ))
			return sol::make_object( L, sol::nil );

		switch( tag )
		{
		case kTagNil:
			return sol::make_object( L, sol::nil );
		case kTagBool:
			return sol::make_object( L, r.ReadBool( ));
		case kTagNumber:
			return sol::make_object( L, r.ReadDouble( ));
		case kTagString:
			return sol::make_object( L, r.ReadString( ));
		case kTagVector:
		{
			float x, y, z;
			r.ReadVector( x, y, z );
			return r.Overflow( ) ? sol::make_object( L, sol::nil )
				: sol::make_object( L, Vector( x, y, z ));
		}
		case kTagAngle:
		{
			float p, y, roll;
			r.ReadAngle( p, y, roll );
			return r.Overflow( ) ? sol::make_object( L, sol::nil )
				: sol::make_object( L, AngleT( p, y, roll ));
		}
		case kTagEntity:
		{
			int idx = 0, serial = 0;
			r.ReadEntity( idx, serial );
			if( r.Overflow( ))
				return sol::make_object( L, sol::nil );
			return sol::make_object( L, EntityT( idx, serial ));
		}
		case kTagTable:
		{
			if( depth >= kMaxTableDepth )
				return sol::make_object( L, sol::nil );

			sol::table tbl( L, sol::create );

			while( !r.Overflow( ))
			{
				bool has_entry = r.ReadBit( );
				if( r.Overflow( ) || !has_entry )
					break;

				if( ++elements > kMaxTableElements )
					break;

				sol::object k = ReadLuaValue<AngleT, EntityT>( L, r, depth + 1, elements );
				sol::object v = ReadLuaValue<AngleT, EntityT>( L, r, depth + 1, elements );

				if( r.Overflow( ))
					break;

				if( k.valid( ) && k.get_type( ) != sol::type::nil )
					tbl[k] = v;
			}

			return tbl;
		}
		default:
			return sol::make_object( L, sol::nil );
		}
	}
}
