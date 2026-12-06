#include "common.h"

#include "AnimBlendSequence.h"
#include "MemoryHeap.h"

#ifdef ANIM_DELTA_COMPRESSION

#include <math.h>

// Fast 512-entry linearly-interpolated sin/cos LUT for uint16 [0, 2*PI) angles.
// Max error < 2e-5 (far below the 8/65536*2*PI = 7.7e-4 delta quantization step),
// ~30 cycles per quaternion on PSP MIPS32 with zero double-precision trig calls.
static float gAnimSinLut[512 + 128 + 2];
static bool gAnimSinLutReady;

static void
InitAnimSinLut(void)
{
	const float step = TWOPI / 512.0f;
	for(int i = 0; i < 512 + 128 + 2; i++)
		gAnimSinLut[i] = sinf((float)i * step);
	gAnimSinLutReady = true;
}

CQuaternion
CAnimBlendPlayer::FromSphericalFixed(uint16 y, uint16 p, uint16 r)
{
	if(!gAnimSinLutReady)
		InitAnimSinLut();

	const float inv128 = 1.0f / 128.0f;
	int yi = (y >> 7) & 511;
	float yf = (float)(y & 127) * inv128;
	float ys = gAnimSinLut[yi] + yf * (gAnimSinLut[yi + 1] - gAnimSinLut[yi]);
	float yc = gAnimSinLut[yi + 128] + yf * (gAnimSinLut[yi + 129] - gAnimSinLut[yi + 128]);

	int pi = (p >> 7) & 511;
	float pf = (float)(p & 127) * inv128;
	float ps = gAnimSinLut[pi] + pf * (gAnimSinLut[pi + 1] - gAnimSinLut[pi]);
	float pc = gAnimSinLut[pi + 128] + pf * (gAnimSinLut[pi + 129] - gAnimSinLut[pi + 128]);

	int ri = (r >> 7) & 511;
	float rf = (float)(r & 127) * inv128;
	float rs = gAnimSinLut[ri] + rf * (gAnimSinLut[ri + 1] - gAnimSinLut[ri]);
	float rc = gAnimSinLut[ri + 128] + rf * (gAnimSinLut[ri + 129] - gAnimSinLut[ri + 128]);

	CQuaternion q;
	q.w = yc * pc;
	q.x = yc * ps;
	q.y = ys * rc;
	q.z = ys * rs;
	return q;
}

// Chunked freelist pool for CAnimBlendPlayer (64 players/chunk, avoids PSP heap fragmentation)
namespace {
	struct PlayerSlot {
		CAnimBlendPlayer player;
		PlayerSlot *next;
	};
	struct PlayerChunk {
		PlayerChunk *nextChunk;
		PlayerSlot slots[64];
	};
	PlayerChunk *gPlayerChunks;
	PlayerSlot *gPlayerFreeList;
}

CAnimBlendPlayer*
CAnimBlendPlayer::Alloc(void)
{
	if(gPlayerFreeList == nil){
		PlayerChunk *chunk = (PlayerChunk*)RwMalloc(sizeof(PlayerChunk));
		if(chunk == nil)
			return nil;
		chunk->nextChunk = gPlayerChunks;
		gPlayerChunks = chunk;
		for(int i = 0; i < 64; i++){
			chunk->slots[i].next = gPlayerFreeList;
			gPlayerFreeList = &chunk->slots[i];
		}
	}
	PlayerSlot *s = gPlayerFreeList;
	gPlayerFreeList = s->next;
	return &s->player;
}

void
CAnimBlendPlayer::Free(CAnimBlendPlayer *p)
{
	if(p == nil)
		return;
	PlayerSlot *s = (PlayerSlot*)p;
	s->next = gPlayerFreeList;
	gPlayerFreeList = s;
}

void
CAnimBlendPlayer::ShutdownPool(void)
{
	PlayerChunk *c = gPlayerChunks;
	while(c){
		PlayerChunk *next = c->nextChunk;
		RwFree(c);
		c = next;
	}
	gPlayerChunks = nil;
	gPlayerFreeList = nil;
}

