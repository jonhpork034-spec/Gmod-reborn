// Sandbox prop entity implementation.
//
// GoldSrc keeps entity ownership and traces. When physics is enabled Jolt
// drives the transform through the Phys_* API; otherwise the same hooks fall
// back to GoldSrc movement.

#include "extdll.h"
#include "util.h"
#include "cbase.h"
#include "player.h"
#include "sandbox_prop.h"
#include "sandbox_events.h"
#include "physics_world.h"
#include <math.h>
#include <string.h>

static int g_iPropCount[SBOX_MAX_PLAYERS];
static int g_iPropTotal = 0;

// GoldSrc fallback hold controller. Kept in the same units as the Jolt spring
// in physics_world.cpp (40 units = 1 m): 200 1/s^2, 28 1/s, 20 m/s = 800 u/s.
#define PHYSGUN_SPRING_STIFFNESS	200.0f
#define PHYSGUN_SPRING_DAMPING		28.0f
#define PHYSGUN_MAX_ACCEL		10400.0f
#define PHYSGUN_MAX_SPEED		800.0f
#define PHYSGUN_MAX_RELEASE_SPEED	1000.0f

LINK_ENTITY_TO_CLASS( prop_sandbox, CPropSandbox )

CPropSandbox *CPropSandbox::CreateProp( const SBoxModel *model, const Vector &origin, const Vector &angles, int ownerIndex )
{
	edict_t *pent;
	CPropSandbox *pProp;

	if( !model )
		return NULL;

	pent = CREATE_NAMED_ENTITY( MAKE_STRING( "prop_sandbox" ));
	if( FNullEnt( pent ))
		return NULL;

	pProp = (CPropSandbox *)GET_PRIVATE( pent );
	if( !pProp )
		return NULL;

	pProp->m_iszModel = ALLOC_STRING( model->name );
	pProp->m_vecMins = model->mins;
	pProp->m_vecMaxs = model->maxs;
	pProp->m_bCounted = false;
	pProp->m_iOwnerIndex = ownerIndex;
	pProp->m_iHolderIndex = 0;
	pProp->m_bFrozen = false;
	pProp->m_bHeld = false;
	pProp->m_pPhysBody = NULL;
	// Keep pev->owner NULL so traces (physgun/bullets) and player collisions hit this prop.
	pProp->pev->owner = NULL;
	pProp->pev->origin = origin;
	pProp->pev->angles = angles;

	DispatchSpawn( pent );
	return pProp;
}

void CPropSandbox::Spawn( void )
{
	pev->solid = SOLID_BBOX;
	pev->movetype = MOVETYPE_TOSS;
	pev->takedamage = DAMAGE_YES;
	pev->health = 35;
	pev->gravity = 1.0f;
	pev->friction = 0.8f;
	pev->dmgtime = 0;

	SET_MODEL( ENT( pev ), STRING( m_iszModel ));
	UTIL_SetSize( pev, m_vecMins, m_vecMaxs );
	if( pev->maxs.x <= pev->mins.x || pev->maxs.y <= pev->mins.y || pev->maxs.z <= pev->mins.z )
	{
		// Never hand an empty bbox to Jolt (it would make a 0.05 m cube).
		pev->mins = m_vecMins;
		pev->maxs = m_vecMaxs;
	}
	UTIL_SetOrigin( pev, pev->origin );

	m_pPhysBody = Phys_CreatePropBody( this );

	if( Phys_IsEnabled( ))
	{
		// Jolt owns the transform. MOVETYPE_NONE keeps the engine from
		// integrating pev->velocity a second time on top of the body.
		pev->movetype = MOVETYPE_NONE;
		pev->gravity = 0.0f;
		pev->velocity = g_vecZero;
		pev->avelocity = g_vecZero;
	}

	SetThink( &CPropSandbox::Think );
	pev->nextthink = gpGlobals->time + 0.5f;

	if( !m_bCounted )
	{
		m_bCounted = true;
		g_iPropTotal++;
		if( m_iOwnerIndex > 0 && m_iOwnerIndex < SBOX_MAX_PLAYERS )
			g_iPropCount[m_iOwnerIndex]++;
	}
}

