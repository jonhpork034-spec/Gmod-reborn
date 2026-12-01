// Physics world abstraction for Sandbox.
//
// Jolt Physics owns rigid-body simulation when sbox_physics=1. GoldSrc keeps
// entity ownership, traces and gameplay logic; every Phys_* entry point is the
// boundary between the two. Prop lifecycle notifications arrive through
// sandbox_events.h so this file never depends on sandbox_system.cpp.

#pragma once

#include "cvardef.h"

class CPropSandbox;
class Vector;

// GoldSrc units are roughly 0.025 m each (40 units = 1 m).
#define SBOX_UNITS_TO_METERS	0.025f
#define SBOX_METERS_TO_UNITS	( 1.0f / SBOX_UNITS_TO_METERS )

// Opaque rigid body handle. In Stage 2 `impl` points at a Jolt body state.
struct PhysBody
{
	int	id;
	void	*impl;
};

extern cvar_t sbox_physics;
extern cvar_t sbox_physics_debug;

// World lifecycle.
void Phys_InitWorld( void );
void Phys_ShutdownWorld( void );
void Phys_Step( float dt );

bool Phys_IsEnabled( void );
bool Phys_PropIsStatic( CPropSandbox *pProp );
bool Phys_PropIsSleeping( CPropSandbox *pProp );

// Per-prop bodies.
PhysBody *Phys_CreatePropBody( CPropSandbox *pProp );
void Phys_DestroyPropBody( CPropSandbox *pProp );

// Physgun interface (server-side).
void Phys_SetPropHeld( CPropSandbox *pProp, bool held );
void Phys_SetPropFrozen( CPropSandbox *pProp, bool frozen );
bool Phys_MoveProp( CPropSandbox *pProp, const Vector &vecTarget, float flDeltaTime );
bool Phys_RotateProp( CPropSandbox *pProp, float flPitchDelta, float flYawDelta );

// Rotate a held prop around an arbitrary world-space axis. The angle is in
// radians; the physgun uses the player's right vector for pitch and world Z
// for yaw so the control stays intuitive while the prop is tumbling.
void Phys_RotatePropAxis( CPropSandbox *pProp, const Vector &vecAxis, float flAngleRadians );

// Apply a damage/tool impulse. vecImpulse is the desired velocity change in
// GoldSrc units per second (the backend scales it by the body mass) and
// vecPoint is a world-space application point; pass g_vecZero for the COM.
void Phys_ApplyImpulse( CPropSandbox *pProp, const Vector &vecImpulse, const Vector &vecPoint );

// Scripting/teleport hooks. These update the authoritative Jolt transform and
// wake the body; callers are still responsible for pProp->pev bookkeeping.
void Phys_SetPropTransform( CPropSandbox *pProp, const Vector &origin, const Vector &angles );
void Phys_SetPropVelocity( CPropSandbox *pProp, const Vector &velocity );

// Constraints (Stage 2). Return non-zero constraint id on success.
int Phys_CreateWeld( CPropSandbox *pA, CPropSandbox *pB );
void Phys_BreakConstraints( CPropSandbox *pProp );

// Diagnostics for sbox_stats / HUD metrics.
int Phys_GetBodyCount( void );
float Phys_GetLastStepMs( void );
