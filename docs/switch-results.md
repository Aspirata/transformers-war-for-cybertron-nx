# Switch test results

**Build-101 was the final hardware build.** It reached the Autobot campaign on Switch. The tester heard clear dialogue in the elevator, then the audio began repeating again after leaving it. The last three ten-second renderer samples in run 110 measured 20.4, 17.9 and 14.5 FPS. See the [final campaign tests](#final-campaign-tests) for the recorded clocks and audio counters.

Build-100 averaged **22.19 FPS** in the rotating planet menu at CPU 1020 MHz, GPU 768 MHz and RAM 1600 MHz. That is 6.2% above build-95 over the same menu interval. The target was 30 FPS. In the ten-second window with 728 draws per frame, GPU work averaged 39.33 ms per frame with another 8.79 ms between GPU jobs. Eliminating the gaps alone would still leave more than 33.33 ms of GPU work per frame.

Build-100 passed the menu check on Switch. It keeps the three shader programs that matched their reference draws, restores the original for a fourth and makes detailed CPU timing and command traces optional. The player noticed no new visual defects in the menu in run 107. Run 108 reached the Autobot campaign with low frame rates and audible problems.

## What ran

The project statically recompiles the Xbox 360 executable and processes Xenos GPU commands through ReXGlue and deko3d. Earlier builds reached campaign gameplay on Switch and the first Decepticon mission on Windows. The [gameplay recordings](../README.md#switch-demo) show an earlier build at different clocks. The full campaign has not been verified. Freezes, missing effects and gaps in shader coverage remain possible.

## Comparable menu measurements

Each row covers the same 1,152 frames between the first glyph atlas log entries with check counts 128 and 1280. This aligns menu progress across different intro lengths and excludes the initial readbacks. FPS here measures renderer progress. The [build history](builds.md) also records presentation intervals and ten-second GPU summaries. These are individual runs, with no estimate of run-to-run variance.

| Build | Run | Elapsed time | FPS | ms/frame | Outcome |
|---|---:|---:|---:|---:|---|
| 95 | 101 | 55.141 s | 20.89 | 47.87 | Reference before menu shader changes |
| 96a | 102 | 51.899 s | 22.20 | 45.05 | Rejected after visible darkening |
| 96b | 103 | 54.946 s | 20.97 | 47.70 | Original shaders with paired checks |
| 97 | 104 | 52.687 s | 21.86 | 45.74 | Two post-processing variants |
| 98 | 105 | 52.752 s | 21.84 | 45.79 | Verified both post-processing variants |
| 99 | 106 | 51.753 s | 22.26 | 44.92 | One of two new material variants differed |
| 100 | 107 | 51.915 s | 22.19 | 45.07 | Three verified variants, detailed traces off |

Build-100 was 0.3% slower than build-99 and 1.6% faster than build-98 on this interval. Both shader selection and diagnostic settings changed. These runs cannot isolate the effect of removing profiling overhead. In a separate presentation measurement, swaps 1201–2641 averaged 22.37 FPS in build-100, including one interval over 100 ms.

## Autobot campaign

The player reported crackling, stutter, echo and no perceptible FPS improvement after raising the CPU clock. In run 108 the last two ten-second profiler intervals sampled at 1020 MHz showed 13.5 and 12.8 FPS. After a transition through 1581 MHz, the three intervals sampled at 2499 MHz showed 11.5, 12.2 and 10.7 FPS. GPU and memory clocks stayed at 768 and 1600 MHz. The player moved through the level during the run, so this cannot establish the effect of frequency alone.

The renderer logged separate ten-second windows. Two windows with similar draw counts illustrate why higher CPU clocks gave no clear benefit during this run.

| Window ending | Draws/frame | FPS | ms/frame | GPU work (ms/frame) | Gaps between GPU jobs (ms/frame) |
|---|---:|---:|---:|---:|---:|
| 19:39:06 | 1,443 | 15.2 | 65.79 | 45.70 | 20.13 |
| 19:39:56 | 1,446 | 10.6 | 94.34 | 51.28 | 43.06 |

GPU work alone exceeded the 33.33 ms frame budget in both windows. The gaps more than doubled. One guest thread still used about 99% of one core in all three high-clock samples. The trace does not identify what that thread was doing or which dependency delayed the GPU. All 339 captured shaders matched the installed pack.

The stereo PCM sent to audout already contained strongly correlated blocks separated by 4,096 samples (85.33 ms at 48 kHz). The worst window had 457 of 1,876 audible pairs above 0.99 correlation. The last two windows each had zero of 1,920 despite low FPS. The mixer reported no requests without data or clipped samples in the late intervals. These counters detect a repeated waveform. They cannot explain every audible glitch or locate the original delay.

### Final campaign tests

Build-101 kept the build-100 renderer and enabled event notifications for two audio waits. Both runs 109 and 110 reached gameplay. The tester reported that dialogue stopped repeating in the elevator and that repeats returned after leaving it. The logs do not mark the elevator exit, so the exact scene boundary comes from the tester.

| Build / run | Window ending | Draws/frame | FPS | ms/frame | GPU work (ms/frame) | GPU gaps (ms/frame) |
|---|---|---:|---:|---:|---:|---:|
| 100 / 108 | 19:39:06 | 1,443 | 15.2 | 65.79 | 45.70 | 20.13 |
| 101 / 110 | 21:01:28 | 1,461 | 14.5 | 68.97 | 52.24 | 16.71 |

At similar draw counts the final window ran 0.7 FPS slower. Frame time rose by about 3.2 ms, with 6.54 ms more GPU work and 3.42 ms less idle time between jobs. The CPU samples were 1020 MHz around the earlier window and 1326 MHz during the last run's campaign. GPU and memory were 768 and 1600 MHz in both. Draw counts alone cannot match the scene or isolate a performance effect from the audio change. The surviving profiler log covers run 110 only. Run 109 fell to 10.9 FPS at 1,694 draws/frame, with 37.35 ms of GPU work and 53.13 ms of gaps.

In run 109 two consecutive windows had 279 and 72 strong matches out of 1,920 audible pairs each. In run 110 the last four full audio reports counted 0/1,920, 1/1,920, 0/1,920 and 198/1,906. In the last window the mixer recorded 1,028 early wakes and the render callback 1,904 per 1,920 calls each. Both waits responded to notifications, yet the 85.33 ms repetition remained audible. The last gameplay profiler sample recorded no missing client data or clipping. The available evidence does not establish a general audio fix.

The final capture contained 114 vertex and 221 pixel shaders. All matched the installed pack byte for byte. The crash report was unchanged from run 108. These checks cover only the tested path. Full campaign completion, stability and complete shader coverage remain unverified.

To reproduce the test, follow the [build-101 setup](../README.md#reproducing-build-101) and replay the Autobot elevator and the area beyond it. Record dialogue and combat separately. Keep clocks and camera position fixed between runs and allow at least 12 seconds after an audible repeat for the PCM log to update.

## What the image checks found

Run 103 isolated two variants that darkened sampled output. The low-resolution pass reduced mean RGB by 5.6–6.1% and the final upscale by 51.3–54.5%. These values describe intermediate output samples. They do not measure display brightness.

Run 106 recorded the incoming render target, the original draw and the optimized draw over a 1040×592 region. Each comparison covered 615,680 pixels including alpha. The first count below confirms that the reference draw changed the target. The second compares the original and optimized outputs.

| Pixel shader fingerprint | Pixels changed by original | Pixels differing in replay | Decision |
|---|---:|---:|---|
| `65E75EE8C41ECFD9` | 148,993 | 0 | Keep HDR material |
| `6A46AACB642DC6C8` | 68,565 | 44,123 | Restore original |
| `47EDB872AB95A093` | 71,352 | 0 | Keep motion blur |
| `087231D16206E0E0` | 580,194 | 0 | Keep depth-of-field composite |

The checks cover the sampled draws. A mismatch can arise from the program or replay conditions. The cause of the discrepancy in `6A46AACB642DC6C8` remains unresolved. All 113 shaders captured in run 106 matched the installed guest bytecode. That establishes coverage only for the tested path.

## Reproducing the test

1. Follow the [Switch build instructions](../README.md#switch-build) with your own Xbox 360 dump, Title ID `4156084C`, Media ID `02619995`, version `0.0.0.4`. Verify `default.xex` SHA-256 `107314b11111cef557b9bcee243b0a865c964f59cde99030c152265033934b22`.
2. Generate the offline shader cache, pixel input table and gamma include with the menu capture. Use the same packages for each comparison. Keep the optional traces and probes off for ordinary play.
3. Check the actual clocks in the profiler log. Stay on the rotating planet screen without input for 75 seconds. Use the timestamps and frame numbers in the two `WFC glyph atlas frame` entries above. Divide the frame difference by elapsed seconds. Check presentation, GPU work and gaps independently at similar draw counts.
4. For a separate verification run, enable `WFC_MENU_PROBE`. Check the selected program hashes and both mask words. Treat a missing comparison or an unchanged reference target as inconclusive.
