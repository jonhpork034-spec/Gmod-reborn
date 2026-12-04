// Entity handle and ents.* bindings.

#include "lua_ents.h"
#include "sandbox_prop.h"
#include "sandbox_system.h"
#include "physics_world.h"

#include <cctype>
#include <cstring>

edict_t *SBoxLuaEntity::Edict( void ) const
{
	if( !gpGlobals || index <= 0 || index >= gpGlobals->maxEntities )
		return NULL;

	edict_t *e = INDEXENT( index );

	if( !e || e->free || e->serialnumber != serial )
		return NULL;

	return e;
}

bool SBoxLuaEntity::IsValid( void ) const
{
	return Edict( ) != NULL;
}

Vector SBoxLuaEntity::GetPos( void ) const
{
	edict_t *e = Edict( );
	return e ? Vector( e->v.origin ) : Vector( 0, 0, 0 );
}

bool SBoxLuaEntity::SetPos( const Vector &pos )
{
	edict_t *e = Edict( );
	CBaseEntity *pEntity;
	CPropSandbox *pProp;

	if( !e )
		return false;

	pEntity = CBaseEntity::Instance( e );
	pProp = ( pEntity && SBox_IsPropSandbox( pEntity )) ? (CPropSandbox *)pEntity : NULL;

	if( pProp )
		Phys_SetPropTransform( pProp, pos, Vector( e->v.angles ));

	e->v.origin = pos;
	SET_ORIGIN( e, pos );
	return true;
}

SBoxLuaQAngle SBoxLuaEntity::GetAngles( void ) const
{
	edict_t *e = Edict( );

	if( !e )
		return SBoxLuaQAngle( );

	return SBoxLuaQAngle( e->v.angles.x, e->v.angles.y, e->v.angles.z );
}

bool SBoxLuaEntity::SetAngles( const SBoxLuaQAngle &angles )
{
	edict_t *e = Edict( );
	CBaseEntity *pEntity;
	CPropSandbox *pProp;
	Vector v( angles.x, angles.y, angles.z );

	if( !e )
		return false;

	pEntity = CBaseEntity::Instance( e );
	pProp = ( pEntity && SBox_IsPropSandbox( pEntity )) ? (CPropSandbox *)pEntity : NULL;

	if( pProp )
		Phys_SetPropTransform( pProp, Vector( e->v.origin ), v );

	e->v.angles = v;
	return true;
}

Vector SBoxLuaEntity::GetVelocity( void ) const
{
	edict_t *e = Edict( );
	return e ? Vector( e->v.velocity ) : Vector( 0, 0, 0 );
}

bool SBoxLuaEntity::SetVelocity( const Vector &velocity )
{
	edict_t *e = Edict( );
	CBaseEntity *pEntity;
	CPropSandbox *pProp;

	if( !e )
		return false;

	pEntity = CBaseEntity::Instance( e );
	pProp = ( pEntity && SBox_IsPropSandbox( pEntity )) ? (CPropSandbox *)pEntity : NULL;

	if( pProp )
		Phys_SetPropVelocity( pProp, velocity );

	e->v.velocity = velocity;
	return true;
}

bool SBoxLuaEntity::ApplyForceCenter( const Vector &force )
{
	edict_t *e = Edict( );
	CBaseEntity *pEntity;
	CPropSandbox *pProp;

	if( !e )
		return false;

	pEntity = CBaseEntity::Instance( e );
	pProp = ( pEntity && SBox_IsPropSandbox( pEntity )) ? (CPropSandbox *)pEntity : NULL;

	if( pProp )
	{
		// Phys_ApplyImpulse expects a velocity change in GoldSrc units per
		// second and scales it by the body mass internally.
		Phys_ApplyImpulse( pProp, force, g_vecZero );
		return true;
	}

	Vector velocity = e->v.velocity + force;
	float speed = velocity.Length( );

	if( speed > 1000.0f )
		velocity = velocity * ( 1000.0f / speed );

	e->v.velocity = velocity;
	return true;
}

