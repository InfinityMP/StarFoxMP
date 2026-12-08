#!/usr/bin/env python3
"""StarFoxMP's release signature: the key, and the signed list the mod's updater checks.

    python tools/release/sign.py keygen [--out KEYFILE] [--kid release1] [--pub PUBFILE]
    python tools/release/sign.py public KEYFILE [--kid release1]
    python tools/release/sign.py sums VERSION KEYFILE ASSET...      (SHA256SUMS and SHA256SUMS.sig beside the first asset)

A release is signed with one Ed25519 key. Its private half is a file holding the 32-byte seed as base64url:

    ~/.starfoxmp/release-ed25519.key        (or the path in SFMP_RELEASE_KEY)

It is never in this repository: keygen refuses to write a key into the repository outside scratch/ (which git
ignores), and never replaces a file. Its public half, "kid:base64url", is tools/release/release-key.pub, which IS
committed: native/build_plugin.py builds it into starfoxmp-updater, and that program accepts a release only when
SHA256SUMS.sig is that key's signature of SHA256SUMS. Whoever has the private file can publish an update every
installed mod takes: keep a copy off this PC, and nowhere else.

SHA256SUMS is "# starfoxmp <version>", then "<sha256>  <name>" per asset (native/src/common/updater/upd_crypto.c,
upd_sums_verify). SHA256SUMS.sig is the signature over those bytes, base64url without padding.

Ed25519 is written here from RFC 8032 (section 6, the reference: plain and slow), so signing needs no package. It
does not run in constant time: sign on a PC that is yours.
"""
import argparse
import base64
import hashlib
import os
import pathlib
import sys

REPO = pathlib.Path(__file__).resolve().parent.parent.parent
DEFAULT_KEY = pathlib.Path.home() / ".starfoxmp" / "release-ed25519.key"
PUB_FILE = REPO / "tools" / "release" / "release-key.pub"
PRODUCT = "starfoxmp"

# ---- Ed25519 (RFC 8032, section 6)
P = 2**255 - 19
L = 2**252 + 27742317777372353535851937790883648493


def _inv(x):
    return pow(x, P - 2, P)


