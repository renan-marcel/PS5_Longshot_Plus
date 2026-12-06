"""Game-free: the PS5's Texture size and Memory margin rows (Graphics tab, the module gpu/vk/menu/ps5_memory.cpp), read
from the sources.

- both rows are on the Graphics tab, shown on the PS5 only, off the Quality preset, saved as texture_size= and
  memory_margin= (their names), not restart rows;
- Texture size: Auto keeps RX_VK_TEX_MAX_DIM and the size by free memory, 512 and 1024 fix the limit and turn the size by
  free memory off (vk_texture.cpp ps5_row_low, ps5_tex_roomy_dim);
- Memory margin: Safe keeps 400 MB more for the game and gives the renderer 256 MB less, Performance the other way
  (300 MB less kept, 512 MB more for the renderer); read at each call, so it applies at once; the reserve never under 512 MB.

    python -I -B tests/test_ps5_memory_rows.py
"""
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def need(cond, what):
    if not cond:
        raise SystemExit("FAIL: " + what)


def main():
    module = (ROOT / "gpu/vk/menu/ps5_memory.cpp").read_text(encoding="utf-8")
    need('menu::tab("graphics")' in module, "the rows are not on the Graphics tab")
    for key, name, value in (("texture_size", "Texture size", "ps5_textures"), ("memory_margin", "Memory margin", "ps5_memory")):
        at = module.index('.key = "%s"' % key)
        end = module.find(".key = ", at + 1)
        row = module[at:end if end > 0 else len(module)]
        need('.label = "%s"' % name in row and ".value = &opts.%s," % value in row and ".lo = 0, .hi = 2," in row,
             "the %s row" % name)
        need(".preset_exempt = true" in row and ".restart" not in row, "%s: not a restart row, off the preset" % name)
        need(".shown = on_ps5" in row, "%s: PS5 only" % name)
    shown = module[module.index("bool on_ps5() {"):]
    shown = shown[:shown.index("\n}\n")]
    need("#ifdef __PROSPERO__" in shown and "return true;" in shown and "return false;" in shown, "PS5 only")
    header = (ROOT / "gpu/vk/vk_menu.h").read_text(encoding="utf-8")
    need("int ps5_textures = 0;" in header and "int ps5_memory = 0;" in header, "Auto and Standard by default")
    tex = (ROOT / "gpu/vk/vk_texture.cpp").read_text(encoding="utf-8")
    need("opts.ps5_textures == 2 && ps5_is_pro() ? std::max(low, 1024u) : low;" in tex, "1024 on a Pro only")
    need("opts.ps5_memory == 2 && ps5_is_pro() ? performance : 0;" in tex, "Performance on a Pro only")
    need("return opts.ps5_textures ? 0 : v;" in tex, "the size by free memory only on Auto")
    need("ps5_row_low(dim_env ?" in tex, "a texture's making takes the row")
    need("ps5_memory_delta(400ll << 20, -(150ll << 20))" in tex and "r > (512ll << 20)" in tex, "the reserve: +400 / -300, >= 512 MB")
    need("line.reserve = ps5_tex_reserve();" in tex, "the size by free memory follows the reserve at once")
    vma = (ROOT / "gpu/vk/vk_vma.cpp").read_text(encoding="utf-8")
    need("ps5_memory_delta(-(256ll << 20), 256ll << 20)" in vma and "ps5_memory_delta(256ll << 20, -(256ll << 20))" in vma,
         "the renderer's cap and reserve follow the row")
    print("PASS: the PS5's Texture size and Memory margin rows")


if __name__ == "__main__":
    main()
