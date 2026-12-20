# Payday2iOS

**PAYDAY 2 for Xbox 360, statically recompiled to native ARM64 for iOS with direct Metal rendering.**

ReXGlue translates the game's executable. The app reads heists, movies and sound from the player's own disc image. This repository contains the build scripts, host code and patches. Keep the image, generated sources, compiled app, signing material and shader recordings private.

## Contents

[Status](#status) · [How it works](#how-it-works) · [What you need](#what-you-need) · [Build](#build) · [Install and run](#install-and-run) · [Controls](#controls-hud-and-settings) · [Performance](#performance) · [Technical notes](#technical-notes) · [Repository layout](#repository-layout) · [License](#license)

## Status

| Area | Observed behavior |
| --- | --- |
| iPhone Duo | The safe house from its briefing to the hidden basement at 60 FPS, the game's cap; losing the foreground for 6.8 seconds and returning |
| macOS | Title, menus, Crime.net Offline, inventory and skills. Progress saved and loaded after a relaunch. Every heist on the disc opened, including the six escapes and the safe house, and visited for about 70 seconds with the police called: 27 visits without a crash. The renderer paused and resumed |
| Disc | The executable's hash verified |

The game is also in [Xenith](https://github.com/ibuhs/Xenith), one app for all of these ports.

### Known issues

- Crime.net needs Xbox LIVE. The game says so and returns to the menu. Crime.net Offline plays the same heists with the computer-controlled crew.
- No heist has been played from start to finish. On the phone only the safe house has been played. The visits on the Mac moved the player from room to room by command.
- Election Day appears in the game's tables, but its levels are not on this disc and the game does not offer it.
## How it works

```mermaid
flowchart LR
  ISO[Disc image] --> V[Verify and stage]
  V --> X[default.xex]
  X --> R[ReXGlue] --> C[C++] --> A[ARM64 app]
  ISO --> A
  A --> M[XeniOS Metal renderer]
```

| Component | Role |
| --- | --- |
| CPU | ReXGlue 0.13.1 translates PowerPC functions ahead of time |
| GPU | The Metal driver translates Xbox 360 shaders and records pipelines |
| System | The patched runtime handles guest memory, files and input. RemoteIO plays sound on iOS |

## What you need

Use an Apple Silicon Mac with Xcode, the iPhoneOS SDK, CMake 3.25 or later, Ninja, Python 3, the ReXGlue 0.13.1 ARM64 SDK, MoltenVK and a Release Ninja build of XeniOS. The Metal driver requires iOS 26 or later. Use your own development signing identity and provisioning profile.

### Verified disc revision

| Title ID | Media ID | Version | Disc |
| --- | --- | --- | --- |
| 464F0800 | 53E88EFA | 0.0.0.2 | 1 of 1 |

[disc-manifest.json](disc-manifest.json) pins the executable hash.

## Build

Run from the project root. Use a private working directory under `local/`.

### 1. Translate the game code

```sh
rexglue_sdk='/path/to/extracted/rexglue-sdk'
iso='/path/to/PAYDAY 2.iso'
python3 stage.py "$iso"
(cd local && "$rexglue_sdk/bin/rexglue" codegen payday2_manifest.toml)
```

`stage.py` verifies the disc and extracts `default.xex`. Codegen translates about 53,700 functions.

### 2. Build the iOS runtime

The released ReXGlue 0.13.1 libraries target macOS, so the runtime is built from source with the [runtime patches](runtime-patches) applied. Set `moltenvk_ios` to the full path of `static/MoltenVK.xcframework/ios-arm64/libMoltenVK.a` in the MoltenVK package.

```sh
git clone --branch v0.13.1 --recurse-submodules \
  https://github.com/rexglue/rexglue-sdk.git local/rexglue-source
for patch in runtime-patches/*.patch; do
  git -C local/rexglue-source apply "$PWD/$patch" || exit 1
done
moltenvk_ios='/path/to/ios-arm64/libMoltenVK.a'
ios_sdk=$(xcrun --sdk iphoneos --show-sdk-path)
cmake -S local/rexglue-source -B local/rexglue-source/out/build/ios-arm64 -G Ninja \
  -DCMAKE_SYSTEM_NAME=iOS -DCMAKE_OSX_SYSROOT=iphoneos \
  -DCMAKE_OSX_ARCHITECTURES=arm64 -DCMAKE_OSX_DEPLOYMENT_TARGET=18.0 \
  -DCMAKE_TRY_COMPILE_TARGET_TYPE=STATIC_LIBRARY -DCMAKE_MACOSX_BUNDLE=OFF \
  -DCMAKE_BUILD_TYPE=Release -DREXGLUE_BUILD_TESTS=OFF -DREXGLUE_ENABLE_TRACY=OFF \
  -DIconv_IS_BUILT_IN=OFF -DIconv_LIBRARY="$ios_sdk/usr/lib/libiconv.tbd" \
  -DREXGLUE_IOS_MOLTENVK_LIBRARY="$moltenvk_ios"
cmake --build local/rexglue-source/out/build/ios-arm64 --parallel 8 --target \
  rexapp rexxam rexxbdm rexfilesystem rexapu rexhid rexui rexgpu-xenos-vulkan \
  rexapu-sdl3 rexhid-sdl3 rexui-sdl3
```

The app expects the finished `.dylib` files in `local/rexglue-source/out/ios-arm64`.

### 3. Build the Metal driver

Build XeniOS for iOS first. The driver applies the [renderer patches](metal-driver/patches) to local copies of the affected source files. When Xcode has replaced the SDK version the XeniOS build was configured with, the scripts use the installed SDK.

```sh
XENIOS_SOURCE='/path/to/XeniOS' \
XENIOS_BUILD='/path/to/XeniOS/ios-release-build' \
REXGLUE_SDK="$rexglue_sdk" \
  metal-driver/build-ios.sh
```

The result is `local/xenios-gpu/ios/librexgpu-xenos-metal.dylib`.

### 4. Build the app

```sh
cmake -S ios-app -B local/build-ios -G Ninja \
  -DCMAKE_SYSTEM_NAME=iOS -DCMAKE_OSX_SYSROOT=iphoneos \
  -DCMAKE_OSX_ARCHITECTURES=arm64 -DCMAKE_OSX_DEPLOYMENT_TARGET=18.0 \
  -DCMAKE_BUILD_TYPE=Release -DREXGLUE_RECOMP_OPTIMIZATION=O1 \
  -DREXGLUE_SDK="$rexglue_sdk" -DREXGLUE_IOS_SOURCE="$PWD/local/rexglue-source" \
  -DPAYDAY2_METAL_DRIVER="$PWD/local/xenios-gpu/ios/librexgpu-xenos-metal.dylib"
cmake --build local/build-ios --parallel 8
```

Place your own recorded `464F0800.xsh` and `464F0800.metal.xpso` in `local/shader-store/` before configuring to bundle them. Without recordings the app builds each pipeline on first use. See [Shader compilation](#shader-compilation).

### Windowed macOS build for testing

Build XeniOS for macOS with Ninja and LTO disabled. Set `XENIOS_SOURCE` and `XENIOS_BUILD` to the source and Mac build directories, respectively.

```sh
REXGLUE_SDK="$rexglue_sdk" sh metal-driver/build-mac.sh
cmake -S local -B local/build-mac -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_OSX_ARCHITECTURES=arm64 -DREXGLUE_RECOMP_OPTIMIZATION=O1 \
  -Drexglue_DIR="$rexglue_sdk/lib/cmake/rexglue"
cmake --build local/build-mac --parallel 8
cp local/xenios-gpu/librexgpu-xenos-metal.dylib local/build-mac/
local/build-mac/payday2 --app.root="$PWD/local/mac-run" --title.game_root="$iso" \
  --gpu.driver=metal --apu.mute=true --ui.fullscreen=false --hid.shared_pads=true --kernel.headless=true
```

`PAYDAY2_INPUT=<file>` attaches a scripted gamepad that plays the commands written to that file ([input_script.cpp](mac-app/input_script.cpp)). The Mac build also accepts test commands there, such as `cmd lua return Application:time()`, which runs a line in the game's own script language ([test_commands.cpp](mac-app/test_commands.cpp)).

## Install and run

Sign the libraries in `local/build-ios/payday2.app/Frameworks` first. Embed a development profile for `org.payday2recomp.ios` and sign the app with matching entitlements. Install the signed app on the provisioned device. Use Finder file sharing to put the disc in the app's Documents folder as `PAYDAY 2.iso`. Preserve the spaces.

## Controls, HUD and settings

Use a gamepad or the touch controls. Press Start at the title, then choose **Crime.net Offline** to pick a heist, or **Safe House** for the introduction. Y confirms that you are ready on the briefing screen.

| Control | Action |
| --- | --- |
| Left stick, L3 | Move, run |
| Right stick, R3 | Look, melee |
| LT / RT | Aim / fire |
| LB | Put on the mask, place equipment, throw a bag |
| RB | Interact, shout |
| A / B | Jump / crouch |
| X / Y | Reload / switch weapon |
| D-pad down | Weapon gadget |
| Back / Start | Mission screen / menu |

The overlay includes a movable control layout, Fit and Fill modes, frame rate, memory and thermal status.

In Settings, **Frame Rate** caps the game at 60 FPS (the default) or 30 FPS and takes effect at once. At 30 the game does half the work each second, which keeps a hot phone cooler.

In Settings, **Background shader compilation** takes effect after fully closing and reopening the game. It defaults to off. Turning it on can reduce pauses when new effects appear, but some draws still have to wait and effects can briefly look wrong. Both modes prebuild recorded pipelines at launch.

## Performance

The game runs at the cap chosen in Settings: 60 frames per second, or 30.

On an iPhone Duo, a first launch of 4.5 minutes at thermal level 2 (hot) played the safe house. Its 30 windows of 300 frames averaged 59.9 FPS, 26 of them at 59.9 FPS or more and the lowest at 59.1, and the longest frame took 43 ms. The GPU was 42–85% busy, and the game kept about one processor core busy. The app used at most 943 MB of memory. The first launch built 1,149 stored pipelines in 10.2 s, and the session needed no pipeline that was not stored.

On an Apple Silicon Mac, muted and with the cap at 60, heists ran at 60.0 FPS in windows of 300 frames with the GPU 11–15% busy. Without a cap they ran at 76–103 FPS. The process used 1.9–2.1 GB of memory.

## Technical notes

PAYDAY 2 runs on Overkill's Diesel engine, with most of the game written in Lua. The [manifest](payday2_manifest.toml) names the `setjmp` and `longjmp` functions, declares five small functions that the analysis had merged, and translates `vexptefp` exactly. [game_fixes.cpp](game_fixes.cpp) holds the hooks into the game's code.

### Frame rate

The game asks its engine for a cap of 130 FPS, which the console never reached. On fast hardware it would run that fast and waste power. The hook on the engine's `cap_framerate` (`sub_824951E8`) keeps the cap at the value chosen in Settings. On the Mac both values hold: 60.0 and 30.0 FPS in windows of 300 frames. The game's clock follows real time at either value.

### Script errors

The game's Lua library was compiled as C++, so a protected call is a `try` block and an error is a C++ exception. The runtime has no support for C++ exceptions and would stop on the first one. The hooks run the protected call on the host with `setjmp`, and the throw returns to it. Errors that nothing catches end the game on a console too; here their message is written to the log first.

### Waiting for the GPU

The Direct3D library in the game checks whether the GPU has caught up with `sub_82691B78` and calls it again at once while the answer is "not yet". Its pauses translate to nothing, so a waiting thread would spin a whole core. The hook yields to other threads for the first millisecond of a wait and then sleeps 0.1 ms between checks. It was in place before the first run, so there is no measurement without it.

### Thread names

The game names its threads from outside. In the runtime, a name that arrives while the new thread is still storing its own first name can free the same text twice and end the app, as seen in other ports. Names that arrive before the thread has started are dropped. They only serve debuggers.

### Shader compilation

The app merges bundled recordings into its cache and displays **Preparing shaders** while Metal builds stored pipelines. A previously unseen shader can pause the game on first use. On macOS the recording is under `~/Library/Caches/rexgpu-xenos-metal/shaders/shareable/`. Use [the merge tool](tools/merge_shader_store.py) with only this title's recordings. Keep the files private because they contain game code.

### Opening heists for testing

The Mac test build passes `cmd lua <code>` and `cmd luafile <path>` to the game's own `loadstring`, at the start of a frame on the main thread. The recorder uses the game's functions to open a job at any day, put the player in one navigation segment after another, and call the police. Swapping the weapon in the middle of a heist this way led to crashes, so the recorder sets the loadout before the heist, as a player does. The phone build does not contain these commands.

### Occlusion queries

The renderer's iOS default (`fast`) and `strict` were compared on the Mac in the nightclub heist with time stopped, 10 pictures at each of two places. Neither flickered: the brightness stayed the same, and at most 0.3% of the picture moved.

### Leaving the app

On iOS the app asks the Metal driver to finish its work and stop (`RexMetalSetPaused`) when it loses the foreground, and resumes it on return. On the Mac the scripted gamepad makes the same call: pauses of 5 s, 0.2 s, 0.1 s and 45 s during a heist each reported the GPU idle, and play went on afterwards. On the phone the app lost the foreground for 6.8 s and was back at 59.1 FPS in its first full window and at 60.0 FPS from the next.

### Runtime patches

| Patch | Purpose |
| --- | --- |
| [0001](runtime-patches/0001-darwin-vm-region.patch) | Memory region queries on Darwin |
| [0002](runtime-patches/0002-ios-runtime-build.patch) | Build the runtime libraries for iPhoneOS |
| [0003](runtime-patches/0003-ios-metal-presentation.patch) | Present through the UIKit window's Metal layer |
| [0004](runtime-patches/0004-ios-guest-memory.patch) | Guest memory backing on iOS |
| [0005](runtime-patches/0005-stream-large-disc-images.patch) | Read large disc images in chunks when a whole-file mapping fails |
| [0006](runtime-patches/0006-ios-gpu-timing.patch) | GPU timing for the HUD |
| [0007](runtime-patches/0007-sdl-display-pixel-density.patch) | Selectable output pixel density |
| [0008](runtime-patches/0008-integer-resolve-destinations.patch) | Correct integer-format render-target copies |
| [0009](runtime-patches/0009-readback-size-limit.patch) | `gpu.xenos.readback_resolve_max_kb` |
| [0010](runtime-patches/0010-idle-yield-sleep.patch) | Idle workers sleep instead of spinning |
| [0011](runtime-patches/0011-guest-memory-uploads-at-submission-start.patch) | `gpu.vulkan.upload_guest_memory_at_submission_start` |
| [0012](runtime-patches/0012-pause-gpu-while-inactive.patch) | Stop GPU work while the app is not active |
| [0013](runtime-patches/0013-resolve-to-texture.patch) | `gpu.xenos.resolve_to_texture` |
| [0014](runtime-patches/0014-no-placeholder-pipelines.patch) | No render-thread stalls for shader compilation |
| [0015](runtime-patches/0015-reset-gpu-ring-on-initialization.patch) | Reset both GPU ring positions when a ring is initialized again |
| [0016](runtime-patches/0016-memexport-readback-changed-words.patch) | Copy back only the words a shader export changed |
| [0017](runtime-patches/0017-stream-large-packages.patch) | Read large STFS packages in chunks when a whole-file mapping fails |

Patches 0008, 0009 and 0011–0016 apply to the Vulkan fallback. On Metal, the app calls `RexMetalSetPaused` when it loses foreground access.

## Repository layout

| Path | Contents |
| --- | --- |
| `ios-app/`, `ios-cpu/` | UIKit host, controls, audio and CPU build |
| `mac-app/` | Windowed test host and scripted SDL gamepad |
| `metal-driver/` | Renderer adapter, patches and build scripts |
| `tools/`, `templates/` | Disc verification, shader merging and registration template |
| `local/` | Ignored private build files |

## License

The runtime patches and registration template retain the [ReXGlue license](third-party/ReXGlue-LICENSE). The driver headers mirror XeniOS and Xenia interfaces and retain their [license notice](third-party/XeniOS-LICENSE). The game and its assets belong to their respective owners.
