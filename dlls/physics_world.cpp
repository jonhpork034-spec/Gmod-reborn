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
#include "xash_model.h"

#include <Jolt/Jolt.h>
#include <Jolt/RegisterTypes.h>
#include <Jolt/Core/Factory.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Core/JobSystemThreadPool.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/Physics/PhysicsSettings.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Body/BodyInterface.h>
#include <Jolt/Physics/Collision/BroadPhase/BroadPhaseLayer.h>
#include <Jolt/Physics/Collision/ObjectLayer.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/MeshShape.h>

#include <math.h>
#include <string.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <chrono>

#define PHYS_MAX_BODIES		2048
#define PHYS_FIXED_DT		( 1.0f / 60.0f )
#define PHYS_MAX_SUBSTEPS	4
#define PHYS_MAX_BRUSH_BODIES	128

namespace SBoxLayers
{
	static constexpr JPH::ObjectLayer NON_MOVING = 0;
	static constexpr JPH::ObjectLayer MOVING = 1;
	static constexpr JPH::ObjectLayer NUM_LAYERS = 2;
}

namespace SBoxBroadPhase
{
	static constexpr JPH::BroadPhaseLayer NON_MOVING( 0 );
	static constexpr JPH::BroadPhaseLayer MOVING( 1 );
	static constexpr JPH::uint NUM_LAYERS = 2;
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
		return inLayer == SBoxLayers::MOVING ? SBoxBroadPhase::MOVING : SBoxBroadPhase::NON_MOVING;
	}

	const char *GetBroadPhaseLayerName( JPH::BroadPhaseLayer inLayer ) const override
	{
		return inLayer == SBoxBroadPhase::MOVING ? "MOVING" : "NON_MOVING";
	}
};

class SBoxObjectVsBroadPhaseLayerFilter final : public JPH::ObjectVsBroadPhaseLayerFilter
{
public:
	bool ShouldCollide( JPH::ObjectLayer inLayer, JPH::BroadPhaseLayer inBroadPhaseLayer ) const override
	{
		return inLayer == SBoxLayers::MOVING || inBroadPhaseLayer == SBoxBroadPhase::MOVING;
	}
};

class SBoxObjectLayerPairFilter final : public JPH::ObjectLayerPairFilter
{
public:
	bool ShouldCollide( JPH::ObjectLayer inLayer1, JPH::ObjectLayer inLayer2 ) const override
	{
		return inLayer1 == SBoxLayers::MOVING || inLayer2 == SBoxLayers::MOVING;
	}
};

struct JoltBodyState
{
	JPH::BodyID	id;
	CPropSandbox	*prop;
	Vector		centerOffset; // local bbox center, meters
	bool		valid;
	bool		frozen;
};

cvar_t sbox_physics = { "sbox_physics", "1", FCVAR_ARCHIVE };

static bool	s_bWorldReady = false;
static bool	s_bJoltReady = false;
static bool	s_bJoltTypes = false;
static int	s_iNextBodyId = 1;
static int	s_iBodyCount = 0;
static float	s_flLastStepMs = 0.0f;
static double	s_dAccumulator = 0.0;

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
static JPH::BodyID			s_FloorBody;
static JPH::BodyID			s_BrushBodies[PHYS_MAX_BRUSH_BODIES];
static int				s_iBrushBodyCount = 0;
static bool				s_bBrushScanned = false;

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

static Vector ToGold( JPH::Vec3Arg v )
{
	return Vector( v.GetX( ) * SBOX_METERS_TO_UNITS, v.GetY( ) * SBOX_METERS_TO_UNITS, v.GetZ( ) * SBOX_METERS_TO_UNITS );
}

static JPH::Quat GoldAnglesToQuat( const Vector &angles )
{
	const float d2r = 3.14159265f / 180.0f;
	JPH::Quat qy = JPH::Quat::sRotation( JPH::Vec3( 0, 0, 1 ), angles.y * d2r );
	JPH::Quat qp = JPH::Quat::sRotation( JPH::Vec3( 0, 1, 0 ), angles.x * d2r );
	JPH::Quat qr = JPH::Quat::sRotation( JPH::Vec3( 1, 0, 0 ), angles.z * d2r );
	return qy * qp * qr;
}

