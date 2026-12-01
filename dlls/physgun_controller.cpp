// Physgun grab/move/rotate/freeze implementation.

#include "extdll.h"
#include "util.h"
#include "cbase.h"
#include "player.h"
#include "weapons.h"
#include "sandbox_prop.h"
#include "physgun_controller.h"
#include <math.h>

#define PHYSGUN_MAX_RANGE     2048.0f
#define PHYSGUN_MIN_DIST      48.0f
#define PHYSGUN_MAX_DIST      1024.0f
#define PHYSGUN_DIST_STEP     28.0f

void CPhysgunController::Reset( void )
{
	m_hGrabbed = (CBaseEntity *)NULL;
	m_vecGrabOffset = g_vecZero;
	m_vecLockAngles = g_vecZero;
	m_flHoldDistance = 128.0f;
	m_flLastUpdate = 0.0f;
	m_bBeamActive = false;
	m_bUsingRotate = false;
	m_bWaitRelease = false;
}

void CPhysgunController::AdjustDistance( int dir )
{
	m_flHoldDistance += (float)dir * PHYSGUN_DIST_STEP;
	if( m_flHoldDistance < PHYSGUN_MIN_DIST )
		m_flHoldDistance = PHYSGUN_MIN_DIST;
	if( m_flHoldDistance > PHYSGUN_MAX_DIST )
		m_flHoldDistance = PHYSGUN_MAX_DIST;
}

void CPhysgunController::ReleaseGrabbed( CPhysgun *pGun, CBasePlayer *pPlayer, bool freeze )
{
	CBaseEntity *pProp = m_hGrabbed;

	if( pProp && pProp->pev && SBox_IsPropSandbox( pProp ) &&
	    !FBitSet( pProp->pev->flags, FL_KILLME ))
	{
		if( freeze )
			SBox_PropOnPhysgunFreeze( pProp, pPlayer );
		else
			SBox_PropOnPhysgunRelease( pProp, pPlayer );
	}

	m_hGrabbed = (CBaseEntity *)NULL;
	m_bUsingRotate = false;

	if( m_bBeamActive )
	{
		m_bBeamActive = false;
		if( pPlayer )
			EMIT_SOUND( pPlayer->edict(), CHAN_WEAPON, PHYSGUN_SOUND_DROP, 0.45f, ATTN_NORM );
		if( pGun )
			pGun->SendBeamState( 0, 0, g_vecZero, true );
	}
}

void CPhysgunController::DropDeadHandle( CPhysgun *pGun )
{
	// gmod_undo/gmod_cleanup removed the prop under us: drop the handle
	// without touching a dead entity (EHANDLE already serial-checks reuse).
	m_hGrabbed = (CBaseEntity *)NULL;
	m_bUsingRotate = false;

	if( m_bBeamActive )
	{
		m_bBeamActive = false;
		if( pGun )
			pGun->SendBeamState( 0, 0, g_vecZero, true );
	}
}

void CPhysgunController::BeginGrab( CPhysgun *pGun, CBasePlayer *pPlayer, CBaseEntity *pProp,
	const Vector &vecSrc, const TraceResult &tr )
{
	m_hGrabbed = pProp;
	m_flHoldDistance = ( tr.vecEndPos - vecSrc ).Length( );
	if( m_flHoldDistance < PHYSGUN_MIN_DIST ) m_flHoldDistance = PHYSGUN_MIN_DIST;
	if( m_flHoldDistance > PHYSGUN_MAX_DIST ) m_flHoldDistance = PHYSGUN_MAX_DIST;
	m_vecGrabOffset = pProp->pev->origin - tr.vecEndPos;
	m_bUsingRotate = false;

	SBox_PropOnPhysgunGrab( pProp, pPlayer );
	EMIT_SOUND( pPlayer->edict(), CHAN_WEAPON, PHYSGUN_SOUND_GRAB, 0.55f, ATTN_NORM );
	pGun->SendWeaponAnim( PHYSGUN_FIRE1 );

	m_bBeamActive = true;
	pGun->SendBeamState( 2, ENTINDEX( pProp->edict() ), pProp->pev->origin, true );
}

