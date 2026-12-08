#!/usr/bin/env python3
"""Build a StarFoxMP release: the mod's package and its signed list. Nothing is uploaded.

    python tools/release/release.py [--key KEYFILE] [--zig PATH] [--skip-tests] [--allow-dirty]

The version is VERSION's: X.Y.Z is a stable release (tag vX.Y.Z), X.Y.Z-rc.N a test version for the Alpha channel
(tag alpha-vX.Y.Z-rc.N, a GitHub prerelease). Anything else is refused.

What it does:
  1. checks the key: the private file (--key, else SFMP_RELEASE_KEY, else ~/.starfoxmp/release-ed25519.key; never a
     file inside this repository) must be the private half of tools/release/release-key.pub, the key the updater is
     built with (tools/release/sign.py keygen makes both);
  2. runs the tests (native/build_plugin.py --test, and the mod core's: npln/mod-core/modcore.py --test);
  3. builds the mod for Windows and Linux and packages it (native/build_plugin.py --target all --package);
  4. writes native/build/release/<tag>/: starfoxmp-mod-<version>.zip, SHA256SUMS, SHA256SUMS.sig;
  5. has the updater it just built check that list (starfoxmp-updater --verify-sums): what players have installed
     will accept this release, or this script stops;
  6. prints the gh command that publishes those three assets. It does not run it.

The three assets are the whole release: online/update.c offers a release for Install only when it has all three
under exactly these names, and the updater downloads them from the release's tag.
"""
import argparse
import os
import pathlib
import re
import shutil
import subprocess
import sys

sys.dont_write_bytecode = True
HERE = pathlib.Path(__file__).resolve().parent
REPO = HERE.parent.parent
sys.path.insert(0, str(HERE))
import sign  # noqa: E402

BUILD = REPO / "native" / "build"
GITHUB = "InfinityMP/starfoxmp"


def run(cmd, **kw):
    print("+", " ".join(str(c) for c in cmd), flush=True)
    return subprocess.run([str(c) for c in cmd], **kw)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--key", help="the release key's private file (default: SFMP_RELEASE_KEY, else ~/.starfoxmp/release-ed25519.key)")
    ap.add_argument("--zig")
    ap.add_argument("--skip-tests", action="store_true")
    ap.add_argument("--allow-dirty", action="store_true", help="build from a working tree with changes that are not committed")
    args = ap.parse_args()

    version = (REPO / "VERSION").read_text().strip()
    if not re.fullmatch(r"(0|[1-9]\d*)\.(0|[1-9]\d*)\.(0|[1-9]\d*)(-rc\.[1-9]\d*)?", version):
        sys.exit(f"release.py: VERSION is {version!r}: a release is X.Y.Z, a test version X.Y.Z-rc.N")
    rc = "-rc." in version
    tag = ("alpha-v" if rc else "v") + version

    pub = sign.read_pub()
    if not pub:
        sys.exit("release.py: no tools/release/release-key.pub: make the release key once with\n"
                 "    python tools/release/sign.py keygen --pub tools/release/release-key.pub\n"
                 "and commit that file (the public half). The private half stays in ~/.starfoxmp/.")
    key_file = pathlib.Path(args.key or os.environ.get("SFMP_RELEASE_KEY") or sign.DEFAULT_KEY).expanduser()
    if key_file.resolve().is_relative_to(REPO):
        sys.exit(f"release.py: {key_file} is inside the repository: the release key is never there")
    if not key_file.exists():
        sys.exit(f"release.py: no release key at {key_file} (--key, or SFMP_RELEASE_KEY)")
    seed = sign.load_seed(key_file)
    if sign.key_entry(seed, pub.split(":")[0]) != pub:
        sys.exit(f"release.py: {key_file} is not the private half of tools/release/release-key.pub ({pub.split(':')[0]}): "
                 f"no installed updater would accept what it signs")

    dirty = subprocess.run([shutil.which("git") or "git", "-C", str(REPO), "status", "--porcelain"], capture_output=True, text=True).stdout.strip()
    if dirty and not args.allow_dirty:
        sys.exit("release.py: the working tree has changes that are not committed (--allow-dirty builds anyway):\n" + dirty)

    build = [sys.executable, REPO / "native" / "build_plugin.py"] + (["--zig", args.zig] if args.zig else [])
    core = [sys.executable, REPO / "npln" / "mod-core" / "modcore.py"] + (["--zig", args.zig] if args.zig else [])
    if not core[1].exists():
        sys.exit("release.py: npln/ is empty: git submodule update --init")
    if not args.skip_tests and (run(build + ["--test"]).returncode or run(core + ["--test"]).returncode):
        sys.exit("release.py: the tests fail: no release")
    if run(build + ["--target", "all", "--package"]).returncode:
        sys.exit("release.py: the build failed")

    out = BUILD / "release" / tag
    if out.exists():
        shutil.rmtree(out)
    out.mkdir(parents=True)
    zip_name = f"starfoxmp-mod-{version}.zip"
    shutil.copy2(BUILD / zip_name, out / zip_name)
    print(sign.write_sums(version, seed, [out / zip_name]).decode(), end="")

    # the updater as players get it must take this list: the key it was built with, the version, the format
    updater = BUILD / "mods" / "starfoxmp" / ("starfoxmp-updater.exe" if sys.platform == "win32" else "starfoxmp-updater")
    r = run([updater, "--verify-sums", out / "SHA256SUMS", out / "SHA256SUMS.sig", version], capture_output=True, text=True)
    if r.returncode or r.stdout.strip() != "verified":
        sys.exit(f"release.py: the built updater does not accept the signed list ({r.stdout.strip() or r.returncode}): no release")
    print("the built updater accepts the signed list")

    notes = HERE / "notes.md"
    print(f"\nStarFoxMP {version} is in {out}:")
    for f in sorted(out.iterdir()):
        print(f"  {f.name}  {f.stat().st_size} bytes")
    print("\nTo publish it (after the commit of this version is pushed):")
    print(f"  gh release create {tag} --repo {GITHUB} --title \"StarFoxMP {version}\" "
          + (f"--notes-file {notes.relative_to(REPO).as_posix()} " if notes.exists() else "--generate-notes ")
          + ("--prerelease --latest=false " if rc else "--latest ")
          + " ".join(f'"{out / n}"' for n in (zip_name, "SHA256SUMS", "SHA256SUMS.sig")))


if __name__ == "__main__":
    main()
