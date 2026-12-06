#include "colconv.h"

#include <string.h>

namespace colconv {

namespace {

uint32_t rd32(const uint8_t *p) { return p[0] | p[1]<<8 | p[2]<<16 | (uint32_t)p[3]<<24; }
int16_t rd16(const uint8_t *p) { return (int16_t)(p[0] | p[1]<<8); }
float rdf(const uint8_t *p) { uint32_t u = rd32(p); float f; memcpy(&f, &u, 4); return f; }
void put32(std::vector<uint8_t> &o, uint32_t v) { for(int i = 0; i < 4; i++) o.push_back((uint8_t)(v >> i*8)); }
void put16(std::vector<uint8_t> &o, uint16_t v) { o.push_back((uint8_t)v); o.push_back((uint8_t)(v >> 8)); }

// one COLL model's data (after its name) -> COLC; false: leave it as COLL
// (broken, or vertices beyond 16 bits)
bool
model(const uint8_t *p, size_t n, std::vector<uint8_t> &o, std::string &error)
{
	size_t q = 0;
	auto need = [&](size_t k) { if(q + k > n){ error = "a collision model ends early"; return false; } return true; };
	if(!need(44)) return false;
	int numSpheres = rd16(p + 40);
	if(numSpheres < 0){ error = "a collision model is broken"; return false; }
	o.insert(o.end(), p, p + 44);
	q = 44;
	if(!need((size_t)numSpheres * 20 + 4)) return false;
	o.insert(o.end(), p + q, p + q + numSpheres * 20);
	q += numSpheres * 20;
	int numLines = rd16(p + q);
	q += 4;
	if(numLines < 0 || !need((size_t)numLines * 24 + 4)) return false;
	q += numLines * 24;	// (the game doesn't keep them)
	put32(o, 0);
	int numBoxes = rd16(p + q);
	if(numBoxes < 0 || !need(4 + (size_t)numBoxes * 28 + 4)) return false;
	o.insert(o.end(), p + q, p + q + 4 + numBoxes * 28);
	q += 4 + numBoxes * 28;
	int numVertices = rd16(p + q);	// (the game reads 16 bits of it)
	q += 4;
	if(numVertices < 0 || !need((size_t)numVertices * 12 + 4)) return false;
	put32(o, (uint32_t)numVertices);
	for(int i = 0; i < numVertices * 3; i++){
		// what CompressedVector::Set makes of it: the float x128, cut
		// toward 0, kept to 16 bits
		float v = rdf(p + q + i*4) * 128.0f;
		if(!(v > -32768.0f && v < 32768.0f))
			return false;
		put16(o, (uint16_t)(int16_t)(int32_t)v);
	}
	q += numVertices * 12;
	while(o.size() & 3)
		o.push_back(0);
	int numTriangles = rd16(p + q);	// (also 16 bits in the game)
	q += 4;
	if(numTriangles < 0 || !need((size_t)numTriangles * 16)) return false;
	put32(o, (uint32_t)numTriangles);
	for(int i = 0; i < numTriangles; i++){
		const uint8_t *t = p + q + i*16;
		for(int k = 0; k < 3; k++)
			put16(o, (uint16_t)rd32(t + k*4));	// (CColTriangle keeps 16 bits)
		o.push_back(t[12]);	// surface
		o.push_back(t[13]);	// piece
	}
	return true;
}

}

bool
convert(const uint8_t *data, size_t size, std::vector<uint8_t> &out, Stats &stats, std::string &error)
{
	std::vector<uint8_t> o, m;
	o.reserve(size);
	size_t q = 0;
	int made = 0, kept = 0;
	while(q + 8 <= size){
		uint32_t ident = rd32(data + q), len = rd32(data + q + 4);
		if(ident != COLL && ident != COLC){
			// the rest: the padding of an archive's entry (the game stops
			// there too), or something else this doesn't know
			if(size - q - 8 >= 2048){
				error = "not a COLL file";
				return false;
			}
			break;
		}
		if(len < 24 || q + 8 + len > size){
			error = "a collision model goes past the end of the file";
			return false;
		}
		const uint8_t *body = data + q + 8;
		m.clear();
		std::string why;
		if(ident == COLL && model(body + 24, len - 24, m, why)){
			put32(o, COLC);
			put32(o, (uint32_t)(24 + m.size()));
			o.insert(o.end(), body, body + 24);
			o.insert(o.end(), m.begin(), m.end());
			made++;
		}else{
			// already compact, or one that stays COLL: as it was
			if(ident == COLL && !why.empty()){
				error = why;
				return false;
			}
			o.insert(o.end(), data + q, data + q + 8 + len);
			if(ident == COLL)
				kept++;
		}
		q += 8 + len;
	}
	if(made == 0)
		return false;	// (nothing to do)
	stats.files++;
	stats.models += made;
	stats.kept += kept;
	stats.bytesIn += (int64_t)size;
	stats.bytesOut += (int64_t)o.size();
	out.swap(o);
	return true;
}

}