void CPropSandbox::Think( void )
{
	if( !m_bHeld && !m_bFrozen )
	{
		Vector vel = pev->velocity;
		float speed = vel.Length( );

		if( speed > 1000.0f )
			pev->velocity = vel * ( 1000.0f / speed );

		if( pev->avelocity.x >  360.0f ) pev->avelocity.x =  360.0f;
		if( pev->avelocity.x < -360.0f ) pev->avelocity.x = -360.0f;
		if( pev->avelocity.y >  360.0f ) pev->avelocity.y =  360.0f;
		if( pev->avelocity.y < -360.0f ) pev->avelocity.y = -360.0f;
		if( pev->avelocity.z >  360.0f ) pev->avelocity.z =  360.0f;
		if( pev->avelocity.z < -360.0f ) pev->avelocity.z = -360.0f;
	}

	if( pev->origin.z < -4096.0f || pev->origin.z > 16384.0f ||
	    fabs( pev->origin.x ) > 20000.0f || fabs( pev->origin.y ) > 20000.0f )
	{
		UTIL_Remove( this );
		return;
	}

	pev->nextthink = gpGlobals->time + 0.5f;
}

void CPropSandbox::Killed( entvars_t *pevAttacker, int iGib )
{
	(void)pevAttacker;
	(void)iGib;
	UTIL_Remove( this );
}

void CPropSandbox::UpdateOnRemove( void )
{
	if( m_bCounted )
	{
		m_bCounted = false;

		if( g_iPropTotal > 0 )
			g_iPropTotal--;

		if( m_iOwnerIndex > 0 && m_iOwnerIndex < SBOX_MAX_PLAYERS &&
		    g_iPropCount[m_iOwnerIndex] > 0 )
			g_iPropCount[m_iOwnerIndex]--;
	}

	// physics_world listens to this and releases the rigid body. Keeping the
	// call out of here is what removes the prop -> physics_world dependency.
	SBoxEvents_PropRemoved( this, m_iOwnerIndex );

	m_iHolderIndex = 0;
	m_bHeld = false;

	CBaseEntity::UpdateOnRemove( );
}

void CPropSandbox::TraceAttack( entvars_t *pevAttacker, float flDamage, Vector vecDir,
	TraceResult *ptr, int bitsDamageType )
{
	if( Phys_IsEnabled( ) && ptr && flDamage > 0.0f )
	{
		Vector dir = vecDir;
		float length = dir.Length( );

		if( length > 0.001f )
		{
			dir = dir / length;

			float speed = flDamage * 2.0f;
			if( speed > 400.0f )
				speed = 400.0f;

			Phys_ApplyImpulse( this, dir * speed, ptr->vecEndPos );
		}
	}

	CBaseAnimating::TraceAttack( pevAttacker, flDamage, vecDir, ptr, bitsDamageType );
}

int CPropSandbox::TakeDamage( entvars_t *pevInflictor, entvars_t *pevAttacker, float flDamage, int bitsDamageType )
{
	if( flDamage <= 0.0f || !pev->takedamage )
		return 0;

	if( flDamage > 1000.0f )
		flDamage = 1000.0f;

	if( Phys_IsEnabled( ) && ( bitsDamageType & DMG_BLAST ) && pevInflictor )
	{
		Vector dir = pev->origin - pevInflictor->origin;
		float length = dir.Length( );

		if( length > 1.0f )
			dir = dir / length;
		else
			dir = Vector( 0, 0, 1 );

		float speed = flDamage * 3.0f;
		if( speed > 600.0f )
			speed = 600.0f;

		Phys_ApplyImpulse( this, dir * speed, g_vecZero );
	}

	pev->health -= flDamage;
	if( pev->health <= 0.0f )
		Killed( pevAttacker, 0 );

	return 1;
}

void CPropSandbox::OnPhysgunGrab( CBasePlayer *pPlayer )
{
	bool wasFrozen = m_bFrozen;

	m_bFrozen = false;
	m_bHeld = true;
	m_iHolderIndex = pPlayer ? ENTINDEX( pPlayer->edict( )) : 0;
	if( m_iHolderIndex < 0 || m_iHolderIndex >= SBOX_MAX_PLAYERS )
		m_iHolderIndex = 0;
	pev->movetype = Phys_IsEnabled( ) ? MOVETYPE_NONE : MOVETYPE_FLY;
	pev->gravity = 0.0f;
	pev->avelocity = g_vecZero;
	pev->flags &= ~FL_ONGROUND;

	if( wasFrozen )
		SBoxEvents_PropFrozen( this, false, pPlayer );
	Phys_SetPropHeld( this, true );

	ALERT( at_console, "[physgun] grabbed %s (player %d)\n", STRING( pev->classname ), m_iHolderIndex );
}

