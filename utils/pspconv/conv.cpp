// The converter's work (see conv.h), from the reVC PSP port's converter,
// for GTA III. Textures: shrunk, palettized (4/8 bit) and swizzled for the
// PSP GE, so the PSP never decodes or resizes a texture while you play.
// Models made ready for the GE, collision made compact, animations made the
// delta streams the game plays (ANPV), the sound effects 4-bit ADPCM.
// main.scm is copied as it is.
#include "conv.h"
#include "fsutil.h"
#include "modelconv.h"
#include "colconv.h"
#include "animconv.h"
#include "sfxconv.h"
#include "isowrite.h"

#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <ctype.h>
#include <map>
#include <set>
#include <vector>

#include <rw.h>

using namespace rw;

namespace conv {

namespace {

// ---- textures (from the old pspconv.cpp) ----

int gShrink = 2;	// 1: original size, 2: half, 4: a quarter
bool gLite;	// PSP-1000 (only the name in the log and the 16 colours suggested in the window differ now)
bool gLow;	// PSP-2000/3000 "low": world textures keep their size but get 16 colours
std::set<std::string> gKeepColours;	// peds, vehicles, weapons: stay 256 colours in "low"
std::set<std::string> gWeaponTxds;	// weapons (ruger, colt45...): their HUD icon is in there
int gNumConverted, gNumFailed;

std::string lower(const std::string &s) { return fs::lower(s); }

bool
isUiTxd(const std::string &txdName)
{
	std::string n = lower(txdName);
	return n.find("loadsc") == 0 || n.find("splash") == 0 || n.find("mainsc") == 0 ||
		n.find("font") == 0 || n == "menu.txd" ||
		n.find("fronten") == 0 || n.find("frontend") == 0 || n.find("btns") != std::string::npos ||
		n == "hud.txd" || n == "misc.txd" ||
		n == "news.txd" ||	// (the newspaper headlines shown between missions)
		n.find("radar") == 0;	// (the map's tiles, radar00..radar63: the radar and the pause menu's map)
}

// cutscene characters (csplay.txd, cskent.txd...): close-ups of faces,
// they keep 256 colours and get bigger textures
bool
isCutsceneCharTxd(const std::string &txdName)
{
	std::string n = lower(txdName);
	return n.size() > 2 && n.compare(0, 2, "cs") == 0 && n[2] != '_';
}

// The size a texture gets: its own, halved or quartered (both sides, so it
// keeps its shape: 128x64 -> 64x32 -> 32x16). Sides that aren't a power of
// two are first rounded the way librw's PSP conversion does it, and the GE
// can't use more than 512.
int
roundPow2(int v)
{
	int p = 1;
	while(p < v) p *= 2;
	if(p != v && p/2 >= 1 && p/2 >= v*3/4)
		p /= 2;
	return p;
}

// a weapon's (GTA III's are objects in default.ide: colt45, uzi...); kept
// 256 colours with "low" and at most 2x smaller
static bool
isWeaponTxd(const std::string &txdName)
{
	std::string n = lower(txdName);
	size_t dot = n.rfind('.');
	if(dot != std::string::npos)
		n = n.substr(0, dot);
	return gWeaponTxds.count(n) != 0;
}

// fonts and menus (and loading screens, the HUD, the radar's map, the
// weapons with their icons) at most 2x smaller, so their text, the streets
// and the icons stay readable
int
maxSizeFor(const std::string &txdName, int width, int height)
{
	int w = roundPow2(width), h = roundPow2(height);
	int m = w > h ? w : h;
	int shrink = (isUiTxd(txdName) || isWeaponTxd(txdName)) && gShrink > 2 ? 2 : gShrink;
	m /= shrink;	// (rasterFromImageEx halves both sides until both fit)
	if(m < 1) m = 1;
	if(m > 512) m = 512;
	return m;
}

int
palettizeFor(const std::string &txdName)
{
	if(isUiTxd(txdName) || isCutsceneCharTxd(txdName))
		return 1;
	if(gLow){
		std::string n = lower(txdName);
		size_t dot = n.rfind('.');
		if(dot != std::string::npos)
			n = n.substr(0, dot);
		return gKeepColours.count(n) ? 1 : 2;
	}
	return 1;
}

// txd names of peds, vehicles and weapons from an .ide file
void
readKeepColoursFrom(const std::string &path)
{
	std::vector<uint8_t> data;
	if(path.empty() || !fs::readAll(path, data))
		return;
	std::string all(data.begin(), data.end());
	bool keep = false, weapons = false;
	size_t pos = 0;
	while(pos < all.size()){
		size_t eol = all.find('\n', pos);
		std::string l = lower(all.substr(pos, eol == std::string::npos ? std::string::npos : eol - pos));
		pos = eol == std::string::npos ? all.size() : eol + 1;
		size_t a = l.find_first_not_of(" \t\r\n");
		if(a == std::string::npos || l[a] == '#')
			continue;
		l = l.substr(a);
		if(l.compare(0, 3, "end") == 0 && (l.size() == 3 || !isalnum((unsigned char)l[3]))){
			keep = weapons = false;
			continue;
		}
		if(l.compare(0, 4, "peds") == 0 || l.compare(0, 4, "cars") == 0 || l.compare(0, 4, "weap") == 0 ||
		   l.compare(0, 4, "objs") == 0){
			keep = l.compare(0, 4, "objs") != 0;
			weapons = l.compare(0, 4, "weap") == 0 || l.compare(0, 4, "objs") == 0;
			continue;
		}
		if(!(keep || weapons) || !isdigit((unsigned char)l[0]))
			continue;
		// id, model, txd, ...
		size_t c1 = l.find(','), c2 = c1 == std::string::npos ? c1 : l.find(',', c1+1);
		if(c2 == std::string::npos)
			continue;
		// (the model's name: peds, cars and weapons have a txd of that name)
		std::string txd = l.substr(c1+1, c2-c1-1);
		if(!keep){
			// objs: only GTA III's weapons
			static const char *kWeapons[] = { "colt45", "uzi", "shotgun", "ak47", "m16", "sniper",
				"rocketla", "flame", "molotov", "grenade", "bat", "bomb", "camera", nullptr };
			size_t mb = txd.find_first_not_of(" \t"), me = txd.find_last_not_of(" \t");
			std::string model = mb == std::string::npos ? "" : txd.substr(mb, me-mb+1);
			bool isWeapon = false;
			for(int w = 0; kWeapons[w]; w++)
				if(model == kWeapons[w])
					isWeapon = true;
			if(!isWeapon)
				continue;
		}
		size_t b = txd.find_first_not_of(" \t"), e = txd.find_last_not_of(" \t");
		if(b != std::string::npos){
			gKeepColours.insert(txd.substr(b, e-b+1));
			if(weapons)
				gWeaponTxds.insert(txd.substr(b, e-b+1));
		}
	}
}

void
readKeepColours(const std::string &srcDir)
{
	gKeepColours.clear();
	gWeaponTxds.clear();
	readKeepColoursFrom(fs::resolveNoCase(srcDir, "data/default.ide"));
	gKeepColours.insert("player");	// (models/generic/player.bmp is the skin; the model's txd)
}

// Convert all textures of a TXD in memory, return new TXD bytes
bool
convertTxd(const uint8_t *data, size_t size, const std::string &name, std::vector<uint8_t> &out)
{
	StreamMemory in;
	in.open((uint8*)data, (uint32)size);
	if(!findChunk(&in, ID_TEXDICTIONARY, nil, nil)){
		in.close();
		return false;
	}
	TexDictionary *txd = TexDictionary::streamRead(&in);
	in.close();
	if(txd == nil)
		return false;

	FORLIST(lnk, txd->textures){
		Texture *tex = Texture::fromDict(lnk);
		Raster *ras = tex->raster;
		int pal = palettizeFor(name);
		// already converted textures are only redone to get 16 colours
		if(ras == nil)
			continue;
		if(ras->platform == PLATFORM_PSP && !(gLow && pal == 2 && ras->depth == 8))
			continue;
		Image *img = ras->toImage();
		if(img == nil){
			gNumFailed++;
			continue;
		}
		// (already converted textures keep their size: only the colours are redone)
		int maxSize = ras->platform == PLATFORM_PSP ? 512 : maxSizeFor(name, img->width, img->height);
		Raster *n = psp::rasterFromImageEx(img, maxSize, pal, 1);
		img->destroy();
		if(n == nil){
			gNumFailed++;
			continue;
		}
		ras->destroy();
		tex->raster = n;
		gNumConverted++;
	}

	uint32 sz = txd->streamGetSize() + 12;
	out.resize(sz + 64);
	StreamMemory os;
	os.open(out.data(), 0, (uint32)out.size());
	txd->streamWrite(&os);
	out.resize(os.getLength());
	os.close();
	txd->destroy();
	return true;
}

// The player's skin pictures (models/generic/player.bmp, skins/*.bmp): the game
// reads them as BMP files and makes a full-colour texture of them. A TXD with
// the PSP texture is written next to each one (player.txd for player.bmp),
// which the PSP game reads instead; the BMP stays for the skin list.
bool
isSkinBmp(const std::string &relLower)
{
	if(!fs::endsWithNoCase(relLower, ".bmp"))
		return false;
	return relLower == "models/generic/player.bmp" ||
		(relLower.compare(0, 6, "skins/") == 0 && relLower.find('/', 6) == std::string::npos);
}

bool
convertSkinBmp(const std::string &path, const std::string &texName, std::vector<uint8_t> &out)
{
	Image *img = readBMP(path.c_str());
	if(img == nil)
		return false;
	// (the same size and colours as the player model's own textures)
	Raster *ras = psp::rasterFromImageEx(img, maxSizeFor("player.txd", img->width, img->height),
		palettizeFor("player.txd"), 1);
	img->destroy();
	if(ras == nil){
		gNumFailed++;
		return false;
	}
	Texture *tex = Texture::create(ras);
	strncpy(tex->name, texName.c_str(), sizeof(tex->name)-1);
	tex->name[sizeof(tex->name)-1] = '\0';
	tex->setFilter(Texture::LINEAR);
	TexDictionary *txd = TexDictionary::create();
	txd->add(tex);
	uint32 sz = txd->streamGetSize() + 12;
	out.resize(sz + 64);
	StreamMemory os;
	os.open(out.data(), 0, (uint32)out.size());
	txd->streamWrite(&os);
	out.resize(os.getLength());
	os.close();
	txd->destroy();
	gNumConverted++;
	return true;
}

void
startRw(void)
{
	static bool started;
	if(started)
		return;
	started = true;
	Engine::init();
	registerMeshPlugin();
	registerNativeDataPlugin();
	registerAnisotropyPlugin();
	Engine::open(nil);
	Engine::start();
	d3d::isP8supported = 1;	// keep palettes as palettes
}

// ---- the run ----

struct Stop {};	// thrown to stop (error already reported, or cancelled)

struct Job {
	const Options &opt;
	Listener &out;
	int64_t total = 0, done = 0;
	double lastShown = -1;
	int filesCopied = 0;
	modelconv::Stats models;
	colconv::Stats cols;	// collision files made compact
	std::vector<std::string> colFailures;
	int modelFilesFailed = 0;
	std::vector<std::string> modelFailures;
	int anims = 0, animsFailed = 0, animsKept = 0;
	std::vector<std::string> animFailures;
	int64_t bytesWritten = 0;
	std::string work;	// where the files are made: the output folder, or the image's folder
	bool made = false;	// work is the image's folder, made by this job
	std::vector<std::pair<std::string, std::string>> direct;	// image: files that go in as they are (path in the game, file)
	double scale = 1.0;	// image: the conversion is the first part of the progress bar

