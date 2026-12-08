#!/usr/bin/env python3
"""Build the StarFoxMP mod for SpaceAnimalsRecomp with zig cc.

    python native/build_plugin.py [--target windows|linux|all] [--package] [--install GAMEDIR] [--debug]
    python native/build_plugin.py --test | --test-common

Writes native/build/mods/starfoxmp/ (mod.json, hooks.txt, plugin/starfoxmp.dll|.so) and, with --package,
native/build/starfoxmp-mod-<version>.zip, which extracts into SpaceAnimalsRecomp's mods folder. --install copies the mod
folder into <GAMEDIR>/mods/. --test builds and runs the tests against a fake runtime (tests/test_plugin.c), then
--test-common: MKWMP's tests of the modules vendored into src/common/ (tests/common/, both by vendor_mkwmp.py).
Needs Zig 0.15 (--zig PATH, else zig on PATH, else ~/tools/zig-x86_64-windows-0.15.2/zig.exe).
"""
import argparse
import json
import pathlib
import shutil
import subprocess
import sys
import tempfile
import zipfile

HERE = pathlib.Path(__file__).resolve().parent
ROOT = HERE.parent
SRC = HERE / "src"
BUILD = HERE / "build"
MOD_ID = "starfoxmp"
SOURCES = ["plugin.c", "config.c", "log.c", "hostmap.c", "nettrace.c", "online.c", "netsock.c", "sdkcrypto.c", "fiber.c", "features.c",
           "autopilot.c", "seat.c", "invite.c", "chat.c", "ui.c"]
DEFAULT_ZIG = pathlib.Path.home() / "tools" / "zig-x86_64-windows-0.15.2" / "zig.exe"
TARGETS = {"windows": ("x86_64-windows-gnu", f"{MOD_ID}.dll"), "linux": ("x86_64-linux-gnu.2.34", f"lib{MOD_ID}.so")}
WARN = ["-Wall", "-Wextra", "-Werror", "-std=c11"]
# MKWMP's game-independent modules, vendored into src/common/ by vendor_mkwmp.py (never edited here), and StarFoxMP's
# shims for what MKWMP's plugin gives them (src/common_shims.c): the online core, the server list, updates, the bug
# report, a JSON reader, the zip writer and the updater's checks
COMMON = ["common/online/core.c", "common/online/servers.c", "common/online/update.c", "common/online/bugreport.c",
          "common/online/nx_json.c", "common/seatapi.c", "common/zipw.c", "common/updater/upd_crypto.c", "common/updater/upd_semver.c",
          "common/updater/upd_zip.c", "common_shims.c"]
# their platform layer per target, with what it links (as MKWMP's build_plugin.py: WinHTTP, Schannel, DPAPI; libcurl
# and OpenSSL are loaded at run time on Linux)
COMMON_PLAT = {
    "windows": (["common/plat_win.c", "common/plat_net_win.c", "common/plat_http_win.c", "common/plat_tls_win.c",
                 "common/plat_files_win.c", "common/plat_secret_win.c"],
                ["-lws2_32", "-lwinhttp", "-lsecur32", "-lcrypt32"]),
    "linux": (["common/plat_posix.c", "common/plat_net_posix.c", "common/plat_http_posix.c", "common/plat_tls_posix.c",
               "common/plat_files_posix.c", "common/plat_secret_posix.c"],
              ["-lpthread", "-ldl"]),
}
COMMON_TESTS = HERE / "tests" / "common"


def zig_path(arg):
    z = arg or shutil.which("zig") or str(DEFAULT_ZIG)
    if not pathlib.Path(z).exists() and not shutil.which(z):
        sys.exit(f"zig not found ({z}); pass --zig")
    return z


def version():
    return (ROOT / "VERSION").read_text().strip()


