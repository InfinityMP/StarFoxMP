#!/usr/bin/env python3
"""Build the StarFoxMP mod for SpaceAnimalsRecomp with zig cc.

    python native/build_plugin.py [--target windows|linux|all] [--package] [--install GAMEDIR] [--debug] [--dev-key PUB]
    python native/build_plugin.py --test | --test-common | --test-updater

Writes native/build/mods/starfoxmp/ (mod.json, hooks.txt, plugin/starfoxmp.dll|.so, and the mod's updater:
starfoxmp-updater.exe, or starfoxmp-updater with starfoxmp-updater.sh on Linux) and, with --package,
native/build/starfoxmp-mod-<version>.zip, which extracts into SpaceAnimalsRecomp's mods folder and is the asset the
updater downloads. --install copies the mod folder into <GAMEDIR>/mods/. --test builds and runs the tests against a fake
runtime (tests/test_plugin.c), then --test-common: MKWMP's tests of the modules vendored into src/common/ (tests/common/,
both by vendor_mkwmp.py), then --test-updater: an update from a fake release on 127.0.0.1 (tests/test_updater.py).

The updater accepts a release signed with the key in tools/release/release-key.pub (tools/release/sign.py says where
its private half lives). Without that file it accepts none. --dev-key PUB adds a second key, for a trial against
tools/dev/fake_release.py: never in a package.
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
SOURCES = ["plugin.c", "config.c", "log.c", "prof.c", "hostmap.c", "nettrace.c", "online.c", "netsock.c", "sdkcrypto.c", "fiber.c", "features.c",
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
# the mod's updater, a program of its own in the mod's folder (src/common/updater/updater.c says what it does). Windows:
# of the window subsystem (no console flashes when the mod starts it). Linux: static, started by starfoxmp-updater.sh
# (the name online/update.c looks for there).
UPDATER = ["common/updater/updater.c", "common/updater/upd_crypto.c", "common/updater/upd_zip.c", "common/updater/upd_semver.c"]
UPDATER_LIBS_WIN = ["-lwinhttp", "-lshell32", "-luser32", "-lgdi32", "-lntdll"]
UPDATER_TARGETS = {"windows": ("x86_64-windows-gnu", "starfoxmp-updater.exe", ["-Wl,--subsystem,windows"] + UPDATER_LIBS_WIN),
                   "linux": ("x86_64-linux-musl", "starfoxmp-updater", ["-static"])}
UPDATER_SH = HERE / "package" / "starfoxmp-updater.sh"
# updater.c keeps MKWMP's code for mkw-recomp's runtime, which StarFoxMP's hook leaves without a caller
UPDATER_WARN = ["-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-Wno-unused-const-variable"]   # GNU C, as MKWMP's
RELEASE_PUB = ROOT / "tools" / "release" / "release-key.pub"
VERSION_AS = None   # tools/dev/fake_release.py: the mod built as another version (with BUILD elsewhere)


def zig_path(arg):
    z = arg or shutil.which("zig") or str(DEFAULT_ZIG)
    if not pathlib.Path(z).exists() and not shutil.which(z):
        sys.exit(f"zig not found ({z}); pass --zig")
    return z


def version():
    return VERSION_AS or (ROOT / "VERSION").read_text().strip()


def read_key(path):
    """The public key of a .pub file: its first line that is not a comment, "kid:base64url". None without the file."""
    path = pathlib.Path(path)
    if not path.exists():
        return None
    for line in path.read_text().splitlines():
        line = line.strip()
        if line and not line.startswith("#"):
            if not all(c.isalnum() or c in ":-_" for c in line) or ":" not in line:
                sys.exit(f"{path}: not a public key (kid:base64url): {line!r}")
            return line
    return None


def updater_command(zig, out, triple, extra, release_key, test_key=None):
    """zig's command for the updater: release_key is the key it accepts (None: none), test_key a second one (a test
    or a dev build: UPDATER_TEST_KEY, which also lets a test fail a step and hide the window)."""
    cmd = [zig, "cc", *(["-target", triple] if triple else []), "-O2", "-s", *UPDATER_WARN]
    if release_key:
        cmd.append(f'-DUPDATER_RELEASE_KEY="{release_key}"')
    if test_key:
        cmd.append(f'-DUPDATER_TEST_KEY="{test_key}"')
    return cmd + ["-o", str(out), *[str(SRC / s) for s in UPDATER], *extra]


def build_updater(zig, target, dev_key=None):
    """The updater into the mod's folder, as it ships: with the release key, and a dev key only when asked."""
    triple, name, extra = UPDATER_TARGETS[target]
    mod = BUILD / "mods" / MOD_ID
    mod.mkdir(parents=True, exist_ok=True)
    key = read_key(RELEASE_PUB)
    if not key:
        print(f"WARNING: no {RELEASE_PUB.relative_to(ROOT).as_posix()}: this updater accepts no release "
              f"(tools/release/sign.py keygen)", flush=True)
    if dev_key:
        print(f"NOTE: this updater also accepts the dev key {dev_key.split(':')[0]}: not for a release", flush=True)
    cmd = updater_command(zig, mod / name, triple, extra, key, dev_key)
    print("+", " ".join(cmd))
    subprocess.run(cmd, check=True)
    for junk in mod.glob("*.pdb"):
        junk.unlink()
    if target == "linux":
        (mod / UPDATER_SH.name).write_bytes(UPDATER_SH.read_bytes().replace(b"\r\n", b"\n"))
    print("built", mod / name, (mod / name).stat().st_size, "bytes")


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
    """starfoxmp-mod-<version>.zip: the mod's folder under starfoxmp/, each file with a Unix mode (the updater on Linux
    keeps it: its program and its script can be run)."""
    zpath = BUILD / f"{MOD_ID}-mod-{version()}.zip"
    runs = {"starfoxmp-updater", UPDATER_SH.name}
    with zipfile.ZipFile(zpath, "w", zipfile.ZIP_DEFLATED) as z:
        for f in sorted(mod.rglob("*")):
            if f.is_file():
                info = zipfile.ZipInfo.from_file(f, f"{MOD_ID}/{f.relative_to(mod).as_posix()}")
                info.compress_type = zipfile.ZIP_DEFLATED
                info.create_system = 3
                info.external_attr = (0o100000 | (0o755 if f.name in runs or f.suffix == ".so" else 0o644)) << 16
                z.writestr(info, f.read_bytes())
    print("packaged", zpath)
    return zpath


