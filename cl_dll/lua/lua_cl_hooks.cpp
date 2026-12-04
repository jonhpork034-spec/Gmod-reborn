// Client hook dispatch (Think / HUDPaint) with full Lua tracebacks.

#include "lua_cl_internal.h"

namespace sboxluacl
{
	static bool GetHookRun( sol::protected_function &run )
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

		if( !GetHookRun( run ))
			return;

		std::string context = std::string( event ) + " hook";
		CallProtected( context.c_str( ), run, event );
	}

	void RunHook( const char *event, int arg )
	{
		sol::protected_function run;

		if( !GetHookRun( run ))
			return;

		std::string context = std::string( event ) + " hook";
		CallProtected( context.c_str( ), run, event, arg );
	}
}
