// Physics Gun (weapon_physgun) for Sandbox mode.
//
// Thin weapon shell. Grab/move/rotate/freeze state and logic live in
// physgun_controller.cpp so the Jolt migration does not touch this file.
//
// Controls:
//  - LMB: grab prop_sandbox (unfreezes if frozen) and pull it toward the
//    hold point with a mass-aware spring
//  - Mouse wheel: adjust hold distance (works whenever the physgun is out)
//  - E (+use) + mouse move: rotate the grabbed prop (client locks the camera)
//  - RMB while holding: freeze the prop in place and release it; LMB can stay
//    down to immediately grab the next prop

#include "extdll.h"
#include "util.h"
#include "cbase.h"
#include "monsters.h"
#include "weapons.h"
#include "nodes.h"
#include "player.h"

#if !CLIENT_DLL
extern int gmsgPhysgunBeam;

// ~30 Hz is enough for remote clients; the local client predicts its own
// beam endpoint and the endpoint of a held prop tracks the interpolated
// entity, so the beam stays smooth between packets.
#define PHYSGUN_BEAM_INTERVAL 0.03f
#endif

LINK_ENTITY_TO_CLASS( weapon_physgun, CPhysgun )

void CPhysgun::Spawn( void )
{
	Precache( );
	m_iId = WEAPON_PHYSGUN;
	SET_MODEL( ENT( pev ), "models/w_egon.mdl" );
	m_iClip = -1;
	m_flNextBeamMsg = 0.0f;
#if !CLIENT_DLL
	m_Controller.Reset( );
#endif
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
#if !CLIENT_DLL
	m_Controller.Reset( );
	ALERT( at_console, "[physgun] deployed\n" );
#endif
	return DefaultDeploy( "models/v_egon.mdl", "models/p_egon.mdl", PHYSGUN_DRAW, "egon" );
}

void CPhysgun::Holster( int skiplocal )
{
	(void)skiplocal;
#if !CLIENT_DLL
	m_Controller.ReleaseGrabbed( this, m_pPlayer, false );
#endif
	m_pPlayer->m_flNextAttack = UTIL_WeaponTimeBase( ) + 0.3f;
	SendWeaponAnim( PHYSGUN_HOLSTER );
}

void CPhysgun::AdjustDistance( int dir )
{
#if !CLIENT_DLL
	m_Controller.AdjustDistance( dir );
#else
	(void)dir;
#endif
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
void CPhysgun::SendBeamState( int mode, int targetEnt, const Vector &endPos,
	const Vector &localOffset, int distance, int tension, bool force )
{
	if( !m_pPlayer )
		return;

	if( !force && gpGlobals->time < m_flNextBeamMsg )
		return;

	m_flNextBeamMsg = gpGlobals->time + PHYSGUN_BEAM_INTERVAL;

	if( distance < 0 ) distance = 0;
	if( distance > 4095 ) distance = 4095;
	if( tension < 0 ) tension = 0;
	if( tension > 255 ) tension = 255;

	// Cosmetic 30 Hz stream: unreliable broadcast. Reliable MSG_ALL would
	// retransmit stale beam states and can overflow netchan.message.
	MESSAGE_BEGIN( MSG_BROADCAST, gmsgPhysgunBeam, NULL );
		WRITE_BYTE( ENTINDEX( m_pPlayer->edict( )));
		WRITE_BYTE( mode );
		WRITE_SHORT( targetEnt );
		WRITE_SHORT( distance );
		WRITE_BYTE( tension );
		WRITE_COORD( endPos.x );
		WRITE_COORD( endPos.y );
		WRITE_COORD( endPos.z );
		WRITE_COORD( localOffset.x );
		WRITE_COORD( localOffset.y );
		WRITE_COORD( localOffset.z );
	MESSAGE_END( );
}
#endif

void CPhysgun::ItemPostFrame( void )
{
#if CLIENT_DLL
	CBasePlayerWeapon::ItemPostFrame( );
#else
	if( !m_pPlayer )
		return;

	m_Controller.Update( this, m_pPlayer );
#endif
}