static Vector QuatToGoldAngles( const JPH::Quat &q )
{
	const float r2d = 180.0f / 3.14159265f;
	float x = q.GetX( ), y = q.GetY( ), z = q.GetZ( ), w = q.GetW( );

	float r00 = 1.0f - 2.0f * ( y * y + z * z );
	float r10 = 2.0f * ( x * y + z * w );
	float r20 = 2.0f * ( x * z - y * w );
	float r21 = 2.0f * ( y * z + x * w );
	float r22 = 1.0f - 2.0f * ( x * x + y * y );

	float sp = -r20;
	if( sp > 1.0f ) sp = 1.0f;
	if( sp < -1.0f ) sp = -1.0f;

	float pitch = asinf( sp );
	float yaw = atan2f( r10, r00 );
	float roll = atan2f( r21, r22 );

	return Vector( pitch * r2d, yaw * r2d, roll * r2d );
}

static void DestroyJoltBody( JoltBodyState *state )
{
	if( !state || !state->valid )
		return;

	if( s_pPhysics )
	{
		JPH::BodyInterface &bi = s_pPhysics->GetBodyInterface( );
		bi.RemoveBody( state->id );
		bi.DestroyBody( state->id );
	}

	state->valid = false;
	state->frozen = false;
	state->prop = NULL;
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

	s_pTemp = new JPH::TempAllocatorImpl( 16 * 1024 * 1024 );
	s_pJobs = new JPH::JobSystemThreadPool( JPH::cMaxPhysicsJobs, JPH::cMaxPhysicsBarriers, 2 );
	s_pPhysics = new JPH::PhysicsSystem( );
	s_pPhysics->Init( PHYS_MAX_BODIES, 0, 4096, 4096,
		s_BPLayer, s_ObjectVsBP, s_ObjectPair );
	s_pPhysics->SetGravity( JPH::Vec3( 0, 0, -9.81f ) );

	s_WorldBody = JPH::BodyID( );
	s_FloorBody = JPH::BodyID( );
	for( int i = 0; i < PHYS_MAX_BRUSH_BODIES; i++ )
		s_BrushBodies[i] = JPH::BodyID( );
	s_iBrushBodyCount = 0;
	s_bBrushScanned = false;
	s_bJoltReady = true;
	return true;
}

static void ShutdownJolt( void )
{
	if( !s_bJoltReady )
		return;

	for( int i = 0; i < PHYS_MAX_BODIES; i++ )
	{
		if( s_BodyUsed[i] )
			DestroyJoltBody( &s_JoltBodies[i] );
	}

	if( s_pPhysics )
	{
		JPH::BodyInterface &bi = s_pPhysics->GetBodyInterface( );
		if( !s_WorldBody.IsInvalid( ))
		{
			bi.RemoveBody( s_WorldBody );
			bi.DestroyBody( s_WorldBody );
		}
		if( !s_FloorBody.IsInvalid( ))
		{
			bi.RemoveBody( s_FloorBody );
			bi.DestroyBody( s_FloorBody );
		}
		for( int i = 0; i < s_iBrushBodyCount; i++ )
		{
			if( s_BrushBodies[i].IsInvalid( ))
				continue;
			bi.RemoveBody( s_BrushBodies[i] );
			bi.DestroyBody( s_BrushBodies[i] );
		}
	}

	delete s_pPhysics;
	delete s_pJobs;
	delete s_pTemp;
	s_pPhysics = NULL;
	s_pJobs = NULL;
	s_pTemp = NULL;
	s_WorldBody = JPH::BodyID( );
	s_FloorBody = JPH::BodyID( );
	for( int i = 0; i < PHYS_MAX_BRUSH_BODIES; i++ )
		s_BrushBodies[i] = JPH::BodyID( );
	s_iBrushBodyCount = 0;
	s_bBrushScanned = false;
	s_bJoltReady = false;
}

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
	int16_t	planenum;
	int16_t	side;
	int32_t	firstedge;
	int16_t	numedges;
	int16_t	texinfo;
	uint8_t	styles[4];
	int32_t	lightofs;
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

static bool BspLumpOk( const BspLump &lump, int fileLen )
{
	return lump.offset >= 0 && lump.length >= 0 &&
		lump.offset <= fileLen && lump.length <= fileLen - lump.offset;
}

