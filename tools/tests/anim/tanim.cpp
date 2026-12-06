// Round-trip test of the delta-compressed animations (ANIM_DELTA_COMPRESSION)
// against the source keyframes written by mkifp.py.
//   tanim <file.ifp or .anpv> <expected.txt>
// .ifp: read like CAnimManager::LoadAnimFile's ANPK branch, encoded with the
//       game's CAnimBlendSequence::EncodeDeltaKeyframes (the load-time path)
// ANPV: read like LoadAnimFile's ANPV branch (animtool output)
// Both are then decoded with the game's CAnimBlendPlayer.
#include "common.h"
#include "AnimBlendSequence.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <vector>
#include <string>

void *RwMalloc(size_t size) { return malloc(size); }
void RwFree(void *p) { free(p); }

struct Expected { std::string anim, seq; int n, hasTrans, bone; std::vector<float> t; std::vector<CQuaternion> q; std::vector<CVector> p; };
struct Loaded { std::string anim, seq; int n, bone; CAnimBlendSequence *s; };

static FILE *f;
template<class T> T rd() { T v; if(fread(&v, sizeof v, 1, f) != 1){ printf("short read\n"); exit(2);} return v; }
static void rdbuf(void *b, size_t n) { if(n && fread(b, n, 1, f) != 1){ printf("short read\n"); exit(2);} }
struct Hdr { char ident[4]; uint32 size; };
#define ROUNDSIZE(x) if((x) & 3) (x) += 4 - ((x)&3)

static std::vector<Loaded> loadIfp(void)
{
	std::vector<Loaded> out;
	char buf[256]; float *fbuf = (float*)buf;
	Hdr hdr = rd<Hdr>();
	if(memcmp(hdr.ident, "ANPV", 4) == 0){
		rdbuf(buf, hdr.size);
		int numAnims = rd<int32>();
		for(int j = 0; j < numAnims; j++){
			int len = rd<int32>(); rdbuf(buf, len); std::string aname = buf;
			int numSeqs = rd<int32>();
			for(int k = 0; k < numSeqs; k++){
				len = rd<int32>(); rdbuf(buf, len);
				Loaded l; l.anim = aname; l.seq = buf; l.s = new CAnimBlendSequence;
				l.n = rd<int32>(); l.bone = rd<int32>();
				l.s->numFrames = l.n;
				if(l.n){
					uint32 dataSize = rd<uint32>();
					uint16 flags = rd<uint16>();
					uint32 payload = dataSize > 2 ? dataSize - 2 : 0;
					l.s->keyFrames = payload ? RwMalloc(payload) : nil;
					rdbuf(l.s->keyFrames, payload);
					l.s->type = flags;
				}
				out.push_back(l);
			}
		}
		return out;
	}
	Hdr info, name, dgan, cpan, anim;
	ROUNDSIZE(hdr.size);
	info = rd<Hdr>(); ROUNDSIZE(info.size); rdbuf(buf, info.size);
	int numAnims = *(int*)buf;
	for(int j = 0; j < numAnims; j++){
		name = rd<Hdr>(); ROUNDSIZE(name.size); rdbuf(buf, name.size); std::string aname = buf;
		dgan = rd<Hdr>(); ROUNDSIZE(dgan.size);
		info = rd<Hdr>(); ROUNDSIZE(info.size); rdbuf(buf, info.size);
		int numSeqs = *(int*)buf;
		for(int k = 0; k < numSeqs; k++){
			cpan = rd<Hdr>(); ROUNDSIZE(cpan.size);
			anim = rd<Hdr>(); ROUNDSIZE(anim.size); rdbuf(buf, anim.size);
			Loaded l; l.anim = aname; l.seq = buf; l.s = new CAnimBlendSequence;
			l.n = *(int*)(buf+28); l.bone = anim.size == 44 ? *(int*)(buf+40) : -1;
			if(l.n == 0){ out.push_back(l); continue; }
			Hdr kf = rd<Hdr>();
			bool hasScale = strncmp(kf.ident, "KRTS", 4) == 0, hasT = strncmp(kf.ident, "KRT0", 4) == 0;
			std::vector<CQuaternion> rots(l.n); std::vector<CVector> trans(l.n); std::vector<float> times(l.n);
			for(int i = 0; i < l.n; i++){
				if(hasScale){ rdbuf(buf, 0x2C); trans[i] = CVector(fbuf[4], fbuf[5], fbuf[6]); times[i] = fbuf[10]; }
				else if(hasT){ rdbuf(buf, 0x20); trans[i] = CVector(fbuf[4], fbuf[5], fbuf[6]); times[i] = fbuf[7]; }
				else { rdbuf(buf, 0x14); times[i] = fbuf[4]; }
				CQuaternion r(fbuf[0], fbuf[1], fbuf[2], fbuf[3]); r.Invert(); rots[i] = r;
			}
			// same flip removal as LoadAnimFile
			for(int i = 1; i < l.n; i++)
				if(DotProduct(rots[i-1], rots[i]) < 0.0f) rots[i] = -rots[i];
			l.s->EncodeDeltaKeyframes(rots.data(), trans.data(), times.data(), l.n, hasScale || hasT);
			out.push_back(l);
		}
	}
	return out;
}