D = -121665 * _inv(121666) % P
I = pow(2, (P - 1) // 4, P)


def _add(a, b):
    A = (a[1] - a[0]) * (b[1] - b[0]) % P
    B = (a[1] + a[0]) * (b[1] + b[0]) % P
    C = 2 * a[3] * b[3] * D % P
    Dd = 2 * a[2] * b[2] % P
    E, F, G, H = B - A, Dd - C, Dd + C, B + A
    return (E * F % P, G * H % P, F * G % P, E * H % P)


def _mul(s, p):
    q = (0, 1, 1, 0)
    while s > 0:
        if s & 1:
            q = _add(q, p)
        p = _add(p, p)
        s >>= 1
    return q


def _x(y, sign):
    x2 = (y * y - 1) * _inv(D * y * y + 1) % P
    x = pow(x2, (P + 3) // 8, P)
    if (x * x - x2) % P:
        x = x * I % P
    return P - x if (x & 1) != sign else x


_GY = 4 * _inv(5) % P
_GX = _x(_GY, 0)
G = (_GX, _GY, 1, _GX * _GY % P)


def _compress(p):
    zi = _inv(p[2])
    x, y = p[0] * zi % P, p[1] * zi % P
    return (y | ((x & 1) << 255)).to_bytes(32, "little")


def _expand(seed):
    h = hashlib.sha512(seed).digest()
    a = int.from_bytes(h[:32], "little")
    a &= (1 << 254) - 8
    a |= 1 << 254
    return a, h[32:]


def public_key(seed):
    return _compress(_mul(_expand(seed)[0], G))


def sign(msg, seed):
    a, prefix = _expand(seed)
    pub = _compress(_mul(a, G))
    r = int.from_bytes(hashlib.sha512(prefix + msg).digest(), "little") % L
    rs = _compress(_mul(r, G))
    h = int.from_bytes(hashlib.sha512(rs + pub + msg).digest(), "little") % L
    return rs + ((r + h * a) % L).to_bytes(32, "little")


# ---- the key's files
def b64url(data):
    return base64.urlsafe_b64encode(data).decode().rstrip("=")


def key_entry(seed, kid):
    """The public key as the updater's list has keys: "kid:base64url"."""
    return f"{kid}:{b64url(public_key(seed))}"


def load_seed(path):
    text = pathlib.Path(path).read_text().strip()
    seed = base64.urlsafe_b64decode(text + "=" * (-len(text) % 4))
    if len(seed) != 32:
        sys.exit(f"sign.py: {path} is not a release key (32 bytes as base64url)")
    return seed


def read_pub(path=PUB_FILE):
    """The first "kid:base64url" line of a public key file; None when there is none."""
    path = pathlib.Path(path)
    if not path.exists():
        return None
    for line in path.read_text().splitlines():
        line = line.strip()
        if line and not line.startswith("#"):
            kid, _, key = line.partition(":")
            ok = kid.isalnum() and len(base64.urlsafe_b64decode(key + "=" * (-len(key) % 4))) == 32
            if not ok:
                sys.exit(f"sign.py: {path}: not a public key (kid:base64url of 32 bytes): {line!r}")
            return line
    return None


def in_repo_outside_scratch(path):
    path = pathlib.Path(path).resolve()
    return path.is_relative_to(REPO) and not path.is_relative_to(REPO / "scratch")


def keygen(out, kid, pub=None):
    """A new key at out (never over a file, never in the repository outside scratch/). Returns its public entry."""
    out = pathlib.Path(out).expanduser()
    if in_repo_outside_scratch(out):
        sys.exit(f"sign.py: {out} is inside the repository: a private key is never there (scratch/ is for a dev key)")
    if out.exists():
        sys.exit(f"sign.py: {out} is there already: a key is never replaced")
    out.parent.mkdir(parents=True, exist_ok=True)
    seed = os.urandom(32)
    out.write_text(b64url(seed) + "\n")
    try:
        out.chmod(0o600)
    except OSError:
        pass
    entry = key_entry(seed, kid)
    if pub:
        pathlib.Path(pub).parent.mkdir(parents=True, exist_ok=True)
        pathlib.Path(pub).write_text(entry + "\n", newline="\n")
    return entry


# ---- the signed list
def write_sums(version, seed, assets, folder=None):
    """SHA256SUMS and SHA256SUMS.sig over the assets, in folder (default: the first asset's)."""
    assets = [pathlib.Path(a) for a in assets]
    folder = pathlib.Path(folder) if folder else assets[0].parent
    lines = [f"# {PRODUCT} {version}"]
    for a in assets:
        lines.append(f"{hashlib.sha256(a.read_bytes()).hexdigest()}  {a.name}")
    sums = ("\n".join(lines) + "\n").encode()
    (folder / "SHA256SUMS").write_bytes(sums)
    (folder / "SHA256SUMS.sig").write_bytes((b64url(sign(sums, seed)) + "\n").encode())
    return sums


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    g = sub.add_parser("keygen", help="make a key (the real one: no arguments)")
    g.add_argument("--out", default=str(DEFAULT_KEY))
    g.add_argument("--kid", default="release1")
    g.add_argument("--pub", help="also write the public entry to this file")
    p = sub.add_parser("public", help="print a key's public entry")
    p.add_argument("key")
    p.add_argument("--kid", default="release1")
    s = sub.add_parser("sums", help="write and sign SHA256SUMS")
    s.add_argument("version")
    s.add_argument("key")
    s.add_argument("assets", nargs="+")
    args = ap.parse_args()
    if args.cmd == "keygen":
        entry = keygen(args.out, args.kid, args.pub)
        print(f"private key: {pathlib.Path(args.out).expanduser()} (keep a copy off this PC; never commit it)")
        print(f"public key:  {entry}")
        if not args.pub:
            print(f"put that line in {PUB_FILE.relative_to(REPO).as_posix()} and commit it: the updater is built with it")
    elif args.cmd == "public":
        print(key_entry(load_seed(args.key), args.kid))
    else:
        print(write_sums(args.version, load_seed(args.key), args.assets).decode(), end="")


if __name__ == "__main__":
    main()