void CPropSandbox::OnPhysgunMove( CBasePlayer *pPlayer, const Vector &vecTarget, float flDeltaTime )
{
	(void)pPlayer;

	float dt = flDeltaTime;
	if( dt < 0.0f )
		dt = 0.0f;
	if( dt > 0.05f )
		dt = 0.05f;

	Vector delta = vecTarget - pev->origin;
	Vector accel = delta * PHYSGUN_SPRING_STIFFNESS - pev->velocity * PHYSGUN_SPRING_DAMPING;
	float accelLen = accel.Length( );

	if( accelLen > PHYSGUN_MAX_ACCEL )
		accel = accel * ( PHYSGUN_MAX_ACCEL / accelLen );

	if( dt > 0.0f )
	{
		Vector velocity = pev->velocity + accel * dt;
		float speed = velocity.Length( );

		if( speed > PHYSGUN_MAX_SPEED )
			velocity = velocity * ( PHYSGUN_MAX_SPEED / speed );

		pev->velocity = velocity;
	}

	pev->flags &= ~FL_ONGROUND;

	// Jolt drives the body itself; this call only updates its spring target.
	Phys_MoveProp( this, vecTarget, dt );
}

void CPropSandbox::OnPhysgunRotate( CBasePlayer *pPlayer, float flPitchDelta, float flYawDelta )
{
	if( Phys_IsEnabled( ))
	{
		const float d2r = 3.14159265f / 180.0f;

		// No mouse movement this frame: keep the target. The angular PD
		// controller still has to finish the rotation requested last frame.
		// Clearing it here made the prop stop after a single 1/60 step.
		if( fabsf( flPitchDelta ) < 0.001f && fabsf( flYawDelta ) < 0.001f )
			return;

		// Yaw follows the world Z axis; pitch follows the player's right
		// axis so the prop tilts in the same direction as the view.
		if( fabsf( flYawDelta ) >= 0.001f )
			Phys_RotatePropAxis( this, Vector( 0, 0, 1 ), flYawDelta * d2r );

		if( fabsf( flPitchDelta ) >= 0.001f )
		{
			Vector vecRight( 0, -1, 0 );

			if( pPlayer )
			{
				UTIL_MakeVectors( pPlayer->pev->v_angle );
				vecRight = gpGlobals->v_right;
			}

			Phys_RotatePropAxis( this, vecRight, -flPitchDelta * d2r );
		}
		return;
	}

	pev->angles.x = UTIL_AngleMod( pev->angles.x + flPitchDelta );
	pev->angles.y = UTIL_AngleMod( pev->angles.y + flYawDelta );
}

void CPropSandbox::OnPhysgunRelease( CBasePlayer *pPlayer )
{
	(void)pPlayer;

	bool wasHeld = m_bHeld;
	m_bHeld = false;
	m_iHolderIndex = 0;
	if( Phys_IsEnabled( ))
	{
		Phys_SetPropHeld( this, false );
		pev->movetype = MOVETYPE_NONE;
		pev->gravity = 0.0f;
	}
	else if( !m_bFrozen )
	{
		pev->movetype = MOVETYPE_TOSS;
		pev->gravity = 1.0f;

		float speed = pev->velocity.Length( );
		if( speed > PHYSGUN_MAX_RELEASE_SPEED )
			pev->velocity = pev->velocity * ( PHYSGUN_MAX_RELEASE_SPEED / speed );
	}
	if( wasHeld )
		ALERT( at_console, "[physgun] released %s\n", STRING( pev->classname ));
}

void CPropSandbox::OnPhysgunFreeze( CBasePlayer *pPlayer )
{
	bool wasFrozen = m_bFrozen;
	bool wasHeld = m_bHeld;

	m_bHeld = false;
	m_iHolderIndex = 0;
	m_bFrozen = true;
	pev->movetype = MOVETYPE_NONE;
	pev->velocity = g_vecZero;
	pev->avelocity = g_vecZero;
	pev->gravity = 0.0f;

	if( !wasFrozen )
		SBoxEvents_PropFrozen( this, true, pPlayer );

	if( wasHeld )
		ALERT( at_console, "[physgun] froze %s\n", STRING( pev->classname ));
}

