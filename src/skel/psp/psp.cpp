// Sony PSP platform layer for re3 (GTA III), from the reVC PSP port
// Based on the glfw skeleton: window/keyboard/mouse code removed,
// input comes from the PSP controller, rendering is librw's PSP (GE) backend.

#if defined PSP && defined RW_PSP

#include <pspkernel.h>
#include <pspctrl.h>
#include <psppower.h>
#include <psprtc.h>
#include <pspdisplay.h>
#include <pspfpu.h>
#include <pspintrman.h>

#include <errno.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>

#include "common.h"
#include "rwcore.h"
#include "skeleton.h"
#include "platform.h"
#include "crossplatform.h"

#include "main.h"
#include "FileMgr.h"
#include "Text.h"
#include "Pad.h"
#include "Timer.h"
#include "DMAudio.h"
#include "ControllerConfig.h"
#include "Frontend.h"
#include "Game.h"
#include "PCSave.h"
#include "MemoryCard.h"
#include "Sprite2d.h"
#include "AnimViewer.h"
#include "Font.h"
#include "MemoryMgr.h"

PSP_MODULE_INFO("re3", PSP_MODULE_USER, 1, 0);
PSP_MAIN_THREAD_ATTR(THREAD_ATTR_USER | THREAD_ATTR_VFPU);
#ifdef PSP_LITE
PSP_MAIN_THREAD_STACK_SIZE_KB(256);	// peak use is a few KB
#else
PSP_MAIN_THREAD_STACK_SIZE_KB(512);
#endif
// leave some memory outside the heap for thread stacks and the kernel
#ifdef PSP_LITE
PSP_HEAP_THRESHOLD_SIZE_KB(1024);
#else
PSP_HEAP_THRESHOLD_SIZE_KB(1536);
#endif

long _dwOperatingSystemVersion;

rw::EngineOpenParams openParams;

static RwBool ForegroundApp = TRUE;
static RwBool RwInitialised = FALSE;
static psGlobalType PsGlobal;

size_t _dwMemAvailPhys;
RwUInt32 gGameState;

static volatile bool exitRequested;

// Log file on the memory stick (re3_log.txt), only while testing
#define LOG_FILE "re3_log.txt"
static SceUID logFd = -1;
static SceUID pspLogSemaId = -1;
static char *pspLogBufPtr;
static int *pspLogLenPtr;
static int pspLogBufSize;
static void pspLogLocked(const char *str, char *logBuf, int logSize, int &logLen);

// the log is only written while testing (an autostart.txt next to the EBOOT)
static bool
pspLogOn(void)
{
	static int on = -1;
	if(on < 0){
		struct stat st;
		on = stat("autostart.txt", &st) == 0;
	}
	return on;
}

void
pspLog(const char *str)
{
	if(!pspLogOn())
		return;
	// buffered: every write to the Memory Stick blocks the game (and the
	// model streaming, which reads from the same stick) for a while.
	// Flushed every 15 frames, when the buffer fills and on errors/exit.
	static char logBuf[16384];
	static int logLen;
	static SceUID logSema = -1;	// audio threads log too
	if(logSema < 0)
		logSema = sceKernelCreateSema("log", 0, 1, 1, nil);	// first call is from main() before any thread
	pspLogSemaId = logSema;
	pspLogBufPtr = logBuf;
	pspLogLenPtr = &logLen;
	pspLogBufSize = sizeof(logBuf);
	sceKernelWaitSema(logSema, 1, nil);
	pspLogLocked(str, logBuf, sizeof(logBuf), logLen);
	sceKernelSignalSema(logSema, 1);
}

static void
pspLogLocked(const char *str, char *logBuf, int logSize, int &logLen)
{
	if(str == nil){
		if(logLen > 0){
			if(logFd < 0)
				logFd = sceIoOpen(LOG_FILE, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_TRUNC, 0777);
			if(logFd >= 0)
				sceIoWrite(logFd, logBuf, logLen);
			logLen = 0;
		}
		return;
	}
	int n = strlen(str);
	if(logLen + n > logSize)
		pspLogLocked(nil, logBuf, logSize, logLen);
	if(n > logSize){
		if(logFd < 0)
			logFd = sceIoOpen(LOG_FILE, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_TRUNC, 0777);
		if(logFd >= 0)
			sceIoWrite(logFd, str, n);
		return;
	}
	memcpy(logBuf + logLen, str, n);
	logLen += n;
}

void
pspLogFlush(void)
{
	pspLog(nil);
}


// for the freeze watchdog: the main thread may be stuck holding the log's
// lock (or the allocator's), so never wait for it for long
static void
pspLogTryFlush(void)
{
	if(pspLogSemaId < 0 || pspLogBufPtr == nil)
		return;
	SceUInt timeout = 200000;
	if(sceKernelWaitSema(pspLogSemaId, 1, &timeout) < 0)
		return;
	pspLogLocked(nil, pspLogBufPtr, pspLogBufSize, *pspLogLenPtr);
	sceKernelSignalSema(pspLogSemaId, 1);
}
static void
pspLogWriteNow(const char *str)
{
	if(!pspLogOn())
		return;
	if(logFd < 0)
		logFd = sceIoOpen(LOG_FILE, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_APPEND, 0777);
	if(logFd >= 0)
		sceIoWrite(logFd, str, strlen(str));
}

static int pspHeapLimitKB;
static int pspVectorUnit = 1;
static int autoLoadSlot;
int pspAudioLog;	// testing aid: autostart.txt "audiolog"
static int pspTestCpuMhz;	// testing aid: autostart.txt "load N"	// testing aid: vector_unit=0 in psp_settings.txt
// Performance settings, see psptune.h
#include "psptune.h"
#define SETTINGS_FILE "psp_settings.txt"
#if defined(PSP_LITE)
// PSP-1000 (32 MB): very short draw distance, few people and cars, no music
static const PspTune pspTuneDefaults = {
	120.0f,	// drawDistance
	0.45f,	// lodScale
	0.25f,	// pedDensity
	0.25f,	// carDensity
	0,	// shadows
	0,	// particles
	0,	// detailWater
	1,	// vsync
	1,	// showFps
	0,	// carReflections
	0.0f,	// groundFix: the split polygons cost memory the PSP-1000 doesn't have
	1,	// audio
	0,	// music
	512,	// sfxCacheKB
	1.25f,	// nearClip
	6,	// roadDepthBias
	3,	// decalDepthBias
	16000,	// audioRate
	1,	// autoQuality
	90.0f,	// minDrawDistance
	30,	// fpsTarget
	1,	// halfRateHud
	1,	// fpsCounter
	2,	// colourFilter
	1,	// motionBlur
};
#else
static const PspTune pspTuneDefaults = {
	450.0f,	// drawDistance (the furthest; auto quality decides)
	0.6f,	// lodScale
	1.0f,	// pedDensity (a busy city like VCS: auto quality takes detail
	0.9f,	// carDensity  and distance away before people and cars)
	1,	// shadows
	0,	// particles
	0,	// detailWater
	1,	// vsync
	1,	// showFps
	0,	// carReflections
	0.0f,	// groundFix: not needed, the CPU clipping fixes the holes
	1,	// audio
	1,	// music
	3072,	// sfxCacheKB
	1.25f,	// nearClip
	6,	// roadDepthBias
	3,	// decalDepthBias
	16000,	// audioRate
	1,	// autoQuality
	400.0f,	// minDrawDistance (auto quality never pulls the far distance in closer)
	30,	// fpsTarget
	1,	// halfRateHud
	1,	// fpsCounter
	2,	// colourFilter
	1,	// motionBlur
};
#endif
PspTune pspTune = pspTuneDefaults;
float gPspDefaultNear = 1.25f;
float pspDynDrawDistance = 200.0f;
float pspDynLodScale = 0.6f;
float pspDynDensity = 1.0f;
float pspPedsWanted;	// what the population wants around the player (log)
float pspDynDetail = 1.0f;
int pspFpsShown;

// streamed models get what's left after audio
static int pspHeapTotalKB;
int
pspStreamingBudget(void)
{
#ifdef PSP_LITE
	// what's left after the fixed game data (about 7.2 MB in game), the free
	// memory the memory guard keeps, its reserve and the sound effects cache
	int budget = (pspHeapTotalKB - 7200 - 1536 - 512) * 1024;
	if(pspTune.audio)
		budget -= pspTune.sfxCacheKB * 1024;
#else
	int budget = PSP_STREAMING_MEMORY;
	if(pspTune.audio)
		budget -= (pspTune.sfxCacheKB + 1536) * 1024;
	// the split ground polygons live outside the streaming budget
	if(pspTune.groundFix > 0.0f)
		budget -= 2*1024*1024;
#endif
#ifdef PSP_LITE
	if(budget < 4*1024*1024)
		budget = 4*1024*1024;
#else
	if(budget < 12*1024*1024)
		budget = 12*1024*1024;
#endif
	return budget;
}

static const char *tuneHelp =
	"# GTA III PSP performance settings. Delete this file to get the defaults back.\n"
	"# Lower values = faster. Restart the game after editing.\n"
	"# draw_distance: the furthest the world is drawn, in metres (100 - 800). With\n"
	"#   auto_quality=1 the game goes out to it whenever the frame time allows (25%\n"
	"#   further in vehicles) and comes back in when it doesn't\n"
	"# lod_scale: model detail distance (0.4 - 1.2)\n"
	"# ped_density / car_density: amount of people / traffic (0.0 - 2.0, 1.0 = like the PC game)\n"
	"# shadows: 0 off, 1 player and cars, 2 all\n"
	"# particles: 0 reduced, 1 full\n"
	"# detail_water: 0 simple water, 1 wavy water near the camera\n"
	"# show_fps: 1 writes fps and timings to the log (while testing)\n"
	"# car_reflections: 1 shiny environment reflections on cars, 0 off\n"
	"# ground_fix: 0 (best). The holes in the ground are fixed by clipping on the CPU;\n"
	"#   a size in metres also splits big ground polygons (costs memory, not needed)\n"
	"# audio: 1 sound on, 0 off (needs the AUDIO folder of the game)\n"
	"# music: 1 radio, cutscene and mission speech, 0 sound effects only\n"
	"# sfx_cache_kb: memory for sound effects (1024 - 8192)\n"
	"# near_clip: camera near plane in metres (0.9 - 2.0), higher = less flickering\n"
	"#   of distant roads and buildings, but walls close to the camera get cut\n"
	"# road_bias / decal_bias: pull roads and ground decals (markings, shadows) in front of\n"
	"#   the ground below them so they don't flicker in the distance (0 = off, 0 - 32)\n"
	"# audio_rate: sound output rate: 11025, 16000 (default, like LCS/VCS), 22050 or 44100\n"
	"#   lower = less CPU for the sound mixer\n"
	"# auto_quality: 1 = measures how long each frame takes to build and keeps 30 fps:\n"
	"#   too slow = less model detail first, then a shorter distance (never under\n"
	"#   min_draw_distance); people and cars stay; time to spare = the other way round; 0 = fixed\n"
	"# fps_target: 30 or 20 (steady 20 with more draw distance when 30 can't be held)\n"
	"# min_draw_distance: the shortest far distance auto_quality goes down to\n"
	"# fast_hud: 1 = the HUD is redrawn every other frame (saves 2-3 ms per frame), 0 = every frame\n"
	"# colour_filter: the time-of-day colour grading: 2 = LCS-like (PS2 brightness,\n"
	"#   default), 3 = exactly the PS2 version's filter (stronger tint), 1 = PC, 0 = off\n"
	"# motion_blur: 1 = trails when driving fast, like LCS (default), 2 = stronger, 0 = off\n";

unsigned int
pspTimeUs(void)
{
	return sceKernelGetSystemTimeLow();
}

