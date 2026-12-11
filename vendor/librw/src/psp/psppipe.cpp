// librw PSP backend: object pipelines (default, hardware skinning, matfx)

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>
#include <math.h>

#include "../rwbase.h"
#include "../rwerror.h"
#include "../rwplg.h"
#include "../rwrender.h"
#include "../rwpipeline.h"
#include "../rwobjects.h"
#include "../rwanim.h"
#include "../rwengine.h"
#include "../rwplugins.h"
#include "rwpsp.h"

#ifdef RW_PSP
#include <pspkernel.h>
#include <pspgu.h>
#endif
#include "pspmodel.h"	// (after pspgu.h)

namespace rw {
namespace psp {

bool32 envMapEnabled = 1;
float32 tessMaxEdge = 0.0f;	// split world triangles with longer edges (metres), 0 = off
uint32 tessStats[4];		// geometries split, vertices before, vertices after, skipped (low memory)

#ifdef RW_PSP

extern "C" void *__real_malloc(size_t size);
}
}
int pspFreeHeapKB(void);	// psp.cpp
namespace rw {
namespace psp {

static void*
malloc16(uint32 size)
{
	uint8 *p = (uint8*)rwMalloc(size + 16 + sizeof(void*), MEMDUR_EVENT | ID_GEOMETRY);
	if(p == nil)
		return nil;
	uint8 *a = (uint8*)(((uintptr)p + sizeof(void*) + 15) & ~(uintptr)15);
	((void**)a)[-1] = p;
	return a;
}

static void
free16(void *a)
{
	if(a)
		rwFree(((void**)a)[-1]);
}

// Making a model ready for the GE (its first draw) needs one big piece of
// memory: 100-450 KB for a cutscene character. With the heap cut up into
// small gaps that failed, and the game crashed (The Party). Now the model
// isn't drawn this frame; psp.cpp makes room at the end of the frame and it
// tries again. For a second after a failure the tries are quiet (no memory
// guard, no log line per model per frame).
InstanceStarve instanceStarve;

static void*
instMalloc(uint32 size)
{
	bool quiet = instanceStarve.starved > 0;
	if(quiet)
		instanceStarve.mallocQuiet++;
	void *p = rwMalloc(size, MEMDUR_EVENT | ID_GEOMETRY);
	if(quiet)
		instanceStarve.mallocQuiet--;
	if(p == nil && size){
		if(!quiet)
			instanceStarve.failedBytes = size;
		instanceStarve.starved = 30;
		instanceStarve.failures++;
	}
	return p;
}

static void*
instMalloc16(uint32 size)
{
	uint8 *p = (uint8*)instMalloc(size + 16 + sizeof(void*));
	if(p == nil)
		return nil;
	uint8 *a = (uint8*)(((uintptr)p + sizeof(void*) + 15) & ~(uintptr)15);
	((void**)a)[-1] = p;
	return a;
}

// for buffers the GE reads
static void
geFree16(void *a)
{
	if(a)
		geDeferFree(((void**)a)[-1]);
}

static void tessCancel(InstanceDataHeader *header);
static void buildChunks(InstanceDataHeader *header);

// is the model within its radius + extra metres of the camera?
static bool
atomicNear(Atomic *atomic, float32 extra)
{
	if(engine->currentCamera == nil)
		return false;
	Sphere *s = atomic->getWorldBoundingSphere();
	V3d *cp = &((Camera*)engine->currentCamera)->getFrame()->getLTM()->pos;
	float32 dx = s->center.x - cp->x, dy = s->center.y - cp->y, dz = s->center.z - cp->z;
	float32 r = s->radius + extra;
	return dx*dx + dy*dy + dz*dz < r*r;
}

static void
freeHeaderNow(InstanceDataHeader *header)
{
	geFree16(header->vertexBuffer);
	geFree16(header->indexBuffer);
	geFree16(header->tessIndexBuffer);
	free16(header->chunks);
	free16(header->cells);
	rwFree(header->inst);
	if(header->batches)
		rwFree(header->batches);
	rwFree(header);
}

static void
freeInstanceData(Geometry *geometry)
{
	if(geometry->instData == nil ||
	   geometry->instData->platform != PLATFORM_PSP)
		return;
	InstanceDataHeader *header = (InstanceDataHeader*)geometry->instData;
	geometry->instData = nil;
	if(header->tessJob != -1)
		tessCancel(header);
	freeHeaderNow(header);
}

void*
destroyNativeData(void *object, int32, int32)
{
	freeInstanceData((Geometry*)object);
	return object;
}

static InstanceDataHeader*
instanceMesh(rw::ObjPipeline *rwpipe, Geometry *geo, bool setGeo = true)
{
	InstanceDataHeader *header = rwNewT(InstanceDataHeader, 1, MEMDUR_EVENT | ID_GEOMETRY);
	memset(header, 0, sizeof(InstanceDataHeader));
	header->tessJob = -1;
	MeshHeader *meshh = geo->meshHeader;
	if(setGeo)
		geo->instData = header;
	header->platform = PLATFORM_PSP;

	header->serialNumber = meshh->serialNum;
	header->numMeshes = meshh->numMeshes;
	header->primType = meshh->flags == MeshHeader::TRISTRIP ? GU_TRIANGLE_STRIP : GU_TRIANGLES;
	header->totalNumVertex = geo->numVertices;
	header->totalNumIndex = meshh->totalIndices;
	header->inst = rwNewT(InstanceData, header->numMeshes, MEMDUR_EVENT | ID_GEOMETRY);
	memset(header->inst, 0, header->numMeshes*sizeof(InstanceData));

	header->indexBuffer = (uint16*)instMalloc16(header->totalNumIndex*2 + 2);
	if(header->indexBuffer == nil)
		return header;	// (instance() gives up on it)
	InstanceData *inst = header->inst;
	Mesh *mesh = meshh->getMeshes();
	uint32 offset = 0;
	for(uint32 i = 0; i < header->numMeshes; i++){
		findMinVertAndNumVertices(mesh->indices, mesh->numIndices,
		                          &inst->minVert, &inst->numVertices);
		inst->numIndex = mesh->numIndices;
		inst->material = mesh->material;
		inst->vertexAlpha = 0;
		inst->indexOffset = offset;
		memcpy(header->indexBuffer + offset, mesh->indices, inst->numIndex*2);
		offset += inst->numIndex;
		mesh++;
		inst++;
	}
	sceKernelDcacheWritebackRange(header->indexBuffer, header->totalNumIndex*2);
	return header;
}

// Drop the PC vertex arrays once the GE copy exists (saves about half
// the memory of every model). Bounding spheres are kept.
static void
freeSourceData(Geometry *geo)
{
	rwFree(geo->triangles);
	geo->triangles = nil;
	geo->colors = nil;
	for(int32 i = 0; i < 8; i++)
		geo->texCoords[i] = nil;
	MorphTarget *mt = rwNewT(MorphTarget, geo->numMorphTargets, MEMDUR_EVENT | ID_GEOMETRY);
	for(int32 i = 0; i < geo->numMorphTargets; i++){
		mt[i] = geo->morphTargets[i];
		mt[i].vertices = nil;
		mt[i].normals = nil;
	}
	rwFree(geo->morphTargets);
	geo->morphTargets = mt;
}

static InstanceDataHeader *instanceTessellated(rw::ObjPipeline *rwpipe, Geometry *geo, float32 maxEdge);

// Splitting the big ground polygons of a model that just streamed in took
// up to 30 ms, all in one frame. It's done by a low priority thread now,
// in the time the game waits for the next vblank anyway; the model is drawn
// unsplit until then (a few frames, it's still far away when it streams).
enum { TJ_FREE, TJ_QUEUED, TJ_RUNNING, TJ_DONE, TJ_CANCELLED };
struct TessJob
{
	Geometry *geo;
	rw::ObjPipeline *pipe;
	float32 maxEdge;
	volatile int32 state;
	InstanceDataHeader *result;	// nil: nothing to split
	uint32 order;
};
#define TESS_JOBS 64
static TessJob tessJobs[TESS_JOBS];
static uint32 tessOrder;
static SceUID tessLock = -1, tessWake = -1, tessThread = -1, tessWork = -1;	// tessWork: the split scratch buffers
static inline void lockTess(void) { sceKernelWaitSema(tessLock, 1, NULL); }
static inline void unlockTess(void) { sceKernelSignalSema(tessLock, 1); }

static int
tessThreadMain(SceSize, void*)
{
	for(;;){
		sceKernelWaitSema(tessWake, 1, NULL);
		for(;;){
			// oldest waiting job
			lockTess();
			TessJob *job = nil;
			for(int32 i = 0; i < TESS_JOBS; i++)
				if(tessJobs[i].state == TJ_QUEUED && (job == nil || (int32)(tessJobs[i].order - job->order) < 0))
					job = &tessJobs[i];
			if(job) job->state = TJ_RUNNING;
			unlockTess();
			if(job == nil)
				break;
			sceKernelWaitSema(tessWork, 1, NULL);
			job->result = instanceTessellated(job->pipe, job->geo, job->maxEdge);
			sceKernelSignalSema(tessWork, 1);
			lockTess();
			job->state = TJ_DONE;
			unlockTess();
		}
	}
	return 0;
}

static bool
tessStart(void)
{
	if(tessThread >= 0)
		return true;
	tessLock = sceKernelCreateSema("tesslock", 0, 1, 1, NULL);
	tessWake = sceKernelCreateSema("tesswake", 0, 0, 1000, NULL);
	tessWork = sceKernelCreateSema("tesswork", 0, 1, 1, NULL);
	// below the game's priority: it only runs while the game waits
	tessThread = sceKernelCreateThread("ground_split", tessThreadMain, 0x30, 0x8000, PSP_THREAD_ATTR_USER | PSP_THREAD_ATTR_VFPU, NULL);
	if(tessLock < 0 || tessWake < 0 || tessWork < 0 || tessThread < 0){
		tessThread = -1;
		return false;
	}
	sceKernelStartThread(tessThread, 0, NULL);
	return true;
}

static void
tessQueue(rw::ObjPipeline *pipe, Geometry *geo, InstanceDataHeader *header)
{
	header->tessJob = -2;
	if(!tessStart())
		return;
	lockTess();
	for(int32 i = 0; i < TESS_JOBS; i++)
		if(tessJobs[i].state == TJ_FREE){
			TessJob *j = &tessJobs[i];
			j->geo = geo;
			j->pipe = pipe;
			j->maxEdge = tessMaxEdge;
			j->result = nil;
			j->order = tessOrder++;
			j->state = TJ_QUEUED;
			header->tessJob = i;
			break;
		}
	unlockTess();
	if(header->tessJob >= 0)
		sceKernelSignalSema(tessWake, 1);
}

static void freeHeaderNow(InstanceDataHeader *header);

// the model's geometry is going away: forget its job
static void
tessCancel(InstanceDataHeader *header)
{
	int32 j = header->tessJob;
	header->tessJob = -1;
	if(j < 0)
		return;
	TessJob *job = &tessJobs[j];
	for(;;){
		lockTess();
		int32 st = job->state;
		if(st == TJ_QUEUED)
			job->state = TJ_FREE;
		unlockTess();
		if(st != TJ_RUNNING)
			break;
		sceKernelDelayThread(200);	// rare: let it finish
	}
	if(job->state == TJ_DONE){
		if(job->result)
			freeHeaderNow(job->result);	// never drawn
		job->state = TJ_FREE;
	}
}

static void freeSourceData(Geometry *geo);

// game thread, before drawing: use a finished split
static bool atomicNear(Atomic *atomic, float32 extra);
static void
tessCheck(rw::ObjPipeline *pipe, Geometry *geo, InstanceDataHeader *header, Atomic *atom)
{
	if(header->tessJob == -2){
		tessQueue(pipe, geo, header);
		return;
	}
	TessJob *job = &tessJobs[header->tessJob];
	if(job->state != TJ_DONE){
		// The thread only runs while the game waits; when the game is busy
		// a model can get close to the camera unsplit, and its big ground
		// polygons vanish (holes). Close ones are split right now instead.
		// (with the CPU clipping no hole can appear: it checks the whole
		// model until the list by area is ready)
		if(clipEnabled || !atomicNear(atom, 40.0f))
			return;
		lockTess();
		int32 st = job->state;
		if(st == TJ_QUEUED)
			job->state = TJ_RUNNING;
		unlockTess();
		if(st == TJ_QUEUED){
			sceKernelWaitSema(tessWork, 1, NULL);
			job->result = instanceTessellated(job->pipe, job->geo, job->maxEdge);
			sceKernelSignalSema(tessWork, 1);
			job->state = TJ_DONE;
		}else{
			while(job->state == TJ_RUNNING)
				sceKernelDelayThread(100);	// the thread is on it
		}
		if(job->state != TJ_DONE)
			return;
	}
	InstanceDataHeader *split = job->result;
	job->state = TJ_FREE;
	header->tessJob = -1;
	if(split){
		split->tessJob = -1;
		// the unsplit buffers may still be in a frame the GE is drawing
		geo->instData = split;
		header->tessJob = -1;
		freeHeaderNow(header);	// (its GE buffers go through geDeferFree)
	}
	freeSourceData(geo);
}

static void
instance(rw::ObjPipeline *rwpipe, Atomic *atomic)
{
	ObjPipeline *pipe = (ObjPipeline*)rwpipe;
	Geometry *geo = atomic->geometry;
	if(geo->flags & Geometry::NATIVE)
		return;
	InstanceDataHeader *header = (InstanceDataHeader*)geo->instData;
	if(geo->instData){
		if(header->platform != PLATFORM_PSP || header->serialNumber != geo->meshHeader->serialNum)
			freeInstanceData(geo);
	}
	if(geo->instData == nil){
		if(geo->morphTargets[0].vertices == nil)
			return;	// source data was dropped, can't instance again
		// The GE drops triangles that reach too far outside the screen,
		// which makes big ground polygons vanish next to the camera.
		// They're split into smaller ones by the background thread; the
		// source data stays until that's done.
		bool split = tessMaxEdge > 0.0f && (geo->flags & 0x40000000) &&
		   pipe->instanceCB == defaultInstanceCB && geo->numMorphTargets == 1;
		header = instanceMesh(rwpipe, geo);
		if(header->indexBuffer)
			pipe->instanceCB(geo, header, 0);
		if(header->indexBuffer == nil || header->vertexBuffer == nil){
			// no memory for it: not drawn this frame, tried again later
			// (the source data stays)
			geo->instData = nil;
			freeHeaderNow(header);
			return;
		}
		if(split)
			tessQueue(rwpipe, geo, header);
		else{
			if(clipEnabled && pipe->instanceCB == defaultInstanceCB && geo->numMorphTargets == 1)
				buildChunks(header);
			if(geo->flags & 0x40000000)
				freeSourceData(geo);
		}
	}else if(geo->lockedSinceInst && geo->morphTargets[0].vertices){
		pipe->instanceCB(geo, header, 1);
		if(header->vertexBuffer == nil){
			freeInstanceData(geo);	// (made again from scratch later)
			return;
		}
	}
	geo->lockedSinceInst = 0;
}

static void
uninstance(rw::ObjPipeline *rwpipe, Atomic *atomic)
{
	assert(0 && "can't uninstance");
}

void skinInstanceCB(Geometry *geo, InstanceDataHeader *header, bool32 reinstance);

// Models are converted for the GE the first time they're drawn (that's when
// the big ground polygons get split too). A model that just streamed in can
// take a few ms; several in one frame made the frame miss its 30 fps slot.
// So only so much converting per frame: what doesn't fit is drawn one or
// two frames later (it has only just arrived, nobody notices).
uint32 instanceBudgetUs = 3000;
uint32 instanceUsedUs;	// this frame, reset by the device at frame start
uint32 instanceDeferred;	// models put off (statistics)

static void
render(rw::ObjPipeline *rwpipe, Atomic *atomic)
{
	ObjPipeline *pipe = (ObjPipeline*)rwpipe;
	Geometry *geo = atomic->geometry;
	if(geo->instData == nil && !(geo->flags & Geometry::NATIVE) && pipe->instanceCB != skinInstanceCB){
		// (never the ground and buildings next to the camera: that would be a hole)
		if(instanceUsedUs >= instanceBudgetUs && !atomicNear(atomic, 60.0f)){
			instanceDeferred++;
			return;
		}
		uint32 t0 = sceKernelGetSystemTimeLow();
		pipe->instance(atomic);
		instanceUsedUs += sceKernelGetSystemTimeLow() - t0;
	}else
		pipe->instance(atomic);
	if(geo->instData == nil || geo->instData->platform != PLATFORM_PSP)
		return;
	if(((InstanceDataHeader*)geo->instData)->tessJob != -1)
		tessCheck(rwpipe, geo, (InstanceDataHeader*)geo->instData, atomic);
	if(pipe->renderCB)
		pipe->renderCB(atomic, (InstanceDataHeader*)geo->instData);
}

void
ObjPipeline::init(void)
{
	this->rw::ObjPipeline::init(PLATFORM_PSP);
	this->impl.instance = psp::instance;
	this->impl.uninstance = psp::uninstance;
	this->impl.render = psp::render;
	this->instanceCB = nil;
	this->renderCB = nil;
}

ObjPipeline*
ObjPipeline::create(void)
{
	ObjPipeline *pipe = rwNewT(ObjPipeline, 1, MEMDUR_GLOBAL);
	pipe->init();
	return pipe;
}

//
// Vertex layout helpers: pspmodel.h (shared with the converter)
//

int32 compactVertices = 1;
uint32 compactStats[3];	// models with 16 bit positions, with 16 bit UVs, vertex bytes saved (log)
// the layout for a model as the settings allow (compact_vertices = 0: never compact)
static void
layoutFor(VertLayout *l, Geometry *geo, int32 numWeights, bool allowCompact = true)
{
	makeLayout(l, geo, numWeights, allowCompact && compactVertices);
}

// what the drawing, clipping and splitting need to know about the layout
static void
applyLayout(InstanceDataHeader *header, const VertLayout *l)
{
	header->stride = l->stride;
	header->vertexType = l->vtype | GU_INDEX_16BIT;
	header->offUV = l->offUV;
	header->offColor = l->offColor;
	header->offNormal = l->offNormal;
	header->offPos = l->offPos;
	header->compactPos = l->compactPos;
	header->compactUV = l->compactUV;
	header->posStep = l->posStep;
	header->posCenter = l->posCenter;
	header->uvOffset[0] = l->uvOffset[0];
	header->uvOffset[1] = l->uvOffset[1];
	header->uvRange[0] = l->uvRange[0];
	header->uvRange[1] = l->uvRange[1];
}

// model space position of vertex i (decodes compact positions into tmp)
static inline const float32*
vertexPos(const InstanceDataHeader *header, uint32 i, float32 *tmp)
{
	const uint8 *v = header->vertexBuffer + i*header->stride + header->offPos;
	if(!header->compactPos)
		return (const float32*)v;
	const int16 *q = (const int16*)v;
	tmp[0] = header->posCenter.x + q[0]*header->posStep;
	tmp[1] = header->posCenter.y + q[1]*header->posStep;
	tmp[2] = header->posCenter.z + q[2]*header->posStep;
	return tmp;
}

//
// Tessellation of large world triangles
//

struct TessVert
{
	V3d pos;
	V3d nrm;
	TexCoords uv;
	RGBA col;
};

static void
writeTessVertex(uint8 *dst, VertLayout *l, TessVert *v)
{
	encodeVertex(dst, l, &v->pos, &v->uv, &v->col, &v->nrm);
}

struct TessBuilder
{
	TessVert *verts;
	uint32 numVerts, maxVerts;
	uint16 *idx;
	uint32 numIdx, maxIdx;
	// edge midpoint cache (open addressing)
	uint32 *edgeKey;
	uint16 *edgeVal;
	uint32 edgeMask;
	float32 maxEdgeSq;
	bool hasNormals, hasColors, hasUV;
	bool overflow;
};

static inline float32
distSq(const V3d &a, const V3d &b)
{
	float32 x = a.x-b.x, y = a.y-b.y, z = a.z-b.z;
	return x*x + y*y + z*z;
}

static int32
midpoint(TessBuilder *b, uint16 i0, uint16 i1)
{
	uint16 lo = i0 < i1 ? i0 : i1;
	uint16 hi = i0 < i1 ? i1 : i0;
	uint32 key = (uint32)lo<<16 | hi;
	uint32 h = (key * 2654435761u) & b->edgeMask;
	while(b->edgeKey[h] != 0xFFFFFFFF){
		if(b->edgeKey[h] == key)
			return b->edgeVal[h];
		h = (h+1) & b->edgeMask;
	}
	if(b->numVerts >= b->maxVerts){
		b->overflow = true;
		return -1;
	}
	TessVert *a = &b->verts[lo], *c = &b->verts[hi];
	TessVert *m = &b->verts[b->numVerts];
	m->pos.x = (a->pos.x + c->pos.x)*0.5f;
	m->pos.y = (a->pos.y + c->pos.y)*0.5f;
	m->pos.z = (a->pos.z + c->pos.z)*0.5f;
	if(b->hasNormals){
		V3d n = { a->nrm.x + c->nrm.x, a->nrm.y + c->nrm.y, a->nrm.z + c->nrm.z };
		float32 l = sqrtf(n.x*n.x + n.y*n.y + n.z*n.z);
		if(l > 0.0001f){ n.x /= l; n.y /= l; n.z /= l; }
		m->nrm = n;
	}
	m->uv.u = (a->uv.u + c->uv.u)*0.5f;
	m->uv.v = (a->uv.v + c->uv.v)*0.5f;
	m->col.red = (a->col.red + c->col.red)/2;
	m->col.green = (a->col.green + c->col.green)/2;
	m->col.blue = (a->col.blue + c->col.blue)/2;
	m->col.alpha = (a->col.alpha + c->col.alpha)/2;
	b->edgeKey[h] = key;
	b->edgeVal[h] = b->numVerts;
	return b->numVerts++;
}

// split along the longest edge until all edges are short enough;
// the winding (a,b,c) is kept
static void
emitTriangle(TessBuilder *b, uint16 v0, uint16 v1, uint16 v2, int32 depth)
{
	if(b->overflow)
		return;
	float32 e0 = distSq(b->verts[v0].pos, b->verts[v1].pos);
	float32 e1 = distSq(b->verts[v1].pos, b->verts[v2].pos);
	float32 e2 = distSq(b->verts[v2].pos, b->verts[v0].pos);
	float32 emax = e0 > e1 ? (e0 > e2 ? e0 : e2) : (e1 > e2 ? e1 : e2);
	if(emax <= b->maxEdgeSq || depth >= 10){
		if(b->numIdx + 3 > b->maxIdx){
			b->overflow = true;
			return;
		}
		b->idx[b->numIdx++] = v0;
		b->idx[b->numIdx++] = v1;
		b->idx[b->numIdx++] = v2;
		return;
	}
	// rotate so the longest edge is v0-v1
	if(emax == e1){ uint16 t = v0; v0 = v1; v1 = v2; v2 = t; }
	else if(emax == e2){ uint16 t = v2; v2 = v1; v1 = v0; v0 = t; }
	int32 m = midpoint(b, v0, v1);
	if(m < 0)
		return;
	emitTriangle(b, v0, (uint16)m, v2, depth+1);
	emitTriangle(b, (uint16)m, v1, v2, depth+1);
}


// Scratch buffers for splitting, allocated once: allocating and freeing
// a megabyte for every streamed model fragmented the heap on the PSP.
#ifdef PSP_LITE
#define TESS_MAX_VERTS 8000
#define TESS_MAX_IDX 40000
#else
#define TESS_MAX_VERTS 16000
#define TESS_MAX_IDX 96000
#endif
#define TESS_EDGE_SLOTS 32768	// power of two >= 2*TESS_MAX_VERTS
static TessVert *tessScratchVerts;
static uint16 *tessScratchIdx;
static uint32 *tessScratchEdgeKey;
static uint16 *tessScratchEdgeVal;

static bool
tessScratchAlloc(void)
{
	if(tessScratchVerts)
		return true;
	tessScratchVerts = (TessVert*)__real_malloc(TESS_MAX_VERTS*sizeof(TessVert));
	tessScratchIdx = (uint16*)__real_malloc(TESS_MAX_IDX*2);
	tessScratchEdgeKey = (uint32*)__real_malloc(TESS_EDGE_SLOTS*4);
	tessScratchEdgeVal = (uint16*)__real_malloc(TESS_EDGE_SLOTS*2);
	if(tessScratchVerts && tessScratchIdx && tessScratchEdgeKey && tessScratchEdgeVal)
		return true;
	free(tessScratchVerts); free(tessScratchIdx); free(tessScratchEdgeKey); free(tessScratchEdgeVal);
	tessScratchVerts = nil; tessScratchIdx = nil; tessScratchEdgeKey = nil; tessScratchEdgeVal = nil;
	return false;
}

// 16 byte aligned, outside the game's out-of-memory guard: when it fails
// the model is just drawn unsplit
static void*
malloc16Quiet(uint32 size)
{
	uint8 *p = (uint8*)__real_malloc(size + 16 + sizeof(void*));
	if(p == nil)
		return nil;
	uint8 *a = (uint8*)(((uintptr)p + sizeof(void*) + 15) & ~(uintptr)15);
	((void**)a)[-1] = p;
	return a;
}

static InstanceDataHeader*
tessTry(rw::ObjPipeline *rwpipe, Geometry *geo, float32 maxEdge, bool *tooBig)
{
	MeshHeader *meshh = geo->meshHeader;
	MorphTarget *mt = &geo->morphTargets[0];
	if(meshh == nil || mt->vertices == nil || geo->numVertices <= 0)
		return nil;
	float32 maxEdgeSq = maxEdge*maxEdge;
	bool strip = meshh->flags == MeshHeader::TRISTRIP;

	// anything to split at all, and roughly into how many triangles?
	// (splitting the longest edge until all are below maxEdge gives about
	// (edge/maxEdge)^2 triangles; twice that leaves room for the rest)
	bool needed = false;
	uint32 estTris = 0;
	Mesh *mesh = meshh->getMeshes();
	for(uint32 i = 0; i < meshh->numMeshes; i++, mesh++){
		uint32 n = mesh->numIndices;
		uint32 ntri = strip ? (n >= 3 ? n-2 : 0) : n/3;
		for(uint32 t = 0; t < ntri; t++){
			uint16 a, b, c;
			if(strip){ a = mesh->indices[t]; b = mesh->indices[t+1]; c = mesh->indices[t+2]; }
			else{ a = mesh->indices[t*3]; b = mesh->indices[t*3+1]; c = mesh->indices[t*3+2]; }
			float32 e0 = distSq(mt->vertices[a], mt->vertices[b]);
			float32 e1 = distSq(mt->vertices[b], mt->vertices[c]);
			float32 e2 = distSq(mt->vertices[c], mt->vertices[a]);
			float32 emax = e0 > e1 ? (e0 > e2 ? e0 : e2) : (e1 > e2 ? e1 : e2);
			if(emax > maxEdgeSq){
				needed = true;
				float32 r = emax/maxEdgeSq;	// (edge/maxEdge)^2
				if(r > 1024.0f) r = 1024.0f;	// split depth is limited to 10
				estTris += (uint32)(2.0f*r) + 2;
			}else
				estTris++;
		}
	}
	if(!needed)
		return nil;

	TessBuilder b;
	b.maxVerts = geo->numVertices + estTris + 64;
	b.maxIdx = estTris*3 + 96;
	if(b.maxVerts > TESS_MAX_VERTS || b.maxIdx > TESS_MAX_IDX){
		*tooBig = true;		// try again with bigger pieces
		return nil;
	}
	b.edgeMask = 1;
	while(b.edgeMask < b.maxVerts*2) b.edgeMask <<= 1;
	b.edgeMask -= 1;
	b.verts = tessScratchVerts;
	b.idx = tessScratchIdx;
	b.edgeKey = tessScratchEdgeKey;
	b.edgeVal = tessScratchEdgeVal;
	memset(b.edgeKey, 0xFF, (b.edgeMask+1)*4);
	b.maxEdgeSq = maxEdgeSq;
	b.hasNormals = !!(geo->flags & Geometry::NORMALS) && mt->normals;
	b.hasColors = !!(geo->flags & Geometry::PRELIT) && geo->colors;
	b.hasUV = geo->numTexCoordSets > 0 && geo->texCoords[0];
	b.overflow = false;
	b.numIdx = 0;
	b.numVerts = geo->numVertices;
	for(int32 i = 0; i < geo->numVertices; i++){
		TessVert *v = &b.verts[i];
		v->pos = mt->vertices[i];
		if(b.hasNormals) v->nrm = mt->normals[i];
		else v->nrm.x = v->nrm.y = v->nrm.z = 0.0f;
		if(b.hasUV) v->uv = geo->texCoords[0][i];
		else v->uv.u = v->uv.v = 0.0f;
		if(b.hasColors) v->col = geo->colors[i];
		else v->col.red = v->col.green = v->col.blue = v->col.alpha = 255;
	}

	// per mesh index ranges
	uint32 *meshStart = rwNewT(uint32, meshh->numMeshes+1, MEMDUR_FUNCTION | ID_GEOMETRY);
	mesh = meshh->getMeshes();
	for(uint32 i = 0; i < meshh->numMeshes; i++, mesh++){
		meshStart[i] = b.numIdx;
		uint32 n = mesh->numIndices;
		uint32 ntri = strip ? (n >= 3 ? n-2 : 0) : n/3;
		for(uint32 t = 0; t < ntri; t++){
			uint16 v0, v1, v2;
			if(strip){
				v0 = mesh->indices[t]; v1 = mesh->indices[t+1]; v2 = mesh->indices[t+2];
				if(t & 1){ uint16 tmp = v1; v1 = v2; v2 = tmp; }
			}else{
				v0 = mesh->indices[t*3]; v1 = mesh->indices[t*3+1]; v2 = mesh->indices[t*3+2];
			}
			if(v0 == v1 || v1 == v2 || v2 == v0)
				continue;	// strip stitching
			emitTriangle(&b, v0, v1, v2, 0);
		}
	}
	meshStart[meshh->numMeshes] = b.numIdx;

	if(b.overflow)
		*tooBig = true;

	InstanceDataHeader *header = nil;
	VertLayout l;
	layoutFor(&l, geo, 0);
	uint16 *tessIdx = nil;
	uint8 *tessVerts = nil;
	if(!b.overflow && b.numIdx > 0){
		tessIdx = (uint16*)malloc16Quiet(b.numIdx*2 + 2);
		tessVerts = (uint8*)malloc16Quiet(b.numVerts*l.stride);
		if(tessIdx == nil || tessVerts == nil){
			// no room: draw the model unsplit instead of crashing
			free16(tessIdx);
			free16(tessVerts);
			tessIdx = nil;
			tessStats[3]++;
		}
	}
	if(tessIdx){
		// original indices for normal drawing, the split triangles only
		// close to the camera (they cost the GE a lot more)
		header = instanceMesh(rwpipe, geo, false);
		header->totalNumVertex = b.numVerts;
		header->tessIndexBuffer = tessIdx;
		memcpy(header->tessIndexBuffer, b.idx, b.numIdx*2);

		applyLayout(header, &l);
		header->vertexBuffer = tessVerts;
		for(uint32 i = 0; i < b.numVerts; i++)
			writeTessVertex(header->vertexBuffer + i*l.stride, &l, &b.verts[i]);

		mesh = meshh->getMeshes();
		InstanceData *inst = header->inst;
		for(uint32 i = 0; i < header->numMeshes; i++, inst++, mesh++){
			inst->tessIndexOffset = meshStart[i];
			inst->tessNumIndex = meshStart[i+1] - meshStart[i];
			inst->vertexAlpha = 0;
			if(b.hasColors)
				for(uint32 j = 0; j < inst->tessNumIndex; j++)
					if(b.verts[b.idx[inst->tessIndexOffset+j]].col.alpha != 0xFF){
						inst->vertexAlpha = 1;
						break;
					}
		}
		sceKernelDcacheWritebackRange(header->tessIndexBuffer, b.numIdx*2);
		sceKernelDcacheWritebackRange(header->vertexBuffer, b.numVerts*l.stride);
		tessStats[0]++;
		tessStats[1] += geo->numVertices;
		tessStats[2] += b.numVerts;
	}
	rwFree(meshStart);
	if(header && clipEnabled)
		buildChunks(header);
	return header;
}

// CPU clipping by area: the triangles of big models (ground, roads) are
// sorted into the cells of a grid of at most 8x8 over the model's x/y
// extent, so the clipping only has to look at the cells next to the camera.
// Uses the split triangle list if there is one, else makes a list from the
// model's own triangles.
static void
buildChunks(InstanceDataHeader *header)
{
	if(header->chunks || header->numMeshes == 0)
		return;
	if((header->vertexType & GU_WEIGHTS_BITS) ||
	   ((header->vertexType & GU_VERTEX_BITS) != GU_VERTEX_32BITF && (header->vertexType & GU_VERTEX_BITS) != GU_VERTEX_16BIT))
		return;
	bool haveList = header->tessIndexBuffer != nil;
	bool strip = header->primType == GU_TRIANGLE_STRIP;
	float32 posTmp[3][3];
#define POS(i) vertexPos(header, (i), posTmp[0])
	// triangles per mesh
	uint32 totalTris = 0;
	InstanceData *inst = header->inst;
	for(uint32 m = 0; m < header->numMeshes; m++, inst++){
		if(haveList)
			totalTris += inst->tessNumIndex/3;
		else if(strip){
			const uint16 *ind = header->indexBuffer + inst->indexOffset;
			for(uint32 t = 0; t+2 < inst->numIndex; t++)
				if(ind[t] != ind[t+1] && ind[t+1] != ind[t+2] && ind[t] != ind[t+2])
					totalTris++;
		}else
			totalTris += inst->numIndex/3;
	}
	if(totalTris < 48 || totalTris > 30000)
		return;
	float32 minx = 1e30f, miny = 1e30f, maxx = -1e30f, maxy = -1e30f;
	for(uint32 i = 0; i < header->totalNumVertex; i++){
		const float32 *p = POS(i);
		if(p[0] < minx) minx = p[0]; if(p[0] > maxx) maxx = p[0];
		if(p[1] < miny) miny = p[1]; if(p[1] > maxy) maxy = p[1];
	}
	float32 ext = maxx - minx > maxy - miny ? maxx - minx : maxy - miny;
	if(ext < 10.0f)
		return;	// small: checking it whole is cheap enough
	float32 cell = ext/8.0f;
	if(cell < 5.0f) cell = 5.0f;
	int32 w = (int32)((maxx - minx)/cell) + 1, h = (int32)((maxy - miny)/cell) + 1;
	if(w > 8) w = 8;
	if(h > 8) h = 8;

	uint16 *list = haveList ? header->tessIndexBuffer : (uint16*)malloc16Quiet(totalTris*6 + 2);
	uint16 *sorted = (uint16*)malloc16Quiet(totalTris*6 + 2);
	uint8 *cellOf = (uint8*)malloc16Quiet(totalTris + 4);
	TessChunk *tmpChunks = (TessChunk*)malloc16Quiet(header->numMeshes*64*sizeof(TessChunk));
	if(list == nil || sorted == nil || cellOf == nil || tmpChunks == nil){
		if(!haveList) free16(list);
		free16(sorted); free16(cellOf); free16(tmpChunks);
		return;
	}
	// without a split list: the model's triangles as a list
	if(!haveList){
		uint32 pos = 0;
		inst = header->inst;
		for(uint32 m = 0; m < header->numMeshes; m++, inst++){
			const uint16 *ind = header->indexBuffer + inst->indexOffset;
			inst->tessIndexOffset = pos;
			if(strip){
				for(uint32 t = 0; t+2 < inst->numIndex; t++){
					uint16 a = ind[t], b = ind[t+1], c = ind[t+2];
					if(a == b || b == c || a == c) continue;
					if(t & 1){ uint16 x = a; a = b; b = x; }
					list[pos++] = a; list[pos++] = b; list[pos++] = c;
				}
			}else{
				memcpy(list + pos, ind, (inst->numIndex/3*3)*2);
				pos += inst->numIndex/3*3;
			}
			inst->tessNumIndex = pos - inst->tessIndexOffset;
		}
	}
	float32 lo[64][3], hi[64][3];
	for(int c = 0; c < 64; c++){
		lo[c][0] = lo[c][1] = lo[c][2] = 1e30f;
		hi[c][0] = hi[c][1] = hi[c][2] = -1e30f;
	}
	uint32 numChunks = 0;
	inst = header->inst;
	for(uint32 m = 0; m < header->numMeshes; m++, inst++){
		uint32 i0 = inst->tessIndexOffset, nt = inst->tessNumIndex/3;
		inst->firstChunk = numChunks;
		inst->numChunks = 0;
		if(nt == 0) continue;
		uint32 count[64];
		memset(count, 0, sizeof(count));
		for(uint32 t = 0; t < nt; t++){
			const uint16 *tri = &list[i0 + t*3];
			// (three at once: each decodes into its own buffer)
			const float32 *a = vertexPos(header, tri[0], posTmp[0]), *b = vertexPos(header, tri[1], posTmp[1]), *c = vertexPos(header, tri[2], posTmp[2]);
			float32 cx = (a[0] + b[0] + c[0])*(1.0f/3.0f), cy = (a[1] + b[1] + c[1])*(1.0f/3.0f);
			int32 gx = (int32)((cx - minx)/cell), gy = (int32)((cy - miny)/cell);
			if(gx < 0) gx = 0; if(gx >= w) gx = w-1;
			if(gy < 0) gy = 0; if(gy >= h) gy = h-1;
			uint32 k = gy*8 + gx;
			cellOf[t] = k;
			count[k]++;
			for(int v = 0; v < 3; v++){
				const float32 *p = POS(tri[v]);
				for(int j = 0; j < 3; j++){
					if(p[j] < lo[k][j]) lo[k][j] = p[j];
					if(p[j] > hi[k][j]) hi[k][j] = p[j];
				}
			}
		}
		uint32 start[64], fill[64], pos = 0;
		for(int c = 0; c < 64; c++){ start[c] = fill[c] = pos; pos += count[c]; }
		for(uint32 t = 0; t < nt; t++){
			uint32 d = (fill[cellOf[t]]++)*3;
			sorted[d] = list[i0 + t*3];
			sorted[d+1] = list[i0 + t*3 + 1];
			sorted[d+2] = list[i0 + t*3 + 2];
		}
		memcpy(&list[i0], sorted, nt*6);
		for(int c = 0; c < 64; c++){
			if(count[c] == 0) continue;
			TessChunk *ch = &tmpChunks[numChunks++];
			ch->first = i0 + start[c]*3;
			ch->count = count[c]*3;
			ch->cell = c;
			inst->numChunks++;
		}
	}
	// the cells in use, numbered compactly
	uint8 cellIdx[64];
	uint32 numCells = 0;
	for(int c = 0; c < 64; c++)
		cellIdx[c] = lo[c][0] <= hi[c][0] ? numCells++ : 0xFF;
	TessCell *cells = (TessCell*)malloc16Quiet(numCells*sizeof(TessCell));
	TessChunk *chunks = (TessChunk*)malloc16Quiet(numChunks*sizeof(TessChunk));
	if(cells && chunks){
		for(int c = 0; c < 64; c++){
			if(cellIdx[c] == 0xFF) continue;
			TessCell *tc = &cells[cellIdx[c]];
			tc->cx = (lo[c][0]+hi[c][0])*0.5f; tc->hx = (hi[c][0]-lo[c][0])*0.5f;
			tc->cy = (lo[c][1]+hi[c][1])*0.5f; tc->hy = (hi[c][1]-lo[c][1])*0.5f;
			tc->cz = (lo[c][2]+hi[c][2])*0.5f; tc->hz = (hi[c][2]-lo[c][2])*0.5f;
		}
		for(uint32 k = 0; k < numChunks; k++){
			chunks[k] = tmpChunks[k];
			chunks[k].cell = cellIdx[tmpChunks[k].cell];
		}
		sceKernelDcacheWritebackRange(list, totalTris*6);
		header->tessIndexBuffer = list;
		header->chunks = chunks;
		header->cells = cells;
		header->numCells = numCells;
		clipStats[9] += totalTris;
	}else{
		free16(cells);
		free16(chunks);
		if(!haveList){
			free16(list);
			inst = header->inst;
			for(uint32 m = 0; m < header->numMeshes; m++, inst++)
				inst->tessIndexOffset = inst->tessNumIndex = 0;
		}
		inst = header->inst;
		for(uint32 m = 0; m < header->numMeshes; m++, inst++)
			inst->numChunks = 0;
	}
	free16(sorted); free16(cellOf); free16(tmpChunks);
#undef POS
}

static InstanceDataHeader*
instanceTessellated(rw::ObjPipeline *rwpipe, Geometry *geo, float32 maxEdge)
{
	if(!tessScratchAlloc())
		return nil;
	// huge polygons that would need more vertices than the scratch buffers
	// hold are split into bigger pieces instead of not at all
	for(int32 k = 0; k < 8; k++){	// (up to 6 m x 1.4^7 = 63 m pieces: still better than a hole)
		bool tooBig = false;
		InstanceDataHeader *h = tessTry(rwpipe, geo, maxEdge, &tooBig);
		if(h || !tooBig)
			return h;
		maxEdge *= 1.4f;
	}
	tessStats[3]++;
	return nil;
}

//
// Default pipeline
//

void
defaultInstanceCB(Geometry *geo, InstanceDataHeader *header, bool32 reinstance)
{
	VertLayout l;
	layoutFor(&l, geo, 0);
	if(reinstance && (l.stride != header->stride || (l.vtype | GU_INDEX_16BIT) != header->vertexType)){
		// (a locked geometry whose UVs left the compact range): new buffer;
		// the recorded draws hold the old address
		geFree16(header->vertexBuffer);
		header->vertexBuffer = nil;
		bakeInvalidate();
		reinstance = 0;
	}
	applyLayout(header, &l);
	if(!reinstance){
		header->vertexBuffer = (uint8*)instMalloc16(header->totalNumVertex*l.stride);
		if(header->vertexBuffer == nil)
			return;	// (instance() gives up on it)
		if(l.compactPos || l.compactUV){
			VertLayout fl;
			layoutFor(&fl, geo, 0, false);
			compactStats[0] += l.compactPos;
			compactStats[1] += l.compactUV;
			compactStats[2] += (fl.stride - l.stride)*header->totalNumVertex;
		}
	}
	uint8 *verts = header->vertexBuffer;
	for(uint32 i = 0; i < header->totalNumVertex; i++)
		writeVertex(verts + i*l.stride, &l, geo, i);

	// vertex alpha per mesh
	InstanceData *inst = header->inst;
	for(uint32 n = 0; n < header->numMeshes; n++, inst++){
		inst->vertexAlpha = 0;
		if(geo->flags & Geometry::PRELIT)
			for(int32 j = 0; j < inst->numVertices; j++)
				if(geo->colors[inst->minVert + j].alpha != 0xFF){
					inst->vertexAlpha = 1;
					break;
				}
	}
	sceKernelDcacheWritebackRange(header->vertexBuffer, header->totalNumVertex*l.stride);
}

float32 tessNearDist = 12.0f;
static bool32 drawTess;	// current atomic uses the split triangles

// use the split triangles if the model is close to the camera
static void
chooseTess(Atomic *atomic, InstanceDataHeader *header)
{
	drawTess = 0;
	if(header->tessIndexBuffer == nil || engine->currentCamera == nil)
		return;
	Sphere *s = atomic->getWorldBoundingSphere();
	V3d *cp = &((Camera*)engine->currentCamera)->getFrame()->getLTM()->pos;
	float32 dx = s->center.x - cp->x, dy = s->center.y - cp->y, dz = s->center.z - cp->z;
	float32 r = s->radius + tessNearDist;
	drawTess = dx*dx + dy*dy + dz*dz < r*r;
}

//
// CPU clipping. The GE drops every triangle with a corner that lands more
// than ~2000 pixels outside the screen, and corners close to or behind the
// camera plane always do: big ground polygons next to the camera vanished
// (holes in the ground). The models that reach into that zone have their
// triangles checked on the CPU: the ones the GE would drop are clipped to
// a "guard band" frustum here and drawn as new triangles, the rest go to
// the GE as they are.
//
int32 clipEnabled = 1;
uint32 clipStats[11];	// [10]: models the box test let through without the check
float32 clipGuardPx = 1800.0f;	// how far outside the screen a corner may go (pixels)

static struct {
	bool active;	// the current atomic needs checking
	float32 m[12];	// model -> view (3x3 + translation)
	float32 gx, gy, nearZ;
	float32 vx, vy;	// the visible frustum's slopes (with a little margin)
	uint32 stamp;
	// per camera
	uint32 camSerial;
	float32 view[16], nx, ny;
	// per atomic: |m| for the box tests, cell results
	float32 am[9];
	InstanceDataHeader *cellsOf;
	uint8 cellRes[64];
	uint8 cellDone[64];
} clip;

// per vertex of the current atomic: view position and outcode
struct ClipVert { float32 x, y, z; uint16 stamp; uint16 code; };
static ClipVert *clipCache;
static uint32 clipCacheSize;
#define CLIP_MAX_VERTS 16000

// bits 0-4: outside the near plane / the guard band (the GE would drop the
// triangle), bits 5-8: outside the visible frustum (a triangle completely
// outside one of these planes isn't seen at all)
enum { CL_NEAR = 1, CL_RIGHT = 2, CL_LEFT = 4, CL_TOP = 8, CL_BOTTOM = 16,
	CL_GUARD = 31,
	CL_VRIGHT = 32, CL_VLEFT = 64, CL_VTOP = 128, CL_VBOTTOM = 256,
	CL_INVISIBLE = CL_NEAR | CL_VRIGHT | CL_VLEFT | CL_VTOP | CL_VBOTTOM };

static inline uint32
clipCode(float32 x, float32 y, float32 z)
{
	uint32 c = 0;
	if(z < clip.nearZ) c |= CL_NEAR;
	float32 gzx = clip.gx*z, gzy = clip.gy*z;
	if(x > gzx) c |= CL_RIGHT;
	if(-x > gzx) c |= CL_LEFT;
	if(y > gzy) c |= CL_TOP;
	if(-y > gzy) c |= CL_BOTTOM;
	float32 vzx = clip.vx*z, vzy = clip.vy*z;
	if(x > vzx) c |= CL_VRIGHT;
	if(-x > vzx) c |= CL_VLEFT;
	if(y > vzy) c |= CL_VTOP;
	if(-y > vzy) c |= CL_VBOTTOM;
	return c;
}

static int cellTest(const TessCell *ch);

// the model's box in model space (made once, from its vertices)
static bool
modelBox(InstanceDataHeader *header)
{
	if(header->boxState == 0){
		header->boxState = 2;	// (none)
		uint32 nv = header->totalNumVertex;
		if(nv == 0 || header->vertexBuffer == nil)
			return false;
		float32 tmp[3];
		const float32 *p = vertexPos(header, 0, tmp);
		float32 lo[3] = { p[0], p[1], p[2] }, hi[3] = { p[0], p[1], p[2] };
		for(uint32 i = 1; i < nv; i++){
			p = vertexPos(header, i, tmp);
			for(int k = 0; k < 3; k++){
				if(p[k] < lo[k]) lo[k] = p[k];
				if(p[k] > hi[k]) hi[k] = p[k];
			}
		}
		header->box.cx = (lo[0] + hi[0])*0.5f; header->box.hx = (hi[0] - lo[0])*0.5f;
		header->box.cy = (lo[1] + hi[1])*0.5f; header->box.hy = (hi[1] - lo[1])*0.5f;
		header->box.cz = (lo[2] + hi[2])*0.5f; header->box.hz = (hi[2] - lo[2])*0.5f;
		header->boxState = 1;
	}
	return header->boxState == 1;
}

// decide whether the atomic needs the CPU check (its bounding sphere reaches
// out of the guard band frustum, and then its box: the sphere of a long
// part, a car's body, takes in much more than the part, and checking every
// vertex and triangle of it cost about 0.6 ms a part, mostly for nothing)
static void
clipSetup(Atomic *atomic)
{
	clip.active = false;
	if(!clipEnabled || engine->currentCamera == nil)
		return;
	clipStats[0]++;
	float32 *v = clip.view;
	if(clip.camSerial != camSerial){
		float32 px, py;
		getClipCamera(v, &px, &py, &clip.nearZ);
		clip.nearZ *= 1.01f;
		clip.gx = clipGuardPx/(240.0f*px);
		clip.gy = clipGuardPx/(136.0f*py);
		clip.vx = 1.05f/px;
		clip.vy = 1.05f/py;
		clip.nx = 1.0f/sqrtf(1.0f + clip.gx*clip.gx);
		clip.ny = 1.0f/sqrtf(1.0f + clip.gy*clip.gy);
		clip.camSerial = camSerial;
	}
	Sphere *s = atomic->getWorldBoundingSphere();
	float32 cx = s->center.x - camWorldPos.x, cy = s->center.y - camWorldPos.y, cz = s->center.z - camWorldPos.z;
	float32 vx = cx*v[0] + cy*v[4] + cz*v[8];
	float32 vy = cx*v[1] + cy*v[5] + cz*v[9];
	float32 vz = cx*v[2] + cy*v[6] + cz*v[10];
	float32 r = s->radius;
	// completely inside: the GE can take it as it is
	float32 nx = clip.nx, ny = clip.ny;
	if(vz - r > clip.nearZ &&
	   (vx - clip.gx*vz)*nx < -r && (-vx - clip.gx*vz)*nx < -r &&
	   (vy - clip.gy*vz)*ny < -r && (-vy - clip.gy*vz)*ny < -r)
		return;
	// completely behind the camera: nothing to draw anyway
	if(vz + r < clip.nearZ)
		return;
	Geometry *geo = atomic->geometry;
	InstanceDataHeader *header = (InstanceDataHeader*)geo->instData;
	if(header == nil || header->totalNumVertex > CLIP_MAX_VERTS || (header->vertexType & GU_WEIGHTS_BITS) ||
	   ((header->vertexType & GU_VERTEX_BITS) != GU_VERTEX_32BITF && (header->vertexType & GU_VERTEX_BITS) != GU_VERTEX_16BIT))
		return;
	if(clipCacheSize < header->totalNumVertex){
		// (grows in steps of 2048 vertices up to the biggest model seen)
		uint32 n = (header->totalNumVertex + 2047) & ~2047u;
		ClipVert *c = (ClipVert*)malloc(n*sizeof(ClipVert));
		if(c == nil)
			return;
		memset(c, 0, n*sizeof(ClipVert));
		free(clipCache);
		clipCache = c;
		clipCacheSize = n;
	}
	// model -> camera relative world -> view
	Matrix *ltm = atomic->getFrame()->getLTM();
	float32 rx = ltm->pos.x - camWorldPos.x, ry = ltm->pos.y - camWorldPos.y, rz = ltm->pos.z - camWorldPos.z;
	const V3d *row[3] = { &ltm->right, &ltm->up, &ltm->at };
	for(int i = 0; i < 3; i++){
		clip.m[i*3+0] = row[i]->x*v[0] + row[i]->y*v[4] + row[i]->z*v[8];
		clip.m[i*3+1] = row[i]->x*v[1] + row[i]->y*v[5] + row[i]->z*v[9];
		clip.m[i*3+2] = row[i]->x*v[2] + row[i]->y*v[6] + row[i]->z*v[10];
	}
	clip.m[9] = rx*v[0] + ry*v[4] + rz*v[8];
	clip.m[10] = rx*v[1] + ry*v[5] + rz*v[9];
	clip.m[11] = rx*v[2] + ry*v[6] + rz*v[10];
	if(++clip.stamp >= 0xFFFF){
		for(uint32 i = 0; i < clipCacheSize; i++) clipCache[i].stamp = 0;
		clip.stamp = 1;
	}
	for(int i = 0; i < 9; i++)
		clip.am[i] = fabsf(clip.m[i]);
	// the box inside the guard band (the GE takes it as it is), or out of
	// sight (whatever the GE drops isn't seen): no check
	if(modelBox(header) && cellTest(&header->box) != 1){
		clipStats[10]++;
		return;
	}
	clip.cellsOf = nil;
	clip.active = true;
	clipStats[1]++;
}

static inline ClipVert*
clipVertex(InstanceDataHeader *header, uint32 i)
{
	ClipVert *c = &clipCache[i];
	if(c->stamp != clip.stamp){
		float32 tmp[3];
		const float32 *p = vertexPos(header, i, tmp);
		const float32 *m = clip.m;
		c->x = p[0]*m[0] + p[1]*m[3] + p[2]*m[6] + m[9];
		c->y = p[0]*m[1] + p[1]*m[4] + p[2]*m[7] + m[10];
		c->z = p[0]*m[2] + p[1]*m[5] + p[2]*m[8] + m[11];
		c->code = clipCode(c->x, c->y, c->z);
		c->stamp = clip.stamp;
		clipStats[4]++;
	}
	return c;
}

// a corner of a clipped polygon: view position + the vertex data
struct ClipPoly { float32 x, y, z; uint8 data[48]; };

static inline float32
clipDist(const ClipPoly *p, int plane)
{
	switch(plane){
	case 0: return p->z - clip.nearZ;
	case 1: return clip.gx*p->z - p->x;
	case 2: return clip.gx*p->z + p->x;
	case 3: return clip.gy*p->z - p->y;
	default: return clip.gy*p->z + p->y;
	}
}

static inline int16
lerp16(int16 a, int16 b, float32 t)
{
	return (int16)floorf(a + (b - a)*t + 0.5f);
}

// vertex data in between a and b (layout: see makeLayout)
static void
clipLerp(ClipPoly *out, const ClipPoly *a, const ClipPoly *b, float32 t, const InstanceDataHeader *header)
{
	out->x = a->x + (b->x - a->x)*t;
	out->y = a->y + (b->y - a->y)*t;
	out->z = a->z + (b->z - a->z)*t;
	memcpy(out->data, a->data, header->stride);	// (padding)
	int32 off = header->offUV;
	if(off >= 0){
		if(header->compactUV){
			const uint16 *ua = (const uint16*)(a->data + off), *ub = (const uint16*)(b->data + off);
			uint16 *uo = (uint16*)(out->data + off);
			uo[0] = (uint16)floorf(ua[0] + ((int32)ub[0] - (int32)ua[0])*t + 0.5f);
			uo[1] = (uint16)floorf(ua[1] + ((int32)ub[1] - (int32)ua[1])*t + 0.5f);
		}else{
			const float32 *ua = (const float32*)(a->data + off), *ub = (const float32*)(b->data + off);
			float32 *uo = (float32*)(out->data + off);
			uo[0] = ua[0] + (ub[0] - ua[0])*t;
			uo[1] = ua[1] + (ub[1] - ua[1])*t;
		}
	}
	off = header->offColor;
	if(off >= 0)
		for(int k = 0; k < 4; k++)
			out->data[off+k] = (uint8)(a->data[off+k] + ((int32)b->data[off+k] - (int32)a->data[off+k])*t + 0.5f);
	off = header->offNormal;
	if(off >= 0)
		for(int k = 0; k < 3; k++)
			((int8*)out->data)[off+k] = (int8)(((int8*)a->data)[off+k] + (((int8*)b->data)[off+k] - ((int8*)a->data)[off+k])*t);
	off = header->offPos;
	if(header->compactPos){
		const int16 *pa = (const int16*)(a->data + off), *pb = (const int16*)(b->data + off);
		int16 *po = (int16*)(out->data + off);
		po[0] = lerp16(pa[0], pb[0], t);
		po[1] = lerp16(pa[1], pb[1], t);
		po[2] = lerp16(pa[2], pb[2], t);
	}else{
		const float32 *pa = (const float32*)(a->data + off), *pb = (const float32*)(b->data + off);
		float32 *po = (float32*)(out->data + off);
		po[0] = pa[0] + (pb[0] - pa[0])*t;
		po[1] = pa[1] + (pb[1] - pa[1])*t;
		po[2] = pa[2] + (pb[2] - pa[2])*t;
	}
}

// clip a triangle, write the result as a fan of triangles; returns the vertex count
static uint32
clipTriangle(InstanceDataHeader *header, uint16 i0, uint16 i1, uint16 i2, uint32 codes, uint8 *out)
{
	static ClipPoly pool[24];	// the 3 corners + the new ones
	ClipPoly *bufA[10], *bufB[10];
	ClipPoly **in = bufA, **res = bufB;
	uint32 stride = header->stride;
	uint16 idx[3] = { i0, i1, i2 };
	for(int k = 0; k < 3; k++){
		ClipVert *c = &clipCache[idx[k]];
		ClipPoly *p = &pool[k];
		p->x = c->x; p->y = c->y; p->z = c->z;
		memcpy(p->data, header->vertexBuffer + idx[k]*stride, stride);
		in[k] = p;
	}
	int np = 3;
	int n = 3;
	for(int plane = 0; plane < 5 && n >= 3; plane++){
		if(!(codes & (1<<plane)))
			continue;
		int m = 0;
		float32 da = clipDist(in[0], plane);
		for(int k = 0; k < n; k++){
			ClipPoly *a = in[k], *b = in[k+1 < n ? k+1 : 0];
			float32 db = clipDist(b, plane);
			if(da >= 0.0f)
				res[m++] = a;
			if((da >= 0.0f) != (db >= 0.0f) && np < 24 && m < 10){
				ClipPoly *o = &pool[np++];
				clipLerp(o, a, b, da/(da - db), header);
				res[m++] = o;
			}
			if(m >= 10) break;
			da = db;
		}
		ClipPoly **t = in; in = res; res = t;
		n = m;
	}
	if(n < 3)
		return 0;
	uint32 nv = 0;
	for(int k = 1; k+1 < n; k++){
		memcpy(out + (nv++)*stride, in[0]->data, stride);
		memcpy(out + (nv++)*stride, in[k]->data, stride);
		memcpy(out + (nv++)*stride, in[k+1]->data, stride);
	}
	return nv;
}

// check and draw a range of triangles (strip or list)
static void
drawClippedRange(InstanceDataHeader *header, const uint16 *ind, uint32 ni, bool strip, int32 vtype)
{
	uint32 numTris = strip ? (ni >= 3 ? ni-2 : 0) : ni/3;
	if(numTris == 0)
		return;
	clipStats[strip ? 7 : 8] += numTris;
	// first pass: classify, count
	uint32 keep = 0, cut = 0;
	for(uint32 t = 0; t < numTris; t++){
		uint16 a, b, c;
		if(strip){ a = ind[t]; b = ind[t+1]; c = ind[t+2]; if(a == b || b == c || a == c) continue; }
		else{ a = ind[t*3]; b = ind[t*3+1]; c = ind[t*3+2]; }
		uint32 ca = clipVertex(header, a)->code, cb = clipVertex(header, b)->code, cc = clipVertex(header, c)->code;
		if((ca & cb & cc) & CL_INVISIBLE) continue;
		if(((ca | cb | cc) & CL_GUARD) == 0) keep++;
		else cut++;
	}
	if(cut == 0){
		// nothing the GE would drop: as it is
		drawArray(strip ? GU_TRIANGLE_STRIP : GU_TRIANGLES, vtype, ni, ind, header->vertexBuffer);
		return;
	}
	uint32 stride = header->stride;
	uint16 *outIdx = keep ? (uint16*)allocFrameMemory(keep*3*2) : nil;
	uint8 *outVert = (uint8*)allocFrameMemory(cut*24*stride);	// at most 8 corners -> 6 triangles
	if(outVert == nil || keep && outIdx == nil)
		return;
	uint32 nk = 0, nv = 0;
	for(uint32 t = 0; t < numTris; t++){
		uint16 a, b, c;
		if(strip){
			a = ind[t]; b = ind[t+1]; c = ind[t+2];
			if(a == b || b == c || a == c) continue;
			if(t & 1){ uint16 x = a; a = b; b = x; }	// keep the winding
		}else{ a = ind[t*3]; b = ind[t*3+1]; c = ind[t*3+2]; }
		uint32 ca = clipCache[a].code, cb = clipCache[b].code, cc = clipCache[c].code;
		if((ca & cb & cc) & CL_INVISIBLE){
			clipStats[3]++;
		}else if(((ca | cb | cc) & CL_GUARD) == 0){
			outIdx[nk++] = a; outIdx[nk++] = b; outIdx[nk++] = c;
		}else{
			nv += clipTriangle(header, a, b, c, (ca | cb | cc) & CL_GUARD, outVert + nv*stride);
			clipStats[2]++;
		}
	}
	if(nk)
		drawArray(GU_TRIANGLES, vtype, nk, outIdx, header->vertexBuffer);
	if(nv)
		drawArray(GU_TRIANGLES, vtype & ~GU_INDEX_BITS, nv, nil, outVert);
}

// where is a box (model space) for the GE: 0 inside the guard band, 1 partly
// (needs the check), 2 completely outside the view (nothing to draw)
static int
cellTest(const TessCell *ch)
{
	const float32 *m = clip.m, *am = clip.am;
	float32 x = ch->cx*m[0] + ch->cy*m[3] + ch->cz*m[6] + m[9];
	float32 y = ch->cx*m[1] + ch->cy*m[4] + ch->cz*m[7] + m[10];
	float32 z = ch->cx*m[2] + ch->cy*m[5] + ch->cz*m[8] + m[11];
	float32 ex = ch->hx*am[0] + ch->hy*am[3] + ch->hz*am[6];
	float32 ey = ch->hx*am[1] + ch->hy*am[4] + ch->hz*am[7];
	float32 ez = ch->hx*am[2] + ch->hy*am[5] + ch->hz*am[8];
	if(z + ez < clip.nearZ)
		return 2;
	float32 vzx = clip.vx*z, vrx = ex + clip.vx*ez;
	float32 vzy = clip.vy*z, vry = ey + clip.vy*ez;
	if(x - vzx > vrx || -x - vzx > vrx || y - vzy > vry || -y - vzy > vry)
		return 2;
	float32 gzx = clip.gx*z, rx = ex + clip.gx*ez;
	float32 gzy = clip.gy*z, ry = ey + clip.gy*ez;
	if(z - ez > clip.nearZ && x - gzx < -rx && -x - gzx < -rx && y - gzy < -ry && -y - gzy < -ry)
		return 0;
	return 1;
}

static void
drawClipped(InstanceDataHeader *header, InstanceData *inst, int32 vtype)
{
	if(inst->numChunks == 0 || header->chunks == nil){
		drawClippedRange(header, header->indexBuffer + inst->indexOffset, inst->numIndex,
			header->primType == GU_TRIANGLE_STRIP, vtype);
		return;
	}
	// by area: the cells inside the guard band go to the GE as they are
	// (neighbours in one draw), only the others are checked; the cells are
	// tested once per model, not per mesh
	if(clip.cellsOf != header){
		clip.cellsOf = header;
		memset(clip.cellDone, 0, sizeof(clip.cellDone));
	}
	const uint16 *ind = header->tessIndexBuffer;
	const TessChunk *ch = header->chunks + inst->firstChunk;
	uint32 runFirst = 0, runCount = 0;
	for(uint32 k = 0; k < inst->numChunks; k++, ch++){
		uint32 c = ch->cell;
		if(!clip.cellDone[c]){
			clip.cellRes[c] = cellTest(&header->cells[c]);
			clip.cellDone[c] = 1;
			clipStats[5]++;
			if(clip.cellRes[c] == 1) clipStats[6]++;
		}
		int r = clip.cellRes[c];
		if(r == 0 && runCount && runFirst + runCount == ch->first){
			runCount += ch->count;
			continue;
		}
		if(runCount)
			drawArray(GU_TRIANGLES, vtype, runCount, ind + runFirst, header->vertexBuffer);
		runCount = 0;
		if(r == 0){
			runFirst = ch->first;
			runCount = ch->count;
		}else if(r == 1)
			drawClippedRange(header, ind + ch->first, ch->count, false, vtype);
	}
	if(runCount)
		drawArray(GU_TRIANGLES, vtype, runCount, ind + runFirst, header->vertexBuffer);
}

static void
drawIndexed(InstanceDataHeader *header, InstanceData *inst, int32 vtype)
{
	if(clip.active){
		drawClipped(header, inst, vtype);
		return;
	}
	if(drawTess && !clipEnabled)
		drawArray(GU_TRIANGLES, vtype, inst->tessNumIndex,
			header->tessIndexBuffer + inst->tessIndexOffset, header->vertexBuffer);
	else
		drawArray(header->primType, vtype, inst->numIndex,
			header->indexBuffer + inst->indexOffset, header->vertexBuffer);
}

static void
drawMesh(InstanceDataHeader *header, InstanceData *inst)
{
	prepareGeometryDraw();
	drawIndexed(header, inst, header->vertexType);
	drawCalls++;
}

static void
renderMeshBase(Atomic *atomic, InstanceDataHeader *header, InstanceData *inst, uint32 flags, int32 lit)
{
	Material *m = inst->material;
	setMaterialLighting(atomic, flags, m->color, m->surfaceProps,
		!!(flags & Geometry::PRELIT), lit);
	setTexture(m->texture);
	rw::SetRenderState(VERTEXALPHA, inst->vertexAlpha || m->color.alpha != 0xFF);
	drawMesh(header, inst);
}

int32 bakeAllowed = 1;	// the game turns it off around things it changes behind our back

// Vehicle parts' drawing, for the log (PROF vehicles drawn): the game sets
// vehProfPass while it draws a car (1 the body, 2 the see-through pass).
// vehProf: parts drawn in the body pass, in the see-through pass, meshes;
// microseconds setting a part up (matrix, lights, clip and detail checks),
// drawing it (replaying or drawing its meshes, not the shine); then by what
// bakeLookup did: replayed, recorded, drawn plain as clipped, as near detail
// (split triangles), as off, as over the 12 recordings a model may make
enum { BAKE_REPLAYED, BAKE_RECORDED, BAKE_CLIPPED, BAKE_NEAR_DETAIL, BAKE_OFF, BAKE_OVER_LIMIT };
static int32 bakeWhy;
int32 vehProfPass;
uint32 vehProf[11];

static inline void
vehProfPart(InstanceDataHeader *header, uint32 t0, uint32 t1, uint32 t2)
{
	vehProf[vehProfPass == 2 ? 1 : 0]++;
	vehProf[2] += header->numMeshes;
	vehProf[3] += t1 - t0;
	vehProf[4] += t2 - t1;
	vehProf[5 + bakeWhy]++;
}

// what the recorded commands depend on: the context (render states,
// ambient light) and every material's colour and texture
static uint32
bakeKeyFor(InstanceDataHeader *header, int32 lit)
{
	uint32 k = bakeContextKey(lit);
	InstanceData *inst = header->inst;
	for(uint32 n = 0; n < header->numMeshes; n++, inst++){
		Material *m = inst->material;
		k = (k ^ (uint32)(uintptr)m->texture) * 0x01000193u;
		k = (k ^ (m->color.red | m->color.green<<8 | m->color.blue<<16 | (uint32)m->color.alpha<<24)) * 0x01000193u;
	}
	return k;
}

// replay a recorded version (1), or start recording (*rec set)
static int32
bakeLookup(InstanceDataHeader *header, int32 lit, uint32 *key, unsigned int **rec)
{
	*rec = nil;
	bakeStats[4]++;
	if(clip.active){
		bakeStats[5]++;
		bakeWhy = BAKE_CLIPPED;
		return 0;
	}
	if(!bakeAllowed || !bakeEnabled || drawTess){
		bakeWhy = drawTess ? BAKE_NEAR_DETAIL : BAKE_OFF;
		return 0;
	}
	*key = bakeKeyFor(header, lit);
	for(int i = 0; i < 4; i++)
		if(header->bake[i] && header->bakeEpoch[i] == bakeEpoch && header->bakeKey[i] == *key){
			if(bakeReplay(header->bake[i], lit)){	// (a lit copy leaves the lights alone)
				drawCalls += header->numMeshes;
				bakeWhy = BAKE_REPLAYED;
				return 1;
			}
			bakeWhy = BAKE_OFF;
			return 0;
		}
	if(header->bakeRecEpoch != bakeEpoch){
		header->bakeRecEpoch = bakeEpoch;
		header->bakeRecords = 0;
	}
	if(header->bakeRecords < 12)
		*rec = bakeRecordStart(lit);
	bakeWhy = *rec ? BAKE_RECORDED : header->bakeRecords >= 12 ? BAKE_OVER_LIMIT : BAKE_OFF;
	return 0;
}

static void
bakeStore(InstanceDataHeader *header, uint32 key, unsigned int *rec)
{
	if(rec == nil)
		return;
	uint32 *b = bakeRecordEnd(rec);
	if(b == nil)
		return;
	// a free or out of date slot, else the next in turn
	int slot = -1;
	for(int i = 0; i < 4 && slot < 0; i++)
		if(header->bake[i] == nil || header->bakeEpoch[i] != bakeEpoch)
			slot = i;
	if(slot < 0){
		slot = header->bakeNext;
		header->bakeNext = (header->bakeNext + 1) & 3;
	}
	header->bake[slot] = b;
	header->bakeKey[slot] = key;
	header->bakeEpoch[slot] = bakeEpoch;
	header->bakeRecords++;
}

// The world matrix for the model, with the decoding of compact positions
// folded in: model = centre + (q/32768)*(32768*step).
static void
setAtomicWorldMatrix(Atomic *atomic, InstanceDataHeader *header)
{
	Matrix *ltm = atomic->getFrame()->getLTM();
	if(!header->compactPos){
		setWorldMatrix(ltm);
		return;
	}
	float32 s = header->posStep*32768.0f;
	const V3d &c = header->posCenter;
	Matrix m = *ltm;
	m.right = scale(ltm->right, s);
	m.up = scale(ltm->up, s);
	m.at = scale(ltm->at, s);
	m.pos.x = ltm->pos.x + ltm->right.x*c.x + ltm->up.x*c.y + ltm->at.x*c.z;
	m.pos.y = ltm->pos.y + ltm->right.y*c.x + ltm->up.y*c.y + ltm->at.y*c.z;
	m.pos.z = ltm->pos.z + ltm->right.z*c.x + ltm->up.z*c.y + ltm->at.z*c.z;
	setWorldMatrix(&m);
}

// Compact UVs: the GE reads q/32768, the model wants offset + q/32767*range.
// Set around the model's draws (outside the recorded commands), and put
// back to what the rest of the device expects (scale 1, offset 0).
static void
beginCompactUV(InstanceDataHeader *header)
{
	if(!header->compactUV)
		return;
	sceGuTexScale(header->uvRange[0]*(32768.0f/32767.0f), header->uvRange[1]*(32768.0f/32767.0f));
	sceGuTexOffset(header->uvOffset[0], header->uvOffset[1]);
}

static void
endCompactUV(InstanceDataHeader *header)
{
	if(!header->compactUV)
		return;
	sceGuTexScale(1.0f, 1.0f);
	sceGuTexOffset(0.0f, 0.0f);
}

void
defaultRenderCB(Atomic *atomic, InstanceDataHeader *header)
{
	uint32 vt0 = vehProfPass ? sceKernelGetSystemTimeLow() : 0;
	uint32 flags = atomic->geometry->flags;
	setAtomicWorldMatrix(atomic, header);
	beginCompactUV(header);
	int32 lit = setupLights(atomic);
	if(lit && header->compactPos)
		disableDiffuseLights();
	chooseTess(atomic, header);
	clipSetup(atomic);
	uint32 vt1 = vehProfPass ? sceKernelGetSystemTimeLow() : 0;
	uint32 key = 0;
	unsigned int *rec;
	if(bakeLookup(header, lit, &key, &rec)){
		clip.active = false;
		endCompactUV(header);
		if(vehProfPass)
			vehProfPart(header, vt0, vt1, sceKernelGetSystemTimeLow());
		return;
	}
	InstanceData *inst = header->inst;
	for(uint32 n = 0; n < header->numMeshes; n++, inst++)
		renderMeshBase(atomic, header, inst, flags, lit);
	clip.active = false;
	bakeStore(header, key, rec);
	endCompactUV(header);
	if(vehProfPass)
		vehProfPart(header, vt0, vt1, sceKernelGetSystemTimeLow());
}

ObjPipeline*
makeDefaultPipeline(void)
{
	ObjPipeline *pipe = ObjPipeline::create();
	pipe->instanceCB = defaultInstanceCB;
	pipe->renderCB = defaultRenderCB;
	return pipe;
}

//
// MatFX: base pass plus an optional additive environment pass
//

static RawMatrix normal2texcoord = {
	{ 0.5f,  0.0f, 0.0f }, 0.0f,
	{ 0.0f, -0.5f, 0.0f }, 0.0f,
	{ 0.0f,  0.0f, 1.0f }, 0.0f,
	{ 0.5f,  0.5f, 0.0f }, 1.0f
};

// The shine (environment map) of a model's reflective meshes, after all its
// meshes were drawn: the model itself is then an ordinary one, recorded
// and replayed (bake), and the shine's states, texture matrix and colour
// mode are set once for the model, not around every mesh (which also set
// the lights up again after each). It adds light and doesn't write depth,
// so drawing it after the other meshes looks the same. It fades out with
// the distance (envMapFadeStart .. envMapFadeEnd): far away it's a few
// pixels, and most cars in traffic are.
float32 envMapFadeStart = 25.0f, envMapFadeEnd = 45.0f;
uint32 envStats[6];	// models with a shine drawn, meshes, models too far, microseconds drawing it, of the models: replayed, recorded (log)

// the shine's texture matrix: model normal -> world -> env frame space -> uv
static void
setEnvTexMatrix(Atomic *atomic, Frame *frame)
{
	Matrix invMat;
	Matrix::invert(&invMat, frame->getLTM());
	RawMatrix inv, world, tmp, envMtx;
	convMatrix(&inv, &invMat);
	inv.pos.set(0.0f, 0.0f, 0.0f);
	convMatrix(&world, atomic->getFrame()->getLTM());
	world.pos.set(0.0f, 0.0f, 0.0f);
	float uscale = fabs(normal2texcoord.right.x);
	normal2texcoord.right.x = MatFX::envMapFlipU ? -uscale : uscale;
	RawMatrix::mult(&tmp, &world, &inv);
	RawMatrix::mult(&envMtx, &tmp, &normal2texcoord);
	ScePspFMatrix4 texMat;
	memcpy(&texMat, &envMtx, sizeof(texMat));
	sceGuSetMatrix(GU_TEXTURE, &texMat);
}

// what the shine's recorded commands depend on: the context, the fade, the
// colour way, and every reflective mesh's texture, colour and strength
static uint32
envBakeKeyFor(InstanceDataHeader *header, float32 fade, bool vertexColours)
{
	uint32 k = bakeContextKey(0) ^ 0x5BD1E995u;
	k = (k ^ (uint32)(fade*8.0f + 0.5f)) * 0x01000193u;
	k = (k ^ (vertexColours ? 1u : 0u) ^ (MatFX::envMapUseMatColor ? 2u : 0u)) * 0x01000193u;
	InstanceData *inst = header->inst;
	for(uint32 n = 0; n < header->numMeshes; n++, inst++){
		MatFX *matfx = MatFX::get(inst->material);
		if(matfx == nil || matfx->type != MatFX::ENVMAP)
			continue;
		MatFX::Env *env = &matfx->fx[0].env;
		if(env->tex == nil || env->coefficient <= 0.0f)
			continue;
		RGBA col = MatFX::envMapUseMatColor ? inst->material->color : MatFX::envMapColor;
		uint32 coef;
		memcpy(&coef, &env->coefficient, 4);
		k = (k ^ (uint32)(uintptr)env->tex) * 0x01000193u;
		k = (k ^ (col.red | col.green<<8 | col.blue<<16 | (uint32)col.alpha<<24)) * 0x01000193u;
		k = (k ^ coef) * 0x01000193u;
	}
	return k;
}

static void
renderEnvPasses(Atomic *atomic, InstanceDataHeader *header)
{
	Geometry *geo = atomic->geometry;
	if(!(geo->flags & Geometry::NORMALS))
		return;
	// any reflective mesh?
	InstanceData *inst = header->inst;
	uint32 n;
	for(n = 0; n < header->numMeshes; n++, inst++){
		MatFX *matfx = MatFX::get(inst->material);
		if(matfx && matfx->type == MatFX::ENVMAP && matfx->fx[0].env.tex && matfx->fx[0].env.coefficient > 0.0f)
			break;
	}
	if(n == header->numMeshes)
		return;

	// the distance fade
	Camera *cam = (Camera*)engine->currentCamera;
	V3d d = sub(atomic->getFrame()->getLTM()->pos, cam->getFrame()->getLTM()->pos);
	float32 dist = length(d);
	float32 fade = 1.0f;
	if(dist >= envMapFadeEnd){
		envStats[2]++;
		return;
	}
	if(dist > envMapFadeStart && envMapFadeEnd > envMapFadeStart)
		fade = (envMapFadeEnd - dist) / (envMapFadeEnd - envMapFadeStart);

	uint32 srcblend = rw::GetRenderState(SRCBLEND);
	uint32 dstblend = rw::GetRenderState(DESTBLEND);
	uint32 zwrite = rw::GetRenderState(ZWRITEENABLE);
	rw::SetRenderState(SRCBLEND, BLENDSRCALPHA);
	rw::SetRenderState(DESTBLEND, BLENDONE);
	rw::SetRenderState(ZWRITEENABLE, 0);
	rw::SetRenderState(VERTEXALPHA, 1);
	// a layout with vertex colours can't leave them out of the stride, and
	// the GE would take them for the colour: there the colour comes from a
	// fixed blend factor instead (texture * colour * coefficient + screen)
	bool vertexColours = (header->vertexType & GU_COLOR_BITS) != 0;

	// Recorded like the models (bake): the commands of the whole pass are
	// recorded once and called after, with the texture matrix (which follows
	// the camera and the model) set before the call. Only when all its
	// reflective meshes use one frame (usually all: the camera's), outside
	// the CPU clipping and the split triangles near the camera. The fade is
	// then in eighths, so a car moving through it records a few versions.
	Frame *oneFrame = nil;
	bool sameFrame = true;
	uint32 envMeshes = 0;
	for(inst = header->inst, n = 0; n < header->numMeshes; n++, inst++){
		MatFX *matfx = MatFX::get(inst->material);
		if(matfx == nil || matfx->type != MatFX::ENVMAP)
			continue;
		MatFX::Env *env = &matfx->fx[0].env;
		if(env->tex == nil || env->coefficient <= 0.0f)
			continue;
		Frame *frame = env->frame ? env->frame : cam->getFrame();
		if(oneFrame == nil) oneFrame = frame;
		else if(frame != oneFrame) sameFrame = false;
		envMeshes++;
	}
	bool canBake = sameFrame && oneFrame && bakeAllowed && bakeEnabled && !clip.active && !drawTess;
	unsigned int *rec = nil;
	uint32 key = 0;
	if(canBake){
		fade = floorf(fade*8.0f + 0.5f)*(1.0f/8.0f);
		if(fade <= 0.0f){
			envStats[2]++;
			rw::SetRenderState(SRCBLEND, srcblend);
			rw::SetRenderState(DESTBLEND, dstblend);
			rw::SetRenderState(ZWRITEENABLE, zwrite);
			return;
		}
		setEnvTexMatrix(atomic, oneFrame);
		key = envBakeKeyFor(header, fade, vertexColours);
		for(int i = 0; i < 4; i++)
			if(header->envBake[i] && header->envBakeEpoch[i] == bakeEpoch && header->envBakeKey[i] == key){
				if(bakeReplay(header->envBake[i], 1)){	// (the shine leaves the lights alone)
					drawCalls += envMeshes;
					envStats[0]++;
					envStats[1] += envMeshes;
					envStats[4]++;
					forgetGeStateKeepLights();
					rw::SetRenderState(SRCBLEND, srcblend);
					rw::SetRenderState(DESTBLEND, dstblend);
					rw::SetRenderState(ZWRITEENABLE, zwrite);
					return;
				}
				break;
			}
		if(header->bakeRecEpoch != bakeEpoch){
			header->bakeRecEpoch = bakeEpoch;
			header->bakeRecords = 0;
		}
		if(header->bakeRecords < 12)
			rec = bakeRecordStart(1);	// (1: the lights are left as they are)
	}
	setLighting(0);
	Frame *matFrame = nil;
	bool first = true;
	for(inst = header->inst, n = 0; n < header->numMeshes; n++, inst++){
		MatFX *matfx = MatFX::get(inst->material);
		if(matfx == nil || matfx->type != MatFX::ENVMAP)
			continue;
		MatFX::Env *env = &matfx->fx[0].env;
		if(env->tex == nil || env->coefficient <= 0.0f)
			continue;
		Frame *frame = env->frame ? env->frame : cam->getFrame();
		if(first){
			sceGuTexMapMode(GU_TEXTURE_MATRIX, 0, 1);
			sceGuTexProjMapMode(GU_NORMALIZED_NORMAL);
		}
		if(!canBake && (first || frame != matFrame))
			setEnvTexMatrix(atomic, frame);	// (the same for every mesh with the same frame: usually all)
		matFrame = frame;
		first = false;
		// (both send nothing when it's the texture of the mesh before)
		setTexture(env->tex);
		prepareGeometryDraw();

		RGBA col = MatFX::envMapUseMatColor ? inst->material->color : MatFX::envMapColor;
		float a = env->coefficient;
		if(a > 1.0f) a = 1.0f;
		a *= fade;
		if(vertexColours){
			uint32 f = (uint32)(col.red*a) | (uint32)(col.green*a)<<8 | (uint32)(col.blue*a)<<16;
			sceGuTexFunc(GU_TFX_REPLACE, GU_TCC_RGB);
			sceGuBlendFunc(GU_ADD, GU_FIX, GU_FIX, f, 0xFFFFFF);
		}else
			sceGuColor(col.red | col.green<<8 | col.blue<<16 | (uint32)(a*255.0f)<<24);
		drawIndexed(header, inst, header->vertexType);
		drawCalls++;
		envStats[1]++;
	}
	if(!first){
		envStats[0]++;
		sceGuTexMapMode(GU_TEXTURE_COORDS, 0, 1);
	}
	if(rec){
		uint32 *b = bakeRecordEnd(rec);
		if(b){
			int slot = -1;
			for(int i = 0; i < 4 && slot < 0; i++)
				if(header->envBake[i] == nil || header->envBakeEpoch[i] != bakeEpoch)
					slot = i;
			if(slot < 0){
				slot = header->envBakeNext;
				header->envBakeNext = (header->envBakeNext + 1) & 3;
			}
			header->envBake[slot] = b;
			header->envBakeKey[slot] = key;
			header->envBakeEpoch[slot] = bakeEpoch;
			header->bakeRecords++;
			envStats[5]++;
		}
	}
	if(!first){
		// sceGuColor changed the material colour, make the next mesh resend it
		// (the lights weren't touched); with vertex colours the texture
		// function and blend were set behind the caches too
		if(vertexColours)
			forgetGeStateKeepLights();
		else
			invalidateMaterialCache();
	}
	rw::SetRenderState(SRCBLEND, srcblend);
	rw::SetRenderState(DESTBLEND, dstblend);
	rw::SetRenderState(ZWRITEENABLE, zwrite);
}

static void
matfxRenderCB(Atomic *atomic, InstanceDataHeader *header)
{
	uint32 vt0 = vehProfPass ? sceKernelGetSystemTimeLow() : 0;
	uint32 flags = atomic->geometry->flags;
	// (a compact model has no normals, so never an environment pass, which
	// would need the texture scale back at 1)
	setAtomicWorldMatrix(atomic, header);
	beginCompactUV(header);
	int32 lit = setupLights(atomic);
	if(lit && header->compactPos)
		disableDiffuseLights();
	chooseTess(atomic, header);
	clipSetup(atomic);
	uint32 vt1 = vehProfPass ? sceKernelGetSystemTimeLow() : 0;
	// the model as the default pipeline draws it (recorded and replayed),
	// then its shine
	uint32 key = 0;
	unsigned int *rec = nil;
	if(!bakeLookup(header, lit, &key, &rec)){
		InstanceData *inst = header->inst;
		for(uint32 n = 0; n < header->numMeshes; n++, inst++)
			renderMeshBase(atomic, header, inst, flags, lit);
		bakeStore(header, key, rec);
	}
	if(vehProfPass)
		vehProfPart(header, vt0, vt1, sceKernelGetSystemTimeLow());
	if(envMapEnabled){
		uint32 envT0 = sceKernelGetSystemTimeLow();
		renderEnvPasses(atomic, header);
		envStats[3] += sceKernelGetSystemTimeLow() - envT0;
	}
	clip.active = false;
	endCompactUV(header);
}

ObjPipeline*
makeMatFXPipeline(void)
{
	ObjPipeline *pipe = ObjPipeline::create();
	pipe->instanceCB = defaultInstanceCB;
	pipe->renderCB = matfxRenderCB;
	pipe->pluginID = ID_MATFX;
	pipe->pluginData = 0;
	return pipe;
}

//
// Skin: hardware skinning, triangles are split into batches of at most 8 bones
//

struct SkinVertKey
{
	uint32 orig;
};

// bones influencing a vertex (weight > 0)
static int32
vertexBones(Skin *skin, int32 v, uint8 *bones)
{
	int32 n = 0;
	for(int32 k = 0; k < 4; k++)
		if(skin->weights[v*4+k] > 0.0f){
			uint8 b = skin->indices[v*4+k];
			int32 j;
			for(j = 0; j < n; j++)
				if(bones[j] == b) break;
			if(j == n)
				bones[n++] = b;
		}
	return n;
}

// The batches and vertices of a skinned model, in two passes over its
// triangles: the first only counts (o->verts nil), the second writes into
// buffers of exactly that size. Before, the vertices went into a scratch
// buffer for the worst case (3 per triangle) and were copied out: 100-450 KB
// in one piece for a cutscene character, which a cut-up heap didn't have
// (The Party's characters stayed invisible). Both passes make the same
// choices, so the counts match.
struct SkinOut
{
	uint8 *verts;	// nil: count only
	uint16 *idx;
	SkinBatch *batches;
	uint32 *batchIndexStart, *batchIndexCount;
	uint32 numVerts, numIdx, numBatches;
};

static void
skinBuild(Geometry *geo, InstanceDataHeader *header, Skin *skin, VertLayout *lp, int32 *remap, SkinOut *o)
{
	VertLayout &l = *lp;
	MeshHeader *meshh = geo->meshHeader;
	bool strip = meshh->flags == MeshHeader::TRISTRIP;
	bool write = o->verts != nil;
	Mesh *mesh = meshh->getMeshes();
	SkinBatch countBatch;	// (the count pass keeps the current batch here)
	o->numVerts = o->numIdx = o->numBatches = 0;

	uint8 prevBones[8];	// slots of the previous batch (across meshes)
	memset(prevBones, 0xFF, 8);
	InstanceData *inst = header->inst;
	for(uint32 mi = 0; mi < meshh->numMeshes; mi++, inst++){
		Mesh *ms = &mesh[mi];
		inst->firstBatch = o->numBatches;
		inst->numBatches = 0;
		inst->vertexAlpha = 0;

		SkinBatch *b = nil;
		uint32 batchFirstVert = 0;
		int32 batchUsed = 0;
		// the triangles, read straight from the mesh (no list)
		for(uint32 i = 0; i+2 < ms->numIndices; i += strip ? 1 : 3){
			uint16 tri[3];
			uint16 ia = ms->indices[i], ib = ms->indices[i+1], ic = ms->indices[i+2];
			if(strip){
				if(ia == ib || ib == ic || ia == ic)
					continue;
				if(i & 1){ tri[0] = ib; tri[1] = ia; tri[2] = ic; }
				else{ tri[0] = ia; tri[1] = ib; tri[2] = ic; }
			}else{
				tri[0] = ia; tri[1] = ib; tri[2] = ic;
			}
			// bones this triangle needs
			uint8 tb[12];
			int32 ntb = 0;
			for(int32 k = 0; k < 3; k++){
				uint8 vb[4];
				int32 nvb = vertexBones(skin, tri[k], vb);
				for(int32 j = 0; j < nvb; j++){
					int32 m;
					for(m = 0; m < ntb; m++)
						if(tb[m] == vb[j]) break;
					if(m == ntb) tb[ntb++] = vb[j];
				}
			}
			if(ntb > 8) ntb = 8;	// pathological, extra influences get dropped below

			// does it fit the current batch?
			// Bones keep the GE slot they had in the previous batch where
			// possible, so the renderer doesn't upload them again
			// (unused slots hold 0xFF, which the renderer skips).
			bool fits = false;
			if(b){
				int32 need = 0;
				for(int32 j = 0; j < ntb; j++){
					uint32 m;
					for(m = 0; m < 8; m++)
						if(b->bones[m] == tb[j]) break;
					if(m == 8) need++;
				}
				fits = batchUsed + need <= 8;
			}
			if(!fits){
				if(b)
					memcpy(prevBones, b->bones, 8);
				b = write ? &o->batches[o->numBatches] : &countBatch;
				if(write){
					o->batchIndexStart[o->numBatches] = o->numIdx;
					o->batchIndexCount[o->numBatches] = 0;
				}
				o->numBatches++;
				inst->numBatches++;
				memset(b, 0, sizeof(SkinBatch));
				memset(b->bones, 0xFF, 8);
				batchUsed = 0;
				b->vertexOffset = o->numVerts*l.stride;
				batchFirstVert = o->numVerts;
				for(int32 v = 0; v < geo->numVertices; v++)
					remap[v] = -1;
			}
			for(int32 j = 0; j < ntb; j++){
				uint32 m;
				for(m = 0; m < 8; m++)
					if(b->bones[m] == tb[j]) break;
				if(m < 8 || batchUsed >= 8)
					continue;
				// the slot it had before, else a free slot whose old bone
				// isn't wanted here, else any free slot
				int32 slot = -1;
				for(int32 q = 0; q < 8; q++)
					if(prevBones[q] == tb[j] && b->bones[q] == 0xFF){ slot = q; break; }
				if(slot < 0)
					for(int32 q = 0; q < 8; q++)
						if(b->bones[q] == 0xFF && prevBones[q] == 0xFF){ slot = q; break; }
				if(slot < 0)
					for(int32 q = 0; q < 8; q++){
						if(b->bones[q] != 0xFF) continue;
						bool wanted = false;
						for(int32 r = 0; r < ntb; r++)
							if(prevBones[q] == tb[r]) wanted = true;
						if(!wanted){ slot = q; break; }
					}
				if(slot < 0)
					for(int32 q = 0; q < 8; q++)
						if(b->bones[q] == 0xFF){ slot = q; break; }
				b->bones[slot] = tb[j];
				batchUsed++;
				if((uint32)slot + 1 > b->numBones)
					b->numBones = slot + 1;
			}
			// emit vertices
			for(int32 k = 0; k < 3; k++){
				int32 v = tri[k];
				if(remap[v] < 0){
					if(write){
						uint8 *dst = o->verts + o->numVerts*l.stride;
						memset(dst, 0, l.stride);
						writeVertex(dst, &l, geo, v);
						// weights into batch slots, 0x80 = 1.0
						float wsum = 0.0f;
						float w8[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };
						for(int32 q = 0; q < 4; q++){
							float w = skin->weights[v*4+q];
							if(w <= 0.0f) continue;
							uint8 bone = skin->indices[v*4+q];
							for(uint32 m = 0; m < b->numBones; m++)
								if(b->bones[m] == bone){
									w8[m] += w;
									wsum += w;
									break;
								}
						}
						if(wsum <= 0.0f){
							// no influence in this batch: all on the first used slot
							int32 q0 = 0;
							while(q0 < 7 && b->bones[q0] == 0xFF) q0++;
							w8[q0] = 1.0f; wsum = 1.0f;
						}
						int32 total = 0;
						for(int32 q = 0; q < 8; q++){
							int32 iw = (int32)(w8[q]/wsum*128.0f + 0.5f);
							dst[l.offWeights+q] = iw;
							total += iw;
						}
						// fix rounding so the weights add up to exactly 1
						if(total != 128){
							int32 best = 0;
							for(int32 q = 1; q < 8; q++)
								if(dst[l.offWeights+q] > dst[l.offWeights+best]) best = q;
							dst[l.offWeights+best] += 128 - total;
						}
						if(geo->flags & Geometry::PRELIT && geo->colors[v].alpha != 0xFF)
							inst->vertexAlpha = 1;
					}
					remap[v] = o->numVerts - batchFirstVert;
					o->numVerts++;
					b->numVertices++;
				}
				if(write){
					o->idx[o->numIdx] = remap[v];
					o->batchIndexCount[o->numBatches-1]++;
				}
				o->numIdx++;
			}
		}
		if(b)
			memcpy(prevBones, b->bones, 8);
	}
}

void
skinInstanceCB(Geometry *geo, InstanceDataHeader *header, bool32 reinstance)
{
	Skin *skin = Skin::get(geo);
	VertLayout l;
	layoutFor(&l, geo, 8);

	if(reinstance){
		// rebuilding the batches is expensive; skinned geometry is never locked in practice
		return;
	}

	// (these may fail with the heap cut up: then the model isn't drawn yet,
	// see instMalloc)
	int32 *remap = (int32*)instMalloc(geo->numVertices*sizeof(int32));
	if(remap == nil){
		header->vertexBuffer = nil;	// (instance() gives up on it)
		return;
	}
	SkinOut o;
	memset(&o, 0, sizeof(o));
	skinBuild(geo, header, skin, &l, remap, &o);	// count
	uint32 numVerts = o.numVerts, numIdx = o.numIdx, numBatches = o.numBatches;
	uint32 nb = numBatches ? numBatches : 1;

	// the mesh's own index buffer isn't used for skinned models: room first
	free16(header->indexBuffer);
	header->indexBuffer = nil;
	o.idx = (uint16*)instMalloc16(numIdx*2 + 2);
	o.verts = o.idx ? (uint8*)instMalloc16(numVerts*l.stride + 16) : nil;
	o.batches = o.verts ? (SkinBatch*)instMalloc(nb*sizeof(SkinBatch)) : nil;
	o.batchIndexStart = o.batches ? (uint32*)instMalloc(nb*sizeof(uint32)) : nil;
	o.batchIndexCount = o.batchIndexStart ? (uint32*)instMalloc(nb*sizeof(uint32)) : nil;
	if(o.batchIndexCount == nil){
		free16(o.idx);
		free16(o.verts);
		if(o.batches) rwFree(o.batches);
		if(o.batchIndexStart) rwFree(o.batchIndexStart);
		rwFree(remap);
		header->vertexBuffer = nil;	// (instance() gives up on it)
		return;
	}
	skinBuild(geo, header, skin, &l, remap, &o);	// write
	assert(o.numVerts == numVerts && o.numIdx == numIdx && o.numBatches == numBatches);

	applyLayout(header, &l);	// (skinned: never compact, weights)
	header->primType = GU_TRIANGLES;
	header->indexBuffer = o.idx;
	header->vertexBuffer = o.verts;
	header->batches = o.batches;
	for(uint32 i = 0; i < numBatches; i++){
		// reuse numVertices of the batch as index count, vertexOffset stays
		header->batches[i].numVertices = o.batchIndexCount[i];
		header->batches[i].vertexType = header->vertexType;
		header->batches[i].indexOffset = o.batchIndexStart[i]*2;
		header->batches[i].primType = GU_TRIANGLES;
	}
	header->numBatches = numBatches;
	// index range of each mesh
	InstanceData *inst = header->inst;
	for(uint32 mi = 0; mi < header->numMeshes; mi++, inst++){
		inst->indexOffset = inst->numBatches ? o.batchIndexStart[inst->firstBatch] : 0;
		inst->numIndex = 0;
		for(uint32 bi = 0; bi < inst->numBatches; bi++)
			inst->numIndex += o.batchIndexCount[inst->firstBatch+bi];
	}
	header->totalNumIndex = numIdx;
	header->totalNumVertex = numVerts;
	sceKernelDcacheWritebackRange(header->vertexBuffer, numVerts*l.stride);
	sceKernelDcacheWritebackRange(header->indexBuffer, numIdx*2);

	rwFree(remap);
	rwFree(o.batchIndexStart);
	rwFree(o.batchIndexCount);
}

static Matrix skinMatrices[256];

// returns true when the matrices are in world space
static bool
computeSkinMatrices(Atomic *a, Skin *skin)
{
	HAnimHierarchy *hier = Skin::getHierarchy(a);
	int32 n = skin->numBones;
	if(n > 256) n = 256;
	if(hier){
		Matrix *invMats = (Matrix*)skin->inverseMatrices;
		if(hier->flags & HAnimHierarchy::LOCALSPACEMATRICES){
			for(int32 i = 0; i < hier->numNodes && i < n; i++){
				invMats[i].flags = 0;
				Matrix::mult(&skinMatrices[i], &invMats[i], &hier->matrices[i]);
			}
		}else{
			// bones are in world space: give them to the GE as they are and
			// draw with an identity world matrix (one matrix multiply less
			// per bone than going back into the atomic's space)
			for(int32 i = 0; i < hier->numNodes && i < n; i++){
				invMats[i].flags = 0;
				Matrix::mult(&skinMatrices[i], &invMats[i], &hier->matrices[i]);
				// camera relative, see setWorldMatrix
				skinMatrices[i].pos.x -= camWorldPos.x;
				skinMatrices[i].pos.y -= camWorldPos.y;
				skinMatrices[i].pos.z -= camWorldPos.z;
			}
			return true;
		}
	}else{
		for(int32 i = 0; i < n; i++)
			skinMatrices[i].setIdentity();
	}
	return false;
}

static inline void
toGeMatrix(ScePspFMatrix4 *out, const Matrix *m)
{
	out->x.x = m->right.x; out->x.y = m->right.y; out->x.z = m->right.z; out->x.w = 0.0f;
	out->y.x = m->up.x;    out->y.y = m->up.y;    out->y.z = m->up.z;    out->y.w = 0.0f;
	out->z.x = m->at.x;    out->z.y = m->at.y;    out->z.z = m->at.z;    out->z.w = 0.0f;
	out->w.x = m->pos.x;   out->w.y = m->pos.y;   out->w.z = m->pos.z;   out->w.w = 1.0f;
}

// a bone matrix with the decoding of compact positions folded in (as
// setAtomicWorldMatrix does for the world matrix): model = centre + q*s
static inline void
foldCompact(Matrix *out, const Matrix *m, InstanceDataHeader *header)
{
	float32 s = header->posStep*32768.0f;
	const V3d &c = header->posCenter;
	*out = *m;
	out->right = scale(m->right, s);
	out->up = scale(m->up, s);
	out->at = scale(m->at, s);
	out->pos.x = m->pos.x + m->right.x*c.x + m->up.x*c.y + m->at.x*c.z;
	out->pos.y = m->pos.y + m->right.y*c.x + m->up.y*c.y + m->at.y*c.z;
	out->pos.z = m->pos.z + m->right.z*c.x + m->up.z*c.y + m->at.z*c.z;
}

void
skinRenderCB(Atomic *atomic, InstanceDataHeader *header)
{
	Geometry *geo = atomic->geometry;
	uint32 flags = geo->flags;
	Skin *skin = Skin::get(geo);
	int32 lit = setupLights(atomic);
	beginCompactUV(header);
	if(computeSkinMatrices(atomic, skin)){
		static Matrix ident;
		static bool identInit;
		if(!identInit){ ident.setIdentity(); identInit = true; }
		setWorldMatrixCameraSpace(&ident);
	}else
		setWorldMatrix(atomic->getFrame()->getLTM());

	// which bone is loaded in each GE bone slot; unused slots don't matter
	// (their weights are 0) so they are never cleared
	int32 slotBone[8];
	for(int32 i = 0; i < 8; i++) slotBone[i] = -1;

	InstanceData *inst = header->inst;
	for(uint32 mi = 0; mi < header->numMeshes; mi++, inst++){
		if(inst->numBatches == 0)
			continue;
		Material *m = inst->material;
		setMaterialLighting(atomic, flags, m->color, m->surfaceProps,
			!!(flags & Geometry::PRELIT), lit);
		setTexture(m->texture);
		rw::SetRenderState(VERTEXALPHA, inst->vertexAlpha || m->color.alpha != 0xFF);
		prepareGeometryDraw();

		for(uint32 bi = 0; bi < inst->numBatches; bi++){
			SkinBatch *b = &header->batches[inst->firstBatch + bi];
			for(uint32 s = 0; s < b->numBones && s < 8; s++){
				int32 bone = b->bones[s];
				if(bone >= skin->numBones || slotBone[s] == bone)
					continue;
				if(header->compactPos){
					Matrix f;
					foldCompact(&f, &skinMatrices[bone], header);
					setBoneMatrix(s, &f);
				}else
					setBoneMatrix(s, &skinMatrices[bone]);
				slotBone[s] = bone;
			}
			drawArray(b->primType, b->vertexType, b->numVertices,
				(uint8*)header->indexBuffer + b->indexOffset, header->vertexBuffer + b->vertexOffset);
			drawCalls++;
		}
	}
	endCompactUV(header);
}

ObjPipeline*
makeSkinPipeline(void)
{
	ObjPipeline *pipe = ObjPipeline::create();
	pipe->instanceCB = skinInstanceCB;
	pipe->renderCB = skinRenderCB;
	pipe->pluginID = ID_SKIN;
	pipe->pluginData = 1;
	return pipe;
}

static void*
skinOpen(void *o, int32, int32)
{
	skinGlobals.pipelines[PLATFORM_PSP] = makeSkinPipeline();
	return o;
}

static void*
skinClose(void *o, int32, int32)
{
	((ObjPipeline*)skinGlobals.pipelines[PLATFORM_PSP])->destroy();
	skinGlobals.pipelines[PLATFORM_PSP] = nil;
	return o;
}

void
initSkin(void)
{
	Driver::registerPlugin(PLATFORM_PSP, 0, ID_SKIN,
	                       skinOpen, skinClose);
}

static void*
matfxOpen(void *o, int32, int32)
{
	matFXGlobals.pipelines[PLATFORM_PSP] = makeMatFXPipeline();
	return o;
}

static void*
matfxClose(void *o, int32, int32)
{
	((ObjPipeline*)matFXGlobals.pipelines[PLATFORM_PSP])->destroy();
	matFXGlobals.pipelines[PLATFORM_PSP] = nil;
	return o;
}

void
initMatFX(void)
{
	Driver::registerPlugin(PLATFORM_PSP, 0, ID_MATFX,
	                       matfxOpen, matfxClose);
}

//
// Models that come ready for the GE (the converter made their GE copy on
// the PC, pspmodel.h): the buffers are read straight from the file, there
// are no PC arrays to read, convert and drop, and nothing to do at the first
// draw. Only the cell grid of the CPU clipping is made here (it depends on
// the clipping setting).
//
// A model ready for the GE that found no memory for its buffers: the
// geometry's read fails (geometry.cpp), so its load does and the streaming
// asks for it again. (The plugin's return value isn't looked at: before, it
// loaded with nothing to draw and stayed invisible.)
bool nativeNoMemory;
uint32 nativeStats[3];	// models read ready for the GE, their bytes, ones that couldn't be (log)
uint32 nativeSkinStats[2];	// of those, skinned ones and their bytes

void
addModelMemory(Geometry *geo, ModelMemory *m)
{
	Skin *skin = Skin::get(geo);
	int k = skin && skin->numBones ? 1 : 0;
	m->models[k]++;
	InstanceDataHeader *h = (InstanceDataHeader*)geo->instData;
	if(h && h->platform == PLATFORM_PSP){
		if(h->nativeBytes){
			m->readyMade[k]++;
			m->geBytes[k] += h->nativeBytes;
		}else
			m->geBytes[k] += h->totalNumVertex*h->stride + h->totalNumIndex*2;
		m->geBytes[k] += h->numBatches*sizeof(SkinBatch) + h->numMeshes*sizeof(InstanceData);
	}else
		m->waiting[k]++;
	if(geo->morphTargets && geo->morphTargets[0].vertices){
		uint32 per = 12;
		if(geo->morphTargets[0].normals) per += 12;
		uint32 pc = geo->numVertices*per*geo->numMorphTargets;
		if(geo->colors) pc += geo->numVertices*4;
		for(int32 i = 0; i < geo->numTexCoordSets; i++)
			if(geo->texCoords[i]) pc += geo->numVertices*8;
		if(geo->triangles) pc += geo->numTriangles*8;
		m->pcBytes[k] += pc;
	}
	MeshHeader *mh = geo->meshHeader;
	if(mh && mh->numMeshes && mh->getMeshes()[0].indices)
		m->indexListBytes[k] += mh->totalIndices*sizeof(uint16);
	if(skin){
		if(skin->weights)
			m->weightBytes += geo->numVertices*20;
		m->boneBytes += skin->numBones*64;
	}
}

// a skinned one (pspmodel.h, NativeSkinHead): its batches are what
// skinInstanceCB would have made
static Stream*
readNativeSkinned(Stream *stream, Geometry *geo, uint32 length)
{
	NativeSkinHead h;
	uint32 left = length - 8;
	if(left < sizeof(h)){
		stream->seek(left);
		nativeStats[2]++;
		return stream;
	}
	stream->read8(&h, sizeof(h));
	left -= sizeof(h);
	if(!nativeSkinHeadValid(&h, length)){
		stream->seek(left);
		nativeStats[2]++;
		return stream;
	}
	InstanceDataHeader *header = rwNewT(InstanceDataHeader, 1, MEMDUR_EVENT | ID_GEOMETRY);
	memset(header, 0, sizeof(InstanceDataHeader));
	header->platform = PLATFORM_PSP;
	header->tessJob = -1;
	header->serialNumber = geo->meshHeader ? geo->meshHeader->serialNum : 0;
	header->numMeshes = h.numMeshes;
	header->primType = GU_TRIANGLES;
	header->offUV = header->offColor = header->offNormal = header->offPos = -1;
	header->compactPos = h.compactPos;
	header->compactUV = h.compactUV;
	header->posStep = h.posStep;
	header->posCenter.x = h.posCenter[0];
	header->posCenter.y = h.posCenter[1];
	header->posCenter.z = h.posCenter[2];
	header->uvOffset[0] = h.uvOffset[0];
	header->uvOffset[1] = h.uvOffset[1];
	header->uvRange[0] = h.uvRange[0];
	header->uvRange[1] = h.uvRange[1];
	header->totalNumVertex = h.numVertices;
	header->totalNumIndex = 0;
	header->inst = rwNewT(InstanceData, h.numMeshes, MEMDUR_EVENT | ID_GEOMETRY);
	memset(header->inst, 0, h.numMeshes*sizeof(InstanceData));
	bool ok = true;
	for(uint32 i = 0; i < h.numMeshes; i++){
		NativeSkinMesh m;
		stream->read8(&m, sizeof(m));
		InstanceData *inst = &header->inst[i];
		uint32 mat = m.matIndex < (uint32)geo->matList.numMaterials ? m.matIndex : 0;
		inst->material = geo->matList.numMaterials ? geo->matList.materials[mat] : nil;
		inst->firstBatch = m.firstBatch;
		inst->numBatches = m.numBatches;
		inst->vertexAlpha = m.vertexAlpha;
		if(inst->material == nil || m.firstBatch + m.numBatches > h.numBatches)
			ok = false;
	}
	left -= h.numMeshes*sizeof(NativeSkinMesh);
	header->numBatches = h.numBatches;
	header->batches = h.numBatches ? (SkinBatch*)instMalloc(h.numBatches*sizeof(SkinBatch)) : nil;
	header->indexBuffer = (uint16*)instMalloc16(h.indexBytes + 2);
	header->vertexBuffer = (uint8*)instMalloc16(h.vertexBytes + 4);
	if(header->indexBuffer == nil || header->vertexBuffer == nil || (h.numBatches && header->batches == nil)){
		freeHeaderNow(header);
		stream->seek(left);
		if(ok)
			nativeNoMemory = true;	// (the model doesn't load: the streaming tries again)
		else
			nativeStats[2]++;
		return stream;
	}
	uint32 vtypes = 0;
	for(uint32 i = 0; i < h.numBatches; i++){
		NativeSkinBatch nb;
		stream->read8(&nb, sizeof(nb));
		SkinBatch *b = &header->batches[i];
		memset(b, 0, sizeof(SkinBatch));
		memcpy(b->bones, nb.bones, 8);
		b->numBones = nb.numBones;
		b->vertexType = nb.vertexType;
		b->vertexOffset = nb.vertexOffset;
		b->indexOffset = nb.indexOffset;
		b->numVertices = nb.numIndices;	// (the index count, as instanced ones)
		b->primType = nb.strip ? GU_TRIANGLE_STRIP : GU_TRIANGLES;
		uint32 isz = (nb.vertexType & GU_INDEX_BITS) == GU_INDEX_8BIT ? 1 : 2;
		// (the weight count is numBones-1 in the vertex type: 0 for a
		// batch of one bone, Donald Love's in The Party; it's the weight
		// format that says the vertices have weights)
		if(nb.numBones == 0 || nb.numBones > 8 || nb.strip > 1 || (nb.vertexType & GU_WEIGHT_BITS) != GU_WEIGHT_8BIT ||
		   (nb.vertexType & GU_WEIGHTS_BITS) != (uint32)GU_WEIGHTS(nb.numBones) ||
		   nb.indexOffset + nb.numIndices*isz > h.indexBytes || nb.vertexOffset >= h.vertexBytes ||
		   (nb.vertexOffset & 3) || (nb.indexOffset & 1))
			ok = false;
		vtypes |= nb.vertexType;
		header->totalNumIndex += nb.numIndices;
	}
	left -= h.numBatches*sizeof(NativeSkinBatch);
	if(!ok){
		freeHeaderNow(header);
		stream->seek(left);
		nativeStats[2]++;
		return stream;
	}
	stream->read8(header->indexBuffer, h.indexBytes);
	stream->read8(header->vertexBuffer, h.vertexBytes);
	header->nativeBytes = h.indexBytes + h.vertexBytes;
	left -= h.indexBytes + h.vertexBytes;
	if(left)
		stream->seek(left);
	// (a skinned vertex type: the clipping and splitting leave it alone)
	header->vertexType = vtypes | GU_WEIGHTS_BITS;
	header->stride = 0;
	sceKernelDcacheWritebackRange(header->indexBuffer, h.indexBytes);
	sceKernelDcacheWritebackRange(header->vertexBuffer, h.vertexBytes);
	geo->instData = header;
	nativeStats[0]++;
	nativeStats[1] += length;
	nativeSkinStats[0]++;
	nativeSkinStats[1] += length;
	return stream;
}

// The skin chunk of a skinned model ready for the GE: only the bones (the
// weights are in its batches), pspmodel.h
Stream*
readNativeSkin(Stream *stream, int32, void *object, int32 offset)
{
	Geometry *geometry = (Geometry*)object;
	uint32 length;
	if(!findChunk(stream, ID_STRUCT, &length, nil) || length < 8)
		return nil;
	uint32 platform = stream->readU32();
	uint8 hdr[4];
	stream->read8(hdr, 4);
	uint32 usedPad = (hdr[1] + 3) & ~3u;
	if(platform != PLATFORM_PSP || length != 8 + usedPad + hdr[0]*64u){
		// (not one of ours: no skin, the model isn't drawn)
		stream->seek(length - 8);
		return stream;
	}
	Skin *skin = rwNewT(Skin, 1, MEMDUR_EVENT | ID_SKIN);
	*PLUGINOFFSET(Skin*, geometry, offset) = skin;
	skin->init(hdr[0], hdr[1], 0);	// (no vertices: no weights and indices)
	skin->numWeights = hdr[2];
	if(hdr[1])
		stream->read8(skin->usedBones, hdr[1]);
	stream->seek(usedPad - hdr[1]);
	if(hdr[0])
		stream->read32(skin->inverseMatrices, hdr[0]*64);
	skin->numMeshes = 0;
	skin->rleSize = 0;
	return stream;
}

Stream*
readNativeData(Stream *stream, int32, void *object, int32, int32)
{
	Geometry *geo = (Geometry*)object;
	uint32 length;
	if(!findChunk(stream, ID_STRUCT, &length, nil))
		return nil;
	if(length < 8 + sizeof(NativeModelHead)){
		stream->seek(length);
		nativeStats[2]++;
		return stream;
	}
	uint32 platform = stream->readU32();
	uint32 version = stream->readU32();
	if(platform == PLATFORM_PSP && version == NATIVE_SKIN_VERSION)
		return readNativeSkinned(stream, geo, length);
	NativeModelHead h;
	stream->read8(&h, sizeof(h));
	uint32 left = length - 8 - sizeof(h);
	if(platform != PLATFORM_PSP || version != NATIVE_MODEL_VERSION ||
	   !nativeModelHeadValid(&h, geo->matList.numMaterials, length)){
		// (not drawn: the model needs converting again)
		stream->seek(left);
		nativeStats[2]++;
		return stream;
	}

	InstanceDataHeader *header = rwNewT(InstanceDataHeader, 1, MEMDUR_EVENT | ID_GEOMETRY);
	memset(header, 0, sizeof(InstanceDataHeader));
	header->platform = PLATFORM_PSP;
	header->tessJob = -1;
	header->serialNumber = geo->meshHeader ? geo->meshHeader->serialNum : 0;
	header->numMeshes = h.numMeshes;
	header->primType = h.primType;
	header->vertexType = h.vertexType;
	header->stride = h.stride;
	header->totalNumVertex = h.numVertices;
	header->totalNumIndex = h.numIndices;
	header->offUV = h.offUV;
	header->offColor = h.offColor;
	header->offNormal = h.offNormal;
	header->offPos = h.offPos;
	header->compactPos = h.compactPos;
	header->compactUV = h.compactUV;
	header->posStep = h.posStep;
	header->posCenter.x = h.posCenter[0];
	header->posCenter.y = h.posCenter[1];
	header->posCenter.z = h.posCenter[2];
	header->uvOffset[0] = h.uvOffset[0];
	header->uvOffset[1] = h.uvOffset[1];
	header->uvRange[0] = h.uvRange[0];
	header->uvRange[1] = h.uvRange[1];
	header->inst = rwNewT(InstanceData, h.numMeshes ? h.numMeshes : 1, MEMDUR_EVENT | ID_GEOMETRY);
	memset(header->inst, 0, (h.numMeshes ? h.numMeshes : 1)*sizeof(InstanceData));
	bool ok = true;
	for(uint32 i = 0; i < h.numMeshes; i++){
		NativeModelMesh m;
		stream->read8(&m, sizeof(m));
		InstanceData *inst = &header->inst[i];
		uint32 mat = m.matIndex < (uint32)geo->matList.numMaterials ? m.matIndex : 0;
		inst->material = geo->matList.numMaterials ? geo->matList.materials[mat] : nil;
		inst->minVert = m.minVert;
		inst->numVertices = m.numVertices;
		inst->numIndex = m.numIndices;
		inst->indexOffset = m.indexOffset;
		inst->vertexAlpha = m.vertexAlpha;
		if(inst->material == nil || m.indexOffset + m.numIndices > h.numIndices)
			ok = false;
	}
	left -= h.numMeshes*sizeof(NativeModelMesh);
	uint32 indexBytes = alignUp(h.numIndices*2, 4);
	header->indexBuffer = (uint16*)instMalloc16(h.numIndices*2 + 2);
	header->vertexBuffer = (uint8*)instMalloc16(h.numVertices*h.stride);
	if(!ok || header->indexBuffer == nil || header->vertexBuffer == nil){
		// no memory now (or a broken file): the model doesn't load; the
		// streaming tries it again later
		freeHeaderNow(header);
		stream->seek(left);
		if(ok)
			nativeNoMemory = true;
		else
			nativeStats[2]++;
		return stream;
	}
	stream->read8(header->indexBuffer, h.numIndices*2);
	stream->seek(indexBytes - h.numIndices*2);
	stream->read8(header->vertexBuffer, h.numVertices*h.stride);
	left -= indexBytes + h.numVertices*h.stride;
	if(left)
		stream->seek(left);
	sceKernelDcacheWritebackRange(header->indexBuffer, h.numIndices*2);
	sceKernelDcacheWritebackRange(header->vertexBuffer, h.numVertices*h.stride);
	header->nativeBytes = h.numIndices*2 + h.numVertices*h.stride;
	geo->instData = header;
	if(clipEnabled)
		buildChunks(header);
	nativeStats[0]++;
	nativeStats[1] += length;
	return stream;
}

#else

void *destroyNativeData(void *object, int32, int32) { return object; }
void initSkin(void) { }
void initMatFX(void) { }

#endif

}
}

