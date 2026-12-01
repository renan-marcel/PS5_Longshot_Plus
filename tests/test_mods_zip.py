"""Exercise the real mod loader and the PS5 file routing over both forms of an authored RomFS."""
import argparse
import os
from pathlib import Path
import random
import resource
import signal
import stat
import struct
import subprocess
import sys
import tempfile
import zipfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from srccut import block
from test_mods_size_table import POSIX_PIECES, ZLIB, ZLIB_SOURCES
from test_pak_romfs import make

RUN_ALL_SKIP = {"windows": "Uses the POSIX filesystem shim and file-size limit"}
ROOT = Path(__file__).resolve().parents[1]


def build(cc, work):
    source = ROOT / "host"
    for name in ("mods.c", "mod_zip.c"):
        (work / name).write_bytes((source / name).read_bytes())
    (work / "hos.h").write_text("void hos_log(const char *fmt, ...);\n", encoding="utf-8")
    posix = (source / "posix/win32_posix.c").read_text(encoding="utf-8")
    fs = (source / "nn_fs.c").read_text(encoding="utf-8")
    shim = [block(posix, marker) for marker in POSIX_PIECES]
    shim.insert(1, r"""
static BOOL fail_errno(void) { last_error = error_of(errno); return FALSE; }
enum { H_FILE = 1, H_FIND };
typedef struct { int type; } HObj;
typedef struct { HObj h; int fd, pak; uint64_t base, size, pos; } HFile;
typedef struct { HObj h; DIR *d; char dir[PATH_MAX], pat[256]; int64_t pak_dir; uint32_t cursor; } HFind;
static int is(HANDLE h, int type) { return h && h != INVALID_HANDLE_VALUE && ((HObj *)h)->type == type; }
""")
    shim.extend(block(posix, m) for m in (
        "HANDLE IO_INNER(CreateFileA)(", "IO_STATIC BOOL IO_INNER(ReadFile)("))
    mount = fs[fs.index("typedef struct { char name[32];"):fs.index("int hos_mods_romfs(")]
    routing = [block(fs, m) for m in ("static int guest_path_ok(", "static int host_path(")]
    (work / "fixture.c").write_text(r"""
#define _GNU_SOURCE
#include <windows.h>
#define __PROSPERO__ 1
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <fnmatch.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "mods.h"
#include "pak_romfs.h"
#include "asset_prefetch.h"

#define IO_STATIC
#define IO_INNER(f) f
#define PAK_FILE(f) ((f)->pak)
#define HOS_FS_PATH 1024
#define FS_PATH_MAX 0x302
static DWORD last_error;
static double io_ms(void) { return 0; }
void hos_log(const char *format, ...) { (void)format; }
DWORD GetModuleFileNameA(HMODULE m, LPSTR out, DWORD cap) {
    (void)m;
    return (DWORD)snprintf(out, cap, "%s/eboot.bin", getenv("TEST_TITLE"));
}
const char *hos_options_file(void) { return getenv("TEST_OPTIONS"); }
int hos_prompts_romfs(const char *a, const char *b, char *c, size_t d) { return 0; }
int hos_texts_romfs(const char *a, const char *b, char *c, size_t d) { return 0; }
int hos_ps5_commit_now(void *buf, size_t n) { return 1; }
void asset_prefetch_open(const char *p, int fd, uint64_t base, uint64_t size) {}
int asset_prefetch_read(int fd, uint64_t b, uint64_t s, uint64_t f, void *p, uint32_t n) { return 0; }
void asset_prefetch_disk(int fd, uint64_t base, uint32_t n, double ms) {}
""" + "\n".join(shim + [mount] + routing) + r"""
static void catalog(void) {
    printf("ROOT\t%s\n", hos_mods_root());
    for (int i = 0; i < hos_mods_count(); i++) {
        HosModInfo info;
        if (hos_mods_info(i, &info))
            printf("MOD\t%s\t%s\t%d\t%d\t%d\t%s\n", info.id, info.name,
                   info.status, info.saved_enabled, info.loaded_enabled, info.reason);
    }
}

static void extra(void *arg, const char *name, int dir, uint64_t size) {
    printf("EXTRA\t%s\t%d\t%llu\n", name, dir, (unsigned long long)size);
}

static void open_rom(const char *guest) {
    char path[HOS_FS_PATH];
    const char *rel = strchr(guest, ':') + 2;
    if (!host_path(guest, path, sizeof path, NULL)) exit(3);
    HANDLE h = CreateFileA(path, GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        printf("MISSING\t%s\n", rel);
        return;
    }
    unsigned char buf[4096];
    uint64_t bytes = 0, hash = 0xcbf29ce484222325ull;
    DWORD got;
    do {
        if (!ReadFile(h, buf, sizeof buf, &got, NULL)) exit(4);
        bytes += got;
        for (DWORD i = 0; i < got; i++) hash = (hash ^ buf[i]) * 0x100000001b3ull;
    } while (got);
    printf("READ\t%s\t%llu\t%016llx\t%s\n", rel,
           (unsigned long long)bytes, (unsigned long long)hash, path);
    if (!((HFile *)h)->pak) close(((HFile *)h)->fd);
    free(h);
}

int main(int argc, char **argv) {
    const char *base = getenv("TEST_ROMFS");
    if (!strcmp(base, PAK_ROMFS_ROOT) && !pak_romfs_open(getenv("TEST_INDEX"), getenv("TEST_PACKS"))) {
        fprintf(stderr, "%s\n", pak_romfs_error());
        return 5;
    }
    mount("rom", base, 0);
    hos_mods_init(NULL);
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "catalog")) catalog();
        else if (!strcmp(argv[i], "refresh")) hos_mods_refresh();
        else if (!strcmp(argv[i], "list")) {
            char dir[HOS_FS_PATH];
            if (!host_path("rom:/UI", dir, sizeof dir, NULL)) return 6;
            WIN32_FIND_DATAA fd;
            char glob[HOS_FS_PATH + 4];
            snprintf(glob, sizeof glob, "%s\\*", dir);
            HANDLE h = FindFirstFileA(glob, &fd);
            if (h != INVALID_HANDLE_VALUE) {
                do {
                    if (strcmp(fd.cFileName, ".") && strcmp(fd.cFileName, ".."))
                        printf("BASE\t%s\n", fd.cFileName);
                } while (FindNextFileA(h, &fd));
                FindClose(h);
            }
            hos_mods_dir_extras("UI", dir, extra, NULL);
        } else if (!strncmp(argv[i], "rom:/", 5)) open_rom(argv[i]);
        else {
            char error[256];
            const char *id = argv[i] + 2;
            int ok = hos_mods_set_enabled(id, argv[i][0] == '1', error, sizeof error);
            printf("SET\t%s\t%d\t%s\n", id, ok, error);
        }
    }
    return 0;
}
""", encoding="utf-8")
    exe = work / "fixture"
    subprocess.run([cc, "-std=gnu11", "-O1", "-g", "-fsanitize=address,undefined",
                    "-fno-sanitize-recover=undefined", "-no-pie", "-pthread",
                    "-I", str(source), "-I", str(source / "posix"), "-I", str(source / "ps5"), "-I", str(ZLIB),
                    str(work / "fixture.c"), str(work / "mods.c"), str(work / "mod_zip.c"),
                    str(source / "ps5/pak_romfs.c"), *(str(ZLIB / f) for f in ZLIB_SOURCES), "-o", str(exe)], check=True)
    return exe


