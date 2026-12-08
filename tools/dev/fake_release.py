#!/usr/bin/env python3
"""A StarFoxMP release that is not on GitHub: built here, signed with a dev key, served on 127.0.0.1.

    python tools/dev/fake_release.py [--version X.Y.Z] [--port 8765] [--notes TEXT] [--no-build]

For trying the mod's Updates page and its updater from end to end without a GitHub release. It

  1. makes a dev signing key at its first run, in scratch/update-dev/ (git ignores scratch/): dev-ed25519.key and
     dev-key.pub. Never a release's key: only an updater built with --dev-key accepts it;
  2. builds the mod as <version> (default: VERSION with its last number one higher) into scratch/update-dev/build,
     packages it as native/build_plugin.py --package does, and signs SHA256SUMS with the dev key, into
     scratch/update-dev/releases/<tag>/;
  3. serves, until Ctrl+C, what the mod and its updater ask GitHub for:
        GET /repos/InfinityMP/starfoxmp/releases                         the release list (online/update.c)
        GET /repos/InfinityMP/starfoxmp/releases/download/<tag>/<name>   an asset (starfoxmp-updater)

Then, in the terminal the game is started from:

    python native/build_plugin.py --dev-key scratch/update-dev/dev-key.pub --install <SpaceAnimalsRecomp folder>
    $env:SFMP_UPDATE_API = "http://127.0.0.1:8765"

and in the game: F1, StarFoxMP, Updates, Check now, Install.

As a module (native/tests/test_updater.py): serve() alone, over any folder of releases.
"""
import argparse
import http.server
import json
import pathlib
import sys
import threading

REPO = pathlib.Path(__file__).resolve().parent.parent.parent
DEV = REPO / "scratch" / "update-dev"
LIST_PATH = "/repos/InfinityMP/starfoxmp/releases"


def tag_of(version):
    return ("alpha-v" if "-rc." in version else "v") + version


def release_list(folder):
    """GitHub's list for a folder of releases: one folder per tag, its files the assets, notes.md the body."""
    out = []
    for d in sorted(p for p in pathlib.Path(folder).iterdir() if p.is_dir()):
        notes = d / "notes.md"
        out.append({"tag_name": d.name, "draft": False, "prerelease": d.name.startswith("alpha-"),
                    "body": notes.read_text(encoding="utf-8") if notes.exists() else "",
                    "assets": [{"name": f.name} for f in sorted(d.iterdir()) if f.is_file() and f.name != "notes.md"]})
    return out


def serve(folder, port=0):
    """Starts the server on 127.0.0.1 (port 0: any). Returns it: .server_address[1] is the port, .hits the paths
    asked for, .shutdown() ends it."""
    folder = pathlib.Path(folder)

    class Handler(http.server.BaseHTTPRequestHandler):
        def log_message(self, *args):
            pass

        def answer(self, status, data, kind):
            self.send_response(status)
            self.send_header("Content-Type", kind)
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)

        def do_GET(self):
            path = self.path.split("?")[0]
            self.server.hits.append(path)
            if path == LIST_PATH:
                return self.answer(200, json.dumps(release_list(folder)).encode(), "application/json")
            parts = path[len(LIST_PATH):].strip("/").split("/") if path.startswith(LIST_PATH + "/download/") else []
            if len(parts) == 3 and all(p not in ("", ".", "..") and "\\" not in p for p in parts):
                f = folder / parts[1] / parts[2]
                if f.is_file() and f.name != "notes.md":
                    return self.answer(200, f.read_bytes(), "application/octet-stream")
            self.answer(404, b'{"message": "Not Found"}', "application/json")

    server = http.server.ThreadingHTTPServer(("127.0.0.1", port), Handler)
    server.hits = []
    threading.Thread(target=server.serve_forever, daemon=True).start()
    return server


def build_release(version, notes, zig):
    sys.dont_write_bytecode = True
    sys.path[:0] = [str(REPO / "native"), str(REPO / "tools" / "release")]
    import build_plugin
    import sign
    key, pub = DEV / "dev-ed25519.key", DEV / "dev-key.pub"
    if not key.exists():
        print("dev key:", sign.keygen(key, "dev1", pub), "(scratch/update-dev/, never a release's)")
    build_plugin.BUILD = DEV / "build"
    build_plugin.VERSION_AS = version
    mod = build_plugin.make(build_plugin.zig_path(zig), ["windows"], dev_key=build_plugin.read_key(pub))
    zpath = build_plugin.package(mod)
    out = DEV / "releases" / tag_of(version)
    out.mkdir(parents=True, exist_ok=True)
    (out / zpath.name).write_bytes(zpath.read_bytes())
    sign.write_sums(version, sign.load_seed(key), [out / zpath.name])
    (out / "notes.md").write_text(notes + "\n", encoding="utf-8")
    print("release:", out)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--version", help="the fake release's version (default: VERSION, its last number one higher)")
    ap.add_argument("--port", type=int, default=8765)
    ap.add_argument("--notes", default="A fake release from tools/dev/fake_release.py, signed with the dev key.")
    ap.add_argument("--no-build", action="store_true", help="serve scratch/update-dev/releases as it is")
    ap.add_argument("--zig")
    args = ap.parse_args()
    if not args.no_build:
        version = args.version
        if not version:
            head, _, last = (REPO / "VERSION").read_text().strip().split("-")[0].rpartition(".")
            version = f"{head}.{int(last) + 1}"
        build_release(version, args.notes, args.zig)
    server = serve(DEV / "releases", args.port)
    port = server.server_address[1]
    print(f"\nserving {[r['tag_name'] for r in release_list(DEV / 'releases')]} on http://127.0.0.1:{port} (Ctrl+C ends it)")
    print("in the terminal the game is started from:")
    print("  python native/build_plugin.py --dev-key scratch/update-dev/dev-key.pub --install <SpaceAnimalsRecomp folder>")
    print(f'  $env:SFMP_UPDATE_API = "http://127.0.0.1:{port}"')
    print("in the game: F1, StarFoxMP, Updates, Check now, Install", flush=True)
    try:
        seen = 0
        while True:
            threading.Event().wait(0.5)
            for path in server.hits[seen:]:
                print("GET", path, flush=True)
            seen = len(server.hits)
    except KeyboardInterrupt:
        server.shutdown()


if __name__ == "__main__":
    main()
