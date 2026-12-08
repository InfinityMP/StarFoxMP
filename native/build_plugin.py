#!/usr/bin/env python3
"""Build the StarFoxMP mod for SpaceAnimalsRecomp with zig cc.

    python native/build_plugin.py [--target windows|linux|all] [--package] [--install GAMEDIR] [--debug] [--dev-key PUB]
    python native/build_plugin.py --test

Writes native/build/mods/starfoxmp/ (mod.json, hooks.txt, plugin/starfoxmp.dll|.so, i18n/<lang>.json, assets/, and the mod's updater:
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
import re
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
MOD_NAME = "StarFoxMP"
RUNTIME_NAME = "SpaceAnimalsRecomp"
# StarFoxMP's names in the mod core (npln/mod-core/src/product.h)
PRODUCT = modcore.product_defines(id=MOD_ID, name=MOD_NAME, repo="InfinityMP/starfoxmp", env="SFMP",
                                  runtime=RUNTIME_NAME)
SOURCES = ["plugin.c", "config.c", "log.c", "prof.c", "hostmap.c", "nettrace.c", "online.c", "netsock.c", "sdkcrypto.c", "fiber.c", "features.c",
           "autopilot.c", "seat.c", "invite.c", "invite_ui.c", "chat.c", "ui.c", "ui_online.c", "ui_friends.c", "ui_welcome.c", "stbi.c", "i18n.c", "core_host.c"]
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


# ---- the catalogs (sar_ui.h, "Languages") --------------------------------------------------------------------------
I18N = HERE / "package" / "i18n"
ASSETS = HERE / "package" / "assets"   # the pictures: mods/starfoxmp/assets/
# every menu language of the runtime: a catalog of another name is never read
LANGUAGES = ["en", "ja", "fr", "de", "it", "es", "nl", "pt", "pt-BR", "ru", "zh-Hans", "zh-Hant", "ko", "es-419", "ca", "gl",
             "eu", "pl", "tr", "uk", "th", "vi", "id", "ar", "hi"]
KEY_RULE = re.compile(r"[A-Za-z0-9._\-:/]{1,63}")
TEXT_MAX, FILE_MAX, ENTRIES_MAX = 4095, 1 << 20, 8192
C_STRING = r'"(?:[^"\\\n]|\\.)*"'
MOD_TEXT = re.compile(r'\bK(?:_EN)?\(\s*(%s)\s*,\s*((?:%s\s*)+)\)' % (C_STRING, C_STRING))
CORE_TEXT = re.compile(r'\bTR\(\s*(%s)\s*,\s*((?:(?:%s|NPLN_[A-Z_]+)\s*)+)\)' % (C_STRING, C_STRING))
HOLE = re.compile(r"\{[A-Za-z_][A-Za-z0-9_]*\}")
CONVERSION = re.compile(r"%(?:%|[-+ #0-9.hlzjt]*[A-Za-z])")
# Arabic Presentation Forms-A and -B (letters in a joined form, the lam-alef ligatures), and the private use areas
PRESENTATION = re.compile("[ﭐ-﷿ﹰ-﻿]")
PRIVATE_USE = re.compile("[-\U000F0000-\U000FFFFD\U00100000-\U0010FFFD]")
# the catalogs that are in a script of their own: its name, a letter of it
SCRIPTS = {"ar": ("Arabic", re.compile("[ء-يٮ-ۓ]")), "hi": ("Devanagari", re.compile("[ऄ-हक़-ॡ]"))}
CORE_NAMES = {"NPLN_PRODUCT_NAME": MOD_NAME, "NPLN_PRODUCT_ID": MOD_ID, "NPLN_RUNTIME_NAME": RUNTIME_NAME}


def c_text(literals, where):
    """The text of adjacent C string literals (and the mod core's name macros)."""
    out = []
    for part in re.findall(r"%s|NPLN_[A-Z_]+" % C_STRING, literals):
        if not part.startswith('"'):
            if part not in CORE_NAMES:
                sys.exit(f"{where}: {part} in a text: build_plugin.py does not know its value")
            out.append(CORE_NAMES[part])
            continue

        def escape(m):
            c = m.group(1)
            if c not in '"\\n\'':
                sys.exit(f"{where}: \\{c} in a text: write the character itself")
            return "\n" if c == "n" else c
        out.append(re.sub(r"\\(.)", escape, part[1:-1]))
    return "".join(out)


def source_texts():
    """({key: English}, the keys that are the mod core's): every text of the sources, as the catalogs name it."""
    texts, core = {}, set()
    files = [(f, MOD_TEXT, "") for f in sorted(SRC.glob("*.[ch]"))]
    files += [(f, CORE_TEXT, "npln.") for f in sorted(modcore.SRC.rglob("*.c"))]
    for path, pattern, prefix in files:
        # without the lines that are comments (their examples), line for line
        source = re.sub(r"(?m)^[ \t]*//.*$", "", path.read_text(encoding="utf-8"))
        for m in pattern.finditer(source):
            where = f"{path.name}:{source.count(chr(10), 0, m.start()) + 1}"
            key, text = prefix + c_text(m.group(1), where), c_text(m.group(2), where)
            if not KEY_RULE.fullmatch(key) or not (prefix or key.startswith("sfmp.")):
                sys.exit(f"{where}: {key!r} is no key of the mod's catalogs (sfmp.*, at most 63 of letters, digits and . _ - : /)")
            if texts.setdefault(key, text) != text:
                sys.exit(f"{where}: {key} has two English texts: {texts[key]!r} and {text!r}")
            if prefix:
                core.add(key)
    return texts, core


def read_catalog(path):
    raw = path.read_bytes()
    if len(raw) > FILE_MAX:
        sys.exit(f"{path.name}: {len(raw)} bytes, over the runtime's {FILE_MAX}")
    if raw.startswith(b"\xef\xbb\xbf"):
        sys.exit(f"{path.name}: starts with a byte order mark")

    def pairs(items):
        seen = {}
        for k, v in items:
            if k in seen:
                sys.exit(f"{path.name}: {k} is there twice")
            seen[k] = v
        return seen
    try:
        data = json.loads(raw.decode("utf-8"), object_pairs_hook=pairs)
    except (UnicodeDecodeError, ValueError) as e:
        sys.exit(f"{path.name}: not UTF-8 JSON: {e}")
    if not isinstance(data, dict) or not all(isinstance(v, str) for v in data.values()):
        sys.exit(f"{path.name}: not one flat object of strings")
    if len(data) > ENTRIES_MAX:
        sys.exit(f"{path.name}: {len(data)} entries, over the runtime's {ENTRIES_MAX}")
    return data


def check_catalogs():
    """Every catalog against the sources and the runtime's rules; exits with every fault named. Returns the languages
    there are, in the runtime's order."""
    texts, core = source_texts()
    faults = []
    names = sorted(p.name for p in I18N.glob("*")) if I18N.is_dir() else []
    for name in names:
        if not name.endswith(".json") or name[:-5] not in LANGUAGES:
            faults.append(f"{name}: not <lang>.json of a menu language of the runtime ({' '.join(LANGUAGES)})")
    if "en.json" not in names:
        sys.exit(f"{I18N}: no en.json")
    if faults:
        sys.exit("\n".join(faults))
    en = read_catalog(I18N / "en.json")
    for key in sorted(set(texts) - set(en)):
        faults.append(f"en.json: {key} is missing: {json.dumps(texts[key], ensure_ascii=False)}")
    for key in sorted(set(en) - set(texts)):
        faults.append(f"en.json: {key} is no text of the sources")
    for key, text in en.items():
        if key not in texts:
            continue
        if key not in core and text != texts[key]:
            faults.append(f"en.json: {key} is not the sources' text: {json.dumps(texts[key], ensure_ascii=False)}")
        if key in core and CONVERSION.findall(text) != CONVERSION.findall(texts[key]):
            faults.append(f"en.json: {key} does not have the conversions of the mod core's text: {texts[key]!r}")
    languages = [lang for lang in LANGUAGES if f"{lang}.json" in names]
    for lang in languages:
        catalog = en if lang == "en" else read_catalog(I18N / f"{lang}.json")
        for key in sorted(set(en) - set(catalog)):
            faults.append(f"{lang}.json: {key} is missing (\"\" for a text not translated yet)")
        for key in sorted(set(catalog) - set(en)):
            faults.append(f"{lang}.json: {key} is not in en.json")
        for key, text in catalog.items():
            if not KEY_RULE.fullmatch(key):
                faults.append(f"{lang}.json: {key!r} is no key")
            if len(text.encode("utf-8")) > TEXT_MAX:
                faults.append(f"{lang}.json: {key} is over {TEXT_MAX} bytes")
            if key not in en or (not text and lang != "en"):
                continue
            if not text:
                faults.append(f"en.json: {key} is empty")
            if sorted(HOLE.findall(text)) != sorted(HOLE.findall(en[key])):
                faults.append(f"{lang}.json: {key} does not have the places of the English text: {' '.join(HOLE.findall(en[key])) or 'none'}")
            if key in core and CONVERSION.findall(text) != CONVERSION.findall(en[key]):
                faults.append(f"{lang}.json: {key} does not have the conversions of the English text, in its order: "
                              f"{' '.join(CONVERSION.findall(en[key])) or 'none'}")
            if key not in core and "\n" in text:
                faults.append(f"{lang}.json: {key} has a line break")
            # plain Unicode in the order it is read: what draws the text joins and orders the letters, so a catalog
            # has no letter in a joined form and no character of one font's own
            if PRESENTATION.search(text):
                faults.append(f"{lang}.json: {key} has Arabic Presentation Forms: write the plain letters (U+0600-06FF), in reading order")
            if PRIVATE_USE.search(text):
                faults.append(f"{lang}.json: {key} has private use characters: write plain Unicode")
        # an Arabic or Hindi catalog is in its script: a text in Latin letters only is a name, an address, or a mistake
        if lang in SCRIPTS:
            said = [key for key, text in catalog.items() if text]
            latin = [key for key in said if not SCRIPTS[lang][1].search(catalog[key])]
            if len(latin) * 10 > len(said):
                faults.append(f"{lang}.json: {len(latin)} of {len(said)} texts have no {SCRIPTS[lang][0]} letter "
                              f"({' '.join(latin[:5])}...)")
    if faults:
        sys.exit("\n".join(faults))
    return languages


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
    catalogs = check_catalogs()   # the texts in the runtime's menu languages: mods/starfoxmp/i18n/<lang>.json
    (mod / "i18n").mkdir(exist_ok=True)
    for lang in catalogs:
        shutil.copy2(I18N / f"{lang}.json", mod / "i18n" / f"{lang}.json")
    print("catalogs", len(catalogs), "languages:", " ".join(catalogs))
    pictures = sorted(p for p in ASSETS.glob("*") if p.suffix in (".jpg", ".png"))   # the welcome's (ui_welcome.c)
    (mod / "assets").mkdir(exist_ok=True)
    for p in pictures:
        shutil.copy2(p, mod / "assets" / p.name)
    print("assets", " ".join(p.name for p in pictures) or "none")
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
    catalogs = check_catalogs()
    print(f"catalogs: OK ({len(catalogs)} languages, {len(source_texts()[0])} keys)", flush=True)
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