def build(zig, target, debug):
    triple, name = TARGETS[target]
    out_dir = BUILD / "mods" / MOD_ID / "plugin"
    out_dir.mkdir(parents=True, exist_ok=True)
    out = out_dir / name
    plat, libs = COMMON_PLAT[target]
    cmd = [zig, "cc", "-target", triple, "-shared", "-fvisibility=hidden", "-O0" if debug else "-O2", "-g" if debug else "-s",
           *WARN, f'-DSFMP_VERSION="{version()}"', "-o", str(out), *[str(SRC / s) for s in SOURCES + COMMON + plat]]
    if target == "linux":
        # -D_GNU_SOURCE: -std=c11 hides POSIX (pthread rwlocks, clock_gettime, nanosleep...) that src/common/ uses
        cmd += ["-fPIC", "-D_GNU_SOURCE=", "-Wl,--no-undefined"]
    cmd += libs
    print("+", " ".join(cmd))
    subprocess.run(cmd, check=True)
    for junk in out_dir.glob("*.lib"):
        junk.unlink()
    for junk in out_dir.glob("*.pdb"):
        if not debug:
            junk.unlink()
    print("built", out, out.stat().st_size, "bytes")


def stage():
    mod = BUILD / "mods" / MOD_ID
    mod.mkdir(parents=True, exist_ok=True)
    manifest = {
        "id": MOD_ID,
        "name": "StarFoxMP",
        "version": version(),
        "api": 1,
        "game": ["2.0.0"],
        "has_plugin": True,
        "hooks": "hooks.txt",
        "description": "Online play on community StarFoxMP servers.",
        "homepage": "https://github.com/InfinityMP/starfoxmp",
    }
    (mod / "mod.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    shutil.copy2(HERE / "hooks.txt", mod / "hooks.txt")
    for extra in ("README.txt",):
        p = HERE / "package" / extra
        if p.exists():
            shutil.copy2(p, mod / extra)
    return mod


def package(mod):
    zpath = BUILD / f"{MOD_ID}-mod-{version()}.zip"
    with zipfile.ZipFile(zpath, "w", zipfile.ZIP_DEFLATED) as z:
        for f in sorted(mod.rglob("*")):
            if f.is_file():
                z.write(f, f"{MOD_ID}/{f.relative_to(mod).as_posix()}")
    print("packaged", zpath)


def test(zig):
    BUILD.mkdir(exist_ok=True)
    exe = BUILD / ("test_plugin.exe" if sys.platform == "win32" else "test_plugin")
    cmd = [zig, "cc", "-O1", "-g", *WARN, "-DSFMP_TESTING", "-o", str(exe), str(HERE / "tests" / "test_plugin.c"),
           *[str(SRC / s) for s in SOURCES + COMMON + COMMON_PLAT["windows" if sys.platform == "win32" else "linux"][0]],
           *COMMON_PLAT["windows" if sys.platform == "win32" else "linux"][1]]
    if sys.platform != "win32":
        cmd += ["-D_GNU_SOURCE="]
    print("+", " ".join(cmd))
    subprocess.run(cmd, check=True)
    with tempfile.TemporaryDirectory() as tmp:
        r = subprocess.run([str(exe), tmp, str(HERE / "hooks.txt")])
    return r.returncode


def wait_portfile(path, proc, what):
    import time
    for _ in range(400):
        if path.exists() and path.read_text():
            return
        if proc.poll() is not None:
            break
        time.sleep(0.05)
    raise RuntimeError(f"{what} did not start")


def test_common(zig):
    """MKWMP's tests of the vendored modules (tests/common/, vendor_mkwmp.py), built for the host and run: each
    against fakes on 127.0.0.1 or files in a temporary folder, never a real server. Returns the failures."""
    import os
    sys.dont_write_bytecode = True
    sys.path.insert(0, str(HERE))
    import vendor_mkwmp
    host = "windows" if sys.platform == "win32" else "linux"
    libs = COMMON_PLAT[host][1]
    out_dir = BUILD / "test-common"
    out_dir.mkdir(parents=True, exist_ok=True)
    ext = ".exe" if host == "windows" else ""
    sfx = "win" if host == "windows" else "posix"
    # name: the modules it tests, with the platform files they call (as MKWMP's own test builds)
    suites = {
        "test_zipw": ["common/zipw.c", "common/updater/upd_zip.c"],
        "test_update": ["common/updater/upd_semver.c"],
        "test_bugreport": ["common/online/bugreport.c", "common/zipw.c", "common/updater/upd_zip.c",
                           f"common/plat_{sfx}.c", f"common/plat_files_{sfx}.c", f"common/plat_secret_{sfx}.c"],
        "test_servers": ["common/online/core.c", "common/online/servers.c", f"common/plat_{sfx}.c",
                         f"common/plat_http_{sfx}.c"],
    }
    passed, failed = [], []
    for name, srcs in suites.items():
        exe = out_dir / (name + ext)
        cmd = [zig, "cc", "-O1", "-g", *WARN, *(["-D_GNU_SOURCE="] if host == "linux" else []), "-o", str(exe),
               str(COMMON_TESTS / (name + ".c")),
               *[str(SRC / s) for s in srcs], *(libs if any("plat" in s for s in srcs) else [])]
        print("+", " ".join(cmd), flush=True)
        if subprocess.run(cmd).returncode:
            failed.append(name + " (build)")
            continue
        with tempfile.TemporaryDirectory() as tmp:
            env = dict(os.environ, NO_PROXY="127.0.0.1", no_proxy="127.0.0.1", TEMP=tmp, TMP=tmp, TMPDIR=tmp,
                       SFMP_DATA_DIR=str(pathlib.Path(tmp) / "env-data"))
            fakes = []
            try:
                args = [tmp]
                if name == "test_bugreport":
                    args = []   # it makes its own folder under TEMP
                if name == "test_servers":   # two fake beholders with their servers: 7 servers 60 ms apart, 60 at once
                    files = []
                    for tag, n, gap in (("a", 7, 60), ("b", 60, 0)):
                        pf = pathlib.Path(tmp) / f"ports-{tag}"
                        fakes.append(subprocess.Popen([sys.executable, "-I", str(COMMON_TESTS / "fake_beholder.py"),
                                                       str(pf), str(n), str(gap)]))
                        files.append(pf)
                    for pf, proc in zip(files, fakes):
                        wait_portfile(pf, proc, "tests/common/fake_beholder.py")
                    work = pathlib.Path(tmp) / "work"
                    work.mkdir()
                    args = [str(files[0]), str(files[1]), str(work)]
                print("+", exe, *args, flush=True)
                code = subprocess.run([str(exe), *args], env=env).returncode
            except RuntimeError as e:
                print(f"{name}: {e}", flush=True)
                code = 1
            finally:
                for f in fakes:
                    f.kill()
                    f.wait()
        (passed if code == 0 else failed).append(name)
    for what, why in vendor_mkwmp.SKIPPED:
        print(f"skipped: {what}: {why}", flush=True)
    print(f"test-common: {len(passed)} passed ({', '.join(passed)}), {len(failed)} failed"
          f"{' (' + ', '.join(failed) + ')' if failed else ''}, {len(vendor_mkwmp.SKIPPED)} skipped", flush=True)
    return len(failed)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--zig")
    ap.add_argument("--target", default="windows", choices=["windows", "linux", "all"])
    ap.add_argument("--package", action="store_true")
    ap.add_argument("--install", metavar="GAMEDIR")
    ap.add_argument("--debug", action="store_true")
    ap.add_argument("--test", action="store_true", help="the plugin's tests and --test-common")
    ap.add_argument("--test-common", action="store_true", help="MKWMP's tests of the vendored modules (tests/common/)")
    args = ap.parse_args()
    zig = zig_path(args.zig)
    if args.test or args.test_common:
        failures = 0
        if args.test:
            code = test(zig)
            print(f"test_plugin: {'OK' if code == 0 else f'failed ({code})'}", flush=True)
            failures += code != 0
        failures += test_common(zig)
        sys.exit(1 if failures else 0)
    for t in (["windows", "linux"] if args.target == "all" else [args.target]):
        build(zig, t, args.debug)
    mod = stage()
    if args.package:
        package(mod)
    if args.install:
        dest = pathlib.Path(args.install) / "mods" / MOD_ID
        shutil.copytree(mod, dest, dirs_exist_ok=True)
        print("installed", dest)


if __name__ == "__main__":
    main()