bool SBoxLuaEntity::SetModel( const std::string &model )
{
	edict_t *e = Edict( );
	CBaseEntity *pEntity;
	int index;
	size_t len;

	if( !e )
		return false;

	len = model.size( );
	if( len < 11 || len >= 64 || model.compare( 0, 7, "models/" ) != 0 ||
	    model.compare( len - 4, 4, ".mdl" ) != 0 || model.find( ".." ) != std::string::npos )
		return false;

	for( size_t i = 0; i < len; i++ )
	{
		unsigned char c = (unsigned char)model[i];
		if( c < 0x20 || c == '\\' || c == ':' )
			return false;
	}

	pEntity = CBaseEntity::Instance( e );
	if( pEntity && SBox_IsPropSandbox( pEntity ))
		return false; // Jolt owns the collision shape; rebuild is required.

	index = PRECACHE_MODEL( model.c_str( ));
	if( index <= 0 || g_engfuncs.pfnModelIndex( model.c_str( )) <= 0 )
		return false;

	SET_MODEL( e, model.c_str( ));
	return true;
}

bool SBoxLuaEntity::Remove( void )
{
	edict_t *e = Edict( );
	CBaseEntity *pEntity;

	if( !e )
		return false;

	if( FBitSet( e->v.flags, FL_CLIENT | FL_KILLME ) || e->v.classname == 0 )
		return false;

	if( sboxlua::IsEntityRemovalActive( e ))
		return false;

	if( !strcmp( STRING( e->v.classname ), "worldspawn" ))
		return false;

	pEntity = CBaseEntity::Instance( e );

	if( pEntity )
	{
		UTIL_Remove( pEntity );
	}
	else
	{
		SBox_Lua_EntityRemoved( e );
		REMOVE_ENTITY( e );
	}

	return true;
}

int SBoxLuaEntity::GetIndex( void ) const
{
	return index;
}

std::string SBoxLuaEntity::GetClassname( void ) const
{
	edict_t *e = Edict( );
	return ( e && e->v.classname ) ? std::string( STRING( e->v.classname )) : std::string( );
}

bool SBoxLuaEntity::IsPlayer( void ) const
{
	edict_t *e = Edict( );
	return e && FBitSet( e->v.flags, FL_CLIENT );
}

bool SBoxLuaEntity::IsAlive( void ) const
{
	edict_t *e = Edict( );

	if( !e )
		return false;

	if( FBitSet( e->v.flags, FL_CLIENT ))
		return e->v.deadflag == DEAD_NO && e->v.health > 0.0f;

	return !FBitSet( e->v.flags, FL_KILLME );
}

namespace sboxlua
{
	sol::object MakeEntity( edict_t *pEdict )
	{
		if( !g_pState || !pEdict || pEdict->free )
			return sol::nil;

		return sol::make_object( *g_pState, SBoxLuaEntity( ENTINDEX( pEdict ), pEdict->serialnumber ));
	}

	static bool SBox_LuaEdictValid( edict_t *e, int index )
	{
		if( !e || e->free || !gpGlobals || index <= 0 || index >= gpGlobals->maxEntities )
			return false;

		if( !e->v.classname || FBitSet( e->v.flags, FL_KILLME ))
			return false;

		return true;
	}

	static bool SBox_LuaValidClassname( const std::string &classname )
	{
		if( classname.empty( ) || classname.size( ) >= 64 )
			return false;

		for( size_t i = 0; i < classname.size( ); i++ )
		{
			unsigned char c = (unsigned char)classname[i];

			if( !isalnum( c ) && c != '_' )
				return false;
		}

		if( classname == "worldspawn" || classname == "player" ||
		    classname == "spectator" || classname == "client" )
			return false;

		return true;
	}

	static sol::object SBox_LuaEntsCreate( sol::variadic_args args )
	{
		Vector origin( 0, 0, 0 );
		Vector angles( 0, 0, 0 );
		std::string classname;
		CBaseEntity *pEntity;

		if( !IsActive( ) || args.size( ) < 1 || !args[0].is<std::string>( ))
			return sol::nil;

		classname = args[0].as<std::string>( );

		if( !SBox_LuaValidClassname( classname ))
		{
			Log( "ents.Create: invalid classname '%s'\n", classname.c_str( ));
			return sol::nil;
		}

		if( args.size( ) > 1 && args[1].is<Vector>( ))
			origin = args[1].as<Vector>( );

		if( args.size( ) > 2 && args[2].is<SBoxLuaQAngle>( ))
		{
			SBoxLuaQAngle a = args[2].as<SBoxLuaQAngle>( );
			angles = Vector( a.x, a.y, a.z );
		}

		pEntity = CBaseEntity::Create( classname.c_str( ), origin, angles, NULL );

		if( !pEntity || !pEntity->pev )
		{
			Log( "ents.Create: failed to create '%s'\n", classname.c_str( ));
			return sol::nil;
		}

		return MakeEntity( pEntity->edict( ));
	}

