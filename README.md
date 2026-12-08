# MHGU Recomp

A native PC port of **Monster Hunter Generations Ultimate** (Nintendo Switch, version 1.4.0), made by statically
recompiling the game's 32-bit ARM code to C and running it on a host runtime: Switch system services and the NVN
graphics API are reimplemented on Windows, with Vulkan for rendering.

**No game files are included.** You need your own copy of the game, dumped from your own Switch. This project does
not explain how to dump it and does not provide game files, keys or links to them.

Status: fully playable, but there may be some bugs. I've played a dozen hunts with no remaining issues. Multiplayer also works.

## What it adds over the Switch version

- Display settings (window size and mode, VSync)
- Supports almost every controller under the sun
- Experimental KB+M controls
- Mod support. The vast majority of mods work by dropping them into the `mods` folder, including Forge mods. (see [Mods](#mods))

## Requirements

- OS: Windows 10/11 64-bit, or Linux
- CPU: Any CPU from 2014 or newer (needs AVX2 support)
- GPU: Any GPU from 2016 or newer (needs Vulkan 1.2 support), and at least 1GB of VRAM
- The game files for Monster Hunter Generations Ultimate, version 1.4.0. You can extract these from your Switch or Ryujinx with patches pre-applied.
    - (Title ID `0100770008DD8000`, the `main` executable's build ID starts with `FB08F1D20FD1204F`)

## Installation

[Download the latest prebuilt release from the Releases page. Make sure you download the right ZIP file for your desired platform.](https://github.com/morerokk/MHGURecomp/releases)

You need the `exefs` and `romfs` folders from Monster Hunter Generations Ultimate 1.4.0. If you are coming from Ryujinx, you can right-click the game (make sure the 1.4.0 title update is applied), and Extract the game files with the patches pre-applied.

1. Extract the release zip anywhere, for example `C:\Games\MHGURecomp\`.
2. Put the game's `exefs` and `romfs` folders in the `data` subfolder. It should look like this:

   ```
   MHGURecomp\
     mhgurecomp.exe
     mhgugame.dll
     (other .dll files)
     data\
       exefs\
         main
         main.npdm
         rtld
         sdk
         subsdk0
       romfs\
         nativeNX\
         (the rest of the game's romfs)
   ```

   `exefs` must come from the 1.4.0 update, and `romfs` must be the base game's romfs with the update's files
   merged over it.
3. Start `mhgurecomp.exe`.

If the files are missing or the wrong version, a message box says so.

### Where things are

| What | Where |
| --- | --- |
| Settings | `mhgurecomp.ini` next to the exe (written with the defaults on first start; delete it to reset) |
| Save data | `%APPDATA%\MHGURecomp\save\` (kept apart from the game folder so updating the port can't touch it) |
| Log | `log.txt` next to the exe (look here first when something goes wrong) |
| Screenshots | `shots\` next to the exe (F12) |
| Mods | `mods\` next to the exe: one folder per mod (see below) |
| Shader cache | `cache\` next to the exe (safe to delete; the first minutes after that may stutter) |

To move an existing Switch save over, put its `system` and `system_backup` files in
`%APPDATA%\MHGURecomp\save\save_0\`.

## Controls

Almost every controller under the sun should work, as long as it has SDL support. If you really want to swap the face buttons on non-Nintendo controllers, open the .ini file and set `FaceButtons = Label`.

Keyboard and mouse support (not recommended):

| Key | Switch button |
| --- | --- |
| W A S D | left stick (hold Left Shift to walk) |
| Mouse | right stick (camera) |
| Left click / Right click | X / A |
| Space / R | B / Y |
| Q / E | L / R |
| Tab / T | ZL / ZR |
| Enter / Backspace | Plus / Minus |
| Arrow keys | d-pad |
| Ctrl / Alt | left / right stick click |

Click in the game window to capture the mouse for the camera; Escape lets it go (so does switching to another
window). `MouseSensitivity` in the ini's `[Mouse]` section sets its speed; the game's own camera options (speed,
inverted axes) apply to it too.

When the game asks for text (names, chat), the keyboard types: Enter confirms, Escape cancels, Ctrl+V pastes.

Alt+Enter switches between windowed and full screen. F12 takes a screenshot.

## Settings

Everything is in `mhgurecomp.ini`; each setting is explained in the file itself. In short:

- `[Display]`: `Mode` (Borderless / Fullscreen / Windowed) and `Resolution` (host window or fullscreen mode).
  The game uses its original docked 1920×1080 render size.
- `VSync` (On / Off) is under `[Performance]`. The game sets its own frame rate.
- `[Controls]`: `FaceButtons` (Position / Label)
- `[Mouse]`: `MouseSensitivity` (1 = default, 0.1 to 10)
- `[Multiplayer]`: `Port`, `Join` (addresses of hosts outside your LAN)

### Multiplayer

Over LAN or a VLAN, this should work out of the box.

Over the internet, the host needs to forward the right port (39500 TCP/UDP by default), the client needs to configure the host's IP address in their .ini file. (`Join = xxx.xxx.xxx.xxx`)

Choose the "Local Wireless" multiplayer options, as this port pretends to be a local nearby Switch with a wireless connection. The online options are unavailable and are unnecessary.

### Mods

To install a mod, put the mod folder in `mods\`. Remove the folder to uninstall said mod. Mods are layered over the game at startup.
- romfs mods (files that replace or add game data) are found inside the mod's folder, including the
  `atmosphere\contents\0100770008DD8000\romfs` layout.
- exefs patches (`.pchtxt`, `.ips`) are applied when they change data. Patches to game code can't be applied, because
  the code is precompiled; the log lists them.
- Forge plugins (`.nro` in `romfs\nativeNX\plugins\`) are loaded. Forge's menu with the plugins' settings opens with
  Insert (or the key in Forge's own `config.ini`, if a mod includes Forge's files); use the mouse, keyboard or
  controller in it. While it is open the game gets no controller input. Window positions are kept in
  `forge_imgui.ini`.
- The port includes a connection fix for offline play.

## Building from source

The build recompiles the game code from your own copy of the game. Nothing in this repository contains game code or
data, and the build never uploads anything.

### 1. Tools (Windows)

1. Install [MSYS2](https://www.msys2.org/) to `C:\msys64`.
2. In the **MSYS2 UCRT64** shell, install the compiler and libraries:

   ```bash
   pacman -S --needed make git \
     mingw-w64-ucrt-x86_64-clang mingw-w64-ucrt-x86_64-lld mingw-w64-ucrt-x86_64-pkgconf \
     mingw-w64-ucrt-x86_64-sdl3 mingw-w64-ucrt-x86_64-ffmpeg mingw-w64-ucrt-x86_64-shaderc \
     mingw-w64-ucrt-x86_64-vulkan-headers mingw-w64-ucrt-x86_64-vulkan-loader \
     mingw-w64-ucrt-x86_64-vulkan-memory-allocator
   ```

3. Install [Python](https://www.python.org/) 3.10 or newer for Windows. Then, in a Command Prompt in the repository
   folder, make the tools' virtual environment (the Makefile uses `tools\venv` when it exists):

   ```bat
   py -3 -m venv tools\venv
   tools\venv\Scripts\pip install -r tools\requirements.txt
   ```

### 2. Recompile and build

From the UCRT64 shell, in the repository folder, with your game files in a folder holding `exefs\` and `romfs\` (as
under "Installing a release"):

```bash
make gen GAME=/c/path/to/game      # translate the game code to C in generated/ (~300 MB)
make -j4 GAME=/c/path/to/game      # compile everything into build/
```

The first full build takes a while (about 8 minutes on a 4-core Haswell with `-j4`; more cores: higher `-j`). Later
builds only recompile what changed.

`make` turns `build\` into a ready-to-run game folder, and puts nothing else there (the compiler's own files go
to `obj\`):
- `mhgurecomp.exe`, the runtime;
- `mhgugame.dll`, the recompiled game code;
- the MSYS2 DLLs they need;
- `data\exefs` and `data\romfs`, hard links to your game files, so they take no extra disk space.

To play from another folder, copy the contents of `build\` there; to update that folder, copy them over it (`data\`
can be skipped when it is already there). The build never contains settings, caches, mods or logs, so your
`mhgurecomp.ini` and the rest stay as they are. Or start `run-game.bat`: it runs `build\mhgurecomp.exe` with the
settings, caches, `mods\` and `log.txt` in `run\` (`MHGU_HOME`), keeping `build\` clean. Starting
`build\mhgurecomp.exe` directly also works, but then it writes those into `build\`.

Useful targets and options:

- `make test-lift`: checks the recompiler against the Unicorn CPU emulator on thousands of the game's instructions.
- `make clean`: removes the compiled files (`obj\` and the program files in `build\`). It keeps `build\data`.
- `GENARCH=-march=x86-64-v2`: compiles the game code without AVX2, for older CPUs. Untested.

### Making a release

A release is the contents of `build\` without the game files:
- Include `mhgurecomp.exe`, `mhgugame.dll` and all other `.dll` files.
- Leave out `data\`.

The exe creates the `mods` folder and the ini on first start. Players then add their own `data\` as
described above.

### Linux

The Windows build runs under Proton / Wine. A native Linux build is supported as well: the Makefile picks
`runtime/platform/linux.c` when `uname -s` isn't Windows and everything else is shared. Tested on Gentoo
x86_64 with clang under Wayland (NVIDIA). Besides `make`, `git`, `clang`, `lld` and Python 3.10 or newer it
needs:

- SDL3, the Vulkan loader and headers, shaderc and ffmpeg's avformat / avcodec / avutil — the same libraries
  the MSYS2 list above installs, under your distro's names;
- `vk_mem_alloc.h` (3.4.0) in `third_party/vk_mem_alloc/`, which the Makefile has on the include path (a
  distro package that installs the header where the compiler looks by default works just as well);
- `zenity` or `kdialog` for the dialog on a fatal error. Without either, the message goes to the terminal and
  to `log.txt` as usual.

```bash
python3 -m venv tools/venv && tools/venv/bin/pip install -r tools/requirements.txt
make gen GAME=../mhgu/game       # as above: the folder holding exefs/ and romfs/
make -j8 GAME=../mhgu/game
cd build && ./mhgurecomp
```

`build/` becomes the game folder exactly as on Windows: `mhgurecomp`, `mhgugame.so` with the recompiled game
code and `data/` as hard links to your game files, nothing else; the ini, caches and `mods/` are written beside
them when it runs (`MHGU_HOME=<folder>` puts those there instead). Saves go to
`$XDG_DATA_HOME/MHGURecomp/save`, default `~/.local/share/MHGURecomp/save` — the folder the Windows build
keeps them in under `%APPDATA%`, same layout, so moving a save across is copying `save_0`.

From Windows, the Linux build can be made in WSL with Arch Linux (`wsl --install -d archlinux`), straight from the
Windows checkout, into its own folders so the Windows build is left alone:

```bash
pacman -S --needed make git clang lld python sdl3 vulkan-headers vulkan-icd-loader shaderc ffmpeg vulkan-swrast
mkdir -p /usr/local/include/vma && cp /mnt/c/msys64/ucrt64/include/vma/vk_mem_alloc.h /usr/local/include/vma/
make -j16 B=build-linux O=obj-linux     # in the repository, under /mnt/c/...
```

Arch has no package for `vk_mem_alloc.h`; MSYS2's (3.4.0) is the one the Windows build uses. `build-linux/data` can
hold links to the game files (`ln -s /mnt/c/.../exefs build-linux/data/exefs`, same for `romfs`, then
`touch build-linux/data/.complete`) instead of a second copy. It also runs there, in a WSLg window, slowly: WSL's
own Vulkan driver (dzn, Vulkan on Direct3D 12) can't create the renderer's pipeline layouts, so use Mesa's software
one with `VK_DRIVER_FILES=/usr/share/vulkan/icd.d/lvp_icd.json`. WSLg can't capture the mouse (clicks still work as
buttons), and screenshots come out black there.

### macOS

Apple Silicon, with Xcode's command line tools and [Homebrew](https://brew.sh). The Makefile picks
`runtime/platform/darwin.c` when `uname -s` is `Darwin`; rendering goes through MoltenVK (Vulkan on Metal).

```bash
brew install sdl3 ffmpeg shaderc vulkan-loader vulkan-headers molten-vk python@3.12
mkdir -p third_party/vk_mem_alloc && curl -fL -o third_party/vk_mem_alloc/vk_mem_alloc.h \
  https://raw.githubusercontent.com/GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator/v3.4.0/include/vk_mem_alloc.h
python3.12 -m venv tools/venv && tools/venv/bin/pip install -r tools/requirements.txt
make gen GAME=../mhgu/game       # as above: the folder holding exefs/ and romfs/
make -j2 GAME=../mhgu/game
cd build && ./mhgurecomp
```

`build/` holds `mhgurecomp`, `mhgugame.dylib` and `data/` (APFS clones of your game files: no extra disk space).
Saves go to `~/Library/Application Support/MHGURecomp/save`, same layout as on Windows and Linux. Under lldb, the
first touch of each guest page stops with `EXC_BAD_ACCESS`; let the runtime's handler take it with
`process handle SIGSEGV SIGBUS -n false -p true -s false`.

#### Native gameplay check

From the repository root, set `game` to your v1.4.0 dump. This check starts the rebuilt executable in a fresh
directory and copies the test save from `run/save` if it exists. The run keeps its own settings, cache and log.

```bash
(
  set -e
  set -o pipefail
  repo="$PWD"
  game="$(cd ../mhgu/game && pwd)"
  make -j2 build/mhgurecomp build/mhgugame.dylib
  mkdir -p run
  probe="$(mktemp -d "$repo/run/native-smoke.XXXXXX")"
  if [ -d "$repo/run/save" ]; then cp -RL "$repo/run/save" "$probe/save"; fi
  printf 'Run directory: %s\n' "$probe"
  cd "$probe"
  MHGU_GAME_DIR="$game" MHGU_GAME_LIB="$repo/build/mhgugame.dylib" \
    MHGU_CONFIG="$probe/mhgurecomp.ini" MHGU_SAVE_DIR="$probe/save" \
    MHGU_WINDOW=960x540 MHGU_FPS=1 "$repo/build/mhgurecomp" "$game" 2>&1 | tee log.txt
)
```

Reach the title screen, load a character, start a quest from the Village or Hub, play for a while, and quit normally.
Keep `log.txt` with the outcome of those checks. The log records bundle loading, the Vulkan device and the
presentation rate.

#### Qualify a native TAS replay

Run this from a macOS terminal after building the native runtime. Give the runner a binary movie,
its starting save directory, and the settings file used for the test. This example uses the Quest 425
fixture from a sibling MHGURecomp-vm checkout.

```bash
make -j2 build/mhgurecomp build/mhgugame.dylib
seed=../MHGURecomp-vm/run/q425-clear-native
python3.12 tools/tas_replay.py --data ../MHGURecomp/build/data \
  --movie "$seed/input-script.bin" --save "$seed/initial-save" \
  --config "$seed/initial-config.ini" --output run/tas-native-qualification
```

The runner opens two Cocoa windows in sequence, each with its own copy of the starting save and
settings and an empty cache. It records the Vulkan device and swapchain, verifies shutdown at
the requested checkpoint, and compares the full traces and final saves. The movie, starting
conditions, runtime logs, `manifest.json`, and `result.json` stay in the new output directory.
The manifest fingerprints the executable, game library, exefs, and romfs. A full run reads
the complete dump once to hash it. Use `--checkpoints 701` to run just the opening prefix.

#### Pause and step a TAS session

Set `MHGU_TAS_INTERACTIVE=1` to open the game window and pause at checkpoint 1. Start from
the repository root with a copy of a starting save. This example uses the archived
qualification save.

```bash
make -j2 build/mhgurecomp build/mhgugame.dylib
session="$(mktemp -d "$PWD/run/tas-control.XXXXXX")"
cp -R run/tas-native-qualification/initial-save "$session/save"
MHGU_TAS_INTERACTIVE=1 MHGU_SAVE_DIR="$session/save" ./build/mhgurecomp
```

With the game window focused, use these shortcuts after the first pause.

| Key | Action |
| --- | --- |
| **P** | Resume from a pause or request a pause at the next frame-limiter checkpoint. |
| **N** | Advance one frame-limiter interval from a pause. From checkpoint 1, this reaches checkpoint 2. |

Use the regular keyboard, mouse, or gamepad controls for gameplay. While paused, hold the
desired controls and press **N** to apply them for the next frame interval. Continuous
interactive play follows the game's virtual clock, including its 30 Hz and 60 Hz intervals.
TAS samples live controls once per frame interval.

Add `MHGU_TAS_INPUT_SCRIPT` to step through a movie using its recorded controller input.
At the movie or checkpoint limit, the game stays paused until you close the window. A window
close ends the session at a frame checkpoint.

#### Record live input

Add `MHGU_TAS_RECORD_INPUT=/path/to/new-input.bin` to the live interactive launch above.
Close the window to finalize the movie after at least one frame interval. To replay it, use
`MHGU_TAS_INPUT_SCRIPT=/path/to/new-input.bin` with a fresh copy of the same starting save
and the same TAS settings. Each movie packet contains the buttons and stick positions applied
for one frame interval, including intervals advanced with **N**.

#### Native persistent savestates

The experimental native path runs a single-player replay. It supports both
the Vulkan renderer and the null renderer. Build with TAS continuations in separate directories
from your regular game build. The null-renderer build isolates CPU and scheduler testing.

```bash
make gen TAS_CONTINUATIONS=1 GEN=generated-native-state GAME=../MHGURecomp/build/data
make -j2 TAS_CONTINUATIONS=1 NULL_GPU=1 GEN=generated-native-state \
  O=obj-native-state B=build-native-state GAME=../MHGURecomp/build/data
```

Use `MHGU_TAS_SAVE_STATE=/path/to/arena.state` and `MHGU_TAS_SAVE_CHECKPOINT=1255` during an
automatic replay to write a state at that checkpoint. To resume in a fresh process, set
`MHGU_TAS_LOAD_STATE=/path/to/arena.state` and supply the same build, game dump, input script,
TAS epoch and starting save. The audio mixer resumes from its saved state and starts a fresh
playback stream at the next audio deadline. Set `MHGU_NO_AUDIO=1` for silent playback.
Checkpoints before choosing a hunter can qualify. The runtime rejects checkpoints during
shutdown, movie playback, save transactions, external multiplayer, software keyboard use,
and video export. Each parked thread and live service also needs a restore path.

The following runs one uninterrupted replay that writes a state and a second process that
loads it. It compares every replay record after the saved checkpoint and the final save
directories. The verifier gives each process its own copy of the starting save.

```bash
python3 tools/verify-native-savestate.py \
  --executable build-native-state/mhgurecomp --game ../MHGURecomp/build/data \
  --input-script run/input-script.bin --save run/full-save --checkpoint 1255
```

A successful verification removes its temporary directory by default. Add `--keep` to
retain the state, traces and logs. On failure the verifier prints the temporary directory
so you can inspect the logs and remove superseded checkpoint archives afterward.

For the Vulkan version on macOS, reuse the continuation-enabled generated code and build the
renderer in separate output directories.

```bash
make -j2 TAS_CONTINUATIONS=1 GEN=generated-native-state \
  O=obj-native-graphics-state B=build-native-graphics-state \
  build-native-graphics-state/mhgurecomp build-native-graphics-state/mhgugame.dylib

python3 tools/verify-native-savestate.py --graphics \
  --executable build-native-graphics-state/mhgurecomp --game ../MHGURecomp/build/data \
  --input-script run/input-script.bin --save run/full-save --checkpoint 1300 --checkpoints 1450
```

The graphics verifier runs headless. It compares the GPU-owned texture contents at the saved
checkpoint and each presented frame after it, including the first. It also compares the guest
trace and the final save directories. Use
`--checkpoint 156 --checkpoints 250` for a shorter title-menu test.

The Vulkan savestate stores logical NVN bindings and the contents of live GPU-owned textures.
Savestate replays check guest-backed textures at their first use in each GPU submission so
their contents can be reconstructed from guest RAM. The restored renderer builds its other
Vulkan caches on demand. Use the same
physical device, driver, render size and settings when loading. Multisampled GPU-owned textures
and queued video uploads make a checkpoint unsupported.

To investigate the graphics data needed at a checkpoint, add
`MHGU_TAS_GPU_AUDIT=156,1255` to a scripted TAS run with the Vulkan renderer. The
log lists live GPU-owned textures and reports the bytes and time for direct
readback of single-sample images. It reports multisampled images and pending video
uploads separately. This diagnostic runs at the chosen checkpoints and produces
readback hashes and measurements for the graphics savestate investigation.

#### macOS TAS Studio

Build the game normally, then launch the SwiftUI frontend from the repository root with
Xcode's Swift toolchain. TAS Studio requires macOS 13 or newer.

```bash
swift run --package-path frontend/TASStudio TASStudio
```

Choose **Native**, **Native Savestates**, or **VM** in the launcher. For a fresh session,
set **Initial Time (UTC)** using a date and time such as `2000-01-01T00:00:00Z` or Unix seconds.
Choose the **Starting Save** folder or its `system` file. The starting save includes the
optional `system_backup`. Native sessions use a private working copy of the save.

**Export Movie** creates an `MHGUTAS2` movie with the boot time, compressed starting save,
and input stream. Native **Replay Movie** uses the embedded starting data automatically,
including for MP4 export. For legacy `MHGUTAS1` movies, choose the starting save and time
used by the recording. Pass a raw input stream to `MHGU_TAS_INPUT_SCRIPT` for direct
runtime launches.

The controller panel's **Software keyboard** field is enabled when the game opens
an inline keyboard in a live session. Select **Set Text** to update the game's text,
**Confirm** to submit it, or **Cancel** to dismiss the prompt. Selecting a new
action replaces the queued one. Click the selected action again to clear it.
When paused, step or resume to apply the queued action. Exported movies replay
the applied actions at the recorded game polls.

For a native replay, **Pause After Frames** counts recorded input intervals. Leave it
blank to play the whole movie or enter `0` to pause before the first input. At a paused
checkpoint, **Record from Here** enables live control and keeps the replayed portion as the
prefix of the new recording. Export the result with **Export Movie**. A branched movie
replays from the same starting save and TAS settings as the source movie.

**Native Savestates** uses the Vulkan build compiled with `TAS_CONTINUATIONS=1` in
`build-native-graphics-state`. Choose **New Recording**, **Replay Movie**, or **Load State**.
Pause at a checkpoint and choose **Save State** to create a
`.mhgu-state` folder containing the native checkpoint and a copy of the session's working
game save. Choose the folder with **Load State** in the toolbar or the launcher. The
frontend starts a fresh game process and opens it paused at the saved checkpoint.
Resume to hear audio from the next mixer block. Counted Step is silent. **Export Movie**
includes the input prefix and the starting data retained by the state. States created
before movie starting data was recorded can export legacy inputs for replay with the
original starting save and time.

Use the same continuation-enabled build, game dump, renderer, and render settings to
load a state. The native checkpoint restrictions above also apply in TAS Studio.

Native replay waits for shader and pipeline builds needed by its draws and dispatches.
For video export, build the native runtime with `make -j2 build/mhgurecomp build/mhgugame.dylib`
on macOS and select the rebuilt `build/mhgurecomp` in the launcher. Enable
**Export MP4**, choose **Export Video**, and pick a new `.mp4` path.
The game replays to the selected frame interval or the end of the movie and streams its
full-resolution presented frames and game audio to FFmpeg. The MP4 contains H.264 video
and 48 kHz stereo AAC audio on the same virtual timeline. FFmpeg must have the `libx264`
and `aac` encoders. Put it on `PATH` or set `MHGU_TAS_FFMPEG` to its executable path. The launcher publishes
the MP4 once the replay and encoder both finish successfully.

You can also pass a game executable or a signed VM launcher as a positional argument
to start it directly with the environment supplied on the command line. The game runs
in its own process. The studio shows its preview, on-screen controller, and the read-only checkpoint
inspector. Click or drag in either stick pad to set its position. Enter a raw value
from -32767 to 32767 in an X or Y field and press Return for precise adjustment.
Use the toolbar to pause, resume, or step a specified number of frames. **P**
toggles pause and **N** advances one frame. While paused, **Export Movie** saves the inputs
applied since launch. Direct native launches export legacy `MHGUTAS1` inputs when
the session has no captured boot data.

The [frontend protocol](docs/TAS-FRONTEND-PROTOCOL.md) carries controller commands,
checkpoint values, preview frames, and input movies over a loopback connection.
Run `swift test --package-path frontend/TASStudio` for the wire tests. On a logged-in
Mac, run the full suite with your game build, the v1.4.0 game dump, and the archived
qualification save. This example uses the dump from the sibling `MHGURecomp` checkout.

```bash
MHGU_GAME_DIR="$PWD/../MHGURecomp/build/data" \
MHGU_STUDIO_TEST_GAME="$PWD/build/mhgurecomp" \
MHGU_STUDIO_TEST_SAVE="$PWD/run/tas-native-qualification/initial-save" \
MHGU_STUDIO_TEST_RENDERER=1 \
swift test --package-path frontend/TASStudio
```

Use the directory containing `exefs` and `romfs` for `MHGU_GAME_DIR`. If your checkout
lacks the archive, set `MHGU_STUDIO_TEST_SAVE` to your saved game's root directory,
the one containing `save_0`. The tests copy that directory before launching the game.
The macOS acceptance test opens the SwiftUI window, receives a game preview, steps
the game, exports an input movie, and resumes and pauses the same session.

#### Apple Virtualization backend

On Apple Silicon with macOS 14 or later, TAS Studio can launch the ARM64 Linux
runtime with Lavapipe through Apple’s Virtualization framework. The launcher
uses the same controller, preview, inspector, and recording features as a native
session. The guest defaults to four vCPUs when available, with one Lavapipe worker
per vCPU. The game renders at 480×270 in the guest. The renderer uses a 256×768
physical shadow atlas and copies the scene through the FXAA pass. Fresh sessions
compile shaders as draws need them, with ahead-of-time shader warming disabled.
Resume and counted steps wait for the shaders and pipelines each draw or
dispatch needs. A first-use compile can take extra wall time.

On ARM64 Linux, install the native build dependencies, SDL 3.4 or later,
Lavapipe, and `e2fsprogs`. From the repository root, set `game` to your v1.4.0
dump and `icd` to the Lavapipe manifest for your build. Generate the game code
and package the runtime disk.

```sh
game=../MHGURecomp/build/data
icd=/usr/share/vulkan/icd.d/lvp_icd.json
python3 tools/gen.py sdk "$game/exefs/sdk" 0x02400000 generated/sdk --hle runtime/hle/hle_symbols.txt
python3 tools/gen.py main "$game/exefs/main" 0x00200000 generated/main
make -j2 B=build/virtualization O=obj/virtualization \
  build/virtualization/mhgurecomp build/virtualization/mhgugame.so
python3 tools/virtualization/build-images.py runtime build/virtualization/runtime-270p-recording.img \
  --build build/virtualization --vulkan-manifest "$icd"
```

Reuse the kernel `Image` and read-only `full-game/assets.img` from the existing
`MHGURecomp` or `MHGURecomp-vm` Virtualization work. The kernel needs built-in
virtio PCI, block, console, and vsock drivers, ext4, and devtmpfs. If you need
an assets disk, create one from your dump on Linux with
`python3 tools/virtualization/build-images.py assets build/virtualization/assets.img --game "$game"`.

On the Mac, make the three images available, then build and sign the launcher
from the repository root. Adjust the paths if your images are elsewhere.

```sh
mkdir -p build/virtualization
launcher="$PWD/build/virtualization/mhgu-vz"
xcrun swiftc -parse-as-library -swift-version 5 -target arm64-apple-macos14.0 \
  -framework Virtualization tools/virtualization/Wire.swift tools/virtualization/VMHost.swift -o "$launcher"
codesign --force --sign - --entitlements tools/virtualization/virtualization.entitlements "$launcher"
export MHGU_TAS_VZ_KERNEL="$PWD/../MHGURecomp/build/tas-vm/Image"
export MHGU_TAS_VZ_ASSETS="$PWD/../MHGURecomp/build/tas-vm/full-game/assets.img"
export MHGU_TAS_VZ_RUNTIME="$PWD/build/virtualization/runtime-270p-recording.img"
export MHGU_TAS_FRONTEND_CONNECT_TIMEOUT=120
swift run --package-path frontend/TASStudio TASStudio "$launcher"
```

To select a regular game save for a fresh boot, point `MHGU_TAS_VZ_SAVE_DIR` to
the directory containing `save_0/system` and, if available, `save_0/system_backup`.
Set `MHGU_TAS_VZ_UNIX_EPOCH` to select the initial time from the command line.
Rebuild the VM runtime image and VM launcher to use the initial time setting and
self-contained movie export. New VM snapshots retain the original boot data.
Reuse the same runtime image when switching saves.

```sh
MHGU_TAS_VZ_SAVE_DIR="/absolute/path/to/save" \
  swift run --package-path frontend/TASStudio TASStudio "$launcher"
```

To use the launch form, run TAS Studio without the executable argument and choose **VM**.
**New Recording** takes the signed launcher, three VM images, and an optional starting save.
**Load Snapshot** reads the original image paths from the chosen snapshot's manifest.

TAS Studio's launcher copies the files into guest RAM before gameplay starts.
In-game saves update the guest copy. Use a VM savestate to keep it across
launches. The runtime packer's `--starting-save` option can still supply a
default when `MHGU_TAS_VZ_SAVE_DIR` is unset.

Set `MHGU_TAS_VZ_CPUS` and `MHGU_TAS_VZ_MEMORY_MB` when starting a fresh VM to
change its vCPU count and memory. The default memory is 4096 MiB. Pause at a
checkpoint to use **Save State** or **Load State**. Each slot is a directory
containing the machine snapshot and its configuration. Restore on the same Mac
and keep the original images at their saved paths. Set `MHGU_TAS_VZ_LOAD` to a
slot directory to open it in a fresh launcher process. An in-session load keeps
the current VM paused while it validates the replacement, so allow memory for
both during restore. A slot saved with shader warming in progress restores that
work. To record with warming disabled, start a fresh session with the updated
launcher and save a new slot.

With Python 3.10 or later and the same image environment, the verifier saves one
slot and replays a fixed input sequence. It then checks the checkpoint state,
preview hashes, and recorded movie after an in-session and a fresh-process load.

```sh
python3 tools/virtualization/verify-savestate.py "$launcher" --warmup 60 --frames 12
```

## Repository layout

| Folder | What's in it |
| --- | --- |
| `tools/` | the recompiler: `lifter.py` (ARM to C), `neon.py` (NEON / VFP), `gen.py` (whole modules), `nso.py`, test and research tools |
| `runtime/` | the host side: CPU state, kernel and threads, Switch services (`services/`, `hle/`), networking (`net/`), the NVN graphics API on Vulkan (`nvn/`), settings, input, mods |
| `docs/` | `STATUS.md`: progress, design notes, reverse-engineering findings, debug options |
| `extras/` | `cheats/` contains historical cheat-code examples |

## License

MHGU Recomp's own code is under the MIT License (`LICENSE`). It builds on code from LAS Recomp and Forge, and
bundles cimgui and Dear ImGui, all under the MIT License too: see `THIRD_PARTY_NOTICES`. The license does not cover
the game or its code, including the recompiled game code a build produces (`mhgugame.dll` / `mhgugame.so`).

## Legal

This project is not affiliated with or endorsed by Capcom or Nintendo. Monster Hunter is a trademark of Capcom. The
repository contains no game code, data or keys; the build reads them from a copy you provide. Please support the
developers by owning the game.
