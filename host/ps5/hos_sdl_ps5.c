/* PS5: host/hos_sdl.h on the console instead of SDL. The window is the console's one display (VK_KHR_display, as
   PS5_VulkanTemplate's titles make it: skills/ps5-homebrew/references/vulkan-on-radv.md), the controller is the
   DualSense of the user who started the title (scePad, host/ps5/platform.c), and the sound is the system user's main
   port (sceAudioOut, 48 kHz stereo 16-bit). Everything that reads these (host/posix/display_sdl.c, host/pad_sdl.c,
   win32_posix.c's waveOut) is the Linux build's, unchanged. No keyboard or mouse on the console here; the microphone is
   that DualSense's (host/ps5/ps5_mic.h; HOS_PS5_MIC=0: none).

   HOS_PS5_DISPLAY=<width>x<height>: the display mode (3840x2160, 2560x1440 or 1920x1080; default 1920x1080, the size
   the renderer's default output 2048x1152 is closest to). The 59.94 Hz mode of that size is taken: the game paces to
   60.

   The ocarina hears player 0's DualSense microphone (sceAudioIn): on, as the controller has its own mute button, which
   gives the game silence. HOS_PS5_MIC=0 (in longshot_env.txt): the game is told there is no microphone and nothing calls
   sceAudioIn. */
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ps5platform/microphone.h>

#include "../hos.h"
#include "../hos_sdl.h"
#include "platform.h"
#include "ps5_mic_core.h"

PFN_vkVoidFunction vk_icdGetInstanceProcAddr(VkInstance instance, const char *name);   /* (RADV, linked in) */

int hos_sdl_load(void) { return 3; }   /* (SDL3's numbering for everything below) */
static void mic_start(void);
int hos_sdl_init(uint32_t subsystems) {
    static int pads;
    /* (the microphone's port right after the controllers: early, before the game's memory is taken; not with HOS_PS5_MIC=0) */
    if ((subsystems & HOS_SDL_GAMEPAD) && !pads) pads = 1, pad_open(), mic_start();
    return 1;
}
void hos_sdl_hint(const char *name, const char *value) { (void)name, (void)value; }
static const char *last_error = "not on the console";   /* (or why the microphone was not opened: nn_audio_in.c logs it) */
const char *hos_sdl_error(void) { return last_error; }
void hos_sdl_identity(const char *name, const char *app_id) { (void)name, (void)app_id; }

/* ---- the display ---- */
static int mode_w = 1920, mode_h = 1080, mode_mhz = 59940;
static void mode_wanted(void) {
    static int done;
    if (done) return;
    done = 1;
    const char *e = getenv("HOS_PS5_DISPLAY");
    int w = 0, h = 0;
    if (e && sscanf(e, "%dx%d", &w, &h) == 2 && w > 0 && h > 0) {
        mode_w = w, mode_h = h;
        return;
    }
    /* (none asked for: the menu's Output resolution when it is one of the console's display sizes, so 2560x1440 chosen
       there is shown on a 2560x1440 mode at the next start and not scaled down to 1920x1080; else 1920x1080) */
    const char *hos_options_file(void);
    FILE *f = fopen(hos_options_file(), "r");
    if (!f) return;
    char line[80];
    while (fgets(line, sizeof line, f))
        if (sscanf(line, "output_res=%dx%d", &w, &h) == 2 &&
            ((w == 1920 && h == 1080) || (w == 2560 && h == 1440) || (w == 3840 && h == 2160)))
            mode_w = w, mode_h = h;
    fclose(f);
}
static int window_token;
void *hos_sdl_window(const char *title, int width, int height, int hidden) {
    (void)title, (void)width, (void)height, (void)hidden;   /* (the console's screen is never hidden) */
    mode_wanted();
    return &window_token;
}
int hos_sdl_show_window(void *window) { (void)window; return 1; }
/* (the mouse's cursor over the window, hidden while a controller or the keys are used: the console has none) */
void hos_sdl_cursor(int shown) { (void)shown; }
void hos_sdl_fullscreen(void *window, int on) { (void)window, (void)on; }
void hos_sdl_relative_mouse(void *window, int on) { (void)window, (void)on; }
int hos_sdl_desktop_size(int *width, int *height) {
    mode_wanted();
    *width = mode_w, *height = mode_h;
    return 1;
}
int hos_sdl_refresh_mhz(void *window) { (void)window; return mode_mhz; }
void hos_sdl_pixel_size(void *window, int *width, int *height) { (void)window; *width = mode_w, *height = mode_h; }
void hos_sdl_window_size(void *window, int *width, int *height) { (void)window; *width = mode_w, *height = mode_h; }
/* (one display, the console's own, always the whole screen: nothing to list and no other to move to) */
struct MkwVkMonitor;
int hos_sdl_monitor_list(void *window, struct MkwVkMonitor *out, uint32_t *tokens, int cap) {
    (void)window, (void)out, (void)tokens, (void)cap;
    return 0;
}
uint32_t hos_sdl_window_display(void *window) { (void)window; return UINT32_MAX; }
int hos_sdl_fullscreen_target(void *window, int on, uint32_t token) { (void)window, (void)on, (void)token; return 1; }
int hos_sdl_is_fullscreen(void *window) { (void)window; return 1; }
void hos_sdl_icon(void *window, const char *png) { (void)window, (void)png; }

