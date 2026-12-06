// (longshot) The Gameplay tab's two overlays beside the FPS counter: Memory Graphy, the game's used and free memory under the
// counter (vk_fps.cpp samples it, vk_menu.cpp draw_fps draws it), and Show clock, the system time at the top right
// (vk_menu.cpp draw_clock).
#include "menu_module.h"

#include <string>

namespace mkwvk {

namespace {
const char* tx_show_clock(int v) {
    static const char* const names[] = {"Off", "12h", "24h"};
    return names[std::clamp(v, 0, 2)];
}
} // namespace

MENU_MODULE(overlay_extras) {
    menu::tab("gameplay")
        .row({.key = "memory_graphy",
              .label = "Memory Graphy",
              .help = "Shows the game's used and free memory under the FPS counter, with the last minute's minimum and maximum "
                      "used memory.",
              .kind = menu::Kind::Toggle,
              .value = &opts.show_memory_graph,
              .lo = 0, .hi = 1,
              .preset_exempt = true},
             menu::before("bug_report").order(105))
        .row({.key = "show_clock",
              .label = "Show clock",
              .help = "Show the current system time in the top-right corner of the HUD and the internal menu bar.",
              .value = &opts.show_clock,
              .lo = 0, .hi = 2,
              .preset_exempt = true,
              .text = [](int v) { return std::string(tx_show_clock(v)); }},
             menu::before("bug_report").order(125));
}

} // namespace mkwvk
