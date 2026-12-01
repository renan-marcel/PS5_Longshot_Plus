"""Game-free: zlib's decoder (third_party/zlib) is built wherever host/mod_zip.c is, from the same files.

host/mod_zip.c inflates a .zip mod package's Deflate entries with zlib. The Windows and Linux runtime (nx2/build.py
ZLIB_SOURCES), the PS5 title and its kit (ps5/build.py), the release's third-party objects (nx2/third_party_objects.py
SOURCES) and the AppImage's sources (scripts/linux/appimage.sh) each name it; a file missing from one of them fails a
player's link, not this repository's checks. Read from the sources; nothing is compiled.

python -I tests/test_zlib_wiring.py
"""
import ast
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def need(ok, msg):
    if not ok:
        sys.exit("FAIL: " + msg)


def assigned(source, name):
    for node in ast.walk(ast.parse(source)):
        if isinstance(node, ast.Assign) and any(isinstance(t, ast.Name) and t.id == name for t in node.targets):
            return ast.literal_eval(node.value)
    sys.exit("FAIL: %s is not assigned" % name)


def main():
    nx2 = (ROOT / "nx2/build.py").read_text(encoding="utf-8")
    ps5 = (ROOT / "ps5/build.py").read_text(encoding="utf-8")
    objects = (ROOT / "nx2/third_party_objects.py").read_text(encoding="utf-8")
    appimage = (ROOT / "scripts/linux/appimage.sh").read_text(encoding="utf-8")
    kit = (ROOT / "ps5/builder/make_kit.py").read_text(encoding="utf-8")
    zip_c = (ROOT / "host/mod_zip.c").read_text(encoding="utf-8")

    sources = list(assigned(nx2, "ZLIB_SOURCES"))
    need(sources, "nx2/build.py ZLIB_SOURCES is empty")
    for f in sources:
        need((ROOT / "third_party/zlib" / f).is_file(), "third_party/zlib/%s (ZLIB_SOURCES) does not exist" % f)
    need("mod_zip.c" in assigned(nx2, "ZLIB_HOST"), "nx2/build.py does not give host/mod_zip.c zlib's headers (ZLIB_HOST)")
    need("zlib_jobs(" in nx2[nx2.index("def zlib_jobs("):] and nx2.count("zlib_jobs(") >= 2,
         "nx2/build.py does not compile zlib_jobs into the runtime")

    m = re.search(r'for f in \(([^)]*)\):\s*\n\s*out\.append\(\(os\.path\.join\(ZLIB, f\)', ps5)
    need(m, "ps5/build.py does not compile zlib's decoder from ZLIB")
    need(re.findall(r'"([^"]+)"', m.group(1)) == sources, "ps5/build.py's zlib files differ from nx2/build.py ZLIB_SOURCES")
    need('"-I" + ZLIB' in ps5, "ps5/build.py's runtime does not include third_party/zlib")
    need("obj/zlib_*" in kit, "the PS5 kit's NOTICE.md does not name zlib's objects")

    need('"third_party/zlib/"' in objects, "nx2/third_party_objects.py SOURCES leaves third_party/zlib out")
    need(re.search(r"^cp -a .*\bthird_party/zlib\b", appimage, re.M), "the AppImage does not ship third_party/zlib")
    need('#include "zlib.h"' in zip_c and "inflateInit2(" in zip_c and "crc32(" in zip_c,
         "host/mod_zip.c does not inflate with zlib")
    print("ok: zlib's %d decoder files are built by nx2/build.py and ps5/build.py and shipped" % len(sources))


if __name__ == "__main__":
    main()
