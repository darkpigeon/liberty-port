// pspconv: the converter from the command line (Windows or Linux), from the
// reVC PSP port's. The window version is gui.cpp (GTA3PSPConverter.exe);
// both do the same (conv.cpp).
//
//   pspconv <GTA III folder> <output folder> [lite] [low] [options]
//   pspconv <GTA III folder> <file.iso or file.cso> --eboot <EBOOT.PBP> [...]
//
// It writes a folder ready to copy to PSP/GAME/<name>/ (add EBOOT.PBP):
// anim, data, models, TEXT, txd, with converted textures, models and
// collision, gta3.img rebuilt, the repository's gamefiles over them, and
// the sound if asked. Or all that and the EBOOT.PBP's program as a PSP disc
// image, ISO or CSO (the output's ending, or --iso / --cso). main.scm and
// the animations are copied as they are.
#include "conv.h"
#include "fsutil.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct Printer : conv::Listener {
	int lastPercent = -1;
	void line(const std::string &text) override {
		if(lastPercent >= 0){
			printf("\n");
			lastPercent = -1;
		}
		printf("%s\n", text.c_str());
		fflush(stdout);
	}
	void progress(double f) override {
		int p = (int)(f * 100);
		if(p != lastPercent){
			lastPercent = p;
			printf("\r%3d%%", p);
			fflush(stdout);
		}
	}
};

static void
usage(const char *me)
{
	printf("usage: %s <GTA III folder> <output folder> [lite] [low] [options]\n"
	       "       %s <GTA III folder> <name.iso or name.cso> --eboot <EBOOT.PBP> [lite] [low] [options]\n"
	       "  (nothing)  for the PSP-2000/3000/Go/Street\n"
	       "  lite       for the PSP-1000 (the same files: use the PSP-1000 EBOOT)\n"
	       "  low        world textures with 16 colours (half their memory)\n"
	       "options:\n"
	       "  --size original|half|quarter   texture size: their own, 2x smaller (default:\n"
	       "                         128x64 -> 64x32) or 4x smaller (128x64 -> 32x16; fonts,\n"
	       "                         menus, the radar map and weapons with their icons 2x\n"
	       "                         smaller)\n"
	       "  --audio none|sfx|all   sound: none (default), sound effects only, everything (~1 GB)\n"
	       "  --no-native-models     leave the models (.dff) in the PC format (the PSP converts\n"
	       "                         them while playing; for EBOOTs that can't read GE-ready models)\n"
	       "  --extras <folder>      the repository's gamefiles folder (default: gamefiles next to\n"
	       "                         this program, or in the current folder); --extras none to leave out\n"
	       "  --eboot <EBOOT.PBP>    a disc image instead of a folder (the output ends in .iso or\n"
	       "                         .cso): the game with this EBOOT.PBP's program, for a CFW that\n"
	       "                         starts ISOs (Memory Stick: ISO/)\n"
	       "  --iso, --cso           the image's kind whatever the output's name ends with\n", me, me);
}

int
main(int argc, char *argv[])
{
	if(argc < 3){
		usage(argv[0]);
		return 1;
	}
	conv::Options opt;
	opt.src = argv[1];
	opt.dst = argv[2];
	bool extrasGiven = false;
	for(int i = 3; i < argc; i++){
		std::string a = fs::lower(argv[i]);
		if(a == "--eboot" && i+1 < argc){
			opt.eboot = argv[++i];
		}else if(a == "--iso"){
			opt.output = conv::OUT_ISO;
		}else if(a == "--cso"){
			opt.output = conv::OUT_CSO;
		}else if(a == "lite"){
			opt.target = conv::PSP_1000;
		}else if(a == "low"){
			opt.lowColours = true;
		}else if(a == "--size" && i+1 < argc){
			std::string v = fs::lower(argv[++i]);
			if(v == "original" || v == "1") opt.shrink = 1;
			else if(v == "half" || v == "2") opt.shrink = 2;
			else if(v == "quarter" || v == "4") opt.shrink = 4;
			else{
				usage(argv[0]);
				return 1;
			}
		}else if(a == "--audio" && i+1 < argc){
			std::string v = fs::lower(argv[++i]);
			opt.audio = v == "all" ? conv::AUDIO_ALL : v == "sfx" ? conv::AUDIO_SFX : conv::AUDIO_NONE;
		}else if(a == "--no-native-models"){
			opt.nativeModels = false;
		}else if(a == "--extras" && i+1 < argc){
			opt.extras = argv[++i];
			if(fs::lower(opt.extras) == "none")
				opt.extras.clear();
			extrasGiven = true;
		}else{
			usage(argv[0]);
			return 1;
		}
	}
	if(!extrasGiven){
		std::string me = argv[0];
		size_t cut = me.find_last_of("/\\");
		std::string next = cut == std::string::npos ? "gamefiles" : fs::join(me.substr(0, cut), "gamefiles");
		opt.extras = fs::isDir(next) ? next : fs::isDir("gamefiles") ? "gamefiles" : next;
	}
	// an image: --iso/--cso, or the output's ending with --eboot
	if(opt.output == conv::OUT_FOLDER && !opt.eboot.empty())
		opt.output = fs::endsWithNoCase(opt.dst, ".cso") ? conv::OUT_CSO : conv::OUT_ISO;
	Printer p;
	return conv::run(opt, p) ? 0 : 2;
}
