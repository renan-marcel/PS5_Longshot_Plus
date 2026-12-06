// (longshot) The Debug tab's shaders that hang the GPU (gpu_skip.h): GPU freeze shader, a shader the PS5's watchdog caught the
// GPU stopped on left out from then on; Skipped shaders, the ones left out and Enter to draw them all again; and Shader probe,
// for those working on the game (vk_draw.cpp probe_wanted). What the earlier run's freeze was and the list's text are the
// menu's own (vk_menu.cpp freeze_suspect, gpu_skip.h), fenced from a layout-only build (MENU_LAYOUT_ONLY, MENU_HOOK).
#include "menu_module.h"

#include <string>

namespace mkwvk {

MENU_MODULE(gpu_freeze) {
    menu::tab("debug")
        .row({.key = "gpu_freeze_shader",
              .label = "GPU freeze shader",
              .help = "On the PS5 (on by default): a shader the GPU stops on (no frame for 2 s, logs/crash_trace.txt) is left out "
                      "from then on and added to the list in longshot_options.ini at once, so from the next start the game goes on "
                      "past the place it froze; what that shader draws or computes is then missing there. Only a shader new to that "
                      "run (first drawn in the last 600 frames): one drawn for long before may be one the whole picture needs. Off, "
                      "nothing is left out by a freeze. Skipped shaders lists them and draws them again.",
              .kind = menu::Kind::Toggle,
              .value = &opts.gpu_freeze_skip,
              .lo = 0, .hi = 1,
              .preset_exempt = true,
              .hint = MENU_HOOK([](int, int variant) { return menu_freeze_hint(variant); })},
             menu::after("save_pipeline_list").order(110))
        .row({.key = "skipped_shaders",
              .label = "Skipped shaders",
              .help = "The shaders left out: yours from GPU freeze shader, kept in longshot_options.ini, and those the builder knows "
                      "to hang the GPU (longshot_env.txt, marked build). Enter draws them all again; the builder's are left out "
                      "again at the next start.",
              .kind = menu::Kind::Action,
              .choices = {"None", "Restore 32"},   // (its cell's widest texts)
              .text = MENU_HOOK([](int) { return menu_skipped_text(); }),
              .hint = MENU_HOOK([](int, int variant) { return menu_skipped_hint(variant); }),
              .on_activate = MENU_HOOK(menu_skipped_restore),
              .verb = "Restore"},
             menu::after("save_pipeline_list").order(111))
        .row({.key = "shader_probe",
              .label = "Shader probe",
              .help = "For those working on the game: what the shader the GPU last froze on (and those RX_VK_PROBE_PROG names) is "
                      "given, its grid and constant buffers, written to logs/crash_trace.txt as [PS5-PROBE] lines, and its last "
                      "before a freeze. Off, nothing is watched or written. Changes at once.",
              .kind = menu::Kind::Toggle,
              .value = &opts.shader_probe,
              .lo = 0, .hi = 1,
              .preset_exempt = true},
             menu::after("save_pipeline_list").order(112));
}

} // namespace mkwvk