	static sol::object SBox_LuaEntsSpawnProp( sol::variadic_args args )
	{
		Vector origin( 0, 0, 0 );
		Vector angles( 0, 0, 0 );
		SBoxLuaQAngle angle;
		std::string model;
		int owner = 0;
		CPropSandbox *pProp;

		if( !IsActive( ) || args.size( ) < 1 || !args[0].is<std::string>( ))
			return sol::nil;

		model = args[0].as<std::string>( );

		if( args.size( ) > 1 && args[1].is<Vector>( ))
			origin = args[1].as<Vector>( );

		if( args.size( ) > 2 && args[2].is<SBoxLuaQAngle>( ))
		{
			angle = args[2].as<SBoxLuaQAngle>( );
			angles = Vector( angle.x, angle.y, angle.z );
		}

		if( args.size( ) > 3 && args[3].is<int>( ))
			owner = args[3].as<int>( );

		pProp = SBox_CreatePropByName( model.c_str( ), origin, angles, owner );

		if( !pProp )
		{
			Log( "ents.SpawnProp: model '%s' is not in the precached spawnlist\n",
				model.c_str( ));
			return sol::nil;
		}

		return MakeEntity( pProp->edict( ));
	}

	static sol::table SBox_LuaEntsGetAll( void )
	{
		sol::table result = g_pState->create_table( );
		int count = 0;

		if( !gpGlobals )
			return result;

		for( int i = 1; i < gpGlobals->maxEntities; i++ )
		{
			edict_t *e = INDEXENT( i );

			if( !SBox_LuaEdictValid( e, i ))
				continue;

			sol::object obj = MakeEntity( e );

			if( obj.valid( ))
				result[++count] = obj;
		}

		return result;
	}

	static sol::table SBox_LuaEntsFindByClass( const std::string &classname )
	{
		sol::table result = g_pState->create_table( );
		int count = 0;

		if( !gpGlobals || classname.empty( ) || classname.size( ) >= 64 )
			return result;

		for( int i = 1; i < gpGlobals->maxEntities; i++ )
		{
			edict_t *e = INDEXENT( i );

			if( !SBox_LuaEdictValid( e, i ))
				continue;

			if( strcmp( STRING( e->v.classname ), classname.c_str( )) != 0 )
				continue;

			sol::object obj = MakeEntity( e );

			if( obj.valid( ))
				result[++count] = obj;
		}

		return result;
	}

	void BindEnts( sol::state &lua )
	{
		lua.new_usertype<SBoxLuaEntity>( "Entity",
			"IsValid", &SBoxLuaEntity::IsValid,
			"GetPos", &SBoxLuaEntity::GetPos,
			"SetPos", &SBoxLuaEntity::SetPos,
			"GetAngles", &SBoxLuaEntity::GetAngles,
			"SetAngles", sol::overload(
				[]( SBoxLuaEntity &e, const SBoxLuaQAngle &a ) { return e.SetAngles( a ); },
				[]( SBoxLuaEntity &e, const Vector &a )
				{
					return e.SetAngles( SBoxLuaQAngle( a.x, a.y, a.z ));
				}),
			"GetVelocity", &SBoxLuaEntity::GetVelocity,
			"SetVelocity", &SBoxLuaEntity::SetVelocity,
			"ApplyForceCenter", &SBoxLuaEntity::ApplyForceCenter,
			"SetModel", &SBoxLuaEntity::SetModel,
			"Remove", &SBoxLuaEntity::Remove,
			"GetIndex", &SBoxLuaEntity::GetIndex,
			"GetClassname", &SBoxLuaEntity::GetClassname,
			"IsPlayer", &SBoxLuaEntity::IsPlayer,
			"IsAlive", &SBoxLuaEntity::IsAlive
		);

		sol::table ents = lua.create_named_table( "ents" );

		ents.set_function( "Create", &SBox_LuaEntsCreate );
		ents.set_function( "SpawnProp", &SBox_LuaEntsSpawnProp );
		ents.set_function( "GetAll", &SBox_LuaEntsGetAll );
		ents.set_function( "FindByClass", &SBox_LuaEntsFindByClass );
	}
}
