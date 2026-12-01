// Studio-model geometry cache. See sandbox_model.h.
//
// GoldSrc stores the real rest-pose vertex array in the .mdl file. The header
// min/max fields are the movement hull and are often much smaller than the
// visual model (or zero for gibs), so collision must use the vertices when
// they are available.

#include "extdll.h"
#include "util.h"
#include "vector.h"
#include "sandbox_model.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <algorithm>
#include <vector>

#define SBOX_MODEL_CACHE_SIZE	256
#define SBOX_MODEL_MAX_COORD	100000.0f

// ABI-compatible prefix of the GoldSrc studio header (engine/studio.h).
struct SBoxStudioHeader
{
	int32_t	ident;
	int32_t	version;
	char	name[64];
	int32_t	length;
	float	eyeposition[3];
	float	min[3];
	float	max[3];
	float	bbmin[3];
	float	bbmax[3];
	int32_t	flags;
	int32_t	numbones;
	int32_t	boneindex;
	int32_t	numbonecontrollers;
	int32_t	bonecontrollerindex;
	int32_t	numhitboxes;
	int32_t	hitboxindex;
	int32_t	numseq;
	int32_t	seqindex;
	int32_t	numseqgroups;
	int32_t	seqgroupindex;
	int32_t	numtextures;
	int32_t	textureindex;
	int32_t	texturedataindex;
	int32_t	numskinref;
	int32_t	numskinfamilies;
	int32_t	skinindex;
	int32_t	numbodyparts;
	int32_t	bodypartindex;
	int32_t	numattachments;
	int32_t	attachmentindex;
	int32_t	soundtable;
	int32_t	soundindex;
	int32_t	soundgroups;
	int32_t	soundgroupindex;
	int32_t	numtransitions;
	int32_t	transitionindex;
};

struct SBoxStudioBodyPart
{
	char	name[64];
	int32_t	nummodels;
	int32_t	base;
	int32_t	modelindex;
};

struct SBoxStudioModel
{
	char	name[64];
	int32_t	type;
	float	boundingradius;
	int32_t	nummesh;
	int32_t	meshindex;
	int32_t	numverts;
	int32_t	vertinfoindex;
	int32_t	vertindex;
	int32_t	numnorms;
	int32_t	norminfoindex;
	int32_t	normindex;
	int32_t	blendvertinfoindex;
	int32_t	blendnorminfoindex;
};

// A bone's rest pose. value[0..2] is the local position, value[3..5] the
// local Euler rotation in radians (studio convention).
struct SBoxStudioBone
{
	char	name[32];
	int32_t	parent;
	int32_t	unused;
	int32_t	bonecontroller[6];
	float	value[6];
	float	scale[6];
};

struct SBoxBoneWeight
{
	uint8_t	weight[4];
	int8_t	bone[4];
};

struct SBoxStudioMesh
{
	int32_t	numtris;
	int32_t	triindex;
	int32_t	skinref;
	int32_t	numnorms;
	int32_t	unused;
};

struct SBoxStudioTriVert
{
	int16_t	vertindex;
	int16_t	normindex;
	int16_t	s;
	int16_t	t;
};

static_assert( sizeof( SBoxStudioHeader ) == 244, "studiohdr_t layout" );
static_assert( sizeof( SBoxStudioBodyPart ) == 76, "studiobodyparts_t layout" );
static_assert( sizeof( SBoxStudioModel ) == 112, "studiomodel_t layout" );
static_assert( sizeof( SBoxStudioBone ) == 112, "mstudiobone_t layout" );
static_assert( sizeof( SBoxBoneWeight ) == 8, "mstudioboneweight_t layout" );
static_assert( sizeof( SBoxStudioMesh ) == 20, "mstudiomesh_t layout" );
static_assert( sizeof( SBoxStudioTriVert ) == 8, "mstudiotrivert_t layout" );

struct SBoxModelCacheEntry
{
	char			name[64];
	int			body;
	SBoxModelGeometry	geometry;
	std::vector<Vector>	points;
	std::vector<std::vector<Vector>> meshes;
	std::vector<const Vector *> meshPointers;
	std::vector<int>	meshPointCounts;
	bool			used;
};