void
CAnimBlendPlayer::SeekToStart(void)
{
	readOffset = 0;
	float startTime = read<float>();
	(void)read<float>(); // endTime

	if(type & KF_TRANS){
		CVector startTranslation;
		if(type & FLAGS_HAS_TRANS_LARGE){
			startTranslation.x = read<float>();
			startTranslation.y = read<float>();
			startTranslation.z = read<float>();
			predicted_tx = startTranslation.x;
			predicted_ty = startTranslation.y;
			predicted_tz = startTranslation.z;
			readOffset += sizeof(float) * 3; // skip endTranslation
		}else{
			startTranslation.x = read<int16>() * (1.0f / 128.0f);
			startTranslation.y = read<int16>() * (1.0f / 128.0f);
			startTranslation.z = read<int16>() * (1.0f / 128.0f);
			predicted_tx = startTranslation.x;
			predicted_ty = startTranslation.y;
			predicted_tz = startTranslation.z;
			readOffset += sizeof(int16) * 3; // skip endTranslation
		}
		nextTranslation = startTranslation;
	}else{
		nextTranslation = CVector(0.0f, 0.0f, 0.0f);
	}

	predicted_y = read<uint16>();
	predicted_p = read<uint16>();
	predicted_r = read<uint16>();
	nextRotation = FromSphericalFixed(predicted_y, predicted_p, predicted_r);

	if(type & FLAGS_QUAT0_NEG)
		nextRotation = -nextRotation;

	nextDeltaTime = startTime;
	curFrame = 0;
}

void
CAnimBlendPlayer::AdvanceFrame(void)
{
	if(curFrame + 1 == numFrames){
		curFrame++;
		currentRotation = nextRotation;
		currentTranslation = nextTranslation;
		SeekToStart();
		return;
	}
	currentRotation = nextRotation;
	bool neg = DecodeFrame();
	nextRotation = FromSphericalFixed(predicted_y, predicted_p, predicted_r);
	if(neg)
		nextRotation = -nextRotation;
}

// The next key frame (not past the last one) without its rotation: the
// angles land in predicted_y/p/r, the translation and the time delta are
// done. Returns the rotation's sign flip. The rotation (sin/cos) is the
// costly part, and of a run of key frames only the last two are needed.
bool
CAnimBlendPlayer::DecodeFrame(void)
{
	curFrame++;

	// rotation
	{
		if(type & FLAGS_HAS_ROT_Y){
			uint8 byteVal = read<uint8>();
			if(byteVal == 128)
				predicted_y = read<uint16>();
			else
				predicted_y = (uint16)(predicted_y + (int)(int8)byteVal * 8);
		}
		if(type & FLAGS_HAS_ROT_P){
			uint8 byteVal = read<uint8>();
			if(byteVal == 128)
				predicted_p = read<uint16>();
			else
				predicted_p = (uint16)(predicted_p + (int)(int8)byteVal * 8);
		}
		if(type & FLAGS_HAS_ROT_R){
			uint8 byteVal = read<uint8>();
			if(byteVal == 128)
				predicted_r = read<uint16>();
			else
				predicted_r = (uint16)(predicted_r + (int)(int8)byteVal * 8);
		}
	}

	// translation
	if(type & KF_TRANS){
		currentTranslation = nextTranslation;
		if(type & FLAGS_HAS_TRANS_X){
			uint8 byteVal = read<uint8>();
			if(byteVal == 128){
				uint16 diff = read<uint16>();
				if(diff != 32768)
					predicted_tx += (int16)diff * (1.0f / 128.0f);
				else
					predicted_tx = read<float>();
			}else{
				predicted_tx += (int8)byteVal * (1.0f / 127.0f);
			}
		}
		if(type & FLAGS_HAS_TRANS_Y){
			uint8 byteVal = read<uint8>();
			if(byteVal == 128){
				uint16 diff = read<uint16>();
				if(diff != 32768)
					predicted_ty += (int16)diff * (1.0f / 128.0f);
				else
					predicted_ty = read<float>();
			}else{
				predicted_ty += (int8)byteVal * (1.0f / 127.0f);
			}
		}
		if(type & FLAGS_HAS_TRANS_Z){
			uint8 byteVal = read<uint8>();
			if(byteVal == 128){
				uint16 diff = read<uint16>();
				if(diff != 32768)
					predicted_tz += (int16)diff * (1.0f / 128.0f);
				else
					predicted_tz = read<float>();
			}else{
				predicted_tz += (int8)byteVal * (1.0f / 127.0f);
			}
		}
		nextTranslation = CVector(predicted_tx, predicted_ty, predicted_tz);
	}

	// time delta + quaternion sign flip bit
	{
		uint8 byteValPacked = read<uint8>();
		uint8 byteVal = byteValPacked & 127;
		if(byteVal == 127){
			uint16 fixed_diff = read<uint16>();
			nextDeltaTime = fixed_diff * (1.0f / 256.0f);
		}else{
			nextDeltaTime = byteVal * (1.0f / 256.0f);
		}
		return (byteValPacked & 128) != 0;
	}
}