static bool BuildBspTriangles( const uint8_t *data, int len, int modelIndex, JPH::TriangleList &triangles )
{
	if( !data || len < (int)sizeof( BspHeader ))
		return false;

	const BspHeader *hdr = (const BspHeader *)data;
	if( hdr->version != 30 )
		return false;

	const BspLump &lumpVertices = hdr->lumps[3];
	const BspLump &lumpFaces = hdr->lumps[7];
	const BspLump &lumpEdges = hdr->lumps[12];
	const BspLump &lumpSurfedges = hdr->lumps[13];
	const BspLump &lumpModels = hdr->lumps[14];

	if( !BspLumpOk( lumpVertices, len ) || !BspLumpOk( lumpFaces, len ) ||
	    !BspLumpOk( lumpEdges, len ) || !BspLumpOk( lumpSurfedges, len ) ||
	    !BspLumpOk( lumpModels, len ))
		return false;

	const BspVertex *verts = (const BspVertex *)( data + lumpVertices.offset );
	int vertCount = lumpVertices.length / (int)sizeof( BspVertex );
	const BspFace *faces = (const BspFace *)( data + lumpFaces.offset );
	int faceCount = lumpFaces.length / (int)sizeof( BspFace );
	const BspEdge *edges = (const BspEdge *)( data + lumpEdges.offset );
	int edgeCount = lumpEdges.length / (int)sizeof( BspEdge );
	const int32_t *surfedges = (const int32_t *)( data + lumpSurfedges.offset );
	int surfedgeCount = lumpSurfedges.length / (int)sizeof( int32_t );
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

	Phys_Print( "[phys] BSP model %d: %d faces, %d vertices, %d triangles incoming\n",
		modelIndex, numFaces, vertCount, (int)triangles.size( ));

	for( int f = 0; f < numFaces; f++ )
	{
		const BspFace *face = &faces[firstFace + f];
		if( face->numedges < 3 || face->firstedge < 0 )
			continue;

		for( int i = 1; i < face->numedges - 1; i++ )
		{
			int idx[3] = { 0, i, i + 1 };
			JPH::Vec3 v[3];

			for( int k = 0; k < 3; k++ )
			{
				int se = face->firstedge + idx[k];
				int e;
				int vi;

				if( se < 0 || se >= surfedgeCount )
					goto next_face;

				e = surfedges[se];
				if( e >= 0 )
				{
					if( e >= edgeCount )
						goto next_face;
					vi = edges[e].v[0];
				}
				else
				{
					if( -e >= edgeCount )
						goto next_face;
					vi = edges[-e].v[1];
				}

				if( vi < 0 || vi >= vertCount )
					goto next_face;

				v[k] = ToJolt( Vector( verts[vi].x, verts[vi].y, verts[vi].z ));
			}

			triangles.push_back( JPH::Triangle( v[0], v[2], v[1] ));
		}

next_face:
		continue;
	}

	return !triangles.empty( );
}