/* The plane surface of the display mode of the wanted size, 59.94 Hz where the display offers it (the modes come
   largest first, each size's fastest first) */
int hos_sdl_vulkan_surface(void *window, void *instance_p, void *surface_out) {
    (void)window;
    mode_wanted();
    VkInstance instance = (VkInstance)instance_p;
#define GET(name) PFN_##name name = (PFN_##name)vk_icdGetInstanceProcAddr(instance, #name)
    GET(vkEnumeratePhysicalDevices);
    GET(vkGetPhysicalDeviceDisplayPropertiesKHR);
    GET(vkGetDisplayModePropertiesKHR);
    GET(vkCreateDisplayPlaneSurfaceKHR);
#undef GET
    if (!vkEnumeratePhysicalDevices || !vkGetPhysicalDeviceDisplayPropertiesKHR || !vkGetDisplayModePropertiesKHR ||
        !vkCreateDisplayPlaneSurfaceKHR) {
        hos_log("ps5: the instance has no VK_KHR_display");
        return 0;
    }
    uint32_t n = 1;
    VkPhysicalDevice gpu = VK_NULL_HANDLE;
    if (vkEnumeratePhysicalDevices(instance, &n, &gpu) < 0 || !n) return 0;
    VkDisplayPropertiesKHR display;
    n = 1;
    if (vkGetPhysicalDeviceDisplayPropertiesKHR(gpu, &n, &display) < 0 || !n) {
        hos_log("ps5: no display");
        return 0;
    }
    VkDisplayModePropertiesKHR modes[16];
    n = 16;
    if (vkGetDisplayModePropertiesKHR(gpu, display.display, &n, modes) < 0 || !n) return 0;
    int pick = -1;
    for (uint32_t i = 0; i < n; i++) {
        const VkDisplayModeParametersKHR *p = &modes[i].parameters;
        hos_log("ps5: display mode %ux%u at %u mHz", p->visibleRegion.width, p->visibleRegion.height, p->refreshRate);
        if ((int)p->visibleRegion.width != mode_w || (int)p->visibleRegion.height != mode_h) continue;
        /* (HOS_PS5_HZ=120: that size's 119.88 Hz mode where the screen has one, for made frames past 60 a second) */
        const int fast = getenv("HOS_PS5_HZ") && atoi(getenv("HOS_PS5_HZ")) > 61;
        const int is_fast = p->refreshRate >= 61000, has_fast = pick >= 0 && modes[pick].parameters.refreshRate >= 61000;
        if (pick < 0 || (fast ? is_fast && !has_fast : !is_fast && has_fast)) pick = (int)i;
    }
    if (pick < 0) {
        hos_log("ps5: no %dx%d mode: the largest instead", mode_w, mode_h);
        pick = 0;
    }
    const VkDisplayModeParametersKHR *p = &modes[pick].parameters;
    mode_w = (int)p->visibleRegion.width, mode_h = (int)p->visibleRegion.height, mode_mhz = (int)p->refreshRate;
    VkDisplaySurfaceCreateInfoKHR ci = {VK_STRUCTURE_TYPE_DISPLAY_SURFACE_CREATE_INFO_KHR};
    ci.displayMode = modes[pick].displayMode;
    ci.planeIndex = 0;
    ci.transform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
    ci.alphaMode = VK_DISPLAY_PLANE_ALPHA_OPAQUE_BIT_KHR;
    ci.globalAlpha = 1.0f;
    ci.imageExtent = p->visibleRegion;
    const VkResult r = vkCreateDisplayPlaneSurfaceKHR(instance, &ci, NULL, (VkSurfaceKHR *)surface_out);
    hos_log("ps5: display %dx%d at %d mHz: surface %d", mode_w, mode_h, mode_mhz, (int)r);
    return r == VK_SUCCESS;
}