static SBoxModelCacheEntry s_Cache[SBOX_MODEL_CACHE_SIZE];
static int s_iCacheCount = 0;
static SBoxModelGeometry s_DefaultGeometry = {
	Vector( -16, -16, 0 ), Vector( 16, 16, 32 ), NULL, 0, NULL, NULL, 0, false
};

static bool SBox_ModelNameEqual( const char *a, const char *b )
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

static bool SBox_RangeOk( int offset, int count, int elementSize, int len )
{
	if( offset < 0 || count < 0 || elementSize <= 0 || offset > len )
		return false;

	return count <= ( len - offset ) / elementSize;
}

static bool SBox_HeaderBounds( const SBoxStudioHeader *hdr, Vector &mins, Vector &maxs )
{
	const float *mn = NULL;
	const float *mx = NULL;

	if( hdr->bbmin[0] < hdr->bbmax[0] && hdr->bbmin[1] < hdr->bbmax[1] &&
	    hdr->bbmin[2] < hdr->bbmax[2] )
	{
		mn = hdr->bbmin;
		mx = hdr->bbmax;
	}
	else if( hdr->min[0] < hdr->max[0] && hdr->min[1] < hdr->max[1] &&
		 hdr->min[2] < hdr->max[2] )
	{
		mn = hdr->min;
		mx = hdr->max;
	}
	else
	{
		return false;
	}

	mins = Vector( mn[0], mn[1], mn[2] );
	maxs = Vector( mx[0], mx[1], mx[2] );
	return true;
}

static void SBox_StudioQuat( const float *angles, float q[4] )
{
	// Matches engine AngleQuaternion(..., studio = true): angles are radians,
	// value[3] = pitch (X), value[4] = yaw (Y), value[5] = roll (Z).
	float sr = sinf( angles[0] * 0.5f );
	float cr = cosf( angles[0] * 0.5f );
	float sp = sinf( angles[1] * 0.5f );
	float cp = cosf( angles[1] * 0.5f );
	float sy = sinf( angles[2] * 0.5f );
	float cy = cosf( angles[2] * 0.5f );

	q[0] = sr * cp * cy - cr * sp * sy;
	q[1] = cr * sp * cy + sr * cp * sy;
	q[2] = cr * cp * sy - sr * sp * cy;
	q[3] = cr * cp * cy + sr * sp * sy;
}

static void SBox_QuatMatrix( const float q[4], float m[3][3] )
{
	float x = q[0], y = q[1], z = q[2], w = q[3];
	float xx = x * x, yy = y * y, zz = z * z;
	float xy = x * y, xz = x * z, yz = y * z;
	float wx = w * x, wy = w * y, wz = w * z;

	m[0][0] = 1.0f - 2.0f * ( yy + zz );
	m[0][1] = 2.0f * ( xy - wz );
	m[0][2] = 2.0f * ( xz + wy );
	m[1][0] = 2.0f * ( xy + wz );
	m[1][1] = 1.0f - 2.0f * ( xx + zz );
	m[1][2] = 2.0f * ( yz - wx );
	m[2][0] = 2.0f * ( xz - wy );
	m[2][1] = 2.0f * ( yz + wx );
	m[2][2] = 1.0f - 2.0f * ( xx + yy );
}

static void SBox_MatrixMultiply( const float a[3][3], const float b[3][3], float out[3][3] )
{
	float tmp[3][3];

	for( int i = 0; i < 3; i++ )
	{
		for( int j = 0; j < 3; j++ )
			tmp[i][j] = a[i][0] * b[0][j] + a[i][1] * b[1][j] + a[i][2] * b[2][j];
	}

	memcpy( out, tmp, sizeof( tmp ));
}

static void SBox_MatrixVector( const float m[3][3], const float *v, float *out )
{
	out[0] = m[0][0] * v[0] + m[0][1] * v[1] + m[0][2] * v[2];
	out[1] = m[1][0] * v[0] + m[1][1] * v[1] + m[1][2] * v[2];
	out[2] = m[2][0] * v[0] + m[2][1] * v[1] + m[2][2] * v[2];
}

