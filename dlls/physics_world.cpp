// Physics world stub (Jolt Physics hook point).
//
// The module owns no simulation yet: GoldSrc still moves prop_sandbox entities.
// It exists so Stage 2 can swap the implementation without touching weapons or
// the spawn menu.

#include "extdll.h"
#include "util.h"
#include "cbase.h"
#include "physics_world.h"

#define PHYS_MAX_BODIES 2048

static bool	s_bWorldReady = false;
static int	s_iNextBodyId = 1;
static int	s_iBodyCount = 0;

static PhysBody	s_Bodies[PHYS_MAX_BODIES];
static bool	s_BodyUsed[PHYS_MAX_BODIES];

void Phys_InitWorld( void )
{
	if( s_bWorldReady )
		Phys_ShutdownWorld( );

	memset( s_Bodies, 0, sizeof( s_Bodies ));
	memset( s_BodyUsed, 0, sizeof( s_BodyUsed ));
	s_iNextBodyId = 1;
	s_iBodyCount = 0;
	s_bWorldReady = true;

	ALERT( at_console, "[phys] world initialized (stub, Jolt hook ready)\n" );
}

void Phys_ShutdownWorld( void )
{
	if( !s_bWorldReady )
		return;

	s_bWorldReady = false;
	s_iBodyCount = 0;
	memset( s_BodyUsed, 0, sizeof( s_BodyUsed ));

	ALERT( at_console, "[phys] world shut down\n" );
}

void Phys_Step( float dt )
{
	if( !s_bWorldReady )
		return;

	(void)dt;

	// Stage 2: step the Jolt world here, then sync each CPropSandbox:
	//   pev->origin / pev->angles from the body transform
	//   pev->velocity  from linear velocity
	//   pev->avelocity from angular velocity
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
