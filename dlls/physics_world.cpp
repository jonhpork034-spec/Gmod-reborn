// Jolt Physics integration for Sandbox.
//
// GoldSrc remains the authority for entities, but when sbox_physics=1 the
// prop_sandbox bodies, map collision and physgun manipulation are simulated by
// Jolt. All coordinates crossing the boundary are converted from GoldSrc units
// to meters (SBOX_UNITS_TO_METERS).
//
// Prop lifecycle arrives through sandbox_events.h, so this file never includes
// sandbox_system.cpp.

#include "extdll.h"
#include "util.h"
#include "cbase.h"
#include "physics_world.h"
#include "sandbox_prop.h"
#include "sandbox_events.h"
#include "sandbox_model.h"

#include <Jolt/Jolt.h>
#include <Jolt/RegisterTypes.h>
#include <Jolt/Core/Factory.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Core/JobSystemThreadPool.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/Physics/PhysicsSettings.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Body/BodyInterface.h>
#include <Jolt/Physics/Body/BodyLock.h>
#include <Jolt/Physics/Body/Body.h>
#include <Jolt/Physics/Body/MotionProperties.h>
#include <Jolt/Physics/Body/MotionQuality.h>
#include <Jolt/Physics/Collision/BroadPhase/BroadPhaseLayer.h>
#include <Jolt/Physics/Collision/ObjectLayer.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/ConvexHullShape.h>
#include <Jolt/Physics/Collision/Shape/MeshShape.h>
#include <Jolt/Physics/Collision/Shape/MutableCompoundShape.h>
#include <Jolt/Physics/Collision/Shape/RotatedTranslatedShape.h>
#include <Jolt/Physics/Constraints/Constraint.h>
#include <Jolt/Physics/Constraints/FixedConstraint.h>
#include <Jolt/Geometry/AABox.h>

#include <math.h>
#include <string.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <chrono>
#include <vector>

#define PHYS_MAX_BODIES		2048
#define PHYS_JOLT_MAX_BODIES	8192
#define PHYS_FIXED_DT		( 1.0f / 60.0f )
#define PHYS_MAX_SUBSTEPS	4
#define PHYS_MAX_BRUSH_BODIES	128
#define PHYS_MAX_CONSTRAINTS	256
#define PHYS_MAX_EDICTS		2048
#define PHYS_MAX_PROP_SHAPES	256

// Physgun hold controller: a critically damped spring-damper applied as a
// force. The old code hard-set the linear velocity every substep, which made
// props stick to the cursor, ignore their mass and keep pushing through walls.
#define PHYS_HOLD_STIFFNESS	200.0f	// 1/s^2
#define PHYS_HOLD_DAMPING	28.0f	// 1/s (critically damped for 200)
#define PHYS_HOLD_MAX_ACCEL	260.0f	// m/s^2
#define PHYS_HOLD_MAX_SPEED	20.0f	// m/s
#define PHYS_HOLD_REFERENCE_MASS	100.0f	// kg; heavier props lag behind
#define PHYS_HOLD_MASS_SCALE_MIN	0.40f
#define PHYS_HOLD_MASS_SCALE_MAX	1.30f
#define PHYS_ROTATION_GAIN	22.0f
#define PHYS_MAX_ANGULAR_SPEED	16.0f	// rad/s
#define PHYS_MAX_ANGULAR_ACCEL	150.0f	// rad/s^2
#define PHYS_HEAVY_ROTATE_SCALE	0.50f	// heavy props turn slower
#define PHYS_IMPULSE_MAX_SPEED	20.0f

namespace SBoxLayers
{
	static constexpr JPH::ObjectLayer NON_MOVING = 0;
	static constexpr JPH::ObjectLayer MOVING = 1;
	static constexpr JPH::ObjectLayer CHARACTER = 2;
	static constexpr JPH::ObjectLayer NUM_LAYERS = 3;
}

namespace SBoxBroadPhase
{
	static constexpr JPH::BroadPhaseLayer NON_MOVING( 0 );
	static constexpr JPH::BroadPhaseLayer MOVING( 1 );
	static constexpr JPH::BroadPhaseLayer CHARACTER( 2 );
	static constexpr JPH::uint NUM_LAYERS = 3;
}

class SBoxBroadPhaseLayerInterface final : public JPH::BroadPhaseLayerInterface
{
public:
	JPH::uint GetNumBroadPhaseLayers( void ) const override
	{
		return SBoxBroadPhase::NUM_LAYERS;
	}

	JPH::BroadPhaseLayer GetBroadPhaseLayer( JPH::ObjectLayer inLayer ) const override
	{
		switch( inLayer )
		{
		case SBoxLayers::MOVING:	return SBoxBroadPhase::MOVING;
		case SBoxLayers::CHARACTER:	return SBoxBroadPhase::CHARACTER;
		default:			return SBoxBroadPhase::NON_MOVING;
		}
	}

	const char *GetBroadPhaseLayerName( JPH::BroadPhaseLayer inLayer ) const override
	{
		if( inLayer == SBoxBroadPhase::MOVING )
			return "MOVING";
		if( inLayer == SBoxBroadPhase::CHARACTER )
			return "CHARACTER";
		return "NON_MOVING";
	}
};

class SBoxObjectVsBroadPhaseLayerFilter final : public JPH::ObjectVsBroadPhaseLayerFilter
{
public:
	bool ShouldCollide( JPH::ObjectLayer inLayer, JPH::BroadPhaseLayer inBroadPhaseLayer ) const override
	{
		if( inLayer == SBoxLayers::MOVING )
			return true;
		if( inLayer == SBoxLayers::CHARACTER )
			return inBroadPhaseLayer == SBoxBroadPhase::MOVING;
		return inBroadPhaseLayer == SBoxBroadPhase::MOVING;
	}
};

class SBoxObjectLayerPairFilter final : public JPH::ObjectLayerPairFilter
{
public:
	bool ShouldCollide( JPH::ObjectLayer inLayer1, JPH::ObjectLayer inLayer2 ) const override
	{
		// Moving props collide with the world, other props and characters.
		// Characters only push props, never each other or the static world.
		return inLayer1 == SBoxLayers::MOVING || inLayer2 == SBoxLayers::MOVING;
	}
};

struct JoltBodyState
{
	JPH::BodyID	id;
	CPropSandbox	*prop;
	JPH::RVec3	moveTarget;
	JPH::Quat	rotationTarget;
	JPH::RVec3	spawnPosition;
	int		recoveries;
	float		mass;
	bool		valid;
	bool		frozen;
	bool		held;
	bool		hasMoveTarget;
	bool		hasRotationTarget;
	bool		boundsValid;
};

struct BrushBodyState
{
	JPH::BodyID	id;
	int		edictIndex;
	bool		moving;
	bool		used;
};

struct CharacterBodyState
{
	JPH::BodyID	id;
	float		half[3];
	bool		used;
	bool		seen;
};

struct PhysConstraintState
{
	JPH::Ref<JPH::Constraint>	constraint;
	JPH::BodyID		bodyA;
	JPH::BodyID		bodyB;
	CPropSandbox		*propA;
	CPropSandbox		*propB;
	int			id;
	bool			used;
};

struct PropShapeCacheEntry
{
	char			name[64];
	int			body;
	JPH::ShapeRefC		shape;
	bool			used;
};

cvar_t sbox_physics = { "sbox_physics", "1", FCVAR_ARCHIVE };
cvar_t sbox_physics_debug = { "sbox_physics_debug", "0", 0 };

static bool	s_bWorldReady = false;
static bool	s_bJoltReady = false;
static bool	s_bJoltTypes = false;
static int	s_iNextBodyId = 1;
static int	s_iBodyCount = 0;
static float	s_flLastStepMs = 0.0f;
static double	s_dAccumulator = 0.0;
static float	s_flAppliedGravity = -1.0f;

static PhysBody		s_Bodies[PHYS_MAX_BODIES];
static JoltBodyState	s_JoltBodies[PHYS_MAX_BODIES];
static bool		s_BodyUsed[PHYS_MAX_BODIES];

static JPH::PhysicsSystem		*s_pPhysics = NULL;
static JPH::TempAllocatorImpl		*s_pTemp = NULL;
static JPH::JobSystemThreadPool		*s_pJobs = NULL;
static SBoxBroadPhaseLayerInterface	s_BPLayer;
static SBoxObjectVsBroadPhaseLayerFilter s_ObjectVsBP;
static SBoxObjectLayerPairFilter	s_ObjectPair;
static JPH::BodyID			s_WorldBody;
static JPH::BodyID			s_FallbackFloorBody;
static float				s_flWorldMinZ = 0.0f;
static bool				s_bWorldBoundsValid = false;

static BrushBodyState		s_BrushBodies[PHYS_MAX_BRUSH_BODIES];
static int			s_iBrushBodyCount = 0;
static bool			s_bBrushScanned = false;

static CharacterBodyState	s_CharacterBodies[PHYS_MAX_EDICTS];

static PhysConstraintState	s_Constraints[PHYS_MAX_CONSTRAINTS];
static int			s_iNextConstraintId = 1;

static PropShapeCacheEntry	s_PropShapes[PHYS_MAX_PROP_SHAPES];
static int			s_iPropShapeCount = 0;

static byte			*s_pBspData = NULL;
static int			s_iBspLen = 0;
static char			s_BspPath[128];

static void Phys_Print( const char *fmt, ... )
{
	char buffer[1024];
	va_list args;

	va_start( args, fmt );
	vsnprintf( buffer, sizeof( buffer ), fmt, args );
	va_end( args );

	if( g_engfuncs.pfnServerPrint )
		g_engfuncs.pfnServerPrint( buffer );
	ALERT( at_console, "%s", buffer );
}

static double Phys_NowMs( void )
{
	using namespace std::chrono;
	return (double)duration_cast<microseconds>( steady_clock::now( ).time_since_epoch( )).count( ) / 1000.0;
}