void
pspLoadTune(void)
{
	const char *readName = SETTINGS_FILE;
	bool oldName = false;
	FILE *f = fopen(readName, "r");
	int found = 0;	// number of known keys in the file
	int version = 0;
	if(f){
		char line[128], key[64];
		float val;
		while(fgets(line, sizeof(line), f)){
			if(line[0] == '#' || sscanf(line, " %63[^= ] = %f", key, &val) != 2)
				continue;
			found++;
			if(strcmp(key, "draw_distance") == 0) pspTune.drawDistance = Clamp(val, 50.0f, 2000.0f);
			else if(strcmp(key, "lod_scale") == 0) pspTune.lodScale = Clamp(val, 0.2f, 2.0f);
			else if(strcmp(key, "ped_density") == 0) pspTune.pedDensity = Clamp(val, 0.0f, 2.0f);
			else if(strcmp(key, "car_density") == 0) pspTune.carDensity = Clamp(val, 0.0f, 2.0f);
			else if(strcmp(key, "shadows") == 0) pspTune.shadows = (int)val;
			else if(strcmp(key, "particles") == 0) pspTune.particles = (int)val;
			else if(strcmp(key, "detail_water") == 0) pspTune.detailWater = (int)val;
			else if(strcmp(key, "show_fps") == 0) pspTune.showFps = (int)val;
			else if(strcmp(key, "heap_limit_kb") == 0){ pspHeapLimitKB = (int)val; found--; }	// testing aid
			else if(strcmp(key, "vector_unit") == 0){ pspVectorUnit = (int)val; found--; }	// testing aid
			else if(strcmp(key, "cpu_mhz") == 0){ pspTestCpuMhz = (int)val; found--; }	// testing aid (slower PSP)
			else if(strcmp(key, "cpu_clip") == 0){ rw::psp::clipEnabled = (int)val; found--; }	// testing aid
			else if(strcmp(key, "bake") == 0){ rw::psp::bakeEnabled = (int)val; found--; }	// testing aid: recorded building commands
			else if(strcmp(key, "car_reflections") == 0) pspTune.carReflections = (int)val;
			else if(strcmp(key, "audio") == 0) pspTune.audio = (int)val;
			else if(strcmp(key, "near_clip") == 0) pspTune.nearClip = Clamp(val, 0.5f, 3.0f);
			else if(strcmp(key, "music") == 0) pspTune.music = (int)val;
			else if(strcmp(key, "sfx_cache_kb") == 0) pspTune.sfxCacheKB = Clamp((int)val, 512, 16384);
			else if(strcmp(key, "ground_fix") == 0) pspTune.groundFix = val <= 0.0f ? 0.0f : Clamp(val, 1.0f, 50.0f);
			else if(strcmp(key, "road_bias") == 0) pspTune.roadDepthBias = Clamp((int)val, 0, 32);
			else if(strcmp(key, "decal_bias") == 0) pspTune.decalDepthBias = Clamp((int)val, 0, 32);
			else if(strcmp(key, "audio_rate") == 0){
				int r = (int)val;
				pspTune.audioRate = r >= 44100 ? 44100 : r >= 22050 ? 22050 : r >= 16000 ? 16000 : 11025;
			}
			else if(strcmp(key, "auto_quality") == 0) pspTune.autoQuality = (int)val;
			else if(strcmp(key, "fps_target") == 0) pspTune.fpsTarget = (int)val == 20 ? 20 : 30;
			else if(strcmp(key, "min_draw_distance") == 0) pspTune.minDrawDistance = Clamp(val, 50.0f, 2000.0f);
			else if(strcmp(key, "settings_version") == 0) version = (int)val;
			else if(strcmp(key, "fast_hud") == 0) pspTune.halfRateHud = (int)val;
			else if(strcmp(key, "fps_counter") == 0){ found--; }	// (gone: the counter was removed)
			else if(strcmp(key, "colour_filter") == 0) pspTune.colourFilter = Clamp((int)val, 0, 3);
			else if(strcmp(key, "motion_blur") == 0) pspTune.motionBlur = Clamp((int)val, 0, 2);
			else found--;
		}
		fclose(f);
	}
	// version 2: min_draw_distance is now the lowest far distance (the low
	// detail skyline) instead of the detail distance, the old value would
	// bring back the blank world in the distance
	if(f && version < 2){
		pspTune.minDrawDistance = pspTuneDefaults.minDrawDistance;
	}
	// version 3: 16000 Hz sound by default (less CPU, LCS/VCS-like)
	if(f && version < 3 && pspTune.audioRate == 22050)
		pspTune.audioRate = pspTuneDefaults.audioRate;
	// version 4: draw_distance is the furthest auto quality may go (it now
	// measures the real frame time and has room to spare at 200 m): old
	// files get the new, longer distances and at least the default detail
	if(f && version < 4){
		pspTune.drawDistance = Max(pspTune.drawDistance, pspTuneDefaults.drawDistance);
		pspTune.minDrawDistance = Max(pspTune.minDrawDistance, pspTuneDefaults.minDrawDistance);
		pspTune.lodScale = Max(pspTune.lodScale, pspTuneDefaults.lodScale);
		pspTune.autoQuality = 1;
	}
	// version 7: the holes in the ground are fixed by clipping on the CPU, the
	// split ground (which cost a lot of memory) isn't needed any more; a busy
	// city: more people and cars, auto quality lowers detail and distance first
	if(f && version < 7){
		pspTune.groundFix = 0.0f;
		pspTune.pedDensity = Max(pspTune.pedDensity, pspTuneDefaults.pedDensity);
		pspTune.carDensity = Max(pspTune.carDensity, pspTuneDefaults.carDensity);
		pspTune.minDrawDistance = Min(pspTune.minDrawDistance, pspTuneDefaults.minDrawDistance);
	}
#if !defined(PSP_LITE)
	// version 8: faster drawing (recorded building commands): auto quality
	// keeps the far distance at 400 m or more and never thins out people and cars
	if(f && version < 8)
		pspTune.minDrawDistance = Max(pspTune.minDrawDistance, pspTuneDefaults.minDrawDistance);
#endif
#define SETTINGS_VERSION 8
	bool limited = false;
#ifdef PSP_LITE
	// The PSP-1000 has 14 MB for the game: a settings file from the PSP-2000/3000
	// version (longer distance, more people, ground fix, music) runs it out of
	// memory in the first cutscene. Keep everything within what fits.
	#define LITE_MAX(field, max) if(pspTune.field > (max)){ pspTune.field = (max); limited = true; }
	LITE_MAX(drawDistance, 150.0f);
	LITE_MAX(minDrawDistance, 100.0f);
	LITE_MAX(lodScale, 0.5f);
	LITE_MAX(pedDensity, 0.35f);
	LITE_MAX(carDensity, 0.35f);
	LITE_MAX(groundFix, 0.0f);
	LITE_MAX(sfxCacheKB, 768);
	LITE_MAX(music, 0);
	LITE_MAX(shadows, 1);
	LITE_MAX(particles, 0);
	LITE_MAX(detailWater, 0);
	#undef LITE_MAX
	if(limited)
		pspLog("settings: limited to what fits in the PSP-1000's memory\n");
#endif
	// new file, or settings added by a newer version missing: (re)write it
	// with the current values so every setting is listed
	if(found < 24 || version < SETTINGS_VERSION || limited || oldName){	// (limited: the file shows what's used)
		f = fopen(SETTINGS_FILE, "w");
		if(f){
			fputs(tuneHelp, f);
			fprintf(f, "draw_distance=%d\nlod_scale=%.2f\nped_density=%.2f\ncar_density=%.2f\n"
				"shadows=%d\nparticles=%d\ndetail_water=%d\nshow_fps=%d\ncar_reflections=%d\nground_fix=%.1f\n"
				"audio=%d\nmusic=%d\nsfx_cache_kb=%d\nnear_clip=%.2f\nroad_bias=%d\ndecal_bias=%d\naudio_rate=%d\n"
				"auto_quality=%d\nmin_draw_distance=%d\nfps_target=%d\nfast_hud=%d\ncolour_filter=%d\nmotion_blur=%d\nsettings_version=%d\n",
				(int)pspTune.drawDistance, pspTune.lodScale, pspTune.pedDensity, pspTune.carDensity,
				pspTune.shadows, pspTune.particles, pspTune.detailWater, pspTune.showFps,
				pspTune.carReflections, pspTune.groundFix,
				pspTune.audio, pspTune.music, pspTune.sfxCacheKB, pspTune.nearClip,
				pspTune.roadDepthBias, pspTune.decalDepthBias, pspTune.audioRate,
				pspTune.autoQuality, (int)pspTune.minDrawDistance, pspTune.fpsTarget, pspTune.halfRateHud,
				pspTune.colourFilter, pspTune.motionBlur, SETTINGS_VERSION);
			if(pspHeapLimitKB)
				fprintf(f, "heap_limit_kb=%d\n", pspHeapLimitKB);
			if(!pspVectorUnit)
				fprintf(f, "vector_unit=0\n");
			fclose(f);
		}
	}
	char b[256];
	snprintf(b, sizeof(b), "settings: draw_distance %d lod_scale %.2f peds %.2f cars %.2f shadows %d particles %d water %d reflections %d ground_fix %.1f audio %d music %d near %.2f bias %d/%d\n",
		(int)pspTune.drawDistance, pspTune.lodScale, pspTune.pedDensity, pspTune.carDensity,
		pspTune.shadows, pspTune.particles, pspTune.detailWater, pspTune.carReflections, pspTune.groundFix,
		pspTune.audio, pspTune.music, pspTune.nearClip, pspTune.roadDepthBias, pspTune.decalDepthBias);
	pspLog(b);
	extern int pspApplyHeapLimit(int);
	pspApplyHeapLimit(pspHeapLimitKB);
	gPspDefaultNear = pspTune.nearClip;
	rw::psp::envMapEnabled = pspTune.carReflections;
	if(pspVectorUnit){
		int bad = rw::matrixVfpuSelfTest();
		char b2[96];
		snprintf(b2, sizeof(b2), "matrix multiply: %s\n", bad == 0 ? "vector unit" : "FPU (vector unit test failed)");
		pspLog(b2);
	}else
		pspLog("matrix multiply: FPU (vector_unit=0)\n");
	rw::psp::tessMaxEdge = pspTune.groundFix;
	rw::psp::decalDepthBias = pspTune.decalDepthBias;
	if(pspTestCpuMhz >= 20 && pspTestCpuMhz < 333){
		scePowerSetClockFrequency(pspTestCpuMhz, pspTestCpuMhz, pspTestCpuMhz/2);
		char b3[64];
		snprintf(b3, sizeof(b3), "testing: CPU at %d MHz\n", pspTestCpuMhz);
		pspLog(b3);
	}
	if(pspTune.minDrawDistance > pspTune.drawDistance)
		pspTune.minDrawDistance = pspTune.drawDistance;
	// start half way, auto quality takes it from there
	pspDynDrawDistance = pspTune.autoQuality ? (pspTune.drawDistance + pspTune.minDrawDistance)*0.5f : pspTune.drawDistance;
	pspDynLodScale = pspTune.lodScale;
}

// Stack watermark: how much of the main thread stack was ever used
static uint8 *stackLow, *stackTop;
static void
initStackWatermark(void)
{
	SceKernelThreadInfo info;
	memset(&info, 0, sizeof(info));
	info.size = sizeof(info);
	if(sceKernelReferThreadStatus(sceKernelGetThreadId(), &info) < 0)
		return;
	uint8 *sp;
	asm volatile("move %0, $sp" : "=r"(sp));
	stackLow = (uint8*)info.stack + 256;
	stackTop = (uint8*)info.stack + info.stackSize;
	uint8 *end = sp - 1024;
	char b[160];
	snprintf(b, sizeof(b), "stack info: base %p size %d sp %p\n", info.stack, info.stackSize, sp);
	pspLog(b);
	if(end > stackLow)
		memset(stackLow, 0xCD, end - stackLow);
}
int
pspStackUsedKB(void)
{
	if(stackLow == nil)
		return -1;
	// scanning 512 KB costs about 2% CPU: only every 30th time (30 s)
	static int calls, last = -1;
	if(last >= 0 && (++calls % 30) != 0)
		return last;
	const uint32 *p = (const uint32*)(((uintptr)stackLow + 3) & ~3);
	while((const uint8*)p < stackTop && *p == 0xCDCDCDCD)
		p++;
	last = (stackTop - (const uint8*)p)/1024;
	return last;
}

/*
 *****************************************************************************
 */
static int
exitCallback(int arg1, int arg2, void *common)
{
	exitRequested = true;
	RsGlobal.quit = TRUE;
	pspLogFlush();
	sceKernelExitGame();
	return 0;
}

static int
callbackThread(SceSize args, void *argp)
{
	pspFpuSetEnable(0);
	int cbid = sceKernelCreateCallback("Exit Callback", exitCallback, nil);
	sceKernelRegisterExitCallback(cbid);
	sceKernelSleepThreadCB();
	return 0;
}

static void
setupCallbacks(void)
{
	int thid = sceKernelCreateThread("update_thread", callbackThread, 0x11, 0xFA0, 0, 0);
	if(thid >= 0)
		sceKernelStartThread(thid, 0, 0);
}

/*
 *****************************************************************************
 */
void _psCreateFolder(const char *path)
{
	struct stat info;
	if(stat(path, &info) != 0)
		mkdir(path, 0777);
}

const char *_psGetUserFilesFolder()
{
	static char szUserFiles[256];
	strcpy(szUserFiles, "userfiles");
	_psCreateFolder(szUserFiles);
	return szUserFiles;
}

RwBool
psCameraBeginUpdate(RwCamera *camera)
{
	if(!RwCameraBeginUpdate(Scene.camera)){
		ForegroundApp = FALSE;
		RsEventHandler(rsACTIVATE, (void *)FALSE);
		return FALSE;
	}
	return TRUE;
}

#include <malloc.h>
#include "Streaming.h"
#include "WeaponInfo.h"
#include "Wanted.h"
#include "CutsceneMgr.h"
#include "World.h"
#include "Camera.h"
#include "PlayerPed.h"
#include "Vehicle.h"
#include "Clock.h"
#include "CutsceneObject.h"
#include "RpAnimBlend.h"
#include "AnimBlendClumpData.h"
#include "Script.h"
#include "Remote.h"
#include "Radar.h"
#include "Weather.h"
#include "Pools.h"
#include "Renderer.h"
#include "ModelInfo.h"
#include "GenericGameStorage.h"
#include "Population.h"
#include "Skidmarks.h"
#include "Particle.h"
#include "CarCtrl.h"
#include "Hud.h"
#include "Restart.h"
#include "Stats.h"

