#pragma once

#include "Quaternion.h"
#include <string.h>

#ifdef MoveMemory
#undef MoveMemory	// windows shit
#endif

#ifdef ANIM_DELTA_COMPRESSION

// Spherical-quaternion + variable-length delta-compressed animation player
// (from dca3-game via the reVC PSP port: the ANPV files the converter makes
//  with utils/pspconv/animconv.cpp, or PC .IFP files encoded while loading).
struct CAnimBlendPlayer {
	enum {
		KF_ROT = 1,
		KF_TRANS = 2,

		FLAGS_HAS_ROT_Y = 1 << 8,
		FLAGS_HAS_ROT_P = 1 << 9,
		FLAGS_HAS_ROT_R = 1 << 10,

		FLAGS_HAS_TRANS_X = 1 << 11,
		FLAGS_HAS_TRANS_Y = 1 << 12,
		FLAGS_HAS_TRANS_Z = 1 << 13,
		FLAGS_HAS_TRANS_ANY = 7 << 11,
		FLAGS_HAS_TRANS_LARGE = 1 << 14,
		FLAGS_QUAT0_NEG = 1 << 15
	};

	int32 type;
	void *keyFrames;
	int32 curFrame;
	int32 numFrames;
	CQuaternion currentRotation;
	CQuaternion nextRotation;
	CVector currentTranslation;
	CVector nextTranslation;

	uint32 readOffset;

	uint16 predicted_y, predicted_p, predicted_r;
	float predicted_tx, predicted_ty, predicted_tz;
	float nextDeltaTime;

	// Chunked freelist pool allocator (zero heap fragmentation on PSP-1000)
	static CAnimBlendPlayer *Alloc(void);
	static void Free(CAnimBlendPlayer *p);
	static void ShutdownPool(void);

	// Fast 512-entry linearly-interpolated sin/cos LUT for uint16 [0, 2*PI) angles
	static CQuaternion FromSphericalFixed(uint16 y, uint16 p, uint16 r);

	template <typename T>
	inline T read(void) {
		T rv;
		memcpy(&rv, (const uint8*)keyFrames + readOffset, sizeof(T));
		readOffset += sizeof(T);
		return rv;
	}

	void AdvanceFrame(void);
	bool DecodeFrame(void);	// AdvanceFrame() without making the rotation

	CQuaternion GetPrevRotation(void) const { return currentRotation; }
	CQuaternion GetNextRotation(void) const { return nextRotation; }
	float GetNextTimeDelta(void) const { return nextDeltaTime; }
	CVector GetPrevTranslation(void) const { return currentTranslation; }
	CVector GetNextTranslationDelta(void) const { return nextTranslation - currentTranslation; }

	void Init(void *kf, int32 tp, int nF) {
		keyFrames = kf;
		type = tp;
		numFrames = nF;
		predicted_tx = predicted_ty = predicted_tz = 0.0f;
		SeekToStart();
		currentTranslation = nextTranslation;
		currentRotation = nextRotation;
	}

	void SeekToStart(void);
};

// The sequence of key frames of one animated node
class CAnimBlendSequence
{
	template <typename T>
	inline T read_header(uint32 &readOffset) const {
		T rv;
		memcpy(&rv, (const uint8*)keyFrames + readOffset, sizeof(T));
		readOffset += sizeof(T);
		return rv;
	}

public:
	enum {
		KF_ROT = 1,
		KF_TRANS = 2,

		FLAGS_HAS_ROT_Y = 1 << 8,
		FLAGS_HAS_ROT_P = 1 << 9,
		FLAGS_HAS_ROT_R = 1 << 10,

		FLAGS_HAS_TRANS_X = 1 << 11,
		FLAGS_HAS_TRANS_Y = 1 << 12,
		FLAGS_HAS_TRANS_Z = 1 << 13,
		FLAGS_HAS_TRANS_ANY = 7 << 11,
		FLAGS_HAS_TRANS_LARGE = 1 << 14,
		FLAGS_QUAT0_NEG = 1 << 15
	};
	int32 type;
	char name[24];
	int32 numFrames;
	int16 boneTag;
	void *keyFrames;

	struct InitData {
		CVector startTranslation, endTranslation;
		float endTime;
	};

