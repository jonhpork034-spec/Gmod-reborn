// Physgun grab/move/rotate/freeze implementation.

#include "extdll.h"
#include "util.h"
#include "cbase.h"
#include "player.h"
#include "weapons.h"
#include "sandbox_prop.h"
#include "physgun_controller.h"
#include <math.h>

// Hold distance in GoldSrc units. The camera lock lets the player rotate a
// grabbed prop; the hold point always stays on the crosshair ray.
#define PHYSGUN_MAX_RANGE	2048.0f
#define PHYSGUN_MIN_DIST	32.0f
#define PHYSGUN_MAX_DIST	2048.0f
#define PHYSGUN_DIST_STEP	32.0f
#define PHYSGUN_DIST_SMOOTH	1100.0f	// units per second
#define PHYSGUN_ROTATE_EPSILON	0.001f
#define PHYSGUN_TENSION_TO_BYTE	1.5f

static float Physgun_AngleDelta( float current, float reference )
{
	float delta = current - reference;

	while( delta > 180.0f ) delta -= 360.0f;
	while( delta < -180.0f ) delta += 360.0f;

	return delta;
}

void CPhysgunController::Reset( void )
{
	m_hGrabbed = (CBaseEntity *)NULL;
	m_vecGrabOffsetLocal = g_vecZero;
	m_vecLastGrabPoint = g_vecZero;
	m_vecLockAngles = g_vecZero;
	m_flHoldDistance = 128.0f;
	m_flHoldDistanceTarget = 128.0f;
	m_flLastUpdate = -1.0f;
	m_iBeamMode = PHYSGUN_BEAM_OFF;
	m_bUsingRotate = false;
}

void CPhysgunController::AdjustDistance( int dir )
{
	m_flHoldDistanceTarget += (float)dir * PHYSGUN_DIST_STEP;

	if( m_flHoldDistanceTarget < PHYSGUN_MIN_DIST )
		m_flHoldDistanceTarget = PHYSGUN_MIN_DIST;
	if( m_flHoldDistanceTarget > PHYSGUN_MAX_DIST )
		m_flHoldDistanceTarget = PHYSGUN_MAX_DIST;
}

void CPhysgunController::SendBeam( CPhysgun *pGun, int mode, int targetEnt,
	const Vector &endPos, const Vector &localOffset, bool force, int tension )
{
	if( !pGun )
		return;

	force = force || mode != m_iBeamMode;
	m_iBeamMode = mode;

	pGun->SendBeamState( mode, targetEnt, endPos, localOffset,
		(int)( m_flHoldDistance + 0.5f ), tension, force );
}

void CPhysgunController::ReleaseGrabbed( CPhysgun *pGun, CBasePlayer *pPlayer, bool freeze )
{
	CBaseEntity *pProp = m_hGrabbed;
	bool valid = pProp && pProp->pev && SBox_IsPropSandbox( pProp ) &&
		!FBitSet( pProp->pev->flags, FL_KILLME );

	Vector endPos = ( valid ? ( freeze ? m_vecLastGrabPoint : pProp->pev->origin ) : g_vecZero );
	int targetEnt = ( valid ? ENTINDEX( pProp->edict( )) : 0 );

	if( valid )
	{
		if( freeze )
			SBox_PropOnPhysgunFreeze( pProp, pPlayer );
		else
			SBox_PropOnPhysgunRelease( pProp, pPlayer );

		if( pPlayer )
		{
			EMIT_SOUND_DYN( pPlayer->edict( ), CHAN_WEAPON, freeze ?
				PHYSGUN_SOUND_FREEZE : PHYSGUN_SOUND_DROP, 0.45f, ATTN_NORM,
				0, freeze ? 120 : PITCH_NORM );
		}
	}

	m_hGrabbed = (CBaseEntity *)NULL;
	m_vecGrabOffsetLocal = g_vecZero;
	m_vecLastGrabPoint = g_vecZero;

	SendBeam( pGun, freeze ? PHYSGUN_BEAM_FREEZE : PHYSGUN_BEAM_OFF,
		targetEnt, endPos, g_vecZero, true );
}

void CPhysgunController::DropDeadHandle( CPhysgun *pGun )
{
	// gmod_undo/gmod_cleanup removed the prop under us: drop the handle
	// without touching a dead entity (EHANDLE already serial-checks reuse).
	m_hGrabbed = (CBaseEntity *)NULL;
	m_vecGrabOffsetLocal = g_vecZero;
	m_vecLastGrabPoint = g_vecZero;

	SendBeam( pGun, PHYSGUN_BEAM_OFF, 0, g_vecZero, g_vecZero, true );
}