static JPH::Vec3 ToJolt( const Vector &v )
{
	return JPH::Vec3( v.x * SBOX_UNITS_TO_METERS, v.y * SBOX_UNITS_TO_METERS, v.z * SBOX_UNITS_TO_METERS );
}

static JPH::RVec3 ToJoltR( const Vector &v )
{
	return JPH::RVec3( v.x * SBOX_UNITS_TO_METERS, v.y * SBOX_UNITS_TO_METERS, v.z * SBOX_UNITS_TO_METERS );
}

static JPH::Vec3 ToJoltDirection( const Vector &v )
{
	return JPH::Vec3( v.x, v.y, v.z );
}

static JPH::Vec3 ToVec3( JPH::RVec3Arg v )
{
	return JPH::Vec3( (float)v.GetX( ), (float)v.GetY( ), (float)v.GetZ( ));
}

static Vector ToGold( JPH::Vec3Arg v )
{
	return Vector( v.GetX( ) * SBOX_METERS_TO_UNITS, v.GetY( ) * SBOX_METERS_TO_UNITS,
		v.GetZ( ) * SBOX_METERS_TO_UNITS );
}

static Vector ToGoldR( JPH::RVec3Arg v )
{
	return Vector( (float)v.GetX( ) * SBOX_METERS_TO_UNITS, (float)v.GetY( ) * SBOX_METERS_TO_UNITS,
		(float)v.GetZ( ) * SBOX_METERS_TO_UNITS );
}

// GoldSrc: yaw around Z, positive pitch looks down, roll around X. Jolt's
// rotation is Rz(yaw) * Ry(-pitch) * Rx(roll); keeping both directions in
// sync is what makes pev->angles survive a round trip through the body.
static JPH::Quat GoldAnglesToQuat( const Vector &angles )
{
	const float d2r = 3.14159265f / 180.0f;
	JPH::Quat qy = JPH::Quat::sRotation( JPH::Vec3( 0, 0, 1 ), angles.y * d2r );
	JPH::Quat qp = JPH::Quat::sRotation( JPH::Vec3( 0, 1, 0 ), -angles.x * d2r );
	JPH::Quat qr = JPH::Quat::sRotation( JPH::Vec3( 1, 0, 0 ), angles.z * d2r );
	return ( qy * qp * qr ).Normalized( );
}

static Vector QuatToGoldAngles( const JPH::Quat &in )
{
	const float r2d = 180.0f / 3.14159265f;
	JPH::Quat q = in.Normalized( );
	float x = q.GetX( ), y = q.GetY( ), z = q.GetZ( ), w = q.GetW( );

	float r00 = 1.0f - 2.0f * ( y * y + z * z );
	float r01 = 2.0f * ( x * y - z * w );
	float r10 = 2.0f * ( x * y + z * w );
	float r11 = 1.0f - 2.0f * ( x * x + z * z );
	float r20 = 2.0f * ( x * z - y * w );
	float r21 = 2.0f * ( y * z + x * w );
	float r22 = 1.0f - 2.0f * ( x * x + y * y );

	float sp = r20;
	if( sp > 1.0f ) sp = 1.0f;
	if( sp < -1.0f ) sp = -1.0f;

	float pitch, yaw, roll;

	if( fabsf( sp ) > 0.99999f )
	{
		pitch = ( sp > 0.0f ) ? 90.0f : -90.0f;
		yaw = atan2f( -r01, r11 );
		roll = 0.0f;
	}
	else
	{
		pitch = asinf( sp );
		yaw = atan2f( r10, r00 );
		roll = atan2f( r21, r22 );
	}

	return Vector( pitch * r2d, yaw * r2d, roll * r2d );
}

static void DestroyBodyID( JPH::BodyID &id )
{
	if( s_pPhysics && !id.IsInvalid( ))
	{
		JPH::BodyInterface &bi = s_pPhysics->GetBodyInterface( );
		bi.RemoveBody( id );
		bi.DestroyBody( id );
	}
	id = JPH::BodyID( );
}

static void DestroyJoltBody( JoltBodyState *state )
{
	if( !state || !state->valid )
		return;

	if( s_pPhysics && !state->id.IsInvalid( ))
	{
		JPH::BodyInterface &bi = s_pPhysics->GetBodyInterface( );
		bi.RemoveBody( state->id );
		bi.DestroyBody( state->id );
	}

	state->id = JPH::BodyID( );
	state->valid = false;
	state->frozen = false;
	state->held = false;
	state->hasMoveTarget = false;
	state->hasRotationTarget = false;
	state->boundsValid = false;
	state->prop = NULL;
}

static void ClearPropShapeCache( void )
{
	for( int i = 0; i < s_iPropShapeCount; i++ )
	{
		s_PropShapes[i].shape = JPH::ShapeRefC( );
		s_PropShapes[i].used = false;
		s_PropShapes[i].body = 0;
		s_PropShapes[i].name[0] = 0;
	}

	s_iPropShapeCount = 0;
}

static float Phys_GravityMeters( void )
{
	// GoldSrc gravity is in units/s^2 (sv_gravity defaults to 800).
	// Matching it keeps Jolt props from feeling floaty.
	float gravity = CVAR_GET_FLOAT( "sv_gravity" );
	if( gravity <= 0.0f )
		gravity = 800.0f;
	return gravity * SBOX_UNITS_TO_METERS;
}

static bool InitJolt( void )
{
	if( s_bJoltReady )
		return true;

	if( !s_bJoltTypes )
	{
		JPH::RegisterDefaultAllocator( );
		JPH::Factory::sInstance = new JPH::Factory( );
		JPH::RegisterTypes( );
		s_bJoltTypes = true;
	}

	s_pTemp = new JPH::TempAllocatorImpl( 32 * 1024 * 1024 );
	s_pJobs = new JPH::JobSystemThreadPool( JPH::cMaxPhysicsJobs, JPH::cMaxPhysicsBarriers, 2 );
	s_pPhysics = new JPH::PhysicsSystem( );
	s_pPhysics->Init( PHYS_JOLT_MAX_BODIES, 0, 4096, 4096,
		s_BPLayer, s_ObjectVsBP, s_ObjectPair );

	s_flAppliedGravity = Phys_GravityMeters( );
	s_pPhysics->SetGravity( JPH::Vec3( 0, 0, -s_flAppliedGravity ));

	JPH::PhysicsSettings settings = s_pPhysics->GetPhysicsSettings( );
	settings.mNumVelocitySteps = 10;
	settings.mNumPositionSteps = 6;
	settings.mBaumgarte = 0.3f;
	settings.mPenetrationSlop = 0.01f;
	settings.mSpeculativeContactDistance = 0.01f;
	s_pPhysics->SetPhysicsSettings( settings );

	s_WorldBody = JPH::BodyID( );
	s_FallbackFloorBody = JPH::BodyID( );
	s_bJoltReady = true;
	return true;
}

static void ShutdownJolt( void )
{
	if( !s_bJoltReady )
		return;

	// Constraints reference bodies, so drop them before the bodies go away.
	for( int i = 0; i < PHYS_MAX_CONSTRAINTS; i++ )
	{
		PhysConstraintState &entry = s_Constraints[i];

		if( !entry.used )
			continue;
		if( s_pPhysics && entry.constraint )
			s_pPhysics->RemoveConstraint( entry.constraint.GetPtr( ));
		entry.constraint = JPH::Ref<JPH::Constraint>( );
		entry.used = false;
	}

	for( int i = 0; i < PHYS_MAX_BODIES; i++ )
	{
		if( s_BodyUsed[i] )
		{
			DestroyJoltBody( &s_JoltBodies[i] );
			s_BodyUsed[i] = false;
		}
	}

	for( int i = 0; i < PHYS_MAX_EDICTS; i++ )
	{
		if( s_CharacterBodies[i].used )
		{
			DestroyBodyID( s_CharacterBodies[i].id );
			s_CharacterBodies[i].used = false;
			s_CharacterBodies[i].seen = false;
		}
	}

	for( int i = 0; i < PHYS_MAX_BRUSH_BODIES; i++ )
	{
		if( s_BrushBodies[i].used )
		{
			DestroyBodyID( s_BrushBodies[i].id );
			s_BrushBodies[i].used = false;
		}
	}

	DestroyBodyID( s_WorldBody );
	DestroyBodyID( s_FallbackFloorBody );

	delete s_pPhysics;
	delete s_pJobs;
	delete s_pTemp;
	s_pPhysics = NULL;
	s_pJobs = NULL;
	s_pTemp = NULL;
	s_bJoltReady = false;
	s_iBrushBodyCount = 0;
	s_iBodyCount = 0;

	ClearPropShapeCache( );
}

// ------------------------------------------------------------------ BSP parse
struct BspLump
{
	int32_t	offset;
	int32_t	length;
};

struct BspHeader
{
	int32_t	version;
	BspLump	lumps[15];
};

struct BspPlane
{
	float	normal[3];
	float	dist;
	int32_t	type;
};

struct BspVertex
{
	float	x, y, z;
};

struct BspEdge
{
	uint16_t v[2];
};

struct BspFace
{
	uint16_t planenum;
	int16_t	side;
	int32_t	firstedge;
	int16_t	numedges;
	int16_t	texinfo;
	uint8_t	styles[4];
	int32_t	lightofs;
};

struct BspTexInfo
{
	float	vecs[2][4];
	int32_t	miptex;
	int16_t	flags;
	int16_t	faceinfo;
};

struct BspMipTex
{
	char		name[16];
	uint32_t	width;
	uint32_t	height;
	uint32_t	offsets[4];
};

struct BspModel
{
	float	mins[3];
	float	maxs[3];
	float	origin[3];
	int32_t	headnode[4];
	int32_t	visleafs;
	int32_t	firstface;
	int32_t	numfaces;
};

