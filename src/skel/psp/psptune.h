#pragma once

// Performance settings for the PSP port.
// Defaults are tuned for a stable 30 fps on a PSP-2000/3000; they can be
// changed without rebuilding in psp_settings.txt in the game folder.
struct PspTune
{
	float drawDistance;	// max far clip in metres (PC is ~1000+)
	float lodScale;		// multiplies model draw distances (PC default 1.2)
	float pedDensity;	// multiplies pedestrian density
	float carDensity;	// multiplies traffic density
	int shadows;		// 0 none, 1 player + cars only, 2 all
	int particles;		// 0 reduced, 1 full
	int detailWater;	// 0 flat water only, 1 PC wavy water near camera
	int vsync;		// wait for vblank when presenting
	int showFps;		// debug line in the log every 60 frames
	int carReflections;	// environment map shine on cars
	float groundFix;	// split world triangles bigger than this (metres), 0 = off
	int audio;		// sound on/off
	int music;		// radio, cutscene and mission speech (mp3 streams)
	int sfxCacheKB;		// memory for sound effects
	float nearClip;		// camera near plane (PC 0.9), further = less depth flicker
	int roadDepthBias;	// depth units roads are pulled towards the camera
	int decalDepthBias;	// same for alpha blended geometry (markings, shadows)
	int audioRate;		// 44100 or 22050 (less CPU)
	int autoQuality;	// lower the draw distance when the game can't hold 30 fps
	float minDrawDistance;	// lowest it goes
	int fpsTarget;		// 30 or 20
	int halfRateHud;	// 1: HUD built every other frame (replayed in between)
	int fpsCounter;		// 1: "FPS : 30" at the bottom right of the screen
	int colourFilter;	// 0 off, 1 PC (flat tint), 2 LCS (PS2 brightness, half its tint), 3 PS2 (exact console filter)
	int motionBlur;		// 0 off, 1 LCS-like trails when driving fast, 2 stronger
	int sfxAdpcm;		// 1: sound effects and speech kept as 4-bit ADPCM (a quarter of the memory)
	int ramCounter;		// 1: memory in use at the top left of the screen
	int musicBufferMs;	// decoded music/speech each stream keeps ahead (memory: 64 KB a second at 16 kHz)
	int batchDiscOrder;	// testing aid: 1 = batch loads in disc order (the old way), 0 = biggest file first
	int malibuThin;		// (unused in GTA III: the reVC port's Malibu crowd setting)
};

extern PspTune pspTune;
// memory the sound effects cache takes: sfx_cache_kb is what it holds as
// plain 16-bit samples, ADPCM takes 68 bytes for every 128 samples (256 bytes)
static inline int pspSfxCacheMemKB(void) { return pspTune.sfxAdpcm ? pspTune.sfxCacheKB * 68 / 256 : pspTune.sfxCacheKB; }
extern float pspDynDrawDistance;	// draw distance in use (auto quality)
// Draw distance for cutscenes, apart from draw_distance (fixed, no setting):
// in use from the script's START_CUTSCENE to its CLEAR_CUTSCENE (or the
// cutscene's data deleted on a restart). The far clip is never more than
// the time cycle's either.
#ifdef PSP_LITE
#define PSP_CUTSCENE_DRAW_DISTANCE (500.0f)
#else
#define PSP_CUTSCENE_DRAW_DISTANCE (800.0f)
#endif
// (a struct: the small-data area is full)
struct PspCutsceneDraw {
	bool on;
	int pad[3];
};
extern PspCutsceneDraw pspCutsceneDraw;
void pspCutsceneDrawDistance(bool on);	// START_CUTSCENE / CLEAR_CUTSCENE
void pspCutsceneCleared(void);	// CLEAR_CUTSCENE: models let go of unloaded, the emergency reserve taken back if used (psp.cpp)
void pspScriptReleasedModel(int32 id);	// mark_model_as_no_longer_needed / unload_special_character
void pspStartAfterRelease(const char *why, bool unloadForReserve = false);
void pspRefillStreets(const char *why);
// during that refill: the traffic's count (random cars with a driver, random
// pedestrians on foot) the caps compare with, instead of the game's counts
// (which have parked and empty cars, and the script's characters); -1: off
extern int pspRefillCars, pspRefillPeds;
// counted for the PROF chase line (psp.cpp), cleared every 60 frames:
// chase route searches (CarCtrl.cpp) and the cycles they took, the ones a
// reused route saved; collision triangles of the other model looked at
// (Collision.cpp), triangles looked at to lay shadows (Shadows.cpp)
extern uint32 pspRouteSearches, pspRouteReused, pspRouteCycles, pspColTris, pspShadowTris;
int pspRefillAddCars(int have, int want);	// CarCtrl.cpp: up to 100 tries, the cars added
int pspRefillAddPeds(int have, int want);	// Population.cpp: up to 100 tries, the people added	// CLEAR_CUTSCENE, leaving an interior: people and traffic all at once when their models are back (psp.cpp)	// SET_AREA_VISIBLE, respawn, loaded save (and CLEAR_CUTSCENE): the same for 5 s
float pspDrawDistanceNow(void);	// the one in use now: cutscene or pspDynDrawDistance
extern float pspDynLodScale;	// lod scale in use
extern float pspDynDensity;	// people/traffic multiplier in use (auto quality, 0.6 - 1)
extern float pspDynDetail;
extern int pspFpsShown;	// frames per second for the on-screen counter	// share of lod_scale in use (auto quality, 0.6 - 1)