static bool AddWorldMeshFromBsp( void )
{
	const char *mapName = gpGlobals->mapname ? STRING( gpGlobals->mapname ) : NULL;
	char path[128];
	int len = 0;

	if( !mapName || !mapName[0] )
		return false;

	if( strstr( mapName, ".bsp" ))
		snprintf( path, sizeof( path ), "%s", mapName );
	else
		snprintf( path, sizeof( path ), "maps/%s.bsp", mapName );

	byte *data = (byte *)g_engfuncs.pfnLoadFileForMe( path, &len );
	if( !data )
	{
		Phys_Print( "[phys] could not load %s for collision\n", path );
		return false;
	}

	JPH::TriangleList triangles;
	bool ok = BuildBspTriangles( data, len, 0, triangles );
	g_engfuncs.pfnFreeFile( data );

	if( !ok )
		return false;

	JPH::MeshShapeSettings mesh( triangles );
	JPH::ShapeSettings::ShapeResult result = mesh.Create( );
	if( result.HasError( ))
	{
		Phys_Print( "[phys] BSP mesh error: %s\n", result.GetError( ).c_str( ));
		return false;
	}
	{
		JPH::AABox bounds = result.Get( )->GetLocalBounds( );
		Phys_Print( "[phys] BSP shape bounds: min=(%.1f %.1f %.1f) max=(%.1f %.1f %.1f)\n",
			bounds.mMin.GetX( ), bounds.mMin.GetY( ), bounds.mMin.GetZ( ),
			bounds.mMax.GetX( ), bounds.mMax.GetY( ), bounds.mMax.GetZ( ));
	}

	JPH::BodyCreationSettings body( result.Get( ).GetPtr( ), JPH::RVec3::sZero( ),
		JPH::Quat::sIdentity( ), JPH::EMotionType::Static, SBoxLayers::NON_MOVING );
	s_WorldBody = s_pPhysics->GetBodyInterface( ).CreateAndAddBody( body, JPH::EActivation::DontActivate );

	// Safety ground at the detected BSP ground level. This also covers maps
	// whose huge BSP face set makes Jolt's mesh tree unreliable.
	float floorZ = 1.0e30f;
	float minX = 1.0e30f, maxX = -1.0e30f, minY = 1.0e30f, maxY = -1.0e30f;
	for( const JPH::Triangle &tri : triangles )
	{
		JPH::Vec3 a( tri.mV[0].x, tri.mV[0].y, tri.mV[0].z );
		JPH::Vec3 b( tri.mV[1].x, tri.mV[1].y, tri.mV[1].z );
		JPH::Vec3 c( tri.mV[2].x, tri.mV[2].y, tri.mV[2].z );
		JPH::Vec3 n = ( b - a ).Cross( c - a );
		for( int k = 0; k < 3; k++ )
		{
			minX = Q_min( minX, tri.mV[k].x ); maxX = Q_max( maxX, tri.mV[k].x );
			minY = Q_min( minY, tri.mV[k].y ); maxY = Q_max( maxY, tri.mV[k].y );
		}
		if( n.GetZ( ) > 0.5f && tri.mV[0].z < floorZ )
			floorZ = tri.mV[0].z;
	}

	if( floorZ < 1.0e20f && maxX > minX && maxY > minY )
	{
		float halfZ = 16.0f * SBOX_UNITS_TO_METERS;
		JPH::BoxShapeSettings ground( JPH::Vec3(( maxX - minX ) * 0.5f + 1.0f,
			( maxY - minY ) * 0.5f + 1.0f, halfZ ), 0.0f );
		JPH::ShapeSettings::ShapeResult groundResult = ground.Create( );
		if( !groundResult.HasError( ))
		{
			JPH::BodyCreationSettings groundBody( groundResult.Get( ).GetPtr( ),
				JPH::RVec3(( minX + maxX ) * 0.5f, ( minY + maxY ) * 0.5f, floorZ - halfZ ),
				JPH::Quat::sIdentity( ), JPH::EMotionType::Static, SBoxLayers::NON_MOVING );
			s_FloorBody = s_pPhysics->GetBodyInterface( ).CreateAndAddBody( groundBody, JPH::EActivation::DontActivate );
			Phys_Print( "[phys] BSP safety ground z=%.2f m\n", floorZ );
		}
	}

	s_pPhysics->OptimizeBroadPhase( );
	Phys_Print( "[phys] BSP collision: %s, %d triangles\n", path, (int)triangles.size( ));

	return !s_WorldBody.IsInvalid( );
}