// On-the-fly spherical-quaternion delta encoder (matches dca3-game ANPV payload format)
namespace {
	struct DeltaBuf {
		uint8 *data;
		uint32 size;
		uint32 cap;

		DeltaBuf(uint32 initCap) : data(nil), size(0), cap(0) {
			if(initCap < 64) initCap = 64;
			data = (uint8*)RwMalloc(initCap);
			if(data) cap = initCap;
		}
		~DeltaBuf() {
			if(data) RwFree(data);
		}
		void reserve(uint32 need) {
			if(size + need <= cap)
				return;
			uint32 newCap = cap ? cap * 2 : 128;
			while(newCap < size + need)
				newCap *= 2;
			uint8 *n = (uint8*)RwMalloc(newCap);
			if(n){
				if(data && size)
					memcpy(n, data, size);
				if(data)
					RwFree(data);
				data = n;
				cap = newCap;
			}
		}
		template <typename T>
		void put(T v) {
			reserve(sizeof(T));
			if(data && size + sizeof(T) <= cap){
				memcpy(data + size, &v, sizeof(T));
				size += sizeof(T);
			}
		}
	};

	struct SphericalRot {
		float y, p, r;
	};

	inline SphericalRot QuatToSpherical(const CQuaternion &q) {
		SphericalRot sr;
		float A = Sqrt(q.w * q.w + q.x * q.x);
		float B = Sqrt(q.y * q.y + q.z * q.z);
		sr.y = Atan2(B, A);
		sr.p = Atan2(q.x, q.w);
		sr.r = Atan2(q.z, q.y);
		return sr;
	}

	inline uint16 AngleToFixed(float a) {
		return (uint16)(int32)floorf(a * (65536.0f / TWOPI) + 0.5f);
	}

	inline void WriteRotDelta(DeltaBuf &w, uint16 cur, uint16 &pred) {
		int diff = (int)(int16)(cur - pred);
		if(diff > 127 * 8 || diff < -127 * 8){
			w.put<uint8>(128);
			w.put<uint16>(cur);
			pred = cur;
		}else{
			int8 d8 = (int8)(diff / 8);
			w.put<int8>(d8);
			pred = (uint16)(pred + (int)d8 * 8);
		}
	}

	inline void WriteTransDelta(DeltaBuf &w, float cur, float &pred) {
		float diff = cur - pred;
		if(fabsf(diff) > 1.0f){
			if(fabsf(diff) < 128.0f){
				int16 d16 = (int16)(diff * 128.0f);
				w.put<uint8>(128);
				w.put<int16>(d16);
				pred += (float)d16 * (1.0f / 128.0f);
			}else{
				w.put<uint8>(128);
				w.put<uint16>(32768);
				w.put<float>(cur);
				pred = cur;
			}
		}else{
			int8 d8 = (int8)(diff * 127.0f);
			w.put<int8>(d8);
			pred += (float)d8 * (1.0f / 127.0f);
		}
	}
}

