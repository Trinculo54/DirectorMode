# Director Mode

A camera mod for Forza Horizon 2 on PC (Azimuth). Freeze the world, fly a camera round your car, build a shot
from keys, set the time of day and the weather, and play back your own drives with the game driving your car
again. Offline only. It writes only its own files: the game's files and your save are never touched.

It's built on the [FH2 Mod Platform](https://github.com/Trinculo54/fh2-mod-platform).

**Status:** in development. There's no release yet; the 0.x versions are test builds.

## Requirements

- Forza Horizon 2 on PC through Azimuth.
- The FH2 Mod Platform 2.9.0 or later. Director Mode draws its bar with the platform's HUD layer; without it, it
  stays off and its log says why.
- A controller is the main way to use it. Keyboard and mouse work too.

## Install

There's no release zip yet. [Build it](#building), then copy `DirectorMode.dll` into the `fh2-mods` folder next
to `azimuth.exe`, with the platform already installed there. Start the game.

## Opening and leaving

In free roam, press **LB + RB + X** (**F3** on the keyboard). The world freezes, the HUD goes, and the camera is
yours. If you were on the cockpit, hood or bumper camera, Director Mode puts a chase camera underneath, so the
game draws the whole car.

- **B** (Backspace) leaves. If the car was moving faster than 30 km/h, a 3-2-1 comes first, and the world comes
  back up to speed over a second.
- **Ctrl+Backspace** puts everything back from anywhere.
- Pausing the game hands the camera, the pad and the world's speed back to the game for the pause. Carry on and,
  if nothing changed meanwhile, Director Mode has them again; otherwise it closes and puts everything back.

The keys and the controller chord can be changed on the Mods page.

## Moving the camera

| Controller | Keyboard and mouse | What it does |
|---|---|---|
| Left stick | W A S D | Move. With Follow car on: circle round the car and come closer |
| Right stick | Mouse, with the right button held | Look |
| LT / RT | Q / E | Down / up |
| R3 | F | Follow car on or off: the camera goes where the car goes |
| R3 held | Home | Back behind the car |
| LB / RB | Shift+Tab / Tab | The tab before / after |
| X | Ctrl+Z | Undo (Ctrl+Shift+Z redoes) |
| View | I | Hide the bar |

The bar along the bottom always shows what the buttons do on the tab you're on.

## The tabs

**RECIPES.** Ready-made shots round your car: stills (d-pad up) and moving shots (d-pad down). Left and right
try the next one; **A** keeps it as your shot and takes you to SHOT. It's the place to start, and a short tour
shows the way the first time.

