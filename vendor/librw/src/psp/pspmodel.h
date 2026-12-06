// librw PSP backend: the GE vertex layout of a model, and models stored
// ready for the GE ("native" models).
//
// Shared by the PSP pipelines (psppipe.cpp), which make a model's GE copy
// the first time it's drawn, and the converter (utils/pspconv/modelconv.cpp),
// which makes the same copy on the PC and stores it in the .dff instead of
// the PC arrays, like the Dreamcast port (dca3) does. Both use these
// functions, so the converted model is exactly what the PSP would have made.
//
// A native model in a .dff: the geometry has the NATIVE flag (no vertex,
// UV, colour, normal or triangle arrays; its bounding sphere stays), its
// mesh list has no indices, and its extension has an ID_NATIVEDATA chunk:
//
//   STRUCT chunk:
//     u32 platform (PLATFORM_PSP), u32 version (NATIVE_MODEL_VERSION)
//     u32 primType, vertexType, stride, numVertices, numIndices, numMeshes
//     i8 offUV, offColor, offNormal, offPos; u8 compactPos, compactUV, 0, 0
//     f32 posStep, posCenter.x/y/z, uvOffset[2], uvRange[2]
//     numMeshes x { u32 matIndex, minVert, numVertices, numIndices, indexOffset, vertexAlpha }
//     numIndices x u16 (then 0 or 2 bytes to a multiple of 4)
//     numVertices x stride bytes: the GE vertex buffer
//
// Skinned models (people) are stored as the batches the skin pipeline
// draws, version NATIVE_SKIN_VERSION, see NativeSkinHead below; their
// skin chunk then only keeps the bones (NativeSkin). Models with several
// morph targets stay PC models.
#ifndef RW_PSP_PSPMODEL_H
#define RW_PSP_PSPMODEL_H

#include <string.h>
#include <math.h>

#ifndef GU_TRIANGLES	// (pspgu.h, for the PC)
#define GU_TRIANGLES		(3)
#define GU_TRIANGLE_STRIP	(4)
#define GU_TEXTURE_16BIT	((2)<<0)
#define GU_TEXTURE_32BITF	((3)<<0)
#define GU_COLOR_8888		((7)<<2)
#define GU_NORMAL_8BIT		((1)<<5)
#define GU_NORMAL_16BIT		((2)<<5)
#define GU_VERTEX_16BIT		((2)<<7)
#define GU_VERTEX_32BITF	((3)<<7)
#define GU_VERTEX_BITS		((3)<<7)
#define GU_WEIGHT_8BIT		((1)<<9)
#define GU_WEIGHT_BITS		((3)<<9)
#define GU_INDEX_8BIT		((1)<<11)
#define GU_INDEX_16BIT		((2)<<11)
#define GU_INDEX_BITS		((3)<<11)
#define GU_WEIGHTS(n)		((((n)-1)&7)<<14)
#define GU_WEIGHTS_BITS		GU_WEIGHTS(8)
#define GU_TRANSFORM_3D		((0)<<23)
#endif

