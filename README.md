# SpaceAnimalsMP

**SpaceAnimalsMP is the online mod for [SpaceAnimalsRecomp](https://github.com/SerenityG4K/SpaceAnimalsRecomp).** It takes
the game's online modes to community SpaceAnimalsMP servers. This repository holds both halves, the mod and the server:
what is this game's own of each, on the shared engine of
[NobodyPlaysLonelyNow](https://github.com/InfinityMP/NobodyPlaysLonelyNow) (NPLN), which is the git submodule
[`npln/`](npln). The project was called StarFoxMP until December 2026; its mod id, file names and settings still say
`starfoxmp`.

> [!WARNING]
> **Early development.** Two games can meet in an online match on a local development server
> (`tools/dev/loopback.ps1`), and the mod's ONLINE tab in SpaceAnimalsRecomp's menu walks you through getting
> connected and has the server browser, your profile, friends, debug mode, bug report, updates and the community
> invitation. The official server is in the mod's server list; releases are on the
> [Releases](https://github.com/InfinityMP/SpaceAnimalsMP/releases) page.

> [!IMPORTANT]
> **Use [the latest SpaceAnimalsRecomp from our fork](https://github.com/InfinityMP/SpaceAnimalsRecomp/releases/latest).**
> That build carries the plugin and menu features SpaceAnimalsMP needs (hold to accept, the friends shortcut, two-column
> pages) until they are part of the official SpaceAnimalsRecomp. Coming from the official one, or from an older
> version of our fork, install it once by hand: those launchers won't offer it.

> [!NOTE]
> SpaceAnimalsMP is an independent community project, **not affiliated with or endorsed by the game's publisher**, and it
> never connects to the official servers: the mod refuses every name of the console maker's and the studio's
> servers. It needs SpaceAnimalsRecomp, set up and working. Our mods contain no game files; don't ask for or share ROMs
> or keys.

## How it works

The game runs the online client several games share (the NPLN services over gRPC and TLS), with ICE (libjuice) for its
peer-to-peer traffic. The mod, loaded by SpaceAnimalsRecomp through its plugin API, sends the game's NPLN names to a
SpaceAnimalsMP server, hands the game that server's certificate as the one it trusts, and answers the account checks.
The server ([`rust/`](rust), on NPLN's server crates) is one program: seats over HTTP, the game's lobby (NPLN), and a
TURN relay for players the peer-to-peer traffic cannot connect directly.

Accounts (gamertag, PIN, friends) are kept by an **[Identity Provider](https://github.com/InfinityMP/NobodyPlaysLonelyNow/blob/main/docs/identity-provider.md)**. The official server uses Infinity's,
`id.anarqz.dev`, shared with [MKWMP](https://github.com/InfinityMP/mkwmp): one gamertag works in both games. The mod
sends the PIN only there and gives the game server a short-lived signed token. A community server keeps its own
accounts unless its host chooses a provider. The mod's server list comes from
**[Beholder](https://github.com/InfinityMP/beholder)**, the directory at `beholder.anarqz.dev`.

## Modes

| `mode` | What the mod does |
| --- | --- |
| `off` | nothing |
| `trace` (today's default) | the debug hook: every network call of the game is logged to `mods/starfoxmp/starfoxmp.log` and passed on unchanged. `net=1` also turns the mod's network on (the host's sockets) |
| `online` | the game's online services go to the server in `server` (host or `host:port`, default `127.0.0.1:8905`), trusting `ca` (default `mods/starfoxmp/lobby-ca.pem`), as player `name` |

Settings live in SpaceAnimalsRecomp's `mod-settings/starfoxmp.ini`. For development, `SFMP_MODE`, `SFMP_NET`,
`SFMP_VERBOSE`, `SFMP_SERVER`, `SFMP_NAME`, `SFMP_TICKET` and `SFMP_CA` override them.

## Get the sources

```sh
git clone --recurse-submodules https://github.com/InfinityMP/SpaceAnimalsMP.git
git submodule update --init          # in a checkout made without --recurse-submodules, and after a pull that moves npln/
```

Both builds below read `npln/`: without it they stop.

## Build the mod

Needs [Zig](https://ziglang.org) 0.15 and Python 3.

```sh
python native/build_plugin.py --test                       # the plugin's tests, against a fake runtime
python npln/mod-core/modcore.py --test                     # the mod core's own tests (server list, updater, bug report)
python native/build_plugin.py --target all --package       # -> native/build/starfoxmp-mod-<version>.zip
python native/build_plugin.py --install "<SpaceAnimalsRecomp folder>"
```

## Build and run the server

Needs [Rust](https://rustup.rs) (stable). The binary is `rust/target/release/server` (`server.exe` on Windows).

```sh
cargo build --release --manifest-path rust/Cargo.toml -p starfoxmp-server
cargo test --release --manifest-path rust/Cargo.toml          # the game's rules on the engine
cargo test --release --manifest-path npln/rust/Cargo.toml     # the engine's own tests
rust/target/release/server host --public-ip <IPv4 players reach you at> --name "My server" --data <data folder>
```

`server host` runs everything in one process and creates its keys, certificate, config and registry in the data
folder on the first start (`server host --help`; `STARFOXMP_PUBLIC_IP`, `STARFOXMP_NAME`, `STARFOXMP_CAPACITY`,
`STARFOXMP_SEAT_BIND`, `STARFOXMP_TURN_PORT` and `STARFOXMP_DATA` set the same things). It listens on TCP 7000 (the
seat API players add in the mod's server browser), TCP 8905 and 8906 (the game), and UDP 3478 (TURN), 8907 and
10025. On a Linux host, `docker compose up -d --build` does the same from [`compose.yaml`](compose.yaml) and
[`.env.example`](.env.example). A server is listed nowhere unless its `[announce] beholder_url` names a directory;
the public one is `https://beholder.anarqz.dev`.

A server keeps its own gamertags, PINs and friends, unless `[identity] url` names an Identity Provider: players then
use their account there, and the server keeps only its own bans. Infinity's, `https://id.anarqz.dev`, is open to
community servers. `[announce] endpoint` is then required: the server's public address, exactly as players reach it.
`server host --identity https://id.anarqz.dev` sets both up and remembers them (Docker: `STARFOXMP_IDENTITY` in
`.env`); behind a domain, add `--endpoint https://<domain>` (`STARFOXMP_ENDPOINT`). `server host` writes `server.toml`
again on every start: for anything else, use a config of your own, from [`config/server.toml`](config/server.toml),
with `server seat <config>` and `server lobby <config>`. [The Identity Provider](https://github.com/InfinityMP/NobodyPlaysLonelyNow/blob/main/docs/identity-provider.md) says how it works.

For development, `tools/dev/loopback.ps1` builds the server and the mod and starts a server on 127.0.0.1 (seat
7000, lobby 8905, TURN 3478; data in `scratch/dev-server`) with two game instances on it.

## Repository layout

| Path | What's there |
| --- | --- |
| [`npln/`](npln) | the shared engine (a git submodule): the protocol's contracts, the server crates, the mod core |
| [`native/`](native) | the mod: `src/` (plugin, debug hook, online redirect, the game's hooks, the UI), `tests/`, `build_plugin.py`, `hooks.txt`; it links `npln/mod-core` as SpaceAnimalsMP |
| [`rust/`](rust) | the server, a Cargo workspace on `npln/rust`: `rules` (SpaceAnimalsMP's identity and the game's rules: its tenant, 28-character user ids, the party lobby beside the matchmaking lobby, 8 players, public matches that fill up before another opens) and `server` (the program: `host`, `seat`, `lobby`, `beholder`, `admin`) |
| [`config/`](config) | example server and directory configs |
| [`deploy/docker`](deploy/docker), `compose.yaml`, `.env.example` | the server in a container |
| [`tools/dev`](tools/dev) | the development loop: a local server and two game instances on it |
| [`tools/host`](tools/host) | run the seat server from a checkout (macOS, Linux) |
| [`tools/release`](tools/release) | `release.py`: the release's package and its `SHA256SUMS`, as [the Release workflow](.github/workflows/release.yml) builds them for a tag; notes come from [`CHANGELOG.md`](CHANGELOG.md) |

## Credits and license

- Built on **SpaceAnimalsRecomp** by SerenityG4K (GPL-3.0), through its plugin API.
- The server engine and the mod core are **[NobodyPlaysLonelyNow](https://github.com/InfinityMP/NobodyPlaysLonelyNow)**'s
  (GPL-3.0-or-later), adapted from MKWMP. [`NOTICE.md`](NOTICE.md) says what was taken from where.

SpaceAnimalsMP is free software under the **GNU General Public License, version 3 or later**.
