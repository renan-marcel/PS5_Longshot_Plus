"""Game-free checks for the PS5 Texture scale and Memory margin options."""
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def need(cond, what):
    if not cond:
        raise SystemExit("FAIL: " + what)


def main():
    module = (ROOT / "gpu/vk/menu/ps5_memory.cpp").read_text(encoding="utf-8")
    need('menu::tab("graphics")' in module, "the rows are not on the Graphics tab")
    for key, name, value in (("texture_scale", "Texture scale", "ps5_texture_scale"), ("memory_margin", "Memory margin", "ps5_memory")):
        at = module.index('.key = "%s"' % key)
        end = module.find(".key = ", at + 1)
        row = module[at:end if end > 0 else len(module)]
        limits = ".lo = 0, .hi = 200, .step = 25" if key == "texture_scale" else ".lo = 0, .hi = 2,"
        need('.label = "%s"' % name in row and ".value = &opts.%s," % value in row and limits in row,
             "the %s row" % name)
        need(".preset_exempt = true" in row and (".restart = true" in row) == (key == "texture_scale"), "%s: restart policy, off the preset" % name)
        need(".shown = on_ps5" in row, "%s: PS5 only" % name)
    shown = module[module.index("bool on_ps5() {"):]
    shown = shown[:shown.index("\n}\n")]
    need("#ifdef __PROSPERO__" in shown and "return true;" in shown and "return false;" in shown, "PS5 only")
    header = (ROOT / "gpu/vk/vk_menu.h").read_text(encoding="utf-8")
    need("int ps5_texture_scale = 100;" in header and "int ps5_memory = 0;" in header, "Original and Standard by default")
    menu = (ROOT / "gpu/vk/vk_menu.cpp").read_text(encoding="utf-8")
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