static_assert( sizeof( BspHeader ) == 124, "BSP30 header layout" );
static_assert( sizeof( BspPlane ) == 20, "BSP30 plane layout" );
static_assert( sizeof( BspFace ) == 20, "BSP30 face layout" );
static_assert( sizeof( BspTexInfo ) == 40, "BSP30 texinfo layout" );
static_assert( sizeof( BspMipTex ) == 40, "BSP30 miptex layout" );
static_assert( sizeof( BspModel ) == 64, "BSP30 model layout" );

static bool BspLumpOk( const BspLump &lump, int fileLen )
{
	return lump.offset >= 0 && lump.length >= 0 &&
		lump.offset <= fileLen && lump.length <= fileLen - lump.offset;
}

static bool BspTextureIsSolid( const char *name )
{
	char lower[32];
	int n = 0;

	if( !name || !name[0] )
		return false;

	for( ; name[n] && n < 31; n++ )
	{
		char c = name[n];

		if( c >= 'A' && c <= 'Z' )
			c += 'a' - 'A';
		lower[n] = c;
	}
	lower[n] = 0;

	// Transparent surfaces still collide. Liquids and special surfaces don't.
	if( lower[0] == '{' )
		return true;
	if( lower[0] == '*' || lower[0] == '!' )
		return false;

	static const char *nonSolid[] =
	{
		"trigger", "hint", "skip", "null", "bevel", "origin", "sky"
	};

	for( size_t i = 0; i < sizeof( nonSolid ) / sizeof( nonSolid[0] ); i++ )
	{
		if( strstr( lower, nonSolid[i] ))
			return false;
	}

	return true;
}

static bool BuildTextureSolidTable( const uint8_t *data, int len,
	const BspHeader &hdr, std::vector<uint8_t> &solid )
{
	const BspLump &lump = hdr.lumps[2];
	int32_t count;

	solid.clear( );

	if( !BspLumpOk( lump, len ) || lump.length < 4 )
		return false;

	const uint8_t *base = data + lump.offset;
	memcpy( &count, base, sizeof( count ));

	if( count <= 0 || count > 65536 )
		return false;
	if( count > ( lump.length - 4 ) / 4 )
		return false;

	solid.resize( (size_t)count, 0 );

	for( int32_t i = 0; i < count; i++ )
	{
		int32_t offset;

		memcpy( &offset, base + 4 + i * 4, sizeof( offset ));
		if( offset < 0 || offset > lump.length - (int32_t)sizeof( BspMipTex ))
			continue;

		const BspMipTex *miptex = (const BspMipTex *)( base + offset );
		char name[17];

		memcpy( name, miptex->name, 16 );
		name[16] = 0;
		solid[(size_t)i] = BspTextureIsSolid( name ) ? 1 : 0;
	}

	return true;
}

static bool BuildBspTriangles( const uint8_t *data, int len, int modelIndex,
	JPH::TriangleList &triangles, bool verbose )
{
	if( !data || len < (int)sizeof( BspHeader ))
		return false;

	const BspHeader *hdr = (const BspHeader *)data;
	if( hdr->version != 30 )
		return false;

	const BspLump &lumpPlanes = hdr->lumps[1];
	const BspLump &lumpVertices = hdr->lumps[3];
	const BspLump &lumpTexInfo = hdr->lumps[6];
	const BspLump &lumpFaces = hdr->lumps[7];
	const BspLump &lumpEdges = hdr->lumps[12];
	const BspLump &lumpSurfEdges = hdr->lumps[13];
	const BspLump &lumpModels = hdr->lumps[14];

	if( !BspLumpOk( lumpPlanes, len ) || !BspLumpOk( lumpVertices, len ) ||
	    !BspLumpOk( lumpTexInfo, len ) || !BspLumpOk( lumpFaces, len ) ||
	    !BspLumpOk( lumpEdges, len ) || !BspLumpOk( lumpSurfEdges, len ) ||
	    !BspLumpOk( lumpModels, len ))
		return false;

	const BspPlane *planes = (const BspPlane *)( data + lumpPlanes.offset );
	int planeCount = lumpPlanes.length / (int)sizeof( BspPlane );
	const BspVertex *verts = (const BspVertex *)( data + lumpVertices.offset );
	int vertCount = lumpVertices.length / (int)sizeof( BspVertex );
	const BspTexInfo *texInfos = (const BspTexInfo *)( data + lumpTexInfo.offset );
	int texInfoCount = lumpTexInfo.length / (int)sizeof( BspTexInfo );
	const BspFace *faces = (const BspFace *)( data + lumpFaces.offset );
	int faceCount = lumpFaces.length / (int)sizeof( BspFace );
	const BspEdge *edges = (const BspEdge *)( data + lumpEdges.offset );
	int edgeCount = lumpEdges.length / (int)sizeof( BspEdge );
	const int32_t *surfedges = (const int32_t *)( data + lumpSurfEdges.offset );
	int surfedgeCount = lumpSurfEdges.length / (int)sizeof( int32_t );
	const BspModel *models = (const BspModel *)( data + lumpModels.offset );
	int modelCount = lumpModels.length / (int)sizeof( BspModel );

	int firstFace = 0;
	int numFaces = faceCount;

	if( modelIndex >= 0 && modelIndex < modelCount && models[modelIndex].numfaces > 0 )
	{
		firstFace = models[modelIndex].firstface;
		numFaces = models[modelIndex].numfaces;
	}
	else if( modelIndex != 0 )
	{
		return false;
	}

	if( firstFace < 0 || numFaces <= 0 || firstFace + numFaces > faceCount )
		return false;

	std::vector<uint8_t> solid;
	bool haveSolid = BuildTextureSolidTable( data, len, *hdr, solid );
	int keptFaces = 0;

	for( int f = 0; f < numFaces; f++ )
	{
		const BspFace &face = faces[firstFace + f];

		if( face.numedges < 3 || face.firstedge < 0 )
			continue;
		if( face.texinfo < 0 || face.texinfo >= texInfoCount )
			continue;

		int miptex = texInfos[face.texinfo].miptex;

		if( haveSolid )
		{
			if( miptex < 0 || miptex >= (int)solid.size( ) || !solid[(size_t)miptex] )
				continue;
		}

		JPH::Vec3 planeNormal( 0, 0, 0 );
		bool havePlane = false;

		if( (int)face.planenum < planeCount )
		{
			const BspPlane &plane = planes[face.planenum];

			planeNormal = JPH::Vec3( plane.normal[0], plane.normal[1], plane.normal[2] );
			if( face.side )
				planeNormal = -planeNormal;
			havePlane = planeNormal.LengthSq( ) > 1.0e-8f;
		}

		bool faceOk = true;

		for( int i = 1; i < face.numedges - 1 && faceOk; i++ )
		{
			JPH::Vec3 v[3];

			for( int k = 0; k < 3; k++ )
			{
				int index = ( k == 0 ) ? 0 : ( k == 1 ? i : i + 1 );
				int surfedge = face.firstedge + index;
				int edge;
				int vertexIndex;

				if( surfedge < 0 || surfedge >= surfedgeCount )
				{
					faceOk = false;
					break;
				}

				edge = surfedges[surfedge];
				if( edge >= 0 )
				{
					if( edge >= edgeCount )
					{
						faceOk = false;
						break;
					}
					vertexIndex = edges[edge].v[0];
				}
				else
				{
					if( -edge >= edgeCount )
					{
						faceOk = false;
						break;
					}
					vertexIndex = edges[-edge].v[1];
				}

				if( vertexIndex < 0 || vertexIndex >= vertCount )
				{
					faceOk = false;
					break;
				}

				v[k] = ToJolt( Vector( verts[vertexIndex].x, verts[vertexIndex].y,
					verts[vertexIndex].z ));
			}

			if( !faceOk )
				break;

			JPH::Vec3 cross = ( v[1] - v[0] ).Cross( v[2] - v[0] );

			if( havePlane )
			{
				// BSP30 stores faces clockwise relative to their plane; Jolt
				// wants front faces counter-clockwise.
				if( cross.Dot( planeNormal ) < 0.0f )
				{
					JPH::Vec3 tmp = v[1];
					v[1] = v[2];
					v[2] = tmp;
				}
			}
			else if( cross.LengthSq( ) < 1.0e-10f )
			{
				continue;
			}

			triangles.push_back( JPH::Triangle( v[0], v[1], v[2] ));
		}

		if( faceOk )
			keptFaces++;
	}

	if( verbose )
	{
		Phys_Print( "[phys] BSP model %d: %d faces (%d solid), %d triangles\n",
			modelIndex, numFaces, keptFaces, (int)triangles.size( ));
	}

	return !triangles.empty( );
}

static bool LoadBspFile( byte **outData, int *outLen, char *outPath, size_t pathSize )
{
	const char *mapName = gpGlobals->mapname ? STRING( gpGlobals->mapname ) : NULL;

	if( !mapName || !mapName[0] )
		return false;

	if( strstr( mapName, ".bsp" ))
		snprintf( outPath, pathSize, "%s", mapName );
	else
		snprintf( outPath, pathSize, "maps/%s.bsp", mapName );

	int len = 0;
	byte *data = (byte *)g_engfuncs.pfnLoadFileForMe( outPath, &len );
	if( !data )
	{
		Phys_Print( "[phys] could not load %s for collision\n", outPath );
		return false;
	}

	*outData = data;
	*outLen = len;
	return true;
}