//
// Memory guard. All mallocs go through these wrappers (linker --wrap).
// A 1 MB emergency reserve is released when an allocation fails, and at the
// end of every frame the game unloads least used models when free memory gets
// low, so big one-off loads (cutscenes) don't run the heap dry.
//
extern "C" {
void *__real_malloc(size_t size);
void *__real_calloc(size_t n, size_t size);
void *__real_realloc(void *p, size_t size);
void *__real_memalign(size_t align, size_t size);
}

static void *emergencyReserve;
static volatile int memFailures;
static int batches;	// model batches unloaded for failed allocations this frame
#ifdef PSP_LITE
#define RESERVE_SIZE (512*1024)
#define MIN_FREE_KB (1536)

#else
#define RESERVE_SIZE (1024*1024)
#define MIN_FREE_KB (3*1024)
#endif

static void
memLog(const char *what, size_t size)
{
	char b[96];
	snprintf(b, sizeof(b), "%s: allocation of %u bytes failed\n", what, (unsigned)size);
	pspLog(b);
	pspLogFlush();
}

// called when an allocation failed; returns whether it's worth retrying
static SceUID pspMainThread = -1;
static bool
memFailed(size_t size, int attempt)
{
	// another thread: the main thread may just be holding a big block for a
	// moment (pspLargestFreeKB), wait a little before touching the reserve
	if(pspMainThread >= 0 && sceKernelGetThreadId() != pspMainThread && attempt < 4){
		sceKernelDelayThread(2000);
		return true;
	}
	// memory waiting for the GE to finish a frame: get it back first
	if(pspMainThread >= 0 && sceKernelGetThreadId() == pspMainThread && rw::psp::geFlushFreesNow())
		return true;
	memFailures++;
	// Free memory counts every little gap, so "6 MB free" can still fail a
	// 120 KB block (the yacht cutscene in The Party crashed that way). Unload
	// unused models, a batch at a time, and try again: on the main thread
	// only, the streaming lists belong to it.
	static bool inRelease;
	if(pspMainThread >= 0 && sceKernelGetThreadId() == pspMainThread && !inRelease && batches < 12){
		inRelease = true;
		int n = 0;
		while(n < 24 && CStreaming::RemoveLeastUsedModel())
			n++;
		inRelease = false;
		if(n > 0){
			batches++;
			char b[96];
			snprintf(b, sizeof(b), "memory: %u bytes failed, unloaded %d models, trying again\n", (unsigned)size, n);
			pspLog(b);
			return true;
		}
	}
	batches = 0;
	if(emergencyReserve){
		free(emergencyReserve);
		emergencyReserve = nil;
		memLog("LOW MEMORY, using reserve", size);
		return true;
	}
	memLog("OUT OF MEMORY", size);
	return false;
}

volatile int pspAllocDepth;	// > 0: some thread is inside the allocator (freeze watchdog)
extern "C" void*
__wrap_malloc(size_t size)
{
	pspAllocDepth++;
	void *p = __real_malloc(size);
	pspAllocDepth--;
	for(int k = 0; p == nil && size && k < 16 && memFailed(size, k); k++)
		p = __real_malloc(size);
	return p;
}

extern "C" void*
__wrap_calloc(size_t n, size_t size)
{
	void *p = __real_calloc(n, size);
	for(int k = 0; p == nil && n*size && k < 16 && memFailed(n*size, k); k++)
		p = __real_calloc(n, size);
	return p;
}

extern "C" void*
__wrap_realloc(void *ptr, size_t size)
{
	void *p = __real_realloc(ptr, size);
	for(int k = 0; p == nil && size && k < 16 && memFailed(size, k); k++)
		p = __real_realloc(ptr, size);
	return p;
}

extern "C" void*
__wrap_memalign(size_t align, size_t size)
{
	void *p = __real_memalign(align, size);
	for(int k = 0; p == nil && size && k < 16 && memFailed(size, k); k++)
		p = __real_memalign(align, size);
	return p;
}

int
pspApplyHeapLimit(int kb)
{
	if(kb > 0 && (pspHeapTotalKB == 0 || kb < pspHeapTotalKB))
		pspHeapTotalKB = kb;
	return pspHeapTotalKB;
}

void
pspMemMark(const char *what)
{
	static int last;
	struct mallinfo mi = mallinfo();
	int kb = (int)(mi.uordblks/1024);
	char b[128];
	snprintf(b, sizeof(b), "memmark %-20s heap %5d KB (+%d), streaming %d KB\n", what, kb, kb - last,
		(int)(CStreaming::ms_memoryUsed/1024));
	pspLog(b);
	last = kb;
}

int
pspFreeHeapKB(void)
{
	struct mallinfo mi = mallinfo();
	return pspHeapTotalKB - (int)(mi.uordblks/1024);
}


// Freeze watchdog: when no frame has been finished for 3 seconds (the sound
// keeps playing, the picture stands still), say in the log where the game
// is stuck and write the log out at once; a GE that has been busy for
// seconds is cancelled so the game can go on.
volatile int pspLastLap = -1;
volatile uint32 pspFramesDone;
static int
watchdogMain(SceSize, void*)
{
	uint32 lastFrames = 0, stuckSince = 0, lastReport = 0;
	for(;;){
		sceKernelDelayThread(500000);
		uint32 now = sceKernelGetSystemTimeLow();
		if(pspFramesDone != lastFrames || gGameState < GS_INIT_FRONTEND){
			lastFrames = pspFramesDone;
			stuckSince = now;
			lastReport = 0;
			continue;
		}
		uint32 stuck = now - stuckSince;
		if(stuck < 3000000 || (lastReport && now - lastReport < 10000000))
			continue;
		lastReport = now;
		SceKernelThreadInfo ti;
		memset(&ti, 0, sizeof(ti));
		ti.size = sizeof(ti);
		sceKernelReferThreadStatus(pspMainThread, &ti);
		uint32 ge = rw::psp::geSyncStart;
		// (nothing here may wait for a lock the main thread could hold:
		// no malloc/mallinfo, no log lock for more than a moment)
		pspLogTryFlush();
		char b[300];
		snprintf(b, sizeof(b), "FREEZE: no frame for %u s (game state %d), last part %d, main thread status %x wait type %x id %x, "
			"waiting for the GE %u ms, inside the allocator %d, models requested %d, allocation failures %d\n",
			(unsigned)(stuck/1000000), (int)gGameState, pspLastLap, ti.status, ti.waitType, (unsigned)ti.waitId,
			ge ? (unsigned)((now - ge)/1000) : 0, (int)pspAllocDepth, (int)CStreaming::ms_numModelsRequested, (int)memFailures);
		pspLogWriteNow(b);
		if(ge && now - ge > 4000000){
			pspLogWriteNow("FREEZE: the GE hangs, cancelling its display list\n");
			rw::psp::geRecover();
		}
	}
	return 0;
}

volatile const char *pspStep = "";
volatile int pspRemovingModel = -1;	// the model being removed (3DS freeze report)

// The crash catcher (crashprx/): a kernel module that writes the registers
// and the stack to re3_crash.txt when the game crashes (the PSP just froze
// before, nothing in the log said where). Written next to EBOOT.PBP and
// loaded at start; on a PSP that doesn't allow it the game runs without.
#include "re3crash_prx.h"
// where a crashed thread is sent (it can't go back to what crashed); the
// crash catcher's own thread writes the report meanwhile
static void __attribute__((noinline))
pspCrashPark(void)
{
	for(;;)
		__asm__ volatile("nop");
}

static void
startCrashCatcher(void)
{
	char cwd[160], path[200], crash[200];
	if(getcwd(cwd, sizeof(cwd)) == nil)
		return;
	snprintf(path, sizeof(path), "%s/re3crash.prx", cwd);
	snprintf(crash, sizeof(crash), "%s/re3_crash.txt", cwd);
	{
		// (written every time: an older version of it may be there)
		SceUID fd = sceIoOpen(path, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_TRUNC, 0777);
		if(fd >= 0){
			sceIoWrite(fd, pspCrashPrx, sizeof(pspCrashPrx));
			sceIoClose(fd);
		}
	}
	SceUID mod = sceKernelLoadModule(path, 0, nil);
	int r = mod, status = -1;
	if(mod >= 0){
		// the report's path, then the parking loop's address
		char args[208];
		int len = strlen(crash) + 1;
		memcpy(args, crash, len);
		uint32 park = (uint32)(uintptr)pspCrashPark;
		memcpy(args + len, &park, 4);
		r = sceKernelStartModule(mod, len + 4, args, &status, nil);
	}
	char b[256];
	snprintf(b, sizeof(b), "crash catcher: %s (module %x, handler %x)\n", r >= 0 && status >= 0 ? "on" : "not working on this PSP", (unsigned)r, (unsigned)status);
	pspLog(b);
}

static void
startWatchdog(void)
{
	SceUID th = sceKernelCreateThread("watchdog", watchdogMain, 0x12, 0x2000, PSP_THREAD_ATTR_USER, NULL);
	if(th >= 0)
		sceKernelStartThread(th, 0, NULL);
}

// unload least used models until at least minKB are free
void
pspEnsureFreeMemory(int minKB)
{
	if(pspHeapTotalKB == 0)
		return;
	int n = 0;
	while(pspFreeHeapKB() < minKB && n++ < 400)
		if(!CStreaming::RemoveLeastUsedModel())
			break;
	if(n > 0){
		char b[96];
		snprintf(b, sizeof(b), "memory: unloaded %d models, %d KB free\n", n, pspFreeHeapKB());
		pspLog(b);
	}
}

// size of the biggest block malloc can hand out now (up to capKB): "free
// memory" counts every little gap between models, a cutscene needs big blocks
int
pspLargestFreeKB(int capKB)
{
	int lo = 0, hi = capKB;
	while(lo < hi){
		int mid = (lo + hi + 1)/2;
		void *p = __real_malloc(mid*1024);
		if(p){
			free(p);
			lo = mid;
		}else
			hi = mid - 1;
	}
	return lo;
}

// Before a cutscene: the models of the streets around the player are in use
// (their buildings have RwObjects), so unloading "unused" models can't free
// enough and what it frees is scattered in small gaps; the cutscene's
// animations and characters then fail to load and the game hangs on a black
// screen (Kaufman Cabs on a real PSP: 6.7 MB free, a 50 KB block failed).
// The screen is black anyway: let go of the buildings' RwObjects, unload what
// isn't used any more, and the free memory joins up into big blocks again.
// The streets stream back in during the cutscene.
//
// Saves are written to the PSP's Saved Data Utility in the background
// (pspsavedata.cpp); this tells the player when it's done.
extern int pspSavedataPump(void);
void
pspSavedataTick(void)
{
	pspSavedataPump();
}

int pspCutsceneForceFree;	// testing aid: "cutscene NAME force"
void
pspMakeRoomForCutscene(int needKB)
{
	if(pspHeapTotalKB == 0)
		return;
	pspEnsureFreeMemory(needKB);
	int largest = pspLargestFreeKB(8192);
	int freeKB = pspFreeHeapKB();
	char b[160];
	if(freeKB < needKB || largest < 4096 || pspCutsceneForceFree){
		int x, y;
		for(x = 0; x < NUMSECTORS_X; x++)
			for(y = 0; y < NUMSECTORS_Y; y++){
				CSector *sect = CWorld::GetSector(x, y);
				CStreaming::DeleteRwObjectsInSectorList(sect->m_lists[ENTITYLIST_BUILDINGS]);
				CStreaming::DeleteRwObjectsInSectorList(sect->m_lists[ENTITYLIST_BUILDINGS_OVERLAP]);
				CStreaming::DeleteRwObjectsInSectorList(sect->m_lists[ENTITYLIST_DUMMIES]);
				CStreaming::DeleteRwObjectsInSectorList(sect->m_lists[ENTITYLIST_DUMMIES_OVERLAP]);
			}
		pspEnsureFreeMemory(needKB + 6*1024);
		snprintf(b, sizeof(b), "memory for the cutscene: %d KB free, largest block %d KB; the streets let go: %d KB free, largest block %d KB\n",
			freeKB, largest, pspFreeHeapKB(), pspLargestFreeKB(8192));
	}else
		snprintf(b, sizeof(b), "memory for the cutscene: %d KB free, largest block %d KB\n", freeKB, largest);
	pspLog(b);
	pspLogFlush();
}