namespace rw {
namespace psp {

enum { NATIVE_MODEL_VERSION = 1, NATIVE_SKIN_VERSION = 2 };

struct VertLayout
{
	uint32 stride;
	int32 offWeights, offUV, offColor, offNormal, offPos;
	uint32 vtype;
	// compact formats (chooseCompact)
	bool compactPos, compactUV;
	float32 posStep;	// model units per step of a 16 bit position
	V3d posCenter;
	float32 uvOffset[2], uvRange[2];
	// normals: 16 bit instead of 8, and multiplied by normalScale (skinned
	// models with compact positions, see NativeSkinHead)
	bool normal16;
	float32 normalScale;
};

static inline uint32
alignUp(uint32 x, uint32 a)
{
	return (x + a-1) & ~(a-1);
}

//
// Compact vertex formats, from the Dreamcast port (dca3 stores positions
// as 16 bit values relative to each meshlet's centre and radius). The GE
// reads 16 bit positions and UVs itself, as fixed point fractions: a
// position q is q/32768, a UV q/32768 times the texture scale plus the
// texture offset. So nothing is decoded on the CPU:
//  - positions: q = (p - centre)/step; the world matrix gets the centre and
//    32768*step folded in (setAtomicWorldMatrix). Only for models without
//    normals: the scale in the matrix would scale the normals the lighting
//    uses too. That's the prelit world geometry, most of the map. Lit ones
//    get the ambient only (disableDiffuseLights), as on the PC where a
//    missing normal is zero and the directional lights add nothing. And only
//    up to POS_MAX_EXTENT from the centre (steps of 2 mm at most, about the
//    GE's own matrix precision there): neighbouring models quantize their
//    shared edges separately, bigger steps could open gaps at the seams.
//  - UVs, for models without normals: q = (uv - offset)/range*32767, kept to
//    0..32767 so they read the same whether the GE takes 16 bit UVs as
//    signed or unsigned; sceGuTexScale/Offset turn them back around the
//    draw (beginCompactUV). Only when the UVs span at most UV_MAX_RANGE:
//    the step is range/32767, 1/8 texel of a 256 texture at 16.
// A textured prelit vertex goes from 24 to 16 bytes (20 with only one of
// the two), an untextured one from 16 to 12. The CPU clipping and the cell grid decode positions with
// vertexPos. compact_vertices = 0 in psp_settings.txt turns it off.
//
enum { UV_MAX_RANGE = 16, POS_MAX_EXTENT = 64 };

static inline void
chooseCompact(VertLayout *l, Geometry *geo, int32 numWeights, bool allow)
{
	l->compactPos = l->compactUV = false;
	l->normal16 = false;
	l->normalScale = 1.0f;
	l->posStep = 1.0f;
	l->posCenter.x = l->posCenter.y = l->posCenter.z = 0.0f;
	l->uvOffset[0] = l->uvOffset[1] = 0.0f;
	l->uvRange[0] = l->uvRange[1] = 1.0f;
	if(!allow || numWeights || (geo->flags & Geometry::NORMALS) ||
	   geo->numMorphTargets != 1 || geo->numVertices <= 0)
		return;
	const V3d *v = geo->morphTargets[0].vertices;
	if(v == nil)
		return;
	V3d mn = v[0], mx = v[0];
	for(int32 i = 1; i < geo->numVertices; i++){
		if(v[i].x < mn.x) mn.x = v[i].x; if(v[i].x > mx.x) mx.x = v[i].x;
		if(v[i].y < mn.y) mn.y = v[i].y; if(v[i].y > mx.y) mx.y = v[i].y;
		if(v[i].z < mn.z) mn.z = v[i].z; if(v[i].z > mx.z) mx.z = v[i].z;
	}
	float32 ext = mx.x - mn.x;
	if(mx.y - mn.y > ext) ext = mx.y - mn.y;
	if(mx.z - mn.z > ext) ext = mx.z - mn.z;
	ext *= 0.5f;
	if(ext <= POS_MAX_EXTENT){	// (false for NaN)
		if(ext < 0.001f)
			ext = 0.001f;
		l->posCenter.x = (mn.x + mx.x)*0.5f;
		l->posCenter.y = (mn.y + mx.y)*0.5f;
		l->posCenter.z = (mn.z + mx.z)*0.5f;
		l->posStep = ext/32767.0f;
		l->compactPos = true;
	}

	if(geo->numTexCoordSets > 0 && geo->texCoords[0]){
		const TexCoords *tc = geo->texCoords[0];
		float32 u0 = tc[0].u, u1 = tc[0].u, v0 = tc[0].v, v1 = tc[0].v;
		for(int32 i = 1; i < geo->numVertices; i++){
			if(tc[i].u < u0) u0 = tc[i].u; if(tc[i].u > u1) u1 = tc[i].u;
			if(tc[i].v < v0) v0 = tc[i].v; if(tc[i].v > v1) v1 = tc[i].v;
		}
		if(u1 - u0 <= UV_MAX_RANGE && v1 - v0 <= UV_MAX_RANGE){
			l->compactUV = true;
			l->uvOffset[0] = u0;
			l->uvOffset[1] = v0;
			l->uvRange[0] = u1 - u0 > 0.0f ? u1 - u0 : 1.0f;
			l->uvRange[1] = v1 - v0 > 0.0f ? v1 - v0 : 1.0f;
		}
	}
}

// The GE works out the vertex size from the vertex type itself: every
// element aligned to the size of its components, the whole vertex to the
// biggest of those. The layout has to match that exactly.
static inline void
buildLayout(VertLayout *l, Geometry *geo, int32 numWeights)
{
	uint32 off = 0, biggest = 1;
	l->vtype = (l->compactPos ? GU_VERTEX_16BIT : GU_VERTEX_32BITF) | GU_TRANSFORM_3D;
	l->offWeights = l->offUV = l->offColor = l->offNormal = -1;
	if(numWeights){
		l->offWeights = off;
		off += numWeights;
		l->vtype |= GU_WEIGHTS(numWeights) | GU_WEIGHT_8BIT;
	}
	if(geo->numTexCoordSets > 0){
		uint32 sz = l->compactUV ? 2 : 4;
		off = alignUp(off, sz);
		l->offUV = off;
		off += 2*sz;
		if(sz > biggest) biggest = sz;
		l->vtype |= l->compactUV ? GU_TEXTURE_16BIT : GU_TEXTURE_32BITF;
	}
	if(geo->flags & Geometry::PRELIT){
		off = alignUp(off, 4);
		l->offColor = off;
		off += 4;
		biggest = 4;
		l->vtype |= GU_COLOR_8888;
	}
	if(geo->flags & Geometry::NORMALS){
		if(l->normal16){
			off = alignUp(off, 2);
			l->offNormal = off;
			off += 6;
			if(biggest < 2) biggest = 2;
			l->vtype |= GU_NORMAL_16BIT;
		}else{
			l->offNormal = off;
			off += 3;
			l->vtype |= GU_NORMAL_8BIT;
		}
	}
	uint32 psz = l->compactPos ? 2 : 4;
	off = alignUp(off, psz);
	l->offPos = off;
	off += 3*psz;
	if(psz > biggest) biggest = psz;
	l->stride = alignUp(off, biggest);
}

static inline void
makeLayout(VertLayout *l, Geometry *geo, int32 numWeights, bool allowCompact)
{
	chooseCompact(l, geo, numWeights, allowCompact);
	buildLayout(l, geo, numWeights);
}

static inline int16
packPos(float32 v, float32 centre, float32 step)
{
	float32 q = floorf((v - centre)/step + 0.5f);
	if(q > 32767.0f) q = 32767.0f;
	if(q < -32767.0f) q = -32767.0f;
	return (int16)q;
}

static inline uint16
packUV(float32 u, float32 offset, float32 range)
{
	float32 q = floorf((u - offset)/range*32767.0f + 0.5f);
	if(q > 32767.0f) q = 32767.0f;
	if(q < 0.0f) q = 0.0f;
	return (uint16)q;
}

static inline int8
packNormal(float f)
{
	int32 i = (int32)(f*127.0f);
	if(i > 127) i = 127;
	if(i < -127) i = -127;
	return (int8)i;
}

static inline int16
packNormal16(float f)
{
	int32 i = (int32)floorf(f*32767.0f + 0.5f);
	if(i > 32767) i = 32767;
	if(i < -32767) i = -32767;
	return (int16)i;
}

// one vertex in the layout (uv, col, nrm may be nil when the layout has none)
static inline void
encodeVertex(uint8 *dst, const VertLayout *l, const V3d *pos, const TexCoords *tc, const RGBA *c, const V3d *n)
{
	if(l->offUV >= 0){
		if(l->compactUV){
			uint16 *uv = (uint16*)(dst + l->offUV);
			uv[0] = packUV(tc->u, l->uvOffset[0], l->uvRange[0]);
			uv[1] = packUV(tc->v, l->uvOffset[1], l->uvRange[1]);
		}else{
			float *uv = (float*)(dst + l->offUV);
			uv[0] = tc->u;
			uv[1] = tc->v;
		}
	}
	if(l->offColor >= 0)
		*(uint32*)(dst + l->offColor) = c->red | c->green<<8 | c->blue<<16 | (uint32)c->alpha<<24;
	if(l->offNormal >= 0){
		float32 ns = l->normalScale;
		if(l->normal16){
			int16 *pn = (int16*)(dst + l->offNormal);
			pn[0] = packNormal16(n->x*ns);
			pn[1] = packNormal16(n->y*ns);
			pn[2] = packNormal16(n->z*ns);
		}else{
			int8 *pn = (int8*)(dst + l->offNormal);
			pn[0] = packNormal(n->x*ns);
			pn[1] = packNormal(n->y*ns);
			pn[2] = packNormal(n->z*ns);
		}
	}
	if(l->compactPos){
		int16 *p = (int16*)(dst + l->offPos);
		p[0] = packPos(pos->x, l->posCenter.x, l->posStep);
		p[1] = packPos(pos->y, l->posCenter.y, l->posStep);
		p[2] = packPos(pos->z, l->posCenter.z, l->posStep);
	}else{
		float *p = (float*)(dst + l->offPos);
		p[0] = pos->x;
		p[1] = pos->y;
		p[2] = pos->z;
	}
}

static inline void
writeVertex(uint8 *dst, VertLayout *l, Geometry *geo, int32 i)
{
	encodeVertex(dst, l, &geo->morphTargets[0].vertices[i],
		l->offUV >= 0 ? &geo->texCoords[0][i] : nil,
		l->offColor >= 0 ? &geo->colors[i] : nil,
		l->offNormal >= 0 ? &geo->morphTargets[0].normals[i] : nil);
}

// the fixed part of a native model (after platform and version)
struct NativeModelHead
{
	uint32 primType, vertexType, stride, numVertices, numIndices, numMeshes;
	int8 offUV, offColor, offNormal, offPos;
	uint8 compactPos, compactUV, pad[2];
	float32 posStep, posCenter[3], uvOffset[2], uvRange[2];
};
struct NativeModelMesh
{
	uint32 matIndex, minVert, numVertices, numIndices, indexOffset, vertexAlpha;
};

// size of the STRUCT's contents
static inline uint32
nativeModelSize(const NativeModelHead *h)
{
	return 8 + sizeof(NativeModelHead) + h->numMeshes*sizeof(NativeModelMesh) +
		alignUp(h->numIndices*2, 4) + h->numVertices*h->stride;
}

// is this head sane for a geometry with numMaterials materials (and the
// whole thing inside size bytes)?
static inline bool
nativeModelHeadValid(const NativeModelHead *h, int32 numMaterials, uint32 size)
{
	if(h->primType != GU_TRIANGLES && h->primType != GU_TRIANGLE_STRIP)
		return false;
	if(h->stride == 0 || h->stride > 64 || h->numVertices > 65536 || h->numMeshes > 1024 || h->numIndices > 1000000)
		return false;
	if(h->offPos < 0 || (uint32)h->offPos >= h->stride)
		return false;
	return nativeModelSize(h) <= size && numMaterials >= 0;
}

//
// Skinned models (version NATIVE_SKIN_VERSION): the batches of skinRenderCB
// (psppipe.cpp), made on the PC. Each batch is one draw of at most 8 bones
// and has its own vertex type: as many 8 bit weights as bone slots it uses
// (the PC has 4 float weights and 4 bone indices on every vertex), and 8
// bit indices when it has at most 256 vertices. Positions and UVs are 16
// bit when they fit: the bone matrices get the positions' centre and
// scale folded in (as the world matrix of other models), so the normals,
// which the bones scale as well, are stored divided by that scale (16 bit
// when the scale isn't 1). Vertices the PC model has twice (same position,
// UV, colour, normal and weights) are stored once. A batch's triangles are
// a strip where that's shorter than a list (fewer indices, and fewer
// vertices for the GE to skin).
//
//   STRUCT chunk:
//     u32 platform (PLATFORM_PSP), u32 version (NATIVE_SKIN_VERSION)
//     NativeSkinHead
//     numMeshes x NativeSkinMesh
//     numBatches x NativeSkinBatch
//     indexBytes bytes: the batches' indices (8 or 16 bit, each batch's
//       start a multiple of 2; the whole a multiple of 4)
//     vertexBytes bytes: the batches' vertices (each batch's start a
//       multiple of 4)
//
// and the skin chunk (ID_SKIN, instead of the PC weights and indices):
//   STRUCT chunk: u32 platform (PLATFORM_PSP), u8 numBones, numUsedBones,
//     maxWeights, 0, numUsedBones x u8 usedBones (then 0-3 bytes to a
//     multiple of 4), numBones x 64 bytes inverse bone matrices
//
struct NativeSkinHead
{
	uint32 numMeshes, numBatches, indexBytes, vertexBytes, numVertices;
	uint8 compactPos, compactUV, normal16, pad;
	float32 posStep, posCenter[3], uvOffset[2], uvRange[2];
};
struct NativeSkinMesh
{
	uint32 matIndex, firstBatch, numBatches, vertexAlpha;
};
struct NativeSkinBatch
{
	uint8 bones[8];	// hierarchy bone of each GE bone slot (0xFF: free)
	uint8 numBones;	// slots used (= weights per vertex)
	uint8 strip;	// 1: a triangle strip (joined with degenerate triangles), 0: a list
	uint8 pad[2];
	uint32 vertexType;	// GU vertex type, index format included
	uint32 vertexOffset;	// bytes into the vertices
	uint32 indexOffset;	// bytes into the indices
	uint32 numIndices;
};

static inline uint32
nativeSkinSize(const NativeSkinHead *h)
{
	return 8 + sizeof(NativeSkinHead) + h->numMeshes*sizeof(NativeSkinMesh) +
		h->numBatches*sizeof(NativeSkinBatch) + h->indexBytes + h->vertexBytes;
}

// the vertex size the GE works out from a skinned vertex type
static inline uint32
skinVertexSize(uint32 vt)
{
	uint32 off = 0, biggest = 1;
	uint32 nw = ((vt >> 14) & 7) + 1;
	off += nw;	// (8 bit weights)
	uint32 t = vt & 3;
	if(t){
		uint32 sz = t == 2 ? 2 : 4;
		off = alignUp(off, sz) + 2*sz;
		if(sz > biggest) biggest = sz;
	}
	if((vt >> 2 & 7) == 7){
		off = alignUp(off, 4) + 4;
		biggest = 4;
	}
	uint32 n = vt >> 5 & 3;
	if(n == 1)
		off += 3;
	else if(n == 2){
		off = alignUp(off, 2) + 6;
		if(biggest < 2) biggest = 2;
	}
	uint32 psz = (vt >> 7 & 3) == 2 ? 2 : 4;
	off = alignUp(off, psz) + 3*psz;
	if(psz > biggest) biggest = psz;
	return alignUp(off, biggest);
}

static inline bool
nativeSkinHeadValid(const NativeSkinHead *h, uint32 size)
{
	if(h->numMeshes == 0 || h->numMeshes > 1024 || h->numBatches > 65536 ||
	   h->indexBytes > 4000000 || h->vertexBytes > 8000000 || (h->indexBytes & 3) || (h->vertexBytes & 3))
		return false;
	return nativeSkinSize(h) <= size;
}

}
}

#endif
