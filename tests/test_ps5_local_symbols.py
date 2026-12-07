"""The names the console's link keeps inside the executable are the same in the developer's link (ps5/tools/link.sh)
and in the player's builder (ps5/builder/pipeline.py).

The title defines a few libc calls itself (host/ps5/win32_ps5.c: fnmatch, clock_gettime, ...). The link must keep them
local: an executable that exports one is refused by the converter ("native converter does not yet publish application
exports"). clock_gettime was added to link.sh alone (#101), and the player's build then failed at "Making the title
folder" after an hour of compiling. Source check, no game and no compiler.

python -I -B tests/test_ps5_local_symbols.py
"""
import re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def main():
    link = (ROOT / "ps5" / "tools" / "link.sh").read_text(encoding="utf-8")
    pipeline = (ROOT / "ps5" / "builder" / "pipeline.py").read_text(encoding="utf-8")
    m = re.search(r"printf '\{\\n    local:\\n(.*?)\};\\n' > \"\$work/link/local.map\"", link)
    if not m:
        raise SystemExit("FAIL: ps5/tools/link.sh's local.map line was not found")
    dev = re.findall(r"([A-Za-z_][A-Za-z0-9_]*);", m.group(1))
    m = re.search(r'info\.get\("local_symbols", \[(.*?)\]\)', pipeline, re.S)
    if not m:
        raise SystemExit("FAIL: ps5/builder/pipeline.py's local_symbols list was not found")
    player = re.findall(r'"([A-Za-z_][A-Za-z0-9_]*)"', m.group(1))
    if not dev or sorted(dev) != sorted(player):
        raise SystemExit("FAIL: the two links keep different names local: link.sh alone %s, pipeline.py alone %s"
                         % (sorted(set(dev) - set(player)), sorted(set(player) - set(dev))))
    if "clock_gettime" not in dev:
        raise SystemExit("FAIL: clock_gettime, which host/ps5/win32_ps5.c defines, is not kept local")
    print("PASS: %d names kept inside the executable by both links" % len(dev))


if __name__ == "__main__":
    main()