static void
memoryMaintenance(void)
{
	static int frame;
	static int lastFailures;
	static int calmFrames;
	static int fullBudget;
	if(fullBudget == 0)
		fullBudget = pspStreamingBudget();
	batches = 0;
	if(memFailures != lastFailures){
		// we ran dry: stream less for a while
		lastFailures = memFailures;
		calmFrames = 0;
		if(CStreaming::ms_memoryAvailable > 12*1024*1024)
			CStreaming::ms_memoryAvailable -= 2*1024*1024;
		char b[96];
		snprintf(b, sizeof(b), "memory: streaming budget lowered to %d KB\n", (int)(CStreaming::ms_memoryAvailable/1024));
		pspLog(b);
		pspEnsureFreeMemory(MIN_FREE_KB + RESERVE_SIZE/1024);
	}else{
		if((++frame % 10) == 0)
			pspEnsureFreeMemory(MIN_FREE_KB);
		if((frame % 30) == 15 && !CCutsceneMgr::IsRunning()){
			// the free memory got cut up into small gaps: unload a few
			// unused models so they join up again (big loads need 512 KB+)
			int largest = pspLargestFreeKB(1024);
			if(largest < 768){
				int n = 0;
				while(n < 32 && largest < 1024 && CStreaming::RemoveLeastUsedModel()){
					n++;
					if((n & 7) == 0) largest = pspLargestFreeKB(1024);
				}
				static int logged;
				if(logged++ < 40){
					char b[128];
					snprintf(b, sizeof(b), "memory: free memory in small pieces, unloaded %d models, largest block now %d KB\n", n, pspLargestFreeKB(1024));
					pspLog(b);
				}
			}
		}
		// 90 s without trouble: give 1 MB back, up to the normal budget
		if(++calmFrames >= 2700 && CStreaming::ms_memoryAvailable < fullBudget){
			calmFrames = 0;
			if(pspFreeHeapKB() > MIN_FREE_KB + 4096){
				CStreaming::ms_memoryAvailable += 1024*1024;
				if(CStreaming::ms_memoryAvailable > fullBudget)
					CStreaming::ms_memoryAvailable = fullBudget;
				char b[96];
				snprintf(b, sizeof(b), "memory: streaming budget raised to %d KB\n", (int)(CStreaming::ms_memoryAvailable/1024));
				pspLog(b);
			}
		}
	}
	if(emergencyReserve == nil)
		emergencyReserve = __real_malloc(RESERVE_SIZE);
}
void
psPrintMemory(const char *where)
{
	struct mallinfo mi = mallinfo();
	debug("MEM %s: heap used %d KB, free in heap %d KB, streaming %d KB / %d KB, ground fix: %u models %u -> %u verts (%u skipped), display list peak %u KB%s\n", where,
		mi.uordblks/1024, mi.fordblks/1024,
		(int)(CStreaming::ms_memoryUsed/1024), (int)(CStreaming::ms_memoryAvailable/1024),
		(unsigned)rw::psp::tessStats[0], (unsigned)rw::psp::tessStats[1], (unsigned)rw::psp::tessStats[2], (unsigned)rw::psp::tessStats[3],
		(unsigned)(rw::psp::listPeakBytes/1024), rw::psp::listDroppedDraws ? " (FULL, draws dropped)" : "");
	rw::psp::listPeakBytes = 0;
	rw::psp::listDroppedDraws = 0;
	debug("CLIP models checked %u, clipped %u, triangles clipped %u, dropped %u, vertices %u, areas %u (%u partly in), triangles checked %u whole models %u by area (per 60 frames), %u triangles listed by area\n",
		(unsigned)rw::psp::clipStats[0], (unsigned)rw::psp::clipStats[1], (unsigned)rw::psp::clipStats[2], (unsigned)rw::psp::clipStats[3],
		(unsigned)rw::psp::clipStats[4], (unsigned)rw::psp::clipStats[5], (unsigned)rw::psp::clipStats[6],
		(unsigned)rw::psp::clipStats[7], (unsigned)rw::psp::clipStats[8], (unsigned)rw::psp::clipStats[9]);
	memset(rw::psp::clipStats, 0, 9*sizeof(rw::psp::clipStats[0]));	// ([9] counts up)
	debug("BAKE models recorded %u, replayed %u, refused %u, pool emptied %u times, building draws %u (%u clipped) (per 60 frames)%s\n",
		(unsigned)rw::psp::bakeStats[0], (unsigned)rw::psp::bakeStats[1], (unsigned)rw::psp::bakeStats[2],
		(unsigned)rw::psp::bakeStats[3], (unsigned)rw::psp::bakeStats[4], (unsigned)rw::psp::bakeStats[5],
		rw::psp::bakeEnabled ? "" : ", off");
	memset(rw::psp::bakeStats, 0, sizeof(rw::psp::bakeStats));
}

// Auto quality: a steady 30 fps with as much draw distance as the frame
// time allows. It measures how long each frame really takes to build (CPU
// work, including any wait for the GE, without the frame limiter's sleep),
// so it knows how much time is left over, not just whether 30 fps was held.
//  - too slow (average over 26 ms, or frames over the 33 ms budget):
//    less model detail first, then the far distance (never below
//    min_draw_distance); people and cars are never thinned out (PSP-2000/3000)
//  - time to spare (average under 21 ms, longest under 30 ms): people and
//    cars first, then the far distance (up to draw_distance, 25% further in
//    vehicles), then the detail
// With fps_target=20 the budget is 50 ms instead of 33.
static uint32 aqBusySum, aqBusyMax, aqFrames, aqOver;
static void
autoQualityFrame(uint32 busy)
{
	aqBusySum += busy;
	if(busy > aqBusyMax) aqBusyMax = busy;
	if(busy > (pspTune.fpsTarget == 20 ? 50000u : 33300u)) aqOver++;
	aqFrames++;
}

static void
autoQuality(uint32 now)
{
	static int calm, settle;
	static float detail = 1.0f;
	(void)now;
	if(!pspTune.autoQuality || FrontEndMenuManager.m_bMenuActive || CCutsceneMgr::IsRunning() ||
	   gGameState != GS_PLAYING_GAME){
		aqBusySum = aqBusyMax = aqFrames = aqOver = 0;
		settle = 30;
		return;
	}
	if(aqFrames < 30)
		return;
	float scale = pspTune.fpsTarget == 20 ? 33.333f/50.0f : 1.0f;	// thresholds below are for 30 fps
	float avg = aqBusySum / 1000.0f / aqFrames * scale;
	float mx = aqBusyMax / 1000.0f * scale;
	int over = aqOver;
	aqBusySum = aqBusyMax = aqFrames = aqOver = 0;
	// after a load (teleport, restart) the first frames stream: ignore them
	if(settle > 0){ settle -= 30; return; }

	CPlayerPed *pl = FindPlayerPed();
	bool driving = pl && pl->InVehicle();
	float farTarget = pspTune.drawDistance * (driving ? 1.25f : 1.0f);
	float minD = Min(pspTune.minDrawDistance * (driving ? 1.15f : 1.0f), farTarget);
	float d = pspDynDrawDistance;
	// the streamer can't keep up (a long queue of models waiting, they
	// wouldn't fit or arrive in time): no further out for now
	static int queueHigh;
	queueHigh = CStreaming::ms_numModelsRequested > 30 ? queueHigh + 1 : 0;
	bool memTight = queueHigh >= 3;

	// The city should stay busy (VCS): when too slow the model detail goes
	// first, then the far distance (down to min_draw_distance), the people
	// and cars only last and never below 80%. With time to spare they come
	// back first, then the distance, then the detail.
	int slow = avg > 30.0f || over >= 4 ? 2 : avg > 26.0f || over >= 2 ? 1 : 0;
	const float calmAvg = 21.0f, calmMax = 30.0f;
	if(slow){
		calm = 0;
		const float minDetail = 0.6f, minDensity = 0.8f;
		if(detail > minDetail)
			detail = Max(detail - 0.06f*slow, minDetail);
		else if(d > minD + 1.0f)
			d *= slow == 2 ? 0.88f : 0.95f;
#if defined(PSP_LITE)
		else if(pspDynDensity > minDensity)
			pspDynDensity = Max(pspDynDensity - 0.05f*slow, minDensity);
#endif
	}else if(avg < calmAvg && mx < calmMax && ++calm >= 2){
		calm = 1;	// then every second
		if(pspDynDensity < 1.0f)
			pspDynDensity = Min(pspDynDensity + 0.05f, 1.0f);
		else if(d < farTarget && !memTight)
			d += avg < 15.0f ? 30.0f : 15.0f;
		else if(detail < 1.0f)
			detail = Min(detail + 0.04f, 1.0f);
	}
	if(queueHigh >= 8 && d > minD)	// still waiting after 8 s: pull in a little
		d -= 10.0f;
	if(d < minD) d = minD;
	if(d > farTarget) d = farTarget;
	pspDynDrawDistance = d;
	pspDynLodScale = pspTune.lodScale * detail;
	pspDynDetail = detail;
}

// Memory watch: the particle textures (smoke, dust) turned into dark squares
// on a PSP; a checksum of their pixels and palettes is taken when they load
// and compared every two seconds, so the log says when something overwrote them
static rw::TexDictionary *watchDict;
static uint32 watchSum;
static uint32
particleTexSum(void)
{
	uint32 sum = 0;
	FORLIST(lnk, watchDict->textures){
		rw::Texture *t = rw::Texture::fromDict(lnk);
		if(t->raster == nil) continue;
		rw::psp::PspRaster *n = GETPSPRASTEREXT(t->raster);
		const uint32 *d = (const uint32*)n->data;
		for(uint32 i = 0; d && i < n->dataSize/4; i++)
			sum = sum*31 + d[i];
		if(n->palette)
			for(int i = 0; i < (n->psm == rw::psp::PSM_T4 ? 16 : 256); i++)
				sum = sum*31 + n->palette[i];
	}
	return sum;
}
void
pspWatchParticleTextures(void *texDict)
{
	watchDict = (rw::TexDictionary*)texDict;
	watchSum = particleTexSum();
}
static void
pspCheckParticleTextures(void)
{
	static bool told;
	if(watchDict && !told && particleTexSum() != watchSum){
		told = true;
		debug("MEMORY: the particle textures were overwritten (smoke would show as squares)\n");
	}
}

int pspShotCountdown;	// cheat menu "Take screenshot": frames until the picture is saved
static int shotNum;
static void
pspTestShots(void)
{
	if(pspShotCountdown <= 0 || --pspShotCountdown != 0)
		return;
	extern void pspCheatMessage(const char *msg);
	pspCheatMessage("Screenshot saved");
	rw::Image *img = rw::psp::grabFrameBuffer();
	char name[32];
	sprintf(name, "screenshot%d.ppm", shotNum++);
	FILE *f = fopen(name, "wb");
	if(f){
		fprintf(f, "P6\n%d %d\n255\n", img->width, img->height);
		for(int y = 0; y < img->height; y++)
			for(int x = 0; x < img->width; x++)
				fwrite(img->pixels + y*img->stride + x*4, 1, 3, f);
		fclose(f);
	}
	img->destroy();
}

// VCS/LCS-like motion blur: trails that grow with the speed of the player's
// vehicle (none on foot, in menus or cutscenes). Called before the HUD.
int pspBlurShown;	// for the log
void
pspMotionBlurFrame(void)
{
	{
	static float amount;
	float target = 0.0f;
	CVehicle *veh = FindPlayerVehicle();
	if(pspTune.motionBlur && veh && !CCutsceneMgr::IsRunning() && !TheCamera.m_WideScreenOn &&
	   !FrontEndMenuManager.m_bMenuActive){
		// 1 unit per frame is about 180 km/h: from ~70 km/h to full at ~200 km/h
		float speed = veh->GetMoveSpeed().Magnitude();
		float t = (speed - 0.4f) / 0.7f;
		t = t < 0.0f ? 0.0f : t > 1.0f ? 1.0f : t;
		target = t * (pspTune.motionBlur == 2 ? 165.0f : 110.0f);
	}
	amount += (target - amount) * 0.12f;	// fades in and out over about half a second
	if(amount < 4.0f && target == 0.0f)
		amount = 0.0f;
	rw::psp::motionBlur((int)amount);
	pspBlurShown = (int)amount;
	}
}

static uint32 loopMHz(uint32 n);
static uint32 setFullClock(const char *when);
extern uint32 pspCpuMHz;
uint32 pspFrameStartUs;	// when the main loop started this frame
uint32 pspFrameStartRun;	// CPU time of the main thread then
// CPU time the main thread has used, microseconds (the rest of a frame's
// time it was waiting: file reads, the GE, other threads)
uint32
pspMainRunUs(void)
{
	SceKernelThreadRunStatus st;
	st.size = sizeof(st);
	if(sceKernelReferThreadRunStatus(0, &st) < 0) return 0;
	return st.runClocks.low;
}
#define PSP_GEWAIT rw::psp::geWaitUs
static uint32 profPrev[PSPPROF_SLOTS], geWaitPrev;	// profiler at the end of the last frame (spike log)
// per-frame work (CPU, including any wait for the GE) of the last 60 frames
static uint32 busySum, busyMax, busyOver, gapMax, gapOver;
uint32 pspBusyAvgUs = 0, pspBusyMaxUs = 0;	// last window, for auto quality

