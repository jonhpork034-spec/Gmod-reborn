// Client Vector / QAngle bindings and value operators.

#include "lua_cl_math.h"

#include <cmath>
#include <cstdio>
#include <string>

static Vector SBoxLuaClAngleForward( const SBoxLuaClQAngle &a )
{
	Vector forward, right, up;
	float angles[3] = { a.x, a.y, a.z };

	if( gEngfuncs.pfnAngleVectors )
		gEngfuncs.pfnAngleVectors( angles, &forward.x, &right.x, &up.x );

	return forward;
}

static Vector SBoxLuaClAngleRight( const SBoxLuaClQAngle &a )
{
	Vector forward, right, up;
	float angles[3] = { a.x, a.y, a.z };

	if( gEngfuncs.pfnAngleVectors )
		gEngfuncs.pfnAngleVectors( angles, &forward.x, &right.x, &up.x );

	return right;
}

static Vector SBoxLuaClAngleUp( const SBoxLuaClQAngle &a )
{
	Vector forward, right, up;
	float angles[3] = { a.x, a.y, a.z };

	if( gEngfuncs.pfnAngleVectors )
		gEngfuncs.pfnAngleVectors( angles, &forward.x, &right.x, &up.x );

	return up;
}

namespace sboxluacl
{
	void BindMath( sol::state &lua )
	{
		lua.new_usertype<Vector>( "Vector",
			sol::meta_function::construct,
				sol::constructors<Vector( ), Vector( float, float, float )>( ),
			"x", &Vector::x,
			"y", &Vector::y,
			"z", &Vector::z,
			"Length", &Vector::Length,
			"Length2D", &Vector::Length2D,
			"Normalize", &Vector::Normalize,
			"Dot", []( const Vector &a, const Vector &b ) { return DotProduct( a, b ); },
			"Cross", []( const Vector &a, const Vector &b ) { return CrossProduct( a, b ); },
			sol::meta_function::addition,
				[]( const Vector &a, const Vector &b ) { return a + b; },
			sol::meta_function::subtraction,
				[]( const Vector &a, const Vector &b ) { return a - b; },
			sol::meta_function::unary_minus,
				[]( const Vector &a ) { return -a; },
			sol::meta_function::division,
				[]( const Vector &a, float scale ) { return a / scale; },
			sol::meta_function::equal_to,
				[]( const Vector &a, const Vector &b ) { return a == b; },
			sol::meta_function::to_string,
				[]( const Vector &a )
				{
					char buf[96];
					snprintf( buf, sizeof( buf ), "Vector(%.3f, %.3f, %.3f)", a.x, a.y, a.z );
					return std::string( buf );
				},
			sol::meta_function::multiplication,
				[]( sol::object lhs, sol::object rhs ) -> Vector
				{
					if( lhs.is<Vector>( ) && rhs.is<float>( ))
						return lhs.as<Vector>( ) * rhs.as<float>( );
					if( lhs.is<float>( ) && rhs.is<Vector>( ))
						return rhs.as<Vector>( ) * lhs.as<float>( );
					return Vector( 0, 0, 0 );
				}
		);

		lua.new_usertype<SBoxLuaClQAngle>( "QAngle",
			sol::meta_function::construct,
				sol::constructors<SBoxLuaClQAngle( ), SBoxLuaClQAngle( float, float, float )>( ),
			"x", &SBoxLuaClQAngle::x,
			"y", &SBoxLuaClQAngle::y,
			"z", &SBoxLuaClQAngle::z,
			"Length", []( const SBoxLuaClQAngle &a )
				{
					return sqrtf( a.x * a.x + a.y * a.y + a.z * a.z );
				},
			"Normalize", []( const SBoxLuaClQAngle &a )
				{
					float length = sqrtf( a.x * a.x + a.y * a.y + a.z * a.z );
					if( length <= 0.000001f )
						return SBoxLuaClQAngle( );
					return SBoxLuaClQAngle( a.x / length, a.y / length, a.z / length );
				},
			"Forward", &SBoxLuaClAngleForward,
			"Right", &SBoxLuaClAngleRight,
			"Up", &SBoxLuaClAngleUp,
			sol::meta_function::addition,
				[]( const SBoxLuaClQAngle &a, const SBoxLuaClQAngle &b )
				{
					return SBoxLuaClQAngle( a.x + b.x, a.y + b.y, a.z + b.z );
				},
			sol::meta_function::subtraction,
				[]( const SBoxLuaClQAngle &a, const SBoxLuaClQAngle &b )
				{
					return SBoxLuaClQAngle( a.x - b.x, a.y - b.y, a.z - b.z );
				},
			sol::meta_function::unary_minus,
				[]( const SBoxLuaClQAngle &a )
				{
					return SBoxLuaClQAngle( -a.x, -a.y, -a.z );
				},
			sol::meta_function::multiplication,
				[]( sol::object lhs, sol::object rhs ) -> SBoxLuaClQAngle
				{
					if( lhs.is<SBoxLuaClQAngle>( ) && rhs.is<float>( ))
					{
						SBoxLuaClQAngle a = lhs.as<SBoxLuaClQAngle>( );
						float scale = rhs.as<float>( );
						return SBoxLuaClQAngle( a.x * scale, a.y * scale, a.z * scale );
					}
					if( lhs.is<float>( ) && rhs.is<SBoxLuaClQAngle>( ))
					{
						float scale = lhs.as<float>( );
						SBoxLuaClQAngle a = rhs.as<SBoxLuaClQAngle>( );
						return SBoxLuaClQAngle( a.x * scale, a.y * scale, a.z * scale );
					}
					return SBoxLuaClQAngle( );
				},
			sol::meta_function::equal_to,
				[]( const SBoxLuaClQAngle &a, const SBoxLuaClQAngle &b )
				{
					return a.x == b.x && a.y == b.y && a.z == b.z;
				},
			sol::meta_function::to_string,
				[]( const SBoxLuaClQAngle &a )
				{
					char buf[96];
					snprintf( buf, sizeof( buf ), "QAngle(%.3f, %.3f, %.3f)", a.x, a.y, a.z );
					return std::string( buf );
				}
		);
	}
}