/* ---- keyboard, mouse and events: none on the console ---- */
const uint8_t *hos_sdl_keys(int *count) {
    static const uint8_t none[512];
    *count = 512;
    return none;
}
uint32_t hos_sdl_mouse_buttons(void) { return 0; }
int hos_sdl_poll_event(HosSdlEvent *e) { (void)e; return 0; }
int hos_sdl_wait_event(HosSdlEvent *e, int timeout_ms) {
    (void)e;
    if (timeout_ms > 0) {
        struct timespec t = {timeout_ms / 1000, (long)(timeout_ms % 1000) * 1000000L};
        nanosleep(&t, NULL);
    }
    return 0;
}

/* ---- sound: the platform's thread asks for 256 frames at a time; the game's stream is pulled in its own format and
   brought to 48 kHz stereo 16-bit (the first two channels; the game is asked for stereo: hos_sdl_audio_channels) ---- */
static void (*audio_pull)(void *user, uint8_t *out, int len);
static void *audio_user;
static int audio_channels, audio_s16;
static void audio_fill(int16_t *frames, int count, void *user) {
    (void)user;
    static uint8_t buf[256 * 8 * 4];
    const int frame_bytes = audio_channels * (audio_s16 ? 2 : 4);
    if (count > 256) count = 256;
    audio_pull(audio_user, buf, count * frame_bytes);
    for (int i = 0; i < count; i++)
        for (int c = 0; c < 2; c++) {
            const int from = c < audio_channels ? c : 0;
            if (audio_s16) {
                frames[i * 2 + c] = ((const int16_t *)buf)[i * audio_channels + from];
            } else {
                float v = ((const float *)buf)[i * audio_channels + from] * 32767.0f;
                frames[i * 2 + c] = (int16_t)(v > 32767.0f ? 32767 : v < -32768.0f ? -32768 : v);
            }
        }
}
/* (one output, the console's: no device to choose, and its token is the stream's handle) */
static int audio_token;
void *hos_sdl_audio_open(unsigned device, int freq, int channels, int s16, int frames,
                         void (*pull)(void *user, uint8_t *out, int len), void *user) {
    (void)device, (void)frames;   /* (the block's size is the console's audio port's) */
    if (freq != 48000) hos_log("ps5: the game's sound is %d Hz, played as 48000", freq);
    if (channels < 1 || channels > 8) return NULL;
    audio_pull = pull, audio_user = user, audio_channels = channels, audio_s16 = s16;
    return audio_start(audio_fill, NULL) ? &audio_token : NULL;
}
void hos_sdl_audio_close(void *audio) { if (audio) audio_stop(); }
int hos_sdl_audio_alive(void *audio) { return audio != NULL; }
int hos_sdl_audio_channels(void) { return 2; }
/* (upstream v3.1.0's DualSense sound, fine haptics and HID writes, and a pad's transport and product: none through
   this layer on the console, each answer the one that means so) */
/* (the output devices' list: weak references in audio_output_devices.c until upstream v3.1.0, strong since. None to
   choose on the console: no device listed, and a saved one resolves to none, the default) */
int hos_sdl_output_count(void) { return 0; }
int hos_sdl_output_info(int index, char *id, int id_capacity, char *name, int name_capacity) {
    (void)index, (void)id, (void)id_capacity, (void)name, (void)name_capacity;
    return 0;
}
int hos_sdl_output_resolve(const char *id) { (void)id; return -1; }
int hos_sdl_output_channels(int index) { (void)index; return 0; }
int hos_sdl_pad_audio_endpoint(void *pad) { (void)pad; return -1; }
int hos_sdl_pad_headphones(void *pad) { (void)pad; return -1; }
uint16_t hos_sdl_pad_product(void *pad) { (void)pad; return 0; }
int hos_sdl_pad_wireless(void *pad) { (void)pad; return -1; }
/* (a virtual pad is another program's on a PC: the console's pad is the DualSense itself) */
int hos_sdl_pad_virtual(int32_t id, int open_index) { (void)id; (void)open_index; return 0; }
int hos_sdl_pad_rumble_triggers(void *pad, uint16_t left, uint16_t right, uint32_t ms) {
    (void)pad, (void)left, (void)right, (void)ms;
    return 0;
}
const char *hos_sdl_pad_path(void *pad) { (void)pad; return ""; }
int hos_sdl_hid_can(void) { return 0; }
void *hos_sdl_hid_open(const char *path) { (void)path; return NULL; }
int hos_sdl_hid_write(void *hid, const void *data, int size) { (void)hid, (void)data, (void)size; return -1; }
void hos_sdl_hid_close(void *hid) { (void)hid; }