**SHOT.** Your own shot: up to 16 keys. Put the camera somewhere, press **A** to add a key there (hold **A** to
replace the key you're on), then move it and add the next. **Y** plays the shot round the car. While it plays,
**A** pauses and left and right make it shorter or longer; paused, left and right step through it and holding
**A** adds a key at that moment. Hold **Y** for **Action**: a 3-2-1, then the shot plays with nothing of Director
Mode's on screen, for recording.

**SCENE.** The look (as it was, golden hour, midday, overcast, dusk, night, storm or dawn), traffic, the time of
day, the weather, the clock, the game speed, and **When you leave**: put the scene back, or keep it.

**TAKES.** Your drives played back. Your last two drives (**Last drive** and **Drive before**, up to a minute
each) are recorded as you go, and **A** keeps one as a take (up to eight; hold **X** to delete one).
**Y** plays it: the game drives your car along the recording, and you choose the camera with left and right
(chase, low chase, helicopter, orbit, your shot or free). While it plays, **A** pauses, left and right skip
5 s, up and down change the camera, and **Y** or **B** stops it. Before a take starts, the bar says LOADING while
the car is brought to its start: a third of a second, or a few seconds when it starts far away.

**SAVED.** Slots for your shots, each with its scene (10, or up to 20 with `SlotCount`). **A** on an empty slot
saves your shot and scene there. On a used one, **A** makes it your shot and scene, holding **A** replaces it with
yours, and **Y** plays it (hold **Y** for Action). Your saved slots are also on the title screen, under **WATCH A
CINEMATIC**.

**LENS** (with **Tools** set to Advanced). Zoom, roll, focus (nearer or further, or on the car) and aperture,
through the game's own depth of field. Its last three rows pick a key of your shot and change its time and its
motion (smooth, linear, ease in, ease out, ease in and out, or a cut). With Advanced tools, **[**
and **]** roll the camera and **\\** levels it.

While Director Mode is open, the car is drawn at photo mode's detail, and a camera close to the car or inside it
keeps what's next to it (the driver, the roof lining, the bodywork).

## Settings

On the Mods page (Pause > MODS > YOUR MODS > Director Mode): **Camera feel** (Smooth, Normal or Snappy), **Tips**,
**Look** (invert up and down), **Tools** (Basic or Advanced), **Session notes**, and the keys that open Director
Mode and put everything back.

Everything else is in `fh2-mods\DirectorMode.ini`, which has a comment above each key. Some you may want:

| Key | What it does |
|---|---|
| `StartIn` | The tab Director Mode opens on: Recipes or Shot |
| `SlotCount` | How many slots SAVED shows, 1 to 20 (from the next start) |
| `CountdownKmh` | Leaving faster than this shows 3-2-1 first. 0 always, -1 never |
| `FarWarningM`, `FarLimitM` | How far from the car the bar turns amber (500 m) and the camera stops (3000 m) |
| `MouseLook`, `LookSpeed` | Looking with the right mouse button, and how fast the camera turns |
| `[Off switches]` | Each part that reads or changes the game can be turned off (0) on its own |
| `[Takes]` | Recording and the TAKES tab (`Takes=0` turns it all off), pausing, skipping, and the wait before a take |

## Files

All in `fh2-mods` next to `azimuth.exe`:

| File | What's in it |
|---|---|
| `DirectorMode.ini` | The settings |
| `DirectorMode.log` | What Director Mode did this session, in plain sentences |
| `DirectorMode\work.txt` | Your shot and scene, kept between sessions |
| `DirectorMode\slots\slot-NN.txt` | The saved slots |
| `DirectorMode\takes\take-NN.txt` | The kept takes |
| `DirectorMode\session-notes.txt` | With Session notes on: what you did, with times but no names or places. Nothing is sent anywhere |

## Good to know

- **Offline only.** When the game is started from FH2MP's launcher, the platform doesn't load it.
- **Every game address is checked first.** Director Mode supports one build of the game (the 24 November 2015
  exe). If a part of the game doesn't match, that part is turned off and the log says so; the rest still works.
- **Takes need the place to be loaded.** A take started far away waits on LOADING until the road under its start
  is there, for up to 5 s.

## How it works

The world is frozen through the game's own game speed, and the camera is written each frame after the game has
set up its own. The pad goes through the game's controller stack, so the car doesn't move while you fly the
camera. Takes are recorded from the game's own car position messages and played back through the game's
cinematic system, which drives the car itself. Where the platform has no call for something yet, Director Mode
uses a hook of its own; each one is listed in the log when the game starts.

## Building

With [llvm-mingw](https://github.com/mstorsjo/llvm-mingw) (clang) and Ninja; MSVC isn't supported.

```
git clone https://github.com/Trinculo54/DirectorMode.git
cd DirectorMode
cmake -G Ninja -S . -B build -DCMAKE_BUILD_TYPE=Release -DCMAKE_TOOLCHAIN_FILE=cmake/mingw-w64-x86_64.cmake
cmake --build build
```

`build\DirectorMode.dll` is the mod. On Windows, `scripts/build.sh <build dir>` (in Git Bash) does the same with
llvm-mingw put first on the PATH; set `LLVM_MINGW` if it isn't in your home folder.

Add `-DDIRECTOR_TESTS=ON` for the offline tests (`restore_test`, `ui_test`, `shot_test`, `input_test`,
`store_test`, `takefile_test`, `takes_test`, `takecam_test`) and `tests/run_harness.sh`, which runs the mod against
the real game exe in a stand-in. That build also adds a test-only export to the DLL, so don't install it.

The platform's headers are in `include/platform`, copied from the FH2 Mod Platform.

Unofficial fan-made mod; not affiliated with Playground Games, Turn 10, Microsoft or the Azimuth developers.