static bool AddWorldMeshFromBsp( void )
{
	char path[128];
	byte *data = NULL;
	int len = 0;

	if( !LoadBspFile( &data, &len, path, sizeof( path )))
		return false;

	JPH::TriangleList triangles;
	bool ok = BuildBspTriangles( data, len, 0, triangles, true );

	if( !ok )
	{
		g_engfuncs.pfnFreeFile( data );
		return false;
	}

	JPH::MeshShapeSettings mesh( triangles );
	JPH::ShapeSettings::ShapeResult result = mesh.Create( );

	if( result.HasError( ))
	{
		Phys_Print( "[phys] BSP mesh error: %s\n", result.GetError( ).c_str( ));
		g_engfuncs.pfnFreeFile( data );
		return false;
	}

	{
		JPH::AABox bounds = result.Get( )->GetLocalBounds( );

		s_flWorldMinZ = bounds.mMin.GetZ( );
		s_bWorldBoundsValid = true;

		Phys_Print( "[phys] BSP shape bounds: min=(%.1f %.1f %.1f) max=(%.1f %.1f %.1f)\n",
			bounds.mMin.GetX( ), bounds.mMin.GetY( ), bounds.mMin.GetZ( ),
			bounds.mMax.GetX( ), bounds.mMax.GetY( ), bounds.mMax.GetZ( ));
	}

	JPH::BodyCreationSettings body( result.Get( ).GetPtr( ), JPH::RVec3::sZero( ),
		JPH::Quat::sIdentity( ), JPH::EMotionType::Static, SBoxLayers::NON_MOVING );
	body.mFriction = 0.8f;
	body.mRestitution = 0.0f;
	s_WorldBody = s_pPhysics->GetBodyInterface( ).CreateAndAddBody( body,
		JPH::EActivation::DontActivate );

	if( s_WorldBody.IsInvalid( ))
	{
		g_engfuncs.pfnFreeFile( data );
		return false;
	}

	// Keep the file around until the first step, when map entities have
	// spawned and brush models can be scanned.
	s_pBspData = data;
	s_iBspLen = len;
	snprintf( s_BspPath, sizeof( s_BspPath ), "%s", path );

	Phys_Print( "[phys] BSP collision: %s, %d triangles\n", path, (int)triangles.size( ));
	return true;
}

static void AddFallbackFloor( void )
{
	JPH::BoxShapeSettings floor( JPH::Vec3( 2048.0f * SBOX_UNITS_TO_METERS,
		2048.0f * SBOX_UNITS_TO_METERS, 32.0f * SBOX_UNITS_TO_METERS ), 0.0f );
	JPH::ShapeSettings::ShapeResult result = floor.Create( );

	if( result.HasError( ))
		return;

	JPH::BodyCreationSettings body( result.Get( ).GetPtr( ),
		JPH::RVec3( 0, 0, -8192.0f * SBOX_UNITS_TO_METERS ),
		JPH::Quat::sIdentity( ), JPH::EMotionType::Static, SBoxLayers::NON_MOVING );
	body.mFriction = 0.8f;
	body.mRestitution = 0.0f;
	s_FallbackFloorBody = s_pPhysics->GetBodyInterface( ).CreateAndAddBody( body,
		JPH::EActivation::DontActivate );

	Phys_Print( "[phys] fallback floor at z=-8192 units (BSP collision unavailable)\n" );
}

// ------------------------------------------------------------------ brushes
static bool IsBrushEntitySkipped( const char *classname )
{
	return stricmp( classname, "func_illusionary" ) == 0 ||
		stricmp( classname, "func_ladder" ) == 0 ||
		stricmp( classname, "func_water" ) == 0;
}

static bool BuildBrushShape( const JPH::TriangleList &triangles,
	const Vector &angles, bool moving, JPH::ShapeRefC &outShape,
	JPH::Quat &outRotation )
{
	outRotation = GoldAnglesToQuat( angles );

	if( triangles.empty( ))
		return false;

	if( !moving )
	{
		JPH::MeshShapeSettings mesh( triangles );
		JPH::ShapeSettings::ShapeResult result = mesh.Create( );

		if( result.HasError( ))
			return false;

		outShape = result.Get( );
		return true;
	}

	std::vector<JPH::Vec3> points;

	points.reserve( (size_t)triangles.size( ) * 3 );

	for( const JPH::Triangle &tri : triangles )
	{
		for( int k = 0; k < 3; k++ )
			points.push_back( JPH::Vec3( tri.mV[k].x, tri.mV[k].y, tri.mV[k].z ));
	}

	if( points.size( ) >= 4 )
	{
		JPH::ConvexHullShapeSettings hull( points.data( ), (int)points.size( ), 0.01f );
		JPH::ShapeSettings::ShapeResult result = hull.Create( );

		if( !result.HasError( ))
		{
			outShape = result.Get( );
			return true;
		}
	}

	// Concave or degenerate brush: fall back to its local bounding box.
	JPH::Vec3 mn = points[0], mx = points[0];

	for( size_t i = 1; i < points.size( ); i++ )
	{
		mn = JPH::Vec3::sMin( mn, points[i] );
		mx = JPH::Vec3::sMax( mx, points[i] );
	}

	JPH::Vec3 half = ( mx - mn ) * 0.5f;
	JPH::Vec3 center = ( mx + mn ) * 0.5f;

	if( half.GetX( ) < 0.005f ) half.SetX( 0.005f );
	if( half.GetY( ) < 0.005f ) half.SetY( 0.005f );
	if( half.GetZ( ) < 0.005f ) half.SetZ( 0.005f );

	JPH::BoxShapeSettings box( half, 0.0f );
	JPH::ShapeSettings::ShapeResult boxResult = box.Create( );

	if( boxResult.HasError( ))
		return false;

	JPH::RotatedTranslatedShapeSettings translated( center, JPH::Quat::sIdentity( ),
		boxResult.Get( ).GetPtr( ));
	JPH::ShapeSettings::ShapeResult result = translated.Create( );

	if( result.HasError( ))
		return false;

	outShape = result.Get( );
	return true;
}

static void AddBrushEntityBodies( void )
{
	if( !s_pBspData || !s_pPhysics )
	{
		Phys_Print( "[phys] brush entities: no BSP data\n" );
		return;
	}

	const uint8_t *data = s_pBspData;
	int len = s_iBspLen;
	int staticCount = 0;
	int movingCount = 0;
	int maxEntities = gpGlobals->maxEntities;

	if( maxEntities > PHYS_MAX_EDICTS )
		maxEntities = PHYS_MAX_EDICTS;

	for( int i = 1; i < maxEntities && s_iBrushBodyCount < PHYS_MAX_BRUSH_BODIES; i++ )
	{
		edict_t *pent = INDEXENT( i );
		const char *classname;
		const char *modelName;
		int modelIndex;

		if( FNullEnt( pent ) || pent->free || FBitSet( pent->v.flags, FL_KILLME ))
			continue;
		if( pent->v.solid != SOLID_BSP || pent->v.modelindex <= 0 )
			continue;

		classname = pent->v.classname ? STRING( pent->v.classname ) : NULL;
		if( !classname || IsBrushEntitySkipped( classname ))
			continue;

		modelName = pent->v.model ? STRING( pent->v.model ) : NULL;
		if( !modelName || modelName[0] != '*' )
			continue;

		modelIndex = atoi( modelName + 1 );
		if( modelIndex <= 0 )
			continue;

		Vector origin = pent->v.origin;
		Vector angles = pent->v.angles;
		JPH::TriangleList triangles;

		// BSP submodel vertices are already in the entity's local space (or
		// world space when origin is 0). Do not subtract the origin or apply
		// the inverse rotation a second time.
		if( !BuildBspTriangles( data, len, modelIndex, triangles, false ))
			continue;

		bool moving = ( pent->v.movetype == MOVETYPE_PUSH );
		JPH::ShapeRefC shape;
		JPH::Quat rotation;

		if( !BuildBrushShape( triangles, angles, moving, shape, rotation ))
			continue;

		JPH::BodyCreationSettings body( shape.GetPtr( ), ToJoltR( origin ), rotation,
			moving ? JPH::EMotionType::Kinematic : JPH::EMotionType::Static,
			moving ? SBoxLayers::MOVING : SBoxLayers::NON_MOVING );

		body.mAllowSleeping = false;
		body.mFriction = 0.8f;
		body.mRestitution = 0.0f;

		JPH::BodyID id = s_pPhysics->GetBodyInterface( ).CreateAndAddBody( body,
			JPH::EActivation::DontActivate );

		if( id.IsInvalid( ))
			continue;

		BrushBodyState &brush = s_BrushBodies[s_iBrushBodyCount++];

		brush.id = id;
		brush.edictIndex = i;
		brush.moving = moving;
		brush.used = true;

		if( moving )
			movingCount++;
		else
			staticCount++;
	}

	if( s_pBspData )
	{
		g_engfuncs.pfnFreeFile( s_pBspData );
		s_pBspData = NULL;
		s_iBspLen = 0;
	}

	Phys_Print( "[phys] brush entities: %d static, %d moving\n", staticCount, movingCount );
}

static void UpdateBrushBodies( float dt )
{
	if( !s_pPhysics )
		return;

	JPH::BodyInterface &bi = s_pPhysics->GetBodyInterface( );

	for( int i = 0; i < PHYS_MAX_BRUSH_BODIES; i++ )
	{
		BrushBodyState &brush = s_BrushBodies[i];

		if( !brush.used )
			continue;

		edict_t *pent = INDEXENT( brush.edictIndex );

		if( FNullEnt( pent ) || pent->free || FBitSet( pent->v.flags, FL_KILLME ) ||
		    pent->v.solid != SOLID_BSP || pent->v.modelindex <= 0 )
		{
			DestroyBodyID( brush.id );
			brush.used = false;
			if( s_iBrushBodyCount > 0 )
				s_iBrushBodyCount--;
			continue;
		}

		if( brush.moving )
		{
			bi.MoveKinematic( brush.id, ToJoltR( Vector( pent->v.origin )),
				GoldAnglesToQuat( Vector( pent->v.angles )), dt );
		}
	}
}

