// Physics Gun (weapon_physgun) for Sandbox mode.
//
// Controls:
//  - LMB: grab prop_sandbox (unfreezes if frozen) and pull toward hold point
//  - Mouse wheel: adjust hold distance
//  - E (+use) + mouse move: rotate grabbed prop (client freezes camera)
//  - RMB while holding: freeze prop in place (MOVETYPE_NONE)

#include "extdll.h"
#include "util.h"
#include "cbase.h"
#include "monsters.h"
#include "weapons.h"
#include "nodes.h"
#include "player.h"
#include "sandbox_system.h"

#define PHYSGUN_MAX_RANGE     2048.0f
#define PHYSGUN_MIN_DIST      48.0f
#define PHYSGUN_MAX_DIST      1024.0f
#define PHYSGUN_DIST_STEP     28.0f
#define PHYSGUN_BEAM_SPRITE   "sprites/laserbeam.spr"
#define PHYSGUN_SOUND_GRAB    "weapons/egon_windup2.wav"
#define PHYSGUN_SOUND_DROP    "weapons/egon_off1.wav"

enum physgun_anim_e
{
	PHYSGUN_IDLE = 0,
	PHYSGUN_FIDGET,
	PHYSGUN_ALTFIREON,
	PHYSGUN_ALTFIRECYCLE,
	PHYSGUN_ALTFIREOFF,
	PHYSGUN_FIRE1,
	PHYSGUN_FIRE2,
	PHYSGUN_FIRE3,
	PHYSGUN_FIRE4,
	PHYSGUN_DRAW,
	PHYSGUN_HOLSTER
};

#if !CLIENT_DLL
extern int gmsgPhysgunBeam;
#endif

LINK_ENTITY_TO_CLASS( weapon_physgun, CPhysgun )

void CPhysgun::Spawn( void )
{
	Precache( );
	m_iId = WEAPON_PHYSGUN;
	SET_MODEL( ENT( pev ), "models/w_egon.mdl" );
	m_iClip = -1;
	m_flHoldDistance = 128.0f;
	m_flLastUpdate = 0.0f;
	m_flNextBeamMsg = 0.0f;
	m_bBeamActive = false;
	m_bUsingRotate = false;
	m_bWaitRelease = false;

	FallInit( );
}

void CPhysgun::Precache( void )
{
	PRECACHE_MODEL( "models/v_egon.mdl" );
	PRECACHE_MODEL( "models/p_egon.mdl" );
	PRECACHE_MODEL( "models/w_egon.mdl" );
	PRECACHE_MODEL( PHYSGUN_BEAM_SPRITE );
	PRECACHE_SOUND( PHYSGUN_SOUND_GRAB );
	PRECACHE_SOUND( PHYSGUN_SOUND_DROP );
}

int CPhysgun::GetItemInfo( ItemInfo *p )
{
	p->pszName = STRING( pev->classname );
	p->pszAmmo1 = NULL;
	p->iMaxAmmo1 = -1;
	p->pszAmmo2 = NULL;
	p->iMaxAmmo2 = -1;
	p->iMaxClip = WEAPON_NOCLIP;
	p->iSlot = 0;
	p->iPosition = 1;
	p->iFlags = 0;
	p->iId = m_iId = WEAPON_PHYSGUN;
	p->iWeight = 5;

	return 1;
}

int CPhysgun::AddToPlayer( CBasePlayer *pPlayer )
{
	if( CBasePlayerWeapon::AddToPlayer( pPlayer ))
	{
		MESSAGE_BEGIN( MSG_ONE, gmsgWeapPickup, NULL, pPlayer->pev );
			WRITE_BYTE( m_iId );
		MESSAGE_END( );
		return TRUE;
	}
	return FALSE;
}

BOOL CPhysgun::Deploy( void )
{
	m_bBeamActive = false;
	m_bUsingRotate = false;
	m_bWaitRelease = false;
#if !CLIENT_DLL
	ALERT( at_console, "[physgun] deployed\n" );
#endif
	return DefaultDeploy( "models/v_egon.mdl", "models/p_egon.mdl", PHYSGUN_DRAW, "egon" );
}

