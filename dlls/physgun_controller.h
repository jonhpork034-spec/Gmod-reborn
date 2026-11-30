// Physgun manipulation controller.
//
// Owns all grab/move/rotate/freeze state. weapon_physgun.cpp stays a thin
// weapon shell: entity registration, model/anim setup and delegation here.
// Keeping this logic separate makes the Jolt migration a local change.

#pragma once

#include "cbase.h"
#include "util.h"

class CPhysgun;
class CBasePlayer;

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

#define PHYSGUN_BEAM_SPRITE   "sprites/laserbeam.spr"
#define PHYSGUN_SOUND_GRAB    "weapons/egon_windup2.wav"
#define PHYSGUN_SOUND_DROP    "weapons/egon_off1.wav"

class CPhysgunController
{
public:
	CPhysgunController() {}

	void Reset( void );
	void AdjustDistance( int dir );
	void ReleaseGrabbed( CPhysgun *pGun, CBasePlayer *pPlayer, bool freeze );
	void Update( CPhysgun *pGun, CBasePlayer *pPlayer );

private:
	void BeginGrab( CPhysgun *pGun, CBasePlayer *pPlayer, CBaseEntity *pProp, const Vector &vecSrc, const TraceResult &tr );
	void UpdateHeld( CPhysgun *pGun, CBasePlayer *pPlayer, CBaseEntity *pGrabbed,
		const Vector &vecSrc, const Vector &vecDir, float flDeltaTime );
	void DropDeadHandle( CPhysgun *pGun );

	EHANDLE	m_hGrabbed;
	Vector	m_vecGrabOffset;
	Vector	m_vecLockAngles;
	float	m_flHoldDistance;
	float	m_flLastUpdate;
	bool	m_bBeamActive;
	bool	m_bUsingRotate;
	bool	m_bWaitRelease;
};