def make(zig, targets, debug=False, dev_key=None):
    """The mod's folder for the targets: the plugin, the updater, mod.json and hooks.txt. Returns it."""
    mod = BUILD / "mods" / MOD_ID
    if mod.exists():
        shutil.rmtree(mod)   # nothing of an earlier build (another target's library, another version's updater)
    for t in targets:
        build(zig, t, debug)
        build_updater(zig, t, dev_key)
    return stage()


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


def test_updater(zig):
    """An update from end to end, never GitHub (tests/test_updater.py): a fake release on 127.0.0.1 signed with the
    tests' key, a fake game that runs online/update.c (tests/test_update_game.c), and the updater as a test build
    (the tests' key added) and as it ships (a release key only). Returns the script's exit code."""
    sys.dont_write_bytecode = True
    sys.path.insert(0, str(HERE / "tests"))
    import test_updater as tu
    host = "windows" if sys.platform == "win32" else "linux"
    ext = ".exe" if host == "windows" else ""
    sfx = "win" if host == "windows" else "posix"
    out_dir = BUILD / "test-updater"
    out_dir.mkdir(parents=True, exist_ok=True)
    extra = UPDATER_LIBS_WIN if host == "windows" else []
    built = {"updater": out_dir / ("updater-test" + ext), "shipped": out_dir / ("updater-shipped" + ext),
             "game": out_dir / ("update-game" + ext)}
    cmds = [updater_command(zig, built["updater"], None, extra, tu.key_entry("release"), tu.key_entry("test")),
            updater_command(zig, built["shipped"], None, extra, tu.key_entry("release")),
            [zig, "cc", "-O1", "-g", *WARN, *(["-D_GNU_SOURCE="] if host == "linux" else []), "-o", str(built["game"]),
             str(HERE / "tests" / "test_update_game.c"),
             *[str(SRC / s) for s in ["common/online/update.c", "common/online/core.c", "common/online/nx_json.c",
                                      "common/updater/upd_semver.c", f"common/plat_{sfx}.c", f"common/plat_http_{sfx}.c",
                                      f"common/plat_files_{sfx}.c", f"common/plat_secret_{sfx}.c"]],
             *COMMON_PLAT[host][1]]]
    for cmd in cmds:
        print("+", " ".join(cmd), flush=True)
        if subprocess.run(cmd).returncode:
            return 1
    with tempfile.TemporaryDirectory() as tmp:
        env = dict(__import__("os").environ, NO_PROXY="127.0.0.1", no_proxy="127.0.0.1", TEMP=tmp, TMP=tmp, TMPDIR=tmp)
        cmd = [sys.executable, "-I", str(HERE / "tests" / "test_updater.py"), "--updater", str(built["updater"]),
               "--shipped", str(built["shipped"]), "--game", str(built["game"]), "--work", tmp]
        if host == "linux":
            cmd += ["--sh", str(UPDATER_SH)]
        print("+", " ".join(cmd), flush=True)
        return subprocess.run(cmd, env=env).returncode


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--zig")
    ap.add_argument("--target", default="windows", choices=["windows", "linux", "all"])
    ap.add_argument("--package", action="store_true")
    ap.add_argument("--install", metavar="GAMEDIR")
    ap.add_argument("--debug", action="store_true")
    ap.add_argument("--dev-key", metavar="PUB", help="a public key file the updater accepts besides the release key "
                                                     "(a trial against tools/dev/fake_release.py; never with --package)")
    ap.add_argument("--test", action="store_true", help="the plugin's tests, --test-common and --test-updater")
    ap.add_argument("--test-common", action="store_true", help="MKWMP's tests of the vendored modules (tests/common/)")
    ap.add_argument("--test-updater", action="store_true", help="an update from a fake release on 127.0.0.1")
    args = ap.parse_args()
    zig = zig_path(args.zig)
    if args.test or args.test_common or args.test_updater:
        failures = 0
        if args.test:
            code = test(zig)
            print(f"test_plugin: {'OK' if code == 0 else f'failed ({code})'}", flush=True)
            failures += code != 0
        if args.test or args.test_common:
            failures += test_common(zig)
        if args.test or args.test_updater:
            code = test_updater(zig)
            print(f"test_updater: {'OK' if code == 0 else f'failed ({code})'}", flush=True)
            failures += code != 0
        sys.exit(1 if failures else 0)
    dev_key = None
    if args.dev_key:
        if args.package:
            sys.exit("--dev-key with --package: a package never carries a dev key")
        dev_key = read_key(args.dev_key) or sys.exit(f"{args.dev_key}: no public key there")
    mod = make(zig, ["windows", "linux"] if args.target == "all" else [args.target], args.debug, dev_key)
    if args.package:
        package(mod)
    if args.install:
        dest = pathlib.Path(args.install) / "mods" / MOD_ID
        shutil.copytree(mod, dest, dirs_exist_ok=True)
        print("installed", dest)


if __name__ == "__main__":
    main()
