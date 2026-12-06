// The converter: makes a ready-to-copy PSP game folder (or an ISO or CSO)
// from a GTA III PC folder. (From the reVC PSP port's converter.) Used by the window (gui.cpp, Windows) and the command line
// (pspconv.cpp).
#pragma once

#include <stdint.h>
#include <string>

namespace conv {

enum Target {
	PSP_2000,	// PSP-2000/3000/Go/Street (64 MB)
	PSP_1000,	// PSP-1000 (32 MB): the same files (16 colours suggested in the window)
};

enum Output {
	OUT_FOLDER,	// a game folder (for PSP/GAME/<name>/, with EBOOT.PBP)
	OUT_ISO,	// a disc image with EBOOT.PBP's program in it (isowrite.h)
	OUT_CSO,	// the same, compressed
};

enum Audio {
	AUDIO_NONE,
	AUDIO_SFX,	// sound effects only (AUDIO/SFX.RAW, SFX.SDT: made SFX.ADP)
	AUDIO_ALL,	// the whole audio folder (radio, cutscene music, speech: about 1 GB)
};

struct Options {
	std::string src;	// the PC game folder (only read)
	std::string dst;	// the output folder (contents of PSP/GAME/<name>/), or the ISO or CSO file
	Output output = OUT_FOLDER;
	std::string eboot;	// ISO and CSO: the EBOOT.PBP that goes in
	std::string extras;	// the repository's gamefiles folder ("" to leave out)
	Target target = PSP_2000;
	int shrink = 2;	// textures: 1 their size, 2 half (128x64 -> 64x32), 4 a quarter (-> 32x16; fonts and menus half)
	bool lowColours = false;	// world textures with 16 colours (half the memory)
	Audio audio = AUDIO_NONE;
	bool nativeModels = true;	// every .dff (in any .img or loose) made ready for the GE (modelconv.h; needs an EBOOT that reads them)
};

// what the converter reports while it works (called from its own thread)
struct Listener {
	virtual ~Listener() {}
	virtual void line(const std::string &text) = 0;	// a line for the log
	virtual void progress(double fraction) = 0;	// 0..1
	virtual bool cancelled() { return false; }
};

// checks the folders before starting: "" when fine, else what's wrong
std::string checkFolders(const Options &opt);

// does the whole conversion; false when it stopped (error or cancelled)
bool run(const Options &opt, Listener &listener);

}
