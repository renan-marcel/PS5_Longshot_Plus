# PS5 Longshot Plus (`PPSA99198`)

A native PlayStation 5 port of **Longshot**, the static recompilation of *The Legend of Zelda: Ocarina of Time* for
Nintendo Switch 2, with a desktop **builder** for Windows, Linux and macOS.

**Current version: `v0.3.40-plus`** · [Releases](https://github.com/renan-marcel/PS5_Longshot_Plus/releases/latest)
· [Português (Brasil)](Readme_PTBR.md)

> **Nothing from the game is in this repository or its releases.** The title is built on your computer from your own
> copy of the game. Never share the folder it makes (`PPSA99198`), its packs, or anything made from your game.

---

## Contents

- [How it works](#how-it-works)
- [What's new in v0.3.40-plus](#whats-new-in-v0340-plus)
- [Requirements](#requirements)
- [Build the title](#build-the-title)
- [Put it on the console](#put-it-on-the-console)
- [Console profiles](#console-profiles)
- [In-game menu and controls](#in-game-menu-and-controls)
- [Mods](#mods)
- [Amiibo](#amiibo)
- [Optional: AMD FSR 4 (Lite)](#optional-amd-fsr-4-lite)
- [Files on the console](#files-on-the-console)
- [Updating and saves](#updating-and-saves)
- [Known issues](#known-issues)
- [Troubleshooting](#troubleshooting)
- [For developers](#for-developers)
- [License and credits](#license-and-credits)

---

## How it works

1. The builder reads the game's ARM64 program from your `.nup` and translates it to LLVM IR (`longshot-builder`, Rust).
2. That C is compiled for the PS5 (`x86_64-sie-ps5`) and linked with Longshot's runtime (`host/`), which plays the
   part of the Switch's system, and the Vulkan renderer (`gpu/vk/`), which replays the game's NVN2 graphics on
   RADV, Mesa's Vulkan driver for AMD GPUs, ported to the PS5 (`PS5_Vulkan`).
3. The game's data is packed into the title folder, so the console never opens the `.nup`.
4. Frame generation on the console comes from `PS5_MihawkGen`.

More detail: [docs/architecture-overview.md](docs/architecture-overview.md), [docs/PS5.md](docs/PS5.md),
[ps5/README.md](ps5/README.md) and [docs/design.md](docs/design.md).

---

## What's new in v0.3.40-plus

- **`.zip` mod packages and a Mods tab.** RomFS mods can be folders or `.zip` files (Store or Deflate). Each ZIP is
  checked, extracted once to `modcache/` and reused while it is unchanged. The menu's **Mods** tab reorders mods and
  turns each one on or off, saved in `mods.json`.
- **DualSense microphone.** Captured on the console (with +6 dB gain) for the game's ocarina hint and the menu's level
  meter.
- **Virtual amiibo.** The game's `nn::nfp` calls are answered by a built-in amiibo core. The builder can download the
  AmiiboAPI catalogue and the **Amiibo** tab picks a figure.
- **Memory on the PS5.** A native Direct Memory backend with an OffsetAllocator pool, a scratch arena for loading and
  texture uploads, zone-aware texture eviction, trimming of freed memory, and giving unused heap pages back.
- **Diagnostics.** Textures are tagged with the file they came from; `logs/memory.txt` is written at each zone change
  and every minute; a crash or freeze leaves a report in `bug-reports/`.
- **Stability.** Fixes for a race in the vCPU kick across fiber switches, conservative memory after a kernel panic,
  and compute shader `02a3a0b9823e14ce` left out on base consoles (it hung the GPU).
- **Menu.** Optional memory graph under the FPS counter, a clock, and the runtime version in the log and the menu.
- **Builder.** Pinned PS5 SDK and Mesa revisions, updated console profiles, and release packages for four systems.

---

## Requirements

**Your copy of the game**, as a `.nup` file: program `0400486024DEC000`, update **v131072**, build `e0f3ccfa`.
Other versions are not supported.

**A PS5 that runs homebrew**: a jailbroken console with a homebrew environment that starts titles from
`/data/homebrew`, and an FTP server (port 2121 or 1337). This repository does not explain how to set that up.

**A computer to build on:**

| | |
|---|---|
| **System** | Windows 10/11 x64, Linux x64 with glibc 2.35 or newer, or macOS 12 or newer (Apple Silicon or Intel) |
| **Memory** | 2 GB free at the least. Less memory makes the build slower |
| **Storage** | About 30 GB free where you build (the game's data is about 24.4 GiB), plus 1 GB for the builder |
| **Time** | Roughly 40 to 70 minutes on a 6-core PC, most of it compiling. A second build is much shorter |
| **Internet** | Only to download the builder (and the amiibo catalogue, if you ask for it) |

The builder carries its own Python, compiler and the ready-built parts of the title: nothing else to install.

---

## Build the title

### Download the builder

From the [latest release](https://github.com/renan-marcel/PS5_Longshot_Plus/releases/latest):

| Your computer | File |
|---|---|
| Windows x64 | `PS5LongshotPlusBuilder-<version>-windows-x64.zip` (portable folder, no installer) |
| Linux x64 | `PS5LongshotPlusBuilder-<version>-linux-x64.AppImage` |
| macOS Apple Silicon | `PS5LongshotPlusBuilder-<version>-macos-arm64.zip` |
| macOS Intel | `PS5LongshotPlusBuilder-<version>-macos-x64.zip` |

Each file has a `.sha256` beside it.

### Start it

- **Windows:** unpack the zip anywhere and start `PS5LongshotPlusBuilder-Windows-x64.exe`. Keep the folder whole.
  Windows may warn that the program is not signed.
- **Linux:** `chmod +x PS5LongshotPlusBuilder-*.AppImage`, then start it. It needs FUSE (`libfuse2`); otherwise add
  `--appimage-extract-and-run`.
- **macOS:** unzip it. If Gatekeeper blocks the unsigned app, run `xattr -cr <app>.app` in Terminal, then open it.

### Build

1. **Game file:** choose your `.nup`.
2. **Build into:** choose a folder on your computer.
3. **Console:** **PS5 / PS5 Slim** or **PS5 Pro** (see [Console profiles](#console-profiles)).
4. Options:
   - **Download amiibo**: the amiibo catalogue and pictures (about 151 MB downloaded once, 42 MB in the title).
   - **Game data as a folder**: loose files in `Data/` instead of packs, only if you need them.
   - **Skip shaders known to hang the GPU**: on by default (`ps5/builder/known_gpu_hangs.txt`).
   - **Memory to use**: lower it on a PC with little free memory.
5. Press **Build**. The steps are: reading the game's program, translating the game's code, compiling for the console,
   linking, making the title folder, listing the game's shaders, extracting the game's data and, if chosen,
   downloading the amiibo. **Stop** keeps what is done; the next Build continues from there.

The result is a folder named **`PPSA99198`**, plus `longshot-ps5-work` (the build's own files, about 3 GB). Keep the
second one to make later builds short.

**Without the window:** add `--cli` after the program's name, for example:

```sh
PS5LongshotPlusBuilder-cli.cmd --game game.nup --out D:\PS5 --model base   # Windows
./PS5LongshotPlusBuilder-*.AppImage --cli --game game.nup --out ~/PS5 --model pro
```

Other options: `--amiibo`, `--data-folder`, `--no-known-skips`, `--memory <GB>`, `--jobs <n>`, `--work <folder>`.
`--cli --check` checks the builder's own parts without a game.

---

## Put it on the console

1. Copy the whole `PPSA99198` folder to `/data/homebrew/`, so you end up with `/data/homebrew/PPSA99198/eboot.bin`.
   Use the builder's **Send to PS5** (type the console's address) or any FTP program.
2. The long part is `Data/`: 53 packs, about 24.4 GiB. With another FTP program, copy **`Data.idx` last**. A pack
   copied only in part is named in the log (`[ps5] game data: ...`).
3. Start **Longshot** from the home screen or your homebrew launcher.

The first visit to each place stutters while its shaders are made. They are kept, and later visits are smooth.

---

## Console profiles

The folder is built for one console model. Its switches go into `longshot_env.txt`. A folder built for the base
console also runs on a Pro, in the base console's mode.

| | PS5 / PS5 Slim (`base`) | PS5 Pro (`pro`) |
|---|---|---|
| Kernel profile (`attribute3`) | `0x140040` | `0x8540040` (high CPU frequency) |
| Texture cap in Auto mode (`RX_VK_TEX_MAX_DIM`) | 256 texels | 1024 texels |
| Renderer budget (`HOS_PS5_RENDER_MB`) | 1280 MiB | 3584 MiB |
| Free memory kept for the game (`HOS_PS5_TEX_RESERVE_MB`) | 2048 MiB | 1600 MiB |
| Memory floor (`HOS_PS5_MEM_FLOOR_MB`) | 256 MiB | default |
| Unused textures kept for (`RX_VK_EVICT_MIN_UNUSED`) | 10 presents | 60 presents |
| Default output (menu's Auto) | 1280x720 | 1920x1080 |

In **Graphics → GPU and memory → Texture scale**, the default is **Original (100%)**. After a restart, filtered 2D ASTC materials can use 25% to 200% of their original width and height in 25-point steps. Above 100% the upload uses bilinear interpolation. Auto uses the console profile. Exact texel access, GPU render targets and memory limits take precedence.

Both profiles also turn on the scratch arena, zone texture eviction, the Direct Memory pool and heap give-back. The
exact list is `MODELS` in [ps5/builder/pipeline.py](ps5/builder/pipeline.py). A line you add to `longshot_env.txt`
on the console stays until you copy a new folder over it.

---

## In-game menu and controls

**Open the menu:** press the **touch pad click and Options together** (the Switch's − and +).
**Move in it:** L1/R1 change tab, the D-pad picks a row and changes it, Circle confirms, Cross goes back or closes.

Tabs: **Graphics**, **Audio**, **Gameplay**, **Controls**, **Amiibo**, **Debug** and **Mods**.

| Row | On the console |
|---|---|
| Output resolution (Graphics) | Picks the display mode at the next start. 1280x720 is the safest on a base console |
| Upscaler (Graphics) | AMD FSR 3.1, or FSR 4 when its files are present ([below](#optional-amd-fsr-4-lite)) |
| Frame generation (Graphics) | On from the start, at 2x |
| Microphone (Audio) | The DualSense's microphone, with a level meter |
| Show clock, memory graph (Gameplay) | Optional overlays |
| Game language (Gameplay) | *Follow the console* or a fixed language; applies after a restart |
| GPU freeze shader, Shader probe (Debug) | On/Off: skip a shader new to the run that froze the GPU, saved at the freeze |

Settings are saved in `longshot_options.ini`; delete it to go back to the defaults. DLSS, XeSS, Reflex, Anti-Lag,
V-Sync, keyboard/mouse rows and Discord do not apply on the console.

**Controls** (the DualSense of the user who started the title; the Controls tab can remap them):

| Switch | DualSense |
|---|---|
| A / B / X / Y | Circle / Cross / Triangle / Square |
| L, R / ZL, ZR | L1, R1 / L2, R2 |
| − / + | Touch pad click / Options |
| Sticks, stick clicks, D-pad | The same |

Rumble works. Motion controls and the touch pad's surface are not read.

---

## Mods

Copy RomFS mods to `/data/homebrew/PPSA99198/mods/`, as a folder (`mods/<name>/romfs/...`) or a `.zip` (containing
`romfs/...` or `<name>/romfs/...`). In the menu's **Mods** tab, reorder them or turn each one on or off (saved in
`mods.json`); restart the game to apply.

- Folder and `.zip` mods start enabled unless their name starts with `-` or `_`.
- When two mods have the same file, the one lower in the **Mods** tab wins (with no `mods.json`, alphabetical by name:
  `01-...`, `02-...`).
- Only RomFS mods load at runtime. ExeFS patches (`.pchtxt`, `.ips`) are applied ahead of time at build time.
- Mod resource size tables and grown files are merged automatically into `modcache/rsizetable.zs`.
- Active ZIPs are extracted to `modcache/zips/`; `modcache/` can be deleted with the game closed.

Full rules, limits and the file contract: [docs/dev/reference/mods.md](docs/dev/reference/mods.md).

---

## Amiibo

Tick **Download amiibo** in the builder (`--amiibo`), then choose a figure in the **Amiibo** tab. The names and
pictures come from AmiiboAPI, are downloaded on your PC into your title folder, and are never shared. No keys or dumps
are needed. Details: [docs/amiibo.md](docs/amiibo.md).

---

## Optional: AMD FSR 4 (Lite)

The title uses AMD FSR 3.1 by default. For FSR 4 (Lite, INT8) on the PS5's RDNA 2 GPU:

1. Download a release of [Mob1K7105/beamng-fsr4-linux](https://github.com/Mob1K7105/beamng-fsr4-linux/releases)
   and unpack it.
2. Copy its `lite/` folder to `/data/homebrew/PPSA99198/fsr4/lite/`.
3. Start the game: the files are found at start and FSR 4 becomes available.

More: [docs/PS5_FSR4.md](docs/PS5_FSR4.md).

---

## Files on the console

```text
/data/homebrew/PPSA99198/
├── eboot.bin, image.bin        the title, made from your game
├── sce_sys/, sce_module/       the title's metadata and system modules
├── Data/, Data.idx             the game's data: 53 packs and their index (copy Data.idx last)
├── longshot_env.txt            the console profile's switches
├── longshot_options.ini        your menu settings
├── mods.json                   your mod order and switches
├── language.txt                the menu's Game language
├── user/                       YOUR SAVES: back them up
├── mods/, modcache/            your mods, extracted ZIPs and merged size table
├── amiibo/                     the amiibo catalogue, if downloaded
├── fsr4/lite/                  optional FSR 4 files
├── cache/, radv-shader-cache/  shaders made as you play (safe to delete)
└── logs/, bug-reports/         logs, memory reports and crash/freeze reports
```

---

## Updating and saves

1. Back up `user/`, `longshot_options.ini` and `mods.json` from the console over FTP.
2. Build again with the new builder (into the same folder, so `longshot-ps5-work` makes it shorter).
3. Copy the new `PPSA99198` over the one on the console. Saves and settings are kept.

After an update that changes the renderer, deleting `cache/` and `radv-shader-cache/` avoids stale shaders.

---

## Known issues

- **Monster Coliseum**: a compute shader (`53fcaee4dc45c6ee`) can hang the GPU. The builder leaves known hanging
  shaders out by default (what they draw is missing). With **Debug → GPU freeze shader** on (the default), a shader
  the GPU stops on is left out from then on and added to the list in `longshot_options.ini` at the freeze, so the next
  start goes past it. Only a shader new to that run (first drawn in the last 600 frames) is left out: one that ran long
  before without a freeze may be one the whole picture needs, and leaving it out turns the screen black.
- **Base PS5 memory**: after long sessions with many area changes the title may close on purpose when free memory runs
  low, to protect your save. Start it again from the home screen. Saving before changing areas and using 1280x720
  helps.
- **Played areas** include Kokiri Forest, Hyrule Field, Lon Lon Ranch, Kakariko, Zora's Domain, Gerudo Valley and the
  Forest Temple. Other areas are less tested.
- Shaders stutter the first time each place is visited.

---

## Troubleshooting

- **The build stops while translating or compiling, with no clear error:** it ran out of memory. Close other
  programs, lower **Memory to use** (2 GB at the least) and build again; it continues where it stopped.
- **"the game file gave no program":** not the supported game version, or not a `.nup`.
- **Send to PS5 fails:** the console must be on, with its FTP server on port 2121 or 1337, at that address.
- **Longshot is not on the home screen:** the folder must be exactly `/data/homebrew/PPSA99198` with `eboot.bin`
  directly inside.
- **A crash or freeze:** look in `bug-reports/` and `logs/` on the console, and include them (never game files) in a
  report.

---

## For developers

- Development guide: [docs/dev/README.md](docs/dev/README.md). PS5 port: [docs/PS5.md](docs/PS5.md) and
  [ps5/README.md](ps5/README.md).
- The kit (everything of the title that is not the game) is built by `ps5/builder/build_kit.sh`; the packages by
  `ps5/builder/package.py`. The **Builder release** workflow builds and attaches them when a release is published.
- Tests run without the game: `python -I -B tests/run_all.py`.
- Branches follow git flow: features into `develop`, releases into `LongShot-Plus-Stable`, tagged `vX.Y.Z-plus`.
- Contributing: [CONTRIBUTING.md](CONTRIBUTING.md). Releases: [RELEASING.md](RELEASING.md).

---

## License and credits

Free software under the [GNU General Public License, version 3 or later](LICENSE). Longshot is a modified version of
NotRexed's [Hookshot](https://github.com/NotRexed/Hookshot) under the same license, and includes code from Eden and
suyu. Third-party parts under other GPL-compatible licenses (Sirit, the Vulkan Memory Allocator, SDL, Opus,
Dear ImGui, zstd, zlib, OffsetAllocator, the Libertinus fonts, zbic and the a64-kit tools) keep their notices in their
folders.

- **MagicBeanDev and the Longshot contributors**: [Longshot](https://git.magicbean.dev/MagicBeanDev/Longshot), the
  recompilation and the Vulkan renderer.
- **NotRexed and the Hookshot contributors**: Hookshot and the a64-kit tools.
- **HeydeMoura**: the PS5 port (`PS5_Vulkan`, RADV on the PS5) and the cross-platform builder.
- **groovy2312**: PS5 Longshot Plus, which this repository is forked from.
- **[renan-marcel](https://github.com/renan-marcel)**: maintainer of this fork: `.zip` mods and the Mods tab, the DualSense
  microphone, virtual amiibo, PS5 memory management and the v0.3.40-plus release.
- **Eden** and **Eglantine** (shader recompiler), **suyu** (graphics decoders, AArch64 translator), **Mesa** (RADV,
  NAK), **[EvilBoyce](https://github.com/evilmfkr/Hookshot)**, **[Lichii](https://github.com/zortos293/Lichii)**,
  **[nxnative](https://github.com/seedds/nxnative)**, **[llvm-mingw](https://github.com/mstorsjo/llvm-mingw)**,
  **[zbic](https://github.com/kinnay/zbic)**, **[AmiiboAPI](https://www.amiiboapi.com)**, and everyone who tested on
  PS5, PS5 Slim and PS5 Pro.
- AMD FSR 3.1 and FSR 4 are AMD's technology; AMD, Radeon and FidelityFX are trademarks of Advanced Micro Devices, Inc.

Longshot is an unofficial fan project, not affiliated with or endorsed by Nintendo or Sony. The Legend of Zelda and
Ocarina of Time are trademarks of Nintendo. PlayStation and PS5 are trademarks of Sony Interactive Entertainment.
