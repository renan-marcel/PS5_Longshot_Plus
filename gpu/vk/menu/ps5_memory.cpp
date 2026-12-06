// (longshot, PS5) The Graphics tab's two rows over the console's one memory, shared between the game, the renderer and its
// textures: Texture size (vk_texture.cpp ps5_tex_tier, how wide the largest textures are kept) and Memory margin
// (vk_texture.cpp ps5_memory_delta, vk_vma.cpp: what is kept for the game). The console's only: shown nowhere else.
#include "menu_module.h"

#include <string>

namespace mkwvk {

namespace {
const char* tx_ps5_textures(int v) { return v == 1 ? "512 (safest)" : v == 2 ? "1024 (sharpest)" : "Auto (by free memory)"; }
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
        .row({.key = "texture_size",
              .label = "Texture size",
              .help = "How wide the game's largest textures are kept. Auto: 1024 while the console has memory to spare, 512 when "
                      "it does not. 512: always, the safest in crowded places such as Castle Town. 1024: always, the sharpest; on a "
                      "PS5 or PS5 Slim it may close the game where memory runs short, so a PS5 or PS5 Slim stays at 512. For "
                      "textures made from now on.",
              .value = &opts.ps5_textures,
              .lo = 0, .hi = 2,
              .preset_exempt = true,
              .shown = on_ps5,
              .text = [](int v) { return std::string(tx_ps5_textures(v)); }},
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
