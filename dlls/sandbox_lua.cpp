// LuaJIT/sol2 scripting for Sandbox.
//
// This file is the only place that knows about sol2 and lua_State. It exposes
// a deliberately small API to scripts:
//   - Vector / QAngle value types;
//   - Entity handles (entindex + serialnumber) instead of edict_t*;
//   - ents.Create / ents.SpawnProp;
//   - Lua-side hook.Add / hook.Remove / hook.Run;
//   - lua_reload / lua_run console commands.
//
// The Lua state is sandboxed: ffi, io and debug are absent, os is reduced to
// os.time/os.clock, package.cpath is empty, package.loadlib is removed and the
// C module searchers are uninstalled. package.path points only at the mod's
// lua/ directory.

#include "extdll.h"
#include "util.h"
#include "cbase.h"
#include "player.h"
#include "sandbox_lua.h"
#include "sandbox_system.h"
#include "sandbox_prop.h"
#include "physics_world.h"

#define SOL_NO_EXCEPTIONS 1
#define SOL_NO_RTTI 1
#include <lua.hpp>
#include <sol/sol.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace fs = std::filesystem;

cvar_t sbox_lua = { "sbox_lua", "1", FCVAR_ARCHIVE };

static sol::state	*s_pLua = nullptr;
static bool		s_bActive = false;
static std::string	s_LuaDir;

// ------------------------------------------------------------------ logging
static void SBox_LuaLog( const char *fmt, ... )
{
	char buffer[2048];
	va_list args;

	va_start( args, fmt );
	vsnprintf( buffer, sizeof( buffer ), fmt, args );
	va_end( args );

	if( g_engfuncs.pfnServerPrint )
		g_engfuncs.pfnServerPrint( buffer );
	ALERT( at_console, "[lua] %s", buffer );
}

// ------------------------------------------------------------------ values
struct SBoxLuaQAngle
{
	float x, y, z;

	SBoxLuaQAngle( void ) : x( 0.0f ), y( 0.0f ), z( 0.0f ) {}
	SBoxLuaQAngle( float X, float Y, float Z ) : x( X ), y( Y ), z( Z ) {}
};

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

// ------------------------------------------------------------------ entity
struct SBoxLuaEntity
{
	int index;
	int serial;

	SBoxLuaEntity( void ) : index( 0 ), serial( 0 ) {}
	SBoxLuaEntity( int i, int s ) : index( i ), serial( s ) {}

	edict_t *Edict( void ) const
	{
		if( !gpGlobals || index <= 0 || index >= gpGlobals->maxEntities )
			return NULL;

		edict_t *e = INDEXENT( index );

		if( !e || e->free || e->serialnumber != serial )
			return NULL;

		return e;
	}

	bool IsValid( void ) const
	{
		return Edict( ) != NULL;
	}

	Vector GetPos( void ) const
	{
		edict_t *e = Edict( );
		return e ? Vector( e->v.origin ) : Vector( 0, 0, 0 );
	}

	bool SetPos( const Vector &pos )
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

	SBoxLuaQAngle GetAngles( void ) const
	{
		edict_t *e = Edict( );

		if( !e )
			return SBoxLuaQAngle( );

		return SBoxLuaQAngle( e->v.angles.x, e->v.angles.y, e->v.angles.z );
	}

	bool SetAngles( const SBoxLuaQAngle &angles )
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

	Vector GetVelocity( void ) const
	{
		edict_t *e = Edict( );
		return e ? Vector( e->v.velocity ) : Vector( 0, 0, 0 );
	}

	bool SetVelocity( const Vector &velocity )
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

	bool ApplyForceCenter( const Vector &force )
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

	bool SetModel( const std::string &model )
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

	bool Remove( void )
	{
		edict_t *e = Edict( );
		CBaseEntity *pEntity;

		if( !e )
			return false;

		if( FBitSet( e->v.flags, FL_CLIENT ) || e->v.classname == 0 )
			return false;

		if( !strcmp( STRING( e->v.classname ), "worldspawn" ))
			return false;

		pEntity = CBaseEntity::Instance( e );

		if( pEntity )
			UTIL_Remove( pEntity );
		else
			REMOVE_ENTITY( e );

		return true;
	}

	int GetIndex( void ) const
	{
		return index;
	}

	std::string GetClassname( void ) const
	{
		edict_t *e = Edict( );
		return ( e && e->v.classname ) ? std::string( STRING( e->v.classname )) : std::string( );
	}

	bool IsPlayer( void ) const
	{
		edict_t *e = Edict( );
		return e && FBitSet( e->v.flags, FL_CLIENT );
	}

