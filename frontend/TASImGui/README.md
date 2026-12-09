# TAS Studio with Dear ImGui

The C++ frontend runs in its own SDL3 window. It launches MHGURecomp and
communicates over the [TAS frontend protocol](../../docs/TAS-FRONTEND-PROTOCOL.md).
It reads and writes the same TAS2 movies and native state folders as the
SwiftUI frontend.

## Build and run

Install a C++17 compiler, CMake, SDL 3.4 or later, zlib, and nlohmann-json 3.11
or later. On macOS, Homebrew supplies the frontend dependencies.

```sh
brew install cmake sdl3 nlohmann-json
```

From the repository root, build and launch the app.

```sh
cmake -S frontend/TASImGui -B frontend/TASImGui/build -DCMAKE_BUILD_TYPE=Release
cmake --build frontend/TASImGui/build --config Release --parallel 2
./frontend/TASImGui/build/TASImGui
```

On Linux, make sure CMake can find the SDL3 and zlib development packages.
Set `CMAKE_PREFIX_PATH` when dependencies are installed in a separate prefix.
The C++ frontend has been exercised on ARM64 Linux. The Windows build uses
the same CMake targets and Winsock for the game connection. With a Visual
Studio generator, the executable is under `build/Release`. The native
Windows build and window still need verification on Windows.

Choose the game executable in the launcher for **Native** and **Native
Savestates**. The executable and game data paths start blank and are remembered
in `TASImGui.json` beside the frontend. Environment variables
`MHGU_TAS_EXECUTABLE`, `MHGU_TAS_STATE_EXECUTABLE`, and `MHGU_GAME_DIR`
can override the saved paths for a launch.
Use a Vulkan game build for the preview and build with `TAS_CONTINUATIONS=1`
for native savestates.

## Use the studio

Choose the directory containing `exefs` and `romfs` as **Game data**, or leave
it blank to use the executable's adjacent `data` folder. For a new recording,
choose a starting save folder or paste the path to its `system` file. An
empty field starts with an empty save. Replays require a TAS2 movie and use
the starting save and time embedded in it.

**Replay Movie** can pause after a chosen number of input intervals. Leave the
count blank to pause at the end. **Record from Here** keeps the replayed
inputs as the prefix of a new recording. To export a replay as an MP4 with
audio, enable **Export MP4** in Native mode and choose a new output path.
Install FFmpeg with libx264 or set `MHGU_TAS_FFMPEG` to the executable path.

In a session, **P** toggles pause and **N** advances one interval. Use **Step**
with the **Frames** field for counted steps. Click controller buttons to
toggle them and drag the stick markers or enter coordinates. The inspector
shows the applied input and the runtime's checkpoint data.

## Third-party code

The frontend compiles the Dear ImGui core bundled in `third_party/cimgui/imgui`.
Its SDL3 platform and SDL_Renderer backends come from the matching Dear ImGui
release and use the same MIT license.
[Dear ImGui v1.92.8](https://github.com/ocornut/imgui/tree/v1.92.8/backends) ·
[MIT license](../../third_party/cimgui/imgui/LICENSE.txt)