void CPhysgunController::BeginGrab( CPhysgun *pGun, CBasePlayer *pPlayer, CBaseEntity *pProp,
	const Vector &vecSrc, const TraceResult &tr )
{
	Vector vecForward, vecRight, vecUp;

	m_hGrabbed = pProp;
	m_flHoldDistance = ( tr.vecEndPos - vecSrc ).Length( );
	if( m_flHoldDistance < PHYSGUN_MIN_DIST ) m_flHoldDistance = PHYSGUN_MIN_DIST;
	if( m_flHoldDistance > PHYSGUN_MAX_DIST ) m_flHoldDistance = PHYSGUN_MAX_DIST;
	m_flHoldDistanceTarget = m_flHoldDistance;
	m_vecLastGrabPoint = tr.vecEndPos;

	// Store the grab point in prop-local space. A world-space offset drifts
	// away from the cursor as soon as the prop rotates.
	Vector vecWorldOffset = pProp->pev->origin - tr.vecEndPos;
	UTIL_MakeVectorsPrivate( pProp->pev->angles, vecForward, vecRight, vecUp );
	m_vecGrabOffsetLocal = Vector( DotProduct( vecWorldOffset, vecForward ),
		DotProduct( vecWorldOffset, vecRight ),
		DotProduct( vecWorldOffset, vecUp ));

	SBox_PropOnPhysgunGrab( pProp, pPlayer );
	EMIT_SOUND( pPlayer->edict( ), CHAN_WEAPON, PHYSGUN_SOUND_GRAB, 0.55f, ATTN_NORM );
	pGun->SendWeaponAnim( PHYSGUN_FIRE1 );

	SendBeam( pGun, PHYSGUN_BEAM_HOLD, ENTINDEX( pProp->edict( )),
		tr.vecEndPos, m_vecGrabOffsetLocal, true );
}

void CPhysgunController::ComputeHoldTarget( const Vector &vecSrc, const Vector &vecDir,
	const Vector &vecAngles, Vector &outTarget, Vector &outGrabPoint ) const
{
	Vector vecForward, vecRight, vecUp;

	UTIL_MakeVectorsPrivate( vecAngles, vecForward, vecRight, vecUp );

	Vector vecWorldOffset = vecForward * m_vecGrabOffsetLocal.x +
		vecRight * m_vecGrabOffsetLocal.y +
		vecUp * m_vecGrabOffsetLocal.z;

	outGrabPoint = vecSrc + vecDir * m_flHoldDistance;
	outTarget = outGrabPoint + vecWorldOffset;
}

void CPhysgunController::UpdateHeld( CPhysgun *pGun, CBasePlayer *pPlayer, CBaseEntity *pGrabbed,
	const Vector &vecSrc, const Vector &vecDir, float flDeltaTime )
{
	Vector vecTarget, vecGrabPoint;

	ComputeHoldTarget( vecSrc, vecDir, pGrabbed->pev->angles, vecTarget, vecGrabPoint );
	m_vecLastGrabPoint = vecGrabPoint;

	float targetCoords[3] = { vecTarget.x, vecTarget.y, vecTarget.z };
	SBox_PropOnPhysgunMove( pGrabbed, pPlayer, targetCoords, flDeltaTime );

	Vector vecForward, vecRight, vecUp;
	UTIL_MakeVectorsPrivate( pGrabbed->pev->angles, vecForward, vecRight, vecUp );

	Vector vecCurrentGrab = pGrabbed->pev->origin +
		vecForward * m_vecGrabOffsetLocal.x +
		vecRight * m_vecGrabOffsetLocal.y +
		vecUp * m_vecGrabOffsetLocal.z;

	float tension = ( vecGrabPoint - vecCurrentGrab ).Length( );
	int tensionByte = (int)( tension * PHYSGUN_TENSION_TO_BYTE );

	if( tensionByte < 0 ) tensionByte = 0;
	if( tensionByte > 255 ) tensionByte = 255;

	SendBeam( pGun, PHYSGUN_BEAM_HOLD, ENTINDEX( pGrabbed->edict( )),
		vecGrabPoint, m_vecGrabOffsetLocal, false, tensionByte );
}

void CPhysgunController::UpdateRotation( CBasePlayer *pPlayer, CBaseEntity *pGrabbed )
{
	if( !m_bUsingRotate || !pGrabbed || !pPlayer )
		return;

	// The client locks its camera on the frame E+LMB starts and stores the
	// same angle. Because it resets the camera every frame, the raw view
	// angle the server sees is lock + this frame's mouse delta.
	Vector vecViewAngles = pPlayer->pev->v_angle;
	float dpitch = Physgun_AngleDelta( vecViewAngles.x, m_vecLockAngles.x );
	float dyaw = Physgun_AngleDelta( vecViewAngles.y, m_vecLockAngles.y );

	if( fabsf( dpitch ) < PHYSGUN_ROTATE_EPSILON && fabsf( dyaw ) < PHYSGUN_ROTATE_EPSILON )
		return;

	SBox_PropOnPhysgunRotate( pGrabbed, pPlayer, dpitch, dyaw );
}

static bool Physgun_CanGrab( CBaseEntity *pEntity, int playerIdx )
{
	if( !SBox_IsPropSandbox( pEntity ) || !pEntity->pev )
		return false;

	if( FBitSet( pEntity->pev->flags, FL_KILLME ))
		return false;

	CPropSandbox *pProp = (CPropSandbox *)pEntity;

	// Another player already owns this body; stealing would make both
	// controllers fight over the same rigid body.
	if( pProp->m_bHeld && pProp->m_iHolderIndex != playerIdx )
		return false;

	return true;
}

