#include "sfxconv.h"
#include "../../src/audio/sfxadpcm.h"

namespace sfxconv {

static uint32_t
rd32(const uint8_t *p)
{
	return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
}

static void
wr32(std::vector<uint8_t> &v, size_t at, uint32_t x)
{
	v[at] = x & 0xFF; v[at+1] = x >> 8 & 0xFF; v[at+2] = x >> 16 & 0xFF; v[at+3] = x >> 24;
}

bool
convert(const std::vector<uint8_t> &sdt, const std::vector<uint8_t> &raw, std::vector<uint8_t> &out, Stats &st, std::string &err)
{
	// SFX.SDT: 20 bytes a sample: offset, size (bytes of 16-bit mono), frequency, loop start, loop end
	const size_t entry = 20;
	if(sdt.empty() || sdt.size() % entry != 0){
		err = "SFX.SDT isn't a list of samples";
		return false;
	}
	uint32_t n = (uint32_t)(sdt.size() / entry);
	uint64_t total = 0;
	for(uint32_t i = 0; i < n; i++){
		uint32_t off = rd32(&sdt[i*entry]), size = rd32(&sdt[i*entry + 4]);
		if((uint64_t)off + size > raw.size()){
			err = "SFX.SDT has samples past the end of SFX.RAW (they don't belong together)";
			return false;
		}
		total += sfxaBytes(size / 2);
	}
	SfxaFileHeader h;
	out.assign(sizeof(h) + total, 0);
	std::vector<int16_t> pcm;
	size_t at = sizeof(h);
	for(uint32_t i = 0; i < n; i++){
		uint32_t off = rd32(&sdt[i*entry]), size = rd32(&sdt[i*entry + 4]);
		uint32_t samples = size / 2;
		pcm.resize(samples ? samples : 1);
		for(uint32_t k = 0; k < samples; k++)
			pcm[k] = (int16_t)(raw[off + 2*k] | raw[off + 2*k + 1] << 8);
		sfxaEncodeSample(pcm.data(), samples, &out[at]);
		at += sfxaBytes(samples);
		st.rawBytes += size;
	}
	wr32(out, 0, SFXA_FILE_MAGIC);
	wr32(out, 4, SFXA_FILE_VERSION);
	wr32(out, 8, SFXA_BLOCK);
	wr32(out, 12, SFXA_BYTES);
	wr32(out, 16, n);
	wr32(out, 20, (uint32_t)sdt.size());
	wr32(out, 24, (uint32_t)raw.size());
	wr32(out, 28, (uint32_t)total);
	st.samples += n;
	st.adpBytes += out.size();
	return true;
}

}