// ------------------------------------------------------------------ characters
static void UpdateCharacterBodies( float dt )
{
	if( !s_pPhysics )
		return;

	JPH::BodyInterface &bi = s_pPhysics->GetBodyInterface( );
	int maxEntities = gpGlobals->maxEntities;

	if( maxEntities > PHYS_MAX_EDICTS )
		maxEntities = PHYS_MAX_EDICTS;

	for( int i = 1; i < maxEntities; i++ )
	{
		if( s_CharacterBodies[i].used )
			s_CharacterBodies[i].seen = false;
	}

	for( int i = 1; i < maxEntities; i++ )
	{
		edict_t *pent = INDEXENT( i );
		Vector absmin, absmax, center, half;
		CharacterBodyState &character = s_CharacterBodies[i];

		if( FNullEnt( pent ) || pent->free )
			continue;
		if( !FBitSet( pent->v.flags, FL_CLIENT | FL_MONSTER ))
			continue;
		if( FBitSet( pent->v.flags, FL_KILLME ) || pent->v.deadflag != DEAD_NO )
			continue;
		if( pent->v.solid == SOLID_NOT )
			continue;

		absmin = Vector( pent->v.absmin );
		absmax = Vector( pent->v.absmax );

		if( absmax.x <= absmin.x || absmax.y <= absmin.y || absmax.z <= absmin.z )
			continue;

		center = ( absmin + absmax ) * 0.5f;
		half = ( absmax - absmin ) * ( 0.5f * SBOX_UNITS_TO_METERS );

		if( half.x < 0.05f ) half.x = 0.05f;
		if( half.y < 0.05f ) half.y = 0.05f;
		if( half.z < 0.05f ) half.z = 0.05f;
		if( half.x > 8.0f || half.y > 8.0f || half.z > 8.0f )
			continue;

		if( character.used &&
		    ( fabsf( character.half[0] - half.x ) > 0.02f ||
		      fabsf( character.half[1] - half.y ) > 0.02f ||
		      fabsf( character.half[2] - half.z ) > 0.02f ))
		{
			DestroyBodyID( character.id );
			character.used = false;
		}

		if( !character.used )
		{
			JPH::BoxShapeSettings box( JPH::Vec3( half.x, half.y, half.z ), 0.0f );
			JPH::ShapeSettings::ShapeResult result = box.Create( );

			if( result.HasError( ))
				continue;

			JPH::BodyCreationSettings body( result.Get( ).GetPtr( ), ToJoltR( center ),
				JPH::Quat::sIdentity( ), JPH::EMotionType::Kinematic,
				SBoxLayers::CHARACTER );
			body.mAllowSleeping = false;
			body.mFriction = 0.5f;
			body.mRestitution = 0.0f;
			body.mCollideKinematicVsNonDynamic = false;

			character.id = bi.CreateAndAddBody( body, JPH::EActivation::DontActivate );

			if( character.id.IsInvalid( ))
				continue;

			character.half[0] = half.x;
			character.half[1] = half.y;
			character.half[2] = half.z;
			character.used = true;
			character.seen = true;
			continue;
		}

		bi.MoveKinematic( character.id, ToJoltR( center ), JPH::Quat::sIdentity( ), dt );
		character.seen = true;
	}

	for( int i = 1; i < maxEntities; i++ )
	{
		CharacterBodyState &character = s_CharacterBodies[i];

		if( character.used && !character.seen )
		{
			DestroyBodyID( character.id );
			character.used = false;
		}
	}
}

// ------------------------------------------------------------------ prop shapes
static bool Phys_StringEqualI( const char *a, const char *b )
{
	if( !a || !b )
		return a == b;

	while( *a && *b )
	{
		char ca = *a++;
		char cb = *b++;

		if( ca >= 'A' && ca <= 'Z' ) ca += 'a' - 'A';
		if( cb >= 'A' && cb <= 'Z' ) cb += 'a' - 'A';
		if( ca != cb )
			return false;
	}

	return *a == 0 && *b == 0;
}

static JPH::ShapeRefC CreateHullFromVertices( const Vector *vertices, int count )
{
	if( !vertices || count < 4 )
		return JPH::ShapeRefC( );

	std::vector<JPH::Vec3> points;

	points.reserve( (size_t)count );

	for( int i = 0; i < count; i++ )
		points.push_back( ToJolt( vertices[i] ));

	JPH::ConvexHullShapeSettings hull( points.data( ), (int)points.size( ), 0.005f );
	hull.mHullTolerance = 0.001f;

	JPH::ShapeSettings::ShapeResult result = hull.Create( );

	if( result.HasError( ))
		return JPH::ShapeRefC( );

	return result.Get( );
}

static JPH::ShapeRefC CreatePropShape( CPropSandbox *pProp )
{
	const char *name = ( pProp && pProp->m_iszModel ) ? STRING( pProp->m_iszModel ) : NULL;
	int body = ( pProp && pProp->pev ) ? pProp->pev->body : 0;
	const SBoxModelGeometry *geometry = SBox_GetModelGeometry( name, body );

	// Multi-mesh models are split into convex pieces to keep concavities
	// (legs, shelves, frames) out of a single giant hull. Debug level 2
	// disables this for A/B comparison with the single-hull path.
	if( geometry && geometry->valid && geometry->meshCount > 1 &&
	    sbox_physics_debug.value < 2.0f )
	{
		JPH::MutableCompoundShapeSettings compound;
		int parts = 0;

		for( int m = 0; m < geometry->meshCount; m++ )
		{
			JPH::ShapeRefC part = CreateHullFromVertices(
				geometry->meshPoints[m], geometry->meshPointCounts[m] );

			if( !part )
				continue;

			compound.AddShape( JPH::Vec3::sZero( ), JPH::Quat::sIdentity( ), part.GetPtr( ));
			parts++;
		}

		if( parts > 0 )
		{
			JPH::ShapeSettings::ShapeResult result = compound.Create( );

			if( !result.HasError( ))
				return result.Get( );

			Phys_Print( "[phys] compound failed for %s: %s\n", name ? name : "?",
				result.GetError( ).c_str( ));
		}
	}

	if( geometry && geometry->valid && geometry->pointCount >= 4 )
	{
		JPH::ShapeRefC hull = CreateHullFromVertices( geometry->points, geometry->pointCount );

		if( hull )
			return hull;

		Phys_Print( "[phys] hull failed for %s\n", name ? name : "?" );
	}

	Vector mins, maxs;

	if( geometry && geometry->valid )
	{
		mins = geometry->mins;
		maxs = geometry->maxs;
	}
	else if( pProp && pProp->m_vecMaxs.x > pProp->m_vecMins.x &&
		 pProp->m_vecMaxs.y > pProp->m_vecMins.y &&
		 pProp->m_vecMaxs.z > pProp->m_vecMins.z )
	{
		mins = pProp->m_vecMins;
		maxs = pProp->m_vecMaxs;
	}
	else if( pProp && pProp->pev && pProp->pev->maxs.x > pProp->pev->mins.x &&
		 pProp->pev->maxs.y > pProp->pev->mins.y &&
		 pProp->pev->maxs.z > pProp->pev->mins.z )
	{
		mins = pProp->pev->mins;
		maxs = pProp->pev->maxs;
	}
	else
	{
		mins = Vector( -16, -16, 0 );
		maxs = Vector( 16, 16, 32 );
	}

	Vector center = ( mins + maxs ) * 0.5f;
	Vector half = ( maxs - mins ) * 0.5f;

	if( half.x < 0.5f ) half.x = 0.5f;
	if( half.y < 0.5f ) half.y = 0.5f;
	if( half.z < 0.5f ) half.z = 0.5f;

	JPH::BoxShapeSettings box( ToJolt( half ), 0.0f );
	JPH::ShapeSettings::ShapeResult boxResult = box.Create( );

	if( boxResult.HasError( ))
		return JPH::ShapeRefC( );

	// Keep the shape origin at the GoldSrc model origin, not at the box centre.
	JPH::RotatedTranslatedShapeSettings translated( ToJolt( center ),
		JPH::Quat::sIdentity( ), boxResult.Get( ).GetPtr( ));
	JPH::ShapeSettings::ShapeResult result = translated.Create( );

	if( result.HasError( ))
		return JPH::ShapeRefC( );

	return result.Get( );
}

static JPH::ShapeRefC GetPropShape( CPropSandbox *pProp )
{
	const char *name = ( pProp && pProp->m_iszModel ) ? STRING( pProp->m_iszModel ) : NULL;
	int body = ( pProp && pProp->pev ) ? pProp->pev->body : 0;

	if( name && name[0] )
	{
		for( int i = 0; i < s_iPropShapeCount; i++ )
		{
			if( s_PropShapes[i].used && s_PropShapes[i].body == body &&
			    Phys_StringEqualI( s_PropShapes[i].name, name ))
				return s_PropShapes[i].shape;
		}
	}

	if( s_iPropShapeCount >= PHYS_MAX_PROP_SHAPES )
	{
		static bool logged = false;

		if( !logged )
		{
			logged = true;
			Phys_Print( "[phys] prop shape cache full (%d)\n", PHYS_MAX_PROP_SHAPES );
		}
		return JPH::ShapeRefC( );
	}

	PropShapeCacheEntry &entry = s_PropShapes[s_iPropShapeCount];

	entry.used = true;
	entry.body = body;
	snprintf( entry.name, sizeof( entry.name ), "%s", name ? name : "" );
	entry.shape = CreatePropShape( pProp );
	s_iPropShapeCount++;

	return entry.shape;
}

