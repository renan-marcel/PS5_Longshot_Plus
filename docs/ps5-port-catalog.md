# PS5 port catalog: PS5_PayloadSDK, PS5_Vulkan, shaders, the port and the settings menu

A map of how this repository turns a Switch 2 static recompilation into a native PS5 title, written so the same
structure can be rebuilt in another project. Every claim names the file it comes from; read that file before copying
the idea. Revisions are the ones pinned at `v0.3.40-plus`.

Contents: [1. Dependencies](#1-the-external-projects) · [2. Build and link](#2-build-and-link) ·
[3. The port's runtime](#3-the-ports-runtime-host-and-hostps5) · [4. Shaders](#4-shaders-from-nvn2-to-rdna-2) ·
[5. The settings menu](#5-the-settings-menu) · [6. Builder and kit](#6-the-builder-and-the-kit) ·
[7. Checklist for another repository](#7-replicating-it-in-another-repository) ·
[8. Repository references](#8-repository-references)

---

## 1. The external projects

| Project | Pinned | Where it is pinned | What it gives |
|---|---|---|---|
| **PS5_PayloadSDK** (fork of ps5-payload-dev/sdk) | `27d76d74` | `ps5/builder/build_kit.sh` `SDK_REV` | Toolchain (`prospero-lld`, `llvm-nm`), the console's headers and stub `.so` libraries, libc++/libc++abi/libunwind, and the **`ps5platform`** layer (`libps5platform.a`) |
| **PS5_Vulkan** | submodule `ps5/deps/PS5_Vulkan` (`05d9c17`) | `.gitmodules` | The RADV build scripts, the **link recipe** (`tools/radv-link.sh`), the compiler wrapper (`tooling/prospero-clang18`), the CRT (`tooling/native/app_crt.cpp`), the linker script, the **ELF→SELF tool** (`ps5-native-tool`), `runtime/libc.prx`, AGC stubs |
| **PS5_Mesa** (Mesa 26.2 with `-Dradv-winsys=ps5`) | `0f86253f` | `build_kit.sh` `MESA_REV` | `libvulkan_radeon.ps5.a`: RADV + ACO + Mesa runtime (+ Mesa's zlib) in one archive |
| **PS5_MihawkGen** | `c57232a9` | `build_kit.sh` `MIHAWKGEN_REV` | Neural frame generation (`framegen/src/*.cpp`) and its network `network.fgw` |
| FFmpeg + dav1d, zstd | built by `ps5/tools/build-ffmpeg.sh`, `build-zstd.sh` | | Movies (AV1), the game's zstd data and fonts |
| Vulkan / SPIR-V headers, VMA | `v1.4.345`, `vulkan-sdk-1.4.341.0`, `v3.3.0` | `build_kit.sh` | Headers only |

The SDK and Mesa are **forks** because console gaps are fixed there, not in this repository: kernel
declarations, missing libc functions and direct memory go to the SDK's `ps5platform`; the PS5 winsys goes to Mesa
(PS5_Vulkan's README, "The RADV port").

### 1.1 What the project uses from PS5_PayloadSDK

**Compiler target** (`ps5/deps/PS5_Vulkan/tooling/prospero-clang18`, a `sh` wrapper around the host clang):

```text
-target x86_64-sie-ps5 -fvisibility-nodllstorageclass=default -isysroot $SDK
-isystem $SDK/target/include/c++/v1 -isystem $SDK/target/include
-fno-stack-protector -fno-plt -femulated-tls -fdenormal-fp-math=ieee
```

`ps5/build.py` adds `-march=znver2 -ffp-contract=off -fno-omit-frame-pointer -ffunction-sections -fdata-sections`
(`COMMON`). Frame pointers are kept because console backtraces walk them.

**`ps5platform` headers** (`$SDK/target/include/ps5platform/`), and where they are used:

| Header | Used by | For |
|---|---|---|
| `kernel.h` | `host/ps5/win32_ps5.c`, `libs/mem_arena/src/os_mem_ps5.cpp`, `ps5_dm_pool.cpp` | Direct memory, virtual ranges, protection |
| `heap.h` | `win32_ps5.c` | The platform heap in direct memory (`malloc` is wrapped to it at link) |
| `shm.h` | `win32_ps5.c` | Shared mappings (zeroing through a second mapping, `host/ps5/zero_first.h`) |
| `context.h` | `win32_ps5.c`, `host/posix/win32_posix.c` | Machine context (`mc_rip`) in signal handlers / fibers |
| `klog.h` | `host/ps5/platform.c` | Kernel log output |
| `microphone.h` | `host/ps5/hos_sdl_ps5.c` | DualSense AudioIn (`ps5_microphone_*`) |

Others in the fork, unused here: `agc.h exec.h fdv.h fp.h ftp.h libc.h memory.h offload.h probe.h videoout.h`.

**System calls declared by hand** (no SDK header declares them; `host/ps5/platform.c`, `win32_ps5.c`):
`sceSystemServiceHideSplashScreen`, `sceSystemServiceLoadExec` (exit and restart), `sceSystemServiceParamGetInt`
(language), `sceUserServiceInitialize/GetInitialUser/GetLoginUserIdList`, `scePadInit/Open/GetHandle/Read/Close/
SetVibrationMode/SetVibration/SetLightBar`, `sceAudioOutInit/Open/Output/Close`,
`sceKernelAllocateDirectMemory/MapDirectMemory/ReleaseDirectMemory/DirectMemoryQuery/GetDirectMemorySize/
AvailableDirectMemorySize/ReserveVirtualRange/Mprotect/Munmap/QueryMemoryProtection/GetTscFrequency/Usleep/
DebugOutText/SendNotificationRequest`, `scePthreadGetaffinity/Setaffinity` (the pthread affinity calls do nothing).

**Link-time libc substitution** (PS5_Vulkan `tools/radv-link.sh`): no system module exports some libc functions, so
the platform layer implements them as `ps5_<name>` and the link binds them:

- `--wrap=malloc,calloc,realloc,free,posix_memalign,aligned_alloc,...`: every allocation goes to the platform heap in
  direct memory (libc's private heap ran out under shader compiles).
- `--wrap=pthread_create,pthread_join,pthread_detach`: thread stacks in direct memory.
- `--wrap=fclose,fflush`: `open_memstream` publishes its buffer (Mesa's `u_memstream`).
- `--defsym=<name>=ps5_<name>` for `qsort_r popen regcomp localtime_r newlocale strtod_l ... backtrace
  __cxa_thread_atexit_impl` and many locale functions.

### 1.2 What the project uses from PS5_Vulkan

| Item | Used by | Purpose |
|---|---|---|
| `tooling/prospero-clang18` | `ps5/build.py` `cc_wrapper`, `link.sh` | Compiler wrapper |
| `tools/radv-link.sh` (`radv_link_recipe`) | `ps5/tools/link.sh` | Sets `radv_linker_script`, `radv_link_inputs`, `radv_link_flags` |
| `tooling/psbc/ps5-pie-unwind.ld` | via the recipe | Linker script (PIE with unwind tables) |
| `tooling/native/app_crt.cpp`, `app-symbols.map` | `link.sh` | CRT entry `_start`, exported symbol list |
| `vendor/ps5/sdk/stubs/agc_*_canary_link_stub.c` | `link.sh` `stub()` | Stub `libSceAgc.prx` / `libSceAgcDriver.prx` (RADV calls AGC; the SDK has no stubs) |
| `build/host/ps5-native-tool` | `link.sh` | `link` (ELF → `eboot.elf`, imports resolved against SDK stubs) and `self --sign` (fake SELF, magic `0x1D3D154F`) |
| `runtime/libc.prx` (+ `.sha256`) | `link.sh` | Copied to `sce_module/libc.prx` |
| `tools/build-radv.sh` | `build_kit.sh` | Builds `libvulkan_radeon.ps5.a` from PS5_Mesa |

RADV is linked **`--whole-archive`**: Mesa's dispatch tables reference entry points weakly, and a weak reference
pulls no archive member, so without it entry points read as `NULL`. Consequence: any library that RADV's archive
already contains (zlib) must **not** be linked a second time (`ps5/build.py` comment, `tests/test_zlib_wiring.py`).

---

## 2. Build and link

### 2.1 The route (`docs/PS5.md`)

| Step | Tool | Output |
|---|---|---|
| Read the program | `nx2/nup.py --only exefs` | exefs from the player's `.nup` |
| Lift ARM64 → C | `nx2/lift.py --standalone --write` | `work/lift/sa/gen/code_*.c`, `a64_table.c`, `hos_image.c`, ..., and `image.bin` |
| Compile | `ps5/build.py` | `work/ps5/obj/*.o` (game, host, vk, opus, imgui, lsfg, fsr4, mem_arena, mihawkgen) |
| Link + sign | `ps5/tools/link.sh` | `dist/PPSA99198/eboot.bin`, `sce_sys/`, `sce_module/libc.prx`, `image.bin` |
| Data | `ps5/builder/game_data.py`, `data_packs.py` | `Data/*.pak` + `Data.idx` |

### 2.2 `ps5/build.py`: the object groups

| Group | Sources | Notable flags |
|---|---|---|
| `game_*` | lifted `code_*.c`, `a64_table.c`, `a64_hooks.c`, `a64_suyu.c`, `a64_stubs.c`, `hos_image.c`, `nvn2_exports.c`, `rt64/a64_rt.c` | `-O1 -mcx16 -DA64_POLLING -DA64_WRITE_TRACK -mllvm -rotation-max-header-size=0` |
| `host_*` | `host/*.c` (minus `skip`), `host/posix/{win32_posix,display_sdl,linux_stubs}.c`, all of `host/ps5/*.c` | `-O2 -D_GNU_SOURCE -Dmkdir=hos_ps5_mkdir -Werror=implicit-function-declaration`; version stamp on `hos_main.c` |
| `vk_*` | `nx2/build.py vk_sources()` (renderer + Eden recompiler + sirit) | C++20, exceptions on (Eden throws), `-DVK_NO_PROTOTYPES -DMKWVK_INCLUDES=2 -include host/ps5/win32_ps5.h`, shader stamp on `vk_shader.cpp` |
| `vk_imgui_*` | Dear ImGui + `imgui_impl_vulkan` | `IMGUI_IMPL_VULKAN_NO_PROTOTYPES`, no demo/debug/win32 |
| `opus_*`, `lsfg_*`, `fsr4_*`, `mem_arena_*`, `mihawkgen_*` | third-party and libs | |

Objects are cached by `sha1(flags + header digest + source)` in `<obj>.key`; a rebuild compiles only what changed.
`--kit` compiles everything except `game_*` (no game needed); `kit-gen/` provides the two lift headers the runtime
includes.

Key PS5 defines: `__PROSPERO__` (set by the target) gates every console branch in shared files;
`A64_HOST_BASE=0x1000000000` (guest window at 64 GiB).

### 2.3 `ps5/tools/link.sh`

1. Compile the CRT (`app_crt.cpp`), build AGC stub `.so` files.
2. `source radv-link.sh; radv_link_recipe "$vulkan" "$sdk" "$archive"`.
3. `prospero-lld` with the recipe's script/flags, `--version-script app-symbols.map` + a local map (libc names defined
   inside the title stay local: the title converter refuses exported libc names), `--gc-sections`, `-e _start`,
   objects from `objects.txt`, FFmpeg/dav1d/zstd archives, the stubs, RADV inputs, `libps5platform.a`,
   `--as-needed $SDK/target/lib/*.so`.
4. Weak undefined symbols that nothing exports are bound to 0 (`--defsym=x=0`) and the link is repeated (RADV leaves
   ~5,700 entry points to Mesa's common code).
5. Refuse imports exported only by `libkernel_sys` / `libScePosixForWebKit` (a title does not load them: null at run
   time).
6. `ps5-native-tool link ... --module-sdk 0x02000009 --companion-sdk 0x08050001`, then `self --sign`, `self --inspect`.
7. Lay out `dist/<titleId>/`: `eboot.bin`, `sce_sys/` (`param.json`, `icon0.png`, `pic0.dds`, `pic1.dds`),
   `sce_module/libc.prx`, `image.bin`.

`ps5/sce_sys/param.json`: `titleId PPSA99198`, `attribute3 139722816` (`0x8540040`: Pro memory pool + high CPU
clock; the builder writes `0x140040` for the base profile), `kernel.flexibleMemorySize 754974720`.

---

## 3. The port's runtime (`host/` and `host/ps5/`)

**Principle:** the Linux build is the base (`host/` + `host/posix/win32_posix.c`, which implements the Win32 calls
the runtime makes on POSIX). The console replaces only what Linux does differently, behind `__PROSPERO__` and in
`host/ps5/` (`docs/PS5.md`, "What is the PS5's").

| Linux | PS5 | File |
|---|---|---|
| SDL window, controllers, sound, microphone | `VK_KHR_display` plane surface, scePad (DualSense), sceAudioOut 48 kHz stereo s16, `ps5platform` microphone | `host/ps5/hos_sdl_ps5.c`, `platform.c` |
| Guest window at 16 TiB, pages on first touch | Window at 64 GiB, 64 GiB reserved in 16 GiB pieces, committed in 64 KiB units of **direct memory**, mapped CPU+GPU read-write, zeroed through a separate mapping before the game can see it | `win32_ps5.c`, `zero_first.h`, `host/hos.h` |
| `dlopen` of the renderer / `libvulkan.so` | Linked in; `dlopen`/`dlsym` answer from a table | `win32_ps5.c` |
| Thread/fiber stacks from mmap | Reserved in full, 256 KiB backed, grown on fault, max 16 MiB (`HOS_PS5_STACK_MB`) | `win32_ps5.c` |
| futex, gettid, /proc | `_umtx_op`, `pthread_getthreadid_np`, known layout | `host/posix/win32_posix.c` |
| `_exit` | `sceSystemServiceLoadExec("exit")`; restart = `LoadExec("/app0/eboot.bin")` + `/app0/restarted.txt` | `win32_ps5.c` |
| romfs from a folder / `.nup` | Packs `Data/*.pak` + `Data.idx`, read with `pread`, validated once at start, lock-free afterwards | `pak_romfs.c` |
| — | Read-ahead of a scene's files (`Data.deps`), I/O stats | `asset_prefetch.c` |
| stderr log | Files in `<title>/logs/` (stderr goes to klog only) and `bug-reports/` on a crash or GPU freeze | `ps5_logfile.c`, `ps5_bug_report.c` |
| System language | `sceSystemServiceParamGetInt` | `console_language.c` |
| libc functions the console lacks | Defined locally (`fnmatch isatty pthread_setname_np timegm ...`) | `longshot_ps5.c`, `link.sh` local map |

**Why the guest window moved** (`host/ps5/win32_ps5.h`): the console grants nothing at or above 1 TiB; RADV keeps
[8, 12) GiB for its 32-bit window and [256, 512) GiB for device memory; the platform heap reserves 16 GiB at
128 GiB. The window is therefore host [64, 128) GiB.

**Guest pages carry the GPU bits** from the start: the renderer imports the game's memory pools with
`VK_EXT_external_memory_host`, and any later protection change without GPU bits makes the GPU fault.

**Memory management on the console** (switches written by the builder into `longshot_env.txt`):
`HOS_PS5_RENDER_MB`, `HOS_PS5_TEX_RESERVE_MB`, `HOS_PS5_MEM_FLOOR_MB` (clean exit below it),
`RX_VK_TEX_MAX_DIM`, `RX_VK_IMPORT_CHUNK_MB`/`SPAN_MB`, `LONGSHOT_ZONE_SCRATCH_ARENA`, `LONGSHOT_ZONE_TEX_EVICT`,
`LONGSHOT_DM_OFFSET_ALLOCATOR` (`libs/mem_arena/src/ps5_dm_pool.cpp`), `HOS_PS5_HEAP_GIVE_BACK`. Profiles:
`MODELS` in `ps5/builder/pipeline.py`.

**Environment on the console:** there is no environment at launch, so `host/hos_main.c` reads
`/app0/longshot_env.txt` (`NAME=VALUE`, only `RX_`/`HOS_`/... switches) before anything else; a test run uses
`/app0/hookshot_test_env.txt` instead. Without the file the base profile's safe values apply.

**Input mapping** (`hos_sdl_ps5.c`): SDL gamepad order → scePad bits; Back = touch-pad click, Start = Options.
Rumble via `scePadSetVibration`. Motion sensors and the touch surface are not read. Full detail: [ps5-dualsense-reference.md](ps5-dualsense-reference.md).

**Microphone** (`hos_sdl_ps5.c`, `ps5_mic_core.h`): `ps5_microphone_read` at 16 kHz → ring buffer → resampler to
48 kHz → +6 dB saturated gain → `host/nn_audio_in.c`; an RMS meter feeds the menu.

**Display** (`hos_sdl_ps5.c`): `vkGetPhysicalDeviceDisplayPropertiesKHR` → the mode matching `HOS_PS5_DISPLAY`
(`3840x2160`, `2560x1440`, `1920x1080`) at 59.94 Hz, or 119.88 Hz with `HOS_PS5_HZ=120` →
`vkCreateDisplayPlaneSurfaceKHR`. The menu's Output resolution picks the mode at the next start.

---

## 4. Shaders: from NVN2 to RDNA 2

```text
game's NVN2 program (Ampere machine code + 0xd8-byte control section in guest memory)
  → lowered to Maxwell          gpu/vk/eden/shader_recompiler/frontend/ampere (lower_to_maxwell)
  → Eden's recompiler → SPIR-V  gpu/vk/vk_shader.cpp (+ sirit), questions answered from NVN state
  → RADV / ACO → RDNA 2 ISA     the driver, linked in
```

**Translation** (`gpu/vk/vk_shader.cpp`): a stage's package is its control section (magic `0x98761234`, code length
`+0x38`, c1 constants `+0x40..0x44`, stage `+0x56`, workgroup size `+0x58`) and its code area. c0/c2 come from the
driver banks (`vk_bank.cpp`), c1 from the code area, user uniform buffers c3–c18 from guest memory, texture types from
registered textures. All stages of a program share one descriptor set in Eden's order.

**Caches, from fastest to slowest to rebuild:**

| Cache | File | Stamped by |
|---|---|---|
| Translated programs (SPIR-V + reflection) | `longshot_programs.bin` + `.idx` (`vk_progcache.cpp`) | `program_cache_stamp`: translator stamp (`nx2/translator_files.py`, `-DLONGSHOT_SHADER_STAMP`) + `kProgramCacheFormat` |
| Vulkan pipeline cache | `cache/longshot_vk_pipelines.bin` (`pipeline_cache_file.h`, `pcache_stamp.h`) | `longshot_vk_pipelines.stamp`; dropped on a new stamp. `RX_VK_PS5_NO_PCACHE=1` turns it off on the console |
| Driver disk cache | `/app0/radv-shader-cache` (Mesa, `MESA_SHADER_CACHE_MAX_SIZE=10G` from `hos_main.c`) | Mesa's own |

**Building pipelines before play** (`ps5/builder/shader_lists.py`, the builder's "Listing the game's shaders" step):

- `longshot_shaders.bin`: every program in the player's game (`nx2/shader_census.py` over `Shader/`, `Layout2Shader/`,
  `Lib/`, `Movie/Ndve/`, `Effect/`, `Pack/ZsDic.pack.zs`). Made from the game: never shipped.
- `longshot_pipeline_states_shipped.bin`: recorded pipeline states from `assets/pipeline_states/` (hashes, formats,
  draw state; no game code).
- First start prepares them (`vk_draw.cpp` `prepare_run`, `precompile_run`) in a launch of its own, so the compile
  memory goes back before play. Why: a pipeline compiled during play leaves its memory in the title heap (906 MiB
  mapped for 489 in use), which ran base consoles out of memory entering new areas.
- `RX_VK_COMPILE_SHADERS=most|all` (`compile_all()` in `vk_draw.cpp`): `all` also builds predicted pipelines.

**Shaders that hang the GPU** (`gpu/vk/gpu_skip.h`): a fixed array of program keys read on every draw/dispatch; their
draws are not recorded. Sources: `ps5/builder/known_gpu_hangs.txt` (written as `RX_VK_GPU_SKIP` in
`longshot_env.txt`) and the Debug tab's **GPU freeze shader** row (saved as `gpu_skip=` in `longshot_options.ini`),
fed by the watchdog's last `GPU_FREEZE_2S` line in `logs/crash_trace.txt`.

**The renderer's own shaders** (`gpu/vk/shaders/*.comp|vert|frag`): compiled with glslang to `*_spv.h` headers that
record the source's SHA-256; regenerate them, never edit them.

**Frame generation** (`gpu/vk/vk_framegen.cpp`, `fg_by.h`): PS5_MihawkGen's network (default, 2x/3x, network at
`/app0/framegen/network.fgw`), the renderer's own interpolation, or Lossless Scaling's shaders read from the
player's `Lossless.dll`. It steps down with free memory (under `HOS_PS5_TEX_RESERVE_MB` the built-in one, under half
none).

**Upscaling:** AMD FSR 3.1 (built in) or FSR 4.1.2 Lite/INT8 from `/app0/fsr4/<variant>` or
`/data/homebrew/PPSA99198/fsr4/<variant>` (`gpu/vk/vk_fsr4.cpp`).
Upscaler (FSR 3.1) and frame generation (built-in, PS5_MihawkGen, Lossless Scaling) in detail: [ps5-upscaler-framegen-reference.md](ps5-upscaler-framegen-reference.md).


---

## 5. The settings menu

### 5.1 Architecture

| Piece | File | Role |
|---|---|---|
| Options struct | `gpu/vk/vk_menu.h` `struct Options` | One `int` per setting, with console defaults under `#ifdef __PROSPERO__` (e.g. `framegen = 2`) |
| Row table | `gpu/vk/vk_menu.cpp` `struct Row`, `rows[]` | `tab, name, int* value, lo, hi, step, text(v), help, hint(v, variant), restart, preset_exempt, heading` |
| Tabs | `tab_titles[]` | Graphics, Audio, Gameplay, Controls, Amiibo, Debug, Mods |
| Persistence | `save()`, `menu_init()`, `ini_key(row)` | `longshot_options.ini`, one `key=value` per row; the key is stable while rows are renamed |
| Drawing | `menu_record()` with Dear ImGui (`vk_imgui.cpp`, `vk_ui.h`) | Drawn over the swapchain image at the last step of a present: free while closed, never seen by frame generation |
| Input | `menu_tick()`, `vk_menu_keys.h` | Open/close, navigation, confirm/back follow the A/B bindings |
| Text | `vk_menu_i18n.cpp`, `menu_i18n.h`, `startup_i18n.h` | Localised labels |
| Restart rows | `menu_restart.h` | "After restart" tag; on close, *Restart now* / *Later* |
| Host bridge | `gpu/vk/vk_api.h` `MkwVkHost` / `MkwVkRenderer` (`MKWVK_API_VERSION 29`) | Values the host reads (`HOS_OPT_*` ids via `menu_option_set` / host polling), the mods catalog (`mods_info`), mic level, amiibo |

**Adding a row:** add a field to `Options`, a `Row` entry (with `text` and `help`), its `ini_key`, the host side if
the game reads it (`HOS_OPT_*` enum in `vk_api.h`, bump `MKWVK_API_VERSION` if `MkwVkHost`/`MkwVkRenderer` changes).
Tests cut functions out of `vk_menu.cpp` by text (`tests/srccut.py`): run `tests/run_all.py` after any reshaping.

### 5.2 On the console

- **Open:** touch-pad click + Options together (the Switch's − and +, mapped to SDL Back + Start); the PS
  button stays the console's. The game gets no pad input while it is open.
- **Navigate:** L1/R1 tab, D-pad row/value, the button bound to A confirms, B goes back.
- **Console-only behaviour** (`#ifdef __PROSPERO__` in `vk_menu.cpp`): Frame generation values named by their effect
  ("2x (game at 30 fps)", "Fill to 60 fps"); Frame generation by: Built-in / MihawkGen / Lossless; Threaded rendering
  On = recorder thread only, Auto = Off; Auto output 1280x720 on base consoles; no "open folder" actions (no desktop).
- **Files:** `longshot_options.ini` (settings), `longshot_mods.ini` (Mods tab), `language.txt` (Game language),
  `gpu_skip=` inside the options file.

---

## 6. The builder and the kit

- **Kit** (`ps5/builder/build_kit.sh` → `make_kit.py`): everything that is not made from the game, pre-compiled:
  runtime/renderer/ImGui/opus/MihawkGen objects, RADV/FFmpeg/dav1d/zstd archives, the SDK's headers and libraries,
  the link scripts and flags, the lifter's sources, the title folder's own files, `kit.json` (revisions, flags) and
  `NOTICE.md`. Its version comes from `LONGSHOT_VERSION` or `git describe` (`nx2/version.py`).
- **Builder** (`ps5/builder/app.py` window, `pipeline.py` steps): reads the game's program, translates it to C,
  compiles the game's part against the kit, links, makes the title folder, lists the shaders, extracts the data,
  downloads amiibo. Profiles: `MODELS`. CLI: `--cli --game --out --model base|pro`.
- **Packages** (`ps5/builder/package.py`): its own Python (python-build-standalone), llvm-mingw's clang (which has the
  PS5 target), `ps5-native-tool`, and the kit, for Windows, Linux (AppImage) and macOS. Release workflow:
  `.github/workflows/builder-release.yml`.

---

## 7. Replicating it in another repository

1. **Pin the stack:** add PS5_Vulkan as a submodule; pin PS5_PayloadSDK, PS5_Mesa (and PS5_MihawkGen if you want
   frame generation) by revision in a `build_kit.sh`-style script that builds RADV and installs the SDK once into
   `.local/`.
2. **Compile with the wrapper:** route every compile through `prospero-clang18` with `PS5_PAYLOAD_SDK` and
   `PS5_CLANG` set; add `-march=znver2 -fno-omit-frame-pointer -ffunction-sections -fdata-sections`.
3. **Link with the recipe:** copy `ps5/tools/link.sh` (CRT, AGC stubs, `radv_link_recipe`, local version map,
   weak-symbol pass, null-import check, `ps5-native-tool link` + `self --sign`). Do not link a second copy of anything
   RADV's archive contains.
4. **Platform layer:** keep your Linux/POSIX build as the base and add a `host/ps5/` with: VK_KHR_display surface,
   scePad, sceAudioOut, (optional) `ps5platform` microphone, direct-memory allocation, thread stacks, exit/restart via
   `sceSystemServiceLoadExec`, log files under the title folder, libc functions the console lacks.
5. **Address space:** stay below 1 TiB and outside RADV's [8, 12) and [256, 512) GiB and the heap's 128 GiB+16 GiB;
   map GPU-visible pages with GPU bits from the start if the GPU imports them.
6. **Configuration without an environment:** read `/app0/<name>_env.txt` at start; have safe defaults when it is
   missing.
7. **Shaders:** keep the translator output in a stamped program cache, let RADV keep its disk cache in the title
   folder, and build known pipelines before play in a separate launch on memory-tight consoles.
8. **Menu:** an `Options` struct + a `Row` table + an ini keyed by stable names, drawn with ImGui after the frame;
   open it with a pad combination; put console-specific rows/defaults behind `__PROSPERO__`.
9. **`param.json`:** your title ID, `attribute3` for the memory/CPU mode you need, `flexibleMemorySize`.
10. **Never** ship anything made from the game: build it on the player's PC.

### Licences to respect

PS5_Vulkan, PS5_Mesa's RADV (MIT/Mesa licences inside a GPL title), PS5_MihawkGen (GPL-3.0-or-later),
`host/ps5/platform.c` and `platform.h` (MIT, from PS5_VulkanTemplate), PS5_PayloadSDK (check each part's notice).
The kit's `NOTICE.md` lists each part.

---

## 8. Repository references

### 8.1 Required to build the PS5 title

What `ps5/builder/build_kit.sh` and `.gitmodules` fetch. The **fork** column is what this repository builds from (pinned
revision); the **original** is where the fork came from.

| Project | Fork used here | Original | Pinned | Fetched by |
|---|---|---|---|---|
| PS5_Vulkan | [renan-marcel/PS5_Vulkan](https://github.com/renan-marcel/PS5_Vulkan) | [mihawk-99/PS5_Vulkan](https://github.com/mihawk-99/PS5_Vulkan) | `05d9c17` | git submodule `ps5/deps/PS5_Vulkan` |
| PS5_Mesa (RADV) | [renan-marcel/PS5_Mesa](https://github.com/renan-marcel/PS5_Mesa) | [mihawk-99/PS5_Mesa](https://github.com/mihawk-99/PS5_Mesa) | `0f86253f674c425052948eb3cb116c81e646a734` | `build_kit.sh` `MESA_REPO` / `MESA_REV` |
| PS5_PayloadSDK | [renan-marcel/PS5_PayloadSDK](https://github.com/renan-marcel/PS5_PayloadSDK) | [mihawk-99/PS5_PayloadSDK](https://github.com/mihawk-99/PS5_PayloadSDK), from [ps5-payload-dev/sdk](https://github.com/ps5-payload-dev/sdk) | `27d76d74f3c83b65092b4d2ed3b2374a95af5c3b` | `build_kit.sh` `SDK_REPO` / `SDK_REV` |
| ps5-payload-sdk release (binaries the fork installs over) | | [ps5-payload-dev/sdk v0.45](https://github.com/ps5-payload-dev/sdk/releases/tag/v0.45) | sha256 `5fac6409…291a2c` | the fork's `platform/tools/setup-sdk.sh` |
| PS5_MihawkGen (frame generation) | | [mihawk-99/PS5_MihawkGen](https://github.com/mihawk-99/PS5_MihawkGen) | `c57232a9f16bcb6df5fe07c9bb631518f2b1cc0e` | `build_kit.sh` `MIHAWKGEN_REV` |

Downloads made by the kit's build:

| What | Source | Script |
|---|---|---|
| FFmpeg | [ffmpeg.org/releases](https://ffmpeg.org/releases/) | `ps5/tools/build-ffmpeg.sh` |
| dav1d (AV1 movies) | [code.videolan.org/videolan/dav1d](https://code.videolan.org/videolan/dav1d) | `ps5/tools/build-ffmpeg.sh` |
| zstd | [facebook/zstd](https://github.com/facebook/zstd) | `ps5/tools/build-zstd.sh` |
| Vulkan headers `v1.4.345` | [KhronosGroup/Vulkan-Headers](https://github.com/KhronosGroup/Vulkan-Headers) | `build_kit.sh` `headers` |
| SPIR-V headers `vulkan-sdk-1.4.341.0` | [KhronosGroup/SPIRV-Headers](https://github.com/KhronosGroup/SPIRV-Headers) | `build_kit.sh` `headers` |
| Vulkan Memory Allocator `v3.3.0` | [GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator](https://github.com/GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator) | `build_kit.sh` `headers` |

Packaging the builder (`ps5/builder/package.py`): [mstorsjo/llvm-mingw](https://github.com/mstorsjo/llvm-mingw)
(clang with the PS5 target, for every system), [astral-sh/python-build-standalone](https://github.com/astral-sh/python-build-standalone),
[madler/zlib](https://github.com/madler/zlib) (the native tool), [AppImage/appimagetool](https://github.com/AppImage/appimagetool).

### 8.2 Vendored in this repository (no fetch needed)

| Part | Folder | Upstream |
|---|---|---|
| Eden's shader recompiler | `gpu/vk/eden` | [git.eden-emu.dev/eden-emu/eden](https://git.eden-emu.dev/eden-emu/eden) |
| suyu's graphics decoders / AArch64 translator | `gpu/third_party/suyu` | suyu |
| sirit (SPIR-V emitter) | `gpu/vk/sirit` | sirit |
| Dear ImGui `v1.92.9b` | `third_party/imgui` | [ocornut/imgui](https://github.com/ocornut/imgui) |
| zlib 1.4 (headers on the PS5) | `third_party/zlib` | [madler/zlib](https://github.com/madler/zlib) |
| zstd, Opus, SDL2, zbic, a64-kit, FidelityFX | `third_party/*` | each folder's `PROVENANCE.md` |
| Lossless Scaling frame generation port | `third_party/lsfg`, `gpu/vk/lsfg` | [Swordpdf/PS5SX2](https://github.com/Swordpdf/PS5SX2), from [PancakeTAS/lsfg-vk](https://github.com/PancakeTAS/lsfg-vk) |
| OffsetAllocator | `libs/mem_arena/third_party/offset_allocator` | Sebastian Aaltonen's OffsetAllocator |
| PS5 platform glue (pad, sound, klog, exit) | `host/ps5/platform.c`, `platform.h` | [mihawk-99/PS5_VulkanTemplate](https://github.com/mihawk-99/PS5_VulkanTemplate) (MIT) |

`python -I scripts/check_third_party.py` checks every vendored part against its `PROVENANCE.md`.

### 8.3 The game side (recompilation)

| Project | Link | Role |
|---|---|---|
| Longshot | [git.magicbean.dev/MagicBeanDev/Longshot](https://git.magicbean.dev/MagicBeanDev/Longshot) | The recompilation and the Vulkan renderer this port builds on |
| Hookshot | [NotRexed/Hookshot](https://github.com/NotRexed/Hookshot) | What Longshot was forked from |
| PS5 Longshot Plus (upstream of this fork) | [groovy2312/PS5_Longshot_Plus](https://github.com/groovy2312/PS5_Longshot_Plus) | The `origin` remote |
| This fork | [renan-marcel/PS5_Longshot_Plus](https://github.com/renan-marcel/PS5_Longshot_Plus) | The `fork` remote |

### 8.4 Reference projects (not built, useful to read)

| Project | Why |
|---|---|
| [mihawk-99/PS5_VulkanTemplate](https://github.com/mihawk-99/PS5_VulkanTemplate) | Minimal title that links RADV: the origin of `link.sh` and `platform.c` |
| [mihawk-99/PS5_RetroArch](https://github.com/mihawk-99/PS5_RetroArch) | Another RADV title; how MihawkGen is wired into a build |
| blackbearreloaded/ProsperoEden (cited by PS5_Vulkan; not reachable on GitHub on 2026-12-01) | Eden's Vulkan renderer on RADV; the `attribute3` value |
| blackbearreloaded/ps5-native-app-boilerplate (cited by PS5_Vulkan; not reachable on GitHub on 2026-12-01) | Origin of the `prospero-clang18` wrapper |
| blackbearreloaded/ps5-opengl (cited by PS5_Vulkan; not reachable on GitHub on 2026-12-01) | The PS5 OpenGL SDK PS5_Vulkan is a companion to |
| [ps5-payload-dev/ftpsrv](https://github.com/ps5-payload-dev/ftpsrv), [klogsrv](https://github.com/ps5-payload-dev/klogsrv) | FTP upload and kernel log on the console |
| [etaHEN/etaHEN](https://github.com/etaHEN/etaHEN) | Homebrew environment titles are launched from |
