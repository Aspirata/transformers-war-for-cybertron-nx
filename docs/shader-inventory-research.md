# WFC shader inventory research

For the final implementation, start with [the UE3 porting guide](ue3-porting-lessons.md#prove-the-scanner-on-one-program) and its [capture comparison](ue3-porting-lessons.md#measure-coverage-on-the-device). This page preserves the investigations as they stood on each date. The corrected scan supersedes the first November 21 estimate.

## 27 November 2026: verified extraction and offline DKSH compilation

The Xbox 360 disc with XEX SHA-256
`107314b11111cef557b9bcee243b0a865c964f59cde99030c152265033934b22`
contains serialized Xenos shader containers in its cooked UE3 packages.
This pass examined source commit `9c0f5f51cb821090b2495caec9f8278e4be17ae8`,
Xbox SDK library version 2.0.9328.0, and package version 511/licensee 144.

The earlier container count below is superseded. The exploratory Python
scanner compiled the byte sequence `10 2A 11` as a regular expression
without escaping `2A`. The `*` operator changed the signature being
searched. The corrected probe checks the literal signature against
positive and negative controls before scanning.

| Check | Result |
| --- | --- |
| Cooked packages read | 2,438 |
| LZO1X chunks and blocks expanded to the declared lengths | 24,717 chunks and 90,470 blocks |
| Validated serialized container occurrences | 259,248 across 451 packages |
| Distinct original programs by stage and exact microcode bytes | 3,573 (345 VS, 3,228 PS) |
| Exact matches against local PC and Switch captures | 424 of 428 PS, 0 of 175 VS |
| Additional programs compared with the verified 600-module pack from run 050 | 3,152 (345 VS, 2,807 PS) |
| Additional programs compiled to DKSH with default specialization | 3,115 (308 VS, 2,807 PS) |

A positive control is the `Engine.xxx` LZO chunk starting at file offset
`0xB3B2A`. At expanded chunk offset `0xFA218`, the container begins with
`0x102A1100`. Its virtual size is `0x120` and physical size `0x6C`. The
108 bytes at expanded offset `0xFA338` match captured PS
`c4c6c1ca50b7daec` exactly. Offsets refer to this disc revision.

### Reproduce extraction and validation

1. Scan all cooked packages, including maps, startup, and engine
   packages. Read plain file bytes and expand each verified UE3 LZO1X
   stream. The big-endian stream header is `9E 2A 83 C1`, block size
   `0x20000`, total stored bytes, and total expanded bytes. Each block
   records its stored and expanded lengths. Check bounds and totals,
   decode each block to its declared size, and join the blocks within a
   stream before scanning. Record the file, compressed stream offset,
   and offset in the expanded stream.
2. Find the literal big-endian flags `0x102A1100` (PS) and `0x102A1101`
   (VS). Check that the preceding serialized length equals the sum of
   the virtual and physical sizes at container offsets `+4` and `+8`.
   The virtual header pointer at `+24` leads to the physical offset and
   size of the program. Check all ranges and take the program bytes at
   `container + virtual size + physical offset`. Keep the container
   location and deduplicate by stage and exact big-endian program bytes.
   Compare those bytes with captures and compute the same XXH3 key as
   the WFC ring handler.
3. Run the [WFC packer](../tools/wfc_shaders.py) with the verified
   `ds_hlsl` from [Gears 2 at c202b045](https://github.com/VasilkovND/gears2-nx/tree/c202b045cce00c96b040b095eb8e5250c7c83b59/shaders),
   its matching HLSL header, and DXC 1.8.2505.32. The probe wrote the
   new programs to 16 local XESH batches. It passed the SPIR-V through
   the WFC SDK's `SpirvAGlsl` using ReXGlue Horizon
   `f961303fe3c6e3a90905b379ff4bf3de9a35a757` and SPIRV-Cross
   `f11ba9f0b21ba8fc15153d50a2a1ae31ab1cf8f7`, then used host UAM 1.1.0
   to compile the GLSL to DKSH. All 3,115 SPIR-V outputs reached DKSH.
   The WFC packer stopped 34 VS for computed vertex fetch and 3 VS for
  exceeding its 16-entry vertex fetch table. The original-container
  probe below verifies both failure paths.

Local probes and reports are in ignored
`out/analysis/shader-anchor-20261127/`. Run `inventory.py` there from
the repository root with the existing LZO probe DLL. `sample.py`
validates capture keys via the local `program-key.dll` (XXH3), compares
vertex fetches, and writes the small XESH sample. `offline.py` processes
the new programs against the run 050 pack and writes
`offline/result.json`, per-batch translation logs, `verified.bin`
shards, and default DKSH binaries. The shader tools operate on a local
disc dump. The scan covers recognized raw containers and the observed
LZO framing, so 3,573 is a verified lower bound for this disc.

### Integrate a full library and precompile the variants WFC requests

- **Preserve the original and live VS identities.** With just the
  vertex-fetch instructions masked, 44 captured VS match a disk VS
  outside those instructions. That comparison locates candidates.
  Match original containers to live code in the registration path,
  then carry the actual fetch layout to the renderer at draw time.
  Start by tracing the physical copy around `0x829D2FE0`, the VS
  registration at `0x82486FB8`, and the PM4 load. Verify the bytes at
  each stage. Keep exact captured shaders as a fallback for generated
  or still-unmapped cases. Gears 2 correlates registrations with
  patched ring loads in its own renderer. [Gears 2 shader lookup](https://github.com/VasilkovND/gears2-nx/blob/c202b045cce00c96b040b095eb8e5250c7c83b59/gow2/src/gow2_shaders.cpp)
- **Use a library indexed by shader key.** The 600 existing modules
  plus 3,115 additional records would total 73,596,820 bytes in a
  single WFCS file. The [current loader](../recomp/switch/graphics.cpp)
  accepts at most 32 MiB. Use an on-disk index and load payloads on
  demand, keeping the existing 600 records as baseline coverage.
  Preserve original container metadata for binding and diagnosis.
  [Mass Effect's indexed library](../reference-docs/masseffect-nx/docs/shaders.md)
- **Generate the runtime's exact DKSH variants on the PC.** Each key
  uses the SPIR-V fingerprint, the specialization value masked to the
  bits used by that shader, and its vertex output mask or pixel mode.
  Start with a general VS, depth-only and observed output masks, and
  PS states from draw traces. Derive alpha, gamma, early depth, and
  WFC color exponent variants from the renderer's current selection
  logic. Use its pinned SDK, patched UAM, SPIRV-Cross and GLSL hooks
  when serializing `cache/nfsmw_dksh.bin`. The standalone DKSH probe
  used specialization zero, full VS outputs, and default PS mode.
  Its compiler check is independent of the target cache identity.
  Singularity also builds shader input metadata on the PC. [Gears 2 DKSH cache builder](https://github.com/VasilkovND/gears2-nx/blob/c202b045cce00c96b040b095eb8e5250c7c83b59/shaders/dksh/ds_dksh.cpp), [Singularity change notes](https://github.com/panalexeu/singularity-nx#changes)
- **Measure cold starts and missing draws.** Compare original and
  patched shader matches, uncovered draw keys, DKSH cache hits,
  synchronous compiles, load time, and memory on repeatable scenes
  across both campaigns, Escalation, and multiplayer where available.
  Verify image correctness on Switch before counting a matched module
  as covered in gameplay.

This investigation generated local shader artifacts only. The indexed
runtime, specialized cache, and hardware behavior remain unverified.

### The 37 vertex shaders rejected by the WFC packer

The 34 computed-fetch cases all emit `dsVfetch` with at least one
index from a different register component than the current vertex
index in `r0.x`. For example, `c8d8e00c12e4985e` in
`A1_IAC_Armory_m.xxx` reads with indices in `r0.w` and `r2.x`.
The current WFC path binds fixed vertex attributes. It needs a buffer
binding and per-fetch descriptors for the shader to read by computed
index. Those descriptors carry the live buffer, offset, stride,
format, and input remap.

The remaining three shaders have 17, 20, and 21 fetch instructions
in their original declarations, with 8, 7, and 8 distinct
usage/index pairs respectively. The WFC packer reserves one entry per
instruction. The reference translator emits those reads against a
16-entry descriptor array, so host UAM reports out-of-range indices
when the original declarations reach GLSL.

To isolate these failures, pass the 37 original containers from the
same verified disc revision directly to `ds_hlsl`. All reached SPIR-V.
The unmodified HLSL produced 26 DKSH binaries because the SDK GLSL
converter rejected specialization ID 1 in 11 shaders. Setting that
constant to its HLSL default produced 8 more DKSH binaries. The
17-, 20-, and 21-fetch cases each compiled after sizing the test
descriptor array to the original declaration. The three keys were
`5f949b854786ff7c`, `77869fed4a67309d`, and `4a4ff26919eded11`.
The local offline outputs are under
`out/analysis/shader-anchor-20261127/rejected-vertex-20261127/`.
Using them in gameplay requires matching the patched guest shader,
binding the actual vertex data and fetch descriptors, and verifying
the resulting geometry on Switch.

## 28 November 2026: integrate the disc library and offline cache

The production disc scan now translates all 3,573 programs into
`wfc-shaders-disc.bin`. The Switch indexes that archive and still
prefers exact matches in the existing `wfc-shaders.bin`. Both readers
load a SPIR-V payload on first use. A PC probe replayed 603 distinct
programs from historical captures through the loader. It resolved all
603, including the three pixel programs absent from the capture pack.
With the capture pack disabled for comparison, 41 historical VS
matched a disc VS through the compatible fetch-layout check. This
probe did not run the guest registration hook.

The VS registration hook saves the original microcode fingerprint
before the guest can change its physical copy. The ring verifies the
candidate against the actual program, checking its control flow,
register operands, effective vertex index, and channel remap. The
renderer builds shader-side fetch descriptors from the live layout.
The disk shaders that do manual reads also check the bound buffer
length before loading data. The larger declarations use the same
32-entry descriptor layout as the other manual fetch programs.

The host [cache builder](../tools/wfc_shader_cache.py) emits an indexed
DKSH archive with checksums for the individual programs. On the Switch,
the renderer checks the exact variant and can use a vertex shader
that keeps all outputs or a pixel shader with early depth disabled.
These fallbacks keep the requested specialization and other pixel
variant bits. A cache miss can still compile through the SDK.

The [build instructions](../README.md#prepare-the-switch-shaders-offline)
reproduce the archives using the verified disc and pinned translator.
Hardware validation must cover both the previously exercised campaign
checkpoint and areas with shader-side fetches. Use the draw logs and
the next XESH capture to check registration matches, cache misses,
geometry and stalls in repeatable scenes.

## 21 November 2026: first container-pattern scan

This is an offline investigation; it did not produce or install a game build.
The extracted disc has `default.xex` SHA-256
`107314b11111cef557b9bcee243b0a865c964f59cde99030c152265033934b22`.

Scanned all 2,438 `.xxx` files under `extracted/TransGame/CookedXenon` both
as stored and after decompressing 24,717 detected UE3 LZO chunks. The local
`out/analysis/switch-reference/lzo-probe.dll` decoder returned the expected
length for each detected block. This does not prove that every compressed
structure or every game file type has been recognized.

An exploratory signature and layout scan for the 2008 `0x102A11xx` shader
containers described by the Mass Effect NX scanner found 10 plausible
occurrences, representing nine distinct pixel microcodes. None matched the
463 distinct stage/microcode pairs from the local Switch captures, either
directly or after reversing bytes within each 32-bit word. These nine are
unverified candidates, not an inventory or a total. Mass Effect's
container-layout checks have not been established for WFC; a raw signature
search also permits false positives.

Separately, an exact search of the raw and LZO-decompressed content of
`ENV_AllShader_p.xxx`, `TR_AllShader_p.xxx`,
`ENV_NEU_VariantShaders_p.xxx`, `ENV_ORB_D1_Shader_p.xxx`, and
`TransGame.xxx` found no complete direct or 32-bit-byte-reversed matches
for the locally captured shaders of at least 48 bytes. This does not rule
out other serialization, compression layers, generated data, or storage in
other packages. A search of the mapped PE found four exact matches among
361 distinct shader microcodes from the historical attempt captures.

The 463 observed stage/microcode pairs establish a lower bound for the
programs seen during those Switch runs; they do not establish the complete
game total or the count of compiled host variants. Investigate the WFC
shader registration and package loading paths, including byte order,
serialization, chunk layout, and any secondary compression, before
estimating total coverage or preparing a bulk shader pack.

Local scripts and machine-readable results are in ignored `out/analysis/`:
`inventory_wfc_shaders.py`, `shader_probe_match.py`, and
`shader-inventory-20261121.json`. The container hypothesis was compared
with [Mass Effect NX's scanner](https://github.com/nebadasSwifty/masseffect-nx/blob/650e14ef109fb0d39bd68ba8d7af61fe459265b8/shaders/tools/ue3_shader_scan.cpp)
and [container checks](https://github.com/nebadasSwifty/masseffect-nx/blob/650e14ef109fb0d39bd68ba8d7af61fe459265b8/shaders/tools/container_check.h).

## 21 November 2026: nested-compression hypothesis

The Alice NX extractor documents shader code stored in a second compression
layer, as big-endian uncompressed size, compressed size, and XMem-framed LZX
stream. Tested that hypothesis against the LZO-expanded payloads from
`ENV_AllShader_p.xxx`, `TR_AllShader_p.xxx`,
`ENV_NEU_VariantShaders_p.xxx`, `ENV_ORB_D1_Shader_p.xxx`, and
`TransGame.xxx` on the same XEX revision. Outer blocks were individually
decoded and concatenated in file order; these are exploratory payloads,
not reconstructed UE3 packages with proven virtual offsets.

Built and ran the unmodified Alice extractor at commit
`379e9265d789d540903fbbe765018caca7d318bb` against those five plain payloads.
It reported five plain inputs, zero bad inputs, zero containers, and zero
compressed code chunks containing its `0x102A11xx` signature. Its search is
limited to the size bounds, framing and shader signature it expects from
Alice. No Alice game data was available as a positive control for this run.
The tool and its dependencies were used locally, not integrated into WFC.

Independently tested the same two-size header at every byte alignment with
LZO1X in place of LZX, requiring successful decompression to the exact
declared length. Across the five payloads, 317,855 candidate headers were
tested; the per-file counts were 756, 4,810, 9,678, 4,739 and 297,872.
None decoded to the declared size. The input LZO decoder did successfully
decode all 499 selected outer blocks, which checks the decoder on outer
streams but is not a positive control for inner header parsing.

This narrowly tests Alice-style size headers, not every possible secondary
compression, shader layout, package or file type. It does not establish
that WFC has no compressed shader cache, nor does it count all shaders.
The helper `out/analysis/nested_shader_probe.py`, locally built
`out/analysis/nested-shader-probe/alice_scan.exe`, and expanded inputs
under that directory are ignored local analysis artifacts.
