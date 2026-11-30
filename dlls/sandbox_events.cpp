// Sandbox event bus implementation. No engine/physics dependencies.

#include "sandbox_events.h"

#define SBOX_EVENT_LISTENERS 16

static ISandboxEventListener	*g_Listeners[SBOX_EVENT_LISTENERS];
static int			g_iListenerCount = 0;

void SBoxEvents_Init( void )
{
	g_iListenerCount = 0;
	for( int i = 0; i < SBOX_EVENT_LISTENERS; i++ )
		g_Listeners[i] = 0;
}

void SBoxEvents_Shutdown( void )
{
	SBoxEvents_Init( );
}

void SBoxEvents_Register( ISandboxEventListener *pListener )
{
	if( !pListener )
		return;

	for( int i = 0; i < g_iListenerCount; i++ )
	{
		if( g_Listeners[i] == pListener )
			return;
	}

	if( g_iListenerCount >= SBOX_EVENT_LISTENERS )
		return;

	g_Listeners[g_iListenerCount++] = pListener;
}

void SBoxEvents_Unregister( ISandboxEventListener *pListener )
{
	for( int i = 0; i < g_iListenerCount; i++ )
	{
		if( g_Listeners[i] != pListener )
			continue;

		for( int j = i; j < g_iListenerCount - 1; j++ )
			g_Listeners[j] = g_Listeners[j + 1];

		g_iListenerCount--;
		g_Listeners[g_iListenerCount] = 0;
		return;
	}
}

void SBoxEvents_PropRemoved( CPropSandbox *pProp, int ownerIndex )
{
	for( int i = 0; i < g_iListenerCount; i++ )
		g_Listeners[i]->OnPropRemoved( pProp, ownerIndex );
}

void SBoxEvents_PropFrozen( CPropSandbox *pProp, bool frozen, CBasePlayer *pPlayer )
{
	for( int i = 0; i < g_iListenerCount; i++ )
		g_Listeners[i]->OnPropFrozen( pProp, frozen, pPlayer );
}

void SBoxEvents_PlayerDisconnect( int playerIndex )
{
	for( int i = 0; i < g_iListenerCount; i++ )
		g_Listeners[i]->OnPlayerDisconnect( playerIndex );
}