// ------------------------------------------------------------------ control
static void ApplyLinearControl( JoltBodyState *state )
{
	if( !state || !state->valid || !state->hasMoveTarget || !s_pPhysics )
		return;

	JPH::BodyInterface &bi = s_pPhysics->GetBodyInterface( );
	JPH::Vec3 delta = ToVec3( state->moveTarget - bi.GetPosition( state->id ));
	JPH::Vec3 velocity = bi.GetLinearVelocity( state->id );
	JPH::Vec3 accel = delta * PHYS_HOLD_STIFFNESS - velocity * PHYS_HOLD_DAMPING;
	float accelLen = accel.Length( );

	if( accelLen > PHYS_HOLD_MAX_ACCEL )
		accel *= PHYS_HOLD_MAX_ACCEL / accelLen;

	// AddForce instead of SetLinearVelocity keeps contacts and momentum:
	// the prop swings, bumps into walls and heavy props accelerate slower.
	float mass = state->mass > 0.01f ? state->mass : 1.0f;
	float massScale = PHYS_HOLD_REFERENCE_MASS / mass;
	if( massScale < PHYS_HOLD_MASS_SCALE_MIN ) massScale = PHYS_HOLD_MASS_SCALE_MIN;
	if( massScale > PHYS_HOLD_MASS_SCALE_MAX ) massScale = PHYS_HOLD_MASS_SCALE_MAX;

	bi.AddForce( state->id, accel * ( mass * massScale ));

	float speed = velocity.Length( );
	if( speed > PHYS_HOLD_MAX_SPEED )
	{
		velocity *= PHYS_HOLD_MAX_SPEED / speed;
		bi.SetLinearVelocity( state->id, velocity );
	}

	bi.ActivateBody( state->id );
}

static void ApplyAngularControl( JoltBodyState *state )
{
	if( !state || !state->valid || !state->hasRotationTarget || !s_pPhysics )
		return;

	JPH::BodyInterface &bi = s_pPhysics->GetBodyInterface( );
	JPH::Quat current = bi.GetRotation( state->id );
	JPH::Quat error = ( state->rotationTarget * current.Inversed( )).Normalized( );
	JPH::Vec3 axis;
	float angle;

	error.GetAxisAngle( axis, angle );

	JPH::Vec3 targetVelocity = axis * ( angle * PHYS_ROTATION_GAIN );
	float targetSpeed = targetVelocity.Length( );

	if( targetSpeed > PHYS_MAX_ANGULAR_SPEED )
		targetVelocity *= PHYS_MAX_ANGULAR_SPEED / targetSpeed;
	if( angle < 1.0e-4f )
		targetVelocity = JPH::Vec3::sZero( );

	// Heavy props keep more rotational inertia instead of spinning like a
	// paper cup; the clamp keeps light debris from becoming uncontrollable.
	float mass = state->mass > 0.01f ? state->mass : 1.0f;
	float massScale = PHYS_HOLD_REFERENCE_MASS / mass;

	if( massScale < PHYS_HEAVY_ROTATE_SCALE ) massScale = PHYS_HEAVY_ROTATE_SCALE;
	if( massScale > 1.0f ) massScale = 1.0f;

	targetVelocity *= massScale;

	// Ramp the angular velocity instead of snapping to it: the prop has
	// rotational inertia and does not fight contacts as hard.
	JPH::Vec3 velocity = bi.GetAngularVelocity( state->id );
	JPH::Vec3 delta = targetVelocity - velocity;
	float maxDelta = PHYS_MAX_ANGULAR_ACCEL * PHYS_FIXED_DT;
	float deltaLen = delta.Length( );

	if( deltaLen > maxDelta )
		delta *= maxDelta / deltaLen;

	velocity += delta;

	float speed = velocity.Length( );
	if( speed > PHYS_MAX_ANGULAR_SPEED )
		velocity *= PHYS_MAX_ANGULAR_SPEED / speed;

	bi.SetAngularVelocity( state->id, velocity );
	bi.ActivateBody( state->id );
}

static void ApplyHeldControl( void )
{
	for( int i = 0; i < PHYS_MAX_BODIES; i++ )
	{
		JoltBodyState *state = &s_JoltBodies[i];

		if( !s_BodyUsed[i] || !state->valid || !state->held )
			continue;

		if( state->hasMoveTarget )
			ApplyLinearControl( state );
		if( state->hasRotationTarget )
			ApplyAngularControl( state );
	}
}

static void SyncPropBodies( void )
{
	if( !s_pPhysics )
		return;

	JPH::BodyInterface &bi = s_pPhysics->GetBodyInterface( );

	for( int i = 0; i < PHYS_MAX_BODIES; i++ )
	{
		JoltBodyState *state = &s_JoltBodies[i];
		CPropSandbox *pProp = state->prop;

		if( !s_BodyUsed[i] || !state->valid || !pProp || !pProp->pev )
			continue;
		if( FBitSet( pProp->pev->flags, FL_KILLME ))
			continue;

		JPH::RVec3 position = bi.GetPosition( state->id );

		// A one-sided map mesh can let a body squeezed by overlapping props
		// through the floor. Recover it instead of losing it in the void.
		if( s_bWorldBoundsValid && position.GetZ( ) < s_flWorldMinZ - 4.0f )
		{
			if( state->recoveries < 8 )
			{
				state->recoveries++;
				position = JPH::RVec3( state->spawnPosition.GetX( ),
					state->spawnPosition.GetY( ),
					state->spawnPosition.GetZ( ) + (float)state->recoveries );

				bi.SetPositionAndRotation( state->id, position,
					bi.GetRotation( state->id ), JPH::EActivation::Activate );
				bi.SetLinearVelocity( state->id, JPH::Vec3::sZero( ));
				bi.SetAngularVelocity( state->id, JPH::Vec3::sZero( ));

				Phys_Print( "[phys] recovered fallen prop %s at (%.0f %.0f %.0f), try %d\n",
					pProp->m_iszModel ? STRING( pProp->m_iszModel ) : "?",
					pProp->pev->origin.x, pProp->pev->origin.y, pProp->pev->origin.z,
					state->recoveries );
			}
		}
		else
		{
			state->recoveries = 0;
		}

		JPH::Quat rotation = bi.GetRotation( state->id );
		Vector origin = ToGoldR( position );
		Vector angles = QuatToGoldAngles( rotation );

		bool changed =
			fabsf( origin.x - pProp->pev->origin.x ) >= 0.001f ||
			fabsf( origin.y - pProp->pev->origin.y ) >= 0.001f ||
			fabsf( origin.z - pProp->pev->origin.z ) >= 0.001f ||
			fabsf( angles.x - pProp->pev->angles.x ) >= 0.001f ||
			fabsf( angles.y - pProp->pev->angles.y ) >= 0.001f ||
			fabsf( angles.z - pProp->pev->angles.z ) >= 0.001f;

		// Sleeping bodies still need one final bounds sync, even if their
		// transform no longer changes between frames.
		if( !changed && state->boundsValid )
		{
			// Keep velocity/avelocity fresh even when the transform is
			// unchanged: the client uses them to smooth prop motion and a
			// stale value would make a stopped prop keep drifting.
			if( state->frozen )
			{
				pProp->pev->velocity = g_vecZero;
				pProp->pev->avelocity = g_vecZero;
			}
			else
			{
				JPH::Vec3 angular = bi.GetAngularVelocity( state->id );

				pProp->pev->velocity = ToGold( bi.GetLinearVelocity( state->id ));
				pProp->pev->avelocity = Vector( angular.GetX( ) * 57.29578f,
					angular.GetY( ) * 57.29578f, angular.GetZ( ) * 57.29578f );
			}

			continue;
		}

		if( changed )
		{
			pProp->pev->origin = origin;
			pProp->pev->angles = angles;
		}

		{
			JPH::BodyLockRead lock( s_pPhysics->GetBodyLockInterface( ), state->id );

			if( lock.Succeeded( ))
			{
				const JPH::AABox &bounds = lock.GetBody( ).GetWorldSpaceBounds( );
				Vector worldMin = ToGold( bounds.mMin );
				Vector worldMax = ToGold( bounds.mMax );

				pProp->pev->mins = worldMin - origin;
				pProp->pev->maxs = worldMax - origin;
				state->boundsValid = true;
			}
		}

		if( changed )
			SET_ORIGIN( ENT( pProp->pev ), pProp->pev->origin );

		if( state->frozen )
		{
			pProp->pev->velocity = g_vecZero;
			pProp->pev->avelocity = g_vecZero;
		}
		else
		{
			pProp->pev->velocity = ToGold( bi.GetLinearVelocity( state->id ));

			JPH::Vec3 angular = bi.GetAngularVelocity( state->id );
			pProp->pev->avelocity = Vector( angular.GetX( ) * 57.29578f,
				angular.GetY( ) * 57.29578f, angular.GetZ( ) * 57.29578f );
		}
	}
}

class CPhysWorldEvents : public ISandboxEventListener
{
public:
	void OnPropRemoved( CPropSandbox *pProp, int ownerIndex ) override
	{
		(void)ownerIndex;
		Phys_DestroyPropBody( pProp );
	}

	void OnPropFrozen( CPropSandbox *pProp, bool frozen, CBasePlayer *pPlayer ) override
	{
		(void)pPlayer;
		Phys_SetPropFrozen( pProp, frozen );
	}

	void OnPlayerDisconnect( int playerIndex ) override
	{
		(void)playerIndex;
	}
};

static CPhysWorldEvents s_WorldEvents;

bool Phys_IsEnabled( void )
{
	return sbox_physics.value != 0.0f;
}

bool Phys_PropIsStatic( CPropSandbox *pProp )
{
	if( !pProp || !s_bJoltReady )
		return false;

	PhysBody *body = SBox_GetPropBody( pProp );
	JoltBodyState *state = body ? (JoltBodyState *)body->impl : NULL;
	return state && state->valid && state->frozen;
}

