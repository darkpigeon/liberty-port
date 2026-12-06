// SFX.ADP: every sound effect of SFX.RAW already in the 4-bit ADPCM the game
// keeps them in with sfx_adpcm (src/audio/sfxadpcm.h), so the PSP reads a
// quarter of the bytes and doesn't encode while loading.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace sfxconv {

struct Stats {
	int samples = 0;
	uint64_t rawBytes = 0, adpBytes = 0;
};

// sdt/raw: SFX.SDT and SFX.RAW as read; false (err says why) if they don't fit together
bool convert(const std::vector<uint8_t> &sdt, const std::vector<uint8_t> &raw, std::vector<uint8_t> &out, Stats &st, std::string &err);

}
