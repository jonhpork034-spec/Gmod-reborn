#include "sandbox_lua_cl.h"
#include "input_mouse.h"
#include "exportdef.h"
#include "hud.h"
#include "cl_util.h"

// shared between backends
Vector dead_viewangles(0, 0, 0);
cvar_t      *sensitivity;
cvar_t  *in_joystick;

FWGSInput fwgsInput;

#if SUPPORT_GOLDSOURCE_INPUT
GoldSourceInput goldSourceInput;
AbstractInput* currentInput = &goldSourceInput;
#else
AbstractInput* currentInput = &fwgsInput;
#endif
extern "C"  void DLLEXPORT IN_ClientMoveEvent( float forwardmove, float sidemove )
{
	currentInput->IN_ClientMoveEvent(forwardmove, sidemove);
}

extern "C" void DLLEXPORT IN_ClientLookEvent( float relyaw, float relpitch )
{
	// Lua UI (screen clicker / context menu) owns the mouse; use the same raw
	// look deltas as the spawn menu to drive its virtual cursor.
	if( SBox_LuaCl_GuiScreenClicker( ) || SBox_LuaCl_GuiContextMenuOpen( ))
	{
		SBox_LuaCl_GuiRawLook( relyaw, relpitch );
		return;
	}

	// While the spawn menu is open the view is frozen; route the raw look
	// delta (before sensitivity/acceleration) into the virtual cursor.
	if( gHUD.m_SpawnMenu.IsOpen( ))
	{
		gHUD.m_SpawnMenu.OnRawLook( relyaw, relpitch );
		return;
	}

	currentInput->IN_ClientLookEvent(relyaw, relpitch);
}

void IN_Move( float frametime, usercmd_t *cmd )
{
	currentInput->IN_Move(frametime, cmd);
}

extern "C" void DLLEXPORT IN_MouseEvent( int mstate )
{
	currentInput->IN_MouseEvent(mstate);
}

extern "C" void DLLEXPORT IN_ClearStates( void )
{
	currentInput->IN_ClearStates();
}

extern "C" void DLLEXPORT IN_ActivateMouse( void )
{
	currentInput->IN_ActivateMouse();
}

extern "C" void DLLEXPORT IN_DeactivateMouse( void )
{
	currentInput->IN_DeactivateMouse();
}

extern "C" void DLLEXPORT IN_Accumulate( void )
{
	currentInput->IN_Accumulate();
}

void IN_Commands( void )
{
	currentInput->IN_Commands();
}

void IN_Shutdown( void )
{
	currentInput->IN_Shutdown();
}

void IN_Init( void )
{
#if SUPPORT_GOLDSOURCE_INPUT
	if (IsXashFWGS()) {
		gEngfuncs.Con_Printf( "FWGS Xash3D input is in use\n" );
		currentInput = &fwgsInput;
	} else {
		gEngfuncs.Con_Printf( "GoldSource input is in use\n" );
		currentInput = &goldSourceInput;
	}
#else
	currentInput = &fwgsInput;
#endif
	currentInput->IN_Init();
}

void IN_ResetMouse()
{
	currentInput->IN_ResetMouse();
}

void IgnoreNextMouseDelta()
{
	currentInput->IgnoreNextMouseDelta();
}

AbstractInput* CurrentMouseInput()
{
	return currentInput;
}
