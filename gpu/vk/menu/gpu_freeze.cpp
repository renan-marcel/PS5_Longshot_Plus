// The Debug tab's GPU freeze shader and Shader probe controls. The earlier run's freeze hint comes from vk_menu.cpp.
#include "menu_module.h"

namespace mkwvk {

MENU_MODULE(gpu_freeze) {
    menu::tab("debug")
        .row({.key = "gpu_freeze_shader",
              .label = "GPU freeze shader",
              .help = "On the PS5 (on by default): a shader the GPU stops on (no frame for 2 s, logs/crash_trace.txt) is left out "
                      "from then on and saved in longshot_options.ini at once, so from the next start the game goes on "
                      "past the place it froze; what that shader draws or computes is then missing there. Only a shader new to that "
                      "run (first drawn in the last 600 frames): one drawn for long before may be one the whole picture needs. Off, "
                      "no newly frozen shaders are added to the list.",
              .kind = menu::Kind::Toggle,
              .value = &opts.gpu_freeze_skip,
              .lo = 0, .hi = 1,
              .preset_exempt = true,
              .hint = MENU_HOOK([](int, int variant) { return menu_freeze_hint(variant); })},
             menu::after("save_pipeline_list").order(110))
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
