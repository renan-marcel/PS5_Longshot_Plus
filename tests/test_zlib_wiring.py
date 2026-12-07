"""Game-free: zlib's decoder (third_party/zlib) is built and linked once wherever game/mod_zip.c is.

game/mod_zip.c inflates a .zip mod package's Deflate entries with zlib. The Windows and Linux runtime (the builder's
compile plan, builder/crates/build-compile/src/plan.rs: ZLIB_FILES compiled as third-party units, ZLIB_HOST given zlib's
headers) and the PS5 title (ps5/build.py: zlib.h only, the zlib linked is the one in RADV's archive) each name it; a file
missing from one of them, or a second copy on the PS5, fails a player's link, not this repository's checks. Read from the
sources; nothing is compiled.

python -I tests/test_zlib_wiring.py
"""
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def need(ok, msg):
    if not ok:
        sys.exit("FAIL: " + msg)


def rust_strs(source, name):
    """the string literals of a Rust `const <name>: [&str; N] = [...]`"""
    m = re.search(r"const %s: \[&str; (\d+)\] = \[(.*?)\];" % name, source, re.S)
    need(m, "plan.rs has no const %s" % name)
    items = re.findall(r'"([^"]+)"', m.group(2))
    need(len(items) == int(m.group(1)), "plan.rs %s: %d names for a length of %s" % (name, len(items), m.group(1)))
    return items


def main():
    plan = (ROOT / "builder/crates/build-compile/src/plan.rs").read_text(encoding="utf-8")
    ps5 = (ROOT / "ps5/build.py").read_text(encoding="utf-8")
    kit = (ROOT / "ps5/builder/make_kit.py").read_text(encoding="utf-8")
    zip_c = (ROOT / "game/mod_zip.c").read_text(encoding="utf-8")

    sources = rust_strs(plan, "ZLIB_FILES")
    need(sources, "plan.rs ZLIB_FILES is empty")
    for f in sources:
        need((ROOT / "third_party/zlib" / f).is_file(), "third_party/zlib/%s (ZLIB_FILES) does not exist" % f)
    need("mod_zip.c" in rust_strs(plan, "ZLIB_HOST"), "plan.rs does not give game/mod_zip.c zlib's headers (ZLIB_HOST)")
    need(plan.count("zlib_units(") >= 2, "plan.rs does not compile zlib_units into the runtime")
    need("third_party: true" in plan[plan.index("fn zlib_units("):plan.index("const ZLIB_HOST")],
         "plan.rs's zlib units are not third-party (the release's third-party objects)")

    # (the PS5: zlib.h only. RADV's archive is linked --whole-archive and carries Mesa's zlib; a second copy is a duplicate
    # symbol at the title's link, which the kit's build does not reach)
    need('"-I" + ZLIB' in ps5, "ps5/build.py's runtime does not include third_party/zlib's zlib.h")
    need("os.path.join(ZLIB, f)" not in ps5 and '"zlib_"' not in ps5,
         "ps5/build.py compiles zlib: RADV's archive (linked --whole-archive) has Mesa's, a duplicate symbol at the link")
    need("obj/zlib_*" not in kit, "the PS5 kit's NOTICE.md names zlib objects the kit does not have")

    need('#include "zlib.h"' in zip_c and "inflateInit2(" in zip_c and "crc32(" in zip_c,
         "game/mod_zip.c does not inflate with zlib")
    print("ok: zlib's %d decoder files are built by the builder's compile plan; the PS5 links RADV's" % len(sources))


if __name__ == "__main__":
    main()