	inline InitData GetInitData(void) const {
		InitData rv;
		if (keyFrames == nil || numFrames <= 0) {
			rv.startTranslation = CVector(0.0f, 0.0f, 0.0f);
			rv.endTranslation = CVector(0.0f, 0.0f, 0.0f);
			rv.endTime = 0.0f;
			return rv;
		}
		uint32 readOffset = 0;
		(void)read_header<float>(readOffset); // startTime
		rv.endTime = read_header<float>(readOffset);

		if (type & KF_TRANS) {
			if (type & FLAGS_HAS_TRANS_LARGE) {
				rv.startTranslation.x = read_header<float>(readOffset);
				rv.startTranslation.y = read_header<float>(readOffset);
				rv.startTranslation.z = read_header<float>(readOffset);
				rv.endTranslation.x = read_header<float>(readOffset);
				rv.endTranslation.y = read_header<float>(readOffset);
				rv.endTranslation.z = read_header<float>(readOffset);
			} else {
				rv.startTranslation.x = read_header<int16>(readOffset) * (1.0f / 128.0f);
				rv.startTranslation.y = read_header<int16>(readOffset) * (1.0f / 128.0f);
				rv.startTranslation.z = read_header<int16>(readOffset) * (1.0f / 128.0f);
				rv.endTranslation.x = read_header<int16>(readOffset) * (1.0f / 128.0f);
				rv.endTranslation.y = read_header<int16>(readOffset) * (1.0f / 128.0f);
				rv.endTranslation.z = read_header<int16>(readOffset) * (1.0f / 128.0f);
			}
		} else {
			rv.startTranslation = CVector(0.0f, 0.0f, 0.0f);
			rv.endTranslation = CVector(0.0f, 0.0f, 0.0f);
		}
		return rv;
	}

	CVector GetStartTranslation(void) const { return GetInitData().startTranslation; }
	float GetEndTime(void) const { return GetInitData().endTime; }
	CVector GetEndTranslation(void) const { return GetInitData().endTranslation; }

	// Encode raw ANPK keyframes on-the-fly into delta-compressed ANPV payload
	uint32 EncodeDeltaKeyframes(const CQuaternion *rots, const CVector *trans, const float *times, int nFrames, bool hasTrans);

	CAnimBlendSequence(void);
	virtual ~CAnimBlendSequence(void);
	void SetName(char *name);

	bool HasTranslation(void) { return !!(type & KF_TRANS); }
	bool MoveMemory(void);

	void SetBoneTag(int tag) { boneTag = tag; }
};

#else

// TODO: put them somewhere else?
struct KeyFrame {
	CQuaternion rotation;
	float deltaTime;	// relative to previous key frame
};

struct KeyFrameTrans : KeyFrame {
	CVector translation;
};

struct KeyFrameCompressed {
	int16 rot[4];		// 4096
	int16 deltaTime;	// 60
};

struct KeyFrameTransCompressed : KeyFrameCompressed {
	int16 trans[3];		// 128
};


// The sequence of key frames of one animated node
class CAnimBlendSequence
{
public:
	enum {
		KF_ROT = 1,
		KF_TRANS = 2
	};
	int32 type;
	char name[24];
	int32 numFrames;
#ifdef PED_SKIN
	int16 boneTag;
#endif
	void *keyFrames;
	void *keyFramesCompressed;

	CAnimBlendSequence(void);
	virtual ~CAnimBlendSequence(void);
	void SetName(char *name);
	void SetNumFrames(int numFrames, bool translation);
	void RemoveQuaternionFlips(void);
	KeyFrame *GetKeyFrame(int n) {
		return type & KF_TRANS ?
			&((KeyFrameTrans*)keyFrames)[n] :
			&((KeyFrame*)keyFrames)[n];
	}
	bool HasTranslation(void) { return !!(type & KF_TRANS); }
	void Uncompress(void);
	void CompressKeyframes(void);
	void RemoveUncompressedData(void);
	bool MoveMemory(void);

#ifdef PED_SKIN
	void SetBoneTag(int tag) { boneTag = tag; }
#endif
};
#ifndef PED_SKIN
VALIDATE_SIZE(CAnimBlendSequence, 0x2C);
#endif

#endif // ANIM_DELTA_COMPRESSION