	Job(const Options &o, Listener &l) : opt(o), out(l) {}

	void say(const char *fmt, ...) {
		char b[1024];
		va_list ap;
		va_start(ap, fmt);
		vsnprintf(b, sizeof(b), fmt, ap);
		va_end(ap);
		out.line(b);
	}
	void fail(const char *fmt, ...) {
		char b[1024];
		va_list ap;
		va_start(ap, fmt);
		vsnprintf(b, sizeof(b), fmt, ap);
		va_end(ap);
		out.line(std::string("ERROR: ") + b);
		throw Stop();
	}
	void advance(int64_t bytes) {
		done += bytes;
		double f = total > 0 ? (double)done / (double)total : 0;
		if(f > 1) f = 1;
		f *= scale;
		if(f - lastShown >= 0.002 || f >= 1){
			lastShown = f;
			out.progress(f);
		}
		if(out.cancelled()){
			out.line(opt.output == OUT_FOLDER ? "Cancelled. The output folder is incomplete." : "Cancelled.");
			throw Stop();
		}
	}
	static void onCopied(void *job, int64_t n) { ((Job*)job)->advance(n); }

	void write(const std::string &path, const std::vector<uint8_t> &data) {
		if(!fs::writeAll(path, data))
			fail("can't write %s (disk full or no permission?)", path.c_str());
		bytesWritten += (int64_t)data.size();
	}
	void read(const std::string &path, std::vector<uint8_t> &data) {
		if(!fs::readAll(path, data))
			fail("can't read %s", path.c_str());
	}