void CPhysgunController::UpdateHeld( CPhysgun *pGun, CBasePlayer *pPlayer, CBaseEntity *pGrabbed,
	const Vector &vecSrc, const Vector &vecDir, float flDeltaTime )
{
	Vector vecTarget = vecSrc + vecDir * m_flHoldDistance + m_vecGrabOffset;
	float targetCoords[3] = { vecTarget.x, vecTarget.y, vecTarget.z };
	SBox_PropOnPhysgunMove( pGrabbed, pPlayer, targetCoords, flDeltaTime );

	bool justStarted = !m_bBeamActive;
	m_bBeamActive = true;
	pGun->SendBeamState( 2, ENTINDEX( pGrabbed->edict() ), pGrabbed->pev->origin, justStarted );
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

	float dt = gpGlobals->time - m_flLastUpdate;
	if( dt <= 0.0f || dt > 0.1f )
		dt = 0.016f;
	m_flLastUpdate = gpGlobals->time;

	int buttons = pPlayer->pev->button;
	bool attack1 = ( buttons & IN_ATTACK ) != 0;
	bool attack2 = ( buttons & IN_ATTACK2 ) != 0;
	bool useHeld = ( buttons & IN_USE ) != 0;

	if( !attack1 )
		m_bWaitRelease = false;

	if( !attack1 || m_bWaitRelease )
	{
		if( m_bBeamActive || (CBaseEntity *)m_hGrabbed != NULL )
			ReleaseGrabbed( pGun, pPlayer, false );
		pGun->WeaponIdle( );
		return;
	}

	CBaseEntity *pGrabbed = m_hGrabbed;

	// Freeze on RMB while holding a prop.
	if( pGrabbed && attack2 )
	{
		ReleaseGrabbed( pGun, pPlayer, true );
		m_bWaitRelease = true;
		return;
	}

	Vector vecViewAngles = pPlayer->pev->v_angle;
	if( pGrabbed && useHeld )
	{
		if( !m_bUsingRotate )
		{
			m_bUsingRotate = true;
			m_vecLockAngles = vecViewAngles;
		}
		else
		{
			float dpitch = vecViewAngles.x - m_vecLockAngles.x;
			float dyaw = vecViewAngles.y - m_vecLockAngles.y;
			if( dyaw > 180.0f ) dyaw -= 360.0f;
			if( dyaw < -180.0f ) dyaw += 360.0f;
			if( dpitch > 180.0f ) dpitch -= 360.0f;
			if( dpitch < -180.0f ) dpitch += 360.0f;

			if( fabs( dpitch ) > 0.001f || fabs( dyaw ) > 0.001f )
			{
				SBox_PropOnPhysgunRotate( pGrabbed, pPlayer, dpitch * 2.0f, dyaw * 2.0f );
				// Keep m_vecLockAngles at the angle captured when rotation
				// started. The client resets its view to that same angle every
				// frame, so each delta is this frame's mouse movement.
			}
			else
			{
				SBox_PropOnPhysgunRotate( pGrabbed, pPlayer, 0.0f, 0.0f );
			}
		}
		vecViewAngles = m_vecLockAngles;
	}
	else
	{
		m_bUsingRotate = false;
		if( pGrabbed )
			SBox_PropOnPhysgunRotate( pGrabbed, pPlayer, 0.0f, 0.0f );
	}

	UTIL_MakeVectors( vecViewAngles + pPlayer->pev->punchangle );
	Vector vecSrc = pPlayer->GetGunPosition( );
	Vector vecDir = gpGlobals->v_forward;

	if( pGrabbed )
	{
		if( !pGrabbed->pev || !SBox_IsPropSandbox( pGrabbed ) ||
		    FBitSet( pGrabbed->pev->flags, FL_KILLME ))
		{
			DropDeadHandle( pGun );
			return;
		}

		UpdateHeld( pGun, pPlayer, pGrabbed, vecSrc, vecDir, dt );
		return;
	}

	// Not holding anything yet: trace for prop_sandbox.
	TraceResult tr;
	Vector vecEnd = vecSrc + vecDir * PHYSGUN_MAX_RANGE;
	UTIL_TraceLine( vecSrc, vecEnd, dont_ignore_monsters, pPlayer->edict(), &tr );

	if( tr.flFraction < 1.0f && !FNullEnt( tr.pHit ))
	{
		CBaseEntity *pHit = CBaseEntity::Instance( tr.pHit );
		if( SBox_IsPropSandbox( pHit ) && !FBitSet( pHit->pev->flags, FL_KILLME ))
		{
			BeginGrab( pGun, pPlayer, pHit, vecSrc, tr );
			return;
		}
	}

	// Searching beam (missed or hit non-prop).
	bool justStarted = !m_bBeamActive;
	if( justStarted )
	{
		EMIT_SOUND( pPlayer->edict(), CHAN_WEAPON, PHYSGUN_SOUND_GRAB, 0.35f, ATTN_NORM );
		pGun->SendWeaponAnim( PHYSGUN_FIRE1 );
	}
	m_bBeamActive = true;
	pGun->SendBeamState( 1, 0, tr.vecEndPos, justStarted );
}