void
psCameraShowRaster(RwCamera *camera)
{
	pspFramesDone++;
	static int frames;
	static uint32 lastTime;
	uint32 now = sceKernelGetSystemTimeLow();
	memoryMaintenance();
	autoQuality(now);
	{
		// on-screen counter: frames shown in the last half second
		static uint32 fpsStart;
		static int fpsFrames;
		fpsFrames++;
		uint32 dt = now - fpsStart;
		if(dt >= 500000){
			pspFpsShown = (int)((fpsFrames * 1000000u + dt/2) / dt);
			fpsFrames = 0;
			fpsStart = now;
		}
	}

	// often enough that a crash loses at most about a second of the log
	if((frames % 15) == 14)
		pspLogFlush();
	if((++frames % 60) == 0 && pspTune.showFps){
		// no floating point printing here: newlib formats floats with
		// software doubles, which cost several % of the CPU
		psPrintMemory("frame");
		{
			uint8 *csp;
			asm volatile("move %0, $sp" : "=r"(csp));
			debug("STACK main thread peak %d KB of 512 KB (now %d KB)\n", pspStackUsedKB(), (int)((stackTop - csp)/1024));
		}
		uint32 dt = now - lastTime;
		if(dt == 0) dt = 1;
		uint32 frame10 = dt/6000;	// tenths of ms per frame
		uint32 fps10 = 600000000u/dt;
		debug("PERF avg frame %u.%u ms (%u.%u fps), draw calls %u\n", frame10/10, frame10%10, fps10/10, fps10%10, (unsigned)rw::psp::drawCalls);
		{
			pspBusyAvgUs = busySum/60;
			pspBusyMaxUs = busyMax;
			uint32 gw = rw::psp::geWaitUs/60;
			rw::psp::geWaitUs = 0;
			geWaitPrev = 0;
			{
				// best of two short runs (an interrupt can land in one)
				uint32 a = loopMHz(40000), c = loopMHz(40000);
				pspCpuMHz = a > c ? a : c;
				// slow: ask for the full clock again (something may have lowered it), every 10 s at most
				static int sinceSet = 100;
				if(pspCpuMHz < 260 && ++sinceSet >= 5){
					sinceSet = 0;
					pspCpuMHz = setFullClock("slow, again");
				}
			}
			debug("PERF work avg %u.%u ms max %u.%u ms, %u frames over 33 ms, GE wait avg %u.%u ms, longest gap %u.%u ms (%u hitches), verts %u, conversions put off %u, cpu %u MHz, blur %d\n",
				pspBusyAvgUs/1000, pspBusyAvgUs/100%10, busyMax/1000, busyMax/100%10, busyOver, gw/1000, gw/100%10,
				gapMax/1000, gapMax/100%10, gapOver, (unsigned)rw::psp::lastFrameVerts, (unsigned)rw::psp::instanceDeferred, (unsigned)pspCpuMHz, pspBlurShown);
			rw::psp::instanceDeferred = 0;
			busySum = busyMax = busyOver = gapMax = gapOver = 0;
		}
		{
			// where the player is, to find the place of a crash in the log
			CPlayerPed *pl = FindPlayerPed();
			if(pl){
				CVector p = pl->GetPosition();
				CVehicle *v = FindPlayerVehicle();
				debug("WHERE player %d %d %d vehicle %d cutscene %d, people %d of %d wanted (%d models), cars %d of %d\n", (int)p.x, (int)p.y, (int)p.z,
					v ? v->GetModelIndex() : -1, CCutsceneMgr::IsRunning() ? 1 : 0,
					(int)CPopulation::ms_nTotalPeds, (int)pspPedsWanted, (int)CStreaming::ms_numVehiclesLoaded,
					(int)CCarCtrl::NumRandomCars, (int)(CWorld::Players[0].m_nTrafficMultiplier * CCarCtrl::CarDensityMultiplier * pspTune.carDensity * pspDynDensity));
				// the traffic's car models: how many are loaded, how many kinds drive around
				int kinds = 0, seen[16];
				int n = CPools::GetVehiclePool()->GetSize();
				for(int i = 0; i < n && kinds < 16; i++){
					CVehicle *c = CPools::GetVehiclePool()->GetSlot(i);
					if(c == nil || c == v) continue;
					int m = c->GetModelIndex(), k;
					for(k = 0; k < kinds && seen[k] != m; k++);
					if(k == kinds) seen[kinds++] = m;
				}
				debug("TRAFFIC car models loaded %d, kinds of car around %d\n", (int)CStreaming::ms_numVehiclesLoaded, kinds);
			}
		}
		// (pspCheckParticleTextures: debugging, it summed every particle texture each frame)
		{
			namespace rp = rw::psp;
			static uint32 lastT4 = ~0u;
			if(rp::t4Expanded != lastT4){
				lastT4 = rp::t4Expanded;
				debug("TEX 4 bit textures made 8 bit: %d, kept (opaque or mipmapped): %d\n", (int)rp::t4Expanded, (int)rp::t4Kept);
			}
		}
		{
			// screen held black outside a cutscene: log what the mission script is waiting for
			extern int pspScriptTrace;
			static int fadedSecs;
			if(!CCutsceneMgr::IsRunning() && !FrontEndMenuManager.m_bMenuActive &&
			   TheCamera.GetScreenFadeStatus() == FADE_2){
				if(++fadedSecs >= 2 && fadedSecs < 20){
					pspScriptTrace = 24;
					char rq[300]; char *q = rq; int n = 0;
					for(CStreamingInfo *si = CStreaming::ms_startRequestedList.m_next;
					    si && si != &CStreaming::ms_endRequestedList && n < 24; si = si->m_next, n++)
						q += sprintf(q, " %d:%d", (int)(si - CStreaming::ms_aInfoForModel), si->m_loadState);
					*q = 0;
					debug("FADED %d s: %d models requested:%s\n", fadedSecs*2, (int)CStreaming::ms_numModelsRequested, rq);
				}
				// (counted per 60 frames, ~2 s) a black screen for half a minute is never on purpose
				if(fadedSecs == 15){
					debug("FADED: screen black for too long, fading back in\n");
					TheCamera.Fade(1.0f, FADE_IN);
				}
			}else
				fadedSecs = 0;
		}
		lastTime = now;
		char line[400];
		char *lp;
#define MS(label, n) do { uint32 t_ = pspProf[n]/6000; lp += sprintf(lp, label " %u.%u", t_/10, t_%10); } while(0)
		lp = line;
		MS("PROF ms/frame: process", 0); MS(" renderlist", 1); MS(" horizon", 7); MS(" scene", 2);
		MS(" effects", 3); MS(" 2d", 4); MS(" menus/fade", 5); MS(" endframe(GE wait)", 6);
		debug("%s\n", line);
		lp = line;
		MS("PROF scene: roads", 8); MS(" world", 9); MS(" water", 10); MS(" fading/boats", 11);
		MS(" | effects: shadows", 12); MS(" coronas", 13); MS(" particles", 14); MS(" other", 15);
		debug("%s\n", line);
		int nMoving = 0;
		for(CPtrNode *node = CWorld::GetMovingEntityList().first; node; node = node->next)
			nMoving++;
		lp = line;
		MS("PROF process: streaming", 16); MS(" scripts", 17); MS(" population", 18); MS(" misc", 21);
		MS(" world", 19); MS(" (control", 22); MS(" collision", 23);
		lp += sprintf(lp, ", %d moving, %d peds %d vehicles)", nMoving,
			CPools::GetPedPool() ? CPools::GetPedPool()->GetNoOfUsedSpaces() : 0,
			CPools::GetVehiclePool() ? CPools::GetVehiclePool()->GetNoOfUsedSpaces() : 0);
		MS(" camera/rest", 20);
		debug("%s\n", line);
		lp = line;
		MS("PROF 2d: colour filter", 24); MS(" hud", 25); MS(" (radar", 26); MS(") messages", 27); MS(" fonts", 28);
		{
			extern int pspAlphaInserts, pspVisibleEntities;
			lp += sprintf(lp, " | entities visible %d, sorted alpha %d, draw distance %d, detail %d%%, density %d%%",
				pspVisibleEntities, pspAlphaInserts/60, (int)pspDynDrawDistance, (int)(pspDynDetail*100.0f + 0.5f),
				(int)(pspDynDensity*100.0f + 0.5f));
			lp += sprintf(lp, ", hud copy %u KB", (unsigned)(rw::psp::overlayBytes/1024));
			pspAlphaInserts = 0;
		}
		debug("%s\n", line);
#undef MS
		extern int gColPlaneRecalcs, gColPlaneTris;
		debug("PROF collision cache: %d models / %d triangles recalculated per 60 frames\n", gColPlaneRecalcs, gColPlaneTris);
		gColPlaneRecalcs = gColPlaneTris = 0;
		memset(pspProf, 0, sizeof(pspProf));
		memset(profPrev, 0, sizeof(profPrev));
	}
#ifdef LEGACY_MENU_OPTIONS
	if(FrontEndMenuManager.m_PrefsVsync || FrontEndMenuManager.m_bMenuActive)
#else
	if(pspTune.vsync && (FrontEndMenuManager.m_PrefsFrameLimiter || FrontEndMenuManager.m_bMenuActive))
#endif
		RwCameraShowRaster(camera, nil, rwRASTERFLIPWAITVSYNC);
	else
		RwCameraShowRaster(camera, nil, rwRASTERFLIPDONTWAIT);
	pspTestShots();	// after the frame's display list is closed
	{
		// how long this frame really took to build (the frame limiter's
		// sleep not included), and gaps between shown frames (hitches)
		static uint32 lastShown;
		uint32 t = sceKernelGetSystemTimeLow();
		if(pspFrameStartUs){
			uint32 busy = t - pspFrameStartUs;
			busySum += busy;
			if(busy > busyMax) busyMax = busy;
			autoQualityFrame(busy);
			// a frame much slower than usual: which part of it (log only)
			static uint32 avgBusy = 10000;
			if(pspTune.showFps && busy > 2*avgBusy + 4000 && busy > 12000 && gGameState == GS_PLAYING_GAME){
				char line[256], *lp = line;
				uint32 ran = pspMainRunUs() - pspFrameStartRun;
				uint32 gw = PSP_GEWAIT - geWaitPrev;
				lp += sprintf(lp, "SPIKE %u.%u ms (usual %u.%u, CPU %u.%u, GE wait %u.%u):", busy/1000, busy/100%10, avgBusy/1000, avgBusy/100%10,
					ran/1000, ran/100%10, gw/1000, gw/100%10);
				for(int i = 0; i < PSPPROF_SLOTS; i++){
					uint32 d = pspProf[i] - profPrev[i];
					if(d > 1500 && lp - line < 220)
						lp += sprintf(lp, " %d:%u.%u", i, d/1000, d/100%10);
				}
				extern unsigned int pspSlowestEntityUs; extern int pspSlowestEntity;
				if(pspSlowestEntityUs > 2000 && pspSlowestEntity >= 0)
					lp += sprintf(lp, " | slowest %s %u.%u ms", CModelInfo::GetModelInfo(pspSlowestEntity)->GetModelName(),
						pspSlowestEntityUs/1000, pspSlowestEntityUs/100%10);
				debug("%s\n", line);
			}
			{ extern unsigned int pspSlowestEntityUs; pspSlowestEntityUs = 0; }
			avgBusy = (avgBusy*15 + busy)/16;
			geWaitPrev = PSP_GEWAIT;
			memcpy(profPrev, pspProf, sizeof(profPrev));
			if(busy > 33300) busyOver++;
		}
		if(lastShown){
			uint32 gap = t - lastShown;
			if(gap > gapMax) gapMax = gap;
			if(gap > 40000) gapOver++;
		}
		lastShown = t;
	}
}

RwImage *
psGrabScreen(RwCamera *pCamera)
{
	rw::Image *image = RwCameraGetRaster(pCamera)->toImage();
	if(image){
		image->removeMask();
		return image;
	}
	return nil;
}

RwUInt32
psTimerMS(void)
{
	return (RwUInt32)(sceKernelGetSystemTimeWide() / 1000);
}

double
psTimer(void)
{
	// microseconds since boot
	return (double)sceKernelGetSystemTimeWide() / 1000.0;
}

void
psMouseSetPos(RwV2d *pos)
{
	FrontEndMenuManager.m_nMouseTempPosX = pos->x;
	FrontEndMenuManager.m_nMouseTempPosY = pos->y;
	FrontEndMenuManager.m_nMousePosX = pos->x;
	FrontEndMenuManager.m_nMousePosY = pos->y;
	FrontEndMenuManager.m_nMouseOldPosX = pos->x;
	FrontEndMenuManager.m_nMouseOldPosY = pos->y;
	PSGLOBAL(lastMousePos.x) = (RwInt32)pos->x;
	PSGLOBAL(lastMousePos.y) = (RwInt32)pos->y;
}

RwMemoryFunctions*
psGetMemoryFunctions(void)
{
	return nil;
}

RwBool
psInstallFileSystem(void)
{
	return TRUE;
}

RwBool
psNativeTextureSupport(void)
{
	return TRUE;
}

/*
 *****************************************************************************
 */