bool Phys_PropIsSleeping( CPropSandbox *pProp )
{
	if( !pProp || !s_pPhysics )
		return false;

	PhysBody *body = SBox_GetPropBody( pProp );
	JoltBodyState *state = body ? (JoltBodyState *)body->impl : NULL;

	if( !state || !state->valid )
		return false;

	return !s_pPhysics->GetBodyInterface( ).IsActive( state->id );
}

void Phys_InitWorld( void )
{
	if( s_bWorldReady )
		Phys_ShutdownWorld( );

	memset( s_Bodies, 0, sizeof( s_Bodies ));
	memset( s_BodyUsed, 0, sizeof( s_BodyUsed ));
	for( int i = 0; i < PHYS_MAX_BODIES; i++ )
		s_JoltBodies[i] = JoltBodyState( );
	for( int i = 0; i < PHYS_MAX_BRUSH_BODIES; i++ )
		s_BrushBodies[i] = BrushBodyState( );
	for( int i = 0; i < PHYS_MAX_EDICTS; i++ )
		s_CharacterBodies[i] = CharacterBodyState( );
	for( int i = 0; i < PHYS_MAX_CONSTRAINTS; i++ )
		s_Constraints[i] = PhysConstraintState( );

	s_iNextBodyId = 1;
	s_iBodyCount = 0;
	s_flLastStepMs = 0.0f;
	s_dAccumulator = 0.0;
	s_flAppliedGravity = -1.0f;
	s_iBrushBodyCount = 0;
	s_bBrushScanned = false;
	s_iNextConstraintId = 1;
	s_pBspData = NULL;
	s_iBspLen = 0;
	s_BspPath[0] = 0;
	s_bWorldReady = true;

	SBoxEvents_Register( &s_WorldEvents );

	if( !Phys_IsEnabled( ))
	{
		Phys_Print( "[phys] disabled (sbox_physics 0), GoldSrc movement\n" );
		return;
	}

	if( !InitJolt( ))
	{
		Phys_Print( "[phys] Jolt init failed\n" );
		return;
	}

	ClearPropShapeCache( );

	if( !AddWorldMeshFromBsp( ))
		AddFallbackFloor( );

	Phys_Print( "[phys] Jolt ready (units=%.3f m, gravity -%.2f m/s^2)\n",
		SBOX_UNITS_TO_METERS, Phys_GravityMeters( ));
}

void Phys_ShutdownWorld( void )
{
	if( !s_bWorldReady )
		return;

	SBoxEvents_Unregister( &s_WorldEvents );

	if( s_bJoltReady )
		ShutdownJolt( );

	if( s_pBspData )
	{
		g_engfuncs.pfnFreeFile( s_pBspData );
		s_pBspData = NULL;
		s_iBspLen = 0;
	}

	s_bWorldReady = false;
	s_iBodyCount = 0;
	s_flLastStepMs = 0.0f;
	s_dAccumulator = 0.0;
	s_flAppliedGravity = -1.0f;
	memset( s_BodyUsed, 0, sizeof( s_BodyUsed ));
	for( int i = 0; i < PHYS_MAX_BODIES; i++ )
		s_JoltBodies[i] = JoltBodyState( );
	for( int i = 0; i < PHYS_MAX_BRUSH_BODIES; i++ )
		s_BrushBodies[i] = BrushBodyState( );
	for( int i = 0; i < PHYS_MAX_EDICTS; i++ )
		s_CharacterBodies[i] = CharacterBodyState( );
	for( int i = 0; i < PHYS_MAX_CONSTRAINTS; i++ )
		s_Constraints[i] = PhysConstraintState( );

	s_iBrushBodyCount = 0;
	s_bBrushScanned = false;
	s_iNextConstraintId = 1;

	Phys_Print( "[phys] world shut down\n" );
}

void Phys_Step( float dt )
{
	if( !s_bWorldReady || !s_bJoltReady || !Phys_IsEnabled( ))
	{
		s_flLastStepMs = 0.0f;
		return;
	}

	if( dt <= 0.0f )
		return;

	float gravity = Phys_GravityMeters( );
	if( fabsf( gravity - s_flAppliedGravity ) > 0.001f )
	{
		s_pPhysics->SetGravity( JPH::Vec3( 0, 0, -gravity ));
		s_flAppliedGravity = gravity;
	}

	double startMs = Phys_NowMs( );

	if( !s_bBrushScanned )
	{
		s_bBrushScanned = true;
		AddBrushEntityBodies( );
		s_pPhysics->OptimizeBroadPhase( );
	}

	s_dAccumulator += dt;

	int steps = (int)( s_dAccumulator / PHYS_FIXED_DT );
	if( steps > PHYS_MAX_SUBSTEPS )
		steps = PHYS_MAX_SUBSTEPS;

	if( steps <= 0 )
	{
		s_flLastStepMs = (float)( Phys_NowMs( ) - startMs );
		if( s_flLastStepMs < 0.0f )
			s_flLastStepMs = 0.0f;
		return;
	}

	float simDt = steps * PHYS_FIXED_DT;

	UpdateBrushBodies( simDt );
	UpdateCharacterBodies( simDt );

	for( int i = 0; i < steps; i++ )
	{
		ApplyHeldControl( );
		s_pPhysics->Update( PHYS_FIXED_DT, 1, s_pTemp, s_pJobs );
	}

	s_dAccumulator -= steps * PHYS_FIXED_DT;

	// Do not let a long hitch turn into an unbounded catch-up loop.
	if( s_dAccumulator > PHYS_FIXED_DT )
		s_dAccumulator = 0.0;

	SyncPropBodies( );

	s_flLastStepMs = (float)( Phys_NowMs( ) - startMs );
	if( s_flLastStepMs < 0.0f )
		s_flLastStepMs = 0.0f;
}

PhysBody *Phys_CreatePropBody( CPropSandbox *pProp )
{
	if( !s_bWorldReady || !pProp )
		return NULL;

	PhysBody *existing = SBox_GetPropBody( pProp );
	if( existing )
		return existing;

	for( int i = 0; i < PHYS_MAX_BODIES; i++ )
	{
		if( s_BodyUsed[i] )
			continue;

		PhysBody *body = &s_Bodies[i];
		JoltBodyState *state = &s_JoltBodies[i];

		body->id = s_iNextBodyId++;
		body->impl = state;
		state->id = JPH::BodyID( );
		state->prop = pProp;
		state->valid = false;
		state->frozen = false;
		state->held = false;
		state->hasMoveTarget = false;
		state->hasRotationTarget = false;
		state->boundsValid = false;
		state->mass = 1.0f;
		state->spawnPosition = ToJoltR( Vector( pProp->pev->origin ));
		state->recoveries = 0;
		s_BodyUsed[i] = true;
		s_iBodyCount++;
		SBox_SetPropBody( pProp, body );

		if( !Phys_IsEnabled( ) || !s_bJoltReady )
			return body;

		JPH::ShapeRefC shape = GetPropShape( pProp );

		if( !shape )
		{
			Phys_Print( "[phys] no shape for %s\n",
				pProp->m_iszModel ? STRING( pProp->m_iszModel ) : "?" );
			return body;
		}

		JPH::Quat rotation = GoldAnglesToQuat( Vector( pProp->pev->angles ));
		JPH::BodyCreationSettings settings( shape.GetPtr( ),
			ToJoltR( Vector( pProp->pev->origin )), rotation,
			JPH::EMotionType::Dynamic, SBoxLayers::MOVING );

		settings.mAllowDynamicOrKinematic = true;
		settings.mAllowSleeping = true;
		settings.mFriction = 0.8f;
		settings.mRestitution = 0.0f;
		settings.mLinearDamping = 0.05f;
		settings.mAngularDamping = 0.3f;
		settings.mMotionQuality = JPH::EMotionQuality::LinearCast;
		settings.mEnhancedInternalEdgeRemoval = true;
		settings.mMaxLinearVelocity = 50.0f;
		settings.mMaxAngularVelocity = 20.0f;

		state->id = s_pPhysics->GetBodyInterface( ).CreateAndAddBody( settings,
			JPH::EActivation::Activate );
		state->valid = !state->id.IsInvalid( );

		if( state->valid )
		{
			JPH::BodyLockRead lock( s_pPhysics->GetBodyLockInterface( ), state->id );

			if( lock.Succeeded( ))
			{
				const JPH::MotionProperties *motion = lock.GetBody( ).GetMotionProperties( );
				float invMass = motion ? motion->GetInverseMass( ) : 0.0f;

				state->mass = invMass > 1.0e-6f ? 1.0f / invMass : 1.0f;
			}
		}

		if( !state->valid )
		{
			Phys_Print( "[phys] failed to create body for %s\n",
				pProp->pev->classname ? STRING( pProp->pev->classname ) : "?" );
		}

		return body;
	}

	Phys_Print( "[phys] body pool exhausted (%d)\n", PHYS_MAX_BODIES );
	return NULL;
}

void Phys_DestroyPropBody( CPropSandbox *pProp )
{
	PhysBody *body = SBox_GetPropBody( pProp );
	if( !body )
		return;

	Phys_BreakConstraints( pProp );
	SBox_SetPropBody( pProp, NULL );

	for( int i = 0; i < PHYS_MAX_BODIES; i++ )
	{
		if( &s_Bodies[i] != body )
			continue;

		DestroyJoltBody( &s_JoltBodies[i] );
		body->impl = NULL;
		s_BodyUsed[i] = false;
		break;
	}

	if( s_iBodyCount > 0 )
		s_iBodyCount--;
}