void pspLoadTune(void);
int pspMemFailureCount(void);	// failed allocations so far (psp.cpp)
// characters (peds, the player included) drawn: this frame, and over the
// WHERE line's window (CPed::Render counts, psCameraShowRaster sums up)
struct PspPedDraws {
	int frame, sum, max, frames;
	// per ped pool slot: the frame it was last drawn, and when it was last
	// logged as not drawn (and why) for the "character not drawn" lines
	uint32 drawnFrame[NUMPEDS], loggedFrame[NUMPEDS];
	uint8 loggedWhy[NUMPEDS];
	// animation (CWorld::Process, summed over the PROF window): characters
	// animated on screen, posed, pose skipped; frames in crowd mode
	int animated, posed, skipped, crowdFrames, animFrames;
	uint32 geWaitMark;	// GE wait counter at the last PROF lines
	uint32 clearSince;	// frame the screen was last faded or a menu up (not-drawn check)
	// Skeletons (CPed::PreRender): the bones' matrices are rebuilt only when
	// the pose or the ped's place changed. Per ped pool slot: the frame its
	// pose was last made / last skipped (CWorld::Process), the frame its
	// skeleton was last rebuilt, for which clump and at which matrix
	uint32 posedFrame[NUMPEDS], skippedFrame[NUMPEDS], skelFrame[NUMPEDS];
	void *skelClump[NUMPEDS];
	float skelMatrix[NUMPEDS][12];
	// over the PROF window: skeletons rebuilt, kept; time rebuilding (us)
	int skelRebuilt, skelKept;
	uint32 skelUs;
};
extern PspPedDraws pspPedDraws;
extern uint32 pspSceneKindUs[4], pspSceneKindN[4];	// PROF scene by kind (Renderer.cpp)
// PROF vehicles drawn (CRenderer::RenderOneNonRoad): cars drawn, the people
// sitting in them drawn; time on the people, the body (its shine included),
// the see-through parts (windows) and the shine (body and windows)
struct PspVehDraw { uint32 cars, people, peopleUs, bodyUs, alphaUs, shineUs; };
extern PspVehDraw pspVehDraw;
int pspStreamingBudget(void);	// bytes for streamed models
void pspMemMark(const char *what);	// logs heap use
void pspTxdToVram(int slot, const char *what);	// a loaded TXD's textures into the free VRAM (psp.cpp)
void pspMeasureFixedData(int step);	// PSP-1000: measures the fixed game data while loading (psp.cpp)
void pspMakeRoomForMenu(void);	// free/defragment heap before loading pause menu TXDs (psp.cpp)
void pspSetMenuLoading(bool on);	// allow memFailed street release while loading menu TXDs (psp.cpp)
int pspSfxCacheUsedKB(void);
extern int pspChaseSounds;	// chase_sounds in psp_settings.txt (psp.cpp)
extern int pspDeadBodyLimit;	// dead_body_limit in psp_settings.txt (psp.cpp)
extern int pspMergeLogicSteps;	// merge_logic_steps in psp_settings.txt (psp.cpp)
extern int pspFarCharacterAnim;	// far_character_anim in psp_settings.txt (psp.cpp)
extern unsigned int pspMergedSteps;	// game steps merged (two in one), for the log
void pspLimitDeadBodies(void);	// every frame (Population.cpp)
extern int pspChaseSoundLimit;	// chase_sound_limit in psp_settings.txt (psp.cpp)
extern int pspSoundLimitNow;	// that, while wanted 2+ (AudioLogic.cpp)
extern uint32 pspSoundLimitFrames;	// frames with it, for the PROF audio line
extern bool pspChaseQuiet;	// lighter sounds now: a siren is near (AudioLogic.cpp)
extern uint32 pspChaseQuietFrames;	// frames with them, for the PROF audio line
void pspChaseSoundsUpdate(void);
extern uint32 pspAudioGameUs;	// DMAudio.Service's time on the game thread (main.cpp)
void pspAudioProfLine(uint32 gameUs, int frames);	// the PROF audio line (sampman_psp.cpp)	// sound effects in the cache (sampman_psp.cpp)
int pspSfxCacheFlush(void);	// drop the effects that aren't playing, KB freed (sampman_psp.cpp)
void *pspTryMalloc(size_t size);
int pspHeapUsedKB(void);	// memory in use / the heap's size (psp.cpp)
int pspHeapSizeKB(void);
void pspRamCounterDraw(void);	// the on-screen memory counter (pspcheats.cpp)	// malloc that just fails when there's no room (psp.cpp; free() it)

