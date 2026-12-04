// Screen clicker / UI input bridge for the client Lua state.
//
// The engine keeps the mouse captured during normal play. Like the spawn menu,
// the screen clicker drives a virtual cursor from raw look deltas, blocks
// camera/attack input in CL_CreateMove but leaves WASD untouched, and exposes
// the same state through gui.* / input.*.

#include "lua_cl_internal.h"
#include "sandbox_lua_cl.h"

#include "hud.h"
#include "cl_util.h"
#include "keydefs.h"

#include <cstring>
#include <tuple>
#include <unordered_set>

extern "C" void IN_ActivateMouse( void );
extern "C" void IN_DeactivateMouse( void );

namespace sboxluacl
{
	namespace
	{
		bool		s_bScreenClicker = false;
		bool		s_bContextMenu = false;
		float		s_flMouseX = 0.0f;
		float		s_flMouseY = 0.0f;
		bool		s_bMouseDown[8] = { false };
		std::unordered_set<int> s_KeysDown;

		float SBox_LuaClClamp( float value, float low, float high )
		{
			if( value < low ) return low;
			if( value > high ) return high;
			return value;
		}

		void SBox_LuaClCenterCursor( void )
		{
			s_flMouseX = ScreenWidth * 0.5f;
			s_flMouseY = ScreenHeight * 0.5f;
		}

		void SBox_LuaClSetClicker( bool enabled )
		{
			if( s_bScreenClicker == enabled )
				return;

			s_bScreenClicker = enabled;

			if( enabled )
			{
				SBox_LuaClCenterCursor( );
				if( gEngfuncs.pfnSetMouseEnable )
					gEngfuncs.pfnSetMouseEnable( false );
				IN_DeactivateMouse( );
			}
			else
			{
				if( gEngfuncs.pfnSetMouseEnable )
					gEngfuncs.pfnSetMouseEnable( true );
				IN_ActivateMouse( );
			}
		}

		void Cmd_ContextOpen( void )
		{
			SBox_LuaCl_GuiContextMenu( true );
		}

		void Cmd_ContextClose( void )
		{
			SBox_LuaCl_GuiContextMenu( false );
		}
	}

	void InitGuiCommands( void )
	{
		if( !gEngfuncs.pfnAddCommand )
			return;

		gEngfuncs.pfnAddCommand( "+menu_context", Cmd_ContextOpen );
		gEngfuncs.pfnAddCommand( "-menu_context", Cmd_ContextClose );
	}

	void SBox_LuaCl_GuiReset( void )
	{
		bool wasClicker = s_bScreenClicker;

		s_bScreenClicker = false;
		s_bContextMenu = false;
		s_flMouseX = 0.0f;
		s_flMouseY = 0.0f;
		memset( s_bMouseDown, 0, sizeof( s_bMouseDown ));
		s_KeysDown.clear( );

		if( wasClicker )
		{
			if( gEngfuncs.pfnSetMouseEnable )
				gEngfuncs.pfnSetMouseEnable( true );
			IN_ActivateMouse( );
		}
	}

	bool SBox_LuaCl_GuiScreenClicker( void )
	{
		return s_bScreenClicker;
	}

	bool SBox_LuaCl_GuiContextMenuOpen( void )
	{
		return s_bContextMenu;
	}

	void SBox_LuaCl_GuiRawLook( float relyaw, float relpitch )
	{
		if( !s_bScreenClicker && !s_bContextMenu )
			return;

		float scale = ScreenHeight / 1080.0f;
		scale = SBox_LuaClClamp( scale, 0.65f, 2.0f );

		s_flMouseX -= relyaw * scale * 2.0f;
		s_flMouseY += relpitch * scale * 2.0f;

		s_flMouseX = SBox_LuaClClamp( s_flMouseX, 0.0f, (float)ScreenWidth - 1.0f );
		s_flMouseY = SBox_LuaClClamp( s_flMouseY, 0.0f, (float)ScreenHeight - 1.0f );
	}

