// (longshot, PS5) The Graphics tab's two rows over the console's one memory, shared between the game, the renderer and its
// textures: Texture scale (the uploaded material dimensions) and Memory margin
// (vk_texture.cpp ps5_memory_delta, vk_vma.cpp: what is kept for the game). The console's only: shown nowhere else.
#include "menu_module.h"
#include "ps5_texture_scale.h"

#include <string>

namespace mkwvk {

namespace {
const char* tx_ps5_texture_scale(int percent) {
    static constexpr const char* labels[] = {"Auto (console profile)", "25%", "50%", "75%", "Original (100%)",
                                              "125%", "150%", "175%", "200%"};
    return labels[ps5_texture_scale::setting(percent) / 25];
}
const char* tx_ps5_memory(int v) { return v == 1 ? "Safe" : v == 2 ? "Performance" : "Standard"; }
bool on_ps5() {
#ifdef __PROSPERO__
    return true;
#else
    return false;
#endif
}
} // namespace

MENU_MODULE(ps5_memory) {
    menu::tab("graphics")
        .section("gpu")
        .row({.key = "texture_scale",
              .label = "Texture scale",
              .help = "Scale filtered 2D ASTC materials at upload. Original keeps the source dimensions. Above 100% uses bilinear "
                      "upscaling. Auto uses the console profile. Exact-access textures and memory limits can override scaling. Applies after restart.",
              .value = &opts.ps5_texture_scale,
              .lo = 0, .hi = 200, .step = 25,
              .restart = true,
              .preset_exempt = true,
              .shown = on_ps5,
              .text = [](int v) { return std::string(tx_ps5_texture_scale(v)); }},
             menu::before("gpu_device"))
        .row({.key = "memory_margin",
              .label = "Memory margin",
              .help = "How the console's memory is shared. Standard: as measured for this console. Safe: more kept for the game "
                      "(400 MB), for a game that closes for want of memory; textures give way sooner. Performance: more for the "
                      "textures and the renderer (150-256 MB), PS5 Pro only (a PS5 or PS5 Slim keeps Standard's). Applies at once.",
              .value = &opts.ps5_memory,
              .lo = 0, .hi = 2,
              .preset_exempt = true,
              .shown = on_ps5,
              .text = [](int v) { return std::string(tx_ps5_memory(v)); }},
             menu::before("gpu_device"));
}

} // namespace mkwvk
