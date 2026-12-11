"""A one-entry server directory for the dev loop, on this PC only.

A real beholder refuses loopback endpoints (a listing nobody else can reach is noise), so the in-game server browser
cannot be shown the local dev server through one. This answers the beholder's v1 list (GET /beholder/v1/servers,
BEHOLDER_API.md section 3) with the dev seat server, and 404 on everything else, so the mod falls back from
/v2/spaceanimalsmp/listings to v1 as it does for a v1-only beholder.

    python tools/dev/dev_directory.py [--port 7100] [--seat http://127.0.0.1:7000] [--identity http://127.0.0.1:7999]

--identity: the listing names the seat server's Identity Provider, as a Beholder listing does for a server with one.
Then, in the game: F1 > SpaceAnimalsMP > Online > Directory: http://127.0.0.1:7100, Refresh the list; or start the game with
SFMP_DIRECTORY=http://127.0.0.1:7100 (try_online.ps1 -Directory), the provider's directory in that run.
"""
import argparse
import datetime
import http.server
import json


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, default=7100)
    ap.add_argument("--seat", default="http://127.0.0.1:7000")
    ap.add_argument("--name", default="SpaceAnimalsMP dev (this PC)")
    ap.add_argument("--identity", default="")
    a = ap.parse_args()
    now = datetime.datetime.now(datetime.timezone.utc).replace(microsecond=0).isoformat().replace("+00:00", "Z")
    item = {
        "publicKey": "ZGV2LWRpcmVjdG9yeS1sb2NhbC1zZWF0LXNlcnZlcg",  # any stable id: the browser keys hides by it
        "name": a.name, "endpoint": a.seat, "region": "local", "version": "dev",
        "capacity": 32, "seated": 0, "queued": 0, "firstSeen": now, "lastSeen": now,
    }
    if a.identity:
        item["identity"] = a.identity
    body = json.dumps({"items": [item]}).encode()

    class Handler(http.server.BaseHTTPRequestHandler):
        def do_GET(self):
            ok = self.path.split("?")[0] == "/beholder/v1/servers"
            self.send_response(200 if ok else 404)
            self.send_header("Content-Type", "application/json")
            data = body if ok else b'{"error":"NOT_FOUND"}'
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)

    srv = http.server.ThreadingHTTPServer(("127.0.0.1", a.port), Handler)
    print(f"dev directory on http://127.0.0.1:{a.port} listing {a.seat}", flush=True)
    srv.serve_forever()


if __name__ == "__main__":
    main()