void CPhysgunController::Update( CPhysgun *pGun, CBasePlayer *pPlayer )
{
	if( !pGun || !pPlayer )
		return;

	if( !pPlayer->IsAlive( ))
	{
		ReleaseGrabbed( pGun, pPlayer, false );
		return;
	}

	float now = gpGlobals->time;
	float dt = now - m_flLastUpdate;
	if( dt < 0.0f || dt > 0.1f )
		dt = 0.016f;
	m_flLastUpdate = now;

	// Smooth wheel steps so the prop eases in/out instead of teleporting.
	float distDiff = m_flHoldDistanceTarget - m_flHoldDistance;
	float distStep = PHYSGUN_DIST_SMOOTH * dt;
	if( fabsf( distDiff ) <= distStep )
		m_flHoldDistance = m_flHoldDistanceTarget;
	else
		m_flHoldDistance += ( distDiff > 0.0f ) ? distStep : -distStep;

	int buttons = pPlayer->pev->button;
	bool attack1 = ( buttons & IN_ATTACK ) != 0;
	bool useHeld = ( buttons & IN_USE ) != 0;
	bool attackPressed = ( pPlayer->m_afButtonPressed & IN_ATTACK ) != 0;
	bool attack2Pressed = ( pPlayer->m_afButtonPressed & IN_ATTACK2 ) != 0;

	Vector vecViewAngles = pPlayer->pev->v_angle;

	// Capture the rotation lock on the same first frame the client does,
	// even before a prop is grabbed. That keeps both sides in sync and
	// removes the old one-frame offset that made the prop spin.
	if( attack1 && useHeld )
	{
		if( !m_bUsingRotate )
		{
			m_bUsingRotate = true;
			m_vecLockAngles = vecViewAngles;
		}
	}
	else
	{
		m_bUsingRotate = false;
	}

	if( !attack1 )
	{
		if( (CBaseEntity *)m_hGrabbed != NULL )
			ReleaseGrabbed( pGun, pPlayer, false );
		else if( m_iBeamMode != PHYSGUN_BEAM_OFF )
			SendBeam( pGun, PHYSGUN_BEAM_OFF, 0, g_vecZero, g_vecZero, true );

		pGun->WeaponIdle( );
		return;
	}

	CBaseEntity *pGrabbed = m_hGrabbed;

	if( pGrabbed && ( !pGrabbed->pev || !SBox_IsPropSandbox( pGrabbed ) ||
	    FBitSet( pGrabbed->pev->flags, FL_KILLME )))
	{
		DropDeadHandle( pGun );
		pGrabbed = NULL;
	}

	// RMB freezes the held prop and lets go. LMB can stay down: the frozen
	// prop is skipped below until the next fresh click, so the player can
	// immediately grab another one.
	if( pGrabbed && attack2Pressed )
	{
		ReleaseGrabbed( pGun, pPlayer, true );
		return;
	}

	Vector vecAim = m_bUsingRotate ? m_vecLockAngles : vecViewAngles;

	UTIL_MakeVectors( vecAim + pPlayer->pev->punchangle );

	Vector vecSrc = pPlayer->GetGunPosition( );
	Vector vecDir = gpGlobals->v_forward;

	if( pGrabbed )
	{
		UpdateRotation( pPlayer, pGrabbed );
		UpdateHeld( pGun, pPlayer, pGrabbed, vecSrc, vecDir, dt );
		return;
	}

	// Not holding anything: trace for a prop_sandbox.
	TraceResult tr;
	Vector vecEnd = vecSrc + vecDir * PHYSGUN_MAX_RANGE;
	UTIL_TraceLine( vecSrc, vecEnd, dont_ignore_monsters, pPlayer->edict( ), &tr );

	int playerIdx = ENTINDEX( pPlayer->edict( ));

	if( tr.flFraction < 1.0f && !FNullEnt( tr.pHit ))
	{
		CBaseEntity *pHit = CBaseEntity::Instance( tr.pHit );

		if( Physgun_CanGrab( pHit, playerIdx ) &&
		    ( !SBox_PropIsFrozen( pHit ) || attackPressed ))
		{
			BeginGrab( pGun, pPlayer, pHit, vecSrc, tr );
			return;
		}
	}

	// Searching beam (missed, non-prop or frozen prop held down).
	bool justStarted = ( m_iBeamMode != PHYSGUN_BEAM_SEARCH );

	if( justStarted && m_iBeamMode == PHYSGUN_BEAM_OFF )
	{
		EMIT_SOUND( pPlayer->edict( ), CHAN_WEAPON, PHYSGUN_SOUND_GRAB, 0.35f, ATTN_NORM );
		pGun->SendWeaponAnim( PHYSGUN_FIRE1 );
	}

	SendBeam( pGun, PHYSGUN_BEAM_SEARCH, 0, tr.vecEndPos, g_vecZero, justStarted );
}
