#!/usr/bin/env python3
"""Build the StarFoxMP mod for SpaceAnimalsRecomp with zig cc.

    python native/build_plugin.py [--target windows|linux|all] [--package] [--install GAMEDIR] [--debug]
    python native/build_plugin.py --test

Writes native/build/mods/starfoxmp/ (mod.json, hooks.txt, plugin/starfoxmp.dll|.so) and, with --package,
native/build/starfoxmp-mod-<version>.zip, which extracts into SpaceAnimalsRecomp's mods folder. --install copies the mod
folder into <GAMEDIR>/mods/. --test builds and runs the tests against a fake runtime (tests/test_plugin.c).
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
SOURCES = ["plugin.c", "config.c", "log.c", "hostmap.c", "nettrace.c", "online.c"]
DEFAULT_ZIG = pathlib.Path.home() / "tools" / "zig-x86_64-windows-0.15.2" / "zig.exe"
TARGETS = {"windows": ("x86_64-windows-gnu", f"{MOD_ID}.dll"), "linux": ("x86_64-linux-gnu.2.34", f"lib{MOD_ID}.so")}
WARN = ["-Wall", "-Wextra", "-Werror", "-std=c11"]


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
    cmd = [zig, "cc", "-target", triple, "-shared", "-fvisibility=hidden", "-O0" if debug else "-O2", "-g" if debug else "-s",
           *WARN, f'-DSFMP_VERSION="{version()}"', "-o", str(out), *[str(SRC / s) for s in SOURCES]]
    if target == "linux":
        cmd += ["-fPIC", "-lpthread"]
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
           *[str(SRC / s) for s in SOURCES]]
    print("+", " ".join(cmd))
    subprocess.run(cmd, check=True)
    with tempfile.TemporaryDirectory() as tmp:
        r = subprocess.run([str(exe), tmp])
    sys.exit(r.returncode)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--zig")
    ap.add_argument("--target", default="windows", choices=["windows", "linux", "all"])
    ap.add_argument("--package", action="store_true")
    ap.add_argument("--install", metavar="GAMEDIR")
    ap.add_argument("--debug", action="store_true")
    ap.add_argument("--test", action="store_true")
    args = ap.parse_args()
    zig = zig_path(args.zig)
    if args.test:
        test(zig)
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
