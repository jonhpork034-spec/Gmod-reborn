// Physgun manipulation controller.
//
// Owns all grab/move/rotate/freeze state. weapon_physgun.cpp stays a thin
// weapon shell: entity registration, model/anim setup and delegation here.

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

// Beam modes understood by the client renderer.
enum physgun_beam_e
{
	PHYSGUN_BEAM_OFF = 0,
	PHYSGUN_BEAM_SEARCH = 1,
	PHYSGUN_BEAM_HOLD = 2,
	PHYSGUN_BEAM_FREEZE = 3
};

#define PHYSGUN_BEAM_SPRITE   "sprites/laserbeam.spr"
#define PHYSGUN_SOUND_GRAB    "weapons/egon_windup2.wav"
#define PHYSGUN_SOUND_DROP    "weapons/egon_off1.wav"
#define PHYSGUN_SOUND_FREEZE  "weapons/egon_off1.wav"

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

	void UpdateRotation( CBasePlayer *pPlayer, CBaseEntity *pGrabbed );
	void ComputeHoldTarget( const Vector &vecSrc, const Vector &vecDir,
		const Vector &vecAngles, Vector &outTarget, Vector &outGrabPoint ) const;
	void SendBeam( CPhysgun *pGun, int mode, int targetEnt, const Vector &endPos,
		const Vector &localOffset, bool force, int tension = 0 );

	EHANDLE	m_hGrabbed;
	Vector	m_vecGrabOffsetLocal;	// prop-local offset from origin to grab point
	Vector	m_vecLastGrabPoint;	// world grab point for the freeze flash
	Vector	m_vecLockAngles;	// camera angle captured when E+LMB starts
	float	m_flHoldDistance;
	float	m_flHoldDistanceTarget;
	float	m_flLastUpdate;
	int	m_iBeamMode;
	bool	m_bUsingRotate;
};
