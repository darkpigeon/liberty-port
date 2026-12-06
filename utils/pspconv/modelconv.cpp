// See modelconv.h. The file is rewritten chunk by chunk, so chunks of
// plugins this program doesn't know (the game's, Rockstar's) stay as they
// are; only the geometries change. A geometry is read with librw (to get
// exactly what the PSP would get), its GE copy made with the PSP's own
// layout code (pspmodel.h), and written as:
//   GEOMETRY
//     STRUCT     the same flags + NATIVE, counts, bounding spheres; no arrays
//     MATLIST    as it was
//     EXTENSION  the mesh list without indices, the other chunks as they
//                were (but the night colours, which the port doesn't use),
//                and NATIVEDATA with the GE copy
#include "modelconv.h"

#include <string.h>
#include <math.h>
#include <map>
#include <algorithm>
#include <stdexcept>

#include <rw.h>
#include "src/psp/pspmodel.h"

using namespace rw;

namespace modelconv {

namespace {

typedef std::vector<uint8_t> Bytes;

enum {
	CH_STRUCT = 0x01, CH_STRING = 0x02, CH_EXTENSION = 0x03, CH_FRAMELIST = 0x0E,
	CH_GEOMETRY = 0x0F, CH_CLUMP = 0x10, CH_ATOMIC = 0x14, CH_GEOMETRYLIST = 0x1A,
	CH_MATLIST = 0x08, CH_SKIN = 0x116, CH_MESH = 0x50E, CH_NATIVEDATA = 0x510,
	CH_NIGHTCOLOURS = 0x253F2F9,	// Rockstar's extra vertex colours (night), not used by the port
};

struct Chunk {
	uint32_t type, size, libid;
	const uint8_t *data;	// contents
};

struct Bad : std::runtime_error { explicit Bad(const char *w) : std::runtime_error(w) {} };

uint32_t rd32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
void put32(Bytes &b, uint32_t v) { uint8_t t[4]; memcpy(t, &v, 4); b.insert(b.end(), t, t+4); }
void putBytes(Bytes &b, const void *p, size_t n) { b.insert(b.end(), (const uint8_t*)p, (const uint8_t*)p + n); }
void putHeader(Bytes &b, uint32_t type, uint32_t size, uint32_t libid) { put32(b, type); put32(b, size); put32(b, libid); }
void putChunk(Bytes &b, const Chunk &c) { putHeader(b, c.type, c.size, c.libid); putBytes(b, c.data, c.size); }

// the chunks inside data[0..size)
std::vector<Chunk>
children(const uint8_t *data, size_t size, bool allowTail = false)
{
	std::vector<Chunk> out;
	size_t p = 0;
	while(p + 12 <= size){
		Chunk c{ rd32(data+p), rd32(data+p+4), rd32(data+p+8), data+p+12 };
		if(c.type == 0 && c.size == 0 && allowTail)
			break;	// (the zeros after the file in gta3.img)
		if(c.size > size - p - 12)
			throw Bad("a chunk goes past the end of the file");
		out.push_back(c);
		p += 12 + c.size;
	}
	if(p != size && !allowTail)
		throw Bad("odd bytes after the chunks");
	return out;
}

uint32_t
unpackVersion(uint32_t libid)
{
	return libraryIDUnpackVersion(libid);
}

// the native data for one geometry (nil reason: made); keep: why not
const char*
makeNative(Geometry *geo, Bytes &payload)
{
	if(geo->numMorphTargets != 1) return "several morph targets";
	if(geo->numVertices <= 0 || geo->meshHeader == nil || geo->meshHeader->numMeshes == 0) return "empty";
	if(geo->morphTargets[0].vertices == nil) return "no vertices";
	if((geo->flags & Geometry::NORMALS) && geo->morphTargets[0].normals == nil) return "normals missing";
	if((geo->flags & Geometry::PRELIT) && geo->colors == nil) return "colours missing";
	if(geo->numTexCoordSets > 0 && geo->texCoords[0] == nil) return "UVs missing";
	if(geo->numVertices > 65535) return "too many vertices";
	MeshHeader *mh = geo->meshHeader;
	if(mh->totalIndices == 0) return "no triangles";

	psp::VertLayout l;
	psp::makeLayout(&l, geo, 0, true);

	psp::NativeModelHead h;
	memset(&h, 0, sizeof(h));
	h.primType = mh->flags == MeshHeader::TRISTRIP ? GU_TRIANGLE_STRIP : GU_TRIANGLES;
	h.vertexType = l.vtype | GU_INDEX_16BIT;
	h.stride = l.stride;
	h.numVertices = geo->numVertices;
	h.numIndices = mh->totalIndices;
	h.numMeshes = mh->numMeshes;
	h.offUV = (int8)l.offUV;
	h.offColor = (int8)l.offColor;
	h.offNormal = (int8)l.offNormal;
	h.offPos = (int8)l.offPos;
	h.compactPos = l.compactPos;
	h.compactUV = l.compactUV;
	h.posStep = l.posStep;
	h.posCenter[0] = l.posCenter.x;
	h.posCenter[1] = l.posCenter.y;
	h.posCenter[2] = l.posCenter.z;
	h.uvOffset[0] = l.uvOffset[0];
	h.uvOffset[1] = l.uvOffset[1];
	h.uvRange[0] = l.uvRange[0];
	h.uvRange[1] = l.uvRange[1];

	payload.clear();
	put32(payload, PLATFORM_PSP);
	put32(payload, psp::NATIVE_MODEL_VERSION);
	putBytes(payload, &h, sizeof(h));

	// meshes (as the PSP's instanceMesh and defaultInstanceCB do it)
	Mesh *mesh = mh->getMeshes();
	uint32 offset = 0, counted = 0;
	for(uint32 i = 0; i < mh->numMeshes; i++, mesh++){
		psp::NativeModelMesh m;
		int32 mat = geo->matList.findIndex(mesh->material);
		if(mat < 0) return "a mesh without its material";
		m.matIndex = mat;
		int32 nv;
		findMinVertAndNumVertices(mesh->indices, mesh->numIndices, &m.minVert, &nv);
		m.numVertices = nv;
		m.numIndices = mesh->numIndices;
		m.indexOffset = offset;
		m.vertexAlpha = 0;
		if(geo->flags & Geometry::PRELIT)
			for(int32 j = 0; j < nv; j++)
				if(geo->colors[m.minVert + j].alpha != 0xFF){
					m.vertexAlpha = 1;
					break;
				}
		for(uint32 k = 0; k < mesh->numIndices; k++)
			if(mesh->indices[k] >= (uint32)geo->numVertices) return "an index past the vertices";
		offset += mesh->numIndices;
		counted += mesh->numIndices;
		putBytes(payload, &m, sizeof(m));
	}
	if(counted != mh->totalIndices) return "index count doesn't add up";
	mesh = mh->getMeshes();
	for(uint32 i = 0; i < mh->numMeshes; i++, mesh++)
		putBytes(payload, mesh->indices, mesh->numIndices*2);
	if(payload.size() & 3)
		payload.resize(payload.size() + 2, 0);

	size_t at = payload.size();
	payload.resize(at + (size_t)geo->numVertices*l.stride, 0);
	for(int32 i = 0; i < geo->numVertices; i++)
		psp::writeVertex(&payload[at + (size_t)i*l.stride], &l, geo, i);
	if(payload.size() != psp::nativeModelSize(&h)) return "size mismatch";
	return nullptr;
}

// ---- skinned models ----

// the PC skin chunk (librw's readSkin, without the plugin)
struct PcSkin {
	int numBones = 0, numUsedBones = 0, maxWeights = 0;
	std::vector<uint8_t> used, idx;	// idx: 4 per vertex
	std::vector<float> w;	// 4 per vertex
	std::vector<float> inv;	// 16 per bone
};

bool
readPcSkin(const Chunk &c, int32 numVertices, PcSkin &sk)
{
	const uint8_t *p = c.data, *end = c.data + c.size;
	if(c.size < 4) return false;
	sk.numBones = p[0];
	sk.numUsedBones = p[1];
	sk.maxWeights = p[2];
	bool oldFormat = p[1] == 0;
	p += 4;
	size_t need = (oldFormat ? 0 : sk.numUsedBones) + (size_t)numVertices*20 + (size_t)sk.numBones*(oldFormat ? 68 : 64);
	if((size_t)(end - p) < need) return false;
	if(!oldFormat){
		sk.used.assign(p, p + sk.numUsedBones);
		p += sk.numUsedBones;
	}
	sk.idx.assign(p, p + (size_t)numVertices*4);
	p += (size_t)numVertices*4;
	sk.w.resize((size_t)numVertices*4);
	memcpy(sk.w.data(), p, (size_t)numVertices*16);
	p += (size_t)numVertices*16;
	sk.inv.resize((size_t)sk.numBones*16);
	for(int i = 0; i < sk.numBones; i++){
		if(oldFormat) p += 4;	// (0xdeaddead)
		memcpy(&sk.inv[i*16], p, 64);
		p += 64;
	}
	if(oldFormat)
		sk.numUsedBones = 0;
	for(int v = 0; v < numVertices; v++)
		for(int k = 0; k < 4; k++)
			if(sk.w[v*4+k] > 0.0f && sk.idx[v*4+k] >= sk.numBones)
				return false;
	return true;
}

// A triangle list (local indices) as one strip joined with degenerate
// triangles, each triangle drawn with the same winding: greedy, starting
// each strip at a triangle with the fewest free neighbours and trying it in
// its three rotations.
std::vector<uint8_t>
stripify(const std::vector<uint8_t> &list)
{
	int32 nt = list.size()/3;
	std::map<uint32, std::vector<int32>> edges;
	auto key = [](uint32 a, uint32 b) { return a < b ? a<<8 | b : b<<8 | a; };
	for(int32 t = 0; t < nt; t++)
		for(int32 k = 0; k < 3; k++)
			edges[key(list[t*3+k], list[t*3+(k+1)%3])].push_back(t);
	std::vector<char> used(nt, 0);
	std::vector<int32> stamp(nt, -1);
	int32 pass = 0;
	auto freeNeighbours = [&](int32 t) {
		int32 n = 0;
		for(int32 k = 0; k < 3; k++)
			for(int32 o : edges[key(list[t*3+k], list[t*3+(k+1)%3])])
				if(o != t && !used[o]) n++;
		return n;
	};
	// triangle t drawn as (a, b, x)?
	auto sameWinding = [&](int32 t, uint8_t a, uint8_t b, uint8_t x) {
		for(int32 r = 0; r < 3; r++)
			if(list[t*3+r] == a && list[t*3+(r+1)%3] == b && list[t*3+(r+2)%3] == x)
				return true;
		return false;
	};
	std::vector<uint8_t> out, s, bestS;
	std::vector<int32> tris, bestTris;
	for(;;){
		int32 start = -1, fewest = 99;
		for(int32 t = 0; t < nt; t++)
			if(!used[t]){
				int32 n = freeNeighbours(t);
				if(n < fewest){ fewest = n; start = t; }
			}
		if(start < 0)
			break;
		bestS.clear();
		for(int32 r = 0; r < 3; r++){
			pass++;
			s.assign({ list[start*3+r], list[start*3+(r+1)%3], list[start*3+(r+2)%3] });
			tris.assign({ start });
			stamp[start] = pass;
			for(;;){
				size_t n = s.size();
				uint8_t a = s[n-2], b = s[n-1];
				int32 next = -1;
				uint8_t nx = 0;
				for(int32 o : edges[key(a, b)]){
					if(used[o] || stamp[o] == pass) continue;
					uint8_t x = list[o*3] ^ list[o*3+1] ^ list[o*3+2] ^ a ^ b;	// (the third corner)
					bool ok = (n-2) % 2 == 0 ? sameWinding(o, a, b, x) : sameWinding(o, b, a, x);
					if(ok){ next = o; nx = x; break; }
				}
				if(next < 0) break;
				s.push_back(nx);
				tris.push_back(next);
				stamp[next] = pass;
			}
			if(s.size() > bestS.size()){
				bestS = s;
				bestTris = tris;
			}
		}
		for(int32 t : bestTris)
			used[t] = 1;
		if(!out.empty()){
			out.push_back(out.back());
			out.push_back(bestS[0]);
			if(out.size() & 1)
				out.push_back(bestS[0]);
		}
		out.insert(out.end(), bestS.begin(), bestS.end());
	}
	return out;
}

struct SkinBatchOut {
	uint8 bones[8];
	uint32 numBones = 0;
	std::vector<int32> verts;	// the model's (merged) vertices, in the order of the batch
	std::vector<uint8_t> idx;	// local, 8 bit
};

// The skin pipeline's batches (psppipe.cpp, skinBuild), made here with
// merged vertices and at most 256 vertices a batch (8 bit indices).
const char*
makeNativeSkinned(Geometry *geo, PcSkin &sk, Bytes &payload, Bytes &skinChunk, uint32 libid)
{
	if(geo->numMorphTargets != 1) return "several morph targets";
	if(geo->numVertices <= 0 || geo->meshHeader == nil || geo->meshHeader->numMeshes == 0) return "empty";
	V3d *pos = geo->morphTargets[0].vertices;
	V3d *nrm = geo->morphTargets[0].normals;
	if(pos == nil) return "no vertices";
	bool normals = (geo->flags & Geometry::NORMALS) != 0;
	bool prelit = (geo->flags & Geometry::PRELIT) != 0;
	bool textured = geo->numTexCoordSets > 0;
	if(normals && nrm == nil) return "normals missing";
	if(prelit && geo->colors == nil) return "colours missing";
	if(textured && geo->texCoords[0] == nil) return "UVs missing";
	if(geo->numVertices > 65535) return "too many vertices";
	int32 nv = geo->numVertices;
	MeshHeader *mh = geo->meshHeader;

	// the weights add up to 1 (the game does that at load, ClumpModelInfo)
	for(int32 v = 0; v < nv; v++){
		float *w = &sk.w[v*4];
		float sum = w[0] + w[1] + w[2] + w[3];
		if(sum > 0.0f)
			for(int k = 0; k < 4; k++) w[k] /= sum;
	}

	// vertices the PC model has twice: one of them (as dca3)
	std::vector<int32> canon(nv);
	{
		std::map<std::string, int32> seen;
		for(int32 v = 0; v < nv; v++){
			std::string key((const char*)&pos[v], 12);
			if(normals) key.append((const char*)&nrm[v], 12);
			if(textured) key.append((const char*)&geo->texCoords[0][v], 8);
			if(prelit) key.append((const char*)&geo->colors[v], 4);
			key.append((const char*)&sk.idx[v*4], 4);
			key.append((const char*)&sk.w[v*4], 16);
			auto it = seen.find(key);
			if(it == seen.end()){
				seen[key] = v;
				canon[v] = v;
			}else
				canon[v] = it->second;
		}
	}

	// compact positions: centre and a power of two scale s (16 bit steps of
	// s/32768); the bones get it folded in, so the normals are stored
	// divided by s, which needs s >= 1 (16 bit normals when s > 1)
	psp::VertLayout base;
	psp::chooseCompact(&base, geo, 0, false);	// (all off)
	{
		V3d mn = pos[0], mx = pos[0];
		for(int32 i = 1; i < nv; i++){
			if(pos[i].x < mn.x) mn.x = pos[i].x; if(pos[i].x > mx.x) mx.x = pos[i].x;
			if(pos[i].y < mn.y) mn.y = pos[i].y; if(pos[i].y > mx.y) mx.y = pos[i].y;
			if(pos[i].z < mn.z) mn.z = pos[i].z; if(pos[i].z > mx.z) mx.z = pos[i].z;
		}
		float32 ext = mx.x - mn.x;
		if(mx.y - mn.y > ext) ext = mx.y - mn.y;
		if(mx.z - mn.z > ext) ext = mx.z - mn.z;
		ext *= 0.5f;
		if(ext <= psp::POS_MAX_EXTENT){
			float32 sc = normals ? 1.0f : 1.0f/1024.0f;
			while(sc < ext*1.0001f) sc *= 2.0f;
			base.compactPos = true;
			base.posCenter.x = (mn.x + mx.x)*0.5f;
			base.posCenter.y = (mn.y + mx.y)*0.5f;
			base.posCenter.z = (mn.z + mx.z)*0.5f;
			base.posStep = sc/32768.0f;
			if(normals && sc > 1.0f){
				base.normal16 = true;
				base.normalScale = 1.0f/sc;
			}
		}
		if(textured){
			const TexCoords *tc = geo->texCoords[0];
			float32 u0 = tc[0].u, u1 = tc[0].u, v0 = tc[0].v, v1 = tc[0].v;
			for(int32 i = 1; i < nv; i++){
				if(tc[i].u < u0) u0 = tc[i].u; if(tc[i].u > u1) u1 = tc[i].u;
				if(tc[i].v < v0) v0 = tc[i].v; if(tc[i].v > v1) v1 = tc[i].v;
			}
			if(u1 - u0 <= psp::UV_MAX_RANGE && v1 - v0 <= psp::UV_MAX_RANGE){
				base.compactUV = true;
				base.uvOffset[0] = u0;
				base.uvOffset[1] = v0;
				base.uvRange[0] = u1 - u0 > 0.0f ? u1 - u0 : 1.0f;
				base.uvRange[1] = v1 - v0 > 0.0f ? v1 - v0 : 1.0f;
			}
		}
	}

	auto vertexBones = [&](int32 v, uint8 *bones) {
		int32 n = 0;
		for(int32 k = 0; k < 4; k++)
			if(sk.w[v*4+k] > 0.0f){
				uint8 b = sk.idx[v*4+k];
				int32 j;
				for(j = 0; j < n; j++)
					if(bones[j] == b) break;
				if(j == n) bones[n++] = b;
			}
		return n;
	};

	// The batches. A vertex carries one weight for each bone slot its batch
	// uses, so batches of fewer bones make smaller vertices but more
	// batches (more vertices on two batches, more draws): the triangles of
	// a mesh are sorted by the bones they need (their order within a mesh
	// doesn't matter to the depth buffer), then cut into batches of at
	// most maxBones bones (more for a triangle that needs more), for each
	// maxBones from 1 to 8; the smallest wins, a draw counted as 128 bytes.
	// Bones keep the slot they had in the batch before where they can (as
	// skinBuild), so fewer are uploaded.
	struct Tri { int32 v[3]; uint8 tb[8]; int32 ntb; };
	std::vector<std::vector<Tri>> meshTris(mh->numMeshes);
	std::vector<psp::NativeSkinMesh> meshes(mh->numMeshes);
	bool strip = mh->flags == MeshHeader::TRISTRIP;
	Mesh *mesh = mh->getMeshes();
	for(uint32 mi = 0; mi < mh->numMeshes; mi++){
		Mesh *ms = &mesh[mi];
		int32 mat = geo->matList.findIndex(ms->material);
		if(mat < 0) return "a mesh without its material";
		psp::NativeSkinMesh &m = meshes[mi];
		m.matIndex = mat;
		m.vertexAlpha = 0;
		for(uint32 i = 0; i+2 < ms->numIndices; i += strip ? 1 : 3){
			uint32 ia = ms->indices[i], ib = ms->indices[i+1], ic = ms->indices[i+2];
			if(ia >= (uint32)nv || ib >= (uint32)nv || ic >= (uint32)nv) return "an index past the vertices";
			Tri t;
			if(strip){
				if(ia == ib || ib == ic || ia == ic)
					continue;
				if(i & 1){ t.v[0] = ib; t.v[1] = ia; t.v[2] = ic; }
				else{ t.v[0] = ia; t.v[1] = ib; t.v[2] = ic; }
			}else{
				t.v[0] = ia; t.v[1] = ib; t.v[2] = ic;
			}
			uint8 tb[12];
			int32 ntb = 0;
			for(int k = 0; k < 3; k++)
				t.v[k] = canon[t.v[k]];
			if(t.v[0] == t.v[1] || t.v[1] == t.v[2] || t.v[0] == t.v[2])
				continue;	// (nothing to draw)
			for(int k = 0; k < 3; k++){
				if(prelit && geo->colors[t.v[k]].alpha != 0xFF)
					m.vertexAlpha = 1;
				uint8 vb[4];
				int32 nvb = vertexBones(t.v[k], vb);
				for(int32 j = 0; j < nvb; j++){
					int32 q;
					for(q = 0; q < ntb; q++)
						if(tb[q] == vb[j]) break;
					if(q == ntb) tb[ntb++] = vb[j];
				}
			}
			if(ntb > 8) ntb = 8;	// (pathological: extra influences dropped)
			std::sort(tb, tb + ntb);
			memcpy(t.tb, tb, 8);
			t.ntb = ntb;
			meshTris[mi].push_back(t);
		}
		std::stable_sort(meshTris[mi].begin(), meshTris[mi].end(), [](const Tri &a, const Tri &b) {
			return std::lexicographical_compare(a.tb, a.tb + a.ntb, b.tb, b.tb + b.ntb);
		});
	}

	std::vector<int32> remap(nv, -1);
	auto build = [&](int32 maxBones, std::vector<SkinBatchOut> &batches, std::vector<psp::NativeSkinMesh> &outMeshes) {
		batches.clear();
		outMeshes = meshes;
		uint8 prevBones[8];
		memset(prevBones, 0xFF, 8);
		for(uint32 mi = 0; mi < mh->numMeshes; mi++){
			psp::NativeSkinMesh &m = outMeshes[mi];
			m.firstBatch = batches.size();
			m.numBatches = 0;
			int32 b = -1, batchUsed = 0, lim = 0;
			for(const Tri &t : meshTris[mi]){
				bool fits = false;
				if(b >= 0){
					SkinBatchOut &B = batches[b];
					int32 need = 0;
					for(int32 j = 0; j < t.ntb; j++){
						int32 q;
						for(q = 0; q < lim; q++)
							if(B.bones[q] == t.tb[j]) break;
						if(q == lim) need++;
					}
					int32 newVerts = 0;
					for(int32 k = 0; k < 3; k++)
						if(remap[t.v[k]] < 0 &&
						   (k == 0 || t.v[k] != t.v[0]) && (k < 2 || t.v[k] != t.v[1]))
							newVerts++;
					fits = batchUsed + need <= lim && B.verts.size() + newVerts <= 256;
				}
				if(!fits){
					if(b >= 0)
						memcpy(prevBones, batches[b].bones, 8);
					batches.emplace_back();
					b = batches.size() - 1;
					memset(batches[b].bones, 0xFF, 8);
					m.numBatches++;
					batchUsed = 0;
					lim = t.ntb > maxBones ? t.ntb : maxBones;
					std::fill(remap.begin(), remap.end(), -1);
				}
				SkinBatchOut &B = batches[b];
				for(int32 j = 0; j < t.ntb; j++){
					int32 q;
					for(q = 0; q < lim; q++)
						if(B.bones[q] == t.tb[j]) break;
					if(q < lim || batchUsed >= lim)
						continue;
					int32 slot = -1;
					for(int32 r = 0; r < lim; r++)
						if(prevBones[r] == t.tb[j] && B.bones[r] == 0xFF){ slot = r; break; }
					if(slot < 0)
						for(int32 r = 0; r < lim; r++)
							if(B.bones[r] == 0xFF && prevBones[r] == 0xFF){ slot = r; break; }
					if(slot < 0)
						for(int32 r = 0; r < lim; r++){
							if(B.bones[r] != 0xFF) continue;
							bool wanted = false;
							for(int32 u = 0; u < t.ntb; u++)
								if(prevBones[r] == t.tb[u]) wanted = true;
							if(!wanted){ slot = r; break; }
						}
					if(slot < 0)
						for(int32 r = 0; r < lim; r++)
							if(B.bones[r] == 0xFF){ slot = r; break; }
					B.bones[slot] = t.tb[j];
					batchUsed++;
					if((uint32)slot + 1 > B.numBones)
						B.numBones = slot + 1;
				}
				for(int32 k = 0; k < 3; k++){
					int32 v = t.v[k];
					if(remap[v] < 0){
						remap[v] = B.verts.size();
						B.verts.push_back(v);
					}
					B.idx.push_back((uint8_t)remap[v]);
				}
			}
			if(b >= 0)
				memcpy(prevBones, batches[b].bones, 8);
		}
	};
	auto cost = [&](const std::vector<SkinBatchOut> &batches) {
		uint32 c = 0;
		for(const SkinBatchOut &B : batches){
			psp::VertLayout l = base;
			psp::buildLayout(&l, geo, B.numBones ? B.numBones : 1);
			c += B.verts.size()*l.stride + B.idx.size() + sizeof(psp::NativeSkinBatch) + 128;
		}
		return c;
	};
	std::vector<SkinBatchOut> batches, tryBatches;
	std::vector<psp::NativeSkinMesh> tryMeshes;
	uint32 best = ~0u;
	for(int32 maxBones = 1; maxBones <= 8; maxBones++){
		build(maxBones, tryBatches, tryMeshes);
		uint32 c = cost(tryBatches);
		if(c < best){
			best = c;
			batches.swap(tryBatches);
			meshes.swap(tryMeshes);
		}
	}
	if(batches.empty()) return "no triangles";

	// the buffers
	Bytes idxBuf, vtxBuf;
	std::vector<psp::NativeSkinBatch> nbs(batches.size());
	uint32 totalVerts = 0;
	for(size_t bi = 0; bi < batches.size(); bi++){
		SkinBatchOut &b = batches[bi];
		psp::NativeSkinBatch &nb = nbs[bi];
		memcpy(nb.bones, b.bones, 8);
		if(b.numBones == 0){	// (no influences at all: one slot, bone 0)
			b.numBones = 1;
			nb.bones[0] = b.bones[0] = 0;
		}
		nb.numBones = b.numBones;
		psp::VertLayout l = base;
		psp::buildLayout(&l, geo, b.numBones);
		nb.vertexType = l.vtype | GU_INDEX_8BIT;
		if(psp::skinVertexSize(nb.vertexType) != l.stride) return "vertex size mismatch";
		std::vector<uint8_t> strip = stripify(b.idx);
		nb.strip = strip.size() < b.idx.size();
		const std::vector<uint8_t> &ind = nb.strip ? strip : b.idx;
		nb.indexOffset = idxBuf.size();
		nb.numIndices = ind.size();
		putBytes(idxBuf, ind.data(), ind.size());
		if(idxBuf.size() & 1) idxBuf.push_back(0);
		while(vtxBuf.size() & 3) vtxBuf.push_back(0);
		nb.vertexOffset = vtxBuf.size();
		size_t at = vtxBuf.size();
		vtxBuf.resize(at + b.verts.size()*l.stride, 0);
		for(size_t i = 0; i < b.verts.size(); i++){
			int32 v = b.verts[i];
			uint8 *dst = &vtxBuf[at + i*l.stride];
			psp::encodeVertex(dst, &l, &pos[v], textured ? &geo->texCoords[0][v] : nil,
				prelit ? &geo->colors[v] : nil, normals ? &nrm[v] : nil);
			// weights into the batch's slots, 0x80 = 1.0 (as skinBuild)
			float wsum = 0.0f;
			float w8[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };
			for(int32 q = 0; q < 4; q++){
				float w = sk.w[v*4+q];
				if(w <= 0.0f) continue;
				uint8 bone = sk.idx[v*4+q];
				for(uint32 s = 0; s < b.numBones; s++)
					if(b.bones[s] == bone){
						w8[s] += w;
						wsum += w;
						break;
					}
			}
			if(wsum <= 0.0f){
				int32 q0 = 0;
				while(q0 < 7 && b.bones[q0] == 0xFF) q0++;
				w8[q0] = 1.0f; wsum = 1.0f;
			}
			int32 total = 0;
			for(uint32 q = 0; q < b.numBones; q++){
				int32 iw = (int32)(w8[q]/wsum*128.0f + 0.5f);
				dst[l.offWeights+q] = iw;
				total += iw;
			}
			if(total != 128){
				uint32 best = 0;
				for(uint32 q = 1; q < b.numBones; q++)
					if(dst[l.offWeights+q] > dst[l.offWeights+best]) best = q;
				dst[l.offWeights+best] += 128 - total;
			}
		}
		totalVerts += b.verts.size();
	}
	while(idxBuf.size() & 3) idxBuf.push_back(0);
	while(vtxBuf.size() & 3) vtxBuf.push_back(0);

	psp::NativeSkinHead h;
	memset(&h, 0, sizeof(h));
	h.numMeshes = mh->numMeshes;
	h.numBatches = batches.size();
	h.indexBytes = idxBuf.size();
	h.vertexBytes = vtxBuf.size();
	h.numVertices = totalVerts;
	h.compactPos = base.compactPos;
	h.compactUV = base.compactUV;
	h.normal16 = base.normal16;
	h.posStep = base.posStep;
	h.posCenter[0] = base.posCenter.x;
	h.posCenter[1] = base.posCenter.y;
	h.posCenter[2] = base.posCenter.z;
	h.uvOffset[0] = base.uvOffset[0];
	h.uvOffset[1] = base.uvOffset[1];
	h.uvRange[0] = base.uvRange[0];
	h.uvRange[1] = base.uvRange[1];

	payload.clear();
	put32(payload, PLATFORM_PSP);
	put32(payload, psp::NATIVE_SKIN_VERSION);
	putBytes(payload, &h, sizeof(h));
	putBytes(payload, meshes.data(), meshes.size()*sizeof(psp::NativeSkinMesh));
	putBytes(payload, nbs.data(), nbs.size()*sizeof(psp::NativeSkinBatch));
	putBytes(payload, idxBuf.data(), idxBuf.size());
	putBytes(payload, vtxBuf.data(), vtxBuf.size());
	if(payload.size() != psp::nativeSkinSize(&h)) return "size mismatch";

	// the skin chunk: the bones only
	Bytes body;
	put32(body, PLATFORM_PSP);
	body.push_back((uint8_t)sk.numBones);
	body.push_back((uint8_t)sk.numUsedBones);
	body.push_back((uint8_t)sk.maxWeights);
	body.push_back(0);
	putBytes(body, sk.used.data(), sk.used.size());
	while(body.size() & 3) body.push_back(0);
	putBytes(body, sk.inv.data(), sk.inv.size()*4);
	skinChunk.clear();
	putHeader(skinChunk, CH_SKIN, (uint32_t)(12 + body.size()), libid);
	putHeader(skinChunk, CH_STRUCT, (uint32_t)body.size(), libid);
	putBytes(skinChunk, body.data(), body.size());
	return nullptr;
}

// one GEOMETRY chunk's contents -> the new chunk (header included)
void
convertGeometry(const Chunk &g, Bytes &out, Stats &st)
{
	st.geometries++;
	std::vector<Chunk> parts = children(g.data, g.size);
	const Chunk *str = nullptr, *mat = nullptr, *ext = nullptr;
	for(auto &c : parts){
		if(c.type == CH_STRUCT && !str) str = &c;
		else if(c.type == CH_MATLIST && !mat) mat = &c;
		else if(c.type == CH_EXTENSION && !ext) ext = &c;
	}
	auto keep = [&](bool skinned) {
		if(skinned) st.skinned++; else st.otherKept++;
		putChunk(out, g);
	};
	if(str == nullptr || mat == nullptr || ext == nullptr || str->size < 16){
		keep(false);
		return;
	}
	std::vector<Chunk> exts = children(ext->data, ext->size);
	const Chunk *skinCh = nullptr;
	for(auto &c : exts){
		if(c.type == CH_SKIN && !skinCh) skinCh = &c;
		if(c.type == CH_NATIVEDATA){ keep(skinCh != nullptr); return; }	// (converted already)
	}
	uint32_t flags = rd32(str->data);
	if(flags & Geometry::NATIVE){ keep(skinCh != nullptr); return; }

	// read it with librw, as the PSP does
	StreamMemory ms;
	ms.open((uint8*)g.data, g.size);
	Geometry *geo = Geometry::streamRead(&ms);
	ms.close();
	if(geo == nil){ keep(skinCh != nullptr); return; }
	Bytes payload, skinChunk;
	const char *why;
	if(skinCh){
		PcSkin sk;
		why = readPcSkin(*skinCh, geo->numVertices, sk) ?
			makeNativeSkinned(geo, sk, payload, skinChunk, skinCh->libid) : "unreadable skin";
	}else
		why = makeNative(geo, payload);
	int32 numMorph = geo->numMorphTargets;
	if(why){
		geo->destroy();
		keep(skinCh != nullptr);
		return;
	}

	// STRUCT: flags + NATIVE, counts, surface properties (old files), spheres
	uint32_t version = unpackVersion(str->libid);
	size_t fixed = 16 + (version < 0x34000 ? 12 : 0);
	Bytes s;
	putBytes(s, str->data, fixed);
	uint32_t nflags = flags | Geometry::NATIVE;
	memcpy(&s[0], &nflags, 4);
	for(int32 i = 0; i < numMorph; i++){
		Sphere sp = geo->morphTargets[i].boundingSphere;
		putBytes(s, &sp, 16);
		put32(s, 0);
		put32(s, 0);
	}
	MeshHeader *mh = geo->meshHeader;

	// EXTENSION: the mesh list without indices, the rest as it was, the GE copy
	Bytes e;
	for(auto &c : exts){
		if(c.type == CH_MESH){
			Bytes m;
			put32(m, mh->flags);
			put32(m, mh->numMeshes);
			put32(m, mh->totalIndices);
			Mesh *mesh = mh->getMeshes();
			for(uint32 i = 0; i < mh->numMeshes; i++, mesh++){
				put32(m, mesh->numIndices);
				put32(m, (uint32)geo->matList.findIndex(mesh->material));
			}
			putHeader(e, CH_MESH, (uint32_t)m.size(), c.libid);
			putBytes(e, m.data(), m.size());
		}else if(c.type == CH_NIGHTCOLOURS){
			// (dropped)
		}else if(&c == skinCh){
			putBytes(e, skinChunk.data(), skinChunk.size());
		}else
			putChunk(e, c);
	}
	putHeader(e, CH_NATIVEDATA, (uint32_t)(12 + payload.size()), ext->libid);
	putHeader(e, CH_STRUCT, (uint32_t)payload.size(), ext->libid);
	putBytes(e, payload.data(), payload.size());
	geo->destroy();

	Bytes body;
	putHeader(body, CH_STRUCT, (uint32_t)s.size(), str->libid);
	putBytes(body, s.data(), s.size());
	putChunk(body, *mat);
	putHeader(body, CH_EXTENSION, (uint32_t)e.size(), ext->libid);
	putBytes(body, e.data(), e.size());
	putHeader(out, CH_GEOMETRY, (uint32_t)body.size(), g.libid);
	putBytes(out, body.data(), body.size());
	st.converted++;
	if(skinCh)
		st.skinnedConverted++;
	st.geometryBytesIn += 12 + g.size;
	st.geometryBytesOut += 12 + body.size();
}

void
convertClump(const Chunk &clump, Bytes &out, Stats &st)
{
	Bytes body;
	for(auto &c : children(clump.data, clump.size)){
		if(c.type != CH_GEOMETRYLIST){
			putChunk(body, c);
			continue;
		}
		Bytes list;
		for(auto &gc : children(c.data, c.size)){
			if(gc.type == CH_GEOMETRY)
				convertGeometry(gc, list, st);
			else
				putChunk(list, gc);
		}
		putHeader(body, CH_GEOMETRYLIST, (uint32_t)list.size(), c.libid);
		putBytes(body, list.data(), list.size());
	}
	putHeader(out, CH_CLUMP, (uint32_t)body.size(), clump.libid);
	putBytes(out, body.data(), body.size());
}

}

bool
convertDff(const uint8_t *data, size_t size, std::vector<uint8_t> &out, Stats &stats, std::string &error)
{
	Stats st = stats;
	try{
		std::vector<Chunk> top = children(data, size, true);
		bool any = false;
		for(auto &c : top)
			if(c.type == CH_CLUMP) any = true;
		if(!any)
			throw Bad("no clump in it");
		// (librw mustn't look for textures: the materials only need to exist)
		Texture::setLoadTextures(false);
		Texture::setCreateDummies(false);
		Bytes o;
		for(auto &c : top){
			if(c.type == CH_CLUMP)
				convertClump(c, o, st);
			else
				putChunk(o, c);
		}
		out.swap(o);
		stats = st;
		return true;
	}catch(const std::exception &e){
		error = e.what();
		return false;
	}
}

}
