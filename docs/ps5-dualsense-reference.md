# DualSense on the PS5: reference

How this port reads the DualSense on the console, and what a project built on the same framework
(PS5_PayloadSDK + PS5_Vulkan + PS5_VulkanTemplate's `platform.c`) needs to copy. Read from the sources at
`v0.3.40-plus`; file and line references are to this repository.

Companion to [ps5-port-catalog.md](ps5-port-catalog.md) (build, link, runtime, menu).

## Contents

1. [Layers](#1-layers)
2. [Console calls](#2-console-calls)
3. [The pad sample (120 bytes)](#3-the-pad-sample-120-bytes)
4. [Button bits](#4-button-bits)
5. [Sticks and triggers](#5-sticks-and-triggers)
6. [Players and users](#6-players-and-users)
7. [The platform API (`platform.h`)](#7-the-platform-api-platformh)
8. [The SDL-shaped bridge (`hos_sdl_ps5.c`)](#8-the-sdl-shaped-bridge-hos_sdl_ps5c)
9. [Game mapping, layouts and saved bindings](#9-game-mapping-layouts-and-saved-bindings)
10. [The settings menu on the pad](#10-the-settings-menu-on-the-pad)
11. [Rumble](#11-rumble)
12. [Light bar](#12-light-bar)
13. [Microphone](#13-microphone)
14. [Not implemented](#14-not-implemented)
15. [Switches and logs](#15-switches-and-logs)
16. [Porting checklist](#16-porting-checklist)

---

## 1. Layers

```
game (nn::hid HLE)                host/nn_hid.c        Switch buttons, sticks, VibrationValue
   ▲          │ rumble
   │ bits     ▼
SDL-style pad layer               host/pad_sdl.c       HOS_PAD_* by position, dead zone, triggers, rumble strength
   ▲          │
   │          ▼
SDL stand-in for the console      host/ps5/hos_sdl_ps5.c   hos_sdl_pad_* → platform.h
   ▲          │
   │          ▼
console glue                      host/ps5/platform.c  scePad*, sceUserService*  (from PS5_VulkanTemplate, MIT)
   ▲          │
   │          ▼
libScePad / libSceUserService     SDK stubs: ps5-payload-sdk target/lib/libScePad.so, libSceUserService.so
```

The point of the design: everything above `hos_sdl_ps5.c` is the PC build's code, unchanged. The console only
supplies an SDL-shaped controller (one gamepad, SDL3's button and axis numbering). A new project that already
talks SDL can do the same; one that does not can call `platform.h` directly (section 7).

## 2. Console calls

No SDK header declares them; `host/ps5/platform.c:25-45` declares them by hand. The linker resolves them from the
payload SDK's stub libraries (`ps5/tools/link.sh` passes `--stub-dir "$sdk/target/lib"`, which holds
`libScePad.so` and `libSceUserService.so`).

```c
int sceUserServiceInitialize(const void *params);                 /* NULL */
int sceUserServiceGetInitialUser(int32_t *user_id);               /* the user who started the title */
struct user_list { int32_t user_id[4]; };                         /* unused entries are -1 */
int sceUserServiceGetLoginUserIdList(struct user_list *list);

int scePadInit(void);
int scePadOpen(int32_t user_id, int32_t port_type, int32_t index, const void *params);  /* (user, 0, 0, NULL) */
int scePadGetHandle(int32_t user_id, int32_t port_type, int32_t index);                 /* a handle already open */
int scePadRead(int32_t handle, void *samples, int32_t capacity);  /* returns the count, < 0 when disconnected */
int scePadClose(int32_t handle);
int scePadSetVibrationMode(int32_t handle, int32_t mode);         /* 2 = compatible two-motor rumble */
int scePadSetVibration(int32_t handle, const void *vibration);    /* uint8_t[2] {large, small} */
int scePadSetLightBar(int32_t handle, const void *color);         /* uint8_t[4] {r, g, b, 0} */
```

Order at start (`pad_open`, `platform.c:229`):

1. `sceUserServiceGetInitialUser(&user)`, then `scePadInit()`. If either fails: no pad service, no input.
2. Player 0 is opened with `scePadOpen(user, 0, 0, NULL)`, with up to **10 tries 100 ms apart** (a title can start
   before the pad service has published the device).
3. If it still fails, `scePadGetHandle(user, 0, 0)` (this process may already hold a handle for that user).
4. `scePadSetVibrationMode(handle, 2)` (its result is logged).
5. `pad_scan()` opens the other signed-in users' pads (one try each).

`hos_sdl_init(HOS_SDL_GAMEPAD)` calls `pad_open()` once (`hos_sdl_ps5.c:28`).

## 3. The pad sample (120 bytes)

The layout PS5_vkQuake and ProsperoLight read (`platform.c:96`):

| Offset | Field | Type | Notes |
|---|---|---|---|
| 0x00 | `buttons` | `uint32_t` | Bits in section 4; bit 31 = `PAD_INTERCEPTED` |
| 0x04 | `left_x`, `left_y` | `uint8_t` | 0..255, 128 at rest, Y down-positive |
| 0x06 | `right_x`, `right_y` | `uint8_t` | Same |
| 0x08 | `l2`, `r2` | `uint8_t` | 0..255 analogue triggers |
| 0x0a | `reserved[66]` | | Not parsed (touch points and motion sensors live in this region; see section 14) |
| 0x4c | `connected` | `int32_t` | Non-zero when the pad is connected |
| 0x50 | `timestamp_us` | `uint64_t` | Microseconds |
| 0x58 | `extension[16]` | | Not parsed |
| 0x68 | `connected_count` | `uint8_t` | Not used |
| 0x69 | `remaining[15]` | | |

The `_Static_assert`s on size (120), `connected` (0x4c) and `timestamp_us` (0x50) should come along with the struct.

`scePadRead(handle, samples, 64)` returns every sample buffered since the last read (up to 64), oldest first.

## 4. Button bits

`platform.h:27`, the console's numbering:

| Bit | Name | Button |
|---|---|---|
| `0x000002` | `PAD_L3` | Left stick click |
| `0x000004` | `PAD_R3` | Right stick click |
| `0x000008` | `PAD_OPTIONS` | Options |
| `0x000010` | `PAD_UP` | D-pad up |
| `0x000020` | `PAD_RIGHT` | D-pad right |
| `0x000040` | `PAD_DOWN` | D-pad down |
| `0x000080` | `PAD_LEFT` | D-pad left |
| `0x000400` | `PAD_L1` | L1 |
| `0x000800` | `PAD_R1` | R1 |
| `0x001000` | `PAD_TRIANGLE` | Triangle |
| `0x002000` | `PAD_CIRCLE` | Circle |
| `0x004000` | `PAD_CROSS` | Cross |
| `0x008000` | `PAD_SQUARE` | Square |
| `0x100000` | `PAD_TOUCH_PAD` | Touch pad click |
| `0x80000000` | `PAD_INTERCEPTED` | Set while the shell has the pad (home screen, a system dialog) |

L2/R2 are not used as bits; the analogue bytes are read instead. The PS button is never given to the title.

**`PAD_INTERCEPTED`:** a sample with this bit is recorded in the raw readings but never becomes `last` (the state the
game sees), so pressing buttons in the home screen does not leak into the game (`platform.c:292`).

## 5. Sticks and triggers

`platform.c:258`, `stick()`:

```c
v = (raw - 128) / 127;               /* -1..1 */
dead = 0.12;                         /* radial per axis, rescaled so the output starts at 0 */
if (|v| < dead) v = 0;
else v = (v ∓ dead) / (1 - dead);
```

- Y stays **down-positive** (SDL's convention). `pad_sdl.c` flips Y for the game (`v[1] = -v[1]`).
- Triggers: `l2 / 255.0`, `r2 / 255.0`.
- `hos_sdl_pad_axis` scales to SDL's `int16` (`v * 32767`, clamped). Axes 0..5 = LX, LY, RX, RY, L2, R2.
- `pad_sdl.c` then applies, as on PC:
  - the menu's **Stick dead zone** (`rx_option(11)`) through `hos_filter_stick` on top of the 0.12 above;
  - an axis counts only after it has been seen at rest once (guards against phantom axes);
  - **Invert camera X/Y** (`rx_option(16/17)`) on the right stick;
  - a trigger becomes the digital ZL/ZR bit above **8000** (about 24 %).

## 6. Players and users

The console pairs each controller with a signed-in user; `scePadOpen` opens a **user's** pad.

- `PAD_PLAYERS = 4`. Player 0 is the user who started the title and stays theirs.
- `pad_poll()` calls `pad_scan()` about **once a second** (`PAD_SCAN_SECONDS = 1.0`): a player whose user signed out is
  closed; a new user's pad takes the first free player.
- `pad_players()` returns a bitmask of connected players.
- **This game uses player 0 only** (`hos_sdl_pads_list` reports one pad while bit 0 is set). Players 1..3 are opened
  and read, but nothing above `platform.c` consumes them. A multiplayer project gets them from `pad_player(n, &pad)`.
- `pad_initial_user_id()` returns player 0's user (or asks `sceUserService` again if the pad service is down). The
  microphone uses the same user (section 13).

## 7. The platform API (`platform.h`)

Copy `host/ps5/platform.c` and `platform.h` (MIT, Mihawk, from
[PS5_VulkanTemplate](https://github.com/mihawk-99/PS5_VulkanTemplate)). The pad part of it:

```c
struct pad {
   uint32_t held;      /* buttons down now (PAD_* bits) */
   uint32_t pressed;   /* went down since the last poll */
   float left_x, left_y, right_x, right_y;   /* -1..1, dead zone removed; y down-positive */
   float l2, r2;                             /* 0..1 */
};

bool     pad_open(void);
int      pad_initial_user_id(void);
void     pad_poll(struct pad *pad);              /* once a frame; *pad = player 0 */
uint32_t pad_players(void);                      /* connected players, a bit each */
bool     pad_player(int player, struct pad *pad);

struct pad_reading { uint32_t buttons; uint8_t left_x, left_y, right_x, right_y, l2, r2;
                     bool connected; uint64_t timestamp_us; };
int  pad_readings(const struct pad_reading **readings);                    /* every sample of the last poll */
int  pad_player_readings(int player, const struct pad_reading **readings);

void pad_vibrate(float large, float small);                                /* 0..1 each; 0,0 stops */
void pad_player_vibrate(int player, float large, float small);
void pad_light_bar(uint8_t r, uint8_t g, uint8_t b);
void pad_player_light_bar(int player, uint8_t r, uint8_t g, uint8_t b);
```

`pad_readings` keeps every sample between two polls, for input that must see a tap shorter than a frame. This port
does not use it (the SDL bridge reads `held`).

Minimal use without SDL:

```c
platform_init("MyTitle");
pad_open();
for (;;) {
    struct pad p;
    pad_poll(&p);
    if (p.pressed & PAD_CROSS) { /* ... */ }
    pad_vibrate(p.l2, p.r2);
    /* render */
}
```

## 8. The SDL-shaped bridge (`hos_sdl_ps5.c`)

`hos_sdl_ps5.c:353-396` implements the `hos_sdl_pad_*` functions that `pad_sdl.c` calls on PC:

| Function | On the console |
|---|---|
| `hos_sdl_pads_list` | One pad (id 1) while player 0 is connected |
| `hos_sdl_pad_open/close` | A token; nothing opened or closed |
| `hos_sdl_pad_connected` | `pad_players() & 1` |
| `hos_sdl_pads_update` | `pad_poll(&pad_now)` |
| `hos_sdl_pad_button` | Table below |
| `hos_sdl_pad_axis` | Section 5 |
| `hos_sdl_pad_name` | `"DualSense"` (the button prompts pick the PS5 face from this name) |
| `hos_sdl_pad_type` | 0 (not a Switch pad, so no HD rumble) |
| `hos_sdl_pad_rumble(low, high, ms)` | `pad_vibrate(low / 65535, high / 65535)`; the duration is ignored |
| `hos_sdl_pad_has_effect/effect` | 0 (no raw effects) |
| `hos_sdl_pad_has_sensor/sensor*` | 0 (no motion: the game sees a pad lying still) |

SDL gamepad button index → console bit (`hos_sdl_ps5.c:370`):

| SDL index | SDL name | DualSense |
|---|---|---|
| 0 | SOUTH | Cross |
| 1 | EAST | Circle |
| 2 | WEST | Square |
| 3 | NORTH | Triangle |
| 4 | BACK | **Touch pad click** |
| 5 | GUIDE | *(none: the PS button is the system's)* |
| 6 | START | Options |
| 7 | LEFT_STICK | L3 |
| 8 | RIGHT_STICK | R3 |
| 9 | LEFT_SHOULDER | L1 |
| 10 | RIGHT_SHOULDER | R1 |
| 11..14 | DPAD_UP, DOWN, LEFT, RIGHT | D-pad |
| 15..20 | MISC1, paddles, TOUCHPAD | *(none: indices ≥ 15 return 0)* |

On PC, SDL's button 20 (`BTN_TOUCHPAD`) becomes `HOS_PAD_TOUCHPAD` (bit 31) and opens the menu like F1. On the
console the touch-pad click is **Back** instead, so `HOS_PAD_TOUCHPAD` never fires there; the menu opens with the
Back + Start chord (section 10).

## 9. Game mapping, layouts and saved bindings

Inputs go **by position** (`gpu/vk/vk_api.h:87`): `HOS_PAD_SOUTH, EAST, WEST, NORTH, BACK, GUIDE, START, LSTICK,
RSTICK, LSHOULDER, RSHOULDER, UP, DOWN, LEFT, RIGHT, LTRIGGER, RTRIGGER, RPADDLE1, LPADDLE1, RPADDLE2, LPADDLE2`.
The game's buttons are `HOS_SW_A, B, X, Y, LS, RS, L, R, ZL, ZR, PLUS, MINUS, LEFT, UP, RIGHT, DOWN`.

Default (`pad_default`, `host/nn_hid.c:524`), Nintendo positions:

| Switch | Position | DualSense |
|---|---|---|
| A | EAST | Circle |
| B | SOUTH | Cross |
| X | NORTH | Triangle |
| Y | WEST | Square |
| LS / RS | LSTICK / RSTICK | L3 / R3 |
| L / R | LSHOULDER / RSHOULDER | L1 / R1 |
| ZL / ZR | LTRIGGER / RTRIGGER | L2 / R2 (past 8000) |
| + | START | Options |
| − | BACK | Touch pad click |
| D-pad | UP/DOWN/LEFT/RIGHT | D-pad |

**Layout preset** (Controls page, `apply_pad_layout`, `vk_menu.cpp:2345`) rebinds only the four face buttons:

| Preset | A | B | X | Y |
|---|---|---|---|---|
| 0 Nintendo (default) | Circle | Cross | Triangle | Square |
| 1 Xbox / PC | Cross | Circle | Square | Triangle |
| 2 Swap Face | Cross | Circle | Triangle | Square |
| 3 Custom | set when a button is bound by hand |

Saved in `longshot_options.ini` as `pad_<name>=<HOS_PAD_* value>` lines (`vk_menu.cpp:2531`, read back by
`nn_hid.c:595`). Keep the numeric values of `HOS_PAD_*` stable when adding inputs, or saved files break.

**Button prompts:** `button_prompts` in the ini (menu row *Button prompts*): 0 Auto, 1 Switch, 2 Xbox, 3 PS4,
4 PS5, 5 Steam Deck, 6 Keyboard. Auto finds the face from the pad's name (`host/prompts.c:119`: a name containing
`dualsense` or `ps5` → PS5 icons), which is why the bridge reports `"DualSense"`.

## 10. The settings menu on the pad

`gpu/vk/vk_menu.cpp:6509` reads `host->pad_raw()` (the merged `HOS_PAD_*` bits):

| Action | Pad | DualSense on the console |
|---|---|---|
| Open / close | GUIDE, or **BACK + START together** (`chord_now`, on the press that completes it) | **Touch pad click + Options** |
| Open / close (PC only) | `HOS_PAD_TOUCHPAD` = F1 | *(does not fire on the console)* |
| Change tab | L1 / R1 | L1 / R1 |
| Pick row / change value | D-pad (repeat after 0.35 s, 12/s, then 30/s after 1.5 s) | D-pad |
| Confirm | The button bound to the game's A (`menu_keys::confirm_back`) | Circle (Nintendo preset) |
| Back / close | The button bound to the game's B | Cross (Nintendo preset) |

While the menu is open the game receives no pad input. Changing the preset changes which button confirms.

## 11. Rumble

Path from the game to the motors:

1. The game sends `nn::hid::VibrationValue {amp_low, freq_low, amp_high, freq_high}` (Switch HD rumble).
2. `rumble_map` (`host/nn_hid.c:1339`) turns it into two motor strengths:
   - each band through `rumble_motor`: `(a + a^0.35) / 2` (from Eden's SDL driver), less at higher frequencies;
   - split by frequency: up to 160 Hz all heavy motor, from 200 Hz all light, a log crossfade in between, with
     constant power (`sqrt` of the shares).
3. `pad_sdl.c` applies **Rumble strength** (menu, 0..150 %, steps of 25; ini `rumble`) and calls
   `hos_sdl_pad_rumble(low, high, ms)` with 16-bit values.
4. `hos_sdl_ps5.c` → `pad_vibrate(low/65535, high/65535)` → `scePadSetVibration(handle, {large*255, small*255})`.

Mode: `scePadSetVibrationMode(handle, 2)` once at open (compatible two-motor rumble, as PS5_vkQuake and ProsperoLight
use). The other mode is the DualSense's haptics; it is not used. `host/hd_rumble.h` (Switch HD rumble packets) is for
Switch controllers on PC; `hos_sdl_pad_type` returns 0 on the console, so it is never used there.

## 12. Light bar

`pad_light_bar(r, g, b)` → `scePadSetLightBar(handle, {r, g, b, 0})`. Present in `platform.c` but **not called** by
this port; the light bar keeps the system's colour. A project can set it after `pad_open()`.

## 13. Microphone

Not scePad, but tied to the same user. `hos_sdl_ps5.c:200-347` uses `ps5platform/microphone.h` from the payload SDK
fork:

- `ps5_microphone_open(&dev, &options)` with `user_id = pad_initial_user_id()`, `sample_rate = 0` (48 kHz preferred,
  16 kHz fallback), `frames_per_read = 256`, `queue_frames = 4096`.
- Reads 512 samples at a time (up to 16 per drain), resampled to the game's rate (`ps5_mic_core.h`), with
  **+6 dB (×2) saturated gain** (the DualSense's AudioIn is quiet).
- `ps5_microphone_get_stats` gives `silent_state` (muted) and `last_error`; muting clears the ring.
- Listed as one device, `"PS5 Input"`. The player picks the DualSense's microphone in **Control Center > Mic**.
- `HOS_MIC_LOG=1` logs open and errors.

## 14. Not implemented

| Feature | State | Where it would go |
|---|---|---|
| Gyroscope / accelerometer | Not read; the game sees a pad lying still | `hos_sdl_pad_has_sensor/sensor` (`hos_sdl_ps5.c:390`); data is in the sample's reserved bytes or `scePadReadState` |
| Touch surface (points) | Not read; only the click | The sample's reserved bytes |
| Adaptive triggers | Not used | Needs the DualSense trigger-effect calls, not declared |
| Haptics (vibration mode other than 2) | Not used | `scePadSetVibrationMode` |
| Light bar | Supported, not called | Section 12 |
| Players 1..3 | Opened and read, not used | `pad_player(n, ...)` |
| PS button | Never given to the title | — |

## 15. Switches and logs

| Name | Where | Effect |
|---|---|---|
| `HOS_PS5_NO_PAD=1` | `longshot_env.txt` | No controller is read (scripted test runs) |
| `HOS_MIC_LOG=1` | `longshot_env.txt` | Microphone log lines |
| `rumble=0..150` | `longshot_options.ini` | Rumble strength in percent |
| `pad_<name>=<n>` | `longshot_options.ini` | Bindings (section 9) |
| `button_prompts=0..6` | `longshot_options.ini` | Prompt icons |

klog lines to look for: `pad: player N opened for user U, rumble mode R`, `pad: scePadOpen failed for user U`,
`pad: player N let go (user U signed out)`, `pad: no user or no pad service`.

## 16. Porting checklist

1. Link against the payload SDK's stubs: `libScePad`, `libSceUserService` (the `--stub-dir` of PS5_Vulkan's
   `ps5-native-tool`).
2. Copy `host/ps5/platform.c` / `platform.h` (MIT; keep the copyright). Keep the `pad_sample` struct and its
   `_Static_assert`s.
3. Call `platform_init()` first, then `pad_open()` once, then `pad_poll()` once a frame.
4. Ignore samples with `PAD_INTERCEPTED` (already done in `pad_poll`).
5. Choose the bridge:
   - **SDL-based project:** copy the controller block of `hos_sdl_ps5.c` (section 8), including the button table and
     `hos_sdl_pad_name` returning `"DualSense"`.
   - **Direct:** read `struct pad` and map `PAD_*` bits yourself.
6. Map by position and store bindings as position numbers that never change.
7. Reserve a menu chord that the game does not need: Back + Start = touch pad + Options. Keep the PS button free.
8. Rumble: set vibration mode 2 at open; send `{large, small}` as 0..255; stop with 0, 0.
9. Microphone (optional): `ps5platform/microphone.h` with the same user id; add gain.
10. Test on the console: open, sign a second user in and out, the home screen while holding buttons, rumble, the
    menu chord.