	bool IsAlive( void ) const
	{
		edict_t *e = Edict( );

		if( !e )
			return false;

		if( FBitSet( e->v.flags, FL_CLIENT ))
			return e->v.deadflag == DEAD_NO && e->v.health > 0.0f;

		return !FBitSet( e->v.flags, FL_KILLME );
	}
};

static sol::object SBox_LuaMakeEntity( edict_t *pEdict )
{
	if( !s_pLua || !pEdict || pEdict->free )
		return sol::nil;

	return sol::make_object( *s_pLua, SBoxLuaEntity( ENTINDEX( pEdict ), pEdict->serialnumber ));
}

// ------------------------------------------------------------------ ents API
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

	if( !s_bActive || args.size( ) < 1 || !args[0].is<std::string>( ))
		return sol::nil;

	classname = args[0].as<std::string>( );

	if( !SBox_LuaValidClassname( classname ))
	{
		SBox_LuaLog( "ents.Create: invalid classname '%s'\n", classname.c_str( ));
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
		SBox_LuaLog( "ents.Create: failed to create '%s'\n", classname.c_str( ));
		return sol::nil;
	}

	return SBox_LuaMakeEntity( pEntity->edict( ));
}

static sol::object SBox_LuaEntsSpawnProp( sol::variadic_args args )
{
	Vector origin( 0, 0, 0 );
	Vector angles( 0, 0, 0 );
	SBoxLuaQAngle angle;
	std::string model;
	int owner = 0;
	CPropSandbox *pProp;

	if( !s_bActive || args.size( ) < 1 || !args[0].is<std::string>( ))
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
		SBox_LuaLog( "ents.SpawnProp: model '%s' is not in the precached spawnlist\n",
			model.c_str( ));
		return sol::nil;
	}

	return SBox_LuaMakeEntity( pProp->edict( ));
}

// ------------------------------------------------------------------ state
static bool SBox_LuaResolveLuaDir( std::string &out )
{
	char gameDir[1024] = { 0 };
	std::error_code ec;
	fs::path root;

	if( !g_engfuncs.pfnGetGameDir )
		return false;

	g_engfuncs.pfnGetGameDir( gameDir );

	if( !gameDir[0] )
		return false;

	root = fs::path( gameDir );

	if( root.is_relative( ))
		root = fs::absolute( root, ec );

	if( ec )
		return false;

	root = root.lexically_normal( );
	out = ( root / "lua" ).lexically_normal( ).string( );
	return true;
}

static std::string SBox_LuaLuaPath( const std::string &dir )
{
	std::string path = dir;

	std::replace( path.begin( ), path.end( ), '\\', '/' );

	if( !path.empty( ) && path[path.size( ) - 1] == '/' )
		path.erase( path.size( ) - 1 );

	return path;
}

static void SBox_LuaStripOs( void )
{
	sol::object obj = ( *s_pLua )["os"];

	if( !obj.is<sol::table>( ))
		return;

	sol::table os = obj.as<sol::table>( );
	std::vector<std::string> remove;

	for( auto &kv : os )
	{
		if( kv.first.is<std::string>( ))
		{
			std::string key = kv.first.as<std::string>( );

			if( key != "time" && key != "clock" )
				remove.push_back( key );
		}
	}

	for( const std::string &key : remove )
		os[key] = sol::nil;
}

static void SBox_LuaSandboxLibraries( void )
{
	lua_State *L = s_pLua->lua_state( );

	// LuaJIT's bit library is not exposed through sol::lib (it is not the
	// Lua 5.2 bit32 module), so register it manually.
	lua_pushcfunction( L, luaopen_bit );
	lua_pushstring( L, "bit" );
	if( lua_pcall( L, 1, 1, 0 ) == 0 )
	{
		lua_setglobal( L, "bit" );
	}
	else
	{
		lua_pop( L, 1 );
		SBox_LuaLog( "warning: bit library failed to load\n" );
	}

	SBox_LuaStripOs( );

	( *s_pLua )["io"] = sol::nil;
	( *s_pLua )["debug"] = sol::nil;
	( *s_pLua )["ffi"] = sol::nil;
	( *s_pLua )["jit"] = sol::nil;
	// The autorun loader is C++; scripts never need direct file access.
	( *s_pLua )["dofile"] = sol::nil;
	( *s_pLua )["loadfile"] = sol::nil;

	sol::object packageObj = ( *s_pLua )["package"];

	if( !packageObj.is<sol::table>( ))
		return;

	sol::table package = packageObj.as<sol::table>( );

	package["path"] = SBox_LuaLuaPath( s_LuaDir ) + "/?.lua;" +
		SBox_LuaLuaPath( s_LuaDir ) + "/?/init.lua";
	package["cpath"] = "";
	package["loadlib"] = sol::nil;

	sol::object loadersObj = package["loaders"];

	if( loadersObj.is<sol::table>( ))
	{
		sol::table loaders = loadersObj.as<sol::table>( );
		// Lua 5.1: 1=preload, 2=Lua path, 3=C path, 4=all-in-one C.
		loaders[3] = sol::nil;
		loaders[4] = sol::nil;
	}

	sol::object preloadObj = package["preload"];

	if( preloadObj.is<sol::table>( ))
	{
		sol::table preload = preloadObj.as<sol::table>( );
		preload["ffi"] = sol::nil;
	}

	sol::object loadedObj = package["loaded"];

	if( loadedObj.is<sol::table>( ))
	{
		sol::table loaded = loadedObj.as<sol::table>( );
		loaded["ffi"] = sol::nil;
	}
}