	// one animation file: ANPV, the delta streams the game plays (a file it
	// can't convert is copied; the game then encodes it while loading)
	const std::vector<uint8_t> &anim(const std::string &name, const std::vector<uint8_t> &in, std::vector<uint8_t> &conv) {
		if(in.empty())
			return in;
		if(animconv::isAnpv(in.data(), in.size())){
			animsKept++;
			return in;
		}
		std::string err;
		if(animconv::ifpToAnpv(in.data(), in.size(), conv, err)){
			anims++;
			return conv;
		}
		animsFailed++;
		if(animFailures.size() < 12)
			animFailures.push_back(name + " (" + err + ")");
		return in;
	}
};

struct Item {
	std::string from;	// full path
	std::string rel;	// as written in the output
	int64_t size;
};

void
walk(const std::string &base, const std::string &rel, std::map<std::string, Item> &items)
{
	std::vector<fs::Entry> entries;
	if(!fs::list(fs::join(base, rel), entries))
		return;
	for(auto &e : entries){
		std::string r = rel.empty() ? e.name : rel + "/" + e.name;
		if(e.isDir)
			walk(base, r, items);
		else{
			// (an extras file replaces the game's one with the same name)
			Item it{fs::join(base, r), r, e.size};
			auto found = items.find(lower(r));
			if(found != items.end())
				it.rel = found->second.rel;	// keep the game's spelling
			items[lower(r)] = it;
		}
	}
}

// the parts of the game the PSP port reads (not movies, mp3, the exe...)
const char *kFolders[] = { "anim", "data", "models", "TEXT", "txd" };

void
convertImg(Job &job, const std::string &imgPath, const std::string &dirPath,
	const std::string &outImg, const std::string &outDir, const char *what)
{
	std::vector<uint8_t> dirData;
	job.read(dirPath, dirData);
	struct DirEntry {
		uint32_t offset;	// sectors
		uint32_t size;	// sectors
		char name[24];
	};
	size_t n = dirData.size() / sizeof(DirEntry);
	std::vector<DirEntry> entries(n);
	if(n)
		memcpy(entries.data(), dirData.data(), n * sizeof(DirEntry));
	FILE *img = fs::open(imgPath, "rb");
	if(img == nullptr)
		job.fail("can't read %s", imgPath.c_str());
	FILE *out = fs::open(outImg, "wb");
	if(out == nullptr){
		fclose(img);
		job.fail("can't write %s", outImg.c_str());
	}
	int64_t inBytes = 0, outBytes = 0;
	int txds = 0, dffs = 0, cols = 0, ifps = 0;
	uint32_t sector = 0;
	std::vector<uint8_t> buf, conv, padded;
	try{
		for(size_t i = 0; i < n; i++){
			DirEntry &e = entries[i];
			buf.resize((size_t)e.size * 2048);
			std::string name(e.name, strnlen(e.name, 24));
			if(fseek(img, (long)e.offset * 2048, SEEK_SET) != 0 ||
			   (!buf.empty() && fread(buf.data(), 1, buf.size(), img) != buf.size()))
				job.say("  %s: short read, copied what was there", name.c_str());
			const std::vector<uint8_t> *data = &buf;
			if(fs::endsWithNoCase(name, ".txd")){
				if(convertTxd(buf.data(), buf.size(), name, conv)){
					data = &conv;
					txds++;
				}else
					job.say("  %s: couldn't convert its textures, copied", name.c_str());
			}else if(fs::endsWithNoCase(name, ".col")){
				std::string err;
				if(colconv::convert(buf.data(), buf.size(), conv, job.cols, err)){
					data = &conv;
					cols++;
				}else if(!err.empty() && job.colFailures.size() < 8)
					job.colFailures.push_back(name + " (" + err + ")");
			}else if(fs::endsWithNoCase(name, ".ifp")){
				data = &job.anim(name, buf, conv);
				if(data == &conv)
					ifps++;
			}else if(fs::endsWithNoCase(name, ".dff") && job.opt.nativeModels){
				std::string err;
				if(modelconv::convertDff(buf.data(), buf.size(), conv, job.models, err)){
					data = &conv;
					dffs++;
				}else{
					job.modelFilesFailed++;
					if(job.modelFailures.size() < 8)
						job.modelFailures.push_back(name + " (" + err + ")");
				}
			}
			uint32_t sectors = (uint32_t)((data->size() + 2047) / 2048);
			padded.assign(data->begin(), data->end());
			padded.resize((size_t)sectors * 2048, 0);
			if(!padded.empty() && fwrite(padded.data(), 1, padded.size(), out) != padded.size())
				job.fail("can't write %s (disk full?)", outImg.c_str());
			e.offset = sector;
			e.size = sectors;
			sector += sectors;
			inBytes += (int64_t)buf.size();
			outBytes += (int64_t)padded.size();
			job.advance((int64_t)buf.size());
		}
	}catch(...){
		fclose(img);
		fclose(out);
		throw;
	}
	fclose(img);
	if(fclose(out) != 0)
		job.fail("can't write %s (disk full?)", outImg.c_str());
	job.bytesWritten += outBytes;
	std::vector<uint8_t> newDir(n * sizeof(DirEntry));
	if(n)
		memcpy(newDir.data(), entries.data(), newDir.size());
	job.write(outDir, newDir);
	job.say("%s: %d files (%d texture sets, %d models, %d animation files, %d collision files converted), %.1f MB -> %.1f MB",
		what, (int)n, txds, dffs, ifps, cols, inBytes/1048576.0, outBytes/1048576.0);
}

bool
isTextureFolder(const std::string &relLower)
{
	return relLower.compare(0, 7, "models/") == 0 || relLower.compare(0, 4, "txd/") == 0;
}

void
listTree(const std::string &dir, const std::string &rel, std::vector<iso::File> &out)
{
	std::vector<fs::Entry> entries;
	fs::list(dir, entries);
	for(const fs::Entry &e : entries){
		std::string r = rel.empty() ? e.name : rel + "/" + e.name;
		if(e.isDir)
			listTree(fs::join(dir, e.name), r, out);
		else{
			iso::File f;
			f.path = "PSP_GAME/USRDIR/" + r;
			f.src = fs::join(dir, e.name);
			out.push_back(f);
		}
	}
}

// the converted files (in job.work), the ones that go in as they are and
// the EBOOT.PBP's parts into the ISO or CSO; then the folder is deleted
void
makeImage(Job &job, const iso::Pbp &pbp)
{
	const Options &opt = job.opt;
	bool cso = opt.output == OUT_CSO;
	std::vector<iso::File> files;
	listTree(job.work, "", files);
	for(auto &d : job.direct){
		iso::File f;
		f.path = "PSP_GAME/USRDIR/" + d.first;
		f.src = d.second;
		files.push_back(f);
	}
	auto bytes = [&](const char *path, const std::vector<uint8_t> &data) {
		iso::File f;
		f.path = path;
		f.data = data;
		files.push_back(f);
	};
	static const char umdData[] = "RE30-00001|0000000000000001|0001|G";	// (the game's ID: the savedata's RE3000001)
	bytes("UMD_DATA.BIN", std::vector<uint8_t>(umdData, umdData + sizeof(umdData) - 1));
	bytes("PSP_GAME/PARAM.SFO", iso::umdSfo(pbp, "RE3000001"));
	// the XMB's: the icon, the animated one, the pictures, the music
	if(!pbp.icon0.empty()) bytes("PSP_GAME/ICON0.PNG", pbp.icon0);
	if(!pbp.icon1.empty()) bytes("PSP_GAME/ICON1.PMF", pbp.icon1);
	if(!pbp.pic0.empty()) bytes("PSP_GAME/PIC0.PNG", pbp.pic0);
	if(!pbp.pic1.empty()) bytes("PSP_GAME/PIC1.PNG", pbp.pic1);
	if(!pbp.snd0.empty()) bytes("PSP_GAME/SND0.AT3", pbp.snd0);
	bytes("PSP_GAME/SYSDIR/EBOOT.BIN", pbp.program);

	struct L : iso::Listener {
		Job &job;
		explicit L(Job &j) : job(j) {}
		void progress(int64_t done, int64_t total) override {
			job.out.progress(0.6 + 0.4*(total > 0 ? (double)done/total : 1.0));
		}
		bool cancelled() override { return job.out.cancelled(); }
	} l(job);
	job.say("writing the %s: %d files%s...", cso ? "CSO" : "ISO", (int)files.size(), cso ? " (compressing)" : "");
	std::string err;
	if(!iso::write(files, opt.dst, cso, "GTA_III", l, err)){
		if(err == "cancelled"){
			job.out.line("Cancelled.");
			throw Stop();
		}
		job.fail("%s", err.c_str());
	}
	fs::removeTree(job.work);
	job.made = false;
	int64_t size = fs::size(opt.dst);
	job.out.progress(1.0);
	job.say("Done: %s (%.0f MB). Put it in the ISO folder of the Memory Stick (ms0:/ISO/) and start it "
		"from Game > Memory Stick, with a CFW that starts ISOs (ARK-4, PRO, ME).", opt.dst.c_str(), size/1048576.0);
	job.say("The game keeps its psp_settings.txt and re3_log.txt in PSP/SAVEDATA/RE3000001SYS (\"Settings and log\" in Saved Data).");
	if(pbp.memsize)
		job.say("This version uses the PSP-2000/3000/Go's extra memory, which a CFW only gives games started from an ISO "
			"when told to: turn on \"Use Extra Memory\" (ARK-4) or \"Force High Memory Layout\" (PRO) for games.");
}

}

std::string
checkFolders(const Options &opt)
{
	bool image = opt.output != OUT_FOLDER;
	const char *kind = opt.output == OUT_CSO ? "CSO" : "ISO";
	if(opt.src.empty())
		return "Choose your GTA III folder.";
	if(opt.dst.empty())
		return image ? std::string("Choose where to save the ") + kind + " file." : "Choose an output folder.";
	if(image){
		if(opt.eboot.empty())
			return std::string("Choose the EBOOT.PBP that goes into the ") + kind + " (the GTA III PSP game's).";
		if(!fs::exists(opt.eboot) || fs::isDir(opt.eboot))
			return "The EBOOT.PBP file doesn't exist.";
		if(fs::isDir(opt.dst))
			return std::string("The ") + kind + " file's name is a folder's: choose a file name (like gta3." + (opt.output == OUT_CSO ? "cso" : "iso") + ").";
	}
	if(!fs::isDir(opt.src))
		return "The GTA III folder doesn't exist.";
	if(fs::resolveNoCase(opt.src, "models/gta3.img").empty() || fs::resolveNoCase(opt.src, "models/gta3.dir").empty() ||
	   fs::resolveNoCase(opt.src, "data/main.scm").empty())
		return "That folder isn't GTA III for PC: it needs models\\gta3.img, models\\gta3.dir and data\\main.scm.";
	if(fs::samePath(opt.src, opt.dst) || fs::isInside(opt.dst, opt.src))
		return image ? std::string("The ") + kind + " file can't go inside the game folder: choose another place." :
			"The output folder can't be the game folder or inside it: choose another one.";
	if(fs::isInside(opt.src, opt.dst))
		return "The game folder can't be inside the output folder: choose another one.";
	return "";
}

bool
run(const Options &opt, Listener &listener)
{
	Job job(opt, listener);
	try{
		std::string err = checkFolders(opt);
		if(!err.empty())
			job.fail("%s", err.c_str());

		// ISO/CSO: the files are made in a folder next to the image first (all
		// but those copied as they are, which go into the image from where
		// they are), then put into the image, and the folder is deleted
		bool image = opt.output != OUT_FOLDER;
		iso::Pbp pbp;
		if(image){
			std::string e;
			if(!iso::readPbp(opt.eboot, pbp, e))
				job.fail("%s", e.c_str());
			job.say("%s: %s, with %s (%s)", opt.output == OUT_CSO ? "CSO" : "ISO", opt.dst.c_str(), opt.eboot.c_str(),
				pbp.memsize ? "the PSP-2000/3000/Go/Street version" : "the PSP-1000 version");
			if(opt.target == PSP_1000 && pbp.memsize)
				job.say("WARNING: that EBOOT.PBP is the PSP-2000/3000/Go/Street version: a PSP-1000 can't run it (it needs the PSP-1000 one)");
			job.scale = 0.6;	// (the image is the rest)
			for(int i = 1; ; i++){
				job.work = opt.dst + (i == 1 ? std::string(".files") : ".files" + std::to_string(i));
				if(!fs::exists(job.work)) break;
			}
		}else
			job.work = opt.dst;

		gLite = opt.target == PSP_1000;
		gLow = opt.lowColours;
		gShrink = opt.shrink == 1 || opt.shrink == 4 ? opt.shrink : 2;
		gNumConverted = gNumFailed = 0;
		if(gLow || gShrink > 2)	// (the colours to keep; the weapons kept 2x)
			readKeepColours(opt.src);
		else
			gKeepColours.clear(), gWeaponTxds.clear();
		startRw();

		const char *size = gShrink == 1 ? "their original size" : gShrink == 2 ? "2x smaller" : "4x smaller (fonts, menus, the HUD, newspapers, the radar map and weapon icons 2x)";
		job.say("%s: textures %s, %s", gLite ? "PSP-1000" : "PSP-2000/3000/Go/Street", size,
			gLow ? "world textures with 16 colours (people, vehicles and weapons keep 256)" : "256 colours");
		job.say("animations made delta streams (ANPV); main.scm copied as it is");

		// what goes out: the game's folders, with the repository's extras over them
		std::map<std::string, Item> items;
		for(const char *f : kFolders){
			std::string real = fs::findNoCase(opt.src, f);
			if(!real.empty()){
				std::map<std::string, Item> part;
				walk(opt.src, real, part);
				for(auto &kv : part){
					// output folder names as the port expects them
					Item it = kv.second;
					it.rel = std::string(f) + it.rel.substr(real.size());
					items[kv.first] = it;
				}
			}
		}
		int extras = 0;
		if(!opt.extras.empty()){
			if(!fs::isDir(opt.extras))
				job.say("WARNING: the gamefiles folder isn't next to the converter (%s): the PSP menus will miss their button pictures and texts", opt.extras.c_str());
			else for(const char *f : kFolders){
				std::string real = fs::findNoCase(opt.extras, f);
				if(real.empty())
					continue;
				std::map<std::string, Item> part;
				walk(opt.extras, real, part);
				for(auto &kv : part){
					Item it = kv.second;
					auto found = items.find(kv.first);
					it.rel = found != items.end() ? found->second.rel : std::string(f) + it.rel.substr(real.size());
					items[kv.first] = it;
					extras++;
				}
			}
		}
		std::string imgRel = "models/gta3.img", dirRel = "models/gta3.dir";
		if(!items.count(imgRel) || !items.count(dirRel))
			job.fail("models\\gta3.img or gta3.dir is missing");
		// every archive (an .img with its .dir: gta3.img, the cutscenes' cuts.img,
		// any other one) is rebuilt with its models, textures and collision
		// converted like the loose files; gta3.img last
		std::vector<std::pair<std::string, std::string>> archives;
		std::set<std::string> inArchives;
		for(auto &kv : items){
			const std::string &key = kv.first;
			if(key == imgRel || key.size() < 4 || key.compare(key.size() - 4, 4, ".img") != 0)
				continue;
			std::string dir = key.substr(0, key.size() - 4) + ".dir";
			if(items.count(dir)){
				archives.push_back({key, dir});
				inArchives.insert(key);
				inArchives.insert(dir);
			}
		}
		archives.push_back({imgRel, dirRel});
		inArchives.insert(imgRel);
		inArchives.insert(dirRel);

		// sound
		std::map<std::string, Item> audio;
		if(opt.audio != AUDIO_NONE){
			std::string real = fs::findNoCase(opt.src, "audio");
			if(real.empty())
				job.say("WARNING: there's no audio folder in the game folder: no sound");
			else{
				walk(opt.src, real, audio);
				if(opt.audio == AUDIO_SFX){
					std::map<std::string, Item> sfx;
					for(auto &kv : audio){
						std::string base = kv.first.substr(kv.first.find('/') + 1);
						if(base == "sfx.raw" || base == "sfx.sdt")
							sfx[kv.first] = kv.second;
					}
					audio.swap(sfx);
					if(audio.size() < 2)
						job.say("WARNING: SFX.RAW or SFX.SDT is missing from the audio folder");
				}
				for(auto &kv : audio)
					kv.second.rel = "AUDIO" + kv.second.rel.substr(real.size());
			}
		}

		for(auto &kv : items)
			job.total += kv.second.size;
		for(auto &kv : audio)
			job.total += kv.second.size;
		job.say("%d files to write (%.0f MB to read)", (int)(items.size() + audio.size()), job.total/1048576.0);
		if(extras)
			job.say("%d files from gamefiles (menus, button pictures, texts) added", extras);

		if(!fs::makeDirs(job.work))
			job.fail("can't create the output folder %s", job.work.c_str());
		job.made = image;

		std::vector<uint8_t> in, conv;
		int txdFiles = 0, dffFiles = 0, skinFiles = 0;
		for(auto &kv : items){
			const std::string &key = kv.first;
			const Item &it = kv.second;
			if(inArchives.count(key))
				continue;	// below
			std::string dst = fs::join(job.work, it.rel);
			if(isSkinBmp(key)){
				// (the PSP texture goes next to it; the BMP itself is handled below)
				std::string base = it.rel.substr(0, it.rel.size() - 4);
				size_t slash = base.find_last_of('/');
				std::string texName = slash == std::string::npos ? base : base.substr(slash + 1);
				std::string txdDst = fs::join(job.work, base + ".txd");
				size_t c = txdDst.find_last_of("/\\");
				if(c != std::string::npos && !fs::makeDirs(txdDst.substr(0, c)))
					job.fail("can't create the folder for %s", txdDst.c_str());
				if(convertSkinBmp(it.from, texName, conv)){
					job.write(txdDst, conv);
					skinFiles++;
				}else
					job.say("  %s: couldn't make a PSP texture of it, the PSP converts it when loading", it.rel.c_str());
			}
			bool isAnim = key.compare(0, 5, "anim/") == 0 && fs::endsWithNoCase(key, ".ifp");
			bool plain = !((isTextureFolder(key) && fs::endsWithNoCase(key, ".txd")) ||
				(opt.nativeModels && fs::endsWithNoCase(key, ".dff")) || fs::endsWithNoCase(key, ".col") || isAnim);
			if(image && plain){
				// (into the image from where it is)
				job.direct.push_back({ it.rel, it.from });
				job.advance(it.size);
				job.filesCopied++;
				continue;
			}
			size_t cut = dst.find_last_of("/\\");
			if(cut != std::string::npos && !fs::makeDirs(dst.substr(0, cut)))
				job.fail("can't create the folder for %s", dst.c_str());

			if(isTextureFolder(key) && fs::endsWithNoCase(key, ".txd")){
				job.read(it.from, in);
				size_t slash = it.rel.find_last_of('/');
				std::string name = slash == std::string::npos ? it.rel : it.rel.substr(slash + 1);
				if(convertTxd(in.data(), in.size(), name, conv)){
					job.write(dst, conv);
					txdFiles++;
				}else{
					job.say("  %s: couldn't convert its textures, copied", it.rel.c_str());
					job.write(dst, in);
				}
				job.advance(it.size);
			}else if(opt.nativeModels && fs::endsWithNoCase(key, ".dff")){
				job.read(it.from, in);
				std::string err;
				if(modelconv::convertDff(in.data(), in.size(), conv, job.models, err)){
					job.write(dst, conv);
					dffFiles++;
				}else{
					job.modelFilesFailed++;
					if(job.modelFailures.size() < 8)
						job.modelFailures.push_back(it.rel + " (" + err + ")");
					job.write(dst, in);
				}
				job.advance(it.size);
			}else if(isAnim){
				job.read(it.from, in);
				job.write(dst, job.anim(it.rel, in, conv));
				job.advance(it.size);
			}else if(fs::endsWithNoCase(key, ".col")){
				job.read(it.from, in);
				std::string err;
				if(colconv::convert(in.data(), in.size(), conv, job.cols, err))
					job.write(dst, conv);
				else{
					if(!err.empty() && job.colFailures.size() < 8)
						job.colFailures.push_back(it.rel + " (" + err + ")");
					job.write(dst, in);
				}
				job.advance(it.size);
			}else{
				if(!fs::copy(it.from, dst, Job::onCopied, &job))
					job.fail("can't copy %s to %s (disk full?)", it.from.c_str(), dst.c_str());
				job.bytesWritten += it.size;
				job.filesCopied++;
			}
		}
		job.say("%d loose texture files and %d loose model files converted", txdFiles, dffFiles);
		if(skinFiles)
			job.say("%d player skin pictures made into PSP textures (player.bmp -> player.txd)", skinFiles);

		for(auto &a : archives){
			const Item &gi = items[a.first], &gd = items[a.second];
			std::string outImg = fs::join(job.work, gi.rel);
			size_t cut = outImg.find_last_of("/\\");
			if(cut != std::string::npos && !fs::makeDirs(outImg.substr(0, cut)))
				job.fail("can't create the folder for %s", outImg.c_str());
			std::string what = gi.rel;
			for(char &c : what)
				if(c == '/')
					c = '\\';
			convertImg(job, gi.from, gd.from, outImg, fs::join(job.work, gd.rel), what.c_str());
			job.advance(gd.size);
		}

		// the sound effects already 4-bit ADPCM (SFX.ADP) instead of SFX.RAW:
		// a quarter of the reading and no encoding on the PSP while loading
		// (with 16-bit sound, sfx_adpcm=0, the game decodes it while loading)
		bool madeAdp = false;
		std::string rawKey;
		{
			const Item *raw = nullptr, *sdt = nullptr;
			for(auto &kv : audio){
				std::string base = kv.first.substr(kv.first.find('/') + 1);
				if(base == "sfx.raw"){ raw = &kv.second; rawKey = kv.first; }
				if(base == "sfx.sdt") sdt = &kv.second;
			}
			if(raw && sdt){
				std::vector<uint8_t> rawData, sdtData, adp;
				job.read(raw->from, rawData);
				job.read(sdt->from, sdtData);
				sfxconv::Stats st;
				std::string err;
				std::string rel = raw->rel.substr(0, raw->rel.find_last_of('/') + 1) + "SFX.ADP";
				if(sfxconv::convert(sdtData, rawData, adp, st, err)){
					std::string dst = fs::join(job.work, rel);
					size_t cut = dst.find_last_of("/\\");
					if(cut != std::string::npos && !fs::makeDirs(dst.substr(0, cut)))
						job.fail("can't create the folder for %s", dst.c_str());
					job.write(dst, adp);
					madeAdp = true;
					job.advance(raw->size);
					job.say("sound effects: %s made, %d samples already 4-bit (%.1f MB from %.1f MB), instead of SFX.RAW",
						rel.c_str(), st.samples, st.adpBytes/1048576.0, st.rawBytes/1048576.0);
					// an SFX.RAW from converting before goes (the game would
					// read it for 16-bit sound instead)
					// (every folder named like the sound folder, in any case:
					// on a case-sensitive disk there can be more than one)
					std::string dirName = raw->rel.substr(0, raw->rel.find_last_of('/'));
					std::vector<fs::Entry> top, inner;
					fs::list(job.work, top);
					for(auto &d : top){
						if(!d.isDir || fs::lower(d.name) != fs::lower(dirName))
							continue;
						inner.clear();
						fs::list(fs::join(job.work, d.name), inner);
						for(auto &f : inner)
							if(!f.isDir && fs::lower(f.name) == "sfx.raw" &&
							   fs::removeFile(fs::join(fs::join(job.work, d.name), f.name)))
								job.say("sound effects: the old %s/%s in the output folder deleted", d.name.c_str(), f.name.c_str());
					}
				}else
					job.say("sound effects: no SFX.ADP (%s); the game encodes SFX.RAW while loading", err.c_str());
			}
		}
		for(auto &kv : audio){
			if(madeAdp && kv.first == rawKey)
				continue;	// (SFX.ADP instead)
			if(image){
				job.direct.push_back({ kv.second.rel, kv.second.from });
				job.advance(kv.second.size);
				job.filesCopied++;
				continue;
			}
			std::string dst = fs::join(job.work, kv.second.rel);
			size_t cut = dst.find_last_of("/\\");
			if(cut != std::string::npos && !fs::makeDirs(dst.substr(0, cut)))
				job.fail("can't create the folder for %s", dst.c_str());
			if(!fs::copy(kv.second.from, dst, Job::onCopied, &job))
				job.fail("can't copy %s (disk full?)", kv.second.from.c_str());
			job.bytesWritten += kv.second.size;
			job.filesCopied++;
		}
		if(opt.audio == AUDIO_NONE)
			job.say("sound: none (the game runs silent)");
		else
			job.say("sound: %d files copied%s", (int)audio.size() - (madeAdp ? 1 : 0), madeAdp ? " (and SFX.ADP made)" : "");

		job.say("textures: %d converted, %d failed", gNumConverted, gNumFailed);
		{
			const colconv::Stats &c = job.cols;
			job.say("collision: %d files made compact (%d models; %d kept as they were, too big for 16 bits), %.1f MB -> %.1f MB",
				c.files, c.models, c.kept, c.bytesIn/1048576.0, c.bytesOut/1048576.0);
			for(auto &f : job.colFailures)
				job.say("  couldn't read %s: copied as it was", f.c_str());
		}
		job.say("animations: %d files made delta streams, %d already were, %d copied as they were (the game encodes those while loading)",
			job.anims, job.animsKept, job.animsFailed);
		for(auto &f : job.animFailures)
			job.say("  %s", f.c_str());
		if(opt.nativeModels){
			const modelconv::Stats &m = job.models;
			job.say("models: %d of %d parts made ready for the PSP's GE, %d of them skinned (people) (%.1f MB -> %.1f MB); %d skinned and %d others left as they were",
				m.converted, m.geometries, m.skinnedConverted, m.geometryBytesIn/1048576.0, m.geometryBytesOut/1048576.0, m.skinned, m.otherKept);
			if(job.modelFilesFailed)
				job.say("  %d model files couldn't be read and were copied as they were:", job.modelFilesFailed);
			for(auto &f : job.modelFailures)
				job.say("    %s", f.c_str());
		}
		if(!image){
			job.say("%d other files copied, %.0f MB written", job.filesCopied, job.bytesWritten/1048576.0);
			listener.progress(1.0);
			job.say("Done. Copy the contents of %s and EBOOT.PBP into PSP/GAME/<a folder name>/ on the Memory Stick.", opt.dst.c_str());
			return true;
		}
		makeImage(job, pbp);
		return true;
	}catch(const Stop &){
		if(job.made){
			// (what was made of the image so far goes)
			fs::removeTree(job.work);
			if(opt.output != OUT_FOLDER)
				fs::removeFile(opt.dst);
		}
		return false;
	}catch(const std::bad_alloc &){
		listener.line("ERROR: out of memory");
		return false;
	}
}

}