static bool AddWorldMesh( const SBoxWorldModel *model )
{
	JPH::TriangleList triangles;

	if( !model )
		return false;

	Phys_Print( "[phys] world model: surf=%d first=%d verts=%d edges=%d surfedges=%d edges16=%p edges32=%p\n",
		model->numsurfaces, model->firstmodelsurface, model->numvertexes, model->numedges,
		model->numsurfedges, (void *)model->edges16, (void *)model->edges32 );

	if( !model->surfaces || !model->surfedges || !model->vertexes ||
	    !model->edges16 || model->numedges <= 0 )
		return false;

	int surfCount = model->nummodelsurfaces > 0 ? model->nummodelsurfaces : model->numsurfaces;
	int firstSurf = model->firstmodelsurface;

	if( surfCount <= 0 || firstSurf < 0 || firstSurf + surfCount > model->numsurfaces )
		return false;

	for( int s = 0; s < surfCount; s++ )
	{
		const SBoxWorldSurface *surf = &model->surfaces[firstSurf + s];
		if( surf->numedges < 3 || surf->firstedge < 0 )
			continue;

		for( int i = 1; i < surf->numedges - 1; i++ )
		{
			int idx[3] = { 0, i, i + 1 };
			JPH::Vec3 v[3];

			for( int k = 0; k < 3; k++ )
			{
				int se = surf->firstedge + idx[k];
				int edge;
				int vertexIndex;

				if( se < 0 || se >= model->numsurfedges )
					goto next_surface;

				edge = model->surfedges[se];
				if( edge >= 0 )
				{
					if( edge >= model->numedges )
						goto next_surface;
					vertexIndex = model->edges16[edge].v[0];
				}
				else
				{
					if( -edge >= model->numedges )
						goto next_surface;
					vertexIndex = model->edges16[-edge].v[1];
				}

				if( vertexIndex < 0 || vertexIndex >= model->numvertexes )
					goto next_surface;

				v[k] = ToJolt( Vector( model->vertexes[vertexIndex].position[0],
					model->vertexes[vertexIndex].position[1],
					model->vertexes[vertexIndex].position[2] ));
			}

			triangles.push_back( JPH::Triangle( v[0], v[2], v[1] ));
		}

next_surface:
		continue;
	}

	if( triangles.empty( ))
		return false;

	JPH::MeshShapeSettings mesh( triangles );
	JPH::ShapeSettings::ShapeResult result = mesh.Create( );
	if( result.HasError( ))
	{
		Phys_Print( "[phys] world mesh error: %s\n", result.GetError( ).c_str( ));
		return false;
	}

	JPH::BodyCreationSettings body( result.Get( ).GetPtr( ), JPH::RVec3::sZero( ),
		JPH::Quat::sIdentity( ), JPH::EMotionType::Static, SBoxLayers::NON_MOVING );
	s_WorldBody = s_pPhysics->GetBodyInterface( ).CreateAndAddBody( body, JPH::EActivation::DontActivate );

	Phys_Print( "[phys] world mesh: %d surfaces, %d triangles\n", surfCount, (int)triangles.size( ));
	return !s_WorldBody.IsInvalid( );
}

static void AddFallbackFloor( void )
{
	JPH::BoxShapeSettings floor( JPH::Vec3( 2048.0f * SBOX_UNITS_TO_METERS,
		2048.0f * SBOX_UNITS_TO_METERS, 32.0f * SBOX_UNITS_TO_METERS ), 0.0f );
	JPH::ShapeSettings::ShapeResult result = floor.Create( );
	if( result.HasError( ))
		return;

	JPH::BodyCreationSettings body( result.Get( ).GetPtr( ),
		JPH::RVec3( 0, 0, -1024.0f * SBOX_UNITS_TO_METERS - 32.0f * SBOX_UNITS_TO_METERS ),
		JPH::Quat::sIdentity( ), JPH::EMotionType::Static, SBoxLayers::NON_MOVING );

	s_FloorBody = s_pPhysics->GetBodyInterface( ).CreateAndAddBody( body, JPH::EActivation::DontActivate );
	Phys_Print( "[phys] fallback floor at z=-1024 units\n" );
}

