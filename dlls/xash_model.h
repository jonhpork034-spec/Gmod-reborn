// Minimal ABI-compatible prefix of Xash3D's model_t / BSP structures.
//
// GoldSrc maps use the classic BSP30 layout, so world geometry is read through
// edges16. Only the fields needed for mesh extraction are declared; all other
// pointers stay opaque to avoid pulling engine headers into the game DLL.

#pragma once

#include <stdint.h>

struct SBoxWorldVertex
{
	float	position[3];
};

struct SBoxWorldSurface
{
	int	visframe;
	void	*plane;
	int	flags;
	int	firstedge;
	int	numedges;
};

struct SBoxWorldEdge16
{
	unsigned short	v[2];
	unsigned int	cachededgeoffset;
};

struct SBoxWorldModel
{
	char		name[64];
	int		needload;
	int		type;
	int		numframes;
	uint32_t	mempool;
	int		flags;

	float		mins[3];
	float		maxs[3];
	float		radius;

	int		firstmodelsurface;
	int		nummodelsurfaces;
	int		numsubmodels;
	void		*submodels;

	int		numplanes;
	void		*planes;

	int		numleafs;
	void		*leafs;

	int		numvertexes;
	SBoxWorldVertex	*vertexes;

	int		numedges;
	union
	{
		SBoxWorldEdge16	*edges16;
		void		*edges32;
	};

	int		numnodes;
	void		*nodes;

	int		numtexinfo;
	void		*texinfo;

	int		numsurfaces;
	SBoxWorldSurface *surfaces;

	int		numsurfedges;
	int		*surfedges;
};
