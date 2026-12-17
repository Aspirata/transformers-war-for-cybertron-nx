# Transformers: War for Cybertron for Nintendo Switch

> **Development ended with [build-101](https://github.com/Aspirata/transformers-war-for-cybertron-nx/releases/tag/build-101) on 17 December 2026.** The Switch port reaches campaign gameplay. Low frame rates, audio glitches and occasional freezes remain. No full playthrough has been verified.

This experimental port statically recompiles the Xbox 360 version of *Transformers: War for Cybertron* with ReXGlue. The Switch renderer processes Xenos commands through deko3d. A separate Windows build helped debug startup and the [first Decepticon mission](docs/builds.md#build-22--register-the-decepticon-campaign-callback). The project was developed with the help of ChatGPT 6.2 Sol Extra High.

**Source release.** You need your own [supported Xbox 360 disc dump](#pc-build). The repository and release exclude game files, recompiled game code, the NRO and shader packs. Follow the [Switch build instructions](#switch-build) and [offline shader guide](#prepare-the-switch-shaders-offline) to generate them locally.

## Final Switch results

| Test | CPU / GPU / RAM (MHz) | Observed performance |
|---|---|---|
| Rotating planet menu, build-100 | 1020 / 768 / 1600 | 22.19 FPS over 1,152 frames, up from 20.89 in build-95 |
| Autobot campaign, build-101 | 1326 / 768 / 1600 | 20.4, 17.9 and 14.5 FPS in the last three ten-second renderer windows |

The port missed its 30 FPS target. In the busiest window of the final run, GPU work took 52.24 ms per frame with another 16.71 ms between jobs. Raising the CPU clock alone gave no clear improvement in the previous campaign run. These figures describe specific scenes and clock samples. See the [hardware results](docs/switch-results.md) for the comparison and its limits.

Build-101 changed how the audio mixer and render callback wait for new data. The tester heard no repeats during the elevator dialogue, but they returned after leaving the elevator. Crackling and stutter remain possible. All 335 shaders captured in the last run matched the installed pack. Other scenes may still have missing effects or geometry, and compiling new shader variants can cause pauses.

## Switch demo

Switch gameplay recordings from November 22, 2026, on build-60: [campaign gameplay](docs/videos/switch-campaign-gameplay.mp4) and [turret combat](docs/videos/switch-turret-gameplay.mp4). The performance overlay shows the overclock and FPS during each recording.

Captured during hardware testing of build-60 (local attempt 64, run 044):

![Campaign gameplay on Switch](docs/images/switch-build-60-view-3.png)

![A campaign scene on Switch](docs/images/switch-build-60-view-5.png)

## Development documentation

- **[Porting an Xbox 360 UE3 game to Switch](docs/ue3-porting-lessons.md)** walks through a real shader container, compares disc programs with live captures and explains how we tracked rendering, streaming and audio defects. It includes a Python check you can run on your own shader packs.
- [Final build record](docs/builds.md#build-101---wake-the-audio-mixer-and-render-callback-on-data-events) covers the exact toolchain, audio changes and hardware checks.
- [Build history](docs/builds.md) records the working builds, rejected changes and remaining issues.
- [Shader inventory](docs/shader-inventory-research.md) and [UE3 port comparisons](docs/vibeporter-port-research.md) document findings for developers continuing the work.
- [UE3 Xbox 360 porting research](UE3_Xbox360_Switch_References.md), [early Switch research](docs/early-switch-research.md), and the [reference index](reference-docs/README.md) collect research and related ports, including findings useful to other projects.

## Building the port

The following instructions are for an experimental development build. Game content, generated files, shader captures, and build outputs stay on your machine.

## PC build

Use your own uncompressed Xbox 360 disc image or an extracted game directory containing `default.xex` and `TransGame/`. The bootstrap currently accepts one executable revision, Title ID `4156084C`, Media ID `02619995`, version `0.0.0.4`. See the [input fingerprints](UE3_Xbox360_Switch_References.md#war-for-cybertron-discs-and-packages).

On Windows x64 or Linux x64, install these prerequisites once.

- Python 3.11 or newer.
- The matching [ReXGlue SDK 0.10.0 release](https://github.com/rexglue/rexglue-sdk/releases/tag/v0.10.0). Unzip it into `out/deps/` so the CLI is at `out/deps/win-amd64/bin/rexglue.exe` or `out/deps/linux-amd64/bin/rexglue`. To use a different install directory, pass `--sdk PATH` or set `REXSDK` to the SDK prefix.
- For ISO input, [extract-xiso](https://github.com/XboxDev/extract-xiso/releases). Put the extractor on `PATH`, pass `--extract-xiso PATH`, or unzip the release into `out/deps/extract-xiso/` if the archive contains `artifacts/extract-xiso` or `artifacts/extract-xiso.exe`. Allow about 7 GB for the extracted game, plus space for generated C++ and compiler outputs.
- For native compilation, CMake 3.25+, Ninja, and Clang 20+. On Windows, use a Visual Studio Developer Command Prompt for the x64 C++ build tools and Windows SDK, with `clang++` on `PATH`. On Linux, make `clang++-20` available and install the SDK's host development dependencies. [ReXGlue build workflow](https://github.com/rexglue/rexglue-sdk/blob/v0.10.0/.github/workflows/_build-platform.yaml)

For an existing portable Windows toolchain, `build.cmd` can load an optional `out/deps/pc-env.cmd` to set its environment for that build. Keep the file local to the checkout.

Run the entry point for your system and enter the image path at the prompt. You can also supply the path as the first argument.

```bat
build.cmd "D:\Games\War for Cybertron.iso"
```

```sh
sh ./build.sh "/path/to/War for Cybertron.iso"
```

PC Debug is the default. Add `--codegen-only` to inspect the ReXGlue result without the compiler toolchain. Linux native execution still needs verification.

Use `build.cmd extracted --pc-config relwithdebinfo` to select the matching ReXGlue runtime and graphics plugin with symbols for Windows bring-up. This configuration passes the vertex-fetch assertion observed with the Debug plugin during frontend loading. See the [desktop comparison](docs/builds.md#build-13--compare-the-desktop-launch-with-the-non-debug-graphics-module).

Each invocation writes a log under its sequential number, for example `out/attempts/23/build.log`. The script keeps generated source and compiler outputs under that attempt and caches extracted images by ISO SHA-256 under `out/game-data/`. Keep those folders local.

## PC launch

After a successful Windows build, run `run-pc.cmd`. It prints the number of the newest compiled build it can launch and warns if the build's recompilation fixes differ from the current workspace. It passes the game directory used by that build to ReXGlue and stores user data under `out/pc-user-data/`.

If Windows reports a missing debug CRT DLL, use the debug runtime from your Microsoft C++ and Windows SDK installation. For a portable toolchain, set `WFC_WINDOWS_DEBUG_RUNTIME_DIR` to the directory containing the x64 debug runtime DLLs before building. The Debug build copies the required DLLs next to the local executable. Keep these Microsoft Debug DLLs in your local build directory.

## Switch build

Install the host ReXGlue CLI and build tools listed above. Also install devkitA64, libnx, deko3d, UAM and switch-tools from [devkitPro](https://devkitpro.org/wiki/Getting_Started). Check out the [Horizon ReXGlue source](https://github.com/nx-mod/rexglue-sdk-nx/tree/f961303fe3c6e3a90905b379ff4bf3de9a35a757) at revision `f961303fe3c6e3a90905b379ff4bf3de9a35a757` and run `python tools/switch_setup.py` from the SDK root to prepare its dependencies and the Horizon FFmpeg configuration. Place the SDK in `out/deps/rexglue-sdk-nx/` or supply its location with `--switch-sdk PATH`. Set `DEVKITPRO` or pass `--devkitpro PATH`.

```bat
build.cmd extracted --target switch
```

```sh
sh ./build.sh extracted --target switch
```

Both entry points accept an ISO in place of `extracted`. A successful build writes `out/attempts/<number>/switch/wfc.nro`. The Switch target starts the recompiled title and connects Xenos command processing to deko3d.

To use a custom Homebrew Menu icon, place a 256×256 JPEG at `out/wfc-icon.jpg` before building. If it is absent, the build uses the libnx default icon. Supply artwork you have the right to use; this project does not distribute the optional image.

For a hardware check, place the NRO at `sdmc:/switch/wfc/wfc.nro` and the supported extraction at `sdmc:/switch/wfc/game/`, with `default.xex` and the complete `TransGame/` directory directly inside `game/`. Start **Transformers: War for Cybertron** from the Homebrew Menu in application mode. A black screen may appear while startup runs. After the run, check `sdmc:/switch/wfc/logs/` for the attempt number, guest entry, first Direct3D calls and any errors. See [the build history](docs/builds.md) for the expected result of each build.

### Reproducing build-101

The final hardware test used the audio wake option, both local shader packs, the offline cache, pixel input masks and gamma programs generated with the menu capture. Prepare the files below first. A first run without the capture-derived files lets you collect shaders from your own copy. Then rebuild with the following settings. Leaving `WFC_AUDIO_WAKE` unset retains build-100 audio timing.

On Windows in PowerShell, from the repository root, run

```powershell
$env:WFC_AUDIO_WAKE = 'ON'
$env:WFC_SWITCH_PS_INPUTS = (Resolve-Path 'out/wfc-ps-inputs.inc').Path
$env:WFC_SWITCH_GAMMA_PROGRAMS = (Resolve-Path 'out/wfc-gamma-programs.inc').Path
.\build.cmd extracted --target switch
```

On Linux, run

```sh
WFC_AUDIO_WAKE=ON WFC_SWITCH_PS_INPUTS="$PWD/out/wfc-ps-inputs.inc" \
  WFC_SWITCH_GAMMA_PROGRAMS="$PWD/out/wfc-gamma-programs.inc" \
  sh ./build.sh extracted --target switch
```

The final test used this SD card layout. The number in the NRO metadata identifies a local build attempt. It can differ from the release number.

```text
sdmc:/switch/wfc/
├── wfc.nro
├── wfc-shaders-disc.bin
├── wfc-shaders.bin
├── cache/
│   └── wfc-offline.dksh
└── game/
    ├── default.xex
    └── TransGame/
```

For performance comparisons, the default Switch build records presentation intervals, GPU job timings and gaps. Set `WFC_RENDER_TRACE=ON` before a fresh build to time the six CPU stages of each draw and save command delivery windows. Decode them with `python tools/wfc_command_trace.py path/to/wfc-feed-file.bin`. Set `WFC_GPU_DIAGNOSTICS=ON` to sample pixels and draw counters every 120 frames and profile individual draws every 20 seconds. These probes can introduce stalls. The intro capture option also enables GPU diagnostics.

### Prepare the Switch shaders offline

Build the external `ds_hlsl` tool from the [pinned Gears of War 2 reference](https://github.com/VasilkovND/gears2-nx/tree/c202b045cce00c96b040b095eb8e5250c7c83b59). Use its matching `shaders/XenosRecomp/shader_common.h` and DXC. The disc scanner also uses the LZO2 and xxHash shared libraries. Supply `--lzo PATH --xxhash PATH` when Python cannot find them.

```text
python tools/wfc_disc_shaders.py extracted out/wfc-shaders-disc.bin --translator path/to/ds_hlsl --common path/to/shader_common.h --dxc path/to/dxc
cmake -S tools/shader-cache -B out/wfc-dksh-host -DSDK=path/to/rexglue-sdk-nx -DCMAKE_BUILD_TYPE=Release
cmake --build out/wfc-dksh-host --config Release
python tools/wfc_shader_cache.py --pack out/wfc-shaders-disc.bin --host path/to/wfc_dksh_host --uam path/to/uam --work out/wfc-dksh-work --output out/wfc-offline.dksh --all-alpha
```

Use SPIRV-Cross revision `f11ba9f0b21ba8fc15153d50a2a1ae31ab1cf8f7` for the host tool. Use `-DCROSS=PATH` if it is outside the SDK. A captured shader pack can be passed to the cache builder with another `--pack PATH`. To include variants requested by a playtest, pass its log with `--run-log PATH` and the SDK's `nfsmw_dksh.bin` with `--observed PATH`.

Copy `wfc-shaders-disc.bin` next to `wfc.nro` and `wfc-offline.dksh` to its `cache/` folder. The renderer loads SPIR-V and DKSH payloads on demand. It can compile a variant when a draw requests a state outside the offline cache.

To precompute pixel shader input masks for a Switch build, run the following command using the same host tool and shader packs. Set the environment variable `WFC_SWITCH_PS_INPUTS` to the absolute path of the resulting include before running the Switch build. The renderer looks up the compiled table by SPIR-V fingerprint and uses SDK reflection for additional shaders.

```text
python tools/wfc_ps_inputs.py --host path/to/wfc_dksh_host --pack out/wfc-shaders-disc.bin --pack out/wfc-shaders.bin --output out/wfc-ps-inputs.inc
```

To specialize the intro HDR pixel shader and the 12-texture HDR material for exact gamma masks, generate the optional include with the same SDK host tool and UAM. Set `WFC_SWITCH_GAMMA_PROGRAMS` to the absolute path of this include before configuring the Switch build. The generated programs come from the user's disc pack. For the campaign mask pair `77777000/00007777`, the material uses constant masks for slots 0–4 and 7–11. Other covered pairs use the existing slots 8–11 specialization.

```text
python tools/wfc_gamma_variants.py --pack out/wfc-shaders-disc.bin --host path/to/wfc_dksh_host --uam path/to/uam --output out/wfc-gamma-programs.inc
```

For the optional menu optimization, append `--menu-pack out/wfc-shaders.bin` to the command above using a pack generated from your own menu capture. Build-100 retains the three programs that matched their original outputs in run 106. Motion blur and depth-of-field compositing require zero masks. The HDR material requires the exact pair `77777770/00000007`. The renderer rejects the other three experimental programs even with an older include. See [the build history](docs/builds.md) for measurements and test conditions. Omit this option to keep the original menu shaders.

To check the optimized menu shaders on hardware, configure with that include and `WFC_MENU_PROBE=ON`. Up to three early readbacks can briefly pause the menu. Look for one `WFC menu verification` line per pass and `WFC menu material` lines for the sampled material states. A missing comparison means the check did not run. A zero value for `original changed` means the draw made no visible change to the incoming target, so the comparison is inconclusive. Set the option back to `OFF` for normal builds.

To fill gaps, use a `logs/wfc-shaders-<number>.xsh` capture from the Switch run:

```text
python tools/wfc_shaders.py path/to/capture.xsh out/wfc-shaders.bin --translator path/to/ds_hlsl --common path/to/shader_common.h --dxc path/to/dxc
```

Repeat `--extra-capture path/to/another.xsh` to merge additional runs of the same executable revision. Place `out/wfc-shaders.bin` alongside `wfc.nro`. Exact capture matches take priority over the disc library. Captures and shader packs contain data from your copy of the game, so keep them local.

## Development notes

- [Repository instructions](AGENTS.md)
- [Build history](docs/builds.md)
- [Terra's Xbox 360 UE3 porting research](UE3_Xbox360_Switch_References.md)

## License

The project's own source is licensed under [GPL-3.0-only](LICENSE). Third-party material retains its own terms; see [third-party notices](THIRD_PARTY_NOTICES.md). The original game and its assets are not covered by this license.

