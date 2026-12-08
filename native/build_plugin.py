#!/usr/bin/env python3
"""Build the StarFoxMP mod for SpaceAnimalsRecomp with zig cc.

    python native/build_plugin.py [--target windows|linux|all] [--package] [--install GAMEDIR] [--debug] [--dev-key PUB]
    python native/build_plugin.py --test

Writes native/build/mods/starfoxmp/ (mod.json, hooks.txt, plugin/starfoxmp.dll|.so, and the mod's updater:
starfoxmp-updater.exe, or starfoxmp-updater with starfoxmp-updater.sh on Linux) and, with --package,
native/build/starfoxmp-mod-<version>.zip, which extracts into SpaceAnimalsRecomp's mods folder and is the asset the
updater downloads. --install copies the mod folder into <GAMEDIR>/mods/. --test builds and runs the plugin's tests
against a fake runtime (tests/test_plugin.c) and a fake seat server on 127.0.0.1.

The mod's game-independent modules are the NPLN mod core's (npln/mod-core, a git submodule: `git submodule update
--init`), built here as StarFoxMP (PRODUCT). Its own tests are run there: python npln/mod-core/modcore.py --test.

The updater accepts a release signed with the key in tools/release/release-key.pub (tools/release/sign.py says where
its private half lives). Without that file it accepts none. --dev-key PUB adds a second key, for a trial against
tools/dev/fake_release.py: never in a package.
Needs Zig 0.15 (--zig PATH, else zig on PATH, else ~/tools/zig-x86_64-windows-0.15.2/zig.exe).
"""
import argparse
import json
import os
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
CORE_DIR = ROOT / "npln" / "mod-core"
if not (CORE_DIR / "modcore.py").exists():
    sys.exit("npln/mod-core is not here: git submodule update --init")
sys.dont_write_bytecode = True
sys.path.insert(0, str(CORE_DIR))
import modcore  # noqa: E402

MOD_ID = "starfoxmp"
# StarFoxMP's names in the mod core (npln/mod-core/src/product.h)
PRODUCT = modcore.product_defines(id=MOD_ID, name="StarFoxMP", repo="InfinityMP/starfoxmp", env="SFMP",
                                  runtime="SpaceAnimalsRecomp")
SOURCES = ["plugin.c", "config.c", "log.c", "prof.c", "hostmap.c", "nettrace.c", "online.c", "netsock.c", "sdkcrypto.c", "fiber.c", "features.c",
           "autopilot.c", "seat.c", "invite.c", "invite_ui.c", "chat.c", "ui.c", "ui_online.c", "core_host.c"]
TARGETS = {"windows": ("x86_64-windows-gnu", f"{MOD_ID}.dll"), "linux": ("x86_64-linux-gnu.2.34", f"lib{MOD_ID}.so")}
WARN = ["-Wall", "-Wextra", "-Werror", "-std=c11"]
INCLUDE = ["-I", str(modcore.SRC)]
RELEASE_PUB = ROOT / "tools" / "release" / "release-key.pub"
VERSION_AS = None   # tools/dev/fake_release.py: the mod built as another version (with BUILD elsewhere)


def core_sources(target):
    """The mod core's modules and their platform layer for a target, and what they link."""
    plat, libs = modcore.PLAT[target]
    return [str(modcore.SRC / s) for s in modcore.SOURCES + plat], libs


def zig_path(arg):
    return modcore.zig_path(arg)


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


def build_updater(zig, target, dev_key=None):
    """The updater into the mod's folder, as it ships: with the release key, and a dev key only when asked."""
    triple, ext, extra = modcore.UPDATER_TARGETS[target]
    name = f"{MOD_ID}-updater{ext}"
    mod = BUILD / "mods" / MOD_ID
    mod.mkdir(parents=True, exist_ok=True)
    key = read_key(RELEASE_PUB)
    if not key:
        print(f"WARNING: no {RELEASE_PUB.relative_to(ROOT).as_posix()}: this updater accepts no release "
              f"(tools/release/sign.py keygen)", flush=True)
    if dev_key:
        print(f"NOTE: this updater also accepts the dev key {dev_key.split(':')[0]}: not for a release", flush=True)
    cmd = modcore.updater_command(zig, mod / name, triple, extra, PRODUCT, key, dev_key)
    print("+", " ".join(cmd))
    subprocess.run(cmd, check=True)
    for junk in mod.glob("*.pdb"):
        junk.unlink()
    if target == "linux":   # the script online/update.c starts there
        (mod / f"{MOD_ID}-updater.sh").write_bytes(modcore.UPDATER_SH.read_bytes().replace(b"\r\n", b"\n"))
    print("built", mod / name, (mod / name).stat().st_size, "bytes")


def build(zig, target, debug):
    triple, name = TARGETS[target]
    out_dir = BUILD / "mods" / MOD_ID / "plugin"
    out_dir.mkdir(parents=True, exist_ok=True)
    out = out_dir / name
    core, libs = core_sources(target)
    cmd = [zig, "cc", "-target", triple, "-shared", "-fvisibility=hidden", "-O0" if debug else "-O2", "-g" if debug else "-s",
           *WARN, *INCLUDE, *PRODUCT, f'-DSFMP_VERSION="{version()}"', "-o", str(out), *[str(SRC / s) for s in SOURCES], *core]
    if target == "linux":
        # -D_GNU_SOURCE: -std=c11 hides POSIX (pthread rwlocks, clock_gettime, nanosleep...) that the mod core uses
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
    runs = {f"{MOD_ID}-updater", f"{MOD_ID}-updater.sh"}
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
    core, libs = core_sources(modcore.host())
    cmd = [zig, "cc", "-O1", "-g", *WARN, *INCLUDE, *PRODUCT, "-DSFMP_TESTING", "-o", str(exe), str(HERE / "tests" / "test_plugin.c"),
           *[str(SRC / s) for s in SOURCES], *core, *libs]
    if sys.platform != "win32":
        cmd += ["-D_GNU_SOURCE="]
    print("+", " ".join(cmd))
    subprocess.run(cmd, check=True)
    with tempfile.TemporaryDirectory() as tmp, tempfile.TemporaryDirectory() as side:
        # the account's pages talk to a fake seat server on 127.0.0.1 (the mod core's tests/fake_seat.py)
        portfile = pathlib.Path(side) / "port-seat"
        seat = subprocess.Popen([sys.executable, "-I", str(modcore.TESTS / "fake_seat.py"), str(portfile)])
        try:
            modcore.wait_portfile(portfile, seat, "fake_seat.py")
            env = dict(os.environ, NO_PROXY="127.0.0.1", no_proxy="127.0.0.1")
            r = subprocess.run([str(exe), tmp, str(HERE / "hooks.txt"), str(portfile)], env=env)
        finally:
            seat.kill()
            seat.wait()
    return r.returncode


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--zig")
    ap.add_argument("--target", default="windows", choices=["windows", "linux", "all"])
    ap.add_argument("--package", action="store_true")
    ap.add_argument("--install", metavar="GAMEDIR")
    ap.add_argument("--debug", action="store_true")
    ap.add_argument("--dev-key", metavar="PUB", help="a public key file the updater accepts besides the release key "
                                                     "(a trial against tools/dev/fake_release.py; never with --package)")
    ap.add_argument("--test", action="store_true", help="the plugin's tests")
    args = ap.parse_args()
    zig = zig_path(args.zig)
    if args.test:
        code = test(zig)
        print(f"test_plugin: {'OK' if code == 0 else f'failed ({code})'}", flush=True)
        sys.exit(1 if code else 0)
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
