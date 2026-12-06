// .ifp animations -> the ANPV delta streams the PSP game plays
// (ANIM_DELTA_COMPRESSION), from the reVC PSP port. Same output as
// dca3-game's animtool, byte for byte, but in memory and without aborting:
// a file it can't convert is reported and left as it is (the game then
// encodes it while loading).
#pragma once

#include <stdint.h>
#include <string>
#include <vector>

namespace animconv {

bool isAnpv(const uint8_t *data, size_t size);
bool isIfp(const uint8_t *data, size_t size);	// ANPK (the PC format)
bool ifpToAnpv(const uint8_t *data, size_t size, std::vector<uint8_t> &out, std::string &error);

}
