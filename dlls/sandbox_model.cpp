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
#include <vector>

#define SBOX_MODEL_CACHE_SIZE	192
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
	int32_t	numgroups;
	int32_t	groupindex;
};

static_assert( sizeof( SBoxStudioHeader ) == 244, "studiohdr_t layout" );
static_assert( sizeof( SBoxStudioBodyPart ) == 76, "studiobodyparts_t layout" );
static_assert( sizeof( SBoxStudioModel ) == 112, "studiomodel_t layout" );

struct SBoxModelCacheEntry
{
	char			name[64];
	SBoxModelGeometry	geometry;
	std::vector<Vector>	points;
	bool			used;
};

static SBoxModelCacheEntry s_Cache[SBOX_MODEL_CACHE_SIZE];
static int s_iCacheCount = 0;
static SBoxModelGeometry s_DefaultGeometry = {
	Vector( -16, -16, 0 ), Vector( 16, 16, 32 ), NULL, 0, false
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

static void SBox_ParseGeometry( const byte *data, int len, SBoxModelGeometry &geometry,
	std::vector<Vector> &points )
{
	geometry = s_DefaultGeometry;
	geometry.points = NULL;
	geometry.pointCount = 0;

	if( !data || len < (int)sizeof( SBoxStudioHeader ) || memcmp( data, "IDST", 4 ) != 0 )
		return;

	const SBoxStudioHeader *hdr = (const SBoxStudioHeader *)data;
	if( hdr->version != 10 )
		return;

	Vector headerMins, headerMaxs;
	bool haveHeaderBounds = SBox_HeaderBounds( hdr, headerMins, headerMaxs );

	points.clear( );

	if( hdr->numbodyparts > 0 &&
	    SBox_RangeOk( hdr->bodypartindex, hdr->numbodyparts, sizeof( SBoxStudioBodyPart ), len ))
	{
		const SBoxStudioBodyPart *parts = (const SBoxStudioBodyPart *)( data + hdr->bodypartindex );

		for( int bp = 0; bp < hdr->numbodyparts; bp++ )
		{
			const SBoxStudioBodyPart &part = parts[bp];

			if( part.nummodels <= 0 || part.modelindex < 0 )
				continue;
			if( !SBox_RangeOk( part.modelindex, part.nummodels, sizeof( SBoxStudioModel ), len ))
				continue;

			const SBoxStudioModel *models = (const SBoxStudioModel *)( data + part.modelindex );

			for( int m = 0; m < part.nummodels; m++ )
			{
				const SBoxStudioModel &model = models[m];

				if( model.numverts <= 0 || model.vertindex < 0 )
					continue;
				if( !SBox_RangeOk( model.vertindex, model.numverts, 3 * (int)sizeof( float ), len ))
					continue;

				const float *verts = (const float *)( data + model.vertindex );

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

					points.push_back( Vector( x, y, z ));
				}
			}
		}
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

const SBoxModelGeometry *SBox_GetModelGeometry( const char *modelName )
{
	if( !modelName || !modelName[0] )
		return &s_DefaultGeometry;

	for( int i = 0; i < s_iCacheCount; i++ )
	{
		if( s_Cache[i].used && SBox_ModelNameEqual( s_Cache[i].name, modelName ))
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
	snprintf( entry.name, sizeof( entry.name ), "%s", modelName );

	data = (byte *)g_engfuncs.pfnLoadFileForMe( modelName, &len );
	if( data )
	{
		SBox_ParseGeometry( data, len, entry.geometry, entry.points );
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
		s_Cache[i].geometry.points = NULL;
		s_Cache[i].geometry.pointCount = 0;
		s_Cache[i].geometry.valid = false;
		s_Cache[i].used = false;
		s_Cache[i].name[0] = 0;
	}

	s_iCacheCount = 0;
}
