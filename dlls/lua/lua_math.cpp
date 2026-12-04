// Vector / QAngle bindings and value operators.

#include "lua_math.h"

#include <cmath>
#include <cstdio>

static Vector SBox_LuaAngleForward( const SBoxLuaQAngle &a )
{
	Vector forward, right, up;

	if( g_engfuncs.pfnAngleVectors )
		g_engfuncs.pfnAngleVectors( Vector( a.x, a.y, a.z ), &forward.x, &right.x, &up.x );

	return forward;
}

static Vector SBox_LuaAngleRight( const SBoxLuaQAngle &a )
{
	Vector forward, right, up;

	if( g_engfuncs.pfnAngleVectors )
		g_engfuncs.pfnAngleVectors( Vector( a.x, a.y, a.z ), &forward.x, &right.x, &up.x );

	return right;
}

static Vector SBox_LuaAngleUp( const SBoxLuaQAngle &a )
{
	Vector forward, right, up;

	if( g_engfuncs.pfnAngleVectors )
		g_engfuncs.pfnAngleVectors( Vector( a.x, a.y, a.z ), &forward.x, &right.x, &up.x );

	return up;
}

namespace sboxlua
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

		lua.new_usertype<SBoxLuaQAngle>( "QAngle",
			sol::meta_function::construct,
				sol::constructors<SBoxLuaQAngle( ), SBoxLuaQAngle( float, float, float )>( ),
			"x", &SBoxLuaQAngle::x,
			"y", &SBoxLuaQAngle::y,
			"z", &SBoxLuaQAngle::z,
			"Length", []( const SBoxLuaQAngle &a )
				{
					return sqrtf( a.x * a.x + a.y * a.y + a.z * a.z );
				},
			"Normalize", []( const SBoxLuaQAngle &a )
				{
					float length = sqrtf( a.x * a.x + a.y * a.y + a.z * a.z );
					if( length <= 0.000001f )
						return SBoxLuaQAngle( );
					return SBoxLuaQAngle( a.x / length, a.y / length, a.z / length );
				},
			"Forward", &SBox_LuaAngleForward,
			"Right", &SBox_LuaAngleRight,
			"Up", &SBox_LuaAngleUp,
			sol::meta_function::addition,
				[]( const SBoxLuaQAngle &a, const SBoxLuaQAngle &b )
				{
					return SBoxLuaQAngle( a.x + b.x, a.y + b.y, a.z + b.z );
				},
			sol::meta_function::subtraction,
				[]( const SBoxLuaQAngle &a, const SBoxLuaQAngle &b )
				{
					return SBoxLuaQAngle( a.x - b.x, a.y - b.y, a.z - b.z );
				},
			sol::meta_function::unary_minus,
				[]( const SBoxLuaQAngle &a )
				{
					return SBoxLuaQAngle( -a.x, -a.y, -a.z );
				},
			sol::meta_function::multiplication,
				[]( sol::object lhs, sol::object rhs ) -> SBoxLuaQAngle
				{
					if( lhs.is<SBoxLuaQAngle>( ) && rhs.is<float>( ))
					{
						SBoxLuaQAngle a = lhs.as<SBoxLuaQAngle>( );
						float scale = rhs.as<float>( );
						return SBoxLuaQAngle( a.x * scale, a.y * scale, a.z * scale );
					}
					if( lhs.is<float>( ) && rhs.is<SBoxLuaQAngle>( ))
					{
						float scale = lhs.as<float>( );
						SBoxLuaQAngle a = rhs.as<SBoxLuaQAngle>( );
						return SBoxLuaQAngle( a.x * scale, a.y * scale, a.z * scale );
					}
					return SBoxLuaQAngle( );
				},
			sol::meta_function::equal_to,
				[]( const SBoxLuaQAngle &a, const SBoxLuaQAngle &b )
				{
					return a.x == b.x && a.y == b.y && a.z == b.z;
				},
			sol::meta_function::to_string,
				[]( const SBoxLuaQAngle &a )
				{
					char buf[96];
					snprintf( buf, sizeof( buf ), "QAngle(%.3f, %.3f, %.3f)", a.x, a.y, a.z );
					return std::string( buf );
				}
		);
	}
}
