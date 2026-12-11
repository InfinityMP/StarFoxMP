#!/usr/bin/env python3
"""Build a SpaceAnimalsMP release: the mod's package and the list of its hashes. Nothing is uploaded.

    python tools/release/release.py [--zig PATH] [--skip-tests] [--allow-dirty] [--key KEYFILE]
    python tools/release/release.py --sign FOLDER --key KEYFILE

.github/workflows/release.yml runs the first form for a pushed tag and attaches what it writes to a draft release.

The version is VERSION's: X.Y.Z is a stable release (tag vX.Y.Z), X.Y.Z-rc.N a test version for the Alpha channel
(tag alpha-vX.Y.Z-rc.N, a GitHub prerelease). Anything else is refused.

What the first form does:
  1. runs the tests (native/build_plugin.py --test, and the mod core's: npln/mod-core/modcore.py --test);
  2. builds the mod for Windows and Linux and packages it (native/build_plugin.py --target all --package);
  3. writes native/build/release/<tag>/: starfoxmp-mod-<version>.zip and SHA256SUMS ("# starfoxmp <version>", then
     "<sha256>  <name>" per asset: npln/mod-core/src/updater/upd_crypto.c reads it);
  4. has the updater it just built check that list (--verify-sums) and install the release from that folder into an
     empty trial install: what players get will take this release, or this script stops.

The two assets are the whole release: the mod offers a release for Install when it has both under exactly these
names, and the updater downloads them from the release's tag and checks the zip's SHA-256 against the list.

The signature (--key, --sign). SpaceAnimalsMP's releases are not signed, but the mods up to 0.2.0 were built with a release
key: they offer a release for Install only when it also has SHA256SUMS.sig, that key's signature of SHA256SUMS, and
say "install it by hand" of one without. For as long as those installs should update by themselves, add that asset:
--sign FOLDER writes it beside a release's SHA256SUMS and zip as they were published (downloaded from the release:
a build of yours is not byte for byte the workflow's), and --key with the first form writes it for a local build.
KEYFILE is the private half of that key (never a file inside this repository); any other key is refused, since no
installed updater would take its signature.
"""
import argparse
import hashlib
import json
import pathlib
import re
import shutil
import subprocess
import sys
import tempfile
import zipfile

sys.dont_write_bytecode = True
HERE = pathlib.Path(__file__).resolve().parent
REPO = HERE.parent.parent
sys.path.insert(0, str(REPO / "npln" / "mod-core" / "tools"))

BUILD = REPO / "native" / "build"
GITHUB = "InfinityMP/SpaceAnimalsMP"
PRODUCT = "starfoxmp"
VERSION_RULE = r"(0|[1-9]\d*)\.(0|[1-9]\d*)\.(0|[1-9]\d*)(-rc\.[1-9]\d*)?"
# the public half of the key the updaters of 0.1.0 to 0.2.0 were built with: what --key and --sign must sign as
OLD_KEY = "release1:yXy0jZsJa64js0ts3Vtlm3FAsUfk7zO0K3zfzEGO6Bg"


def run(cmd, **kw):
    print("+", " ".join(str(c) for c in cmd), flush=True)
    return subprocess.run([str(c) for c in cmd], **kw)


def tag_of(version):
    if not re.fullmatch(VERSION_RULE, version):
        sys.exit(f"release.py: the version is {version!r}: a release is X.Y.Z, a test version X.Y.Z-rc.N")
    return ("alpha-v" if "-rc." in version else "v") + version


def signing():
    if not (REPO / "npln" / "mod-core" / "tools" / "signing.py").exists():
        sys.exit("release.py: npln/ is empty: git submodule update --init")
    import signing
    return signing


def load_key(path):
    """The seed of the old release key in the file at path; exits for any other."""
    key_file = pathlib.Path(path).expanduser()
    if key_file.resolve().is_relative_to(REPO):
        sys.exit(f"release.py: {key_file} is inside the repository: the release key is never there")
    if not key_file.exists():
        sys.exit(f"release.py: no release key at {key_file}")
    seed = signing().load_seed(key_file)
    if signing().key_entry(seed, OLD_KEY.split(":")[0]) != OLD_KEY:
        sys.exit(f"release.py: {key_file} is not the private half of {OLD_KEY}: no installed updater would accept what it signs")
    return seed


