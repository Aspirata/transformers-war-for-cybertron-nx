# Porting an Xbox 360 UE3 game to Switch · Lessons from War for Cybertron

We extracted 3,573 distinct shaders from the disc. Our first campaign test with the disc library still missed 12 vertex shaders. The missing programs affected roughly 17,000 draws per 120 frames in sustained gameplay, including draws that wrote depth. A small hole in the shader list can leave a large hole in the image.

This guide explains how we found those programs, how we checked the result and where we looked when every shader matched but the image was still wrong. It follows the [build-101 source](https://github.com/Aspirata/transformers-war-for-cybertron-nx/tree/build-101) through the Xbox 360 GPU command stream (PM4), ReXGlue and deko3d. A port intercepting Direct3D calls earlier can still use the package scanner and comparison method. Capture at the point where that renderer actually selects the program.

## Where to start

| Symptom | First comparison | Next step |
|---|---|---|
| An indirect call fails after a menu transition | Guest target address vs generated function map | [Check function boundaries and callbacks](#get-to-a-reproducible-scene) |
| The disc appears to contain very few shaders | One captured pixel program vs one expanded package | [Prove the scanner on one program](#prove-the-scanner-on-one-program) |
| Pixel shaders match but almost no vertex shaders do | Original VS at registration vs live VS at submission | [Trace vertex fetch changes](#follow-vertex-shaders-through-registration) |
| A scene is missing geometry | Skipped draw pairs, depth writes and exact program bytes | [Measure coverage](#measure-coverage-on-the-device) |
| The first visit to a room stalls | Guest program hits vs native variant misses | [Check the native cache](#compile-for-the-draw-state) |
| A full shader match still produces bad shadows, text or lighting | Last correct input vs first bad output in the same frame | [Follow the image backwards](#follow-the-image-backwards) |
| Higher CPU clocks barely change FPS | GPU execution, gaps between jobs and presentation intervals | [Measure where frame time goes](#measure-where-frame-time-goes) |

## Get to a reproducible scene

Record the executable hash before borrowing any address or data layout. All addresses, offsets, flags and expected counts below belong to WFC Title ID `4156084C`, Media ID `02619995`, version `0.0.0.4`, `default.xex` SHA-256 `107314b11111cef557b9bcee243b0a865c964f59cde99030c152265033934b22`. Our packages report version 511 and licensee 144. The [build record](builds.md#build-101---wake-the-audio-mixer-and-render-callback-on-data-events) pins the tools and SDK.

We got the game to the main menu on Windows in build-16 and into the first Decepticon mission in build-22. This gave us a way to test guest control flow before adding Switch rendering and scheduling issues.

- **An unmapped call can be a split function.** In build-9, internal returns had split three methods referenced by one vtable. Check the caller, adjacent table entries, branch targets, early returns and tail calls before changing a function span. Look for external callers into the proposed range.
- **A callback can be absent from a search for direct calls.** In build-22 the guest constructed `0x82A30FB0` with `lis` and `addi`, then stored it. The short function adjusted an argument and tail-called a virtual method. Find the store that supplied the pointer, check the instructions in the mapped image and register the verified target in your [codegen overrides](../recomp/wfc-overrides.toml). Replay the transition that actually called it.

On Switch, record the installed NRO hash, local attempt, run number, clock samples and a repeatable camera path. Our useful checkpoints were the rotating planet, entering a submenu for the first time, the Autobot elevator facing the city and the room beyond it. Keep a second scene that uses the same systems differently. A fix for a menu package read failed to cover a campaign load.

## Prove the scanner on one program

We spent time looking for another layer of compression because the first pass found only nine distinct candidate pixel programs. The search pattern contained the **regular expression operator** `0x2A` (`*`). It changed what the scanner looked for. The corrected [disc scanner](../tools/wfc_disc_shaders.py) escapes the binary prefix and permits only the two observed stage bytes.

```python
import re

tag = re.compile(re.escape(bytes.fromhex("10 2a 11")) + rb"[\x00\x01]")
assert tag.fullmatch(bytes.fromhex("10 2a 11 00"))
assert tag.fullmatch(bytes.fromhex("10 2a 11 01"))
assert not tag.fullmatch(bytes.fromhex("10 11 00"))
assert not tag.fullmatch(bytes.fromhex("10 2a 11 02"))
```

For a new title, capture a working pixel shader first. Search for its complete guest byte sequence in raw and expanded data. Check the byte order against the capture writer. A match gives you a known location from which to work backwards to the enclosing record. Keep it as a regression test. Searching only packages with names like `AllShader` missed our useful example.

If you have no working draws yet, instrument the command processor **before** it drops an untranslated shader. At program load, save the stage, guest address, word count, fingerprint and original bytes. At draw time, log the active VS/PS pair, depth-write state and a count of skipped draws per pair. Start with a short boot capture. Prioritize programs that unblock the most draws, especially full-screen or depth-writing passes. Our [capture writer](../recomp/switch/graphics.cpp) records both recognized and unknown programs so a later run can also catch regressions.

### A worked example from Engine.xxx

| Coordinate | Value on the verified disc |
|---|---|
| File | `TransGame/CookedXenon/Engine.xxx` |
| Start of compressed stream in file | `0xB3B2A` |
| Container start in expanded stream | `0xFA218` |
| Serialized length at start minus four | `0x18C` |
| Stage, virtual size, physical size | `0x102A1100` (PS), `0x120`, `0x6C` |
| Physical offset, program length | `0`, `0x6C` (108 bytes) |
| Program start in expanded stream | `0xFA218 + 0x120 + 0 = 0xFA338` |
| XXH3-64 of the original 108 bytes | `c4c6c1ca50b7daec` |

The container offsets are relative to the **expanded stream**. Adding them to the compressed file offset gives the wrong bytes. Our positive control matched a captured pixel shader byte for byte.

To check the example before installing any shader compiler, save the following as `check_anchor.py` at the repository root. Run `python check_anchor.py extracted` with LZO2 and xxHash available. If Python cannot locate the libraries, append the paths to their shared libraries in that order. This example deliberately uses the known WFC location. For another title, substitute a verified sample of your own.

```python
import sys
from pathlib import Path

sys.path.insert(0, "tools")
from wfc_disc_shaders import containers, load_decoder, load_hasher, regions

decode = load_decoder(Path(sys.argv[2]) if len(sys.argv) > 2 else None)
fingerprint = load_hasher(Path(sys.argv[3]) if len(sys.argv) > 3 else None)
package = Path(sys.argv[1]) / "TransGame/CookedXenon/Engine.xxx"
stream = package.read_bytes()[0xB3B2A:]
assert stream.startswith(bytes.fromhex("9e 2a 83 c1"))
parts = regions(stream, decode)
next(parts)  # regions yields the raw bytes first
expanded = next(parts)
record = expanded[0xFA218 - 4 : 0xFA218 + 0x18C]
assert list(containers(record)) == [(True, bytes(expanded[0xFA338:0xFA3A4]), None)]
key = fingerprint(bytes(expanded[0xFA338:0xFA3A4]))
assert key == 0xC4C6C1CA50B7DAEC
print(f"PS {key:016x}, 108 bytes")
```

### Expand packages and validate the container

1. Walk every `TransGame/CookedXenon/*.xxx`. Scan both the stored bytes and the expanded streams. WFC's `regions()` checks the big-endian tag `9E 2A 83 C1`, block size `0x20000`, stored total and expanded total. Treat tag hits as candidates until the entire block table fits and its lengths agree.
2. Read each pair of big-endian stored and expanded lengths. Check the last partial block, the sum of stored lengths and file bounds. Decode each block with LZO1X and require the exact declared output size. Join blocks within the same stream before scanning so a record crossing a block boundary survives.
3. At candidate offset `C`, read the following big-endian fields. PS means pixel shader, VS means vertex shader. These are WFC observations to rederive for another game.

| Field | Interpretation |
|---|---|
| `C - 4` | Serialized length, which must equal `V + P` |
| `C` | `0x102A1100` for PS or `0x102A1101` for VS |
| `C + 4`, `C + 8` | Virtual size `V` and physical size `P` |
| `C + 24` | Offset `H` of a header inside the virtual part |
| `C + H`, `C + H + 4` | Offset `O` within the physical part and byte length `N` |
| `[C + V + O, C + V + O + N)` | Raw guest program |

4. Require the complete record to fit, the stage header to lie inside `V`, `O % 4 == 0`, `N > 0`, `N % 12 == 0` and `O + N <= P`. Check vertex declaration bounds too. See `containers()` for the WFC size limits and large-declaration handling.
5. Keep the path, stream offset, expanded offset, stage and guest bytes while investigating. Deduplicate by stage and original bytes. Use XXH3-64 as an index and reject a repeated key with different bytes or incompatible declaration metadata. Preserve the byte order used by the command processor.

A fresh read-only scan of the supported dump reproduced **2,438 packages → 24,717 streams → 90,470 blocks**. We found **259,248 validated occurrences in 451 packages**, representing **345 VS and 3,228 PS**. Every distinct program matched its record in the final disc pack. That is complete coverage of the containers this scanner recognizes. It cannot count unrecognized formats or programs created or patched at runtime.

For another title, replace the path, revision check, decoder assumptions and expected totals together. Keep the bounds checks and test a deliberately truncated record. The production WFC tool stops if the executable or per-stage counts differ. Simply removing those checks can turn a partial scan into an apparently successful build.

## Follow vertex shaders through registration

In the initial comparison, **424 of 428 live PS** matched disc programs exactly, alongside **0 of 175 live VS**. This asymmetry was useful. The scanner could already find the right payloads for one stage. We next followed the vertex data between package loading and submission.

1. **Before patching**, [the registration hook](../recomp/switch/main.cpp) at `0x82486FB8` calls [`RegisterSwitchVertexShader`](../recomp/switch/graphics.cpp). This XEX stores the virtual part at `object + 0x368` and passes a physical copy in `r4`. Record the original program fingerprint against the address the GPU will see. Re-establish this mapping when storage is reused.
2. **At PM4 load**, compare the live bytes with the registered original. Keep exact capture lookup first, then exact disc lookup. A differing hash can still refer to the same body with a different vertex fetch layout.
3. **For a candidate alias**, decode the EXEC clause sequencing bits to identify fetch slots. ALU and texture instructions can occupy similar slots. Preserve control flow and register operands. Verify the effective vertex index and whether the channel mapping can be represented. [`VertexShape`, `Compatible` and `CanRemap`](../recomp/switch/shader-library.h) show the checks. If several compatible bodies remain without a registration to disambiguate them, leave the lookup unresolved and capture it.
4. **At draw time**, bind the actual live offsets, strides, formats and buffer lengths. Compare the geometry, including depth, in motion. A match after masking fetch bits is only a way to find candidates.

We initially rejected **37 VS**. Of these, 34 fetched with computed indices rather than always reading through `r0.x`. Three contained 17, 20 and 21 fetch instructions despite using only 8, 7 and 8 distinct usage/index pairs. Counting unique attributes underestimated the required descriptor space. We added bounded shader-side reads and a shared 32-entry table for these paths. The [packer](../tools/wfc_shaders.py) and [renderer overlay](../recomp/switch/CMakeLists.txt) must agree on every descriptor field. The [investigation](shader-inventory-research.md#the-37-vertex-shaders-rejected-by-the-wfc-packer) lists the controls that separated translator errors from binding errors.

## Compile for the draw state

The [reproduction commands](../README.md#prepare-the-switch-shaders-offline) cover four different file types. Preserve each boundary when adapting the pipeline. It makes a failure much easier to localize.

| File | Identity and contents | What a successful check establishes |
|---|---|---|
| `wfc-shaders-<attempt>.xsh` (XESH) | Stage, guest key and live microcode | A particular program reached the capture point |
| `wfc-shaders-disc.bin` (WFCS) | Original guest bytes, binding metadata and SPIR-V | A recognized disc program translated |
| `wfc-shaders.bin` (WFCS) | Same format, built from merged live captures | The runtime can prefer the exact patched program |
| `cache/wfc-offline.dksh` (WFDK) | Native DKSH indexed by SPIR-V fingerprint, masked specialization and variant | A particular native draw state has a cached binary |

**Guest program → SPIR-V.** We reconstructed input containers for the [pinned Gears 2 translator](https://github.com/VasilkovND/gears2-nx/tree/c202b045cce00c96b040b095eb8e5250c7c83b59/shaders), used its matching HLSL header and compiled with DXC. Keep explicit varying locations when unused inputs disappear. If the pixel shader reads slots 0 and 2, compacting its second input to slot 1 can connect the wrong data despite successful compilation. Check sampler dimensions, constant bank sizes and discard behavior as part of the interface. WFC's 256-entry pixel constant bank and gamma transformations need independent verification in another title.

**SPIR-V → native binary.** The [host tool](../tools/wfc_dksh_host.cpp) uses the SDK's conversion path. The [cache builder](../tools/wfc_shader_cache.py) applies the specialization mask, generates GLSL and runs UAM. The VS output mask and PS mode change the variant. A hit on guest bytecode alone says nothing about a native cache hit. Use `--run-log` for observed draw states and `--observed` for keys from the SDK cache. Keep the host transforms aligned with the [Switch overlay](../recomp/switch/CMakeLists.txt) when either changes.

**Memory and validation.** Our disc library grew to 75,991,808 bytes. The old 32 MiB capture-pack limit was too small for a combined library. We indexed the two files separately and loaded payloads on demand. The final [offline cache](../recomp/switch/offline-dksh.h) had **55,643 state keys pointing to 51,266 distinct DKSH payloads**. We checked every indexed payload's size, magic and CRC32 and counted distinct binaries by SHA-256. Several keys can share one binary. On a miss, preserve the specialization. WFC can use a VS keeping all outputs or a compatible PS with early depth disabled, then fall back to compilation.

## Measure coverage on the device

The most useful experiment was to ask which shaders would disappear if we removed either pack. We did this offline by exact byte comparison. The table counts **distinct guest programs** in Autobot run 110. It excludes any possible runtime aliasing through compatible vertex layouts.

| Where the live program matched | VS | PS | Total |
|---|---:|---:|---:|
| Disc pack only | 0 | 49 | 49 |
| Capture pack only | 114 | 4 | 118 |
| Both packs | 0 | 168 | 168 |
| Neither | 0 | 0 | 0 |
| **Live capture** | **114** | **221** | **335** |

Across the full libraries, **3,573 disc + 616 captured − 421 shared = 3,768 unique stage/key pairs**. In the last run the renderer reported 286 payloads from the capture pack, 49 from disc and zero compatible VS substitutions. The 286 is exactly 118 + 168 because capture lookup has priority. The result covers this path through the game. A different mission can still introduce a new shader.

### Repeat the check on your own files

1. After each run, copy the XESH file, both **installed** WFCS files and the log into a separate directory. [The capture writer](../recomp/switch/graphics.cpp) truncates the file at startup, uses the local attempt number rather than the run number, and limits records to an 8 MiB budget. Two launches of the same NRO can overwrite one another. We have logs for runs 109 and 110 but only the last capture for that attempt.
2. Save this example as `audit_wfc.py` in the repository root. Run `python audit_wfc.py path/to/wfc-shaders-127.xsh` with the packs beside the capture. Use the actual attempt number. Python 3.11+ and the repository's Python readers are sufficient. This reads files without compiling or modifying them.

```python
import sys
from collections import Counter
from pathlib import Path

sys.path.insert(0, "tools")
from wfc_shaders import capture_records
from wfc_shader_cache import PACK_RECORD, read_pack

def guest_records(path):
    data = path.read_bytes()
    pos = 8
    records = {}
    for _ in read_pack(path):  # validates WFCS and the SPIR-V extent
        ps, words, spv, attrs, samplers, _, _, key = PACK_RECORD.unpack_from(data, pos)
        start = pos + PACK_RECORD.size + 4 * (attrs + samplers)
        end = start + 4 * words
        pos = end + 4 * spv
        identity = (bool(ps), key)
        if identity in records:
            raise ValueError(f"duplicate key in {path}: {key:016x}")
        records[identity] = data[start:end]
    return records

capture = Path(sys.argv[1])
disc = guest_records(capture.with_name("wfc-shaders-disc.bin"))
live = guest_records(capture.with_name("wfc-shaders.bin"))
shared = disc.keys() & live.keys()
for identity in shared:
    if disc[identity] != live[identity]:
        raise ValueError(f"packs disagree on {identity}")
print("disc, capture pack, shared, union", len(disc), len(live), len(shared),
      len(disc.keys() | live.keys()))
counts = Counter()
for ps, key, code in capture_records(capture):
    identity = (ps, key)
    source = []
    for label, pack in (("disc", disc), ("capture", live)):
        if identity in pack:
            if pack[identity] != code:
                raise ValueError(f"{label} bytes disagree for {key:016x}")
            source.append(label)
    stage = "PS" if ps else "VS"
    counts[stage, "+".join(source) or "missing"] += 1
    if not source:
        print("missing exact match", stage, f"{key:016x}")
if not counts:
    raise ValueError("empty capture")
for item, count in sorted(counts.items()):
    print(*item, count)
```

3. For each missing key, check the runtime alias and skipped-draw logs. A missing exact match may already have a compatible VS. For genuinely missing programs, merge the new capture with the previously retained inputs using [`--extra-capture`](../README.md#prepare-the-switch-shaders-offline). Preserve the previous pack until all its records still match. Inspect translator diagnostics even when the process exits successfully. The capture path can skip individual failures.
4. Rebuild the affected native variants from both packs, install the matching files together and replay the same camera path. Check which draws returned and inspect color **and depth**. Run 053 went from 346/358 resolved programs to 358/358 in **host replay** after adding 12 VS. That verified lookup. It could not prove which missing draw caused the weapon transparency.

## Follow the image backwards

Pick a failing frame and record the draw number, shader pair, bound resource addresses, versions, pitch, sample count, viewport and logical extent. Start at the final composite. For each suspect input, find the **last writer of that exact version**. Capture its inputs and output. Stop at the first incorrect result. If the texture was already bad before the final shader sampled it, changing the final shader will make the next test harder to interpret.

| WFC symptom | Evidence that narrowed it down | Test to take to another port |
|---|---|---|
| Broken shadow silhouettes, builds 55–56 | A capture of the atlas version used by the projector already contained streaks. Routing a clear through an equivalent pitch did not fix them. Resetting the reused atlas before the next conventional depth caster pass produced a clean silhouette. | Track writer → projection → first new caster. Inspect compare mode before choosing the far value. Our shadow pass used one for LESS/LEQUAL, while the reverse-Z scene used zero. A global depth clear would break one of them. |
| Blurred edges, builds 70b–72 | The FP16 depth-of-field chain sampled a 264×150 backing image for a 262×150 logical result. Fixing only the final composite left the intermediate sampling problem. | Log both extents through every blur pass. Keep guest tiled addressing separate from the host sampling extent. Compare the same camera angle after correcting the whole chain. |
| Missing first-use letters, builds 91–94 | In frame 873, jobs 1184 and 1185 saw different verified glyph atlas hashes. A once-per-frame validation could miss the update. | Compare hashes at first bind and before each consuming job closes. Test the first appearance of new text, repeated binds and a writer paused between two writes. Bound retries. The tester confirmed correct first-use text in run 100. |
| Darker planet after an FPS improvement, builds 96a–100 | Run 103 isolated two darkened passes, including a final upscale with 51.3–54.5% lower mean RGB in the samples. In a separate test, run 106 found 44,123 mismatched pixels out of 615,680 for one material. | Start both replays from the same saved target. First prove that the reference draw changed pixels. Compare RGBA, including alpha, and record both gamma mask words. Restore the original whenever the comparison is inconclusive or differs. |

A zero difference on a draw that wrote nothing proves very little. Our [image comparison table](switch-results.md#what-the-image-checks-found) includes the count of pixels changed by the original. We retained only the three verified menu programs and kept the dynamic path for other masks. The earlier darkened build was faster than the restored version.

### When a bad mesh leads back to package I/O

In run 087 the campaign crashed on an indexed load. The important log entry came **56 ms earlier**. An asynchronous decoder consumed only 124 of 71,472 bytes and reported an error. The worker could signal completion even with no valid output. Two packages had blocks of the same size. Matching the archive cursor to the uncompressed interval identified the stronger candidate.

- Log the file identity, compressed offset, input length, output capacity, archive position and a short input fingerprint **before queueing** the job. Label each coordinate as compressed or expanded.
- Work backwards from the consumer. A four-byte index read ending at `0x3E038E` began at `0x3E038A`. Subtracting the block start `0x3E006D` gives `0x31D`. The independently decoded block contained `0x2522` there. The failing load had used `0x81190000`.
- Check a wrong-package block with identical sizes as a negative control. Publish a retry only after confirming the source, complete input consumption and expected output length. A normal successful launch does not exercise recovery. Build-85b passed a host recovery test and loaded the campaign on Switch without a retry. The origin of the bad bytes remains unresolved.

## Measure where frame time goes

At 30 FPS the budget is 33.33 ms. The last busy build-101 window measured **52.24 ms of GPU work and 16.71 ms between jobs** per frame. That corresponds closely to the observed 14.5 FPS. Even eliminating every measured gap would leave roughly 19 FPS at that GPU workload. This is a bound for one scene, not a prediction for the whole game.

1. Log presentation intervals, including p95, p99 and the longest frame. Record clocks, camera path, draws per frame, cold or warm cache and any new shader compilation. Compare the same stretch of gameplay. Our menu benchmark used the same 1,152 frames between two glyph-check markers.
2. Timestamp guest command production, renderer processing, host submission and GPU start/end independently. A gap before submission calls for a different investigation from a submitted job waiting to start. In run 096 one 77.89 ms gap included 77.61 ms before submission. That locates the delay without identifying the thread responsible.
3. CPU waits can overlap GPU execution. Adding all wait timers to GPU time double-counts work. A busy thread can also be polling. Switch detailed timing and readbacks off for the baseline, then turn on [command tracing](../tools/wfc_command_trace.py) with `WFC_RENDER_TRACE=ON` for a diagnostic run. The GPU gap summary excludes individual gaps of 100 ms or more. Check presentation statistics for long stalls.
4. Report a result with its limits. Our [menu measurement](switch-results.md#comparable-menu-measurements) rose from 20.89 to 22.19 FPS across the final graphics series. The campaign CPU clock changes happened in different scenes. They cannot establish an isolated speedup or slowdown.

### Separate audio timing from frame rate

For an echo, compare the waveform **before** handing it to the device with a recording of the audible result. The repeat in our recording had a lag of 4,096 samples at 48 kHz, or 85.33 ms. That is 16 blocks of 256 samples. We checked nearby lags to rule out a broad correlation peak. The [PCM probe](../recomp/switch/audio-repeat.h) compared audible blocks at that delay without changing the samples. A high match count measures similar blocks, not independent echoes.

The [Singularity notes](../reference-docs/singularity-nx/README.md) suggested inspecting one-millisecond multi-object polling against a 5.33 ms block deadline. We verified which event meant data ready at two WFC call sites before changing their waits. Both paths woke early on hardware. Dialogue improved in the elevator, then the echo returned. In the last window 198 of 1,906 audible pairs still matched strongly before output, despite zero clipping and no requests without data in the last profiler interval. The test established where the repeated data was already present. It did not establish the upstream cause.

## What to preserve for the next developer

For each result, keep a small record with the executable and source hashes, tool revisions, build options, installed pack hashes, run ID, scene, clocks, one positive control, one negative control and a before/after measurement. Label host replay, hardware execution and player observations separately. Keep the game dump, captures, generated code and shader libraries local.

- [Build history](builds.md) contains the detailed evidence, rejected attempts and revision-specific addresses.
- [Shader inventory research](shader-inventory-research.md) records the failed scanner, working controls and rejected vertex declarations.
- [Switch test results](switch-results.md) covers the final image checks, performance and unresolved defects.
- [UE3 research](../UE3_Xbox360_Switch_References.md) and [reference snapshots](../reference-docs/README.md) identify the other ports we consulted. Check upstream revisions and licenses before reusing their code.
