"""Game-free: the Debug tab's GPU freeze shader (gpu/vk/gpu_skip.h, gpu/vk/vk_menu.cpp) and the shader probe
(gpu/vk/vk_draw.cpp probe_dispatch, gpu/vk/zone_boost.h, host/ps5/win32_ps5.c).

- gpu_skip.h compiled and run: the skipped list (add, contains, full, clear), its ini text both ways (malformed keys passed
  over), and the program of the last GPU freeze read from a crash trace: a real one from a PS5 that froze twice on the compute
  program 53fcaee4dc45c6ee in a cutscene (its last freeze, the restarts after it), one with no freeze, one whose freeze is its
  last line, one with an earlier run's freeze and restarts after it.
- the builder's list (RX_VK_GPU_SKIP, from ps5/builder/known_gpu_hangs.txt): left out from the start, never in the ini
  text, marked (build) in the row's line, drawn again by the row's Enter for the run; every key matches all 64 bits only:
  a key without bit 63 (a crash trace's from before it was kept) does not leave out the program with bit 63 set.
- bit 63 of Program::key survives draw(), dispatch(), ps5_write_crash_trace() and last_freeze() without being cleared
  for is_compute.
- the GPU freeze shader row's auto-skip (skip_freeze): the program a freeze stopped on added once, not one left out
  already (the player's or the builder's, a legacy 63-bit key among them), not none; and only a program new to the run
  (note_drawn, new_to_run: first drawn at most kNewFrames before the freeze, not one drawn long before, not one not known).
- zone_boost.h's probe line: written and taken back whole.
- The sources: draws and dispatches of a skipped program left out before they are recorded, the probe after every other
  check that leaves a dispatch out, the two Debug rows and their ini line, the GPU freeze shader row an On/Off flag (on by
  default) that never leaves out an earlier run's last freeze by itself (at a start or turned on: a PS5 whose last freeze
  named a program every frame draws went black at every start), the first draw of each program noted, the watchdog
  handing the program it stopped on to the renderer (rx_vk_gpu_freeze_caught, only with the row on and the program new
  to the run, saved at once) and writing the probe's last line when the GPU stops presenting.

    python -I -B tests/test_gpu_skip.py [--cxx g++]
"""
import argparse
import re
import os
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from srccut import between, block

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]

TRACE = """\
[PS5-TRACE] BOOT_WATCHDOG_ACTIVE | present=0 | free_mem=0 MiB | zone_boost=0 | last_gfx=0000000000000000 (s0=0000000000000000, s1=0000000000000000) | last_cs=0000000000000000 | is_compute=0 | prog_key=0000000000000000
[PS5-TRACE] GPU_FREEZE_2S | present=4761 | free_mem=2030 MiB | zone_boost=1 | last_gfx=23677364611b9855 (s0=862d6c746cfc0f91, s1=4e91c712aa06361c) | last_cs=6214a97bec4cc0bf | is_compute=0 | prog_key=23677364611b9855
[PS5-TRACE] BOOT_WATCHDOG_ACTIVE | present=0 | free_mem=0 MiB | zone_boost=0 | last_gfx=0000000000000000 (s0=0000000000000000, s1=0000000000000000) | last_cs=0000000000000000 | is_compute=0 | prog_key=0000000000000000
[PS5-TRACE] GPU_FREEZE_2S | present=79976 | free_mem=1887 MiB | zone_boost=1 | last_gfx=37914ae65792d0c8 (s0=f2f1fee734612e86, s1=8a0f095aef5b62f2) | last_cs=53fcaee4dc45c6ee | is_compute=1 | prog_key=53fcaee4dc45c6ee
[PS5-TRACE] BOOT_WATCHDOG_ACTIVE | present=0 | free_mem=0 MiB | zone_boost=0 | last_gfx=0000000000000000 (s0=0000000000000000, s1=0000000000000000) | last_cs=0000000000000000 | is_compute=0 | prog_key=0000000000000000
[PS5-TRACE] GPU_FREEZE_2S | present=6674 | free_mem=2594 MiB | zone_boost=1 | last_gfx=37914ae65792d0c8 (s0=f2f1fee734612e86, s1=8a0f095aef5b62f2) | last_cs=53fcaee4dc45c6ee | is_compute=1 | prog_key=53fcaee4dc45c6ee
[PS5-TRACE] BOOT_WATCHDOG_ACTIVE | present=0 | free_mem=0 MiB | zone_boost=0 | last_gfx=0000000000000000 (s0=0000000000000000, s1=0000000000000000) | last_cs=0000000000000000 | is_compute=0 | prog_key=0000000000000000
"""
BOOT = TRACE.splitlines()[0]

