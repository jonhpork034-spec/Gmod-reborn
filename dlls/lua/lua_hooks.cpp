// Hook dispatch with full Lua tracebacks.

#include "lua_internal.h"
#include "lua_ents.h"

#include <unordered_set>

namespace sboxlua
{
	static std::unordered_set<edict_t *> s_ActiveRemovals;

	bool IsEntityRemovalActive( edict_t *pEdict )
	{
		return pEdict && s_ActiveRemovals.find( pEdict ) != s_ActiveRemovals.end( );
	}

	static bool SBox_LuaGetHookRun( sol::protected_function &run )
	{
		sol::object hookObj;
		sol::object runObj;

		if( !IsActive( ) || !g_pState )
			return false;

		hookObj = ( *g_pState )["hook"];

		if( !hookObj.is<sol::table>( ))
			return false;

		runObj = hookObj.as<sol::table>( )["Run"];

		if( !runObj.is<sol::function>( ))
			return false;

		run = runObj.as<sol::protected_function>( );
		return true;
	}

	void RunHook( const char *event )
	{
		sol::protected_function run;

		if( !SBox_LuaGetHookRun( run ))
			return;

		std::string context = std::string( event ) + " hook";
		CallProtected( context.c_str( ), run, event );
	}

	void RunPlayerHook( const char *event, edict_t *pEdict )
	{
		sol::protected_function run;

		if( !pEdict || pEdict->free )
			return;

		if( !SBox_LuaGetHookRun( run ))
			return;

		std::string context = std::string( event ) + " hook";
		SBoxLuaEntity entity( ENTINDEX( pEdict ), pEdict->serialnumber );
		CallProtected( context.c_str( ), run, event, entity );
	}

	void RunEntityHook( const char *event, edict_t *pEdict )
	{
		RunPlayerHook( event, pEdict );
	}
}

// ------------------------------------------------------------------ public API
void SBox_Lua_PlayerInitialSpawn( CBasePlayer *pPlayer )
{
	if( !pPlayer )
		return;

	sboxlua::RunPlayerHook( "PlayerInitialSpawn", pPlayer->edict( ));
}

void SBox_Lua_PlayerSpawn( CBasePlayer *pPlayer )
{
	if( !pPlayer )
		return;

	sboxlua::RunPlayerHook( "PlayerSpawn", pPlayer->edict( ));
	sboxlua::OnPlayerSpawnSync( pPlayer->edict( ));
}

void SBox_Lua_PlayerDisconnected( CBasePlayer *pPlayer )
{
	if( !pPlayer )
		return;

	sboxlua::RunPlayerHook( "PlayerDisconnected", pPlayer->edict( ));
	sboxlua::OnPlayerDisconnectedSync( pPlayer->edict( ));
}

void SBox_Lua_EntityRemoved( edict_t *pEdict )
{
	if( !sboxlua::IsActive( ) || !pEdict || pEdict->free ||
	    FBitSet( pEdict->v.flags, FL_KILLME ))
		return;

	// A callback may try to remove the same entity again. The outer
	// UTIL_Remove() owns that deletion, so do not fire the hook or run
	// UpdateOnRemove() twice for it. Removing a different entity from the
	// callback still works and fires its own hook.
	if( sboxlua::IsEntityRemovalActive( pEdict ))
		return;

	sboxlua::s_ActiveRemovals.insert( pEdict );
	sboxlua::RunEntityHook( "EntityRemoved", pEdict );
	sboxlua::s_ActiveRemovals.erase( pEdict );
}