void CPhysgun::Holster( int skiplocal )
{
#if !CLIENT_DLL
	ReleaseGrabbed( false );
#endif
	m_bBeamActive = false;
	m_bUsingRotate = false;
	m_bWaitRelease = false;
	m_pPlayer->m_flNextAttack = UTIL_WeaponTimeBase( ) + 0.3f;
	SendWeaponAnim( PHYSGUN_HOLSTER );
}

void CPhysgun::AdjustDistance( int dir )
{
	m_flHoldDistance += (float)dir * PHYSGUN_DIST_STEP;
	if( m_flHoldDistance < PHYSGUN_MIN_DIST )
		m_flHoldDistance = PHYSGUN_MIN_DIST;
	if( m_flHoldDistance > PHYSGUN_MAX_DIST )
		m_flHoldDistance = PHYSGUN_MAX_DIST;
}

void CPhysgun::PrimaryAttack( void )
{
}

void CPhysgun::SecondaryAttack( void )
{
}

void CPhysgun::WeaponIdle( void )
{
	if( m_flTimeWeaponIdle > gpGlobals->time )
		return;

	SendWeaponAnim( PHYSGUN_IDLE );
	m_flTimeWeaponIdle = gpGlobals->time + 3.0f;
}

#if !CLIENT_DLL
void CPhysgun::SendBeamState( int active, int targetEnt, const Vector &endPos, bool force )
{
	if( !m_pPlayer )
		return;

	if( !force && gpGlobals->time < m_flNextBeamMsg )
		return;

	m_flNextBeamMsg = gpGlobals->time + 0.03f;

	MESSAGE_BEGIN( MSG_ALL, gmsgPhysgunBeam, NULL );
		WRITE_BYTE( ENTINDEX( m_pPlayer->edict() ));
		WRITE_BYTE( active );
		WRITE_SHORT( targetEnt );
		WRITE_COORD( endPos.x );
		WRITE_COORD( endPos.y );
		WRITE_COORD( endPos.z );
	MESSAGE_END( );
}

void CPhysgun::ReleaseGrabbed( bool freeze )
{
	CBaseEntity *pProp = m_hGrabbed;
	if( pProp && pProp->pev && SBox_IsPropSandbox( pProp ) &&
	    !FBitSet( pProp->pev->flags, FL_KILLME ))
	{
		if( freeze )
			SBox_PropOnPhysgunFreeze( pProp, m_pPlayer );
		else
			SBox_PropOnPhysgunRelease( pProp, m_pPlayer );
	}

	m_hGrabbed = (CBaseEntity *)NULL;
	m_bUsingRotate = false;

	if( m_bBeamActive )
	{
		m_bBeamActive = false;
		if( m_pPlayer )
			EMIT_SOUND( m_pPlayer->edict(), CHAN_WEAPON, PHYSGUN_SOUND_DROP, 0.45f, ATTN_NORM );
		SendBeamState( 0, 0, g_vecZero, true );
	}
}
#endif

