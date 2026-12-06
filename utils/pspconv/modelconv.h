// Models (.dff) made ready for the PSP's GE on the PC, like the Dreamcast
// port (dca3) does for its own GPU. Each geometry with one morph target is
// replaced by its GE copy (vendor/librw/src/psp/pspmodel.h): the PC's float
// positions, normals, UVs, colours and its two copies of the triangles (the
// triangle list and the per-material index lists) give way to the GE's
// vertex buffer and one 16 bit index list. Skinned ones (people) become the
// batches the PSP's skin pipeline draws, at most 8 bones each, with 16 bit
// positions and UVs, as many 8 bit weights as the batch has bones and 8 bit
// indices; their skin chunk keeps only the bones. Everything else in the
// file is copied as it is.
#pragma once

#include <stdint.h>
#include <string>
#include <vector>

namespace modelconv {

struct Stats {
	int geometries = 0;	// seen
	int converted = 0;
	int skinnedConverted = 0;	// (of converted)
	int skinned = 0;	// skinned ones left as they are (the skinning is set up on the PSP)
	int otherKept = 0;	// left as they are for another reason
	int64_t geometryBytesIn = 0, geometryBytesOut = 0;
};

// false: not a model file this can read (copy it as it is); error says why
bool convertDff(const uint8_t *data, size_t size, std::vector<uint8_t> &out, Stats &stats, std::string &error);

}
