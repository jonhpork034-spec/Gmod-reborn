// Entity handle and ents.* bindings.

#pragma once

#include "lua_math.h"

struct SBoxLuaEntity
{
	int index;
	int serial;

	SBoxLuaEntity( void ) : index( 0 ), serial( 0 ) {}
	SBoxLuaEntity( int i, int s ) : index( i ), serial( s ) {}

	edict_t *Edict( void ) const;
	bool IsValid( void ) const;

	Vector GetPos( void ) const;
	bool SetPos( const Vector &pos );
	SBoxLuaQAngle GetAngles( void ) const;
	bool SetAngles( const SBoxLuaQAngle &angles );
	Vector GetVelocity( void ) const;
	bool SetVelocity( const Vector &velocity );
	bool ApplyForceCenter( const Vector &force );
	bool SetModel( const std::string &model );
	bool Remove( void );
	int GetIndex( void ) const;
	std::string GetClassname( void ) const;
	bool IsPlayer( void ) const;
	bool IsAlive( void ) const;
};

namespace sboxlua
{
	sol::object MakeEntity( edict_t *pEdict );
	void BindEnts( sol::state &lua );
}
