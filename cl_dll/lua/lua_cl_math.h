// Vector / QAngle value types exposed to the client Lua state.

#pragma once

#include "lua_cl_internal.h"

struct SBoxLuaClQAngle
{
	float x, y, z;

	SBoxLuaClQAngle( void ) : x( 0.0f ), y( 0.0f ), z( 0.0f ) {}
	SBoxLuaClQAngle( float X, float Y, float Z ) : x( X ), y( Y ), z( Z ) {}
};