static void SBox_ParseGeometry( const byte *data, int len, int body,
	SBoxModelGeometry &geometry, std::vector<Vector> &points,
	std::vector<std::vector<Vector>> &meshes,
	std::vector<const Vector *> &meshPointers,
	std::vector<int> &meshPointCounts )
{
	geometry = s_DefaultGeometry;
	geometry.points = NULL;
	geometry.pointCount = 0;
	geometry.meshPoints = NULL;
	geometry.meshPointCounts = NULL;
	geometry.meshCount = 0;

	if( !data || len < (int)sizeof( SBoxStudioHeader ) || memcmp( data, "IDST", 4 ) != 0 )
		return;

	const SBoxStudioHeader *hdr = (const SBoxStudioHeader *)data;
	if( hdr->version != 10 )
		return;

	Vector headerMins, headerMaxs;
	bool haveHeaderBounds = SBox_HeaderBounds( hdr, headerMins, headerMaxs );

	points.clear( );
	meshes.clear( );
	meshPointers.clear( );
	meshPointCounts.clear( );

	float boneRot[128][3][3];
	float bonePos[128][3];
	int boneCount = 0;
	bool haveBones = false;

	if( hdr->numbones > 0 && hdr->numbones <= 128 &&
	    SBox_RangeOk( hdr->boneindex, hdr->numbones, sizeof( SBoxStudioBone ), len ))
	{
		const SBoxStudioBone *bones = (const SBoxStudioBone *)( data + hdr->boneindex );

		boneCount = hdr->numbones;

		for( int b = 0; b < boneCount; b++ )
		{
			float q[4];
			float local[3][3];
			int parent = bones[b].parent;

			SBox_StudioQuat( &bones[b].value[3], q );
			SBox_QuatMatrix( q, local );

			if( parent >= 0 && parent < b && parent < boneCount )
			{
				float translated[3];

				SBox_MatrixMultiply( boneRot[parent], local, boneRot[b] );
				SBox_MatrixVector( boneRot[parent], bones[b].value, translated );

				for( int k = 0; k < 3; k++ )
					bonePos[b][k] = bonePos[parent][k] + translated[k];
			}
			else
			{
				memcpy( boneRot[b], local, sizeof( local ));
				for( int k = 0; k < 3; k++ )
					bonePos[b][k] = bones[b].value[k];
			}
		}

		haveBones = true;
	}

	if( hdr->numbodyparts > 0 &&
	    SBox_RangeOk( hdr->bodypartindex, hdr->numbodyparts, sizeof( SBoxStudioBodyPart ), len ))
	{
		const SBoxStudioBodyPart *parts = (const SBoxStudioBodyPart *)( data + hdr->bodypartindex );

		for( int bp = 0; bp < hdr->numbodyparts; bp++ )
		{
			const SBoxStudioBodyPart &part = parts[bp];
			int modelCount;
			int modelIndex;

			if( part.nummodels <= 0 || part.modelindex < 0 )
				continue;
			if( !SBox_RangeOk( part.modelindex, part.nummodels, sizeof( SBoxStudioModel ), len ))
				continue;

			const SBoxStudioModel *models = (const SBoxStudioModel *)( data + part.modelindex );

			// Same selection rule as the renderer:
			// index = (entity body / bodypart base) % nummodels.
			modelCount = part.nummodels;
			modelIndex = 0;
			if( modelCount > 1 )
			{
				int base = part.base > 0 ? part.base : 1;
				modelIndex = ( body / base ) % modelCount;
				if( modelIndex < 0 )
					modelIndex += modelCount;
			}
			if( modelIndex < 0 || modelIndex >= modelCount )
				modelIndex = 0;

			const SBoxStudioModel &model = models[modelIndex];

			if( model.numverts <= 0 || model.vertindex < 0 )
				continue;
			if( !SBox_RangeOk( model.vertindex, model.numverts, 3 * (int)sizeof( float ), len ))
				continue;

			const float *verts = (const float *)( data + model.vertindex );
			bool haveVertexBones = haveBones &&
				SBox_RangeOk( model.vertinfoindex, model.numverts, 1, len );
			bool haveBlend = haveBones &&
				SBox_RangeOk( model.blendvertinfoindex, model.numverts, sizeof( SBoxBoneWeight ), len );
			std::vector<Vector> modelVerts;

			modelVerts.reserve( (size_t)model.numverts );

			for( int v = 0; v < model.numverts; v++ )
			{
				float x = verts[v * 3 + 0];
				float y = verts[v * 3 + 1];
				float z = verts[v * 3 + 2];

				if( !( x == x ) || !( y == y ) || !( z == z ))
					continue;
				if( fabsf( x ) > SBOX_MODEL_MAX_COORD ||
				    fabsf( y ) > SBOX_MODEL_MAX_COORD ||
				    fabsf( z ) > SBOX_MODEL_MAX_COORD )
					continue;

				if( haveBones )
				{
					float local[3] = { x, y, z };
					float rotated[3];
					bool transformed = false;

					// Skinned models: blend up to four bone influences.
					if( haveBlend )
					{
						const SBoxBoneWeight *weights =
							(const SBoxBoneWeight *)( data + model.blendvertinfoindex );
						float sum = 0.0f;
						float tx = 0.0f, ty = 0.0f, tz = 0.0f;

						for( int k = 0; k < 4; k++ )
						{
							int weight = weights[v].weight[k];
							int bone = weights[v].bone[k];

							if( weight <= 0 || bone < 0 || bone >= boneCount )
								continue;

							SBox_MatrixVector( boneRot[bone], local, rotated );
							tx += ( rotated[0] + bonePos[bone][0] ) * (float)weight;
							ty += ( rotated[1] + bonePos[bone][1] ) * (float)weight;
							tz += ( rotated[2] + bonePos[bone][2] ) * (float)weight;
							sum += (float)weight;
						}

						if( sum > 0.0f )
						{
							x = tx / sum;
							y = ty / sum;
							z = tz / sum;
							transformed = true;
						}
					}

					if( !transformed )
					{
						int bone = 0;

						if( haveVertexBones )
							bone = (int)((const uint8_t *)data)[model.vertinfoindex + v];
						if( bone < 0 || bone >= boneCount )
							bone = 0;

						SBox_MatrixVector( boneRot[bone], local, rotated );
						x = rotated[0] + bonePos[bone][0];
						y = rotated[1] + bonePos[bone][1];
						z = rotated[2] + bonePos[bone][2];
					}
				}

				if( !( x == x ) || !( y == y ) || !( z == z ))
					continue;
				if( fabsf( x ) > SBOX_MODEL_MAX_COORD ||
				    fabsf( y ) > SBOX_MODEL_MAX_COORD ||
				    fabsf( z ) > SBOX_MODEL_MAX_COORD )
					continue;

				modelVerts.push_back( Vector( x, y, z ));
			}

			if( modelVerts.empty( ))
				continue;

			// Split into per-mesh convex pieces when the model has meshes.
			// This preserves concavities between parts instead of filling
			// them with one giant hull.
			bool builtMesh = false;

			if( model.nummesh > 0 && model.meshindex >= 0 &&
			    SBox_RangeOk( model.meshindex, model.nummesh, sizeof( SBoxStudioMesh ), len ))
			{
				const SBoxStudioMesh *meshList = (const SBoxStudioMesh *)( data + model.meshindex );

				for( int m = 0; m < model.nummesh; m++ )
				{
					const SBoxStudioMesh &mesh = meshList[m];
					std::vector<int> indices;
					std::vector<Vector> meshVerts;

					if( mesh.numtris <= 0 || mesh.triindex < 0 )
						continue;
					if( !SBox_RangeOk( mesh.triindex, mesh.numtris * 3, sizeof( SBoxStudioTriVert ), len ))
						continue;

					const SBoxStudioTriVert *tris =
						(const SBoxStudioTriVert *)( data + mesh.triindex );

					indices.reserve( (size_t)mesh.numtris * 3 );

					for( int t = 0; t < mesh.numtris; t++ )
					{
						for( int k = 0; k < 3; k++ )
						{
							int index = tris[t * 3 + k].vertindex;
							if( index >= 0 && index < (int)modelVerts.size( ))
								indices.push_back( index );
						}
					}

					if( indices.empty( ))
						continue;

					std::sort( indices.begin( ), indices.end( ));
					indices.erase( std::unique( indices.begin( ), indices.end( )), indices.end( ));

					meshVerts.reserve( indices.size( ));
					for( size_t i = 0; i < indices.size( ); i++ )
						meshVerts.push_back( modelVerts[(size_t)indices[i]] );

					if( meshVerts.size( ) >= 4 )
					{
						meshes.push_back( std::move( meshVerts ));
						builtMesh = true;
					}
				}
			}

			if( !builtMesh )
				meshes.push_back( std::move( modelVerts ));
		}
	}

	for( size_t m = 0; m < meshes.size( ); m++ )
	{
		const std::vector<Vector> &mesh = meshes[m];

		points.insert( points.end( ), mesh.begin( ), mesh.end( ));
	}

	if( !meshes.empty( ))
	{
		meshPointers.reserve( meshes.size( ));
		meshPointCounts.reserve( meshes.size( ));

		for( size_t m = 0; m < meshes.size( ); m++ )
		{
			meshPointers.push_back( meshes[m].empty( ) ? NULL : meshes[m].data( ));
			meshPointCounts.push_back( (int)meshes[m].size( ));
		}

		geometry.meshPoints = meshPointers.data( );
		geometry.meshPointCounts = meshPointCounts.data( );
		geometry.meshCount = (int)meshes.size( );
	}

	if( !points.empty( ))
	{
		Vector mn = points[0];
		Vector mx = points[0];

		for( size_t i = 1; i < points.size( ); i++ )
		{
			const Vector &p = points[i];

			if( p.x < mn.x ) mn.x = p.x;
			if( p.y < mn.y ) mn.y = p.y;
			if( p.z < mn.z ) mn.z = p.z;
			if( p.x > mx.x ) mx.x = p.x;
			if( p.y > mx.y ) mx.y = p.y;
			if( p.z > mx.z ) mx.z = p.z;
		}

		geometry.mins = mn;
		geometry.maxs = mx;
		geometry.valid = true;
	}
	else if( haveHeaderBounds )
	{
		geometry.mins = headerMins;
		geometry.maxs = headerMaxs;
		geometry.valid = true;
	}

	geometry.points = points.empty( ) ? NULL : points.data( );
	geometry.pointCount = (int)points.size( );
}

