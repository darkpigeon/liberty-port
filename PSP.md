# GTA III for the Sony PSP (liberty-port `psp` branch)

A native PSP build of this re3 fork. The game code is compiled for the PSP's
Allegrex CPU and draws with the PSP's graphics chip (the GE) through a PSP
backend for librw (`vendor/librw/src/psp`). Sound effects, radio, cutscene
music and mission speech go through the PSP's audio hardware; the MP3 streams
are decoded by its Media Engine.

The PSP backend, platform layer, audio backend, texture converter and most of
the performance work come from [reVC-psp](https://github.com/PSPNATIVEPORTS/reVC-psp)
by PSPNATIVEPORTS (Vice City on the PSP), adapted here to GTA III and to this
fork's code. See [Credits](#credits).

**No game files are included.** You need your own copy of GTA III for PC.

> [!WARNING]
> This port builds, but it hasn't been tested on a PSP or in an emulator yet.
> Expect problems. Please report them with the log file (see [Testing](#testing)).

## What you need

- A PSP-2000, PSP-3000, PSP Go or PSP Street (E1000) that runs homebrew (custom
  firmware such as ARK-4, PRO or ME). The PSP-1000 (32 MB) needs the
  `EBOOT-PSP1000` build and is less likely to run well.
- Your GTA III PC folder. It is only read; the converter never changes it.
- `EBOOT.PBP` and the converter, from the GitHub Actions artifacts or built
  yourself (see [Building](#building)):
  - `EBOOT` is for the PSP-2000/3000/Go/Street, `EBOOT-PSP1000` for the PSP-1000;
  - `GTA3PSPConverter-windows` has `GTA3PSPConverter.exe` (a window),
    `pspconv.exe` (command line) and the `gamefiles` folder they need next to
    them; `pspconv-linux` is the command line version for Linux.
- About 250 MB free on the Memory Stick, or about 1.2 GB with radio and speech.

## Converting the game

The converter makes, from your GTA III folder, either a **game folder** to copy
to `PSP/GAME/` or an **ISO or CSO** disc image to put in `ISO/`. It:

- turns every texture (loose `.txd` files and the ones in `gta3.img`) into the
  GE's format: shrunk to the size you choose, 4 or 8 bit palettes, swizzled.
  Fonts, menus, loading screens, the radar map and weapons are shrunk at most
  2x so they stay readable;
- makes the models (`.dff`) ready for the GE (vertex buffers and, for people,
  skinning batches the PSP draws directly), so they load faster and take
  less memory;
- makes the collision files (`models/coll/*.col`) compact (16-bit vertices),
  about half their size;
- turns the animations (`anim/ped.ifp` and the cutscenes in `anim/cuts.img`)
  into the delta streams the game plays from (see below), about a quarter of
  their size;
- rebuilds `models/gta3.img` (and `anim/cuts.img`, and any other `.img`) with
  those files;
- with sound, makes `AUDIO/SFX.ADP`: the sound effects already in the 4-bit
  ADPCM the game keeps them in (a quarter of `SFX.RAW`, nothing to encode
  while loading);
- copies the rest the game reads (`anim`, `data`, `models`, `TEXT`, `txd`) with
  this repository's `gamefiles` over it (menu texts, button pictures, fonts).

`main.scm` is copied as it is: the converter changes no script.

### Animations

Every PSP build keeps animations the way the Dreamcast port
([dca3-game](https://github.com/Bruceleeto/dca3-game)) does: each bone's key
frames are a stream of small changes from one frame to the next (rotations as
three 16-bit angles, positions in 1/128 m, times in 1/256 s, about 3 bytes a
key frame instead of 20 or 32), played straight from that stream; no
animation is ever unpacked in memory. The converter writes them in that
format (`ANPV`, the same bytes as dca3-game's `animtool`). Animation files
that weren't converted still work: the game encodes them the same way while
they load, which takes a little longer.

### With the window (Windows)

Start `GTA3PSPConverter.exe` (keep the `gamefiles` folder next to it):

1. **Your GTA III folder**: Browse to the folder with `gta3.exe`.
2. **Output**: a game folder, an ISO file or a CSO file (compressed ISO).
   For an ISO or CSO also choose the `EBOOT.PBP` that goes in (the one for
   your PSP model; one next to the converter is picked up by itself).
3. **PSP model**: PSP-2000/3000/Go/Street or PSP-1000.
4. **Texture size**: original, 2x smaller (default) or 4x smaller. **World
   textures with 16 colours** halves their memory (people, vehicles and
   weapons keep 256).
5. **Sound**: none, sound effects only, or everything (radio, cutscene music,
   speech: about 1 GB).
6. **Models ready for the PSP** (on by default; needs this branch's EBOOT).

Press **Convert** and wait for "Done" in the log.

### From the command line (Windows or Linux)

```
pspconv <GTA III folder> <output folder> [lite] [low] [options]
pspconv <GTA III folder> <gta3.iso or gta3.cso> --eboot <EBOOT.PBP> [lite] [low] [options]

  lite                 for the PSP-1000
  low                  world textures with 16 colours
  --size original|half|quarter   texture size (default: half)
  --audio none|sfx|all           sound (default: none)
  --no-native-models   leave the models in the PC format
  --extras <folder>    the gamefiles folder (default: next to pspconv);
                       --extras none to leave it out
  --iso, --cso         the image's kind whatever the output's name ends with
```

For example `pspconv "C:\Games\GTA3" "D:\GTA3" --audio all`, or
`pspconv ~/gta3 gta3.cso --eboot EBOOT.PBP low --audio sfx`.

### On the PSP

**Game folder:** copy the output folder's contents and `EBOOT.PBP` into a
folder in `PSP/GAME/` on the Memory Stick, for example `PSP/GAME/GTA3/`:

```
PSP/GAME/GTA3/
    EBOOT.PBP
    anim/
    AUDIO/          (with sound)
    data/
    models/
    TEXT/
    txd/
```

**ISO or CSO:** put the file in `ISO/` on the Memory Stick and start it from
Game > Memory Stick with a CFW that starts ISOs. The PSP-2000/3000/Go build
needs the extra memory, which a CFW only gives an ISO when asked: turn on
"Use Extra Memory" (ARK-4) or "Force High Memory Layout" (PRO). Started from
an ISO, the game keeps `psp_settings.txt`, `re3_log.txt` and its menu settings
in `PSP/SAVEDATA/RE3000001SYS` ("Settings and log" in Saved Data), since the
disc can't be written.

Start it from the XMB with plugins off. The game sets the CPU to 333 MHz
itself.

## Controls

The PSP has one stick and two shoulder buttons, so the PS2 buttons it lacks
are on the d-pad and on L combinations, similar to Liberty City Stories.

| PSP | On foot | In a vehicle |
|---|---|---|
| Analog nub | Move | Steer |
| Cross | Sprint | Accelerate |
| Square | Jump | Brake / reverse |
| Circle | Attack / fire | Drive-by / vehicle weapon |
| Triangle | Enter vehicle | Exit vehicle |
| R | Target / aim (hold) | Handbrake |
| L | Camera behind the player | - |
| L + nub | Turn the camera around the player (stays until you press L alone) | Look left / right / behind |
| L + R | Look behind | - |
| D-pad left / right | Previous / next weapon, change target | Previous / next radio station (tank, fire truck: turret) |
| D-pad up | - | Sub-mission (taxi, vigilante, ...) |
| D-pad down | - | Horn / siren |
| Select | Camera mode | Camera mode |
| Start | Pause menu | Pause menu |

The sniper rifle, rocket launcher and first-person M16 use a steadier aim on
the nub: small pushes move slowly for precise shots.

In menus the d-pad moves, Cross selects and Triangle goes back (on the pause
menu: back to the game). HOME quits.

**Map and GPS:** on the pause menu map, the d-pad or nub moves the map, R zooms in,
L zooms out and Cross sets or removes a waypoint. While
driving, the road route to the waypoint (or, during a mission, to the mission
blip) is drawn on the radar and on the map.

**Cheat menu:** hold L + R and press Select (in game, not in cutscenes). Up /
down chooses, left / right picks the car (L / R: 10 at a time), Cross applies,
Circle closes. Health and armour, clear the wanted level, all weapons, money
and a car spawner.

## Saves

- Saves go into the PSP's **Saved Data Utility** (`PSP/SAVEDATA/RE3000001SLOT1`
  to `SLOT8`) with an icon and a description, so you can copy, back up or delete
  them from the XMB. The game keeps a working copy in `userfiles/`.
- The game starts straight into the save you made or loaded last. Hold **L**
  while it starts to get the main menu instead.
- **PC saves:** make a folder `pc_saves` next to `EBOOT.PBP` and copy your PC
  saves (`GTA3sf1.b` to `GTA3sf8.b`, from `Documents\GTA3 User Files`) into
  it. On the next start `GTA3sfN.b` goes into slot N, replacing what was there,
  and is renamed `GTA3sfN.b.imported`.

## Settings (`psp_settings.txt`)

The game writes `psp_settings.txt` next to `EBOOT.PBP` (from an ISO: in
`PSP/SAVEDATA/RE3000001SYS`) on its first start. Edit it on the PC (or delete
it for the defaults) and start the game again.

| Setting | Default | Meaning |
|---|---|---|
| `draw_distance` | 450 | The furthest the world is drawn, in metres. With `auto_quality` on it's the upper limit. |
| `min_draw_distance` | 400 | The shortest draw distance `auto_quality` may use. |
| `auto_quality` | 1 | Holds the frame rate: when frames get slow, low detail models come in sooner, then the draw distance shrinks, then people and cars thin out. 0 = fixed settings. |
| `lod_scale` | 0.60 | How far detailed models are kept before the low detail ones. |
| `ped_density` | 1.00 | Amount of people (0 - 2). |
| `car_density` | 0.90 | Amount of traffic (0 - 2). |
| `shadows` | 1 | 0 off, 1 player and cars, 2 everything. |
| `particles` | 0 | 0 half the smoke and sparks (and no blowing paper), 1 all. |
| `detail_water` | 0 | 1 = the PC's wavy water near the camera. |
| `car_reflections` | 0 | 1 = shiny reflections on cars. |
| `colour_filter` | 2 | 0 off, 1 PC, 2 LCS style, 3 PS2. |
| `motion_blur` | 1 | With Trails on in the menu, extra trails when driving fast, like LCS. 2 = stronger, 0 = none (only the PC game's trails). With Trails off there are no trails at all. |
| `fps_target` | 30 | 30 or 20. |
| `fast_hud` | 1 | Builds the HUD every other frame (saves 2-3 ms per frame). |
| `audio` | 1 | 0 = no sound. |
| `music` | 1 | 0 = sound effects only (no radio, cutscene music or speech). |
| `audio_rate` | 16000 | Output rate: 11025, 16000, 22050 or 44100. |
| `sfx_cache_kb` | 3072 | Memory for sound effects. |
| `near_clip` | 1.25 | Camera near plane in metres (higher = less flicker far away). |
| `road_bias`, `decal_bias` | 6, 3 | Keep distant roads and ground decals from flickering (0 = off). |
| `sfx_adpcm` | 1 (PSP-1000), 0 | 1 = sound effects and speech kept as 4-bit ADPCM: a quarter of the memory. Read from `SFX.ADP` when the converter made it. |
| `music_buffer_ms` | 1000 (500 on the PSP-1000) | How much decoded radio and speech each stream keeps ahead (500 - 3000). |
| `chase_sounds` | 0 | 1 = lighter sounds while a police or emergency siren is near (only the nearest siren, fewer engines, voices and background loops). |
| `chase_sound_limit` | 12 | The most sounds at once while you're wanted (level 2 and up); 0 = no limit. |
| `dead_body_limit` | 12 | The most dead people lying around; past that the oldest random ones fade out (0 = no limit). |
| `car_reflections_distance` | 45 | With `car_reflections`, how far (metres) cars get reflections. |
| `ram_counter` | 0 | 1 = memory in use shown at the top left. |
| `crash_log` | 0 | 1 = write `re3_log.txt` and, after a crash, `re3_crash.txt` (as with `autostart.txt`). |

If the game is slow, lower `min_draw_distance` first (300, then 200), then the
densities.

## Testing

If a file named `autostart.txt` exists next to `EBOOT.PBP` (its contents don't
matter), the game writes `re3_log.txt` (timings, memory, loading steps) and,
after a crash, `re3_crash.txt` with the registers and stack. Attach those when
you report a problem.

## Building

```
# PSP toolchain: https://github.com/pspdev/pspdev
psp-cmake -S . -B build-psp -DCMAKE_BUILD_TYPE=Release
cmake --build build-psp                     # -> build-psp/src/EBOOT.PBP
# PSP-1000 (32 MB): add -DRE3_PSP_LITE=ON

# the converter: pspconv everywhere, GTA3PSPConverter.exe (the window) on
# Windows (Visual Studio or MinGW)
cmake -S utils/pspconv -B build-pspconv -DCMAKE_BUILD_TYPE=Release
cmake --build build-pspconv --config Release

# the converter's test, on a pretend game folder (no game files needed)
sh tools/tests/converter/run.sh
```

The `Build PSP EBOOT` workflow builds the EBOOT (normal and PSP-1000), the
converter for Windows (window, command line and `gamefiles`) and Linux, and
runs the converter's test on every push to `master` and `psp`.

Where things are:

- `vendor/librw/src/psp`: the GE renderer (native palettized textures,
  instanced geometry with CPU clipping, VFPU matrices, motion blur trails,
  the HUD replay used by `fast_hud`). librw is kept in the tree on this branch
  because of its PSP hooks.
- `src/skel/psp`: platform layer (main loop on the vblank, controller,
  memory guard, `psp_settings.txt`, auto quality, saves, cheat menu, GPS,
  crash catcher in `crashprx/`).
- `src/audio/sampman_psp.cpp`: the mixer, the sound effect cache and the
  stream decoder (WAV PCM and IMA ADPCM, MP3 on the Media Engine).
- `src/core/config.h`, section "Sony PSP": pool sizes, streaming memory and
  the PC features turned off.
- Game-side changes are under `#ifdef PSP`.
- Program size (it comes out of the same memory as the heap): the PSP builds
  drop unused functions at link time (`-ffunction-sections`, `--gc-sections`),
  leave out librw's PS2, Xbox, OpenGL and PNG code, and read `re3.ini` with
  stdio rather than C++ streams. The PSP-1000 build compiles the game logic
  for size and keeps the speed options for the renderer, collision, maths,
  animation, entities, vehicles, world and camera code (`src/CMakeLists.txt`).
- `res/psp`: the XMB pictures. Put your own `ICON0.PNG`, `PIC1.PNG` (and
  optionally `ICON1.PMF`, `SND0.AT3`) in `res/psp-art` to use them instead.

## Known limitations

- Untested on hardware: see the warning at the top.
- The data must be converted with the converter. Unconverted PC data is slow
  and runs out of memory; PS2 and Xbox data can't be read on the PSP at all.
- Objects pop in instead of fading in (saves a lot of CPU).
- No intro movies; no replays; no screen effects that need a copy of the screen.
- The frame is drawn once per logical frame (30 fps), so this fork's frame
  interpolation is off on the PSP.

## Credits

- **[reVC-psp](https://github.com/PSPNATIVEPORTS/reVC-psp) by PSPNATIVEPORTS**
  (mrxenginner and the reVC contributors): the PSP librw backend, platform
  layer, audio backend, the converter and the PSP optimizations this port is
  built from, including the work of its `dca3-optimizations` branch (which
  draws on [dca3-game](https://github.com/Bruceleeto/dca3-game), the Dreamcast
  port). Their code is under its own MIT-style licence (`LICENSE.md` in that
  repository).
- **re3 / reVC team**: the reverse-engineered GTA III source.
- **hezkore**: the hez-gta-re3 fork this repository is based on.
- **librw** by aap: the RenderWare replacement, extended with a PSP backend.
- **pspdev**: the PSP toolchain and SDK.
- GTA III © Rockstar Games. Not affiliated with Rockstar Games or Take-Two
  Interactive. No game data is included; you need to own the game.
