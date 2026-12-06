// Port of tools/animtool.cpp (from the dca3 Dreamcast port) for the converter:
// the same encoder, reading from memory, with its checks turned into errors.
#include "animconv.h"

#include <cmath>
#include <stdlib.h>
#include <string.h>
#include <algorithm>
#include <stdexcept>

#ifndef M_PI
#define M_PI 3.14159265358979323846264338327950288
#endif

namespace animconv {

namespace {

struct Error : std::runtime_error {
	explicit Error(const char *what) : std::runtime_error(what) {}
};

void check(bool ok, const char *what) { if(!ok) throw Error(what); }

struct Writer : std::vector<uint8_t> {
	template<typename T> void write(float v);
	void raw(const void *p, size_t n) { insert(end(), (const uint8_t*)p, (const uint8_t*)p + n); }
};

template<> void Writer::write<int8_t>(float v) {
	check(v >= -127 && v <= 127, "value out of range (int8)");
	push_back(static_cast<int8_t>(v));
}
template<> void Writer::write<uint8_t>(float v) {
	check(v >= 0 && v <= 255, "value out of range (uint8)");
	push_back(static_cast<uint8_t>(v));
}
template<> void Writer::write<int16_t>(float v) {
	check(v >= -32767 && v <= 32767, "value out of range (int16)");
	int16_t fx = static_cast<int16_t>(v);
	raw(&fx, sizeof(fx));
}
template<> void Writer::write<uint16_t>(float v) {
	check(v >= 0 && v <= 65535, "value out of range (uint16)");
	int16_t fx = static_cast<uint16_t>(v);
	raw(&fx, sizeof(fx));
}
template<> void Writer::write<float>(float v) {
	raw(&v, sizeof(v));
}

enum {
	FLAGS_KF_ROT = 1 << 0,
	FLAGS_KF_TRANS = 1 << 1,
	FLAGS_HAS_ROT_Y = 1 << 8,
	FLAGS_HAS_ROT_P = 1 << 9,
	FLAGS_HAS_ROT_R = 1 << 10,
	FLAGS_HAS_TRANS_X = 1 << 11,
	FLAGS_HAS_TRANS_Y = 1 << 12,
	FLAGS_HAS_TRANS_Z = 1 << 13,
	FLAGS_HAS_TRANS_ANY = 7 << 11,
	FLAGS_HAS_TRANS_LARGE = 1 << 14,
	FLAGS_QUAT0_NEG = 1 << 15,
};

struct rotation_t {
	float y, p, r;
	uint16_t fixed_y() { return fixed(y); }
	uint16_t fixed_p() { return fixed(p); }
	uint16_t fixed_r() { return fixed(r); }
	static uint16_t fixed(float a) { return static_cast<int16_t>(a * 65536 / (2 * M_PI)); }
};

struct quaternion_t {
	float x, y, z, w;
	quaternion_t inverted() { return {-x, -y, -z, w}; }
	quaternion_t operator-() const { return {-x, -y, -z, -w}; }
	rotation_t toSpherical() const {
		rotation_t rot;
		// (in double, like animtool.cpp built with GCC, whose global
		// sqrt/atan2 are the C double ones; the float overloads round
		// differently and the output would differ by a step here and there)
		float A = std::sqrt((double)(w * w + x * x));
		float B = std::sqrt((double)(y * y + z * z));
		rot.y = std::atan2((double)B, (double)A);
		rot.p = std::atan2((double)x, (double)w);
		rot.r = std::atan2((double)z, (double)y);
		return rot;
	}
	static quaternion_t fromSphericalFixed(uint16_t y, uint16_t p, uint16_t r) {
		quaternion_t q;
		q.w = std::cos((y / 65536.0f) * 2 * M_PI) * std::cos((p / 65536.0f) * 2 * M_PI);
		q.x = std::cos((y / 65536.0f) * 2 * M_PI) * std::sin((p / 65536.0f) * 2 * M_PI);
		q.y = std::sin((y / 65536.0f) * 2 * M_PI) * std::cos((r / 65536.0f) * 2 * M_PI);
		q.z = std::sin((y / 65536.0f) * 2 * M_PI) * std::sin((r / 65536.0f) * 2 * M_PI);
		return q;
	}
};

struct translation_t { float x, y, z; };

void check_float(float v, float exp, float eps = 0.01f) { check(std::fabs(v - exp) < eps, "time doesn't round-trip"); }
void check_trans(const translation_t &v, const translation_t &exp, float eps = 2/128.f) {
	check(std::fabs(v.x - exp.x) < eps && std::fabs(v.y - exp.y) < eps && std::fabs(v.z - exp.z) < eps, "position doesn't round-trip");
}
void check_quat(const quaternion_t &v, const quaternion_t &exp, float eps = 0.04f) {
	check(std::fabs(v.x - exp.x) < eps && std::fabs(v.y - exp.y) < eps && std::fabs(v.z - exp.z) < eps, "rotation doesn't round-trip");
	if(!(std::fabs(exp.x) < 0.0001f && std::fabs(exp.y) < 0.0001f && std::fabs(exp.z) < 0.0001f))
		check(std::fabs(v.w - exp.w) < eps, "rotation doesn't round-trip");
}
float dot(const quaternion_t &a, const quaternion_t &b) { return a.x*b.x + a.y*b.y + a.z*b.z + a.w*b.w; }

struct sequence_t {
	std::vector<quaternion_t> rotations;
	std::vector<translation_t> translations;
	std::vector<float> times;
	std::string name;
	int boneTag = -1;