uint32
CAnimBlendSequence::EncodeDeltaKeyframes(const CQuaternion *rots, const CVector *trans, const float *times, int nFrames, bool hasTrans)
{
	if(nFrames <= 0)
		return 0;

	uint16 flags = KF_ROT;
	if(hasTrans)
		flags |= KF_TRANS;

	SphericalRot sr0 = QuatToSpherical(rots[0]);
	uint16 fy0 = AngleToFixed(sr0.y);
	uint16 fp0 = AngleToFixed(sr0.p);
	uint16 fr0 = AngleToFixed(sr0.r);

	{
		CQuaternion q0 = CAnimBlendPlayer::FromSphericalFixed(fy0, fp0, fr0);
		if(DotProduct(rots[0], q0) < 0.0f)
			flags |= FLAGS_QUAT0_NEG;
	}

	float maxRotY = 0.0f, maxRotP = 0.0f, maxRotR = 0.0f;
	float maxTx = 0.0f, maxTy = 0.0f, maxTz = 0.0f;

	SphericalRot prevSr = sr0;
	for(int i = 1; i < nFrames; i++){
		SphericalRot curSr = QuatToSpherical(rots[i]);
		float dy = fabsf(curSr.y - prevSr.y);
		float dp = fabsf(curSr.p - prevSr.p);
		float dr = fabsf(curSr.r - prevSr.r);
		if(dy > maxRotY) maxRotY = dy;
		if(dp > maxRotP) maxRotP = dp;
		if(dr > maxRotR) maxRotR = dr;
		prevSr = curSr;

		if(hasTrans){
			float dx = fabsf(trans[i].x - trans[i - 1].x);
			float dty = fabsf(trans[i].y - trans[i - 1].y);
			float dz = fabsf(trans[i].z - trans[i - 1].z);
			if(dx > maxTx) maxTx = dx;
			if(dty > maxTy) maxTy = dty;
			if(dz > maxTz) maxTz = dz;
		}
	}

	if(maxRotY > 0.0001f) flags |= FLAGS_HAS_ROT_Y;
	if(maxRotP > 0.0001f) flags |= FLAGS_HAS_ROT_P;
	if(maxRotR > 0.0001f) flags |= FLAGS_HAS_ROT_R;

	if(hasTrans){
		if(maxTx > 0.0001f) flags |= FLAGS_HAS_TRANS_X;
		if(maxTy > 0.0001f) flags |= FLAGS_HAS_TRANS_Y;
		if(maxTz > 0.0001f) flags |= FLAGS_HAS_TRANS_Z;
		const CVector &tFirst = trans[0];
		const CVector &tLast = trans[nFrames - 1];
		if(fabsf(tFirst.x) > 127.0f || fabsf(tFirst.y) > 127.0f || fabsf(tFirst.z) > 127.0f ||
		   fabsf(tLast.x) > 127.0f || fabsf(tLast.y) > 127.0f || fabsf(tLast.z) > 127.0f)
			flags |= FLAGS_HAS_TRANS_LARGE;
	}

	DeltaBuf w((uint32)nFrames * 4 + 48);

	// Header: startTime, endTime (patched after encoding)
	float startTime = times[0];
	w.put<float>(startTime);
	uint32 endTimeOffset = w.size;
	w.put<float>(startTime);

	float pred_ts = startTime;
	float pred_tx = 0.0f, pred_ty = 0.0f, pred_tz = 0.0f;

	if(hasTrans){
		const CVector &tFirst = trans[0];
		const CVector &tLast = trans[nFrames - 1];
		if(flags & FLAGS_HAS_TRANS_LARGE){
			w.put<float>(tFirst.x);
			w.put<float>(tFirst.y);
			w.put<float>(tFirst.z);
			pred_tx = tFirst.x;
			pred_ty = tFirst.y;
			pred_tz = tFirst.z;
			w.put<float>(tLast.x);
			w.put<float>(tLast.y);
			w.put<float>(tLast.z);
		}else{
			int16 fx = (int16)(tFirst.x * 128.0f);
			int16 fy = (int16)(tFirst.y * 128.0f);
			int16 fz = (int16)(tFirst.z * 128.0f);
			w.put<int16>(fx);
			w.put<int16>(fy);
			w.put<int16>(fz);
			pred_tx = (float)fx * (1.0f / 128.0f);
			pred_ty = (float)fy * (1.0f / 128.0f);
			pred_tz = (float)fz * (1.0f / 128.0f);
			w.put<int16>((int16)(tLast.x * 128.0f));
			w.put<int16>((int16)(tLast.y * 128.0f));
			w.put<int16>((int16)(tLast.z * 128.0f));
		}
	}

	w.put<uint16>(fy0);
	w.put<uint16>(fp0);
	w.put<uint16>(fr0);

	uint16 pred_y = fy0, pred_p = fp0, pred_r = fr0;

	for(int i = 1; i < nFrames; i++){
		if(flags & (FLAGS_HAS_ROT_Y | FLAGS_HAS_ROT_P | FLAGS_HAS_ROT_R)){
			SphericalRot curSr = QuatToSpherical(rots[i]);
			if(flags & FLAGS_HAS_ROT_Y)
				WriteRotDelta(w, AngleToFixed(curSr.y), pred_y);
			if(flags & FLAGS_HAS_ROT_P)
				WriteRotDelta(w, AngleToFixed(curSr.p), pred_p);
			if(flags & FLAGS_HAS_ROT_R)
				WriteRotDelta(w, AngleToFixed(curSr.r), pred_r);
		}

		uint8 quatFlip = 0;
		{
			CQuaternion q1 = CAnimBlendPlayer::FromSphericalFixed(pred_y, pred_p, pred_r);
			if(DotProduct(rots[i], q1) < 0.0f)
				quatFlip = 1;
		}

		if(hasTrans){
			if(flags & FLAGS_HAS_TRANS_X)
				WriteTransDelta(w, trans[i].x, pred_tx);
			if(flags & FLAGS_HAS_TRANS_Y)
				WriteTransDelta(w, trans[i].y, pred_ty);
			if(flags & FLAGS_HAS_TRANS_Z)
				WriteTransDelta(w, trans[i].z, pred_tz);
		}

		float dt = times[i] - pred_ts;
		if(dt < 0.0f) dt = 0.0f;
		uint32 fd = (uint32)(dt * 256.0f + 0.5f);
		if(fd > 65535u) fd = 65535u;
		if(fd >= 127u){
			w.put<uint8>((uint8)(127u | (quatFlip << 7)));
			w.put<uint16>((uint16)fd);
		}else{
			w.put<uint8>((uint8)(fd | (quatFlip << 7)));
		}
		pred_ts += (float)fd * (1.0f / 256.0f);
	}

	if(w.data && w.size >= endTimeOffset + sizeof(float))
		memcpy(w.data + endTimeOffset, &pred_ts, sizeof(float));

	PUSH_MEMID(MEMID_ANIMATION);
	if(keyFrames)
		RwFree(keyFrames);
	keyFrames = RwMalloc(w.size);
	if(keyFrames && w.data)
		memcpy(keyFrames, w.data, w.size);
	REGISTER_MEMPTR(&keyFrames);
	POP_MEMID();

	type = flags;
	numFrames = nFrames;
	return w.size;
}