def sign_folder(folder, seed):
    """SHA256SUMS.sig beside a release's SHA256SUMS, after checking that the list is that folder's. Returns the version."""
    s = signing()
    folder = pathlib.Path(folder)
    sums = (folder / "SHA256SUMS").read_bytes() if (folder / "SHA256SUMS").is_file() else sys.exit(f"release.py: no SHA256SUMS in {folder}")
    lines = sums.decode().splitlines()
    head = re.fullmatch(rf"# {PRODUCT} ({VERSION_RULE})", lines[0] if lines else "")
    if not head or b"\r" in sums:
        sys.exit(f"release.py: {folder / 'SHA256SUMS'} is not a SpaceAnimalsMP release's list")
    version, zip_name = head.group(1), f"{PRODUCT}-mod-{head.group(1)}.zip"
    listed = dict(reversed(line.split("  ", 1)) for line in lines[1:] if line.strip())
    if zip_name not in listed:
        sys.exit(f"release.py: the list does not name {zip_name}")
    for name, want in listed.items():
        f = folder / name
        if not f.is_file() or hashlib.sha256(f.read_bytes()).hexdigest() != want.lower():
            sys.exit(f"release.py: {f} is not the file the list names: nothing signed")
    (folder / "SHA256SUMS.sig").write_bytes((s.b64url(s.sign(sums, seed)) + "\n").encode())
    print(f"signed: {folder / 'SHA256SUMS.sig'} ({OLD_KEY.split(':')[0]}, for {version})")
    return version


def trial_install(updater, out, version, zip_name):
    """The built updater installs the release from its folder over an empty install: every file of the package."""
    with tempfile.TemporaryDirectory() as tmp:
        mod = pathlib.Path(tmp) / "Game" / "mods" / PRODUCT
        mod.mkdir(parents=True)
        (mod / "mod.json").write_text(json.dumps({"id": PRODUCT, "version": "0.0.0"}) + "\n")
        r = run([updater, "--version", version, "--source", out, "--mod-dir", mod, "--quiet"])
        log = mod.parent.parent / f".{PRODUCT}-update" / "updater.log"
        with zipfile.ZipFile(out / zip_name) as z:
            want = {n[len(PRODUCT) + 1:]: z.read(n) for n in z.namelist() if not n.endswith("/")}
        have = {p.relative_to(mod).as_posix(): p.read_bytes() for p in mod.rglob("*") if p.is_file()}
        if r.returncode or have != want:
            print(log.read_text(errors="replace") if log.exists() else "(no updater.log)")
            sys.exit(f"release.py: the built updater does not install this release (exit {r.returncode}): no release")
    print(f"the built updater installs the release: {len(want)} files")


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--zig")
    ap.add_argument("--skip-tests", action="store_true")
    ap.add_argument("--allow-dirty", action="store_true", help="build from a working tree with changes that are not committed")
    ap.add_argument("--key", metavar="KEYFILE", help="the old release key's private file: also write SHA256SUMS.sig, for the mods up to 0.2.0")
    ap.add_argument("--sign", metavar="FOLDER", help="only write SHA256SUMS.sig beside a published release's SHA256SUMS and zip (needs --key)")

    args = ap.parse_args()

    if args.sign:
        if not args.key:
            sys.exit("release.py: --sign needs --key")
        version = sign_folder(args.sign, load_key(args.key))
        print(f"\nTo add it to the release:\n  gh release upload {tag_of(version)} --repo {GITHUB} \"{pathlib.Path(args.sign) / 'SHA256SUMS.sig'}\"")
        return

    version = (REPO / "VERSION").read_text().strip()
    tag = tag_of(version)
    seed = load_key(args.key) if args.key else None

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
    zip_name = f"{PRODUCT}-mod-{version}.zip"
    shutil.copy2(BUILD / zip_name, out / zip_name)
    print(signing().write_sums(PRODUCT, version, None, [out / zip_name]).decode(), end="")

    # the updater as players get it must take this release: the list's format and version, then the package itself
    updater = BUILD / "mods" / PRODUCT / (f"{PRODUCT}-updater.exe" if sys.platform == "win32" else f"{PRODUCT}-updater")
    r = run([updater, "--verify-sums", out / "SHA256SUMS", version], capture_output=True, text=True)
    if r.returncode or r.stdout.strip() != "verified":
        sys.exit(f"release.py: the built updater does not accept the list ({r.stdout.strip() or r.returncode}): no release")
    print("the built updater accepts the list")
    trial_install(updater, out, version, zip_name)
    if seed:
        sign_folder(out, seed)

    print(f"\nSpaceAnimalsMP {version} is in {out}:")
    for f in sorted(out.iterdir()):
        print(f"  {f.name}  {f.stat().st_size} bytes")
    print(f"\nA release is published by its tag: git tag {tag} && git push origin {tag} (the Release workflow builds it again "
          f"and drafts the release).")


if __name__ == "__main__":
    main()
