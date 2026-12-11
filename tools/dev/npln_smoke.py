"""Sign two players into a SpaceAnimalsMP lobby the way the mod makes the game do it, without the game.

usage: python -I tools/dev/npln_smoke.py <lobby-ca.pem> [host] [port] [--tenant t-xxxxxxxx-lp1]

For each of the mod's two dev tokens (online.c kDevToken1/2, one per instance), over TLS that trusts only the
lobby's CA, with the game's NPLN name as SNI and :authority:
  Auth/IssuePrearrangedUserToken {tenant: "tenants/<tenant>", assertion: {jwt: <token>}}
and checks that both sign in as different users. Needs the `h2` package. Exit 0 when both users are distinct.
"""
import socket
import ssl
import struct
import sys
import time

from h2.config import H2Configuration
from h2.connection import H2Connection

TOKENS = [
    "eyJhbGciOiJub25lIn0.eyJzdWIiOiJzdGFyZm94bXAtbG9jYWwiLCJpc3MiOiJzdGFyZm94bXAifQ.",
    "eyJhbGciOiJub25lIn0.eyJzdWIiOiJzdGFyZm94bXAtbG9jYWwtMiIsImlzcyI6InN0YXJmb3htcCJ9.",
]


def pb_str(field, s):
    b = s.encode() if isinstance(s, str) else s
    out = bytearray([field << 3 | 2])
    n = len(b)
    while True:
        out.append((n & 0x7F) | (0x80 if n > 0x7F else 0))
        n >>= 7
        if not n:
            break
    return bytes(out) + b


def pb_fields(b):
    i, out = 0, {}
    while i < len(b):
        tag = b[i]; i += 1
        field, wt = tag >> 3, tag & 7
        if wt == 0:
            while b[i] & 0x80:
                i += 1
            i += 1
            continue
        if wt != 2:
            break
        n = s = 0
        while True:
            x = b[i]; i += 1
            n |= (x & 0x7F) << s; s += 7
            if not x & 0x80:
                break
        out.setdefault(field, b[i:i + n]); i += n
    return out


def call(ca, host, port, sni, path, msg):
    ctx = ssl.create_default_context(cafile=ca)
    ctx.set_alpn_protocols(["h2"])
    s = ctx.wrap_socket(socket.create_connection((host, port), timeout=5), server_hostname=sni)
    c = H2Connection(H2Configuration(client_side=True, header_encoding="utf-8"))
    c.initiate_connection()
    c.send_headers(1, [(":method", "POST"), (":scheme", "https"), (":authority", sni), (":path", path),
                       ("content-type", "application/grpc"), ("te", "trailers")])
    c.send_data(1, struct.pack(">BI", 0, len(msg)) + msg, end_stream=True)
    s.sendall(c.data_to_send())
    data, trailers, deadline = bytearray(), {}, time.time() + 5
    while time.time() < deadline:
        chunk = s.recv(65535)
        if not chunk:
            break
        ended = False
        for ev in c.receive_data(chunk):
            name = type(ev).__name__
            if name == "DataReceived":
                data.extend(ev.data)
                c.acknowledge_received_data(ev.flow_controlled_length, 1)
            elif name in ("TrailersReceived", "ResponseReceived"):
                trailers.update(dict(ev.headers))
            elif name == "StreamEnded":
                ended = True
        out = c.data_to_send()
        if out:
            s.sendall(out)
        if ended:
            break
    s.close()
    return trailers.get("grpc-status"), trailers.get("grpc-message", ""), bytes(data[5:])


def main():
    args = [a for a in sys.argv[1:] if not a.startswith("--")]
    ca = args[0]
    host = args[1] if len(args) > 1 else "127.0.0.1"
    port = int(args[2]) if len(args) > 2 else 8905
    tenant = sys.argv[sys.argv.index("--tenant") + 1] if "--tenant" in sys.argv else "t-00000000-lp1"
    sni = f"{tenant}.lp1.t.npln.srv.nintendo.net"
    users = []
    for i, tok in enumerate(TOKENS, 1):
        req = pb_str(1, f"tenants/{tenant}") + pb_str(3, pb_str(1, tok))
        status, message, body = call(ca, host, port, sni, "/nn.npln.auth.v1.Auth/IssuePrearrangedUserToken", req)
        token = pb_fields(pb_fields(body).get(2, b""))
        user = token.get(1, b"").decode(errors="replace")
        print(f"instance {i}: grpc-status {status} {message!r} user {user!r} access_token {len(token.get(2, b''))} bytes")
        users.append(user if status == "0" else None)
    ok = all(users) and users[0] != users[1]
    print("OK: two distinct users signed in" if ok else "FAIL")
    sys.exit(0 if ok else 1)


if __name__ == "__main__":
    main()