CAnimBlendSequence::CAnimBlendSequence(void)
{
	type = 0;
	numFrames = 0;
	keyFrames = nil;
	boneTag = -1;
}

CAnimBlendSequence::~CAnimBlendSequence(void)
{
	if(keyFrames)
		RwFree(keyFrames);
}

void
CAnimBlendSequence::SetName(char *name)
{
	strncpy(this->name, name, 24);
}

#ifdef USE_CUSTOM_ALLOCATOR
bool
CAnimBlendSequence::MoveMemory(void)
{
	if(keyFrames){
		void *newaddr = gMainHeap.MoveMemory(keyFrames);
		if(newaddr != keyFrames){
			keyFrames = newaddr;
			return true;
		}
	}
	return false;
}
#endif


#else

CAnimBlendSequence::CAnimBlendSequence(void)
{
	type = 0;
	numFrames = 0;
	keyFrames = nil;
	keyFramesCompressed = nil;
#ifdef PED_SKIN
	boneTag = -1;
#endif
}

CAnimBlendSequence::~CAnimBlendSequence(void)
{
	if(keyFrames)
		RwFree(keyFrames);
	if(keyFramesCompressed)
		RwFree(keyFramesCompressed);
}

void
CAnimBlendSequence::SetName(char *name)
{
	strncpy(this->name, name, 24);
}

void
CAnimBlendSequence::SetNumFrames(int numFrames, bool translation)
{
	int sz;

	if(translation){
		sz = sizeof(KeyFrameTrans);
		type |= KF_ROT | KF_TRANS;
	}else{
		sz = sizeof(KeyFrame);
		type |= KF_ROT;
	}
	keyFrames = RwMalloc(sz * numFrames);
	this->numFrames = numFrames;
}

void
CAnimBlendSequence::RemoveQuaternionFlips(void)
{
	int i;
	CQuaternion last;
	KeyFrame *frame;

	if(numFrames < 2)
		return;

	frame = GetKeyFrame(0);
	last = frame->rotation;
	for(i = 1; i < numFrames; i++){
		frame = GetKeyFrame(i);
		if(DotProduct(last, frame->rotation) < 0.0f)
			frame->rotation = -frame->rotation;
		last = frame->rotation;
	}
}