RwBool
psInitialize(void)
{
	PsGlobal.lastMousePos.x = PsGlobal.lastMousePos.y = 0.0f;
	RsGlobal.ps = &PsGlobal;
	PsGlobal.fullScreen = TRUE;
	PsGlobal.joy1id = 0;
	PsGlobal.joy2id = -1;

	CFileMgr::Initialise();

	C_PcSave::SetSaveDirectory(_psGetUserFilesFolder());

	InitialiseLanguage();

	gGameState = GS_START_UP;
	TRACE("gGameState = GS_START_UP");
	_dwOperatingSystemVersion = OS_WINXP;

	FrontEndMenuManager.LoadSettings();

	_dwMemAvailPhys = sceKernelTotalFreeMemSize();
	debug("Free memory %u, largest block %u\n", (unsigned)sceKernelTotalFreeMemSize(), (unsigned)sceKernelMaxFreeMemSize());

	TheText.Unload();

	return TRUE;
}

void
psTerminate(void)
{
}

static RwChar **_VMList;

RwInt32 _psGetNumVideModes()
{
	return RwEngineGetNumVideoModes();
}

RwBool _psFreeVideoModeList()
{
	RwInt32 numModes = _psGetNumVideModes();
	if(_VMList == nil)
		return TRUE;
	for(RwInt32 i = 0; i < numModes; i++)
		RwFree(_VMList[i]);
	RwFree(_VMList);
	_VMList = nil;
	return TRUE;
}

RwChar **_psGetVideoModeList()
{
	if(_VMList != nil)
		return _VMList;
	RwInt32 numModes = RwEngineGetNumVideoModes();
	_VMList = (RwChar **)RwCalloc(numModes, sizeof(RwChar*));
	for(RwInt32 i = 0; i < numModes; i++){
		RwVideoMode vm;
		RwEngineGetVideoModeInfo(&vm, i);
		_VMList[i] = (RwChar*)RwCalloc(100, sizeof(RwChar));
		rwsprintf(_VMList[i], "%d X %d X %d", vm.width, vm.height, vm.depth);
	}
	return _VMList;
}

void _psSelectScreenVM(RwInt32 videoMode)
{
	// only one mode on the PSP
}

RwBool IsForegroundApp()
{
	return !!ForegroundApp;
}

RwBool
psSelectDevice()
{
	RwVideoMode vm;
	if(!RwEngineSetSubSystem(0))
		return FALSE;
	if(!RwEngineSetVideoMode(0))
		return FALSE;
	RwEngineGetVideoModeInfo(&vm, 0);
	RsGlobal.maximumWidth = vm.width;
	RsGlobal.maximumHeight = vm.height;
	RsGlobal.width = vm.width;
	RsGlobal.height = vm.height;
	PSGLOBAL(fullScreen) = TRUE;
#ifdef IMPROVED_VIDEOMODE
	FrontEndMenuManager.m_nPrefsWidth = vm.width;
	FrontEndMenuManager.m_nPrefsHeight = vm.height;
	FrontEndMenuManager.m_nPrefsDepth = vm.depth;
	FrontEndMenuManager.m_nPrefsWindowed = 0;
	FrontEndMenuManager.m_nPrefsSubsystem = 0;
#endif
	FrontEndMenuManager.m_nPrefsVideoMode = 0;
	FrontEndMenuManager.m_nDisplayVideoMode = 0;
	FrontEndMenuManager.m_nCurrOption = 0;
	return TRUE;
}

void _InputTranslateShiftKeyUpDown(RsKeyCodes *rs) {}
long _InputInitialiseMouse(bool exclusive) { return 0; }
void _InputShutdownMouse() {}
bool _InputMouseNeedsExclusive() { return false; }
void _InputInitialiseJoys()
{
	PSGLOBAL(joy1id) = 0;
	ControlsManager.InitDefaultControlConfigJoyPad(16);
}

void psPostRWinit(void)
{
	_InputInitialiseJoys();
	CPad::GetPad(0)->Clear(true);
	CPad::GetPad(1)->Clear(true);
}

RwBool _psSetVideoMode(RwInt32 subSystem, RwInt32 videoMode)
{
	return TRUE;
}

void InitialiseLanguage()
{
	// The PSP system language could be used here, English for now
	CGame::nastyGame = true;
	FrontEndMenuManager.m_PrefsAllowNastyGame = true;
	CGame::noProstitutes = false;
	FrontEndMenuManager.OS_Language = LANG_ENGLISH;
	FrontEndMenuManager.m_PrefsLanguage = CMenuManager::LANGUAGE_AMERICAN;

	TheText.Unload();
	TheText.Load();
}

void HandleExit()
{
	if(exitRequested)
		RsGlobal.quit = TRUE;
}

/*
 *****************************************************************************
 * Input
 *
 * The PSP buttons are fed to the game like a PS2 pad (GLFW gamepad layout),
 * arranged like Liberty City Stories on the PSP:
 *   Cross/Circle/Square/Triangle -> same buttons
 *   R                            -> R1 (target / handbrake)
 *   L                            -> L1 on foot (camera behind the player)
 *   On foot: d-pad left / right weapon (L2 / R2), down crouch (L3),
 *     L + R look behind (R3), L + stick turns the camera (right stick)
 *   Vehicle: L + stick left / right / down looks left / right / behind,
 *     d-pad left / right radio, down horn (L3), up sub-mission (R3);
 *     helicopters turn with L / R
 *   Select / Start               -> Select (camera) / Start
 * In the menus the d-pad stays a d-pad.
 */

int pspRadioStep;	// d-pad left in a vehicle: previous radio station (MusicManager.cpp)
bool pspOrbitCam;	// L + nub on foot: the camera turned around the player (Cam.cpp)

// The PSP controller, read like a PS2 pad (CPad::AffectFromStandardPad: every
// controller setup reads it as on the PS2). The PSP has one stick and two
// shoulder buttons, so the missing PS2 buttons are on the d-pad and on L
// combinations, like Liberty City Stories on the PSP:
//
//  on foot     Cross sprint, Square jump, Circle fire, Triangle enter vehicle,
//              R target, L camera behind, L + R look behind,
//              L + nub turn the camera, d-pad left / right weapon (L2 / R2)
//  in vehicle  Cross accelerate, Square brake, Circle fire / drive-by,
//              Triangle exit, R handbrake, L + nub look left / right / behind,
//              d-pad left / right radio station (tank, fire truck: turret),
//              d-pad down horn (L3), d-pad up sub-mission (R3)
//  menus       d-pad, Cross select, Triangle back
void CapturePad(RwInt32 padID)
{
	if(padID != 0)
		return;

	SceCtrlData pad;
	sceCtrlPeekBufferPositive(&pad, 1);

	if(ControlsManager.m_bFirstCapture == false)
		memcpy(&ControlsManager.m_OldState, &ControlsManager.m_NewState, sizeof(ControlsManager.m_NewState));

	JoyState &st = ControlsManager.m_NewState;
	memset(st.buttons, 0, sizeof(st.buttons));
	memset(st.mappedButtons, 0, sizeof(st.mappedButtons));
	st.numButtons = 17;
	st.id = 0;
	st.isGamepad = true;	// read raw (AffectFromStandardPad), never bound

	if(ControlsManager.m_bFirstCapture == true){
		memcpy(&ControlsManager.m_OldState, &ControlsManager.m_NewState, sizeof(ControlsManager.m_NewState));
		ControlsManager.m_bFirstCapture = false;
	}

	uint32 b = pad.Buttons;
	float sx = ((int)pad.Lx - 128) / 128.0f;
	float sy = ((int)pad.Ly - 128) / 128.0f;
	// the PSP nub isn't very precise: a dead zone
	if(Abs(sx) < 0.25f) sx = 0.0f;
	if(Abs(sy) < 0.25f) sy = 0.0f;

	// cheat menu (L + R + Select): while it's open the game gets no input
	extern bool pspCheatMenuInput(uint32 buttons);
	if(pspCheatMenuInput(b)){
		b = 0;
		sx = sy = 0.0f;
	}

	CStandardPadState s;
	memset(&s, 0, sizeof(s));
	s.A = !!(b & PSP_CTRL_CROSS);
	s.B = !!(b & PSP_CTRL_CIRCLE);
	s.X = !!(b & PSP_CTRL_SQUARE);
	s.Y = !!(b & PSP_CTRL_TRIANGLE);
	s.LeftBumper = !!(b & PSP_CTRL_LTRIGGER);
	s.RightBumper = !!(b & PSP_CTRL_RTRIGGER);
	s.Back = !!(b & PSP_CTRL_SELECT);
	s.Start = !!(b & PSP_CTRL_START);
	s.LeftX = sx;
	s.LeftY = sy;

	bool menu = FrontEndMenuManager.m_bMenuActive;
	if(menu || gGameState != GS_PLAYING_GAME){
		s.DPadUp = !!(b & PSP_CTRL_UP);
		s.DPadDown = !!(b & PSP_CTRL_DOWN);
		s.DPadLeft = !!(b & PSP_CTRL_LEFT);
		s.DPadRight = !!(b & PSP_CTRL_RIGHT);
#ifdef MENU_MAP
		// pause menu map: R zooms in (the PS2's R1), L zooms out (R2)
		if(menu && FrontEndMenuManager.m_nCurrScreen == MENUPAGE_MAP && (b & PSP_CTRL_LTRIGGER)){
			s.LeftBumper = false;
			s.RightTrigger = 1.0f;
		}
#endif
	}else{
		static uint32 prevPad;
		uint32 arrowsPressed = b & ~prevPad;
		bool lHeld = !!(b & PSP_CTRL_LTRIGGER), rHeld = !!(b & PSP_CTRL_RTRIGGER);
		CPlayerPed *player = FindPlayerPed();
		// the vehicle being driven: the player's own, or a remote controlled toy
		CVehicle *veh = CWorld::Players[CWorld::PlayerInFocus].m_pRemoteVehicle;
		if(veh == nil && player && player->InVehicle())
			veh = player->m_pMyVehicle;
		if(veh){
			pspOrbitCam = false;
			// L is only a modifier here: L + nub looks around, the nub doesn't steer then
			s.LeftBumper = false;
			if(lHeld){
				if(sy > 0.5f){
					s.LeftTrigger = s.RightTrigger = 1.0f;	// look behind
					s.LeftX = s.LeftY = 0.0f;
				}else if(sx < -0.5f){
					s.LeftTrigger = 1.0f;	// look left
					s.LeftX = s.LeftY = 0.0f;
				}else if(sx > 0.5f){
					s.RightTrigger = 1.0f;	// look right
					s.LeftX = s.LeftY = 0.0f;
				}
			}
			int mi = veh->GetModelIndex();
			if(mi == MI_RHINO || mi == MI_FIRETRUCK){
				// tank / fire truck: the d-pad turns the turret (the PS2's right stick)
				if(b & PSP_CTRL_LEFT) s.RightX = -1.0f;
				if(b & PSP_CTRL_RIGHT) s.RightX = 1.0f;
			}else{
				// radio: d-pad right next station (the PS2's L1), left the previous one
				if(arrowsPressed & PSP_CTRL_RIGHT) s.LeftBumper = true;
				if(arrowsPressed & PSP_CTRL_LEFT) pspRadioStep = -1;
			}
			s.LeftThumb = !!(b & PSP_CTRL_DOWN);	// horn / siren
			s.RightThumb = !!(b & PSP_CTRL_UP);	// sub-mission (taxi, vigilante, ...)
		}else{
			// d-pad left / right: previous / next weapon, or the next target (L2 / R2)
			s.LeftTrigger = (b & PSP_CTRL_LEFT) ? 1.0f : 0.0f;
			s.RightTrigger = (b & PSP_CTRL_RIGHT) ? 1.0f : 0.0f;
			s.DPadUp = !!(b & PSP_CTRL_UP);
			s.DPadDown = !!(b & PSP_CTRL_DOWN);
			if(lHeld && rHeld){
				// L + R: look behind (the PS2's R3)
				s.LeftBumper = s.RightBumper = false;
				s.RightThumb = true;
			}else if(lHeld && (sx != 0.0f || sy != 0.0f)){
				// L + nub: turn the camera around the player (the PS2's right
				// stick), the player stands still; the camera stays where it
				// was put until L is pressed on its own
				s.LeftBumper = false;
				s.RightX = sx;
				s.RightY = sy;
				s.LeftX = s.LeftY = 0.0f;
				pspOrbitCam = true;
			}
			static bool lDown, lUsedStick;
			if(lHeld){
				if(!lDown){
					lDown = true;
					lUsedStick = false;
				}
				if(sx != 0.0f || sy != 0.0f)
					lUsedStick = true;
				// L still held after turning: the game's L1 (camera behind
				// the player) must not bring the camera back
				if(lUsedStick)
					s.LeftBumper = false;
			}else if(lDown){
				lDown = false;
				if(!lUsedStick)
					pspOrbitCam = false;
			}
		}
		prevPad = b;
	}

	RsPadButtonStatus bs;
	bs.padID = CPad::m_bMapPadOneToPadTwo ? 1 : 0;
	RsPadEventHandler(rsPADBUTTONUP, (void *)&bs);
	RsPadEventHandler(rsPADBUTTONDOWN, (void *)&bs);
	CPad::GetPad(bs.padID)->AffectFromStandardPad(s);
}