/* ---- the microphone: player 0's DualSense's, through sceAudioIn (host/nn_audio_in.c's streams: the
   ocarina played by voice or humming). host/ps5/ps5_mic.h (GPL-3.0-or-later; from Grapnel, after mihawk-99's PS5_RetroArch)
   does the work; here are the console's calls it is given. The list has one microphone, "DualSense microphone", while
   player 0's controller is there; the default (id 0) is the same one, so the menu's Microphone row works as on a PC.
   On unless HOS_PS5_MIC=0: the controller's own mute button gives the game silence. With HOS_PS5_MIC=0 the game is told
   there is none and nothing calls sceAudioIn: only the module comes in with the title's other system modules
   (ps5/stubs/audio_in_link_stub.c). The switch is read at the first call, from
   hos_sdl_init's controllers (after longshot_env.txt is read) or the game's first microphone. HOS_PS5_MIC_TYPE=0: the
   voice-chat port type tried before the general one ---- */
int sceAudioInInit(void);
int sceAudioInOpen(int32_t user, int32_t type, int32_t index, uint32_t grain, uint32_t rate, uint32_t param);
int sceAudioInInput(int32_t port, void *pcm);
int sceAudioInGetSilentState(int32_t port);
int sceAudioInClose(int32_t port);
int sceUserServiceGetInitialUser(int32_t *user_id);
uint64_t hos_ps5_direct_room(void);   /* (host/ps5/win32_ps5.c) */
#include "ps5_mic.h"
#include "../../gpu/vk/compat/longshot_env.h"   /* (env_on: the switches' one rule) */
static int mic_pad_there;   /* (player 0's controller, as the last hos_sdl_pads_update saw it: the list's thread is another) */
static int32_t mic_user(void) {   /* (player 0's: the user who started the title, whose controller platform.c opened) */
    int32_t user = -1;
    return sceUserServiceGetInitialUser(&user) < 0 ? -1 : user;
}
static int mic_player(void) { return __atomic_load_n(&mic_pad_there, __ATOMIC_RELAXED); }
static int mic_thread(void *(*main)(void *)) {   /* (once for the run) */
    pthread_t t;
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setstacksize(&a, 128 << 10);
    pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    const int r = pthread_create(&t, &a, main, NULL);
    pthread_attr_destroy(&a);
    return r;
}
static int64_t mic_now_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000000LL + t.tv_nsec;
}
static const char *mic_memory(char *buf, size_t cap) {
    snprintf(buf, cap, " (direct memory free: %llu MiB)", (unsigned long long)(hos_ps5_direct_room() >> 20));
    return buf;
}
static const HosPs5MicOps *mic_ops(void) {
    static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    static HosPs5MicOps o;
    static int made;
    pthread_mutex_lock(&mu);
    if (!made) {
        const char *type = getenv("HOS_PS5_MIC_TYPE");
        o = (HosPs5MicOps){sceAudioInInit, sceAudioInOpen, sceAudioInInput, sceAudioInGetSilentState, sceAudioInClose, mic_user,
                           mic_player, mic_thread, mic_now_ns, hos_log, mic_memory, env_on_or("HOS_PS5_MIC", 1),
                           !(type && type[0] == '0')};
        made = 1;
    }
    pthread_mutex_unlock(&mu);
    return &o;
}
static void mic_start(void) {   /* (hos_sdl_init's controllers: the port made early, before the game's memory is taken) */
    static int done;
    if (__atomic_exchange_n(&done, 1, __ATOMIC_ACQ_REL)) return;
    hos_ps5_mic_prepare(mic_ops());
}
int hos_sdl_mic_list(uint32_t *ids, char (*names)[128], int max) { return hos_ps5_mic_list(mic_ops(), ids, names, max); }
void *hos_sdl_mic_open(uint32_t id, int freq, int channels, uint16_t sdl_format) {
    void *const mic = hos_ps5_mic_open(mic_ops(), id, freq, channels, sdl_format);
    if (!mic) last_error = hos_ps5_mic_error();
    return mic;
}
int hos_sdl_mic_available(void *mic) { return hos_ps5_mic_available(mic); }
int hos_sdl_mic_read(void *mic, void *dst, int bytes) { return hos_ps5_mic_read(mic, dst, bytes); }
void hos_sdl_mic_clear(void *mic) { hos_ps5_mic_clear(mic); }
void hos_sdl_mic_close(void *mic) { hos_ps5_mic_close(mic); }
/* (host/ps5/win32_ps5.c, the title closing or starting again: the port closed, the capture thread ended; 300 ms at most,
   nothing when the microphone was never opened) */
