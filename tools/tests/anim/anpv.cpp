// anpv <in.ifp> <out.anpv>: the converter's animation conversion
// (utils/pspconv/animconv.cpp) from the command line, for run.sh
#include "animconv.h"
#include <stdio.h>
#include <vector>
#include <string>

int main(int argc, char **argv)
{
	if(argc != 3){ fprintf(stderr, "usage: anpv <in.ifp> <out.anpv>\n"); return 2; }
	FILE *f = fopen(argv[1], "rb");
	if(!f){ perror(argv[1]); return 2; }
	std::vector<uint8_t> in;
	uint8_t b[65536];
	size_t n;
	while((n = fread(b, 1, sizeof(b), f)) > 0)
		in.insert(in.end(), b, b + n);
	fclose(f);
	std::vector<uint8_t> out;
	std::string err;
	if(!animconv::ifpToAnpv(in.data(), in.size(), out, err)){ fprintf(stderr, "%s\n", err.c_str()); return 1; }
	f = fopen(argv[2], "wb");
	fwrite(out.data(), 1, out.size(), f);
	fclose(f);
	return 0;
}
