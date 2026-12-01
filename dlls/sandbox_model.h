// Shared GoldSrc studio-model geometry cache.
//
// The spawn manager needs real model bounds (not the small movement hull) and
// Jolt needs the rest-pose vertices to build convex collision shapes. Both use
// this cache so a .mdl file is parsed once per map instead of once per prop.

#pragma once

#include "vector.h"

struct SBoxModelGeometry
{
	Vector	mins;
	Vector	maxs;
	Vector	*points;
	int	pointCount;
	const Vector **meshPoints;
	const int *meshPointCounts;
	int	meshCount;
	bool	valid;
};

// Returns cached geometry for a model path such as "models/props/barrel.mdl".
// `body` selects the GoldSrc body/model variant (same rule as the renderer).
// The returned pointer and its points stay valid until the cache is cleared.
const SBoxModelGeometry *SBox_GetModelGeometry( const char *modelName, int body = 0 );

// Drops every cached model. Called on map load/shutdown.
void SBox_ClearModelGeometryCache( void );
