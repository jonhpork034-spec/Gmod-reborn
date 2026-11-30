// Physics world abstraction for Sandbox.
//
// Stage 1: a stub that tracks one "body" per prop_sandbox. The real rigid
// body simulation is still handled by GoldSrc (MOVETYPE_TOSS / MOVETYPE_FLY).
//
// Stage 2: replace the internals with Jolt Physics. Every Phys_* entry point
// already has the final signature; CPropSandbox::OnPhysgun* methods are the
// only places that may need to talk to bodies while a prop is manipulated.

#pragma once

class CPropSandbox;

// Opaque rigid body handle. In Stage 2 `impl` will point at a Jolt body.
struct PhysBody
{
	int	id;
	void	*impl;
};

// World lifecycle.
void Phys_InitWorld( void );
void Phys_ShutdownWorld( void );
void Phys_Step( float dt );

// Per-prop bodies.
PhysBody *Phys_CreatePropBody( CPropSandbox *pProp );
void Phys_DestroyPropBody( CPropSandbox *pProp );

// Constraints (Stage 2). Return non-zero constraint id on success.
int Phys_CreateWeld( CPropSandbox *pA, CPropSandbox *pB );
void Phys_BreakConstraints( CPropSandbox *pProp );

// Accessors implemented in sandbox_system.cpp because CPropSandbox lives there.
PhysBody *SBox_GetPropBody( CPropSandbox *pProp );
void SBox_SetPropBody( CPropSandbox *pProp, PhysBody *pBody );
