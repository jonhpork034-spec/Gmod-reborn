// Vector / QAngle value types exposed to Lua.

#pragma once

#include "lua_internal.h"

struct SBoxLuaQAngle
{
	float x, y, z;

	SBoxLuaQAngle( void ) : x( 0.0f ), y( 0.0f ), z( 0.0f ) {}
	SBoxLuaQAngle( float X, float Y, float Z ) : x( X ), y( Y ), z( Z ) {}
};