PROGRAM = r'''
#include "zone_boost.h"
#include "gpu_skip.h"
#include <cassert>
#include <cstdio>
#include <fcntl.h>
#include <string>

static std::string text_of(const char* path) {
    std::string t;
    if (FILE* f = fopen(path, "rb")) {
        char b[4096];
        for (size_t n; (n = fread(b, 1, sizeof b, f)) > 0;) t.append(b, n);
        fclose(f);
    }
    return t;
}

struct FakeProgram { uint64_t key; mutable std::atomic<bool> seen_noted{false}; };
#define logf(...) ((void)0)

static void fake_draw(const FakeProgram* cp) {
    const int64_t presents_now = __atomic_load_n(&g_last_present_seen, __ATOMIC_RELAXED);
@DRAW_RECORD@
}

static void fake_dispatch(const FakeProgram* cp) {
@DISP_RECORD@
}

#undef logf

static const char* const trace_paths[2] = {"fake0", "fake1"};
static std::string captured_trace;
#ifndef O_SYNC
#define O_SYNC 0
#endif
static int fake_open(const char*, int, int) { return 42; }
static ssize_t fake_write(int, const void* buf, size_t n) {
    captured_trace.append(static_cast<const char*>(buf), n);
    return static_cast<ssize_t>(n);
}
static int fake_close(int) { return 0; }
#define open fake_open
#define write fake_write
#define close fake_close
#define hos_ps5_klog_now(...) ((void)0)
@WRITE_CRASH_TRACE@
#undef open
#undef write
#undef close
#undef hos_ps5_klog_now

int main(int argc, char** argv) {
    // the builder's list, from the environment (the check runs with RX_VK_GPU_SKIP set: main's caller)
    assert(gpu_skip::from_build().size() == 2);   // (a short key and a repeat passed over)
    assert(gpu_skip::contains(0x1111111111111111ull) && gpu_skip::contains(0x2222222222222222ull));
    assert(gpu_skip::from_build_has(0x1111111111111111ull) && gpu_skip::total() == 2);
    // all 64 bits: a key without bit 63 does not leave out the program with it (one every frame may need)
    assert(!gpu_skip::contains(0x9111111111111111ull) && !gpu_skip::from_build_has(0x9111111111111111ull));
    assert(gpu_skip::to_text().empty());   // (not the player's: never written to the ini)
    assert(gpu_skip::describe() == "1111111111111111 (build), 2222222222222222 (build)");
    // the player's list
    assert(!gpu_skip::contains(0x53fcaee4dc45c6eeull));
    assert(gpu_skip::add(0x53fcaee4dc45c6eeull));
    assert(!gpu_skip::add(0x53fcaee4dc45c6eeull));   // (once)
    assert(!gpu_skip::add(0));
    assert(gpu_skip::contains(0x53fcaee4dc45c6eeull) && !gpu_skip::contains(0x53fcaee4dc45c6efull));
    assert(gpu_skip::add(0x0123456789abcdefull));
    assert(gpu_skip::to_text() == "53fcaee4dc45c6ee,0123456789abcdef");
    assert(gpu_skip::total() == 4);
    assert(gpu_skip::describe() ==
           "53fcaee4dc45c6ee, 0123456789abcdef, 1111111111111111 (build), 2222222222222222 (build)");
    assert(gpu_skip::add(0x1111111111111111ull) && gpu_skip::total() == 4);   // (a builder's key the player adds: counted once)
    assert(gpu_skip::describe() == "53fcaee4dc45c6ee, 0123456789abcdef, 1111111111111111, 2222222222222222 (build)");
    gpu_skip::clear();
    assert(gpu_skip::count.load() == 0 && !gpu_skip::contains(0x53fcaee4dc45c6eeull) && gpu_skip::to_text().empty());
    assert(gpu_skip::contains(0x1111111111111111ull) && gpu_skip::total() == 2);   // (the player's list only)
    for (uint64_t k = 1; k <= gpu_skip::kMax; k++) assert(gpu_skip::add(k));
    assert(!gpu_skip::add(1000));   // (full)
    // the ini's text: keys of 16 hex digits; a short one, a long one and words passed over
    gpu_skip::from_text("53FCAEE4DC45C6EE, abc,0123456789abcdef0 junk 23677364611b9855\n");
    assert(gpu_skip::to_text() == "53fcaee4dc45c6ee,23677364611b9855");
    gpu_skip::from_text("");
    assert(gpu_skip::count.load() == 0);
    // a full 64-bit key with bit 63 set matches only itself, not the bit-63-clear key
    assert(gpu_skip::add(0x8ba2f076e4a94acfull));
    assert(gpu_skip::contains(0x8ba2f076e4a94acfull) && !gpu_skip::contains(0x0ba2f076e4a94acfull));
    gpu_skip::clear();
    // bit 63 of Program::key survives draw(), dispatch(), ps5_write_crash_trace() and last_freeze()
    {
        const FakeProgram skipped_gfx{0x1111111111111111ull};
        fake_draw(&skipped_gfx);
        assert(__atomic_load_n(&g_last_gfx_key, __ATOMIC_RELAXED) == 0);   // (left out: RX_VK_GPU_SKIP=1111...)
        const FakeProgram twin_gfx{0x9111111111111111ull};
        fake_draw(&twin_gfx);
        assert(__atomic_load_n(&g_last_gfx_key, __ATOMIC_RELAXED) == 0x9111111111111111ull);   // (bit 63 set: drawn)
        const FakeProgram gfx{0xb7914ae65792d0c8ull};
        fake_draw(&gfx);
        captured_trace.clear();
        ps5_write_crash_trace("GPU_FREEZE_2S", 1969);
        assert(captured_trace.find("last_gfx=b7914ae65792d0c8") != std::string::npos);
        gpu_skip::Freeze lf = gpu_skip::last_freeze(captured_trace);
        assert(lf.found && lf.key == 0xb7914ae65792d0c8ull && !lf.compute);
        const FakeProgram cs{0x8ba2f076e4a94acfull};
        fake_dispatch(&cs);
        captured_trace.clear();
        ps5_write_crash_trace("GPU_FREEZE_2S", 1969);
        assert(captured_trace.find("last_cs=8ba2f076e4a94acf") != std::string::npos);
        lf = gpu_skip::last_freeze(captured_trace);
        assert(lf.found && lf.key == 0x8ba2f076e4a94acfull && lf.compute);
    }
    // the GPU freeze shader row on: the program a freeze stopped on, added once
    assert(!gpu_skip::skip_freeze(0));                        // (no program drawn yet)
    assert(!gpu_skip::skip_freeze(0x1111111111111111ull));    // (the builder's: left out already)
    assert(gpu_skip::skip_freeze(0xb7914ae65792d0c8ull));
    assert(!gpu_skip::skip_freeze(0xb7914ae65792d0c8ull));    // (once)
    assert(gpu_skip::contains(0xb7914ae65792d0c8ull) && gpu_skip::to_text() == "b7914ae65792d0c8");
    gpu_skip::clear();
    // only a program new to the run: first drawn at most kNewFrames before the freeze (the draw and the dispatch above noted
    // theirs, at frame 0)
    assert(gpu_skip::drawn_since(0xb7914ae65792d0c8ull) == 0 && gpu_skip::drawn_since(0x8ba2f076e4a94acfull) == 0);
    assert(gpu_skip::drawn_since(0x4ba2f076e4a94acfull) == -1 && !gpu_skip::new_to_run(0x4ba2f076e4a94acfull, 100));
    gpu_skip::note_drawn(0xc7914ae65792d0c8ull, 40);        // (drawn from the first frames, every frame)
    gpu_skip::note_drawn(0xc7914ae65792d0c8ull, 45000);     // (the first draw's frame stays)
    gpu_skip::note_drawn(0x4ba2f076e4a94acfull, 44900);     // (new in the scene the GPU stopped in)
    assert(gpu_skip::drawn_since(0xc7914ae65792d0c8ull) == 40);
    assert(!gpu_skip::new_to_run(0xc7914ae65792d0c8ull, 45350));
    assert(gpu_skip::new_to_run(0x4ba2f076e4a94acfull, 45350));
    assert(gpu_skip::new_to_run(0x4ba2f076e4a94acfull, 44900 + gpu_skip::kNewFrames));
    assert(!gpu_skip::new_to_run(0x4ba2f076e4a94acfull, 44901 + gpu_skip::kNewFrames));
    gpu_skip::note_drawn(0x0000000000000007ull, 0);         // (frame 0 is a frame, not none)
    assert(gpu_skip::drawn_since(0x0000000000000007ull) == 0);
    // the row's Enter: every one drawn again, the builder's for this run
    gpu_skip::add(0x53fcaee4dc45c6eeull);
    gpu_skip::restore_all();
    assert(!gpu_skip::contains(0x53fcaee4dc45c6eeull) && !gpu_skip::contains(0x1111111111111111ull));
    assert(gpu_skip::total() == 0 && gpu_skip::describe().empty() && gpu_skip::to_text().empty());
    // the last freeze: argv[1] the real trace, [2] none, [3] a freeze as the last line, [4] restarts after the freeze
    gpu_skip::Freeze f = gpu_skip::last_freeze(text_of(argv[1]));
    assert(f.found && f.key == 0x53fcaee4dc45c6eeull && f.compute && f.present == 6674);
    f = gpu_skip::last_freeze(text_of(argv[2]));
    assert(!f.found);
    f = gpu_skip::last_freeze(text_of(argv[3]));
    assert(f.found && f.key == 0x53fcaee4dc45c6eeull && f.compute && f.present == 6674);
    f = gpu_skip::last_freeze(text_of(argv[4]));
    assert(f.found && f.key == 0x23677364611b9855ull && !f.compute && f.present == 4761);
    // the probe's line
    char out[ZONE_PROBE_LINE];
    assert(!zone_probe_take(out, sizeof out));   // (nothing yet)
    zone_probe_publish("dispatch 53fcaee4dc45c6ee present=1 grid=1,1,1 c3@1000/1024: 00000004");
    assert(zone_probe_take(out, sizeof out) && std::string(out) == "dispatch 53fcaee4dc45c6ee present=1 grid=1,1,1 c3@1000/1024: 00000004");
    const std::string longer(ZONE_PROBE_LINE + 100, 'x');
    zone_probe_publish(longer.c_str());
    assert(zone_probe_take(out, sizeof out) && std::string(out).size() == ZONE_PROBE_LINE - 1);   // (cut to the room)
    char small[8];
    assert(zone_probe_take(small, sizeof small) && std::string(small) == "xxxxxxx");
    puts("gpu_skip: the list, its ini text, the last freeze and the probe's line");
    return 0;
}
'''