const SBoxModelGeometry *SBox_GetModelGeometry( const char *modelName, int body )
{
	if( !modelName || !modelName[0] )
		return &s_DefaultGeometry;

	for( int i = 0; i < s_iCacheCount; i++ )
	{
		if( s_Cache[i].used && s_Cache[i].body == body &&
		    SBox_ModelNameEqual( s_Cache[i].name, modelName ))
			return &s_Cache[i].geometry;
	}

	if( s_iCacheCount >= SBOX_MODEL_CACHE_SIZE )
	{
		static bool logged = false;

		if( !logged )
		{
			logged = true;
			ALERT( at_console, "[phys] model geometry cache full (%d), using defaults\n",
				SBOX_MODEL_CACHE_SIZE );
		}
		return &s_DefaultGeometry;
	}

	SBoxModelCacheEntry &entry = s_Cache[s_iCacheCount++];
	int len = 0;
	byte *data;

	entry.used = true;
	entry.body = body;
	snprintf( entry.name, sizeof( entry.name ), "%s", modelName );

	data = (byte *)g_engfuncs.pfnLoadFileForMe( modelName, &len );
	if( data )
	{
		SBox_ParseGeometry( data, len, body, entry.geometry, entry.points,
			entry.meshes, entry.meshPointers, entry.meshPointCounts );
		g_engfuncs.pfnFreeFile( data );
	}
	else
	{
		entry.geometry = s_DefaultGeometry;
	}

	return &entry.geometry;
}

void SBox_ClearModelGeometryCache( void )
{
	for( int i = 0; i < s_iCacheCount; i++ )
	{
		s_Cache[i].points.clear( );
		s_Cache[i].meshes.clear( );
		s_Cache[i].meshPointers.clear( );
		s_Cache[i].meshPointCounts.clear( );
		s_Cache[i].geometry.points = NULL;
		s_Cache[i].geometry.pointCount = 0;
		s_Cache[i].geometry.meshPoints = NULL;
		s_Cache[i].geometry.meshPointCounts = NULL;
		s_Cache[i].geometry.meshCount = 0;
		s_Cache[i].geometry.valid = false;
		s_Cache[i].used = false;
		s_Cache[i].body = 0;
		s_Cache[i].name[0] = 0;
	}

	s_iCacheCount = 0;
}
