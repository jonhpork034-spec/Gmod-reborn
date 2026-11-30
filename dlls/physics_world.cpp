// Physics world stub (Jolt Physics hook point).
//
// The module owns no simulation yet: GoldSrc still moves prop_sandbox entities.
// It exists so Stage 2 can swap the implementation without touching weapons or
// the spawn menu.
//
// Prop lifecycle arrives through sandbox_events.h, so this file never includes
// sandbox_system.cpp.

#include "extdll.h"
#include "util.h"
#include "cbase.h"
#include "physics_world.h"
#include "sandbox_prop.h"
#include "sandbox_events.h"

#define PHYS_MAX_BODIES 2048

static bool	s_bWorldReady = false;
static int	s_iNextBodyId = 1;
static int	s_iBodyCount = 0;
static float	s_flLastStepMs = 0.0f;

static PhysBody	s_Bodies[PHYS_MAX_BODIES];
static bool	s_BodyUsed[PHYS_MAX_BODIES];

class CPhysWorldEvents : public ISandboxEventListener
{
public:
	void OnPropRemoved( CPropSandbox *pProp, int ownerIndex )
	{
		(void)ownerIndex;
		Phys_DestroyPropBody( pProp );
	}

	void OnPropFrozen( CPropSandbox *pProp, bool frozen, CBasePlayer *pPlayer )
	{
		(void)pProp;
		(void)frozen;
		(void)pPlayer;
		// Stage 2: put the Jolt body to sleep / wake it here.
	}

	void OnPlayerDisconnect( int playerIndex )
	{
		(void)playerIndex;
		// Bodies remain owned by their props; sandbox_prop detaches ownership.
	}
};

static CPhysWorldEvents s_WorldEvents;

void Phys_InitWorld( void )
{
	if( s_bWorldReady )
		Phys_ShutdownWorld( );

	memset( s_Bodies, 0, sizeof( s_Bodies ));
	memset( s_BodyUsed, 0, sizeof( s_BodyUsed ));
	s_iNextBodyId = 1;
	s_iBodyCount = 0;
	s_flLastStepMs = 0.0f;
	s_bWorldReady = true;

	SBoxEvents_Register( &s_WorldEvents );

	ALERT( at_console, "[phys] world initialized (stub, Jolt hook ready)\n" );
}

void Phys_ShutdownWorld( void )
{
	if( !s_bWorldReady )
		return;

	SBoxEvents_Unregister( &s_WorldEvents );

	s_bWorldReady = false;
	s_iBodyCount = 0;
	s_flLastStepMs = 0.0f;
	memset( s_BodyUsed, 0, sizeof( s_BodyUsed ));

	ALERT( at_console, "[phys] world shut down\n" );
}

void Phys_Step( float dt )
{
	if( !s_bWorldReady )
		return;

	(void)dt;

	float t0 = g_engfuncs.pfnTime ? g_engfuncs.pfnTime( ) : 0.0f;

	// Stage 2: step the Jolt world here, then sync each CPropSandbox:
	//   pev->origin / pev->angles from the body transform
	//   pev->velocity  from linear velocity
	//   pev->avelocity from angular velocity

	float t1 = g_engfuncs.pfnTime ? g_engfuncs.pfnTime( ) : 0.0f;
	s_flLastStepMs = ( t1 - t0 ) * 1000.0f;
	if( s_flLastStepMs < 0.0f )
		s_flLastStepMs = 0.0f;
}

PhysBody *Phys_CreatePropBody( CPropSandbox *pProp )
{
	if( !s_bWorldReady || !pProp )
		return NULL;

	PhysBody *existing = SBox_GetPropBody( pProp );
	if( existing )
		return existing;

	for( int i = 0; i < PHYS_MAX_BODIES; i++ )
	{
		if( s_BodyUsed[i] )
			continue;

		PhysBody *body = &s_Bodies[i];
		body->id = s_iNextBodyId++;
		body->impl = NULL;
		s_BodyUsed[i] = true;
		s_iBodyCount++;
		SBox_SetPropBody( pProp, body );
		return body;
	}

	ALERT( at_console, "[phys] body pool exhausted (%d)\n", PHYS_MAX_BODIES );
	return NULL;
}

void Phys_DestroyPropBody( CPropSandbox *pProp )
{
	PhysBody *body = SBox_GetPropBody( pProp );
	if( !body )
		return;

	SBox_SetPropBody( pProp, NULL );
	body->impl = NULL;

	for( int i = 0; i < PHYS_MAX_BODIES; i++ )
	{
		if( &s_Bodies[i] == body )
		{
			s_BodyUsed[i] = false;
			break;
		}
	}

	if( s_iBodyCount > 0 )
		s_iBodyCount--;
}

int Phys_CreateWeld( CPropSandbox *pA, CPropSandbox *pB )
{
	if( !s_bWorldReady || !pA || !pB )
		return 0;

	// Stage 2: create a Jolt fixed constraint between the two bodies and
	// return its handle id.
	return 0;
}

void Phys_BreakConstraints( CPropSandbox *pProp )
{
	if( !s_bWorldReady || !pProp )
		return;

	// Stage 2: iterate and remove every constraint attached to this body.
}

int Phys_GetBodyCount( void )
{
	return s_iBodyCount;
}

float Phys_GetLastStepMs( void )
{
	return s_flLastStepMs;
}