int main(int argc, char **argv)
{
	f = fopen(argv[1], "rb");
	std::vector<Loaded> got = loadIfp();
	fclose(f);

	std::vector<Expected> exp;
	FILE *e = fopen(argv[2], "r");
	char line[512];
	while(fgets(line, sizeof line, e)){
		if(line[0] == 'S'){
			char a[64], s[64]; Expected x;
			sscanf(line, "S %63s %63s %d %d %d", a, s, &x.n, &x.hasTrans, &x.bone);
			x.anim = a; x.seq = s; exp.push_back(x);
		}else if(line[0] == 'F'){
			float t, qx, qy, qz, qw, px, py, pz;
			sscanf(line, "F %f %f %f %f %f %f %f %f", &t, &qx, &qy, &qz, &qw, &px, &py, &pz);
			exp.back().t.push_back(t); exp.back().q.push_back(CQuaternion(qx, qy, qz, qw)); exp.back().p.push_back(CVector(px, py, pz));
		}
	}
	fclose(e);
	if(got.size() != exp.size()){ printf("FAIL sequence count %zu vs %zu\n", got.size(), exp.size()); return 1; }

	double worstAng = 0, worstPos = 0, worstTime = 0, worstEndT = 0, worstStartP = 0, worstEndP = 0;
	double worstLen = 0;
	int signErrors = 0, bad = 0;
	size_t rawBytes = 0, packedBytes = 0;
	for(size_t k = 0; k < got.size(); k++){
		Loaded &g = got[k]; Expected &x = exp[k];
		if(g.seq != x.seq || g.n != x.n || g.bone != x.bone){ printf("FAIL header %s/%s\n", x.anim.c_str(), x.seq.c_str()); bad++; continue; }
		if(g.n == 0) continue;
		bool hasT = !!(g.s->type & CAnimBlendSequence::KF_TRANS);
		if(hasT != !!x.hasTrans){ printf("FAIL KF_TRANS %s\n", x.seq.c_str()); bad++; }
		rawBytes += g.n * (x.hasTrans ? 32 : 20);

		CAnimBlendPlayer p;
		p.Init(g.s->keyFrames, g.s->type, g.n);
		float tAcc = 0;
		for(int i = 0; i < g.n; i++){
			if(i > 0) p.AdvanceFrame();
			CQuaternion q = p.GetNextRotation();
			tAcc += p.GetNextTimeDelta();	// frame 0: the start time, then deltas
			float qlen = sqrtf(DotProduct(q, q));
			worstLen = fmax(worstLen, fabs(qlen - 1.0f));
			float d = DotProduct(q, x.q[i]) / qlen;	// angle between the rotations, length apart
			if(d < 0) signErrors++;
			double ang = 2*acos(fmin(1.0, fabs(d)));
			worstAng = fmax(worstAng, ang);
			if(getenv("VERBOSE") && ang*180/M_PI > 0.2) printf("  %s/%s frame %d/%d err %.3f deg  q=(%.4f %.4f %.4f %.4f) dt=%.3f\n", x.anim.c_str(), x.seq.c_str(), i, g.n, ang*180/M_PI, x.q[i].x, x.q[i].y, x.q[i].z, x.q[i].w, i ? x.t[i]-x.t[i-1] : 0.0f);
			worstTime = fmax(worstTime, fabs(tAcc - x.t[i]));
			if(x.hasTrans){
				CVector dp = p.nextTranslation - x.p[i];
				worstPos = fmax(worstPos, dp.Magnitude());
			}
		}
		// end time / start / end translation (header data used by the game)
		worstEndT = fmax(worstEndT, fabs(g.s->GetEndTime() - x.t.back()));
		if(x.hasTrans){
			worstStartP = fmax(worstStartP, (g.s->GetStartTranslation() - x.p.front()).Magnitude());
			worstEndP = fmax(worstEndP, (g.s->GetEndTranslation() - x.p.back()).Magnitude());
		}
		// looping: one more advance wraps to frame 0
		if(g.n > 1){
			p.AdvanceFrame();
			if(fabs(DotProduct(p.GetNextRotation(), x.q[0])) < 0.9999f){ printf("FAIL wrap %s\n", x.seq.c_str()); bad++; }
		}
	}
	printf("sequences %zu  worst rotation %.4f deg  worst position %.4f m  worst time %.4f s\n",
		got.size(), worstAng*180/M_PI, worstPos, worstTime);
	printf("worst quaternion length error %.2g\n", worstLen);
	printf("header: end time %.4f s, start translation %.4f m, end translation %.4f m; sign errors %d\n",
		worstEndT, worstStartP, worstEndP, signErrors);
	return bad ? 1 : 0;
}
