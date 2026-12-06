# Upscaler (AMD FSR 3.1) and frame generation on the PS5: reference

How this port scales the 3D with AMD FSR 3.1 and makes frames between the game's (the renderer's built-in
interpolation, PS5_MihawkGen's network, and the optional Lossless Scaling chain), for a project built on the same
framework (PS5_PayloadSDK + PS5_Vulkan/RADV + this renderer's `gpu/vk`). Read from the sources at `v0.3.40-plus`;
paths and line numbers are this repository's.

Companions: [ps5-port-catalog.md](ps5-port-catalog.md) (build, link, runtime, menu),
[ps5-dualsense-reference.md](ps5-dualsense-reference.md), [PS5.md](PS5.md), [PS5_FSR4.md](PS5_FSR4.md) (FSR 4 Lite, the
other upscaler the console can use).

## Contents

1. [Dependencies and repositories](#1-dependencies-and-repositories)
2. [Where they sit in a frame](#2-where-they-sit-in-a-frame)
3. [AMD FSR 3.1 upscaler](#3-amd-fsr-31-upscaler)
4. [Camera jitter](#4-camera-jitter)
5. [Frame generation: the common part](#5-frame-generation-the-common-part)
6. [Built-in interpolation](#6-built-in-interpolation)
7. [PS5_MihawkGen](#7-ps5_mihawkgen)
8. [Lossless Scaling chain (optional)](#8-lossless-scaling-chain-optional)
9. [AMD FSR 3.1 frame interpolation (off on the console)](#9-amd-fsr-31-frame-interpolation-off-on-the-console)
10. [Memory steps on the console](#10-memory-steps-on-the-console)
11. [Display thread and pacing](#11-display-thread-and-pacing)
12. [Window scaling and Sharpness](#12-window-scaling-and-sharpness)
13. [Settings menu rows and saved keys](#13-settings-menu-rows-and-saved-keys)
14. [Console defaults](#14-console-defaults)
15. [Environment switches](#15-environment-switches)
16. [Log lines](#16-log-lines)
17. [Tests that guard this](#17-tests-that-guard-this)
18. [Porting checklist](#18-porting-checklist)
19. [Known inconsistencies](#19-known-inconsistencies)

---

## 1. Dependencies and repositories

### 1.1 External repositories needed

| Project | Repository | Revision used | Licence | What it gives | How it is fetched |
|---|---|---|---|---|---|
| **PS5_MihawkGen** | [mihawk-99/PS5_MihawkGen](https://github.com/mihawk-99/PS5_MihawkGen) | `c57232a9f16bcb6df5fe07c9bb631518f2b1cc0e` | GPL-3.0-or-later (file headers; GitHub shows no licence file) | The neural frame generator: `framegen/include/framegen.h`, `framegen/src/{fg_common,fg_vulkan,fg_neural,fg_splat}.cpp` (+ `fg_neural.h`, `fg_splat.h`, `shaders/`), and the trained network `framegen/models/network.fgw` (1,757,240 bytes) | `ps5/builder/build_kit.sh` (`MIHAWKGEN_REV`, `project PS5_MihawkGen`); locally a checkout beside the repository, `../PS5_MihawkGen`, or `PS5_MIHAWKGEN=<path>` |
| **AMD FidelityFX SDK** | [GPUOpen-LibrariesAndSDKs/FidelityFX-SDK](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK) | **v1.1.4**, commit `c6efa6bf7f2027b3ec94f28578bb5965eabb9e55` | MIT | FSR 3.1.4 upscaler GLSL passes, frame-interpolation and optical-flow passes, the GPU headers they include | Already vendored, unmodified: `third_party/fidelityfx-sdk/` (`PROVENANCE.md`, tree-sha256 `40998920…`) |
| PS5_Vulkan (RADV) | [renan-marcel/PS5_Vulkan](https://github.com/renan-marcel/PS5_Vulkan) (fork of mihawk-99/PS5_Vulkan) | submodule `05d9c17` | MIT / Mesa's | The Vulkan driver everything here runs on: push descriptors, synchronization2, storage formats, subgroup quad ops | `ps5/deps/PS5_Vulkan` submodule |
| PS5_PayloadSDK | [renan-marcel/PS5_PayloadSDK](https://github.com/renan-marcel/PS5_PayloadSDK) | see the catalog | GPL-3.0 | Toolchain and stubs | `build_kit.sh` |
| VulkanMemoryAllocator | [GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator](https://github.com/GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator) | v3.3.0 | MIT | `create_image`/`destroy_image` (`gpu/vk/vk_vma.cpp`), the LSFG backend's `vma` | Kit download (catalog §8) |

### 1.2 Vendored in this repository (copy them along)

| Folder | Origin | Licence | Used by |
|---|---|---|---|
| `third_party/fidelityfx-sdk/` | FidelityFX SDK v1.1.4 (above) | MIT (`LICENSE.txt`, keep it) | `scripts/fsr3_shaders.py` → `gpu/vk/shaders/fsr3_*_comp_spv.h` |
| `third_party/fidelityfx/` | FidelityFX SDK **v2.4.0** API headers (`ffx_api*.h`, `ffx_upscale.h`) | MIT | FSR 4 only (`vk_fsr4.cpp`); **not needed for FSR 3.1** |
| `third_party/lsfg/` (23 files) | [Swordpdf/PS5SX2](https://github.com/Swordpdf/PS5SX2) `ps5/coreorbis/orbis-shims/lsfg` at `5d94db4e731fcbde4cb4f0f4a16fefe6f05daf12` ← Eden emulator (`67bada77f8a4`) ← [PancakeTAS/lsfg-vk](https://github.com/PancakeTAS/lsfg-vk) | GPL-3.0-or-later | Lossless Scaling chain (optional, §8) |
| `gpu/vk/lsfg/` (3 files changed for Longshot) | Same | GPL-3.0-or-later | Same; must come **before** `third_party/lsfg` on the include path |

### 1.3 Tools (build time only)

- **glslang** (`glslangValidator`): only to regenerate the checked-in SPIR-V headers (`scripts/fsr3_shaders.py`,
  `tests/test_fg_scale_sharpen.py --write`). A normal build compiles the `*_spv.h` headers and needs no glslang.
- **git** in the build: `ps5/build.py` prints PS5_MihawkGen's short revision.

### 1.4 Supplied by the player (never shipped)

- `Lossless.dll` from the player's own copy of Lossless Scaling, only for §8.

### 1.5 Repository files to copy

| Area | Files |
|---|---|
| FSR 3.1 upscaler | `gpu/vk/vk_fsr3.{h,cpp}`, `gpu/vk/vk_fsr3_inputs.{h,cpp}`, `gpu/vk/fsr3_math.h`, `gpu/vk/upscaler_rows.h`, `gpu/vk/vk_reactive.{h,cpp}` (optional mask), `gpu/vk/shaders/fsr3_*_comp_spv.h`, `gpu/vk/shaders/fsr3_prep.comp` + header, `gpu/vk/shaders/dlss_out.comp` + headers, `scripts/fsr3_shaders.py` |
| Temporal chain (FSR 3.1 runs on it by default) | `gpu/vk/vk_temporal.{h,cpp}`, `gpu/vk/temporal_jitter.h`, `gpu/vk/dlss_math.h` |
| Jitter (game side) | `nx2/oot_jitter.py` (game-specific lift hooks), `host/rx_backend.c` `hos_dlss_jitter_clip` |
| Frame generation | `gpu/vk/vk_framegen.{h,cpp}`, `gpu/vk/fg_by.h`, `gpu/vk/shaders/fg_{copy,luma,flow,median,synth,scale}.comp` + `*_spv.h`, `fg_scale_pq_comp_spv.h`, `gpu/vk/vk_present_rect.h`, `gpu/vk/vk_fsr3fi.{h,cpp}` (compiled in, off on the console) |
| PS5 build glue | `ps5/build.py` (`MIHAWKGEN*`, `LSFG`, the `-DHOOKSHOT_MIHAWKGEN` / `-DLONGSHOT_LSFG` flags, the network copy), `ps5/builder/build_kit.sh`, `ps5/builder/make_kit.py`, `gpu/vk/vk_loader.h` (Vulkan entry points the generator needs) |
| Menu | `gpu/vk/vk_menu.{h,cpp}` rows and `tx_*` functions listed in §13, `gpu/vk/auto_settings.h` |

---

## 2. Where they sit in a frame

```
game's GPU work (replayed)                                   vk_replay.cpp / vk_draw.cpp
  │
  ├─ scene draws ──► temporal chain notes colour, depth, camera (vk_temporal.cpp)
  │                  jittered projection (nx2/oot_jitter.py + hos_dlss_jitter_clip)
  │
  ├─ the game's gameplay-upscale dispatch (its own network) ──► replaced by:
  │        FSR 3.1 on the chain (default)  vk_fsr3.cpp chain_evaluate → fsr3::upscale
  │        or FSR 3.1 with its own inputs  vk_fsr3.cpp fsr3_upscale (RX_VK_FSR3_CHAIN=0)
  │
  ├─ HUD, post (drawn by the game over the upscaled picture)
  │
present (vk_replay.cpp)
  ├─ framegen_on()?  no ──► present_image() directly
  │        yes ──► framegen_record(cmd, window texture, crop)        vk_framegen.cpp
  │                  copy + luma → generator (Lossless / MihawkGen / FSR 3.1 FI / built-in)
  │                  → OutSet of frames  ──► framegen_queue(value)
  │
display thread (display_main) ──► present_image() of each frame at its time
                                   └─ framegen_scale(): window filter + Sharpness (+ CRT, HDR)
```

Key point: the upscaler runs **inside** the game's frame (replacing the game's own upscale network); frame generation
runs **after** it, on the finished picture with HUD, at present time.

---

## 3. AMD FSR 3.1 upscaler

### 3.1 What it is

The **FSR 3.1.4 upscaler** of FidelityFX SDK v1.1.4, compiled from AMD's open GLSL into SPIR-V headers and recorded as
the renderer's own compute dispatches. No AMD library is linked or loaded (`vk_fsr3.h:1-12`). That is why it runs on the
PS5's RADV.

### 3.2 Shader build (`scripts/fsr3_shaders.py`)

The options are a contract with the inputs `vk_fsr3.cpp` gives; change one and the picture is wrong:

```
-DFFX_GPU=1 -DFFX_GLSL=1
-DFFX_FSR3UPSCALER_OPTION_UPSAMPLE_USE_LANCZOS_TYPE=2
-DFFX_FSR3UPSCALER_OPTION_REPROJECT_USE_LANCZOS_TYPE=0
-DFFX_FSR3UPSCALER_OPTION_HDR_COLOR_INPUT=1
-DFFX_FSR3UPSCALER_OPTION_LOW_RESOLUTION_MOTION_VECTORS=1
-DFFX_FSR3UPSCALER_OPTION_JITTERED_MOTION_VECTORS=0
-DFFX_FSR3UPSCALER_OPTION_INVERTED_DEPTH=1
-DFFX_FSR3UPSCALER_OPTION_APPLY_SHARPENING=0   (except accumulate_sharpen)
```

Command per variant: `glslang -V --quiet -S comp -I<sdk>/include/FidelityFX/gpu -I<…>/fsr3upscaler <defines>
--variable-name FSR3_<NAME>_COMP_SPV -o gpu/vk/shaders/fsr3_<name>_comp_spv.h
shaders/fsr3upscaler/ffx_fsr3upscaler_<pass>_pass.glsl --target-env <env>`.

Variants (11; 9 used):

| Header | Pass | Used |
|---|---|---|
| `fsr3_prepare_inputs` | prepare_inputs | yes |
| `fsr3_luma_pyramid` / `_nowave` | luma_pyramid (`-DFFX_SPD_NO_WAVE_OPERATIONS=1` for nowave) | one of the two |
| `fsr3_shading_change_pyramid` / `_nowave` | shading_change_pyramid | one of the two |
| `fsr3_shading_change` | shading_change | yes |
| `fsr3_prepare_reactivity` | prepare_reactivity | yes |
| `fsr3_luma_instability` | luma_instability | yes |
| `fsr3_accumulate` | accumulate | yes |
| `fsr3_accumulate_sharpen`, `fsr3_rcas` | — | compiled, **not used** (the renderer's Sharpness row sharpens instead, §12) |

`python -I -B scripts/fsr3_shaders.py` writes them; `--check` compares (`tests/test_fsr3_shaders.py`). The same script
also compiles the frame-interpolation (`fsr3_fi_*`) and optical-flow (`fsr3_of_*`) passes of §9.

### 3.3 Device requirements (`fsr3::supported`, `vk_fsr3.cpp:486`)

- `VK_KHR_push_descriptor` with `maxPushDescriptors >= 15` (the widest pass pushes 13 descriptors + 2 samplers).
- `shaderStorageImageExtendedFormats` and `shaderStorageImageWriteWithoutFormat`.
- Every internal image format usable as **storage and sampled** (`formats_supported`).
- Optional: subgroup `BASIC | QUAD` in compute → the wave pyramids; otherwise the `_nowave` ones.
- synchronization2 (`vkCmdPipelineBarrier2`), which the renderer loads anyway.

RADV on the PS5 meets them; the log says `vk: fsr3: AMD FSR 3.1 can run on this GPU` and
`its passes are ready (with subgroup operations)`.

### 3.4 Inputs (`fsr3::Inputs`)

| Field | Content |
|---|---|
| `color` | Render-size colour, as the game's network samples it (perceptual encoding, 0..1; `HDR_COLOR_INPUT=1`) |
| `depth` | **Reversed** depth (1 at the near plane); `fsr3_math::camera_from_projection` decides `flip_depth` |
| `motion` | RG16F, render pixels **toward the previous frame**, x right, y down, **without jitter** |
| `reactive` | Optional R8 mask (`vk_reactive.h`, only with `RX_VK_REACTIVE=1`); else a 1×1 default |
| `render_width/height`, `upscale_width/height` | Sizes |
| `jitter[2]` | This frame's jitter in render pixels (input texel k sampled at k + 0.5 − jitter) |
| `jitter_phases` | Length of the jitter sequence (§4) |
| `motion_scale` | Converts vectors to render pixels (1 here) |
| `camera` | `device_to_view_depth[4]`, `tan_half_fov_x` (from the projection, nothing hooked in the game) |
| `frame_time_ms` | Since last evaluation, clamped to 250 ms; 16.667 on reset |
| `reset` | Clears history (first frame, new size, a gap or camera cut) |
| `output` | Target view, or null → internal RGBA16F `output_image()` |

### 3.5 Internal images (`prepare`, `vk_fsr3.cpp:416`)

Made for each (render size, output size); double-buffered where marked ×2:

| Image | Format | Size |
|---|---|---|
| accumulation ×2 | R8_UNORM | render |
| luma ×2 | R16_SFLOAT | render |
| luma_history ×2 | R8G8B8A8_UNORM (the shaders store rgba8; the SDK allocates RGBA16F) | render |
| internal_upscaled ×2 | R16G16B16A16_SFLOAT | output |
| farthest_depth | R16_SFLOAT | render |
| shading_change | R8_UNORM | render/2 |
| new_locks | R8_UNORM | output |
| spd_mips | R16G16_SFLOAT, max(log2 levels, 6) mips | render/2 |
| farthest_depth_mip1 | R16_SFLOAT | render/2 |
| dilated_motion_vectors | R16G16_SFLOAT | render |
| dilated_depth | R32_SFLOAT | render |
| previous_nearest_depth | R32_UINT | render |
| dilated_reactive_masks | R8G8B8A8_UNORM | render |
| frame_info | R32G32B32A32_SFLOAT | 1×1 |
| spd_atomic | R32_UINT | 1×1 |
| lanczos_lut | R16_SNORM | 128×1 (uploaded once) |
| default_reactive | R8_UNORM | 1×1 |
| output | R16G16B16A16_SFLOAT | output |

`fsr3::release()` frees them when the chain stops using FSR 3.1; `fsr3::memory()` reports their size.

### 3.6 Constants (`cbFSR3Upscaler`, 148 bytes, `static_assert`ed)

Fields in SDK order: render_size, previous_render_size, upscale_size, previous_upscale_size, max_render_size,
max_upscale_size, device_to_view_depth[4], jitter, previous_jitter, motion_vector_scale (= motion_scale / render size),
downscale_factor (render / output), motion_vector_jitter_cancellation (0), tan_half_fov, jitter_phase_count,
delta_time (s, ≤ 1), delta_pre_exposure 1, view_space_to_meters 1, frame_index (0 on reset), velocity_factor 1,
reactiveness_scale 1, shading_change_scale 1, accumulation_added_per_frame 1/3, min_disocclusion_accumulation −1/3.
SPD constants: mips = min(floor(log2(max(w,h))), 12), num_work_groups = ceil(w/64)·ceil(h/64), render_size.

### 3.7 Dispatch order (`fsr3::upscale`)

1. First evaluation: every image to GENERAL and cleared; Lanczos LUT uploaded (128 taps of sinc·sinc(x/2), ×32767).
2. Per frame: clear previous_nearest_depth, spd_atomic, spd_mips. On reset: clear accumulation and set frame_info to
   (−1, 1, 0, 0).
3. `prepare_inputs` (8×8 groups over render size).
4. `luma_pyramid` (SPD groups).
5. **Clear `spd_atomic` again** between the two pyramids (they share the counter; without this the second elects no
   last workgroup and spins: a GPU hang).
6. `shading_change_pyramid`, `shading_change` (render/2), `prepare_reactivity`, `luma_instability`,
   `accumulate` (8×8 over output size).
7. Parity flips (history ping-pong).

Each pass binds point-clamp and linear-clamp samplers at bindings 1000/1001; descriptors are push descriptors in each
pass file's own binding order (`PREPARE_INPUTS[]`, `ACCUMULATE[]`, … in `vk_fsr3.cpp:66-72`).

### 3.8 Two ways it gets its inputs

| Route | When | Inputs | Output |
|---|---|---|---|
| **On the temporal chain** (`fsr3_engine`, `kChainEngine`) | default (`RX_VK_FSR3_CHAIN` unset or ≠ 0) | `vk_temporal.cpp`'s chain: scene colour, depth reversed by the chain (`fsr_depth = true`), motion with **skinned draws' own motion** (actor motion) over the camera's | Copied (or written directly when the target is a storage RGBA16F view) into the chain's output |
| **Own inputs** (`fsr3_upscale`) | `RX_VK_FSR3_CHAIN=0` | `vk_fsr3_inputs.cpp`: camera motion only, from depth (`fsr3_prep.comp`) | `dlss_out.comp` squares FSR's picture back into the game network's B10G11R11 output |

The chain route was made default because with camera-only motion Link smeared while walking (`vk_fsr3.h:65-68`).
`retry = true`: a failed evaluation leaves only that frame to the game's network.

### 3.9 Choosing it (`fsr3_chosen`, `vk_fsr3.cpp:789`)

```
RX_VK_FSR=0  → never
RX_VK_FSR=1  → always (over the row)
else         → Upscaler row (opts.dlss) == upscaler_rows::FSR3 (3) and no RX_VK_DLSS / RX_VK_FSR4 over it
and fsr3::supported()
```

If it cannot run, the log says `vk: fsr3: the game's upscale runs (<why>)` and the game's own network draws.

### 3.10 Render resolution with FSR 3.1 (`upscaler_rows.h`)

Row values (`opts.resolution`, saved as `resolution`): `kPercent = {0 Auto, 100, 75, 67, 50, 58, 33, 42, 83, 92}`.
FSR 3.1 steps through `kFsr3Steps = {0, 1, 9, 8, 2, 3, 5, 4, 6}`: Auto (the game's dynamic resolution), 100 % (native AA),
92, 83, 75, 67 (Quality), 58 (Balanced), 50 (Performance), 33 (Ultra Performance).

---

## 4. Camera jitter

A temporal upscaler needs a sub-pixel camera offset each frame. This game has none, so it is added:

- **Game side** (`nx2/oot_jitter.py`): C inserted after the instructions that load each view's projection matrix
  (`main+0x6bc520`), adding the offset to `P[0][2]`, `P[1][2]` in registers. Only the GPU copy is jittered; the CPU's
  shadow cascades and culling keep the original projection (otherwise shadows flicker, #841). **This part is specific to
  each game** and must be rewritten for another one.
- **Host side** (`host/rx_backend.c:475` `hos_dlss_jitter_clip`): applies it only to perspective projections of 16:9 or
  the window's ratio (`dlss_jitter_clip`, `gpu/vk/dlss_math.h`).
- **Sequence** (`dlss_math.h`): Halton (2, 3), starting at index 1, minus 0.5 → [−0.5, 0.5) px.
  `phases = clamp(round(8 × output area / render area), 8, 64)` (`dlss_jitter_phases`).
- **Renderer → game**: `TemporalJitter::publish(render w, h, phases)` each frame (`temporal_jitter.h`); the game reads it
  back and gets "none" when it is more than 30 frames old, so the jitter turns off by itself when no temporal upscaler
  draws.
- The renderer reads the applied offset back from the camera's uniform buffer and passes it to FSR (`Inputs::jitter`).

---

## 5. Frame generation: the common part

### 5.1 The two rows

- **Frame generation** (`opts.framegen`, key `frame_generation`): 0 Off, 1 Auto, 2..8 = 2x..8x (`kMaxMult = 8`).
  On the console the labels are *Fill to N fps* (Auto) and *Nx (game at refresh/N fps)* (`tx_framegen`,
  `vk_menu.cpp:147`).
- **Frame generation by** (`opts.framegen_by`, key `frame_generation_by`; `fg_by.h`):

| Value | Name | Console | PC |
|---|---|---|---|
| 0 | Auto | not shown (a 0 read from a file becomes `kDefault`) | DLSS-G where it runs, else built-in |
| 1 | Built-in | yes | yes |
| 2 | (reserved: upstream's FSR 3.1 FG) | **skipped** by `step_over`; a 2 from a file becomes `kDefault` | — |
| 3 | MihawkGen | yes (needs the build with PS5_MihawkGen) | no |
| 4 | Lossless Scaling | only when a `Lossless.dll` is found | no |

`kLeast = 1`, `kMost = 4`, `kDefault = 1` on the console (`fg_by.h:10-14`). The row's top is 3 without the DLL, 4 with
it (`vk_menu.cpp:5704`).

### 5.2 Gate (`framegen_on`, `vk_framegen.cpp:1030`)

On when `RX_VK_FRAMEGEN` is not 0, the row is ≥ 1, the device is not offscreen and setup did not fail. On the console,
also `memory_level < 2` (§10); when off, `release_when_off()` frees every image (about 250 MiB at 3840×2160).

### 5.3 Multiplier

`multiplier() = framegen == 1 ? auto_cap() : clamp(framegen, 1, 8)`;
`auto_cap() = clamp(ceil(refresh_hz / 30), 2, 4)` (60 Hz → 2, 120 Hz → 4).

### 5.4 Images (`ensure_size`)

For the picture's crop w×h:

| Image | Format | Size | Count |
|---|---|---|---|
| frames | R8G8B8A8_UNORM | w×h | 2 (ping-pong) |
| lumas | R16_SFLOAT | ⌈w/4⌉×⌈h/4⌉ | 2 |
| flows | R16G16B16A16_SFLOAT | ⌈w/16⌉×⌈h/16⌉ | 2 |
| sets' frames | R8G8B8A8_UNORM | w×h | 3 sets × multiplier |

Three sets: one shown, one waiting, one being made, so the pacer never holds the game back. Everything is remade (after
the display thread and every queue go idle) when the size, multiplier or generator changes. Changing generator frees the
other's images: the network and the Lossless chain never coexist.

### 5.5 Recording (`framegen_record`, `vk_framegen.cpp:1299`)

1. `copy` pass: crop of the window texture → `frames[cur]`; `luma` pass → `lumas[cur]` at quarter size.
2. A gap over 100 ms (a loading hitch) means "nothing to blend": the game frame is shown alone.
3. **Auto**: `auto_slots` gives each display refresh between the last game frame and this one a frame at its place t;
   a refresh within a quarter period of the game frame shows the game frame itself (t = 1); the timeline is pulled 1/8
   toward the game to avoid drift.
4. **Fixed Nx**: frames at t = k/N, k = 1..N−1.
5. Generator order: **DLSS-G** (PC only) → **Lossless** (if chosen and ready) → **MihawkGen** (if chosen and ready) →
   **FSR 3.1 FI** (2x only, opt-in) → **built-in**. Whatever one does not make falls through to the next.
6. The game's frame is copied as the set's last frame; `framegen_queue(value)` hands the set to the display thread after
   the submit.
7. `note_maker()` records who made each set (ring of 64); `framegen_maker()` gives the menu and the FPS counter the most
   frequent one over the last half second.

---

## 6. Built-in interpolation

From the WebGPU renderer's `gpu/render/rx_framegen.cpp`, on Vulkan. Colour only, no depth or motion.

| Pass | Shader | Bindings | Push | Dispatch |
|---|---|---|---|---|
| copy | `fg_copy.comp` | sampled src, storage frame | 16 B (x, y, w, h crop) | w×h |
| luma | `fg_luma.comp` | sampled frame, storage luma | — | w/4 × h/4 |
| flow | `fg_flow.comp` | sampled luma prev, luma cur, storage flow | spec const 0 = radius (default 8 quarter texels, `RX_VK_FRAMEGEN_RADIUS` 1..16) | w/16 × h/16 |
| median | `fg_median.comp` | sampled flow, storage flow | — | w/16 × h/16 |
| synth | `fg_synth.comp` | sampled prev, cur, flow; storage out | 4 B (t) | w×h |

Algorithm: block matching of a vector per 16×16 px within ±32 px, a 3×3 median, then each made frame blends the previous
frame moved along t and the new one moved along 1 − t. Every pass is 8×8 workgroups, push descriptors, followed by a
full barrier. Samplers: nearest and linear, clamp-to-edge, `maxLod 0.25`. Pipelines go through
`extern_guarded_shader_module`/`extern_guarded_compute` (the renderer's pipeline cache).

It holds no images beyond those of §5.4, so it is the "light" generator memory falls back to (§10).

---

## 7. PS5_MihawkGen

### 7.1 Build integration (`ps5/build.py`)

```python
MIHAWKGEN = os.environ.get("PS5_MIHAWKGEN", os.path.join(ROOT, "..", "PS5_MihawkGen"))
MIHAWKGEN_SOURCES = [MIHAWKGEN/framegen/src/{fg_common,fg_vulkan,fg_neural,fg_splat}.cpp]
MIHAWKGEN_NETWORK = MIHAWKGEN/framegen/models/network.fgw
HAS_MIHAWKGEN = all sources and the network exist
```

- With it, `vk_framegen.cpp` is compiled with `-DHOOKSHOT_MIHAWKGEN -I<MihawkGen>/framegen/include`.
- Each MihawkGen source is compiled with the renderer's flags plus `-include gpu/vk/vk_loader.h` (its Vulkan calls go
  through the renderer's loaded function pointers) and `-I framegen/include -I framegen/src`, to `obj/mihawkgen_*.o`.
- `vk_loader.h` loads the extra entry points the generator calls: `vkCmdPipelineBarrier`, `vkCmdWriteTimestamp`,
  `vkUnmapMemory` (`vk_loader.h:151`).
- After a successful link, `network.fgw` is copied to `dist/<titleId>/framegen/network.fgw` and the log prints
  `ps5: frame generation by PS5_MihawkGen (<rev>)`.
- The builder kit (`make_kit.py:173`) ships the objects and `title/framegen/network.fgw`, records the revision in
  `kit.json`, and lists it as GPL-3.0-or-later in the kit's `NOTICE.md`.
- Without the checkout the build still succeeds: no MihawkGen, the built-in interpolation takes its place.

### 7.2 API used (`framegen.h` at `c57232a9`)

```c
struct fg_create_info { VkDevice device; VkPhysicalDevice physical_device; uint32_t width, height;
                        uint32_t slots;              /* 1..8 descriptor-set slots */
                        VkFormat output_format;      /* VK_FORMAT_R8G8B8A8_UNORM */
                        uint32_t source_width, source_height; /* pixel art only; 0 */ };
struct fg_frame_pair  { VkImageView prev_color, next_color, prev_depth, next_depth, next_motion; float t; ... };

VkResult fg_context_create(const fg_create_info*, fg_context**, char *error, size_t);
VkResult fg_context_load_network(fg_context*, const void *blob, size_t size, char *error, size_t);
void     fg_record_generate(fg_context*, VkCommandBuffer, uint32_t slot, fg_method, const fg_frame_pair*, VkImageView out);
void     fg_context_destroy(fg_context*);
```

Methods in the library: REPEAT, BLEND, MVWARP, MVSPLAT (need depth/motion) and **NEURAL** (the trained network; reads
the two colours only). This port uses **`FG_METHOD_NEURAL` only**. The repository describes it as about 2 ms on the
console.

Contract (from the header): the caller owns every barrier around the call; inputs in
`SHADER_READ_ONLY_OPTIMAL`, output in `GENERAL`; a slot must not be reused until the command buffer that last used it has
completed.

### 7.3 Adapter (`vk_framegen.cpp:352-440`)

- `neural_ready()`: only when `fg_by::wants_network(by, lossless_there)` (row = MihawkGen, or Auto, or Lossless chosen but
  missing). Tries once per size:
  - `RX_VK_MIHAWKGEN=0` → off;
  - reads the whole network file (`RX_VK_MIHAWKGEN_NET`, default `/app0/framegen/network.fgw` on the console,
    `framegen/network.fgw` on PC) in 64 KiB chunks;
  - `fg_context_create({device, physical, w, h, slots = 3 sets × 2 = 6, R8G8B8A8_UNORM, 0, 0})`;
  - `fg_context_load_network`.
  On failure: `vk: MihawkGen: <error> (<path>): the renderer's own interpolation makes the frames`.
- `neural_frames(cmd, set, prev, cur, n, t[], out[])`:
  - only for **n ≤ 2** made frames per set (`kNeuralASet = 2`): **2x and 3x**, or Auto with up to two;
  - transitions `frames[prev]` and `frames[cur]` GENERAL → SHADER_READ_ONLY_OPTIMAL;
  - `rec::boundary(B_DIRECT)` (the generator records straight into the command buffer, outside the renderer's work
    accounting);
  - for each k: `fg_frame_pair{a, b, a, b, b, t[k]}` (depth/motion slots filled with colour views, unused by NEURAL) and
    `fg_record_generate(ctx, cmd, set × 2 + k, FG_METHOD_NEURAL, &pair, out[k])`;
  - `note_work()`, then back to GENERAL.
- Slots: one per made frame of each of the three sets, so a slot is reused only after its set has been shown (its
  command buffer is complete).
- At 4x and up the built-in interpolation makes the frames.
- `neural_drop()` destroys the context with the other per-size resources.

---

## 8. Lossless Scaling chain (optional)

PS5-only (`-DLONGSHOT_LSFG`, include `gpu/vk/lsfg` before `third_party/lsfg`). The compute shaders are read at run time
from the player's `Lossless.dll` and translated (`lossless_dll.cpp`, `lsfg_translate.cpp`); nothing of Lossless Scaling
is in the repository.

- Search order (`lsfg_dirs`): `RX_VK_LSFG_DIR`, `/app0/lossless`, `/data/prosperoeden/user/lossless`.
  `RX_VK_LSFG=0` hides it.
- `lsfg::Backend::Create(physical, device, vma, modules, w, h, R8G8B8A8_UNORM, flow, error)`; `flow` (optical-flow
  scale) = 0.5 above 1920×1080, else 1; `RX_VK_LSFG_FLOW` 0.25..1.
- Every game frame is fed (`lsfg_feed`: copy into `FrameImage()`, `RecordShared`); `Reset()` when there is nothing to
  blend. From the third frame it has the in-between frame; `lsfg_take(t)` records `RecordGeneration(cmd, t)` at the
  chain's nearest moment (1/4, 1/3, 1/2, 2/3, 3/4) and copies `OutputImage()`.
- Makes 2x–4x and Auto; above 4x the built-in one does.
- Licence: GPL-3.0-or-later (lsfg-vk → Eden → PS5SX2).

---

## 9. AMD FSR 3.1 frame interpolation (off on the console)

Compiled into every build (`vk_fsr3fi.{h,cpp}`, 17 passes: 7 optical-flow + 10 interpolation, from the same SDK), but:

- **opt-in only**: `RX_VK_FSR_FG=1`; `asked()` returns 0 otherwise (`vk_fsr3fi.cpp:329`). Reason: the game draws its HUD
  into the same picture, so FSR moved the HUD with the scene (smeared HUD, ghost trail, #1635).
- The console's start-up defaults also set `RX_VK_FSR_FG=0` (`host/hos_main.c:2422`).
- It makes only the midpoint (t fixed at 0.5), so only at 2x; it needs the scene's depth and motion from
  `vk_fsr3_inputs.h` (taken at the gameplay upscale's dispatch whether or not FSR 3.1 upscales).
- Shown as `FgMaker::Fsr3`; on the console's "by" row value 2 is reserved for it and skipped.

---

## 10. Memory steps on the console

`fg_by::level_next/level_held` (`fg_by.h:37-58`), asked every 120 calls (~60 presents) in `memory_level_tick`:

- `room` = `hos_ps5_direct_room()` (the title's free direct memory); `line` = `ps5_tex_reserve()` =
  `HOS_PS5_TEX_RESERVE_MB` (default 2200 MiB; profiles: base 2048, Pro 1600) adjusted by the Memory margin row
  (+400 / −150 MiB), never under 512 MiB. `RX_VK_FG_AUTO_ROOM_MB` overrides it for a test.

| Level | Meaning | Down when | Up when |
|---|---|---|---|
| 0 | The row's generator | — | from 1 at room ≥ 2 × line |
| 1 | Built-in (no images of its own) | room < line | from 2 at room ≥ 1.5 × line |
| 2 | Off, images freed | room < line / 2 | — |

Down is immediate; up only after `kUpHold = 10` consecutive askings (memory in Hyrule Castle swung 460–1130 MiB within
seconds). `RX_VK_FG_LEVEL_CYCLE=<s>` cycles levels for testing. The menu's lines show "memory is short" via
`framegen_by_short()` and `framegen_memory_level()`.

---

## 11. Display thread and pacing

`display_main` (one detached thread, above-normal priority):

- Takes each set in order; `interval` = smoothed game frame time (7/8 old + 1/8 new, clamped 4–50 ms).
- **Frame pacing** row (`opts.pace`, key `frame_pacing`; the console's defaults set `RX_VK_PACE=1`): frames on an even
  line, `step = interval / shown`, never more than one game frame behind; off = as they come.
- Auto: each frame at its own refresh time (`due[k] = at[k] + game_ns`).
- **Present ahead** (`RX_VK_PRESENT_AHEAD`, default on): when the swapchain has as many spare images as frames in the set,
  all copies are submitted at once and only the presents wait for their times.
- High-resolution wait: `wait_until_near` then a spin with `SwitchToThread()`.
- Every 5 s the log reports frames on time/late and a histogram of gaps; on the PS5 also the delay from hand-over to
  present.

---

## 12. Window scaling and Sharpness

`framegen_scale` (`vk_framegen.cpp:1080`), on the display thread for every present (with or without frame generation):

- Runs when the Window scaling filter (`opts.upscale`, key `upscaling`: 0 Off, 1 Catmull-Rom, 2 Lanczos 2), Sharpness
  (`opts.sharpness` 0–100), ultrawide menu sides, or a shrink is needed.
- `fg_scale.comp`: the filter, then an RCAS-style contrast-adaptive sharpen (no halos past the local min/max). Push
  constants `{int mode; float sharp; float x0, x1; int side}` (20 B). `fg_scale_pq` for Native HDR10 (RGB10A2).
- This is the only sharpening: FSR's own RCAS is not used. On the console Auto sets Sharpness 30 % (Pro) or 35 % (base).

---

## 13. Settings menu rows and saved keys

All on the Graphics tab (`vk_menu.cpp:1596-1633`), saved in `longshot_options.ini`:

| Row | Variable | ini key | Values |
|---|---|---|---|
| Upscaler | `opts.dlss` | `dlss` | 0 game's network, 1 DLSS, 2 DLAA, **3 FSR 3.1**, 4 FSR 4, 5 FSR 4 AA, 6 Off, 7 XeSS, 8 XeSS AA (only available ones are offered) |
| Render resolution | `opts.resolution` | `resolution` | §3.10 |
| Sharpness | `opts.sharpness` | `sharpness` | 0–100, steps of 10 |
| Frame generation | `opts.framegen` | `frame_generation` | 0 Off, 1 Auto, 2–8 |
| Frame generation by | `opts.framegen_by` | `frame_generation_by` | §5.1 |
| Frame pacing | `opts.pace` | `frame_pacing` | 0/1 |
| Window scaling filter | `opts.upscale` | `upscaling` | 0/1/2 |

Keys come from `ini_key()` (the row name lower-cased with `_`, except the renamed ones listed there).
The FPS counter and the row's line name the generator that actually made the frames (`framegen_maker`).
Upscaler changes apply at once; the "by" row applies at once (images remade).

---

## 14. Console defaults

Two sources, in this order:

1. **Start-up environment** (`host/hos_main.c:2419`, only if not already set): `RX_VK_PACE=1`, `RX_VK_FSR_FG=0`, plus
   unrelated texture/cache switches.
2. **Auto (this PS5)** on a first start (`apply_auto`, `vk_menu.cpp:1139`, `auto_settings.h:103`):
   - Upscaler: **FSR 4 Lite** with Render resolution Auto when its files are built in (`fsr4_built`), else **FSR 3.1**;
   - Render resolution: Auto (dynamic);
   - Frame generation: **2x**;
   - Frame generation by: **Built-in**;
   - Output: 1920×1080 + Sharpness 30 % on the Pro (`HOS_PS5_RENDER_MB ≥ 3200` or `RX_VK_TEX_MAX_DIM ≥ 1024`),
     1280×720 + Sharpness 35 % on base/Slim;
   - Profile: docked.
   `RX_VK_AUTO_PRESET=0` keeps the struct defaults instead (`vk_menu.h`: framegen 2, framegen_by 3 = MihawkGen,
   dlss 0).

---

## 15. Environment switches

Put them in `longshot_env.txt` beside the title.

| Switch | Effect |
|---|---|
| `RX_VK_FSR=0/1` | FSR 3.1 never / always (over the row) |
| `RX_VK_FSR3_CHAIN=0` | FSR 3.1 with its own inputs (camera motion only) |
| `RX_VK_REACTIVE=1` (+ `_SCALE`, `_MAX`, `_DEBUG`) | Reactive mask for transparent draws |
| `RX_VK_FRAMEGEN=0` | Frame generation never |
| `RX_VK_FRAMEGEN_RADIUS=1..16` | Built-in search radius (quarter texels) |
| `RX_VK_MIHAWKGEN=0` | No network |
| `RX_VK_MIHAWKGEN_NET=<file>` | Another network file |
| `RX_VK_LSFG=0`, `RX_VK_LSFG_DIR`, `RX_VK_LSFG_FLOW` | §8 |
| `RX_VK_FSR_FG=1` | FSR 3.1 frame interpolation at 2x |
| `RX_VK_PACE=0/1`, `RX_VK_PRESENT_AHEAD=0` | §11 |
| `RX_VK_FG_AUTO_ROOM_MB`, `RX_VK_FG_LEVEL_CYCLE`, `RX_VK_FRAMEGEN_BY_CYCLE` | Tests of §10 and of the row |
| `RX_VK_UPSCALE_LOG=1` | Logs the window scaling pass once |
| `HOS_PS5_TEX_RESERVE_MB` | The memory line of §10 |
| `RX_VK_AUTO_PRESET=0` | No Auto choice on first start |

---

## 16. Log lines

| Line | Meaning |
|---|---|
| `vk: fsr3: AMD FSR 3.1 can run on this GPU` / `not on this GPU: …` | Device check |
| `vk: fsr3: its passes are ready (with/without subgroup operations)` | Pipelines made |
| `vk: fsr3: <rw>x<rh> -> <uw>x<uh>` | Images for a size |
| `vk: fsr3 on the chain: N frames drawn, … jitter … of P phases, depth …` | Every 600 frames |
| `vk: fsr3: the game's upscale runs (<why>)` | Fallback to the game's network |
| `vk: frame interpolation ready: …` | Built-in passes made |
| `vk: frame interpolation by: Built-in/MihawkGen/Lossless Scaling` | Generator changed |
| `vk: MihawkGen: its network makes the frames between the game's (WxH, N bytes of weights)` | Network loaded |
| `vk: MihawkGen: <error> (<path>): the renderer's own interpolation makes the frames` | Network failed |
| `vk: MihawkGen: N frames made in the last 600 presents` | Activity |
| `vk: LSFG: …` | §8 |
| `vk: frame interpolation by the memory left: … (N MiB free)` | §10 step |
| `vk: frame interpolation: off, its images (WxH) let go` | Freed |
| `ps5: frame generation by PS5_MihawkGen (<rev>)` | Build-time, network copied |

---

## 17. Tests that guard this

`tests/test_fsr3_shaders.py`, `test_fsr3_shader_options.py`, `test_fsr3_math.py` (+ `.cpp`),
`test_fsr3_release_frees.py`, `test_upscaler_rows.py` (+ `.cpp`), `test_upscaler_round_trip.py`,
`test_framegen_auto.py`, `test_framegen_gate.py`, `test_framegen_preset.py`, `test_framegen_resources.py`,
`test_fg_scale_sharpen.py`, `test_ps5_framegen_by.py`, `test_ps5_framegen_fill.py`, `test_ps5_framegen_memory.py`,
`test_ps5_lsfg_row.py`, `test_ps5_recorder_framegen_boundary.py`, `test_psychov35_fsr3*.py`. Run all with
`python -I -B tests/run_all.py`; many cut functions out of the sources by text, so rename with care.

---

## 18. Porting checklist

1. **Driver features**: push descriptors (≥ 15), synchronization2, storage-image extended formats and write-without-format,
   subgroup quad ops (optional). RADV from PS5_Vulkan has them.
2. **Loader**: add to the renderer's Vulkan loader every entry point FSR 3.1 and PS5_MihawkGen call (at least
   `vkCmdPushDescriptorSetKHR`, `vkCmdPipelineBarrier2`, `vkCmdPipelineBarrier`, `vkCmdWriteTimestamp`, `vkUnmapMemory`,
   `vkCmdClearColorImage`, `vkCmdCopyBufferToImage`) and compile MihawkGen with `-include` of that loader.
3. **FSR 3.1**: copy `third_party/fidelityfx-sdk` (keep `LICENSE.txt`), `scripts/fsr3_shaders.py`, the `fsr3_*` headers
   and `vk_fsr3*`; keep the eight shader options consistent with your inputs (HDR colour, low-res unjittered motion,
   reversed depth).
4. **Inputs**: provide render-size colour, reversed depth, motion toward the previous frame in render pixels (with object
   motion if possible), the projection, and reset on cuts.
5. **Jitter**: implement it in your game (projection P[0][2], P[1][2] on the GPU copy only) with Halton(2,3) and
   `dlss_jitter_phases`; turn it off when no temporal upscaler draws.
6. **Replace the game's upscale** with `fsr3::upscale` (or add your own call), output RGBA16F at the output size.
7. **Frame generation**: copy `vk_framegen.*`, `fg_by.h`, the `fg_*` shaders; call `framegen_record` at present and
   `framegen_queue` after submit; present through the display thread.
8. **PS5_MihawkGen**: clone at `c57232a9…`, compile its four sources, define `HOOKSHOT_MIHAWKGEN`, ship
   `network.fgw` at `/app0/framegen/network.fgw`; use 6 slots (3 sets × 2) and NEURAL for 2x/3x.
9. **Memory**: wire `room` (free direct memory) and `line` (your reserve) into `fg_by::level_held`; free images when off.
10. **Menu**: the rows of §13 with the same ini keys; on the console hide "by" value 0 and skip 2; set the Auto defaults of
    §14.
11. **Licences**: the title becomes GPL-3.0-or-later with MihawkGen and LSFG linked; FidelityFX is MIT (keep its
    notice).
12. **Test on the console**: log lines of §16, Frame generation by switching at once, memory steps in a crowded area,
    2x/3x/4x and Auto.

---

## 19. Known inconsistencies

Found while writing this; not changed here.

- `docs/PS5.md` says MihawkGen is the default generator, and `vk_menu.h`'s default is 3 (MihawkGen), but Auto on a
  first start sets **Built-in** (`apply_auto`, `vk_menu.cpp:1163`), which is what a new install gets.
- The comment in `vk_menu.h:23-25` numbers MihawkGen as 2 and Lossless as 3; `fg_by.h` (the code) uses 3 and 4.
- `docs/PS5.md` gives the textures' reserve as 1024 MiB; the code's default is 2200 MiB and the profiles set 2048 / 1600.
