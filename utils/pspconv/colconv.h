// .col collision files -> the compact layout the PSP game reads straight
// into memory (FileLoader.cpp, LoadCollisionModelCompact), like dca3's
// coltool: vertices as 16-bit fixed point (x128, what the game made of
// them while loading anyway: COMPRESSED_COL_VECTORS), triangles with 16-bit
// indices, no lines (the game drops them). About half the size; the game
// gets the same collision as from the PC file.
//
// Each model of a file is a chunk: "COLL" (PC) or "COLC" (this) + its size
// + its name (24 bytes) + its data. COLC data:
//   44  bounding sphere and box, numSpheres (int16) and 2 bytes: as in COLL
//   20  each sphere: as in COLL
//    4  numLines: 0
//    4  numBoxes, 28 each box: as in COLL
//    4  numVertices, 6 each (int16 x, y, z: the float x128, cut toward 0),
//       then 0-2 bytes to a multiple of 4
//    4  numTriangles, 8 each (uint16 a, b, c, uint8 surface, uint8 piece)
// A model whose vertices don't fit 16 bits (beyond +-256 m) stays COLL.
#pragma once

#include <stdint.h>
#include <string>
#include <vector>

namespace colconv {

enum { COLL = 0x4C4C4F43, COLC = 0x434C4F43 };	// "COLL", "COLC" read as little-endian uint32

struct Stats {
	int files = 0, models = 0, kept = 0;	// converted files, models made COLC, models left COLL
	int64_t bytesIn = 0, bytesOut = 0;
};

// true when out has the file with its models made compact; false (out
// untouched) when there's nothing to do (already done, not a COLL file) or
// it can't be read (error says why)
bool convert(const uint8_t *data, size_t size, std::vector<uint8_t> &out, Stats &stats, std::string &error);

}
