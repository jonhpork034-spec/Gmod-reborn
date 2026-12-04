// Bit-level binary serializer/deserializer for Sandbox Lua networking.
//
// No per-bit heap allocations: BitWriter grows a single byte buffer, and
// BitReader reads directly from an externally owned span.

#pragma once

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace sboxnet
{
	class BitWriter
	{
	public:
		explicit BitWriter( size_t reserve_bytes = 256 )
			: m_Error( false )
		{
			m_Buf.reserve( reserve_bytes );
		}

		void Clear( void )
		{
			m_Buf.clear( );
			m_BitPos = 0;
			m_Error = false;
		}

		size_t BitPos( void ) const { return m_BitPos; }
		size_t ByteSize( void ) const { return ( m_BitPos + 7 ) >> 3; }
		const uint8_t *Data( void ) const { return m_Buf.data( ); }
		bool Error( void ) const { return m_Error; }
		void SetError( void ) { m_Error = true; }

		void WriteBit( bool bit )
		{
			if( m_Error )
				return;

			size_t byte_idx = m_BitPos >> 3;
			size_t bit_idx = m_BitPos & 7;

			if( byte_idx >= m_Buf.size( ))
				m_Buf.push_back( 0 );

			if( bit )
				m_Buf[byte_idx] |= (uint8_t)( 1u << bit_idx );

			m_BitPos++;
		}

		void WriteBool( bool v )
		{
			WriteBit( v );
		}

		void WriteUInt( uint32_t value, int bits )
		{
			if( m_Error )
				return;

			if( bits <= 0 || bits > 32 )
			{
				m_Error = true;
				return;
			}

			uint32_t masked = ( bits == 32 ) ? value : ( value & (( 1u << bits ) - 1u ));
			size_t need_bytes = ( m_BitPos + (size_t)bits + 7 ) >> 3;

			if( need_bytes > m_Buf.size( ))
				m_Buf.resize( need_bytes, 0 );

			int remaining = bits;
			int shift = 0;

			while( remaining > 0 )
			{
				size_t byte_idx = m_BitPos >> 3;
				int bit_off = (int)( m_BitPos & 7 );
				int take = 8 - bit_off;

				if( take > remaining )
					take = remaining;

				uint32_t chunk = ( masked >> shift ) & (( 1u << take ) - 1u );
				m_Buf[byte_idx] |= (uint8_t)( chunk << bit_off );

				m_BitPos += (size_t)take;
				shift += take;
				remaining -= take;
			}
		}

		void WriteInt( int32_t value, int bits )
		{
			WriteUInt( (uint32_t)value, bits );
		}

		void WriteUInt16( uint16_t v )
		{
			WriteUInt( v, 16 );
		}

		void WriteFloat( float v )
		{
			uint32_t raw = 0;
			std::memcpy( &raw, &v, sizeof( raw ));
			WriteUInt( raw, 32 );
		}

		void WriteDouble( double v )
		{
			uint64_t raw = 0;
			std::memcpy( &raw, &v, sizeof( raw ));
			WriteUInt( (uint32_t)( raw & 0xFFFFFFFFu ), 32 );
			WriteUInt( (uint32_t)( raw >> 32 ), 32 );
		}

		void WriteData( const void *src, size_t len )
		{
			if( m_Error || !src || len == 0 )
				return;

			const uint8_t *bytes = (const uint8_t *)src;

			if(( m_BitPos & 7 ) == 0 )
			{
				size_t byte_idx = m_BitPos >> 3;
				if( byte_idx + len > m_Buf.size( ))
					m_Buf.resize( byte_idx + len, 0 );
				std::memcpy( m_Buf.data( ) + byte_idx, bytes, len );
				m_BitPos += len * 8;
				return;
			}

			for( size_t i = 0; i < len; i++ )
				WriteUInt( bytes[i], 8 );
		}

		// Length-prefixed string so embedded '\0' bytes survive intact.
		void WriteString( const std::string &str )
		{
			if( m_Error )
				return;

			if( str.size( ) > 0xFFFF )
			{
				m_Error = true;
				return;
			}

			uint32_t len = (uint32_t)str.size( );
			WriteUInt( len, 16 );
			if( len > 0 )
				WriteData( str.data( ), len );
		}

		void WriteVector( float x, float y, float z )
		{
			WriteFloat( x );
			WriteFloat( y );
			WriteFloat( z );
		}

		void WriteAngle( float p, float y, float r )
		{
			WriteFloat( p );
			WriteFloat( y );
			WriteFloat( r );
		}

		void WriteEntity( int index, int serial )
		{
			WriteInt( index, 16 );
			WriteInt( serial, 32 );
		}

	private:
		std::vector<uint8_t> m_Buf;
		size_t m_BitPos = 0;
		bool m_Error = false;
	};

	class BitReader
	{
	public:
		BitReader( const uint8_t *data, size_t total_bits )
			: m_Data( data ), m_TotalBits( total_bits ), m_BitPos( 0 ), m_Overflow( false )
		{
		}

		size_t BitPos( void ) const { return m_BitPos; }
		size_t TotalBits( void ) const { return m_TotalBits; }
		size_t BitsLeft( void ) const { return ( m_BitPos <= m_TotalBits ) ? ( m_TotalBits - m_BitPos ) : 0; }
		bool Overflow( void ) const { return m_Overflow; }

		bool ReadBit( void )
		{
			if( !m_Data || m_BitPos >= m_TotalBits )
			{
				m_Overflow = true;
				return false;
			}

			size_t byte_idx = m_BitPos >> 3;
			size_t bit_idx = m_BitPos & 7;
			m_BitPos++;
			return (( m_Data[byte_idx] >> bit_idx ) & 1u ) != 0;
		}

		bool ReadBool( void )
		{
			return ReadBit( );
		}

		uint32_t ReadUInt( int bits )
		{
			if( bits <= 0 || bits > 32 )
			{
				m_Overflow = true;
				return 0;
			}

			if( !m_Data || BitsLeft( ) < (size_t)bits )
			{
				m_Overflow = true;
				m_BitPos = m_TotalBits;
				return 0;
			}

			uint32_t out = 0;
			int remaining = bits;
			int shift = 0;

			while( remaining > 0 )
			{
				size_t byte_idx = m_BitPos >> 3;
				int bit_off = (int)( m_BitPos & 7 );
				int take = 8 - bit_off;

				if( take > remaining )
					take = remaining;

				uint32_t chunk = ( m_Data[byte_idx] >> bit_off ) & (( 1u << take ) - 1u );
				out |= ( chunk << shift );

				m_BitPos += (size_t)take;
				shift += take;
				remaining -= take;
			}

			return out;
		}

		int32_t ReadInt( int bits )
		{
			uint32_t raw = ReadUInt( bits );
			if( m_Overflow || bits <= 0 || bits >= 32 )
				return (int32_t)raw;

			uint32_t sign = 1u << ( bits - 1 );
			if( raw & sign )
				raw |= ~( ( 1u << bits ) - 1u );

			return (int32_t)raw;
		}

		uint16_t ReadUInt16( void )
		{
			return (uint16_t)ReadUInt( 16 );
		}

		float ReadFloat( void )
		{
			uint32_t raw = ReadUInt( 32 );
			float v = 0.0f;
			if( !m_Overflow )
				std::memcpy( &v, &raw, sizeof( v ));
			return v;
		}

		double ReadDouble( void )
		{
			uint64_t lo = ReadUInt( 32 );
			uint64_t hi = ReadUInt( 32 );
			double v = 0.0;
			if( !m_Overflow )
			{
				uint64_t raw = lo | ( hi << 32 );
				std::memcpy( &v, &raw, sizeof( v ));
			}
			return v;
		}

		bool ReadData( void *dst, size_t len )
		{
			if( len == 0 )
				return true;

			// Compare in bytes: len * 8 can overflow size_t for hostile
			// lengths coming from Lua.
			if( !dst || !m_Data || len > BitsLeft( ) / 8 )
			{
				m_Overflow = true;
				m_BitPos = m_TotalBits;
				return false;
			}

			uint8_t *out = (uint8_t *)dst;

			if(( m_BitPos & 7 ) == 0 )
			{
				std::memcpy( out, m_Data + ( m_BitPos >> 3 ), len );
				m_BitPos += len * 8;
				return true;
			}

			for( size_t i = 0; i < len; i++ )
				out[i] = (uint8_t)ReadUInt( 8 );

			return !m_Overflow;
		}

		std::string ReadString( void )
		{
			uint32_t len = ReadUInt( 16 );
			if( m_Overflow || BitsLeft( ) < (size_t)len * 8 )
			{
				m_Overflow = true;
				m_BitPos = m_TotalBits;
				return std::string( );
			}

			std::string out;
			out.resize( len );
			if( len > 0 )
				ReadData( &out[0], len );

			return out;
		}

		void ReadVector( float &x, float &y, float &z )
		{
			x = ReadFloat( );
			y = ReadFloat( );
			z = ReadFloat( );
		}

		void ReadAngle( float &p, float &y, float &r )
		{
			p = ReadFloat( );
			y = ReadFloat( );
			r = ReadFloat( );
		}

		void ReadEntity( int &index, int &serial )
		{
			index = ReadInt( 16 );
			serial = ReadInt( 32 );
		}

	private:
		const uint8_t *m_Data;
		size_t m_TotalBits;
		size_t m_BitPos;
		bool m_Overflow;
	};
}