static void SBox_LuaBindValues( void )
{
	sol::state &lua = *s_pLua;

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
}

static void SBox_LuaBindGlobals( void )
{
	sol::table sbox = s_pLua->create_named_table( "sbox" );
	sol::table ents = s_pLua->create_named_table( "ents" );

	sbox["version"] = "0.1.0";
	sbox["mapname"] = ( gpGlobals && gpGlobals->mapname ) ? STRING( gpGlobals->mapname ) : "";

	sbox.set_function( "log", []( const std::string &msg )
	{
		SBox_LuaLog( "%s\n", msg.c_str( ));
	});

	sbox.set_function( "curtime", []( void ) -> float
	{
		return gpGlobals ? gpGlobals->time : 0.0f;
	});

	sbox.set_function( "frametime", []( void ) -> float
	{
		return gpGlobals ? gpGlobals->frametime : 0.0f;
	});

	sbox.set_function( "maxentities", []( void ) -> int
	{
		return gpGlobals ? gpGlobals->maxEntities : 0;
	});

	ents.set_function( "Create", &SBox_LuaEntsCreate );
	ents.set_function( "SpawnProp", &SBox_LuaEntsSpawnProp );
}

// ------------------------------------------------------------------ prelude
static const char *s_pLuaPrelude = R"LUA(
-- GMod-style value constructors: Vector(x,y,z) instead of Vector.new(...).
-- sol2 stores the constructor as the "new" member, so extend the existing
-- userdata metatable instead of replacing it.
do
	local vector_new = Vector.new
	local qangle_new = QAngle.new
	local vector_mt = getmetatable(Vector)
	local qangle_mt = getmetatable(QAngle)
	if vector_mt then
		vector_mt.__call = function(_, ...) return vector_new(...) end
	end
	if qangle_mt then
		qangle_mt.__call = function(_, ...) return qangle_new(...) end
	end
end

local registered = {}

hook = hook or {}
hook._registered = registered

local function check(event, id, fn)
	if type(event) ~= "string" or event == "" then
		error("hook: event name must be a non-empty string", 3)
	end
	if type(id) ~= "string" or id == "" then
		error("hook: id must be a non-empty string", 3)
	end
	if fn ~= nil and type(fn) ~= "function" then
		error("hook: callback must be a function", 3)
	end
end

function hook.Add(event, id, fn)
	check(event, id, fn)
	local list = registered[event]
	if not list then
		list = {}
		registered[event] = list
	end
	for i = 1, #list do
		if list[i].id == id then
			list[i].fn = fn
			return
		end
	end
	list[#list + 1] = { id = id, fn = fn }
end

function hook.Remove(event, id)
	local list = registered[event]
	if not list then
		return
	end
	for i = #list, 1, -1 do
		if list[i].id == id then
			table.remove(list, i)
		end
	end
	if #list == 0 then
		registered[event] = nil
	end
end

function hook.Run(event, ...)
	local list = registered[event]
	if not list then
		return
	end
	for i = 1, #list do
		local entry = list[i]
		local ok, err = pcall(entry.fn, ...)
		if not ok then
			-- A broken Think hook runs every frame; report it at most once
			-- per second instead of flooding the server console.
			local now = sbox.curtime()
			if not entry.last_error or now - entry.last_error >= 1.0 then
				entry.last_error = now
				sbox.log("[lua] hook " .. event .. "/" .. entry.id .. ": " .. tostring(err))
			end
		end
	end
end

function hook.GetTable(event)
	if event == nil then
		return registered
	end
	return registered[event] or {}
end

local function sbox_print(...)
	local parts = {}
	for i = 1, select("#", ...) do
		parts[i] = tostring(select(i, ...))
	end
	sbox.log(table.concat(parts, "\t"))
end

print = sbox_print
Msg = sbox_print
)LUA";