void joysChangeCB(int jid, int event)
{
}

/*
 *****************************************************************************
 */

//
// Missing game files: show a system message instead of crashing
//
#include <psputility.h>
#include <pspgu.h>
#include <pspdisplay.h>

static unsigned int __attribute__((aligned(64))) errList[4096];

static void
showErrorAndExit(const char *msg)
{
	pspLog(msg);
	pspLog("\n");
	pspLogFlush();
	sceGuInit();
	sceGuStart(GU_DIRECT, errList);
	sceGuDrawBuffer(GU_PSM_5650, (void*)0, 512);
	sceGuDispBuffer(480, 272, (void*)(512*272*2), 512);
	sceGuDepthBuffer((void*)(512*272*4), 512);
	sceGuOffset(2048 - 240, 2048 - 136);
	sceGuViewport(2048, 2048, 480, 272);
	sceGuScissor(0, 0, 480, 272);
	sceGuEnable(GU_SCISSOR_TEST);
	sceGuFinish();
	sceGuSync(0, 0);
	sceDisplayWaitVblankStart();
	sceGuDisplay(GU_TRUE);

	pspUtilityMsgDialogParams params;
	memset(&params, 0, sizeof(params));
	params.base.size = sizeof(params);
	sceUtilityGetSystemParamInt(PSP_SYSTEMPARAM_ID_INT_LANGUAGE, &params.base.language);
	sceUtilityGetSystemParamInt(PSP_SYSTEMPARAM_ID_INT_UNKNOWN, &params.base.buttonSwap);
	params.base.graphicsThread = 0x11;
	params.base.accessThread = 0x13;
	params.base.fontThread = 0x12;
	params.base.soundThread = 0x10;
	params.mode = PSP_UTILITY_MSGDIALOG_MODE_TEXT;
	params.options = PSP_UTILITY_MSGDIALOG_OPTION_TEXT;
	strncpy(params.message, msg, sizeof(params.message)-1);
	if(sceUtilityMsgDialogInitStart(&params) >= 0){
		for(;;){
			sceGuStart(GU_DIRECT, errList);
			sceGuClearColor(0xFF402010);
			sceGuClear(GU_COLOR_BUFFER_BIT);
			sceGuFinish();
			sceGuSync(0, 0);
			int st = sceUtilityMsgDialogGetStatus();
			if(st == PSP_UTILITY_DIALOG_VISIBLE)
				sceUtilityMsgDialogUpdate(1);
			else if(st == PSP_UTILITY_DIALOG_QUIT)
				sceUtilityMsgDialogShutdownStart();
			else if(st == PSP_UTILITY_DIALOG_NONE || st < 0)
				break;
			sceDisplayWaitVblankStart();
			sceGuSwapBuffers();
		}
	}
	sceKernelExitGame();
}


// How fast does the CPU really run? A loop of known length (3 cycles per
// round). Lower than 333 means something else takes the CPU: a plugin, a
// launcher that stays loaded, or the clock was refused.
static uint32
loopMHz(uint32 n)
{
	uint32 t0 = sceKernelGetSystemTimeLow();
	uint32 n0 = n;
	__asm__ volatile(".set noreorder\n1: addiu %0, %0, -1\n bnez %0, 1b\n nop\n.set reorder\n" : "+r"(n));
	uint32 us = sceKernelGetSystemTimeLow() - t0;
	return us ? (uint32)((uint64)n0*3/us) : 0;
}
uint32 pspCpuMHz = 333;	// measured, every second

// ask for 333/166 every way the firmware offers; returns the measured speed
static uint32
setFullClock(const char *when)
{
	int r1 = scePowerSetClockFrequency(333, 333, 166);
	uint32 mhz = loopMHz(2000000);
	int r2 = 0, r3 = 0;
	if(mhz < 280){
		r2 = scePowerSetCpuClockFrequency(333);
		r3 = scePowerSetBusClockFrequency(166);
		sceKernelDelayThread(1000);
		mhz = loopMHz(2000000);
	}
	char b[200];
	snprintf(b, sizeof(b), "clock (%s): set %x/%x/%x, reported cpu %d bus %d, measured %u MHz, battery %d%%%s%s\n", when,
		r1, r2, r3, scePowerGetCpuClockFrequencyInt(), scePowerGetBusClockFrequencyInt(), (unsigned)mhz,
		scePowerGetBatteryLifePercent(), scePowerIsLowBattery() == 1 ? " LOW" : "", scePowerIsPowerOnline() == 1 ? ", charger" : "");
	pspLog(b);
	return mhz;
}

// the other threads and modules that share the PSP with the game (log)
static void
logSystemLoad(void)
{
	static SceUID ids[64];
	int n = 0;
	if(sceKernelGetThreadmanIdList(SCE_KERNEL_TMID_Thread, ids, 64, &n) >= 0){
		char b[160];
		for(int i = 0; i < n && i < 64; i++){
			SceKernelThreadInfo ti;
			memset(&ti, 0, sizeof(ti));
			ti.size = sizeof(ti);
			if(sceKernelReferThreadStatus(ids[i], &ti) < 0) continue;
			snprintf(b, sizeof(b), "  thread %s priority %x status %x ran %u ms\n", ti.name, ti.currentPriority, ti.status,
				(unsigned)(ti.runClocks.low/1000));
			pspLog(b);
		}
	}
	n = 0;
	if(sceKernelGetModuleIdList(ids, sizeof(ids), &n) >= 0){
		char b[160];
		for(int i = 0; i < n && i < 64; i++){
			SceKernelModuleInfo mi;
			memset(&mi, 0, sizeof(mi));
			mi.size = sizeof(mi);
			if(sceKernelQueryModuleInfo(ids[i], &mi) < 0) continue;
			snprintf(b, sizeof(b), "  module %s\n", mi.name);
			pspLog(b);
		}
	}
}

// the files the game can't start without
static void
checkGameFiles(void)
{
	static const char *required[] = {
		"TEXT/AMERICAN.GXT", "DATA/GTA3.DAT", "DATA/DEFAULT.DAT", "ANIM/PED.IFP",
		"MODELS/GTA3.IMG", "MODELS/GTA3.DIR", "MODELS/FONTS.TXD", "MODELS/GENERIC.TXD",
		"MODELS/HUD.TXD", "MODELS/PARTICLE.TXD", "MODELS/COLL/PEDS.COL",
		nil
	};
	char missing[400] = "";
	int n = 0;
	for(int i = 0; required[i]; i++){
		SceUID fd = sceIoOpen(required[i], PSP_O_RDONLY, 0);
		if(fd >= 0){
			sceIoClose(fd);
			continue;
		}
		if(n < 6){
			strcat(missing, "\n  ");
			strcat(missing, required[i]);
		}
		n++;
	}
	if(n == 0)
		return;
	char msg[512];
	snprintf(msg, sizeof(msg),
		"Game files are missing from this folder:%s%s\n\n"
		"Copy the data, anim, TEXT and models folders of GTA III "
		"(and the pspconv output) next to EBOOT.PBP.",
		missing, n > 6 ? "\n  ..." : "");
	showErrorAndExit(msg);
}

// Where is the CPU fetching our code from? 0x08.. is the normal (cached)
// address of the PSP's RAM, 0x48.. the same RAM without the instruction
// cache: code runs there at about half speed (every instruction waits for
// the memory bus). Some loaders start a program's main thread there; all
// the calls after that stay in the same window.
static uint32 __attribute__((noinline))
currentPC(void)
{
	uint32 pc;
	__asm__ volatile(".set noreorder\n bal 1f\n nop\n1: move %0, $ra\n.set reorder\n" : "=r"(pc) :: "ra");
	return pc;
}
static bool uncachedPC(uint32 pc) { return (pc & 0xF0000000) == 0x40000000 || (pc & 0xF0000000) == 0xA0000000; }
static uint32 cachedAddr(uint32 a) { return (a & 0xF0000000) == 0x40000000 ? a & ~0x40000000u : (a & 0xF0000000) == 0xA0000000 ? a & ~0x20000000u : a; }

// threads the game creates start at the cached address too
extern "C" SceUID __real_sceKernelCreateThread(const char *name, SceKernelThreadEntry entry, int initPriority, int stackSize, SceUInt attr, SceKernelThreadOptParam *option);
extern "C" SceUID
__wrap_sceKernelCreateThread(const char *name, SceKernelThreadEntry entry, int initPriority, int stackSize, SceUInt attr, SceKernelThreadOptParam *option)
{
	return __real_sceKernelCreateThread(name, (SceKernelThreadEntry)cachedAddr((uint32)entry), initPriority, stackSize, attr, option);
}

static int realMain(int argc, char *argv[]);
static int gMainArgc;
static char **gMainArgv;
static uint32 gStartPC;
static int
cachedMainThread(SceSize, void*)
{
	int r = realMain(gMainArgc, gMainArgv);
	sceKernelExitGame();
	return r;
}

int
main(int argc, char *argv[])
{
	gStartPC = currentPC();
	if(uncachedPC(gStartPC)){
		// start over in a thread at the cached address
		gMainArgc = argc;
		gMainArgv = argv;
		SceUID th = __real_sceKernelCreateThread("user_main_cached", (SceKernelThreadEntry)cachedAddr((uint32)cachedMainThread),
			0x20, 512*1024, THREAD_ATTR_USER | THREAD_ATTR_VFPU, NULL);
		if(th >= 0 && sceKernelStartThread(th, 0, NULL) >= 0){
			sceKernelWaitThreadEnd(th, NULL);
			sceKernelExitGame();
			return 0;
		}
	}
	return realMain(argc, argv);
}