def zip_files(path, members, method=zipfile.ZIP_STORED, level=None):
    path.parent.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(path, "w", compression=method, compresslevel=level) as archive:
        for name, data in members.items():
            archive.writestr(name, data)


def digest(data):
    value = 0xcbf29ce484222325
    for byte in data:
        value = ((value ^ byte) * 0x100000001b3) & ((1 << 64) - 1)
    return str(len(data)), f"{value:016x}"


def check_reads(output, expected):
    reads = {r[1]: tuple(r[2:4]) for r in output if r[0] == "READ"}
    assert reads == {rel: digest(data) for rel, data in expected.items()}, output


def catalog(output):
    return {r[1]: (r[2], *map(int, r[3:6]), r[6]) for r in output if r[0] == "MOD"}


def exercise(exe, title, packed):
    base = {"UI/icon.bin": b"base icon", "UI/base.bin": b"base sibling"}
    mods = title / "packages"
    mods.mkdir(parents=True)
    config = title / "settings"
    config.mkdir()
    if packed:
        make(title, base)
    else:
        for rel, data in base.items():
            file = title / "loose" / rel
            file.parent.mkdir(parents=True, exist_ok=True)
            file.write_bytes(data)
    env = dict(os.environ, HOS_MODS=str(mods), HOS_MODS_CACHE=str(title / "cache/mods-v1"),
               TEST_TITLE=str(title), TEST_OPTIONS=str(config / "options.ini"),
               TEST_ROMFS="/pak/romfs" if packed else str(title / "loose"), TEST_INDEX=str(title / "Data.idx"),
               TEST_PACKS=str(title / "Data"), ASAN_OPTIONS="detect_leaks=0")

    def run(*args, size_limit=None):
        def limit():
            signal.signal(signal.SIGXFSZ, signal.SIG_IGN)
            resource.setrlimit(resource.RLIMIT_FSIZE, (size_limit, size_limit))
        r = subprocess.run([str(exe), *args], env=env, check=True, capture_output=True, text=True,
                           preexec_fn=limit if size_limit else None, timeout=30)
        unexpected = [line for line in r.stderr.splitlines() if not line.startswith("[ps5] game data: ")]
        assert not unexpected, r.stderr
        return [line.split("\t") for line in r.stdout.splitlines()]

    folder = mods / "01-folder/romfs/UI"
    folder.mkdir(parents=True)
    (folder / "icon.bin").write_bytes(b"folder")
    (folder / "folder.bin").write_bytes(b"folder extra")
    hidden = mods / "_group/also-off/romfs/UI"
    hidden.mkdir(parents=True)
    (hidden / "off.bin").write_bytes(b"folder toggled")
    zip_a = "02-Interface.zip"
    zip_b = "nested/02-Interface.ZIP"
    extra = b"slide window" * 20000
    rng = random.Random(101)
    incompressible = rng.randbytes(80000)
    zip_files(mods / zip_a, {"UI-mod/romfs/UI/": b"", "UI-mod/romfs/UI/icon.bin": b"first",
                             "UI-mod/romfs/UI/first.bin": extra}, zipfile.ZIP_DEFLATED)
    zip_files(mods / zip_b, {"romfs/UI/icon.bin": b"later", "romfs/UI/second.bin": b"second extra"})
    zip_files(mods / "uncompressed.zip", {"romfs/UI/random.bin": incompressible}, zipfile.ZIP_DEFLATED, 0)
    (mods / "broken.zip").write_bytes(b"ZIP cut short")
    zip_files(mods / "exefs.zip", {"demo/exefs/example.ips": b"demo"})
    zip_files(mods / "ambiguous.zip", {"romfs/UI/a": b"a", "other/romfs/UI/b": b"b"})
    zip_files(mods / "escape.zip", {"romfs/../outside.bin": b"escape"})
    zip_files(mods / "absolute.zip", {"/absolute": b"escape"})
    zip_files(mods / "alias.zip", {"romfs/UI/a": b"a", "romfs/ui/b": b"b"})
    zip_files(mods / "collision.zip", {"romfs/UI/a": b"a", "romfs/UI/A": b"b"})
    zip_files(mods / "file-parent.zip", {"romfs/UI/a": b"a", "romfs/UI/a/b": b"b"})
    zip_files(mods / "device.zip", {"romfs/aux.txt": b"device"})
    symlink = zipfile.ZipInfo("romfs/UI/link")
    symlink.create_system = 3
    symlink.external_attr = (stat.S_IFLNK | 0o777) << 16
    zip_files(mods / "link.zip", {symlink: b"../base.bin"})

    initial = run("catalog", "rom:/UI/icon.bin", "list")
    found = catalog(initial)
    assert ["ROOT", str(mods)] in initial
    assert found[zip_a][:4] == (zip_a, 0, 0, 0) and found[zip_b][:4] == (Path(zip_b).name, 0, 0, 0), found
    assert found["01-folder"][1:4] == (0, 1, 1) and found["_group/also-off"][1:4] == (0, 0, 0)
    assert found["exefs.zip"][1] == 2 and found["exefs.zip"][4]
    for bad in ("broken", "ambiguous", "escape", "absolute", "alias", "collision", "file-parent", "device", "link"):
        assert found[bad + ".zip"][1] == 1 and found[bad + ".zip"][4], found
    check_reads(initial, {"UI/icon.bin": b"folder"})
    assert {r[1] for r in initial if r[0] == "BASE"} == {"icon.bin", "base.bin"}
    assert {r[1] for r in initial if r[0] == "EXTRA"} == {"folder.bin"}

    # Changes are pending in this process, even across a catalog refresh.
    first = run("1:" + zip_a, "refresh", "catalog", "rom:/UI/icon.bin", "rom:/UI/first.bin")
    assert catalog(first)[zip_a][2:4] == (1, 0) and catalog(first)[zip_b][2:4] == (0, 0)
    assert ["MISSING", "UI/first.bin"] in first
    check_reads(first, {"UI/icon.bin": b"folder"})
    first_boot = run("rom:/ui/ICON.bin", "rom:/UI/first.bin", "catalog")
    check_reads(first_boot, {"ui/ICON.bin": b"first", "UI/first.bin": extra})
    assert catalog(first_boot)[zip_a][2:4] == (1, 1)
    cache = title / "cache/mods-v1"
    cached = [p for p in cache.iterdir() if not p.name.startswith(".")]
    assert len(cached) == 1
    timestamp = (cached[0] / "romfs/UI/icon.bin").stat().st_mtime_ns
    rolled_back = run("0:" + zip_a, "catalog", "1:" + zip_a, "catalog", "1:" + zip_b,
                      "1:uncompressed.zip", "1:_group/also-off", "0:01-folder")
    states_a = [r[4:6] for r in rolled_back if r[0:2] == ["MOD", zip_a]]
    assert states_a == [["0", "1"], ["1", "1"]]
    assert (cached[0] / "romfs/UI/icon.bin").stat().st_mtime_ns == timestamp

    # Interrupted staging is invisible. A write failure on a large package
    # still leaves the previously published cache and other packages usable.
    interrupted = cache / ".stage-interrupted" / "UI"
    interrupted.mkdir(parents=True)
    (interrupted / "ghost.bin").write_bytes(b"incomplete")
    limited = run("catalog", "rom:/UI/icon.bin", "rom:/UI/first.bin", "rom:/UI/random.bin", size_limit=1024)
    assert catalog(limited)["uncompressed.zip"][1] == 1 and ["MISSING", "UI/random.bin"] in limited
    check_reads(limited, {"UI/icon.bin": b"later", "UI/first.bin": extra})
    combined = run("rom:/UI/icon.bin", "rom:/UI/first.bin", "rom:/UI/second.bin", "rom:/UI/random.bin", "list")
    check_reads(combined, {"UI/icon.bin": b"later", "UI/first.bin": extra, "UI/second.bin": b"second extra",
                           "UI/random.bin": incompressible})
    assert {r[1] for r in combined if r[0] == "EXTRA"} == {"first.bin", "second.bin", "random.bin", "off.bin"}

    # Replace a package without changing its file size or timestamp.
    path = mods / zip_b
    before = path.stat()
    zip_files(path, {"romfs/UI/icon.bin": b"newer", "romfs/UI/second.bin": b"version two!"})
    assert path.stat().st_size == before.st_size
    os.utime(path, ns=(before.st_atime_ns, before.st_mtime_ns))
    updated = run("catalog", "rom:/UI/icon.bin", "rom:/UI/second.bin")
    assert catalog(updated)[zip_b][2:4] == (1, 1)
    check_reads(updated, {"UI/icon.bin": b"newer", "UI/second.bin": b"version two!"})

    # Advance just one payload byte without changing headers or CRC metadata.
    data = bytearray(path.read_bytes())
    length, extra_len = struct.unpack_from("<HH", data, 26)
    data[30 + length + extra_len] ^= 1
    path.write_bytes(data)
    bad_crc = run("refresh", "catalog", "rom:/UI/icon.bin", "rom:/UI/second.bin")
    assert catalog(bad_crc)[zip_b][1:5] == (1, 1, 0, "CRC or decompression error")
    assert ["MISSING", "UI/second.bin"] in bad_crc
    check_reads(bad_crc, {"UI/icon.bin": b"first"})
    assert [p.name for p in cache.glob(".stage-*")] == [".stage-interrupted"]
    path.unlink()
    removed = run("catalog", "0:" + zip_a, "rom:/UI/icon.bin")
    assert zip_b not in catalog(removed)
    check_reads(removed, {"UI/icon.bin": b"first"})
    finished = run("catalog", "rom:/UI/icon.bin", "rom:/UI/base.bin", "rom:/UI/first.bin", "list")
    assert catalog(finished)[zip_a][2:4] == (0, 0) and ["MISSING", "UI/first.bin"] in finished
    check_reads(finished, base)
    assert {r[1] for r in finished if r[0] == "EXTRA"} == {"random.bin", "off.bin"}

    # Force the atomic replace to fail after the temporary file was written.
    prefs = config / "longshot_mods.ini"
    prefs.rename(config / "previous.ini")
    prefs.mkdir()
    failed = run("1:" + zip_a, "catalog")
    assert any(r[:3] == ["SET", zip_a, "0"] and r[3] for r in failed)
    assert catalog(failed)[zip_a][2:4] == (0, 0)
    assert list(config.glob("*.tmp-*")) == []
    print("PASS: ZIP catalog, toggles, precedence, fallback, cache and failures, base =", "packs" if packed else "loose")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default="gcc")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="longshot-mods-zip-") as temp:
        work = Path(temp)
        exe = build(args.cc, work)
        exercise(exe, work / "loose-title", packed=False)
        exercise(exe, work / "packed-title", packed=True)


if __name__ == "__main__":
    main()