// ------------------------------------------------------------------ loading
static void SBox_LuaRunString( const std::string &code, const std::string &chunk )
{
	lua_State *L;

	if( !s_pLua )
		return;

	L = s_pLua->lua_state( );

	if( luaL_loadbuffer( L, code.data( ), code.size( ), chunk.c_str( )) != 0 )
	{
		const char *error = lua_tostring( L, -1 );
		SBox_LuaLog( "%s: %s\n", chunk.c_str( ), error ? error : "compile error" );
		lua_pop( L, 1 );
		return;
	}

	if( lua_pcall( L, 0, 0, 0 ) != 0 )
	{
		const char *error = lua_tostring( L, -1 );
		SBox_LuaLog( "%s: %s\n", chunk.c_str( ), error ? error : "runtime error" );
		lua_pop( L, 1 );
	}
}

static bool SBox_LuaReadFile( const fs::path &path, std::string &out )
{
	std::error_code ec;
	fs::path root = fs::path( s_LuaDir );
	fs::path resolved = fs::weakly_canonical( path, ec );

	if( ec )
		return false;

	// Refuse symlinks that escape the mod's lua/ directory.
	{
		fs::path canonRoot = fs::weakly_canonical( root, ec );
		std::string rootStr;
		std::string fileStr;

		if( ec )
			return false;

		rootStr = canonRoot.string( );
		fileStr = resolved.string( );

		if( fileStr.size( ) <= rootStr.size( ) ||
		    fileStr.compare( 0, rootStr.size( ), rootStr ) != 0 )
			return false;

		if( fileStr[rootStr.size( )] != '/' && fileStr[rootStr.size( )] != '\\' )
			return false;
	}

	uintmax_t size = fs::file_size( resolved, ec );

	if( ec || size > 4 * 1024 * 1024 )
	{
		SBox_LuaLog( "skipping %s: file too large or unreadable\n", path.string( ).c_str( ));
		return false;
	}

	std::ifstream file( resolved, std::ios::binary );

	if( !file )
		return false;

	out.assign( std::istreambuf_iterator<char>( file ), std::istreambuf_iterator<char>( ));
	return true;
}

static void SBox_LuaCollectDir( const fs::path &dir, std::vector<fs::path> &files )
{
	std::error_code ec;
	bool isDir = fs::is_directory( dir, ec );

	if( ec || !isDir )
		return;

	for( fs::directory_iterator it( dir, ec ), end; it != end; it.increment( ec ))
	{
		if( ec )
			break;

		const fs::directory_entry &entry = *it;
		std::error_code fileEc;
		fs::path path = entry.path( );

		if( !entry.is_regular_file( fileEc ) || fileEc )
			continue;

		std::string ext = path.extension( ).string( );
		std::transform( ext.begin( ), ext.end( ), ext.begin( ),
			[]( unsigned char c ) { return (char)tolower( c ); });

		if( ext == ".lua" )
			files.push_back( path );
	}
}

static void SBox_LuaLoadAutorun( void )
{
	std::vector<fs::path> files;
	fs::path luaDir( s_LuaDir );

	SBox_LuaCollectDir( luaDir / "autorun", files );
	SBox_LuaCollectDir( luaDir / "autorun" / "server", files );

	std::sort( files.begin( ), files.end( ), []( const fs::path &a, const fs::path &b )
	{
		return a.string( ) < b.string( );
	});

	for( const fs::path &path : files )
	{
		std::string code;

		if( !SBox_LuaReadFile( path, code ))
		{
			SBox_LuaLog( "failed to read %s\n", path.string( ).c_str( ));
			continue;
		}

		SBox_LuaRunString( code, "@" + path.string( ));
	}

	SBox_LuaLog( "loaded %d autorun file(s) from %s\n",
		(int)files.size( ), luaDir.string( ).c_str( ));
}

// ------------------------------------------------------------------ hooks
static void SBox_LuaReportHookError( const char *event, sol::protected_function_result &result )
{
	if( result.valid( ))
		return;

	sol::error error = result;
	SBox_LuaLog( "%s hook failed: %s\n", event, error.what( ));
}

static void SBox_LuaRunHook( const char *event )
{
	sol::object hookObj;
	sol::object runObj;

	if( !s_bActive || !s_pLua )
		return;

	hookObj = ( *s_pLua )["hook"];

	if( !hookObj.is<sol::table>( ))
		return;

	runObj = hookObj.as<sol::table>( )["Run"];

	if( !runObj.is<sol::function>( ))
		return;

	sol::protected_function run = runObj.as<sol::protected_function>( );
	sol::protected_function_result result = run( event );
	SBox_LuaReportHookError( event, result );
}

