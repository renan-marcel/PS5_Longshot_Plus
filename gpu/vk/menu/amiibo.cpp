// (longshot) The Insert menu's Amiibo tab: the host's virtual amiibo reader (host/amiibo_core.c) and the figures the builder
// downloads (amiibo_catalogue.h). The rows are described here; the catalogue, what the rows say told to the host (amiibo_tick)
// and the figure card beside them are the menu's own (vk_menu.cpp), as they draw and ask the host. The Figure row is saved by
// its figure's ID (amiibo_figure_id=, written by vk_menu.cpp), not by its place in a list that moves with the catalogue. The
// parts that ask the renderer are fenced from a layout-only build (MENU_LAYOUT_ONLY, MENU_HOOK).
#include "menu_module.h"

#include <string>

namespace mkwvk {

MENU_MODULE(amiibo) {
    menu::tab("amiibo")
        .row({.key = "amiibo_emulation",
              .label = "Amiibo emulation",
              .help = "The game finds an amiibo reader and reads the figure chosen below. Off: the game finds no reader, as on a "
                      "Switch without one.",
              .kind = menu::Kind::Toggle,
              .value = &opts.amiibo_on,
              .lo = 0, .hi = 1,
              .preset_exempt = true})
        .row({.key = "series",
              .label = "Series",
              .help = "Which series the Figure row lists: All, or one series. The Legend of Zelda comes first.",
              .value = &opts.amiibo_series,
              .lo = 0, .hi = 0,   // (the catalogue's series: amiibo_rows_sync)
              .preset_exempt = true,
              .text = MENU_HOOK([](int v) { return std::string(menu_amiibo_series_text(v)); })})
        .row({.key = "figure",
              .label = "Figure",
              .help = "The figure the game reads when it asks for an amiibo. Left and Right choose; its picture is beside the list.",
              .value = &opts.amiibo_figure,
              .lo = -1, .hi = -1,   // (the shown series' figures: amiibo_rows_sync)
              .preset_exempt = true,
              .text = MENU_HOOK([](int v) { return std::string(menu_amiibo_figure_text(v)); }),
              .unsaved = true})   // (saved by its figure's ID, amiibo_figure_id=)
        .row({.key = "surprise_me",
              .label = "Surprise me",
              .help = "Picks a figure of the series at random.",
              .kind = menu::Kind::Action,
              .text = [](int) { return std::string("Pick"); },
              .on_activate = MENU_HOOK(menu_amiibo_surprise),
              .verb = "Pick"})
        .row({.key = "random_tag_id",
              .label = "Random tag ID",
              .help = "Each read is a new figure with a tag ID of its own, so the game lets the same figure be used again. Off: "
                      "the figure keeps one ID.",
              .kind = menu::Kind::Toggle,
              .value = &opts.amiibo_random,
              .lo = 0, .hi = 1,
              .preset_exempt = true})
        .row({.key = "touch_when_the_game_asks",
              .label = "Touch when the game asks",
              .help = "The figure is put on the reader as soon as the game looks for one, and taken off when the game stops "
                      "looking.",
              .kind = menu::Kind::Toggle,
              .value = &opts.amiibo_auto,
              .lo = 0, .hi = 1,
              .preset_exempt = true})
        .row({.key = "touch_remove",
              .label = "Touch / Remove",
              .help = "Puts the figure on the reader, or takes it off: for a game that asks you to remove the figure, or with "
                      "Touch when the game asks off.",
              .kind = menu::Kind::Action,
              .choices = {"Touch", "Remove"},   // (its cell's texts)
              .text = MENU_HOOK([](int) { return std::string(menu_amiibo_touch_text()); }),
              .on_activate = MENU_HOOK(menu_amiibo_touch),
              .verb = "Touch"});
}

} // namespace mkwvk
