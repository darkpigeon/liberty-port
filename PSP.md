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
  firmware such as ARK-4, PRO or ME). The PSP-1000 (32 MB) needs the `lite`
  build and lite data, and is less likely to run well.
- Your GTA III PC folder.
- `EBOOT.PBP` and `pspconv` (from the GitHub Actions artifacts, or built
  yourself, see [Building](#building)). The `EBOOT` artifact is for the
  PSP-2000/3000/Go/Street, `EBOOT-PSP1000` for the PSP-1000 (use it with data
  converted with `pspconv ... lite`).
- About 350 MB free on the Memory Stick, or about 1.2 GB with radio and speech.

## Setting it up

1. **Make a working copy** of your GTA III folder, for example `C:\GTA3-PSP`.
   Everything below happens in the copy.
2. **Add the re3 files:** copy everything in this repository's `gamefiles`
   folder into the copy and overwrite (menu texts, button pictures, fonts).
3. **Convert the data** with pspconv:
   ```
   pspconv "C:\GTA3-PSP" "C:\GTA3-PSP-out"
   ```
   It writes PSP versions of `models\gta3.img` and `gta3.dir` and of every
   loose `.txd` in `models`, `models\generic` and `txd`. Textures are shrunk
   (128 px for the world), turned into 4 or 8 bit palettes and swizzled the way
   the GE reads them fastest. A third word changes the output:
   `low` (world textures with 16 colours, half the texture memory),
   `lite` (PSP-1000) or a number (world texture size, for example `64`).
4. **Make the game folder** on the Memory Stick, for example
   `PSP/GAME/GTA3/`, and put in it:
   - `EBOOT.PBP`;
   - from `C:\GTA3-PSP`: `anim`, `data`, `models`, `TEXT`;
   - from `C:\GTA3-PSP-out`: `models` and `txd`, overwriting. The converted
     `gta3.img`, `gta3.dir` and `.txd` files must replace the PC ones;
   - optional, for sound, an `AUDIO` folder: `SFX.RAW` and `SFX.SDT` for
     sound effects only, or the whole PC `audio` folder for radio, cutscene
     music and mission speech too.

   Leave out `movies` and `mp3`.

```
PSP/GAME/GTA3/
    EBOOT.PBP
    anim/
    AUDIO/          (optional)
    data/
    models/         (converted gta3.img, gta3.dir and .txd files)
    TEXT/
    txd/            (converted)
```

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

The game writes `psp_settings.txt` next to `EBOOT.PBP` on its first start. Edit
it on the PC (or delete it for the defaults) and start the game again.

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
| `motion_blur` | 1 | Trails when driving fast. 2 = stronger, 0 = off. |
| `fps_target` | 30 | 30 or 20. |
| `fast_hud` | 1 | Builds the HUD every other frame (saves 2-3 ms per frame). |
| `audio` | 1 | 0 = no sound. |
| `music` | 1 | 0 = sound effects only (no radio, cutscene music or speech). |
| `audio_rate` | 16000 | Output rate: 11025, 16000, 22050 or 44100. |
| `sfx_cache_kb` | 3072 | Memory for sound effects. |
| `near_clip` | 1.25 | Camera near plane in metres (higher = less flicker far away). |
| `road_bias`, `decal_bias` | 6, 3 | Keep distant roads and ground decals from flickering (0 = off). |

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

# the converter (Windows, Linux or macOS; any C++17 compiler)
cmake -S utils/pspconv -B build-pspconv
cmake --build build-pspconv --config Release
```

The `Build PSP EBOOT` workflow builds the EBOOT (normal and PSP-1000) and
pspconv (Linux and Windows) on every push to `master` and `psp`.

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
- `res/psp`: the XMB pictures. Put your own `ICON0.PNG`, `PIC1.PNG` (and
  optionally `ICON1.PMF`, `SND0.AT3`) in `res/psp-art` to use them instead.

## Known limitations

- Untested on hardware: see the warning at the top.
- Textures must be converted with pspconv. Unconverted PC data is slow and
  runs out of memory.
- Objects pop in instead of fading in (saves a lot of CPU).
- No intro movies; no replays; no screen effects that need a copy of the screen.
- The frame is drawn once per logical frame (30 fps), so this fork's frame
  interpolation is off on the PSP.

## Credits

- **[reVC-psp](https://github.com/PSPNATIVEPORTS/reVC-psp) by PSPNATIVEPORTS**
  (mrxenginner and the reVC contributors): the PSP librw backend, platform
  layer, audio backend, pspconv and the PSP optimizations this port is built
  from. Their code is under its own MIT-style licence (`LICENSE.md` in that
  repository).
- **re3 / reVC team**: the reverse-engineered GTA III source.
- **hezkore**: the hez-gta-re3 fork this repository is based on.
- **librw** by aap: the RenderWare replacement, extended with a PSP backend.
- **pspdev**: the PSP toolchain and SDK.
- GTA III © Rockstar Games. Not affiliated with Rockstar Games or Take-Two
  Interactive. No game data is included; you need to own the game.