void hos_ps5_mic_end(void) { hos_ps5_mic_shutdown(); }

/* ---- the controller: player 0's DualSense, as SDL3 numbers a gamepad's buttons and axes ---- */
static struct pad pad_now;
static int pad_token;
int hos_sdl_pads_list(int32_t *ids, int *opens, int max) {
    if (max < 1 || !(pad_players() & 1)) return 0;
    ids[0] = 1, opens[0] = 0;
    return 1;
}
static int pad_sensors;   /* the motion sensors pad_sdl.c asked on: 1 << HOS_SDL_SENSOR_ACCEL | 1 << HOS_SDL_SENSOR_GYRO */
void *hos_sdl_pad_open(int what) {
    (void)what;
    pad_sensors = 0;   /* (pad_sdl.c asks for the motion sensors afresh after each open) */
    return &pad_token;
}
void hos_sdl_pad_close(void *pad) { (void)pad; }
int hos_sdl_pad_connected(void *pad) { (void)pad; return (pad_players() & 1) != 0; }
void hos_sdl_pads_update(void) {
    pad_poll(&pad_now);
    __atomic_store_n(&mic_pad_there, (pad_players() & 1) != 0, __ATOMIC_RELAXED);   /* (the microphone's list) */
}
int hos_sdl_pad_button(void *pad, int button) {
    (void)pad;
    /* SOUTH EAST WEST NORTH BACK GUIDE START LSTICK RSTICK LSHOULDER RSHOULDER UP DOWN LEFT RIGHT: the touch pad's click
       is Back (the Switch's minus), the PS button stays the system's */
    static const uint32_t map[15] = {PAD_CROSS, PAD_CIRCLE, PAD_SQUARE, PAD_TRIANGLE, PAD_TOUCH_PAD, 0, PAD_OPTIONS,
                                     PAD_L3, PAD_R3, PAD_L1, PAD_R1, PAD_UP, PAD_DOWN, PAD_LEFT, PAD_RIGHT};
    return button >= 0 && button < 15 && map[button] && (pad_now.held & map[button]) != 0;
}
int16_t hos_sdl_pad_axis(void *pad, int axis) {
    (void)pad;
    const float v = axis == 0 ? pad_now.left_x : axis == 1 ? pad_now.left_y : axis == 2 ? pad_now.right_x
                  : axis == 3 ? pad_now.right_y : axis == 4 ? pad_now.l2 : axis == 5 ? pad_now.r2 : 0.0f;
    const float s = v * 32767.0f;   /* (y down-positive, as SDL's) */
    return (int16_t)(s > 32767.0f ? 32767 : s < -32768.0f ? -32768 : s);
}
const char *hos_sdl_pad_name(void *pad) { (void)pad; return "DualSense"; }
int32_t hos_sdl_pad_id(void *pad) { (void)pad; return 1; }
void hos_sdl_pad_rumble(void *pad, uint16_t low, uint16_t high, uint32_t ms) {
    (void)pad, (void)ms;
    pad_vibrate(low / 65535.0f, high / 65535.0f);
}
int hos_sdl_pad_type(void *pad) { (void)pad; return 0; }
int hos_sdl_pad_has_effect(void) { return 0; }
int hos_sdl_pad_effect(void *pad, const void *data, int size) { (void)pad, (void)data, (void)size; return 0; }
/* The DualSense's motion sensors to the motion controls (host/pad_sdl.c, host/hos_motion.h): the game's gyro aiming, as on
   a PC with a DualSense through SDL. platform.c turns them on (pad_motion) and reads them with each sample (acceleration in
   G, angular velocity in rad/s); they are taken here as SDL's axes (+X right, +Y out of the face buttons, +Z toward the
   player) and units (m/s^2, rad/s), as SavageWind's and EdGlantine's PS5 ports take them. The Motion controls row and its
   sensitivity and invert rows apply as on a PC. HOS_PS5_GYRO=0: no sensor reported, as before (a pad lying still).
   The "ps5: pad: motion:" lines (3 s and 20 s after the sensors come on) check the axes: a pad lying face up on a table
   reads about (0, +1, 0) G when they are SDL's. */