void CPhysgun::ItemPostFrame( void )
{
#if CLIENT_DLL
	CBasePlayerWeapon::ItemPostFrame( );
	return;
#else
	if( !m_pPlayer )
		return;

	if( !m_pPlayer->IsAlive( ))
	{
		ReleaseGrabbed( false );
		return;
	}

	float dt = gpGlobals->time - m_flLastUpdate;
	if( dt <= 0.0f || dt > 0.1f )
		dt = 0.016f;
	m_flLastUpdate = gpGlobals->time;

	int buttons = m_pPlayer->pev->button;
	bool attack1 = ( buttons & IN_ATTACK ) != 0;
	bool attack2 = ( buttons & IN_ATTACK2 ) != 0;
	bool useHeld = ( buttons & IN_USE ) != 0;

	if( !attack1 )
		m_bWaitRelease = false;

	if( !attack1 || m_bWaitRelease )
	{
		if( m_bBeamActive || (CBaseEntity *)m_hGrabbed != NULL )
			ReleaseGrabbed( false );
		WeaponIdle( );
		return;
	}

	CBaseEntity *pGrabbed = m_hGrabbed;

	// Freeze on RMB while holding a prop
	if( pGrabbed && attack2 )
	{
		ReleaseGrabbed( true );
		m_bWaitRelease = true;
		return;
	}

	Vector vecViewAngles = m_pPlayer->pev->v_angle;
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
				SBox_PropOnPhysgunRotate( pGrabbed, m_pPlayer, dpitch * 2.0f, dyaw * 2.0f );
		}
		vecViewAngles = m_vecLockAngles;
	}
	else
	{
		m_bUsingRotate = false;
	}

	UTIL_MakeVectors( vecViewAngles + m_pPlayer->pev->punchangle );
	Vector vecSrc = m_pPlayer->GetGunPosition( );
	Vector vecDir = gpGlobals->v_forward;

	if( pGrabbed )
	{
		if( !pGrabbed->pev || !SBox_IsPropSandbox( pGrabbed ) ||
		    FBitSet( pGrabbed->pev->flags, FL_KILLME ))
		{
			// gmod_undo/gmod_cleanup removed the prop under us: drop the
			// handle without touching a dead entity (EHANDLE already
			// serial-checks slot reuse).
			m_hGrabbed = (CBaseEntity *)NULL;
			m_bUsingRotate = false;
			if( m_bBeamActive )
			{
				m_bBeamActive = false;
				SendBeamState( 0, 0, g_vecZero, true );
			}
			return;
		}

		Vector vecTarget = vecSrc + vecDir * m_flHoldDistance + m_vecGrabOffset;
		float targetCoords[3] = { vecTarget.x, vecTarget.y, vecTarget.z };
		SBox_PropOnPhysgunMove( pGrabbed, m_pPlayer, targetCoords, dt );

		bool justStarted = !m_bBeamActive;
		m_bBeamActive = true;
		SendBeamState( 2, ENTINDEX( pGrabbed->edict() ), pGrabbed->pev->origin, justStarted );
		return;
	}

	// Not holding anything yet: trace for prop_sandbox
	TraceResult tr;
	Vector vecEnd = vecSrc + vecDir * PHYSGUN_MAX_RANGE;
	UTIL_TraceLine( vecSrc, vecEnd, dont_ignore_monsters, m_pPlayer->edict(), &tr );

	if( tr.flFraction < 1.0f && !FNullEnt( tr.pHit ))
	{
		CBaseEntity *pHit = CBaseEntity::Instance( tr.pHit );
		if( SBox_IsPropSandbox( pHit ) && !FBitSet( pHit->pev->flags, FL_KILLME ))
		{
			m_hGrabbed = pHit;
			m_flHoldDistance = ( tr.vecEndPos - vecSrc ).Length( );
			if( m_flHoldDistance < PHYSGUN_MIN_DIST ) m_flHoldDistance = PHYSGUN_MIN_DIST;
			if( m_flHoldDistance > PHYSGUN_MAX_DIST ) m_flHoldDistance = PHYSGUN_MAX_DIST;
			m_vecGrabOffset = pHit->pev->origin - tr.vecEndPos;
			m_bUsingRotate = false;

			SBox_PropOnPhysgunGrab( pHit, m_pPlayer );
			EMIT_SOUND( m_pPlayer->edict(), CHAN_WEAPON, PHYSGUN_SOUND_GRAB, 0.55f, ATTN_NORM );
			SendWeaponAnim( PHYSGUN_FIRE1 );

			m_bBeamActive = true;
			SendBeamState( 2, ENTINDEX( pHit->edict() ), pHit->pev->origin, true );
			return;
		}
	}

	// Searching beam (missed or hit non-prop)
	bool justStarted = !m_bBeamActive;
	if( justStarted )
	{
		EMIT_SOUND( m_pPlayer->edict(), CHAN_WEAPON, PHYSGUN_SOUND_GRAB, 0.35f, ATTN_NORM );
		SendWeaponAnim( PHYSGUN_FIRE1 );
	}
	m_bBeamActive = true;
	SendBeamState( 1, 0, tr.vecEndPos, justStarted );
#endif
}
