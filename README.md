# MHGURecomp-TAS

Record, replay and branch tool-assisted speedruns of **Monster Hunter Generations Ultimate**
for Nintendo Switch, version **1.4.0**. This fork builds on [MHGURecomp](https://github.com/morerokk/MHGURecomp)
and [Vuze's macOS port](https://github.com/mhvuze/MHGURecomp/tree/macos). It runs the recompiled
game natively. Choose [SwiftUI](#swiftui-on-macos) on macOS or
[Dear ImGui](#dear-imgui-on-linux-macos-and-windows) on Linux, macOS, or Windows.

[Build the game](#build-the-game) · [Build TAS Studio](#build-tas-studio) ·
[Record your first movie](#record-your-first-movie) · [Replay and branch](#replay-and-branch) ·
[Save and load a checkpoint](#save-and-load-a-checkpoint) · [Export MP4](#export-mp4)

## What changed from MHGURecomp

- **Deterministic timing.** 
  In TAS sessions, a scheduler runs guest threads, timers, display events
  and audio against a 19.2 MHz virtual clock.
  You choose the starting UTC time.
  The runtime samples controller input once per game frame interval
  and records text entry at the game's keyboard polls.
- **Game behavior.**
  This fork restores the original game's frame-rate targets,
  docked 1920×1080 rendering
  and recompiled SDK string, memory and division routines.
  It removes gameplay overrides such as cheats, cutscene fast-forward,
  player-count HP scaling and multiplayer village quests.
  TAS sessions also skip Forge plugins.
- **TAS Studio.**
  Both frontends launch the game in a separate process
  and show a live preview, an on-screen controller and a read-only inspector.
  You can step through a hunt, check RNG and
  combat state, take over a replay and render a movie to MP4 with game audio.
- **Native savestates.**
  An optional build generates the code needed
  to resume suspended game threads in a fresh process.
  It restores guest memory, services, graphics, audio and input history.
- **Replay verification.**
  You can compare scheduler traces, RNG values and final saves across runs.
  In the [Quest 425 test](docs/STATUS.md#frozen-native-tas-baseline-2026-12-03),
  the macOS Vulkan and Linux ARM64 headless runs matched
  across 10,777 checkpoints.

Use this fork's matching **`mhgurecomp`** runtime
and **`mhgugame`** library with either frontend.
The runtime implements Switch services and renders through Vulkan.
The library contains the game's ARM code which is first translated to C and
then compiled for your machine.

## Build the game

Run the commands from the repository root.
The standard build supports recording, replay, branching and video export.
If you plan to save and restore checkpoints, you can go straight to the
[Native Savestates build](#optional-build-for-native-savestates)
after installing dependencies.

### Game files

**Game files and keys are not included.**
Supply your own dump of MHGU **1.4.0**
(title ID `0100770008DD8000`, `main` build ID beginning `FB08F1D20FD1204F`).
Use the update's ExeFS and merge its RomFS over the base game's RomFS.
The examples use this layout in the ignored `game/` directory.

```text
game/
├── exefs/
│   ├── main
│   ├── main.npdm
│   ├── rtld
│   ├── sdk
│   └── subsdk0
└── romfs/
    └── nativeNX/
        …
```

If the dump is elsewhere, replace `GAME=game` in every Make command
with a relative path such as `GAME=../mhgu/game`.
Use a path without spaces.
The [Makefile](Makefile) runs the generator inside `tools/`
and prepends `../` to the path.

### Build dependencies

Use a 64-bit host with a Vulkan 1.2 driver.
The default game code targets x86-64-v3 (AVX2 and FMA),
Apple Silicon or Linux AArch64.
Install **SDL 3.4 or newer** for both the Vulkan runtime
and the ImGui frontend.
Older versions lack [`SDL_SavePNG`](https://wiki.libsdl.org/SDL3/SDL_SavePNG),
which the renderer uses for screenshots.

#### macOS

Install Xcode's command line tools and [Homebrew](https://brew.sh/).
MoltenVK provides Vulkan on Apple Silicon.
The Makefile uses `sha256sum` from
[coreutils](https://formulae.brew.sh/formula/coreutils)
to identify compatible builds.

```sh
brew install coreutils sdl3 ffmpeg shaderc vulkan-loader vulkan-headers molten-vk python@3.12
export PATH="$PATH:$(brew --prefix coreutils)/libexec/gnubin"
python3.12 -m venv tools/venv
tools/venv/bin/python -m pip install -r tools/requirements.txt
```

#### Linux

Install GNU Make, Clang and Clang++, LLD, pkg-config,
Python 3.10+ with venv and pip, and the development packages for SDL3, Vulkan headers and loader, shaderc,
and FFmpeg
(`libavformat`, `libavcodec`, `libavutil`).
Check `pkg-config --modversion sdl3` if your distribution ships an older SDL.

```sh
python3 -m venv tools/venv
tools/venv/bin/python -m pip install -r tools/requirements.txt
```

#### Vulkan Memory Allocator on macOS and Linux

If your system already supplies `vk_mem_alloc.h` or `vma/vk_mem_alloc.h`,
skip this step.
Otherwise install the header in the Makefile's local include directory.

```sh
mkdir -p third_party/vk_mem_alloc
curl -fL -o third_party/vk_mem_alloc/vk_mem_alloc.h \
  https://raw.githubusercontent.com/GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator/v3.4.0/include/vk_mem_alloc.h
```

#### Windows

In the [MSYS2](https://www.msys2.org/) **UCRT64** shell,
install the toolchain and libraries,
including [SDL3](https://packages.msys2.org/packages/mingw-w64-ucrt-x86_64-sdl3)
and [Vulkan Memory Allocator](https://packages.msys2.org/packages/mingw-w64-ucrt-x86_64-vulkan-memory-allocator).

```bash
pacman -S --needed make git \
  mingw-w64-ucrt-x86_64-clang mingw-w64-ucrt-x86_64-lld mingw-w64-ucrt-x86_64-pkgconf \
  mingw-w64-ucrt-x86_64-sdl3 mingw-w64-ucrt-x86_64-ffmpeg mingw-w64-ucrt-x86_64-shaderc \
  mingw-w64-ucrt-x86_64-vulkan-headers mingw-w64-ucrt-x86_64-vulkan-loader \
  mingw-w64-ucrt-x86_64-vulkan-memory-allocator
```

Install Python 3.10+ for Windows.
In **Command Prompt**, create the environment where Make looks for it,
then return to UCRT64.

```bat
py -3 -m venv tools\venv
tools\venv\Scripts\python.exe -m pip install -r tools\requirements.txt
```

### Compile mhgurecomp and mhgugame

For the standard **Native** build, run these as two separate commands.

```sh
make gen GAME=game
make -j4 GAME=game
```

`make gen` translates `exefs/main` and `exefs/sdk`
into C files under `generated/`.
The second invocation discovers those files,
builds the runtime and library, and prepares `build/data/`.
Without generated sources,
the default build can finish with only the runtime.

| Platform | Game Executable | Matching game library |
| --- | --- | --- |
| macOS | `build/mhgurecomp` | `build/mhgugame.dylib` |
| Linux | `build/mhgurecomp` | `build/mhgugame.so` |
| Windows | `build/mhgurecomp.exe` | `build/mhgugame.dll` |

Keep the pair together.
Windows builds also copy the required runtime DLLs.
For a targeted rebuild, use the output paths as Make targets.
For example, on Linux `make -j2 build/mhgurecomp build/mhgugame.so`
rebuilds the pair without staging data.

Make stages the dump once using clones, hard links, or copies.
Treat `build/data/` as read-only because hard-linked files
share their contents with your dump.
`make clean` keeps the staged data and generated sources.

### Optional build for Native Savestates

Set `TAS_CONTINUATIONS=1` during **both generation and compilation**.
Use separate directories for generated code (`GEN`), objects (`O`) and binaries (`B`)
so the two builds can coexist.

```sh
make gen GAME=game TAS_CONTINUATIONS=1 GEN=generated-native-state
make -j4 GAME=game TAS_CONTINUATIONS=1 GEN=generated-native-state \
  O=obj-native-graphics-state B=build-native-graphics-state
```

Choose `build-native-graphics-state/mhgurecomp`
(or `mhgurecomp.exe`) in **Native Savestates** mode.
Keep the default Vulkan renderer for Studio.
`NULL_GPU=1` is for headless tests and produces no preview or video.

## Build TAS Studio

Choose either frontend.
They use the same [local protocol](docs/TAS-FRONTEND-PROTOCOL.md),
TAS movies and native state folders.
Each saves the paths you choose beside its executable.

### SwiftUI on macOS

**TASStudio** requires macOS 13+ and a Swift 5.9+ toolchain.
From the repository root,
build and start the launcher with Swift Package Manager.

```sh
swift build --package-path frontend/TASStudio -c release --product TASStudio
./frontend/TASStudio/.build/release/TASStudio
```

You can also build and run in one step
with `swift run --package-path frontend/TASStudio TASStudio`.
The launcher saves paths in `TASStudio.json`,
with separate settings for each mode.

### Dear ImGui on Linux, macOS, and Windows

**TASImGui** uses CMake 3.20+, C++17, SDL 3.4+, zlib 1.2.9+
and nlohmann-json 3.11+.
The repository includes Dear ImGui.
Install the additional dependencies for your platform.

- **Linux** — Install CMake and the development packages for zlib and nlohmann-json.
- **macOS** — Run `brew install cmake nlohmann-json`. The macOS SDK provides zlib.
- **Windows** — Install CMake, Ninja, zlib
  and [nlohmann-json](https://packages.msys2.org/packages/mingw-w64-ucrt-x86_64-nlohmann-json)
  in UCRT64 with `pacman -S --needed mingw-w64-ucrt-x86_64-{cmake,ninja,zlib,nlohmann-json}`.
  Add `-G Ninja` to the first command below.
  The [Windows frontend](frontend/TASImGui/README.md) still needs native testing.

```sh
cmake -S frontend/TASImGui -B frontend/TASImGui/build -DCMAKE_BUILD_TYPE=Release
cmake --build frontend/TASImGui/build --config Release --parallel 4
./frontend/TASImGui/build/TASImGui
```

On Windows, run `./frontend/TASImGui/build/TASImGui.exe` from UCRT64. Set `CMAKE_PREFIX_PATH`
if CMake cannot find libraries installed outside its search paths. The launcher saves paths
in `TASImGui.json`. It remembers a separate executable for each mode and shares the game data path.

## Use TAS Studio

A **movie** is an input recording that Studio replays from boot.
Use a **savestate** to jump straight to a checkpoint.
It also supports exporting a movie as an **MP4** video.

### Record your first movie

1. Choose **Native → New Recording**.
  If you want to use savestates,
  choose **Native Savestates → New Recording**
  with the [optional build](#optional-build-for-native-savestates).
2. Set **Game Executable** to the matching `mhgurecomp` program.
  Leave **Game Data** blank to use the adjacent `data/` folder
  or choose the directory containing both `exefs/` and `romfs/`.
3. Leave **Starting Save** empty for a new game
  or select the folder containing `system` and `system_backup`.
  Both frontends also accept its parent if it contains `save_0/system`.
4. Set **Initial Time (UTC)** to a timestamp such as `2000-01-01T00:00:00Z` (the default).
  Choose **Launch**. The game will pause at checkpoint 1.
5. Click the buttons on the controller to set them as pressed.
  Press **N** to step one frame and **P** to pause/resume.
6. You can export the movie whenever you are paused.
  Choose **Export Movie** and save the movie as `first.bin`.
7. Return to the launcher with **End Session** in SwiftUI or **Close Session** in ImGui.

**Export before closing.** The launcher discards its temporary working save when the session
ends.
A TAS movie (`MHGUTAS2`) contains the starting time, starting save,
applied inputs and software keyboard actions.

To start with a hunter from a standalone MHGURecomp installation,
choose its save folder.

| Platform | Default starting save folder |
| --- | --- |
| macOS | `~/Library/Application Support/MHGURecomp/save/save_0` |
| Linux | `~/.local/share/MHGURecomp/save/save_0` or `$XDG_DATA_HOME/MHGURecomp/save/save_0` |
| Windows | `%APPDATA%\MHGURecomp\save\save_0` |

### Controls and inspector

A **frame** in Studio is one interval between calls to the game's frame limiter.
Its duration follows the game's 30 or 60 Hz target.
Checkpoint 1 comes before input 0.
One step reaches checkpoint 2, even if the preview has yet to show a new image.

| Control | Action |
| --- | --- |
| **P** or **Pause / Resume** | Run in real time or pause at the next checkpoint. |
| **N** | Advance one interval while paused, regardless of the step count. |
| **Step** and the frame count | Advance the chosen number of intervals. Live input stays fixed throughout the step. Stepping is silent. |
| On-screen buttons | Click to hold, click again to release. **Clear Input** resets the buttons and sticks. |
| Stick pads and X/Y fields | Drag or enter an integer from `-32767` to `32767` per axis. |

In **ImGui**, use the on-screen pad for gameplay.
**SwiftUI** also combines gamepad and keyboard input with the on-screen controls.

| SwiftUI keys | Switch controls |
| --- | --- |
| **WASD** | Left stick |
| **J / K / U / I** | A / B / X / Y |
| **Q / E** and **T / Y** | L / R and ZL / ZR |
| Arrow keys | D-pad |
| **Return / Delete** | Plus / Minus |

When the game asks for a name or other text, 
enter it in **Software keyboard**.
Choose **Set Text** to update the field, **Confirm** to submit it
or **Cancel** to dismiss the prompt.
While paused, the latest action waits for **Step** or **Resume**.
Click it again to clear it.

The **Inspector** shows **Staged** input for the next interval
and **Applied** input for the last one.
Expand the quest, RNG, hunter and monster sections to check values
such as HP, position and action.
To customize the fields, copy the [default profile](runtime/tas/inspector-default.json)
to `tas-inspector.json` beside `mhgurecomp` and start a new session.
See [inspector profiles](docs/TAS-INSPECTOR-PROFILE.md) for the schema and override path.

### Replay and branch

Choose **Replay Movie** in either mode,
select a TAS movie file under **Input Movie** and choose **Launch**.
Studio uses the embedded save and time.
Keep the game build, data and settings
consistent with the recording for reproducible playback.

**Pause After Frames** sets the replay limit in input intervals.
Leave it blank to play to the end, enter `0` to pause before any input
or enter `120` to stop at checkpoint 121.

While paused, **Record from Here** keeps the inputs already played
and gives you live control.

### Save and load a checkpoint

In **Native Savestates** mode,
pause a recording or replay and choose **Save State**.
Give it a name such as `Before quest.mhgu-state`.
Keep the whole folder together.
It contains `checkpoint.state`, the working `save/`
and the movie's starting data in `movie-start.bin`.

Choose **Load State** in the launcher or the paused toolbar and select the **folder**.
Studio starts a fresh process, paused with live controls at the saved checkpoint.
**Export Movie** includes the inputs played before the checkpoint.

Savestates are experimental.
Use the same runtime and library build, game dump, GPU, driver
and render settings when restoring.
Save during single-player gameplay, outside in-game video playback,
save transactions and software keyboard prompts.
Some threads, services or GPU states cannot be restored.
If capture fails, advance to another checkpoint and retry.

### Export MP4

Choose **Native → Replay Movie**, select your TAS movie and enable **Export MP4**.
Leave **Replay Frames** blank for the whole movie or enter a positive count to export a prefix.
In ImGui, fill in **MP4 output** before choosing **Export Video**.
In SwiftUI, choose **Export Video** first.
Pick a new `.mp4` filename.

The runtime sends full-resolution frames and game audio to FFmpeg.
Install the `ffmpeg` executable with the `libx264` and `aac` encoders on `PATH`
or set `MHGU_TAS_FFMPEG` to its full path.
The result is H.264 video with 48 kHz stereo AAC audio.

## Checks and developer tools

### Native gameplay check

Run `./build/mhgurecomp` on macOS or Linux, or `build\mhgurecomp.exe` on Windows, to test
the game outside Studio. Check that you can reach the title screen, load a hunter, and enter
a quest. A standalone launch uses normal host timing and your regular MHGURecomp save.

### Automated checks

- Run `swift test --package-path frontend/TASStudio` for the Swift tests or
  `ctest --test-dir frontend/TASImGui/build -C Release --output-on-failure` for the ImGui movie tests.
- On macOS or Linux, `tools/venv/bin/python tools/test_tas_continuation.py` checks that a test
  thread resumes correctly in a fresh process.
- [Replay verification](tools/tas_replay.py) compares two isolated runs and their final saves.
  [Savestate verification](tools/verify-native-savestate.py) compares an uninterrupted run
  with a restored one. Use `--help` for arguments and [STATUS.md](docs/STATUS.md#deterministic-scheduler-kernel-integration)
  for the scheduler design and replay results.

The runtime's `MHGU_TAS_INPUT_SCRIPT` and the verification scripts take **raw input streams**
(`MHGUTAS1` or `MHGUINP2`). Both Studio launchers require **TAS2** for replay.
A `.bin` extension alone doesn't distinguish them.
See the [format description](docs/TAS-FRONTEND-PROTOCOL.md#replies).

## License and credits

MHGURecomp's code is under the [MIT License](LICENSE).
See [third-party notices](THIRD_PARTY_NOTICES)
for LAS Recomp, Forge, cimgui and Dear ImGui.
The license excludes the game and the recompiled game code in `mhgugame`.

This project is independent of Capcom and Nintendo.
Monster Hunter is a trademark of Capcom.
