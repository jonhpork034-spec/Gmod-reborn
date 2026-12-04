// Shared sol2 bindings for the net.Write* / net.Read* half of the API.
//
// Server and client use different entity handle types (SBoxLuaEntity vs
// SBoxLuaClEntity), so the bindings are templated. Everything else — bounds
// checks, length-prefixed strings, table limits — lives here once.

#pragma once

#include "lua_net_shared.h"

#include <cstddef>
#include <cstdint>
#include <string>

namespace sboxnet
{
	struct NetIOContext
	{
		BitWriter &writer;
		const BitReader *&reader;
		bool &writing;
		void ( *log )( const char *fmt, ... );

		bool RequireWriter( const char *fn ) const
		{
			if( !writing )
			{
				log( "%s: called without active net.Start\n", fn );
				return false;
			}
			return true;
		}

		BitReader *RequireReader( const char *fn ) const
		{
			if( !reader )
			{
				log( "%s: called outside net.Receive callback\n", fn );
				return nullptr;
			}
			return const_cast<BitReader *>( reader );
		}
	};

	template <typename AngleT, typename EntityT>
	void BindNetIO( sol::table &net, NetIOContext ctx )
	{
		net.set_function( "BytesWritten", [ctx]( void ) -> size_t
		{
			return ( ctx.writing && !ctx.writer.Error( )) ? ctx.writer.ByteSize( ) : 0;
		});

		net.set_function( "WriteBit", [ctx]( bool v ) { if( ctx.RequireWriter( "net.WriteBit" )) ctx.writer.WriteBit( v ); });
		net.set_function( "WriteBool", [ctx]( bool v ) { if( ctx.RequireWriter( "net.WriteBool" )) ctx.writer.WriteBool( v ); });
		net.set_function( "WriteInt", [ctx]( int32_t v, int bits )
		{
			if( !ctx.RequireWriter( "net.WriteInt" ))
				return;
			if( bits <= 0 || bits > 32 )
			{
				ctx.log( "net.WriteInt: bits %d outside 1..32\n", bits );
				ctx.writer.SetError( );
				return;
			}
			ctx.writer.WriteInt( v, bits );
		});
		net.set_function( "WriteUInt", [ctx]( uint32_t v, int bits )
		{
			if( !ctx.RequireWriter( "net.WriteUInt" ))
				return;
			if( bits <= 0 || bits > 32 )
			{
				ctx.log( "net.WriteUInt: bits %d outside 1..32\n", bits );
				ctx.writer.SetError( );
				return;
			}
			ctx.writer.WriteUInt( v, bits );
		});
		net.set_function( "WriteFloat", [ctx]( float v ) { if( ctx.RequireWriter( "net.WriteFloat" )) ctx.writer.WriteFloat( v ); });
		net.set_function( "WriteDouble", [ctx]( double v ) { if( ctx.RequireWriter( "net.WriteDouble" )) ctx.writer.WriteDouble( v ); });
		net.set_function( "WriteString", [ctx]( const std::string &s ) { if( ctx.RequireWriter( "net.WriteString" )) ctx.writer.WriteString( s ); });
		net.set_function( "WriteData", [ctx]( const std::string &data, sol::optional<size_t> len )
		{
			if( !ctx.RequireWriter( "net.WriteData" ))
				return;
			size_t n = len.value_or( data.size( ));
			if( n > data.size( ))
				n = data.size( );
			ctx.writer.WriteData( data.data( ), n );
		});
		net.set_function( "WriteVector", [ctx]( const Vector &v ) { if( ctx.RequireWriter( "net.WriteVector" )) ctx.writer.WriteVector( v.x, v.y, v.z ); });
		net.set_function( "WriteAngle", [ctx]( const AngleT &a ) { if( ctx.RequireWriter( "net.WriteAngle" )) ctx.writer.WriteAngle( a.x, a.y, a.z ); });
		net.set_function( "WriteEntity", [ctx]( const sol::object &obj )
		{
			if( !ctx.RequireWriter( "net.WriteEntity" ))
				return;
			if( obj.is<EntityT>( ))
			{
				const EntityT &e = obj.as<const EntityT &>( );
				ctx.writer.WriteEntity( e.index, e.serial );
			}
			else
			{
				ctx.writer.WriteEntity( 0, 0 );
			}
		});
		net.set_function( "WriteTable", [ctx]( const sol::table &tbl )
		{
			if( !ctx.RequireWriter( "net.WriteTable" ))
				return;
			int elements = 0;
			if( !WriteLuaValue<AngleT, EntityT>( ctx.writer, tbl, 0, elements, ctx.log ))
				ctx.writer.SetError( );
		});

		net.set_function( "ReadBit", [ctx]( void ) -> bool { auto *r = ctx.RequireReader( "net.ReadBit" ); return r ? r->ReadBit( ) : false; });
		net.set_function( "ReadBool", [ctx]( void ) -> bool { auto *r = ctx.RequireReader( "net.ReadBool" ); return r ? r->ReadBool( ) : false; });
		net.set_function( "ReadInt", [ctx]( int bits ) -> int32_t
		{
			auto *r = ctx.RequireReader( "net.ReadInt" );
			if( !r )
				return 0;
			if( bits <= 0 || bits > 32 )
				ctx.log( "net.ReadInt: bits %d outside 1..32\n", bits );
			return r->ReadInt( bits );
		});
		net.set_function( "ReadUInt", [ctx]( int bits ) -> uint32_t
		{
			auto *r = ctx.RequireReader( "net.ReadUInt" );
			if( !r )
				return 0;
			if( bits <= 0 || bits > 32 )
				ctx.log( "net.ReadUInt: bits %d outside 1..32\n", bits );
			return r->ReadUInt( bits );
		});
		net.set_function( "ReadFloat", [ctx]( void ) -> float { auto *r = ctx.RequireReader( "net.ReadFloat" ); return r ? r->ReadFloat( ) : 0.0f; });
		net.set_function( "ReadDouble", [ctx]( void ) -> double { auto *r = ctx.RequireReader( "net.ReadDouble" ); return r ? r->ReadDouble( ) : 0.0; });
		net.set_function( "ReadString", [ctx]( void ) -> std::string { auto *r = ctx.RequireReader( "net.ReadString" ); return r ? r->ReadString( ) : std::string( ); });
		net.set_function( "ReadData", [ctx]( size_t len ) -> std::string
		{
			auto *r = ctx.RequireReader( "net.ReadData" );
			if( !r || len == 0 )
				return std::string( );

			// Bound before len * 8 so a hostile length cannot overflow.
			if( len > kMaxLuaNetPayloadBytes || r->BitsLeft( ) < len * 8 )
			{
				ctx.log( "net.ReadData: length %zu outside payload bounds\n", len );
				r->ReadData( nullptr, len );
				return std::string( );
			}

			std::string out( len, '\0' );
			if( !r->ReadData( &out[0], len ))
				return std::string( );
			return out;
		});
		net.set_function( "ReadVector", [ctx]( void ) -> Vector
		{
			auto *r = ctx.RequireReader( "net.ReadVector" );
			if( !r )
				return Vector( 0, 0, 0 );
			float x = 0, y = 0, z = 0;
			r->ReadVector( x, y, z );
			return Vector( x, y, z );
		});
		net.set_function( "ReadAngle", [ctx]( void ) -> AngleT
		{
			auto *r = ctx.RequireReader( "net.ReadAngle" );
			if( !r )
				return AngleT( );
			float p = 0, y = 0, roll = 0;
			r->ReadAngle( p, y, roll );
			return AngleT( p, y, roll );
		});
		net.set_function( "ReadEntity", [ctx]( sol::this_state s ) -> sol::object
		{
			lua_State *L = s.lua_state( );
			auto *r = ctx.RequireReader( "net.ReadEntity" );
			if( !r )
				return sol::make_object( L, sol::nil );
			int idx = 0, serial = 0;
			r->ReadEntity( idx, serial );
			if( r->Overflow( ) || idx <= 0 )
				return sol::make_object( L, sol::nil );
			EntityT ent( idx, serial );
			if( !ent.IsValid( ))
				return sol::make_object( L, sol::nil );
			return sol::make_object( L, ent );
		});
		net.set_function( "ReadTable", [ctx]( sol::this_state s ) -> sol::object
		{
			lua_State *L = s.lua_state( );
			auto *r = ctx.RequireReader( "net.ReadTable" );
			if( !r )
				return sol::make_object( L, sol::nil );
			int elements = 0;
			return ReadLuaValue<AngleT, EntityT>( L, *r, 0, elements );
		});
	}
}