static double pad_motion_since;   /* when the sensors came on (now_seconds) */
static int pad_motion_said;       /* the axes' check lines given */
static int gyro_allowed(void) {
    static int allowed = -1;
    if (allowed < 0) {
        const char *e = getenv("HOS_PS5_GYRO");
        allowed = !(e && e[0] == '0');
        if (!allowed) hos_log("ps5: pad: motion sensors not reported (HOS_PS5_GYRO=0)");
    }
    return allowed;
}
static int sensor_type(int type) { return type == HOS_SDL_SENSOR_ACCEL || type == HOS_SDL_SENSOR_GYRO; }
int hos_sdl_pad_has_sensor(void *pad, int type) {
    (void)pad;
    return sensor_type(type) && gyro_allowed() && (pad_players() & 1) != 0;
}
int hos_sdl_pad_sensor_enable(void *pad, int type, int on) {
    (void)pad;
    if (!sensor_type(type) || !gyro_allowed()) return 0;
    const int want = on ? pad_sensors | 1 << type : pad_sensors & ~(1 << type);
    const int was_on = pad_sensors != 0;
    if (!pad_motion(want != 0)) return 0;   /* (one switch for both sensors; pad_motion does nothing twice) */
    if (want && !was_on) pad_motion_since = now_seconds(), pad_motion_said = 0;
    pad_sensors = want;
    return 1;
}
int hos_sdl_pad_sensor(void *pad, int type, float *data, int n) {
    (void)pad;
    if (!data || n < 3 || !sensor_type(type) || !(pad_sensors & 1 << type) || !(pad_players() & 1)) return 0;
    const float *const v = type == HOS_SDL_SENSOR_ACCEL ? pad_now.accel : pad_now.gyro;
    const float scale = type == HOS_SDL_SENSOR_ACCEL ? 9.80665f : 1.0f;   /* (G to SDL's m/s^2; rad/s as SDL has them) */
    for (int i = 0; i < 3; i++) data[i] = v[i] * scale;
    if (type == HOS_SDL_SENSOR_GYRO && pad_motion_said < 2 &&
        now_seconds() - pad_motion_since > (pad_motion_said ? 20.0 : 3.0)) {
        pad_motion_said++;
        hos_log("ps5: pad: motion: accel (%+.3f, %+.3f, %+.3f) G, gyro (%+.4f, %+.4f, %+.4f) rad/s (lying face up on a table "
                "the accel reads about (0, +1, 0) when the axes are SDL's)", pad_now.accel[0], pad_now.accel[1],
                pad_now.accel[2], pad_now.gyro[0], pad_now.gyro[1], pad_now.gyro[2]);
    }
    return 1;
}

/* ---- (longshot) what hos_sdl.h has gained since the port was written: nothing of it is on the console ---- */
int hos_sdl_hint_override(const char *name, const char *value) { (void)name, (void)value; return 0; }
void hos_sdl_mouse_position(float *x, float *y) { if (x) *x = 0; if (y) *y = 0; }
void hos_sdl_text_input(void *window, int on) { (void)window, (void)on; }
char *hos_sdl_clipboard(void) { return NULL; }
void hos_sdl_free(void *p) { (void)p; }
void hos_sdl_pad_log_connection(void *pad, int motion, int steam) { (void)pad, (void)motion, (void)steam; }
int hos_sdl_knows_steam_pads(void) { return 0; }
uint16_t hos_sdl_pad_vendor(void *pad) { (void)pad; return 0x054c; }   /* (Sony: the DualSense) */
uint64_t hos_sdl_pad_steam_handle(void *pad) { (void)pad; return 0; }