def need(cond, what):
    if not cond:
        raise SystemExit("FAIL: " + what)


def body(text, head):
    at = text.index(head)
    depth, i = 0, text.index("{", at)
    while True:
        depth += {"{": 1, "}": -1}.get(text[i], 0)
        if depth == 0:
            return text[at:i + 1]
        i += 1


def sources():
    draw = (ROOT / "gpu/vk/vk_draw.cpp").read_text(encoding="utf-8")
    menu = (ROOT / "gpu/vk/vk_menu.cpp").read_text(encoding="utf-8")
    ps5 = (ROOT / "host/ps5/win32_ps5.c").read_text(encoding="utf-8")
    # draws: left out with the other skips, before anything is recorded
    need('if (skip_live(cp->key)) return;   // (EvilOOT, RX_VK_SKIP_FILE)\n    if (gpu_skip::contains(cp->key)) {' in draw,
         "a skipped program's draws are not left out beside RX_VK_SKIP_FILE's")
    dispatch = body(draw, "void dispatch(VkCommandBuffer cmd, NvnState& s, uint32_t x, uint32_t y, uint32_t z, uint64_t indirect)")
    need("gpu_skip::contains(cp->key)" in dispatch, "a skipped program's dispatches are not left out")
    at_skip = dispatch.index("gpu_skip::contains(cp->key)")
    at_probe = dispatch.index("probe_dispatch(s, *cp")
    need(at_skip < dispatch.index('getenv("RX_VK_SKIP_PROG")') < at_probe and
         dispatch.index('getenv("RX_VK_SKIP_CODE")') < at_probe, "the probe must come after every check that leaves a dispatch out")
    need(at_probe < dispatch.index("ensure_layout(p)"), "the probe must come before the dispatch is recorded")
    probe = body(draw, "void probe_dispatch(")
    need("zone_probe_publish(line)" in probe and "hos_ps5_trace_note(line)" in probe and "constant_buffer_used_sizes" in probe,
         "the probe keeps its line for the watchdog, notes its first ones and logs the banks the program reads")
    wanted = body(draw, "bool probe_wanted(")
    need('getenv("RX_VK_PROBE_PROG")' in wanted and "gpu_skip::last_freeze" in wanted, "the probe's programs: the switch and the last freeze's")
    # (the Debug tab's Shader probe row: off by default, and off nothing is watched, the switch's programs neither, before the
    # list is read)
    need(wanted.index("if (!opts.shader_probe) return false;") < wanted.index("static const std::vector<uint64_t> want"),
         "the probe does not stop first when the Shader probe row is off")
    header = (ROOT / "gpu/vk/vk_menu.h").read_text(encoding="utf-8")
    need("int shader_probe = 0;" in header, "the Shader probe row is not off by default")
    # the menu: the Debug tab's three rows, a module (gpu/vk/menu/gpu_freeze.cpp) after Save pipeline list
    module = (ROOT / "gpu/vk/menu/gpu_freeze.cpp").read_text(encoding="utf-8")
    need('menu::tab("debug")' in module, "gpu_freeze.cpp does not put its rows on the Debug tab")

    def row(key):
        at = module.index('.key = "%s"' % key)
        end = module.find(".key = ", at + 1)
        return module[at:end if end > 0 else len(module)]

    need(re.search(r'\.label = "Shader probe",.*?\.kind = menu::Kind::Toggle,\s*\.value = &opts\.shader_probe,',
                   row("shader_probe"), re.S), "the Debug tab has no Shader probe row")
    skipped = row("skipped_shaders")
    need('.label = "Skipped shaders"' in skipped and ".kind = menu::Kind::Action" in skipped and
         "menu_skipped_text()" in skipped and ".on_activate = MENU_HOOK(menu_skipped_restore)" in skipped,
         "the Debug tab has no Skipped shaders row")
    # (GPU freeze shader: an On/Off flag, off by default; on, the last freeze's shader left out when turned on and each start)
    need("int gpu_freeze_skip = 1;" in header, "the GPU freeze shader row is not on by default")
    # (a file from before options_version 8 wrote its 0, the off default then, whether chosen or not: on for it too)
    need("if (version < 8) opts.gpu_freeze_skip = 1;" in block(menu, "void menu_init()") and
         'fprintf(f, "options_version=8\\n");' in menu, "an options file from before keeps the GPU freeze shader row off")
    need(re.search(r'\.label = "GPU freeze shader",.*?\.kind = menu::Kind::Toggle,\s*\.value = &opts\.gpu_freeze_skip,',
                   row("gpu_freeze_shader"), re.S), "the Debug tab's GPU freeze shader row is not an On/Off flag")
    # (an earlier run's last freeze is never left out by itself, at a start or turned on: it names the program last drawn,
    # which may be one every frame draws; the screen then went black at every start)
    need("skip_freeze(f.key)" not in menu and "freeze_skip_suspect" not in menu,
         "an earlier run's last freeze is left out at a start or when the row is turned on")
    caught = block(menu, 'extern "C" int rx_vk_gpu_freeze_caught(uint64_t key)')
    # (saved at once: menu_tick's thread may be the one waiting on the stopped GPU, and the game may end before it runs)
    need(caught.index("if (!mkwvk::opts.gpu_freeze_skip || !key) return 0;") < caught.index("gpu_skip::new_to_run(key, now)") <
         caught.index("if (!gpu_skip::skip_freeze(key)) return 0;") < caught.index("mkwvk::save();"),
         "the watchdog's freeze leaves a shader out without the row on, one not new to the run, or is not saved at once")
    draw_src = (ROOT / "gpu/vk/vk_draw.cpp").read_text(encoding="utf-8")
    need(draw_src.count("if (!cp->seen_noted.exchange(true, std::memory_order_relaxed))") == 2 and
         draw_src.count("gpu_skip::note_drawn(cp->key,") == 2, "a draw's or a dispatch's program first frame is not noted")
    lost = block(menu, 'extern "C" int rx_vk_gpu_lost_caught(void)')
    need("rx_vk_gpu_freeze_caught(__atomic_load_n(&g_last_draw_key, __ATOMIC_RELAXED))" in lost,
         "a lost device does not leave out the program last drawn")
    replay = (ROOT / "gpu/vk/vk_replay.cpp").read_text(encoding="utf-8")
    dl = block(replay, "[[noreturn]] void device_lost(const char* why)")
    need(dl.index("rx_vk_gpu_lost_caught();") < dl.index("replay_fatal("),
         "a lost device, or the hang watch, ends the game before the program it stopped on is left out and saved")
    need('mine |= key == "gpu_skip";' in menu and 'fprintf(f, "gpu_skip=%s\\n", gpu_skip::to_text().c_str());' in menu and
         'if (!strcmp(line, "gpu_skip")) gpu_skip::from_text(eq + 1);' in menu, "gpu_skip= is not kept, written and read")
    need(".on_activate" not in row("gpu_freeze_shader"), "the GPU freeze shader row is a flag: A or Enter turns it, not a Skip of its own")
    press = body(menu, "void menu_skipped_restore() {")
    need("gpu_skip::restore_all()" in press and press.count("save()") == 1, "Enter on Skipped shaders does not restore (the builder's too) and save")
    need("gpu_skip::total()" in body(menu, "std::string skipped_cell(") and "gpu_skip::describe()" in body(menu, "const char* skipped_hint("),
         "the Skipped shaders row does not count and list the builder's too")
    # the watchdog
    freeze = ps5[ps5.index('ps5_write_crash_trace("GPU_FREEZE_2S", room >> 20);'):]
    freeze = freeze[:freeze.index("zone_boost_update_mem(")]
    need("zone_probe_take(" in freeze and "hos_ps5_trace_note(probe)" in freeze, "a freeze does not write the probe's last line")
    need(freeze.index("rx_vk_gpu_freeze_caught(key)") < freeze.index("hos_ps5_bug_report("),
         "a freeze does not hand the program it stopped on to the renderer before the bug report")
    # (the program the GPU runs, from the buffer markers, when they are on; else the one the CPU recorded last)
    need("const uint64_t key = running ? running : __atomic_load_n(&g_last_draw_key, __ATOMIC_RELAXED);" in freeze and
         freeze.index("rx_vk_gpu_running_program(marks + 16") < freeze.index("rx_vk_gpu_freeze_caught(key)") and
         "hos_ps5_trace_note(marks);" in freeze, "the freeze's program is not the one the markers name, or the markers are not written")
    draw = (ROOT / "gpu/vk/vk_draw.cpp").read_text(encoding="utf-8")
    running = block(draw, 'extern "C" uint64_t rx_vk_gpu_running_program(char* line, size_t cap)')
    need("if (!marker_words) return 0;" in running and "return program && last_done != n ? k.prog : 0;" in running,
         "the markers name a program with none set, one past them all, or an upload")
    need("const char *hos_ps5_trace_path(void)" in ps5 and "void hos_ps5_trace_note(const char *line)" in ps5,
         "the host gives no trace path or note")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--cxx", default="g++")
    a = ap.parse_args()
    sources()
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        draw_src = (ROOT / "gpu/vk/vk_draw.cpp").read_text(encoding="utf-8")
        ps5_src = (ROOT / "host/ps5/win32_ps5.c").read_text(encoding="utf-8")
        draw_fn = block(draw_src, "void draw(VkCommandBuffer cmd, NvnState& s, const DrawArgs& d)")
        draw_rec = between(draw_fn, "if (gpu_skip::contains(cp->key)) {", "uint64_t gfx_s0 = 0ULL", unique=False)
        disp_fn = block(draw_src, "void dispatch(VkCommandBuffer cmd, NvnState& s, uint32_t x, uint32_t y, uint32_t z, uint64_t indirect)")
        disp_rec = between(disp_fn, "if (gpu_skip::contains(cp->key)) {", "{   // (longshot, RX_VK_SKIP_PROG=")
        trace_fn = block(ps5_src, "static void ps5_write_crash_trace(const char *reason, uint64_t room_mb)")
        prog = (PROGRAM
                .replace("@DRAW_RECORD@", draw_rec)
                .replace("@DISP_RECORD@", disp_rec)
                .replace("@WRITE_CRASH_TRACE@", trace_fn))
        (tmp / "t.cpp").write_text(prog, encoding="utf-8")
        (tmp / "real.txt").write_text(TRACE, encoding="utf-8")
        (tmp / "none.txt").write_text(BOOT + "\n" + BOOT + "\n", encoding="utf-8")
        lines = TRACE.splitlines()
        (tmp / "last.txt").write_text("\n".join(lines[:6]) + "\n", encoding="utf-8")   # (no start after the freeze)
        (tmp / "after.txt").write_text("\n".join(lines[:2] + [BOOT, BOOT, BOOT]) + "\n", encoding="utf-8")
        exe = tmp / "t"
        cc = subprocess.run([a.cxx, "-std=c++17", "-O1", "-Wall", "-Werror", "-I",
                             str(ROOT / "gpu/vk"), str(tmp / "t.cpp"), "-o", str(exe), "-lpthread"], capture_output=True, text=True)
        need(cc.returncode == 0, "gpu_skip.h compiles: " + cc.stderr[-2000:])
        env = dict(os.environ, RX_VK_GPU_SKIP="1111111111111111, abc,2222222222222222,1111111111111111")
        run = subprocess.run([str(exe)] + [str(tmp / n) for n in ("real.txt", "none.txt", "last.txt", "after.txt")],
                             capture_output=True, text=True, env=env)
        need(run.returncode == 0, "gpu_skip.h's checks: " + run.stdout + run.stderr[-2000:])
        print(run.stdout.strip())


if __name__ == "__main__":
    main()