	void SBox_LuaCl_InputKeyEvent( int down, int keynum )
	{
		if( down )
			s_KeysDown.insert( keynum );
		else
			s_KeysDown.erase( keynum );

		if( keynum >= K_MOUSE1 && keynum <= K_MOUSE5 )
		{
			int button = keynum - K_MOUSE1;

			if( button >= 0 && button < (int)( sizeof( s_bMouseDown ) / sizeof( s_bMouseDown[0] )))
				s_bMouseDown[button] = down != 0;

			if( s_bScreenClicker || s_bContextMenu )
				RunHook( down ? "GUIMousePressed" : "GUIMouseReleased", keynum );
		}

		if( down && ( s_bScreenClicker || s_bContextMenu ))
		{
			if( keynum == K_MWHEELUP )
				RunHook( "GUIMouseWheeled", 1 );
			else if( keynum == K_MWHEELDOWN )
				RunHook( "GUIMouseWheeled", -1 );
		}
	}

	void SBox_LuaCl_GuiSpawnMenu( bool open )
	{
		RunHook( open ? "OnSpawnMenuOpen" : "OnSpawnMenuClose" );
	}

	void SBox_LuaCl_GuiContextMenu( bool open )
	{
		if( s_bContextMenu == open )
			return;

		s_bContextMenu = open;

		if( open )
		{
			SBox_LuaClSetClicker( true );
			RunHook( "OnContextMenuOpen" );
		}
		else
		{
			SBox_LuaClSetClicker( false );
			RunHook( "OnContextMenuClose" );
		}
	}

	void BindGui( sol::state &lua )
	{
		sol::table gui = lua.create_named_table( "gui" );

		gui.set_function( "EnableScreenClicker", []( bool enabled )
		{
			SBox_LuaClSetClicker( enabled );
		});

		gui.set_function( "IsScreenClickerVisible", []( void ) -> bool
		{
			return s_bScreenClicker;
		});

		gui.set_function( "IsContextMenuOpen", []( void ) -> bool
		{
			return s_bContextMenu;
		});

		gui.set_function( "MousePos", []( void ) -> std::tuple<int, int>
		{
			int x = (int)s_flMouseX;
			int y = (int)s_flMouseY;

			if( !s_bScreenClicker && !s_bContextMenu && gEngfuncs.GetMousePosition )
				gEngfuncs.GetMousePosition( &x, &y );

			return std::make_tuple( x, y );
		});

		gui.set_function( "MouseX", []( void ) -> int
		{
			if( s_bScreenClicker || s_bContextMenu )
				return (int)s_flMouseX;
			int x = 0, y = 0;
			if( gEngfuncs.GetMousePosition )
				gEngfuncs.GetMousePosition( &x, &y );
			return x;
		});

		gui.set_function( "MouseY", []( void ) -> int
		{
			if( s_bScreenClicker || s_bContextMenu )
				return (int)s_flMouseY;
			int x = 0, y = 0;
			if( gEngfuncs.GetMousePosition )
				gEngfuncs.GetMousePosition( &x, &y );
			return y;
		});

		sol::table input = lua.create_named_table( "input" );

		input.set_function( "IsMouseDown", []( int button ) -> bool
		{
			if( button < 1 || button > 5 )
				return false;
			return s_bMouseDown[button - 1];
		});

		input.set_function( "IsKeyDown", []( int keynum ) -> bool
		{
			return s_KeysDown.find( keynum ) != s_KeysDown.end( );
		});
	}
}

// Global C entry points used by cl_dll/input.cpp, spawnmenu.cpp and
// input_mouse.cpp. The implementation lives in sboxluacl to keep the Lua
// runtime's symbols isolated from the server realm.
void SBox_LuaCl_GuiReset( void )
{
	sboxluacl::SBox_LuaCl_GuiReset( );
}

bool SBox_LuaCl_GuiScreenClicker( void )
{
	return sboxluacl::SBox_LuaCl_GuiScreenClicker( );
}

bool SBox_LuaCl_GuiContextMenuOpen( void )
{
	return sboxluacl::SBox_LuaCl_GuiContextMenuOpen( );
}

void SBox_LuaCl_GuiRawLook( float relyaw, float relpitch )
{
	sboxluacl::SBox_LuaCl_GuiRawLook( relyaw, relpitch );
}

void SBox_LuaCl_InputKeyEvent( int down, int keynum )
{
	sboxluacl::SBox_LuaCl_InputKeyEvent( down, keynum );
}

void SBox_LuaCl_GuiSpawnMenu( bool open )
{
	sboxluacl::SBox_LuaCl_GuiSpawnMenu( open );
}

void SBox_LuaCl_GuiContextMenu( bool open )
{
	sboxluacl::SBox_LuaCl_GuiContextMenu( open );
}