static void AddBrushEntityBodies( void )
{
	const char *mapName = gpGlobals->mapname ? STRING( gpGlobals->mapname ) : NULL;
	char path[128];
	int len = 0;

	if( !mapName || !mapName[0] )
		return;

	if( strstr( mapName, ".bsp" ))
		snprintf( path, sizeof( path ), "%s", mapName );
	else
		snprintf( path, sizeof( path ), "maps/%s.bsp", mapName );

	byte *data = (byte *)g_engfuncs.pfnLoadFileForMe( path, &len );
	if( !data )
		return;

	int added = 0;
	for( int i = 1; i < gpGlobals->maxEntities && added < PHYS_MAX_BRUSH_BODIES; i++ )
	{
		edict_t *pent = INDEXENT( i );
		const char *classname;
		const char *modelName;
		int modelIndex;
		JPH::TriangleList triangles;

		if( FNullEnt( pent ) || pent->free || FBitSet( pent->v.flags, FL_KILLME ))
			continue;
		if( pent->v.solid != SOLID_BSP || pent->v.modelindex <= 0 )
			continue;

		classname = pent->v.classname ? STRING( pent->v.classname ) : NULL;
		if( !classname || ( stricmp( classname, "func_wall" ) != 0 &&
		    stricmp( classname, "func_illusionary" ) != 0 ))
			continue;

		modelName = pent->v.model ? STRING( pent->v.model ) : NULL;
		if( !modelName || modelName[0] != '*' )
			continue;

		modelIndex = atoi( modelName + 1 );
		if( modelIndex <= 0 )
			continue;

		if( !BuildBspTriangles( data, len, modelIndex, triangles ))
			continue;

		JPH::MeshShapeSettings mesh( triangles );
		JPH::ShapeSettings::ShapeResult result = mesh.Create( );
		if( result.HasError( ))
			continue;

		JPH::BodyCreationSettings body( result.Get( ).GetPtr( ),
			JPH::RVec3( ToJolt( Vector( pent->v.origin ))), JPH::Quat::sIdentity( ),
			JPH::EMotionType::Static, SBoxLayers::NON_MOVING );
		JPH::BodyID id = s_pPhysics->GetBodyInterface( ).CreateAndAddBody( body, JPH::EActivation::DontActivate );

		if( !id.IsInvalid( ))
		{
			s_BrushBodies[s_iBrushBodyCount++] = id;
			added++;
			Phys_Print( "[phys] brush collision: %s model=%s, %d triangles\n",
				classname, modelName, (int)triangles.size( ));
		}
	}

	g_engfuncs.pfnFreeFile( data );
	if( added == 0 )
		Phys_Print( "[phys] brush entities: none found\n" );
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

void Phys_InitWorld( void )
{
	if( s_bWorldReady )
		Phys_ShutdownWorld( );

	memset( s_Bodies, 0, sizeof( s_Bodies ));
	for( int i = 0; i < PHYS_MAX_BODIES; i++ )
		s_JoltBodies[i] = JoltBodyState( );
	memset( s_BodyUsed, 0, sizeof( s_BodyUsed ));
	s_iNextBodyId = 1;
	s_iBodyCount = 0;
	s_flLastStepMs = 0.0f;
	s_dAccumulator = 0.0;
	s_bWorldReady = true;
	s_bBrushScanned = false;
	s_iBrushBodyCount = 0;
	for( int i = 0; i < PHYS_MAX_BRUSH_BODIES; i++ )
		s_BrushBodies[i] = JPH::BodyID( );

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

	void *pvModel = GET_MODEL_PTR( ENT( 0 ));
	// pfnGetModelPtr is a studio-model helper in Xash; brush world models
	// usually return null. Try it first, then read the BSP itself (maps/*.bsp).
	bool meshOk = false;

	if( pvModel )
	{
		const SBoxWorldModel *world = (const SBoxWorldModel *)pvModel;
		Phys_Print( "[phys] worldmodel ENT(0): numsurfaces=%d vertices=%d edges=%d\n",
			world->numsurfaces, world->numvertexes, world->numedges );
		meshOk = world->numsurfaces > 0 && AddWorldMesh( world );
	}
	else
	{
		Phys_Print( "[phys] worldmodel ENT(0) unavailable; parsing BSP file\n" );
	}

	if( !meshOk )
		meshOk = AddWorldMeshFromBsp( );
	if( !meshOk )
		AddFallbackFloor( );

	Phys_Print( "[phys] Jolt ready (units=%.3f m, gravity -9.81)\n", SBOX_UNITS_TO_METERS );
}

void Phys_ShutdownWorld( void )
{
	if( !s_bWorldReady )
		return;

	SBoxEvents_Unregister( &s_WorldEvents );

	if( s_bJoltReady )
		ShutdownJolt( );

	s_bWorldReady = false;
	s_iBodyCount = 0;
	s_flLastStepMs = 0.0f;
	s_dAccumulator = 0.0;
	memset( s_BodyUsed, 0, sizeof( s_BodyUsed ));
	for( int i = 0; i < PHYS_MAX_BODIES; i++ )
		s_JoltBodies[i] = JoltBodyState( );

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

	if( !s_bBrushScanned )
	{
		s_bBrushScanned = true;
		AddBrushEntityBodies( );
		s_pPhysics->OptimizeBroadPhase( );
	}

	double startMs = Phys_NowMs( );
	int steps = 0;

	s_dAccumulator += dt;
	while( s_dAccumulator >= PHYS_FIXED_DT && steps < PHYS_MAX_SUBSTEPS )
	{
		s_pPhysics->Update( PHYS_FIXED_DT, 1, s_pTemp, s_pJobs );
		s_dAccumulator -= PHYS_FIXED_DT;
		steps++;
	}

	// Do not let a long hitch turn into an unbounded catch-up loop.
	if( steps == PHYS_MAX_SUBSTEPS && s_dAccumulator > PHYS_FIXED_DT )
		s_dAccumulator = 0.0;

	if( steps > 0 )
	{
		JPH::BodyInterface &bi = s_pPhysics->GetBodyInterface( );

		for( int i = 0; i < PHYS_MAX_BODIES; i++ )
		{
			JoltBodyState *state = &s_JoltBodies[i];
			CPropSandbox *pProp = state->prop;

			if( !s_BodyUsed[i] || !state->valid || !pProp )
				continue;
			if( !pProp->pev || !pProp->edict( ) || FBitSet( pProp->pev->flags, FL_KILLME ))
				continue;

			JPH::RVec3 position = bi.GetPosition( state->id );
			JPH::Quat rotation = bi.GetRotation( state->id );
			JPH::Vec3 offset = rotation * JPH::Vec3( state->centerOffset.x, state->centerOffset.y, state->centerOffset.z );
			Vector origin = ToGold( JPH::Vec3( position.GetX( ) - offset.GetX( ),
				position.GetY( ) - offset.GetY( ), position.GetZ( ) - offset.GetZ( )));

			pProp->pev->origin = origin;
			pProp->pev->angles = QuatToGoldAngles( rotation );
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
		s_BodyUsed[i] = true;
		s_iBodyCount++;
		SBox_SetPropBody( pProp, body );

		if( !Phys_IsEnabled( ) || !s_bJoltReady )
			return body;

		Vector mins = pProp->pev->mins;
		Vector maxs = pProp->pev->maxs;

		// Phys_CreatePropBody runs after UTIL_SetSize, so these should be real.
		// If not, fall back to the model bbox and finally to a sane prop box.
		if(( maxs.x <= mins.x || maxs.y <= mins.y || maxs.z <= mins.z ) &&
		    ( pProp->m_vecMaxs.x > pProp->m_vecMins.x &&
		      pProp->m_vecMaxs.y > pProp->m_vecMins.y &&
		      pProp->m_vecMaxs.z > pProp->m_vecMins.z ))
		{
			Phys_Print( "[phys] prop pev bbox is empty; using model bbox\n" );
			mins = pProp->m_vecMins;
			maxs = pProp->m_vecMaxs;
		}
		if( maxs.x <= mins.x || maxs.y <= mins.y || maxs.z <= mins.z )
		{
			Phys_Print( "[phys] prop bbox missing; using 32x32x32 unit fallback\n" );
			mins = Vector( -16, -16, 0 );
			maxs = Vector( 16, 16, 32 );
		}

		Vector half = ( maxs - mins ) * ( 0.5f * SBOX_UNITS_TO_METERS );
		Vector center = ( maxs + mins ) * ( 0.5f * SBOX_UNITS_TO_METERS );
		if( half.x < 0.05f ) half.x = 0.05f;
		if( half.y < 0.05f ) half.y = 0.05f;
		if( half.z < 0.05f ) half.z = 0.05f;
		state->centerOffset = center;

		JPH::BoxShapeSettings box( JPH::Vec3( half.x, half.y, half.z ), 0.0f );
		JPH::ShapeSettings::ShapeResult boxResult = box.Create( );
		if( boxResult.HasError( ))
		{
			Phys_Print( "[phys] box shape error: %s\n", boxResult.GetError( ).c_str( ));
			return body;
		}

		JPH::Quat rotation = GoldAnglesToQuat( pProp->pev->angles );
		JPH::Vec3 position = ToJolt( pProp->pev->origin ) + rotation * JPH::Vec3(
			center.x, center.y, center.z );

		{
			static bool logged = false;
			if( !logged )
			{
				logged = true;
				Phys_Print( "[phys] prop bbox: mins=(%.1f %.1f %.1f) maxs=(%.1f %.1f %.1f) half=(%.2f %.2f %.2f) pos=(%.2f %.2f %.2f)\n",
					mins.x, mins.y, mins.z, maxs.x, maxs.y, maxs.z,
					half.x, half.y, half.z, position.GetX( ), position.GetY( ), position.GetZ( ));
			}
		}

		JPH::BodyCreationSettings settings( boxResult.Get( ).GetPtr( ), JPH::RVec3( position ), rotation,
			JPH::EMotionType::Dynamic, SBoxLayers::MOVING );
		settings.mAllowDynamicOrKinematic = true;
		settings.mAllowSleeping = true;
		settings.mFriction = 0.8f;
		settings.mRestitution = 0.1f;
		settings.mLinearDamping = 0.05f;
		settings.mAngularDamping = 0.8f;

		state->id = s_pPhysics->GetBodyInterface( ).CreateAndAddBody( settings, JPH::EActivation::Activate );
		state->valid = !state->id.IsInvalid( );
		if( !state->valid )
			Phys_Print( "[phys] failed to create body for %s\n", STRING( pProp->pev->classname ));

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
	bi.SetGravityFactor( state->id, held ? 0.0f : 1.0f );
	if( held && state->frozen )
	{
		bi.SetMotionType( state->id, JPH::EMotionType::Dynamic, JPH::EActivation::Activate );
		state->frozen = false;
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
	if( frozen )
	{
		bi.SetLinearVelocity( state->id, JPH::Vec3::sZero( ));
		bi.SetAngularVelocity( state->id, JPH::Vec3::sZero( ));
		bi.SetGravityFactor( state->id, 0.0f );
		bi.SetMotionType( state->id, JPH::EMotionType::Static, JPH::EActivation::DontActivate );
	}
	else
	{
		bi.SetMotionType( state->id, JPH::EMotionType::Dynamic, JPH::EActivation::Activate );
		bi.SetGravityFactor( state->id, 1.0f );
		bi.ActivateBody( state->id );
	}
	state->frozen = frozen;
}

bool Phys_MoveProp( CPropSandbox *pProp, const Vector &vecTarget, float flDeltaTime )
{
	if( !Phys_IsEnabled( ) || !s_bJoltReady || !pProp )
		return false;

	PhysBody *body = SBox_GetPropBody( pProp );
	JoltBodyState *state = body ? (JoltBodyState *)body->impl : NULL;
	if( !state || !state->valid )
		return false;

	JPH::BodyInterface &bi = s_pPhysics->GetBodyInterface( );
	JPH::Quat rotation = bi.GetRotation( state->id );
	JPH::Vec3 offset = rotation * JPH::Vec3( state->centerOffset.x, state->centerOffset.y, state->centerOffset.z );
	JPH::Vec3 target = ToJolt( vecTarget ) + offset;
	JPH::Vec3 delta = target - bi.GetPosition( state->id );

	float dt = flDeltaTime > 0.001f ? flDeltaTime : PHYS_FIXED_DT;
	JPH::Vec3 velocity = delta * ( 8.0f / dt );
	float speed = velocity.Length( );
	if( speed > 15.0f )
		velocity *= 15.0f / speed;

	bi.SetLinearVelocity( state->id, velocity );
	bi.ActivateBody( state->id );
	return true;
}

bool Phys_RotateProp( CPropSandbox *pProp, float flPitchDelta, float flYawDelta )
{
	if( !Phys_IsEnabled( ) || !s_bJoltReady || !pProp )
		return false;

	PhysBody *body = SBox_GetPropBody( pProp );
	JoltBodyState *state = body ? (JoltBodyState *)body->impl : NULL;
	if( !state || !state->valid )
		return false;

	const float d2r = 3.14159265f / 180.0f;
	JPH::BodyInterface &bi = s_pPhysics->GetBodyInterface( );
	bi.SetAngularVelocity( state->id, JPH::Vec3( 0.0f,
		flPitchDelta * d2r * 8.0f, flYawDelta * d2r * 8.0f ));
	bi.ActivateBody( state->id );
	return true;
}

int Phys_CreateWeld( CPropSandbox *pA, CPropSandbox *pB )
{
	if( !s_bWorldReady || !pA || !pB )
		return 0;

	// Stage 2: create a Jolt fixed constraint between the two bodies.
	return 0;
}

void Phys_BreakConstraints( CPropSandbox *pProp )
{
	if( !s_bWorldReady || !pProp )
		return;

	// Stage 2: iterate and remove every constraint attached to this body.
}

int Phys_GetBodyCount( void )
{
	return s_iBodyCount;
}

float Phys_GetLastStepMs( void )
{
	return s_flLastStepMs;
}