static void SBox_LuaRunPlayerHook( const char *event, edict_t *pEdict )
{
	sol::object hookObj;
	sol::object runObj;

	if( !s_bActive || !s_pLua || !pEdict || pEdict->free )
		return;

	hookObj = ( *s_pLua )["hook"];

	if( !hookObj.is<sol::table>( ))
		return;

	runObj = hookObj.as<sol::table>( )["Run"];

	if( !runObj.is<sol::function>( ))
		return;

	sol::protected_function run = runObj.as<sol::protected_function>( );
	SBoxLuaEntity entity( ENTINDEX( pEdict ), pEdict->serialnumber );
	sol::protected_function_result result = run( event, entity );
	SBox_LuaReportHookError( event, result );
}

// ------------------------------------------------------------------ lifecycle
void SBox_Lua_Shutdown( void )
{
	if( s_pLua )
	{
		delete s_pLua;
		s_pLua = nullptr;
	}

	s_bActive = false;
}

void SBox_Lua_Start( void )
{
	std::string luaDir;

	SBox_Lua_Shutdown( );

	if( sbox_lua.value == 0.0f )
	{
		SBox_LuaLog( "disabled (sbox_lua 0)\n" );
		return;
	}

	if( !gpGlobals || !gpGlobals->mapname )
		return;

	if( !SBox_LuaResolveLuaDir( luaDir ))
	{
		SBox_LuaLog( "cannot resolve the mod directory; scripting disabled\n" );
		return;
	}

	s_LuaDir = luaDir;
	s_pLua = new sol::state( );
	s_bActive = true;

	s_pLua->open_libraries( sol::lib::base, sol::lib::package, sol::lib::coroutine,
		sol::lib::string, sol::lib::table, sol::lib::math, sol::lib::os );

	SBox_LuaSandboxLibraries( );
	SBox_LuaBindValues( );
	SBox_LuaBindGlobals( );

	SBox_LuaRunString( s_pLuaPrelude, "=sbox_prelude" );
	SBox_LuaLoadAutorun( );

	SBox_LuaLog( "state ready (LuaJIT %s)\n", LUAJIT_VERSION );
}

void SBox_Lua_Reload( void )
{
	SBox_Lua_Start( );
	SBox_LuaLog( "reload complete\n" );
}

void SBox_Lua_Think( void )
{
	SBox_LuaRunHook( "Think" );
}

void SBox_Lua_PlayerInitialSpawn( CBasePlayer *pPlayer )
{
	if( !pPlayer )
		return;

	SBox_LuaRunPlayerHook( "PlayerInitialSpawn", pPlayer->edict( ));
}

bool SBox_Lua_IsActive( void )
{
	return s_bActive;
}

// ------------------------------------------------------------------ commands
static void SBox_LuaReloadCmd( void )
{
	SBox_Lua_Reload( );
}

static void SBox_LuaRunCmd( void )
{
	const char *code;
	std::string script;

	if( !s_bActive || !s_pLua )
	{
		SBox_LuaLog( "lua_run: state is not active\n" );
		return;
	}

	code = CMD_ARGS( );

	if( !code )
		code = "";

	while( *code == ' ' || *code == '\t' )
		code++;

	if( !*code )
	{
		SBox_LuaLog( "usage: lua_run <lua code>\n" );
		return;
	}

	script = code;

	// Xash splits console commands on ';'. Wrapping the snippet in double
	// quotes keeps it on one line; strip the quotes before compilation.
	if( script.size( ) >= 2 && script.front( ) == '"' && script.back( ) == '"' )
		script = script.substr( 1, script.size( ) - 2 );

	if( script.empty( ))
	{
		SBox_LuaLog( "usage: lua_run <lua code>\n" );
		return;
	}

	if( script.size( ) > 8192 )
	{
		SBox_LuaLog( "lua_run: code is too long (limit 8192 bytes)\n" );
		return;
	}

	SBox_LuaRunString( script, "=lua_run" );
}

void SBox_Lua_RegisterCVars( void )
{
	CVAR_REGISTER( &sbox_lua );
}

void SBox_Lua_RegisterCommands( void )
{
	if( !g_engfuncs.pfnAddServerCommand )
		return;

	g_engfuncs.pfnAddServerCommand( "lua_reload", SBox_LuaReloadCmd );
	g_engfuncs.pfnAddServerCommand( "lua_run", SBox_LuaRunCmd );
}