static int
realMain(int argc, char *argv[])
{
	RwV2d pos;
	RwInt32 i;
	pspMainThread = sceKernelGetThreadId();

	{
		// The Allegrex FPU can trap on invalid operations (0/0, sqrt(-1)...),
		// which the PC (and PPSSPP) silently ignore. Turn the traps off and
		// flush denormals like the PS2 did.
		char b[96];
		snprintf(b, sizeof(b), "FCR31 at start %08x\n", (unsigned)pspFpuGetFCR31());
		pspLog(b);
		pspFpuSetEnable(0);
		pspFpuSetFCR31(pspFpuGetFCR31() | PSP_FPU_FS_MASK);
	}
	initStackWatermark();
	{
		// how big can the heap get on this PSP? (probe, then free)
		int kb = 0;
		for(int sz = 64*1024; sz >= 1024; sz -= 256){
			void *p = __real_malloc(sz*1024);	// not the guarded malloc
			if(p){ free(p); kb = sz; break; }
		}
		pspHeapTotalKB = kb;
		if(pspHeapLimitKB > 0 && pspHeapLimitKB < kb)
			pspHeapTotalKB = pspHeapLimitKB;
		emergencyReserve = __real_malloc(RESERVE_SIZE);
		char b[128];
		snprintf(b, sizeof(b), "re3 PSP start: largest heap block %d KB, kernel free %d KB\n",
			kb, (int)(sceKernelTotalFreeMemSize()/1024));
		pspLog(b);
	}
	pspLoadTune();
	setupCallbacks();
	startWatchdog();
	if(pspLogOn())	// testing only, like the log
		startCrashCatcher();
	checkGameFiles();
	{
		extern void pspSavedataSync(void);
		pspSavedataSync();
	}
	int clockRes;
	if(pspTestCpuMhz >= 20 && pspTestCpuMhz < 333)
		clockRes = scePowerSetClockFrequency(pspTestCpuMhz, pspTestCpuMhz, pspTestCpuMhz/2);
	else
		clockRes = scePowerSetClockFrequency(333, 333, 166);
	{
		// is the CPU really at 333 MHz? (a plugin or the firmware can refuse)
		uint32 mhz = loopMHz(20000000);
		char b[200];
		snprintf(b, sizeof(b), "clock: set %08x, cpu %d MHz, bus %d MHz, loop benchmark %u MHz\n", clockRes,
			scePowerGetCpuClockFrequencyInt(), scePowerGetBusClockFrequencyInt(), (unsigned)mhz);
		pspLog(b);
		{
			uint32 pc = currentPC();
			snprintf(b, sizeof(b), "code: started at %08x, now running at %08x, functions at %08x%s\n", (unsigned)gStartPC, (unsigned)pc,
				(unsigned)(uint32)&loopMHz, uncachedPC(gStartPC) ? " (moved off the uncached window)" : "");
			pspLog(b);
		}
		if(mhz < 280){
			// The same loop with interrupts off (a few ms): if it's fast then,
			// the missing time goes to interrupt handlers (kernel plugins hook
			// the vblank, timer and other interrupts), not to the clock.
			unsigned int st = sceKernelCpuSuspendIntr();
			uint32 offMhz = loopMHz(2000000);
			sceKernelCpuResumeIntr(st);
			// and the fastest of many very short runs (between interrupts)
			uint32 best = 0;
			for(int k = 0; k < 400; k++){
				uint32 m = loopMHz(3000);
				if(m > best) best = m;
			}
			snprintf(b, sizeof(b), "clock: interrupts off %u MHz, best short run %u MHz -> %s\n", (unsigned)offMhz, (unsigned)best,
				offMhz > 280 ? "interrupt handlers take the missing time (a plugin?)" : "the CPU itself runs slow");
			pspLog(b);
			// which clock request does the firmware really follow?
			static const int tries[][3] = { { 222, 222, 111 }, { 333, 333, 166 }, { 333, 333, 111 }, { 300, 300, 150 }, { 333, 333, 166 } };
			for(int t = 0; t < 5; t++){
				int r = scePowerSetClockFrequency(tries[t][0], tries[t][1], tries[t][2]);
				sceKernelDelayThread(20000);
				uint32 m = loopMHz(4000000);
				snprintf(b, sizeof(b), "clock: asked %d/%d/%d -> %x, reported %d/%d, measured %u MHz\n", tries[t][0], tries[t][1], tries[t][2],
					r, scePowerGetCpuClockFrequencyInt(), scePowerGetBusClockFrequencyInt(), (unsigned)m);
				pspLog(b);
			}
			mhz = loopMHz(20000000);
		}
		if(mhz < 280){
			pspLog("clock: the CPU is much slower than it should be, something else is using it:\n");
			logSystemLoad();
			sceKernelDelayThread(200000);
			mhz = setFullClock("start, again");
		}
		pspCpuMHz = mhz;
	}
	sceCtrlSetSamplingCycle(0);
	sceCtrlSetSamplingMode(PSP_CTRL_MODE_ANALOG);

	if(RsEventHandler(rsINITIALIZE, nil) == rsEVENTERROR)
		return FALSE;

	for(i = 1; i < argc; i++)
		RsEventHandler(rsPREINITCOMMANDLINE, argv[i]);

	openParams.width = RsGlobal.maximumWidth;
	openParams.height = RsGlobal.maximumHeight;
	openParams.windowtitle = RsGlobal.appName;

	ControlsManager.MakeControllerActionsBlank();
	ControlsManager.InitDefaultControlConfiguration();

	if(rsEVENTERROR == RsEventHandler(rsRWINITIALIZE, &openParams)){
		pspLog("RenderWare initialisation failed\n");
		RsEventHandler(rsTERMINATE, nil);
		sceKernelExitGame();
		return 0;
	}

	psPostRWinit();
	pspLog("RW initialised\n");

	ControlsManager.InitDefaultControlConfigMouse(MousePointerStateHelper.GetMouseSetUp());

	for(i = 1; i < argc; i++)
		RsEventHandler(rsCOMMANDLINE, argv[i]);

	{
		RwRect r;
		r.x = 0;
		r.y = 0;
		r.w = RsGlobal.maximumWidth;
		r.h = RsGlobal.maximumHeight;
		RsEventHandler(rsCAMERASIZE, &r);
	}

	{
		CFileMgr::SetDirMyDocuments();
#ifdef LOAD_INI_SETTINGS
		int connectedPadButtons = ControlsManager.ms_padButtonsInited;
#endif
		int32 gta3set = CFileMgr::OpenFile("gta3.set", "r");
		if(gta3set){
			ControlsManager.LoadSettings(gta3set);
			CFileMgr::CloseFile(gta3set);
		}
		CFileMgr::SetDir("");
#ifdef LOAD_INI_SETTINGS
		LoadINIControllerSettings();
		if(connectedPadButtons != 0)
			ControlsManager.InitDefaultControlConfigJoyPad(connectedPadButtons);
		SaveINISettings();
		SaveINIControllerSettings();
#endif
	}

	while(TRUE){
		RwInitialised = TRUE;

		pos.x = RsGlobal.maximumWidth * 0.5f;
		pos.y = RsGlobal.maximumHeight * 0.5f;
		RsMouseSetPos(&pos);

		while(!RsGlobal.quit && !FrontEndMenuManager.m_bWantToRestart){
			HandleExit();
			if(ForegroundApp){
				switch(gGameState){
				case GS_START_UP:
					gGameState = GS_INIT_ONCE;
					TRACE("gGameState = GS_INIT_ONCE");
					break;

				case GS_INIT_LOGO_MPEG:
				case GS_LOGO_MPEG:
				case GS_INIT_INTRO_MPEG:
				case GS_INTRO_MPEG:
					gGameState = GS_INIT_ONCE;
					break;

				case GS_INIT_ONCE:
					LoadingScreen(nil, nil, "loadsc0");
					if(!CGame::InitialiseOnceAfterRW())
						RsGlobal.quit = TRUE;
					gGameState = GS_INIT_FRONTEND;
					TRACE("gGameState = GS_INIT_FRONTEND;");
					break;

				case GS_INIT_FRONTEND:
				{
					// Like Liberty City Stories: straight into the last save made
					// or loaded, no menu. Holding L while the game starts shows
					// the main menu instead.
					SceCtrlData cp;
					memset(&cp, 0, sizeof(cp));
					sceCtrlPeekBufferPositive(&cp, 1);
					PcSaveHelper.PopulateSlotInfo();
					extern int pspGetLastSlot(void);
					extern int pspNewestSaveSlot(void);
					int as = pspGetLastSlot();
					if(as < 0 || as >= SLOT_COUNT || Slots[as] != SLOT_OK)
						as = pspNewestSaveSlot();
					bool menuWanted = !!(cp.Buttons & PSP_CTRL_LTRIGGER);
					debug("BOOT last save: slot %d, L %s\n", as + 1, menuWanted ? "held: menu" : "not held");
					if(as >= 0 && Slots[as] == SLOT_OK && !menuWanted){
						autoLoadSlot = as + 1;
						gGameState = GS_INIT_PLAYING_GAME;
						TRACE("gGameState = GS_INIT_PLAYING_GAME;");
						break;
					}
					LoadingScreen(nil, nil, "loadsc0");
					FrontEndMenuManager.m_bGameNotLoaded = true;
					CMenuManager::m_bStartUpFrontEndRequested = true;
					gGameState = GS_FRONTEND;
					TRACE("gGameState = GS_FRONTEND;");
					break;
				}

				case GS_FRONTEND:
					RsEventHandler(rsFRONTENDIDLE, nil);
					if(!FrontEndMenuManager.m_bMenuActive || FrontEndMenuManager.m_bWantToLoad){
						gGameState = GS_INIT_PLAYING_GAME;
						TRACE("gGameState = GS_INIT_PLAYING_GAME;");
					}
					if(FrontEndMenuManager.m_bWantToLoad){
						InitialiseGame();
						FrontEndMenuManager.m_bGameNotLoaded = false;
						gGameState = GS_PLAYING_GAME;
						TRACE("gGameState = GS_PLAYING_GAME;");
						pspCpuMHz = setFullClock("game start");
					}
					break;

				case GS_INIT_PLAYING_GAME:
					InitialiseGame();
					FrontEndMenuManager.m_bGameNotLoaded = false;
					if(autoLoadSlot){
						// load the save like the menu does (restart + load)
						CheckSlotDataValid(autoLoadSlot - 1);	// sets the file name to load
						FrontEndMenuManager.m_bWantToLoad = true;
						FrontEndMenuManager.m_bWantToRestart = true;
						autoLoadSlot = 0;
						debug("BOOT restarting to load the save\n");
					}
					gGameState = GS_PLAYING_GAME;
					TRACE("gGameState = GS_PLAYING_GAME;");
					pspCpuMHz = setFullClock("game start");
					break;

				case GS_PLAYING_GAME:
				{
					if(RwInitialised){
						// 30 fps on the vblank grid: a new frame every second
						// vblank (60 Hz screen), so frames are evenly spaced
						static unsigned int lastVcount;
						unsigned int v = sceDisplayGetVcount();
						if(v - lastVcount >= (pspTune.fpsTarget == 20 ? 3u : 2u)){
							lastVcount = v;
							pspFrameStartUs = sceKernelGetSystemTimeLow();
							pspFrameStartRun = pspMainRunUs();
							RsEventHandler(rsIDLE, (void *)TRUE);
						}else
							sceDisplayWaitVblankStart();	// sleep until the next vblank
					}
					break;
				}
				}
			}else{
				if(RwCameraBeginUpdate(Scene.camera)){
					RwCameraEndUpdate(Scene.camera);
					ForegroundApp = TRUE;
					RsEventHandler(rsACTIVATE, (void *)TRUE);
				}
			}
		}

		RwInitialised = FALSE;
		FrontEndMenuManager.UnloadTextures();
		if(!FrontEndMenuManager.m_bWantToRestart)
			break;

		CPad::ResetCheats();
		CPad::StopPadsShaking();
		pspStep = "restart: music off";
		DMAudio.ChangeMusicMode(MUSICMODE_DISABLE);
		CTimer::Stop();

		if(FrontEndMenuManager.m_bWantToLoad){
			// (each step is written to the log at once: a save that doesn't
			// load shows where it stopped)
			pspStep = "restart: loading a save, shutting the game down"; pspLog("restart: loading a save, shutting the game down\n"); pspLogFlush();
			CGame::ShutDownForRestart();
			pspStep = "restart: shut down, starting again"; pspLog("restart: shut down, starting again\n"); pspLogFlush();
			CGame::InitialiseWhenRestarting();
			pspStep = "restart: started, music back on"; pspLog("restart: started, music back on\n"); pspLogFlush();
			DMAudio.ChangeMusicMode(MUSICMODE_GAME);
			LoadSplash(GetLevelSplashScreen(CGame::currLevel));
			pspStep = "restart: done"; pspLog("restart: done\n"); pspLogFlush();
			FrontEndMenuManager.m_bWantToLoad = false;
		}else{
			if(gGameState == GS_PLAYING_GAME)
				CGame::ShutDown();
			CTimer::Stop();
			if(FrontEndMenuManager.m_bFirstTime == true){
				gGameState = GS_INIT_FRONTEND;
				TRACE("gGameState = GS_INIT_FRONTEND;");
			}else{
				gGameState = GS_INIT_PLAYING_GAME;
				TRACE("gGameState = GS_INIT_PLAYING_GAME;");
			}
		}

		FrontEndMenuManager.m_bFirstTime = false;
		FrontEndMenuManager.m_bWantToRestart = false;
	}

	if(gGameState == GS_PLAYING_GAME)
		CGame::ShutDown();

	DMAudio.Terminate();
	_psFreeVideoModeList();
	RsEventHandler(rsRWTERMINATE, nil);
	RsEventHandler(rsTERMINATE, nil);

	sceKernelExitGame();
	return 0;
}

#endif

// sinf/cosf with big arguments (game timers in ms turned into angles) go
// through newlib's slow exact range reduction; reduce them here first,
// the lost precision doesn't matter for those
extern "C" float __real_sinf(float);
extern "C" float __real_cosf(float);
static inline float
pspReduceAngle(float x)
{
	if(x > 100.0f || x < -100.0f){
		const float twoPi = 6.28318530718f;
		x -= twoPi * (float)(int)(x * (1.0f/twoPi));
	}
	return x;
}
extern "C" float __wrap_sinf(float x) { return __real_sinf(pspReduceAngle(x)); }
extern "C" float __wrap_cosf(float x) { return __real_cosf(pspReduceAngle(x)); }




// the save's description in the PSP's save list, like Liberty City Stories:
// island, place, day and money, how far the game is
#include "Stats.h"
#include "Zones.h"
void
pspSaveDetail(char *out, int size)
{
	char place[48] = "";
	CPlayerPed *player = FindPlayerPed();
	if(player){
		CVector pos = player->GetPosition();
		CZone *z = CTheZones::FindSmallestZonePositionType(&pos, ZONE_DEFAULT);
		wchar *name = z ? z->GetTranslatedName() : nil;
		int n = 0;
		for(; name && name[n] && n < (int)sizeof(place)-1; n++){
			if(name[n] >= 128){	// the save list only shows plain letters
				n = 0;
				break;
			}
			place[n] = (char)name[n];
		}
		place[n] = '\0';
		// zone names are in capitals: "PORTLAND HARBOUR" -> "Portland Harbour"
		for(int i = 1; i < n; i++)
			if(place[i-1] != ' ' && place[i] >= 'A' && place[i] <= 'Z')
				place[i] += 'a' - 'A';
	}
	const char *island = CGame::currLevel == LEVEL_INDUSTRIAL ? "Portland" :
		CGame::currLevel == LEVEL_COMMERCIAL ? "Staunton Island" :
		CGame::currLevel == LEVEL_SUBURBAN ? "Shoreside Vale" : "Liberty City";
	float progress = CStats::TotalProgressInGame > 0 ? 100.0f * CStats::ProgressMade / CStats::TotalProgressInGame : 0.0f;
	snprintf(out, size, "%s.\n%s%s\nDay %d, $%d.\n%.1f%% complete.",
		island, place, place[0] ? "." : "", (int)CStats::DaysPassed + 1,
		(int)CWorld::Players[CWorld::PlayerInFocus].m_nMoney, progress);
}
