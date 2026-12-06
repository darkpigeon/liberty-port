// IMA ADPCM as the PSP port keeps sound effects (sfx_adpcm): blocks of 128
// samples that each start from their first sample stored whole and the step
// size, so any block can be decoded on its own (loops, a sound started part
// way).
//   bytes 0-1 first sample, 2 step index, 3 unused, 4-67 127 nibbles + 1 pad
// Shared by the game (src/audio/sampman_psp.cpp: encodes SFX.RAW while
// loading, decodes while mixing) and the converter (utils/pspconv: writes
// SFX.ADP, SFX.RAW already encoded): both must make exactly the same bytes.
#pragma once
#include <stdint.h>
#include <string.h>

#define SFXA_BLOCK 128
#define SFXA_BYTES 68

static inline uint32_t sfxaBytes(uint32_t nSamples) { return (nSamples + SFXA_BLOCK - 1) / SFXA_BLOCK * SFXA_BYTES; }

static const int imaSteps[89] = {
	7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45,
	50, 55, 60, 66, 73, 80, 88, 97, 107, 118, 130, 143, 157, 173, 190, 209, 230,
	253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796, 876, 963,
	1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327,
	3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487,
	12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767
};
static const int imaIndex[16] = { -1, -1, -1, -1, 2, 4, 6, 8, -1, -1, -1, -1, 2, 4, 6, 8 };

static inline int16_t
imaNibble(int nib, int &pred, int &idx)
{
	int step = imaSteps[idx];
	int diff = step >> 3;
	if(nib & 1) diff += step >> 2;
	if(nib & 2) diff += step >> 1;
	if(nib & 4) diff += step;
	if(nib & 8) pred -= diff; else pred += diff;
	if(pred > 32767) pred = 32767;
	if(pred < -32768) pred = -32768;
	idx += imaIndex[nib];
	if(idx < 0) idx = 0;
	if(idx > 88) idx = 88;
	return (int16_t)pred;
}

static void
sfxaEncodeBlock(const int16_t *pcm, uint32_t n, uint8_t *out, int &idx)
{
	int pred = pcm[0];
	out[0] = pred & 0xFF;
	out[1] = (pred >> 8) & 0xFF;
	out[2] = idx;
	out[3] = 0;
	uint8_t *d = out + 4;
	memset(d, 0, SFXA_BYTES - 4);
	for(uint32_t i = 1; i < SFXA_BLOCK; i++){
		int target = pcm[i < n ? i : n - 1];
		int step = imaSteps[idx];
		int diff = target - pred;
		int nib = 0;
		if(diff < 0){ nib = 8; diff = -diff; }
		if(diff >= step){ nib |= 4; diff -= step; }
		if(diff >= step >> 1){ nib |= 2; diff -= step >> 1; }
		if(diff >= step >> 2) nib |= 1;
		imaNibble(nib, pred, idx);	// (exactly what the decoder will get)
		uint32_t k = i - 1;
		d[k >> 1] |= k & 1 ? nib << 4 : nib;
	}
}

static void
sfxaDecodeBlock(const uint8_t *blk, int16_t *out)
{
	int pred = (int16_t)(blk[0] | blk[1] << 8);
	int idx = blk[2] > 88 ? 88 : blk[2];
	const uint8_t *d = blk + 4;
	out[0] = pred;
	for(uint32_t i = 1; i < SFXA_BLOCK; i++){
		uint32_t k = i - 1;
		out[i] = imaNibble((d[k >> 1] >> ((k & 1) << 2)) & 15, pred, idx);
	}
}

// the step size to start a sample with: the one that encodes its first
// block best (starting from the smallest, a sound that starts loud - a
// gunshot - came out as a ramp for its first few milliseconds)
static int
sfxaStartIndex(const int16_t *pcm, uint32_t n)
{
	int best = 0;
	double bestErr = -1;
	uint8_t tmp[SFXA_BYTES];
	int16_t dec[SFXA_BLOCK];
	uint32_t m = (n < SFXA_BLOCK ? n : SFXA_BLOCK);
	for(int start = 0; start <= 88; start += 4){
		int idx = start;
		sfxaEncodeBlock(pcm, m, tmp, idx);
		sfxaDecodeBlock(tmp, dec);
		double err = 0;
		for(uint32_t i = 1; i < m; i++){
			double d = pcm[i] - dec[i];
			err += d * d;
		}
		if(bestErr < 0 || err < bestErr){
			bestErr = err;
			best = start;
		}
	}
	return best;
}

// a whole sample (n 16-bit samples) into sfxaBytes(n) bytes, the way the game
// does it while loading (the step size from the first block, then carried on)
static void
sfxaEncodeSample(const int16_t *pcm, uint32_t n, uint8_t *out)
{
	if(n == 0)
		return;
	int idx = sfxaStartIndex(pcm, n);
	for(uint32_t i = 0; i < n; i += SFXA_BLOCK)
		sfxaEncodeBlock(pcm + i, n - i < SFXA_BLOCK ? n - i : SFXA_BLOCK, out + i / SFXA_BLOCK * SFXA_BYTES, idx);
}

// SFX.ADP: this header, then every sample of SFX.SDT in its order, each
// sfxaBytes(nSize / 2) bytes (nothing between them)
#define SFXA_FILE_MAGIC 0x41584653	// "SFXA"
#define SFXA_FILE_VERSION 1
struct SfxaFileHeader {
	uint32_t magic, version;
	uint32_t blockSamples, blockBytes;	// SFXA_BLOCK, SFXA_BYTES
	uint32_t numSamples;	// entries in SFX.SDT
	uint32_t sdtSize, rawSize;	// the SFX.SDT and SFX.RAW it was made from
	uint32_t dataSize;	// bytes after this header
};
