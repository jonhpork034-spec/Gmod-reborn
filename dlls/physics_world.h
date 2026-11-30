// Physics world abstraction for Sandbox.
//
// Stage 1: a stub that tracks one "body" per prop_sandbox. The real rigid
// body simulation is still handled by GoldSrc (MOVETYPE_TOSS / MOVETYPE_FLY).
//
// Stage 2: replace the internals with Jolt Physics. Every Phys_* entry point
// already has the final signature; CPropSandbox::OnPhysgun* methods are the
// only places that may need to talk to bodies while a prop is manipulated.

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

// World lifecycle.
void Phys_InitWorld( void );
void Phys_ShutdownWorld( void );
void Phys_Step( float dt );

bool Phys_IsEnabled( void );
bool Phys_PropIsStatic( CPropSandbox *pProp );

// Per-prop bodies.
PhysBody *Phys_CreatePropBody( CPropSandbox *pProp );
void Phys_DestroyPropBody( CPropSandbox *pProp );

// Physgun interface (server-side).
void Phys_SetPropHeld( CPropSandbox *pProp, bool held );
void Phys_SetPropFrozen( CPropSandbox *pProp, bool frozen );
bool Phys_MoveProp( CPropSandbox *pProp, const Vector &vecTarget, float flDeltaTime );
bool Phys_RotateProp( CPropSandbox *pProp, float flPitchDelta, float flYawDelta );

// Constraints (Stage 2). Return non-zero constraint id on success.
int Phys_CreateWeld( CPropSandbox *pA, CPropSandbox *pB );
void Phys_BreakConstraints( CPropSandbox *pProp );

// Diagnostics for sbox_stats / HUD metrics.
int Phys_GetBodyCount( void );
float Phys_GetLastStepMs( void );