void Phys_SetPropHeld( CPropSandbox *pProp, bool held )
{
	if( !Phys_IsEnabled( ) || !s_bJoltReady || !pProp )
		return;

	PhysBody *body = SBox_GetPropBody( pProp );
	JoltBodyState *state = body ? (JoltBodyState *)body->impl : NULL;

	if( !state || !state->valid )
		return;

	JPH::BodyInterface &bi = s_pPhysics->GetBodyInterface( );

	state->held = held;

	if( held )
	{
		if( state->frozen )
		{
			bi.SetMotionType( state->id, JPH::EMotionType::Dynamic, JPH::EActivation::Activate );
			state->frozen = false;
		}

		state->hasMoveTarget = false;
		state->hasRotationTarget = false;
		bi.SetLinearVelocity( state->id, JPH::Vec3::sZero( ));
		bi.SetAngularVelocity( state->id, JPH::Vec3::sZero( ));
		bi.SetGravityFactor( state->id, 0.0f );
	}
	else
	{
		state->hasMoveTarget = false;
		state->hasRotationTarget = false;
		bi.SetGravityFactor( state->id, 1.0f );
	}

	bi.ActivateBody( state->id );
}

void Phys_SetPropFrozen( CPropSandbox *pProp, bool frozen )
{
	if( !Phys_IsEnabled( ) || !s_bJoltReady || !pProp )
		return;

	PhysBody *body = SBox_GetPropBody( pProp );
	JoltBodyState *state = body ? (JoltBodyState *)body->impl : NULL;

	if( !state || !state->valid )
		return;

	JPH::BodyInterface &bi = s_pPhysics->GetBodyInterface( );

	state->held = false;
	state->hasMoveTarget = false;
	state->hasRotationTarget = false;

	if( frozen )
	{
		bi.SetLinearVelocity( state->id, JPH::Vec3::sZero( ));
		bi.SetAngularVelocity( state->id, JPH::Vec3::sZero( ));
		bi.SetGravityFactor( state->id, 0.0f );
		bi.SetMotionType( state->id, JPH::EMotionType::Static, JPH::EActivation::DontActivate );
		state->frozen = true;
	}
	else
	{
		bi.SetMotionType( state->id, JPH::EMotionType::Dynamic, JPH::EActivation::Activate );
		bi.SetGravityFactor( state->id, 1.0f );
		bi.ActivateBody( state->id );
		state->frozen = false;
	}
}

bool Phys_MoveProp( CPropSandbox *pProp, const Vector &vecTarget, float flDeltaTime )
{
	(void)flDeltaTime;

	if( !Phys_IsEnabled( ) || !s_bJoltReady || !pProp )
		return false;

	PhysBody *body = SBox_GetPropBody( pProp );
	JoltBodyState *state = body ? (JoltBodyState *)body->impl : NULL;

	if( !state || !state->valid || state->frozen )
		return false;

	state->hasMoveTarget = true;
	state->moveTarget = ToJoltR( vecTarget );
	return true;
}

void Phys_RotatePropAxis( CPropSandbox *pProp, const Vector &vecAxis, float flAngleRadians )
{
	if( !Phys_IsEnabled( ) || !s_bJoltReady || !pProp )
		return;

	PhysBody *body = SBox_GetPropBody( pProp );
	JoltBodyState *state = body ? (JoltBodyState *)body->impl : NULL;

	if( !state || !state->valid || state->frozen )
		return;

	JPH::Vec3 axis = ToJoltDirection( vecAxis );
	float lengthSq = axis.LengthSq( );

	if( lengthSq < 1.0e-8f || fabsf( flAngleRadians ) < 1.0e-6f )
		return;

	axis *= 1.0f / sqrtf( lengthSq );

	JPH::BodyInterface &bi = s_pPhysics->GetBodyInterface( );

	if( !state->hasRotationTarget )
		state->rotationTarget = bi.GetRotation( state->id );

	JPH::Quat delta = JPH::Quat::sRotation( axis, flAngleRadians );
	state->rotationTarget = ( delta * state->rotationTarget ).Normalized( );
	state->hasRotationTarget = true;
	// The angular PD controller runs from ApplyHeldControl() once per fixed
	// step. Applying it here too would double the ramp and make the prop
	// spin faster than the requested mouse delta.
}

void Phys_ApplyImpulse( CPropSandbox *pProp, const Vector &vecImpulse, const Vector &vecPoint )
{
	if( !Phys_IsEnabled( ) || !s_bJoltReady || !pProp )
		return;

	PhysBody *body = SBox_GetPropBody( pProp );
	JoltBodyState *state = body ? (JoltBodyState *)body->impl : NULL;

	if( !state || !state->valid || state->frozen )
		return;

	float mass = 0.0f;

	{
		JPH::BodyLockRead lock( s_pPhysics->GetBodyLockInterface( ), state->id );

		if( !lock.Succeeded( ))
			return;

		const JPH::Body &joltBody = lock.GetBody( );

		if( joltBody.IsStatic( ))
			return;

		const JPH::MotionProperties *motion = joltBody.GetMotionProperties( );
		float inverseMass = motion ? motion->GetInverseMassUnchecked( ) : 0.0f;

		if( inverseMass <= 0.0f )
			return;

		mass = 1.0f / inverseMass;
	}

	JPH::Vec3 deltaVelocity = ToJolt( vecImpulse );
	float speed = deltaVelocity.Length( );

	if( speed > PHYS_IMPULSE_MAX_SPEED )
		deltaVelocity *= PHYS_IMPULSE_MAX_SPEED / speed;

	JPH::Vec3 impulse = deltaVelocity * mass;
	JPH::BodyInterface &bi = s_pPhysics->GetBodyInterface( );

	if( vecPoint.Length( ) < 0.001f )
		bi.AddImpulse( state->id, impulse );
	else
		bi.AddImpulse( state->id, impulse, ToJoltR( vecPoint ));

	bi.ActivateBody( state->id );
}

void Phys_SetPropTransform( CPropSandbox *pProp, const Vector &origin, const Vector &angles )
{
	if( !Phys_IsEnabled( ) || !s_bJoltReady || !pProp )
		return;

	PhysBody *body = SBox_GetPropBody( pProp );
	JoltBodyState *state = body ? (JoltBodyState *)body->impl : NULL;

	if( !state || !state->valid )
		return;

	JPH::BodyInterface &bi = s_pPhysics->GetBodyInterface( );

	state->hasMoveTarget = false;
	state->hasRotationTarget = false;
	state->spawnPosition = ToJoltR( origin );
	state->boundsValid = false;
	bi.SetPositionAndRotation( state->id, ToJoltR( origin ),
		GoldAnglesToQuat( angles ), JPH::EActivation::Activate );
}

void Phys_SetPropVelocity( CPropSandbox *pProp, const Vector &velocity )
{
	if( !Phys_IsEnabled( ) || !s_bJoltReady || !pProp )
		return;

	PhysBody *body = SBox_GetPropBody( pProp );
	JoltBodyState *state = body ? (JoltBodyState *)body->impl : NULL;

	if( !state || !state->valid )
		return;

	JPH::BodyInterface &bi = s_pPhysics->GetBodyInterface( );
	bi.SetLinearVelocity( state->id, ToJolt( velocity ));
	bi.ActivateBody( state->id );
}

int Phys_CreateWeld( CPropSandbox *pA, CPropSandbox *pB )
{
	if( !s_bWorldReady || !s_bJoltReady || !pA || !pB || pA == pB )
		return 0;

	PhysBody *bodyA = SBox_GetPropBody( pA );
	PhysBody *bodyB = SBox_GetPropBody( pB );
	JoltBodyState *stateA = bodyA ? (JoltBodyState *)bodyA->impl : NULL;
	JoltBodyState *stateB = bodyB ? (JoltBodyState *)bodyB->impl : NULL;

	if( !stateA || !stateB || !stateA->valid || !stateB->valid ||
	    stateA->frozen || stateB->frozen )
		return 0;

	int slot = -1;

	for( int i = 0; i < PHYS_MAX_CONSTRAINTS; i++ )
	{
		if( !s_Constraints[i].used )
		{
			slot = i;
			break;
		}
	}

	if( slot < 0 )
		return 0;

	const JPH::BodyLockInterfaceNoLock &lockInterface =
		s_pPhysics->GetBodyLockInterfaceNoLock( );
	JPH::Body *joltA = lockInterface.TryGetBody( stateA->id );
	JPH::Body *joltB = lockInterface.TryGetBody( stateB->id );

	if( !joltA || !joltB )
		return 0;

	JPH::FixedConstraintSettings settings;
	settings.mAutoDetectPoint = true;

	JPH::TwoBodyConstraint *constraint = settings.Create( *joltA, *joltB );
	if( !constraint )
		return 0;

	s_pPhysics->AddConstraint( constraint );

	PhysConstraintState &entry = s_Constraints[slot];

	entry.constraint = constraint;
	constraint->Release( );
	entry.bodyA = stateA->id;
	entry.bodyB = stateB->id;
	entry.propA = pA;
	entry.propB = pB;
	entry.id = s_iNextConstraintId++;
	entry.used = true;

	s_pPhysics->GetBodyInterface( ).ActivateBody( stateA->id );
	s_pPhysics->GetBodyInterface( ).ActivateBody( stateB->id );

	return entry.id;
}

void Phys_BreakConstraints( CPropSandbox *pProp )
{
	if( !s_bWorldReady || !pProp )
		return;

	for( int i = 0; i < PHYS_MAX_CONSTRAINTS; i++ )
	{
		PhysConstraintState &entry = s_Constraints[i];

		if( !entry.used )
			continue;
		if( entry.propA != pProp && entry.propB != pProp )
			continue;

		if( s_pPhysics && entry.constraint )
			s_pPhysics->RemoveConstraint( entry.constraint.GetPtr( ));

		entry.constraint = JPH::Ref<JPH::Constraint>( );
		entry.bodyA = JPH::BodyID( );
		entry.bodyB = JPH::BodyID( );
		entry.propA = NULL;
		entry.propB = NULL;
		entry.used = false;
	}
}

int Phys_GetBodyCount( void )
{
	return s_iBodyCount;
}

float Phys_GetLastStepMs( void )
{
	return s_flLastStepMs;
}