bool SBox_IsPropSandbox( CBaseEntity *pEntity )
{
	return pEntity && FClassnameIs( pEntity->pev, "prop_sandbox" );
}

bool SBox_PropIsFrozen( CBaseEntity *pEntity )
{
	if( !SBox_IsPropSandbox( pEntity ))
		return false;
	return ((CPropSandbox *)pEntity)->m_bFrozen;
}

void SBox_PropOnPhysgunGrab( CBaseEntity *pEntity, CBasePlayer *pPlayer )
{
	if( SBox_IsPropSandbox( pEntity ))
		((CPropSandbox *)pEntity)->OnPhysgunGrab( pPlayer );
}

void SBox_PropOnPhysgunMove( CBaseEntity *pEntity, CBasePlayer *pPlayer, const float *vecTarget, float flDeltaTime )
{
	if( SBox_IsPropSandbox( pEntity ) && vecTarget )
		((CPropSandbox *)pEntity)->OnPhysgunMove( pPlayer, Vector( vecTarget[0], vecTarget[1], vecTarget[2] ), flDeltaTime );
}

void SBox_PropOnPhysgunRotate( CBaseEntity *pEntity, CBasePlayer *pPlayer, float flPitchDelta, float flYawDelta )
{
	if( SBox_IsPropSandbox( pEntity ))
		((CPropSandbox *)pEntity)->OnPhysgunRotate( pPlayer, flPitchDelta, flYawDelta );
}

void SBox_PropOnPhysgunRelease( CBaseEntity *pEntity, CBasePlayer *pPlayer )
{
	if( SBox_IsPropSandbox( pEntity ))
		((CPropSandbox *)pEntity)->OnPhysgunRelease( pPlayer );
}

void SBox_PropOnPhysgunFreeze( CBaseEntity *pEntity, CBasePlayer *pPlayer )
{
	if( SBox_IsPropSandbox( pEntity ))
		((CPropSandbox *)pEntity)->OnPhysgunFreeze( pPlayer );
}

PhysBody *SBox_GetPropBody( CPropSandbox *pProp )
{
	return pProp ? pProp->m_pPhysBody : NULL;
}

void SBox_SetPropBody( CPropSandbox *pProp, PhysBody *pBody )
{
	if( pProp )
		pProp->m_pPhysBody = pBody;
}

int SBox_PropCount( int playerIdx )
{
	if( playerIdx <= 0 || playerIdx >= SBOX_MAX_PLAYERS )
		return 0;
	return g_iPropCount[playerIdx];
}

int SBox_PropCountTotal( void )
{
	return g_iPropTotal;
}

void SBox_PropResetCounts( void )
{
	memset( g_iPropCount, 0, sizeof( g_iPropCount ));
	g_iPropTotal = 0;
}

static bool SBox_PropIsProtected( edict_t *pent )
{
	if( FNullEnt( pent ) || pent == ENT( 0 ) || pent->free )
		return true;
	if( FBitSet( pent->v.flags, FL_CLIENT | FL_KILLME ))
		return true;
	return false;
}

void SBox_PropOnPlayerDisconnect( int playerIdx )
{
	edict_t *pent = NULL;

	if( playerIdx <= 0 || playerIdx >= SBOX_MAX_PLAYERS )
		return;

	// Xash returns the world edict (not NULL) when the search is done.
	while(( pent = FIND_ENTITY_BY_STRING( pent, "classname", "prop_sandbox" )) != NULL )
	{
		CPropSandbox *pProp;

		if( FNullEnt( pent ) || pent == ENT( 0 ))
			break;
		if( SBox_PropIsProtected( pent ))
			continue;

		pProp = (CPropSandbox *)CBaseEntity::Instance( pent );
		if( !pProp )
			continue;

		// The player cannot keep holding a prop after leaving the server.
		if( pProp->m_bHeld && pProp->m_iHolderIndex == playerIdx )
			pProp->OnPhysgunRelease( NULL );

		if( pProp->m_iOwnerIndex == playerIdx )
		{
			if( g_iPropCount[playerIdx] > 0 )
				g_iPropCount[playerIdx]--;
			pProp->m_iOwnerIndex = 0;
		}
	}

	g_iPropCount[playerIdx] = 0;
}