	void removeQuaternionFlips() {
		quaternion_t q1 = rotations.front();
		for(size_t i = 1; i < rotations.size(); i++){
			auto q2 = rotations[i];
			float d = q1.x*q2.x + q1.y*q2.y + q1.z*q2.z + q1.w*q2.w;
			if(d < 0.0f)
				rotations[i] = -q2;
			q1 = rotations[i];
		}
	}

	// tools/animtool.cpp sequence_t::getDeltaCompressedData, unchanged
	Writer getDeltaCompressedData() {
		Writer writer;
		uint16_t flags = 0;

		std::vector<float> diffs_ts(times.size()), ts(times.size());
		for(size_t i = 1; i < times.size(); i++){
			float diff = times[i] - times[i-1];
			check(diff >= 0 && diff < 256, "key frame times go backwards");
			diffs_ts[i] = diff;
			ts[i] = times[i];
		}
		diffs_ts[0] = ts[0] = times[0];

		translation_t maxMag_trans = { 0, 0, 0 };
		std::vector<translation_t> diffs_trans(translations.size()), trans(translations.size());
		if(translations.size() > 0){
			for(size_t i = translations.size() - 1; i != 0; i--){
				translation_t prev = translations[i-1];
				translation_t curr = translations[i];
				translation_t diff;
				diff.x = curr.x - prev.x;
				diff.y = curr.y - prev.y;
				diff.z = curr.z - prev.z;
				diffs_trans[i] = diff;
				trans[i] = curr;
				maxMag_trans.x = std::max(maxMag_trans.x, std::abs(diff.x));
				maxMag_trans.y = std::max(maxMag_trans.y, std::abs(diff.y));
				maxMag_trans.z = std::max(maxMag_trans.z, std::abs(diff.z));
			}
			diffs_trans[0] = trans[0] = translations[0];
		}

		std::vector<rotation_t> diffs_rots(rotations.size()), rots(rotations.size());
		rotation_t maxMag_rots = { 0, 0, 0 };
		for(size_t i = rotations.size() - 1; i != 0; i--){
			rotation_t prev = rotations[i-1].toSpherical();
			rotation_t curr = rotations[i].toSpherical();
			rotation_t diff;
			diff.y = curr.y - prev.y;
			diff.p = curr.p - prev.p;
			diff.r = curr.r - prev.r;
			diffs_rots[i] = diff;
			rots[i] = curr;
			maxMag_rots.y = std::max(maxMag_rots.y, std::abs(diff.y));
			maxMag_rots.p = std::max(maxMag_rots.p, std::abs(diff.p));
			maxMag_rots.r = std::max(maxMag_rots.r, std::abs(diff.r));
		}
		diffs_rots[0] = rots[0] = rotations[0].toSpherical();

		flags = FLAGS_KF_ROT;
		if(translations.size() > 0)
			flags |= FLAGS_KF_TRANS;
		{
			quaternion_t q1 = quaternion_t::fromSphericalFixed(rots.front().fixed_y(), rots.front().fixed_p(), rots.front().fixed_r());
			if(dot(rotations.front(), q1) < 0)
				flags |= FLAGS_QUAT0_NEG;
		}
		if(maxMag_rots.p > 0.0001) flags |= FLAGS_HAS_ROT_P;
		if(maxMag_rots.y > 0.0001) flags |= FLAGS_HAS_ROT_Y;
		if(maxMag_rots.r > 0.0001) flags |= FLAGS_HAS_ROT_R;
		if(maxMag_trans.x > 0.0001f) flags |= FLAGS_HAS_TRANS_X;
		if(maxMag_trans.y > 0.0001f) flags |= FLAGS_HAS_TRANS_Y;
		if(maxMag_trans.z > 0.0001f) flags |= FLAGS_HAS_TRANS_Z;
		if(trans.size() > 0){
			if(std::fabs(trans.front().x) > 127 || std::fabs(trans.front().y) > 127 || std::fabs(trans.front().z) > 127)
				flags |= FLAGS_HAS_TRANS_LARGE;
			if(std::fabs(trans.back().x) > 127 || std::fabs(trans.back().y) > 127 || std::fabs(trans.back().z) > 127)
				flags |= FLAGS_HAS_TRANS_LARGE;
		}
		check(ts[0] < 256, "first key frame too late");

		writer.write<uint16_t>(flags);
		writer.write<float>(ts.front());
		size_t end_time_offset = writer.size();
		writer.write<float>(0);	// filler for end timestamp

		float predicted_ts = ts.front();
		float predicted_tx = 0, predicted_ty = 0, predicted_tz = 0;

		if(flags & FLAGS_KF_TRANS){
			if(flags & FLAGS_HAS_TRANS_LARGE){
				writer.write<float>(trans.front().x);
				writer.write<float>(trans.front().y);
				writer.write<float>(trans.front().z);
				predicted_tx = trans.front().x;
				predicted_ty = trans.front().y;
				predicted_tz = trans.front().z;
				writer.write<float>(trans.back().x);
				writer.write<float>(trans.back().y);
				writer.write<float>(trans.back().z);
			}else{
				writer.write<int16_t>(trans.front().x * 128);
				writer.write<int16_t>(trans.front().y * 128);
				writer.write<int16_t>(trans.front().z * 128);
				predicted_tx = int16_t(trans.front().x * 128) / 128.f;
				predicted_ty = int16_t(trans.front().y * 128) / 128.f;
				predicted_tz = int16_t(trans.front().z * 128) / 128.f;
				writer.write<int16_t>(trans.back().x * 128);
				writer.write<int16_t>(trans.back().y * 128);
				writer.write<int16_t>(trans.back().z * 128);
			}
			if(flags & FLAGS_HAS_TRANS_ANY){
				translation_t t1 { predicted_tx, predicted_ty, predicted_tz };
				check_trans(t1, trans[0]);
			}
		}

		writer.write<uint16_t>(rots.front().fixed_y());
		writer.write<uint16_t>(rots.front().fixed_p());
		writer.write<uint16_t>(rots.front().fixed_r());

		uint16_t predicted_y = rots.front().fixed_y();
		uint16_t predicted_p = rots.front().fixed_p();
		uint16_t predicted_r = rots.front().fixed_r();

		for(size_t frameId = 1; frameId < times.size(); frameId++){
			if(flags & FLAGS_HAS_ROT_Y){
				int16_t diff = rots[frameId].fixed_y() - predicted_y;
				if(std::abs((int)diff) > 127*8){
					writer.write<uint8_t>(128);
					writer.write<uint16_t>(rots[frameId].fixed_y());
					predicted_y = rots[frameId].fixed_y();
				}else{
					writer.write<int8_t>(diff/8);
					predicted_y += int8_t(diff/8) * 8;
				}
			}
			if(flags & FLAGS_HAS_ROT_P){
				int16_t diff = rots[frameId].fixed_p() - predicted_p;
				if(std::abs((int)diff) > 127*8){
					writer.write<uint8_t>(128);
					writer.write<uint16_t>(rots[frameId].fixed_p());
					predicted_p = rots[frameId].fixed_p();
				}else{
					writer.write<int8_t>(diff/8);
					predicted_p += int8_t(diff/8) * 8;
				}
			}
			if(flags & FLAGS_HAS_ROT_R){
				int16_t diff = rots[frameId].fixed_r() - predicted_r;
				if(std::abs((int)diff) > 127*8){
					writer.write<uint8_t>(128);
					writer.write<uint16_t>(rots[frameId].fixed_r());
					predicted_r = rots[frameId].fixed_r();
				}else{
					writer.write<int8_t>(diff/8);
					predicted_r += int8_t(diff/8) * 8;
				}
			}

			bool quat_flip = false;
			{
				quaternion_t q1 = quaternion_t::fromSphericalFixed(predicted_y, predicted_p, predicted_r);
				if(dot(rotations[frameId], q1) < 0){
					q1 = -q1;
					quat_flip = true;
				}
				check_quat(q1, rotations[frameId]);
			}

			float *pred[3] = { &predicted_tx, &predicted_ty, &predicted_tz };
			const int hasT[3] = { FLAGS_HAS_TRANS_X, FLAGS_HAS_TRANS_Y, FLAGS_HAS_TRANS_Z };
			for(int c = 0; c < 3; c++){
				if(!(flags & hasT[c]))
					continue;
				float cur = c == 0 ? trans[frameId].x : c == 1 ? trans[frameId].y : trans[frameId].z;
				float diff = cur - *pred[c];
				if(std::fabs(diff) > 1){
					if(std::fabs(diff) < 128){
						writer.write<uint8_t>(128);
						writer.write<int16_t>(diff * 128);
						*pred[c] += int16_t(diff * 128) / 128.f;
					}else{
						writer.write<uint8_t>(128);
						writer.write<uint16_t>(32768);
						writer.write<float>(cur);
						*pred[c] = cur;
					}
				}else{
					int8_t fixed_diff = diff * 127;
					writer.write<int8_t>(fixed_diff);
					*pred[c] += fixed_diff / 127.f;
				}
			}
			if(flags & FLAGS_HAS_TRANS_ANY){
				translation_t t1 { predicted_tx, predicted_ty, predicted_tz };
				check_trans(t1, trans[frameId]);
			}

			{
				float diff = ts[frameId] - predicted_ts;
				uint16_t fixed_diff = diff * 256;
				if(fixed_diff >= 127){
					writer.write<uint8_t>(127 | quat_flip << 7);
					writer.write<uint16_t>(fixed_diff);
					predicted_ts += fixed_diff / 256.f;
				}else{
					writer.write<uint8_t>(fixed_diff | quat_flip << 7);
					predicted_ts += fixed_diff / 256.f;
				}
				check_float(predicted_ts, ts[frameId]);
			}
		}

		memcpy(writer.data() + end_time_offset, &predicted_ts, sizeof(float));
		return writer;
	}
};

struct animation_t {
	std::vector<sequence_t> sequences;
	std::string name;
};

struct block_t {
	std::vector<animation_t> animations;
	std::string name;
};

struct MemReader {
	const uint8_t *data;
	size_t size, pos;
	void read(void *dst, size_t n) {
		check(pos + n <= size, "file ends too early");
		memcpy(dst, data + pos, n);
		pos += n;
	}
};

struct IfpHeader {
	char ident[4];
	uint32_t size;
};

#define ROUNDSIZE(x) if((x) & 3) (x) += 4 - ((x)&3)

// a name stored in a 256 byte buffer: always ends
std::string cstr(const char *buf, size_t n) { return std::string(buf, strnlen(buf, n)); }

block_t loadIfp(MemReader &s)
{
	block_t block;
	IfpHeader anpk, info, name, dgan, cpan, anim;
	char buf[256];
	float *fbuf = (float*)buf;

	s.read(&anpk, sizeof(anpk));
	check(memcmp(anpk.ident, "ANPK", 4) == 0, "not an ANPK animation file");
	s.read(&info, sizeof(info));
	ROUNDSIZE(info.size);
	check(info.size >= 4 && info.size <= sizeof(buf), "bad block header");
	s.read(buf, info.size);
	int numAnims;
	memcpy(&numAnims, buf, 4);
	check(numAnims >= 0 && numAnims < 10000, "bad animation count");
	block.name = cstr(buf+4, info.size-4);

	for(int j = 0; j < numAnims; j++){
		s.read(&name, sizeof(name));
		ROUNDSIZE(name.size);
		check(name.size <= sizeof(buf), "bad animation name");
		s.read(buf, name.size);
		block.animations.push_back(animation_t());
		animation_t &animation = block.animations.back();
		animation.name = cstr(buf, name.size);

		s.read(&dgan, sizeof(dgan));
		s.read(&info, sizeof(info));
		ROUNDSIZE(info.size);
		check(info.size >= 4 && info.size <= sizeof(buf), "bad animation header");
		s.read(buf, info.size);
		int numSequences;
		memcpy(&numSequences, buf, 4);
		check(numSequences >= 0 && numSequences < 1000, "bad sequence count");

		for(int k = 0; k < numSequences; k++){
			animation.sequences.push_back(sequence_t());
			sequence_t &seq = animation.sequences.back();

			s.read(&cpan, sizeof(cpan));
			s.read(&anim, sizeof(anim));
			ROUNDSIZE(anim.size);
			check(anim.size >= 32 && anim.size <= sizeof(buf), "bad sequence header");
			s.read(buf, anim.size);
			int numFrames;
			memcpy(&numFrames, buf+28, 4);
			check(numFrames >= 0 && numFrames < 100000, "bad frame count");
			seq.name = cstr(buf, 28);
			if(anim.size == 44)
				memcpy(&seq.boneTag, buf+40, 4);
			if(numFrames == 0)
				continue;

			bool hasScale = false, hasTranslation = false;
			s.read(&info, sizeof(info));
			if(strncmp(info.ident, "KRTS", 4) == 0)
				hasScale = true;
			else if(strncmp(info.ident, "KRT0", 4) == 0)
				hasTranslation = true;
			else
				check(strncmp(info.ident, "KR00", 4) == 0, "unknown key frame type");

			for(int l = 0; l < numFrames; l++){
				if(hasScale){
					s.read(buf, 0x2C);
					seq.rotations.push_back(quaternion_t{fbuf[0], fbuf[1], fbuf[2], fbuf[3]}.inverted());
					seq.translations.push_back(translation_t{fbuf[4], fbuf[5], fbuf[6]});
					seq.times.push_back(fbuf[10]);
				}else if(hasTranslation){
					s.read(buf, 0x20);
					seq.rotations.push_back(quaternion_t{fbuf[0], fbuf[1], fbuf[2], fbuf[3]}.inverted());
					seq.translations.push_back(translation_t{fbuf[4], fbuf[5], fbuf[6]});
					seq.times.push_back(fbuf[7]);
				}else{
					s.read(buf, 0x14);
					seq.rotations.push_back(quaternion_t{fbuf[0], fbuf[1], fbuf[2], fbuf[3]}.inverted());
					seq.times.push_back(fbuf[4]);
				}
			}
			seq.removeQuaternionFlips();
		}
	}
	return block;
}

void putInt(Writer &w, int32_t v) { w.raw(&v, 4); }

void storeAnpv(Writer &w, block_t &block)
{
	w.raw("ANPV", 4);
	putInt(w, (int32_t)block.name.size() + 1);
	w.raw(block.name.c_str(), block.name.size() + 1);
	putInt(w, (int32_t)block.animations.size());
	for(auto &anim : block.animations){
		putInt(w, (int32_t)anim.name.size() + 1);
		w.raw(anim.name.c_str(), anim.name.size() + 1);
		putInt(w, (int32_t)anim.sequences.size());
		for(auto &seq : anim.sequences){
			putInt(w, (int32_t)seq.name.size() + 1);
			w.raw(seq.name.c_str(), seq.name.size() + 1);
			int numFrames = (int)seq.times.size();
			putInt(w, numFrames);
			putInt(w, seq.boneTag);
			if(numFrames == 0)
				continue;
			Writer data = seq.getDeltaCompressedData();
			putInt(w, (int32_t)data.size());
			w.raw(data.data(), data.size());
		}
	}
}

}

bool
isAnpv(const uint8_t *data, size_t size)
{
	return size >= 4 && memcmp(data, "ANPV", 4) == 0;
}

bool
isIfp(const uint8_t *data, size_t size)
{
	return size >= 4 && memcmp(data, "ANPK", 4) == 0;
}

bool
ifpToAnpv(const uint8_t *data, size_t size, std::vector<uint8_t> &out, std::string &error)
{
	try{
		MemReader r{data, size, 0};
		block_t block = loadIfp(r);
		Writer w;
		storeAnpv(w, block);
		out.assign(w.begin(), w.end());
		return true;
	}catch(const std::exception &e){
		error = e.what();
		return false;
	}
}

}