void
CAnimBlendSequence::Uncompress(void)
{
	int i;

	if(numFrames == 0)
		return;

	PUSH_MEMID(MEMID_ANIMATION);

	float rotScale = 1.0f/4096.0f;
	float timeScale = 1.0f/60.0f;
	float transScale = 1.0f/128.0f;
	if(type & KF_TRANS){
		void *newKfs = RwMalloc(numFrames * sizeof(KeyFrameTrans));
		KeyFrameTransCompressed *ckf = (KeyFrameTransCompressed*)keyFramesCompressed;
		KeyFrameTrans *kf = (KeyFrameTrans*)newKfs;
		for(i = 0; i < numFrames; i++){
			kf->rotation.x = ckf->rot[0]*rotScale;
			kf->rotation.y = ckf->rot[1]*rotScale;
			kf->rotation.z = ckf->rot[2]*rotScale;
			kf->rotation.w = ckf->rot[3]*rotScale;
			kf->deltaTime = ckf->deltaTime*timeScale;
			kf->translation.x = ckf->trans[0]*transScale;
			kf->translation.y = ckf->trans[1]*transScale;
			kf->translation.z = ckf->trans[2]*transScale;
			kf++;
			ckf++;
		}
		keyFrames = newKfs;
	}else{
		void *newKfs = RwMalloc(numFrames * sizeof(KeyFrame));
		KeyFrameCompressed *ckf = (KeyFrameCompressed*)keyFramesCompressed;
		KeyFrame *kf = (KeyFrame*)newKfs;
		for(i = 0; i < numFrames; i++){
			kf->rotation.x = ckf->rot[0]*rotScale;
			kf->rotation.y = ckf->rot[1]*rotScale;
			kf->rotation.z = ckf->rot[2]*rotScale;
			kf->rotation.w = ckf->rot[3]*rotScale;
			kf->deltaTime = ckf->deltaTime*timeScale;
			kf++;
			ckf++;
		}
		keyFrames = newKfs;
	}
	REGISTER_MEMPTR(&keyFrames);

	RwFree(keyFramesCompressed);
	keyFramesCompressed = nil;

	POP_MEMID();
}

void
CAnimBlendSequence::CompressKeyframes(void)
{
	int i;

	if(numFrames == 0)
		return;

	PUSH_MEMID(MEMID_ANIMATION);

	float rotScale = 4096.0f;
	float timeScale = 60.0f;
	float transScale = 128.0f;
	if(type & KF_TRANS){
		void *newKfs = RwMalloc(numFrames * sizeof(KeyFrameTransCompressed));
		KeyFrameTransCompressed *ckf = (KeyFrameTransCompressed*)newKfs;
		KeyFrameTrans *kf = (KeyFrameTrans*)keyFrames;
		for(i = 0; i < numFrames; i++){
			ckf->rot[0] = kf->rotation.x*rotScale;
			ckf->rot[1] = kf->rotation.y*rotScale;
			ckf->rot[2] = kf->rotation.z*rotScale;
			ckf->rot[3] = kf->rotation.w*rotScale;
			ckf->deltaTime = kf->deltaTime*timeScale + 0.5f;
			ckf->trans[0] = kf->translation.x*transScale;
			ckf->trans[1] = kf->translation.y*transScale;
			ckf->trans[2] = kf->translation.z*transScale;
			kf++;
			ckf++;
		}
		keyFramesCompressed = newKfs;
	}else{
		void *newKfs = RwMalloc(numFrames * sizeof(KeyFrameCompressed));
		KeyFrameCompressed *ckf = (KeyFrameCompressed*)newKfs;
		KeyFrame *kf = (KeyFrame*)keyFrames;
		for(i = 0; i < numFrames; i++){
			ckf->rot[0] = kf->rotation.x*rotScale;
			ckf->rot[1] = kf->rotation.y*rotScale;
			ckf->rot[2] = kf->rotation.z*rotScale;
			ckf->rot[3] = kf->rotation.w*rotScale;
			ckf->deltaTime = kf->deltaTime*timeScale + 0.5f;
			kf++;
			ckf++;
		}
		keyFramesCompressed = newKfs;
	}
	REGISTER_MEMPTR(&keyFramesCompressed);

	POP_MEMID();
}

void
CAnimBlendSequence::RemoveUncompressedData(void)
{
	if(numFrames == 0)
		return;
	CompressKeyframes();
	RwFree(keyFrames);
	keyFrames = nil;
}

#ifdef USE_CUSTOM_ALLOCATOR
bool
CAnimBlendSequence::MoveMemory(void)
{
	if(keyFrames){
		void *newaddr = gMainHeap.MoveMemory(keyFrames);
		if(newaddr != keyFrames){
			keyFrames = newaddr;
			return true;
		}
	}else if(keyFramesCompressed){
		void *newaddr = gMainHeap.MoveMemory(keyFramesCompressed);
		if(newaddr != keyFramesCompressed){
			keyFramesCompressed = newaddr;
			return true;
		}
	}
	return false;
}
#endif

#endif // ANIM_DELTA_COMPRESSION
