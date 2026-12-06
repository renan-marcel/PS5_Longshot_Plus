"""Game-free checks for the PS5 Texture scale and Memory margin options."""
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def need(cond, what):
    if not cond:
        raise SystemExit("FAIL: " + what)


def main():
    menu = (ROOT / "gpu/vk/vk_menu.cpp").read_text(encoding="utf-8")
    need('{TAB_GRAPHICS, "Texture scale", &opts.ps5_texture_scale, 0, 200, 25, tx_ps5_texture_scale,' in menu, "the Texture scale row")
    need('{TAB_GRAPHICS, "Memory margin", &opts.ps5_memory, 0, 2, 1, tx_ps5_memory,' in menu, "the Memory margin row")
    for name, restart in (("Texture scale", "true"), ("Memory margin", "false")):
        row = menu[menu.index('{TAB_GRAPHICS, "%s"' % name):]
        row = row[:row.index("},") + 2]
        need(row.endswith("nullptr, %s, true}," % restart), "%s: restart policy, off the preset" % name)
    shown = menu[menu.index("bool row_shown(int i) {"):]
    shown = shown[:shown.index("\n}\n")]
    need("#ifdef __PROSPERO__" in shown and "v != &opts.ps5_texture_scale && v != &opts.ps5_memory;" in shown, "PS5 only")
    header = (ROOT / "gpu/vk/vk_menu.h").read_text(encoding="utf-8")
    need("int ps5_texture_scale = 100;" in header and "int ps5_memory = 0;" in header, "Original and Standard by default")
    tex = (ROOT / "gpu/vk/vk_texture.cpp").read_text(encoding="utf-8")
    need('mine |= key == "texture_size";' in menu, "retire the old index when the new settings are saved")
    need("active_texture_scale = opts.ps5_texture_scale;" in menu and
         "return active_texture_scale;" in menu, "use the value captured at startup")
    need("opts.ps5_memory == 2 && ps5_is_pro() ? performance : 0;" in tex, "Performance on a Pro only")
    need("return menu_ps5_texture_scale() == 0 ? v : 0;" in tex, "the size by free memory only on Auto")
    need("max_dim_low = menu_ps5_texture_scale() == 0" in tex, "a texture's making takes the row")
    need("ps5_memory_delta(400ll << 20, -(150ll << 20))" in tex and "r > (512ll << 20)" in tex, "the reserve: +400 / -300, >= 512 MB")
    need("line.reserve = ps5_tex_reserve();" in tex, "the size by free memory follows the reserve at once")
    vma = (ROOT / "gpu/vk/vk_vma.cpp").read_text(encoding="utf-8")
    need("ps5_memory_delta(-(256ll << 20), 256ll << 20)" in vma and "ps5_memory_delta(256ll << 20, -(256ll << 20))" in vma,
         "the renderer's cap and reserve follow the row")
    print("PASS: the PS5's Texture scale and Memory margin rows")


if __name__ == "__main__":
    main()