// Frame profiler (ms per frame in re3_log.txt), slots:
//  0 process 1 renderlist 2 scene 3 effects 4 2d 5 menus 6 endframe 7 horizon
//  8 roads 9 world 10 water 11 fading/boats 12 shadows 13 coronas 14 particles 15 other fx
// 16 streaming 17 scripts 18 population 19 world process 20 camera/rest 21 misc updates
// 24 motion blur/colour filter 25 hud 26 radar 27 messages/other 2d 28 fonts
// 29 alpha list insertion 30 cutscene/menu/pads (before streaming) 31 animations
// 22 ProcessControl 23 collision (22, 23, 31: parts of 19)
#define PSPPROF_SLOTS 32
extern unsigned int pspProf[PSPPROF_SLOTS];
unsigned int pspTimeUs(void);
#define PSPPROF_DECL unsigned int pspT_ = pspTimeUs()
extern volatile int pspLastLap;	// the frame part that finished last (freeze watchdog)
// a part of a frame over half a second: logged (and written out) at once,
// with its name, by the thread that ran it (psp.cpp)
void pspProfSlow(int n, unsigned int us);
#define PSPPROF_SLOW_US 500000

// PROF peds (every 60 frames in re3_log.txt): what many characters in a
// fight cost. Times in microseconds, counts of calls; summed over 60 frames.
struct PspPedProf {
	unsigned int peds, vehicles, others;	// moving entities processed (sum over the frames)
	unsigned int pedCtrlUs, vehCtrlUs, otherCtrlUs;	// ProcessControl by kind
	unsigned int pedColUs, vehColUs, otherColUs;	// first collision pass by kind
	unsigned int pedCtrlMaxUs; int pedCtrlMaxState, pedCtrlMaxModel;	// the slowest single ped
	unsigned int losCalls, losUs;	// CWorld::ProcessLineOfSight
	unsigned int clearCalls, clearUs;	// CWorld::GetIsLineOfSightClear
	unsigned int fireCalls, fireUs;	// CWeapon::FireInstantHit (a bullet)
	unsigned int scanCalls, scanUs;	// CPed::ScanForThreats
	unsigned int bulletsUs;	// CBulletInfo::Update (bullets in flight)
	unsigned int fighting;	// peds in an attack or fight state (sum over the frames)
	// the moving vehicles by who made them: 0 the player's, 1 random traffic,
	// 2 the mission's, 3 parked (car generators), 4 permanent or other
	unsigned int vehBy[5], vehByUs[5];
	unsigned int vehStill, vehStillUs;	// of all of them: standing still (not driven, no speed)
	unsigned int vehWrecked, vehPolice;	// wrecked ones; police cars, any maker
	// the peds by who owns them: 0 random (CharCreatedBy RANDOM_CHAR: street
	// people, gangs, wanted-level police...), 1 the mission's (MISSION_CHAR)
	unsigned int pedBy[2], pedByUs[2];
	unsigned int pedCops, pedCopsUs;	// police on foot, any owner
	unsigned int animNear, animFar, animFarSkipped;	// ped skeletons: near, far and animated, far and left for now
	unsigned int animInCar, animInCarUs, animInCarFar;	// skeletons of people sitting in a vehicle animated, time; of them beyond 25 m (not drawn)
	unsigned int carLooks, carLooksWaited;	// "can I hit the car" tests (PedAI.cpp): made, put off to a later step
};
extern PspPedProf pspPedProf;
// the code that asks for line of sight tests (World.cpp)
#define PSP_LOS_SITES 12
struct PspLosSite { uintptr addr; unsigned int calls, us; };
extern PspLosSite pspLosSites[PSP_LOS_SITES];
struct PspLosTimer {
	void *addr; unsigned int t0;
	PspLosTimer(void *a) : addr(a), t0(pspTimeUs()) {}
	~PspLosTimer();
};
// times a function: one more call and its time added
struct PspTimed {
	unsigned int *calls, *us, t0;
	PspTimed(unsigned int &c, unsigned int &u) : calls(&c), us(&u), t0(pspTimeUs()) {}
	~PspTimed() { ++*calls; *us += pspTimeUs() - t0; }
};
#define PSPPROF_LAP(n) do { unsigned int t_ = pspTimeUs(); unsigned int d_ = t_ - pspT_; pspProf[n] += d_; pspT_ = t_; pspLastLap = (n); \
	if(d_ > PSPPROF_SLOW_US) pspProfSlow(n, d_); } while(0)
