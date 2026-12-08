# StarFoxMP

**Star Fox online on your PC.** StarFoxMP is a mod for [SpaceAnimalsRecomp](https://github.com/SerenityG4K/SpaceAnimalsRecomp),
the PC version built from your own copy of Star Fox for the handheld console (update 2.0.0). It takes the game's
online modes to community StarFoxMP servers, as [MKWMP](https://github.com/InfinityMP/mkwmp) does for MKW.

> [!WARNING]
> **Early development.** The mod builds and passes its tests against a fake runtime, but SpaceAnimalsRecomp's plugin
> loader is still being written, so nothing runs in the game yet. See [docs/PLAN.md](docs/PLAN.md).

> [!NOTE]
> StarFoxMP is an independent community project, **not affiliated with or endorsed by the game's publisher**, and it
> never connects to the official servers: the mod refuses every name of the console maker's and the studio's
> servers. You need your own copy of the game. StarFoxMP ships none of the game's code or assets.

## How it works

Star Fox runs the same online client as MKW (Nintendo's NPLN services over gRPC and TLS), with ICE (libjuice) for its
peer-to-peer traffic. The mod, loaded by SpaceAnimalsRecomp through its plugin API, sends the game's NPLN names to a
StarFoxMP server, hands the game that server's certificate as the one it trusts, and answers the account checks.
The server is MKWMP's (seats, gamertags, friends, lobby, TURN relay) with the services Star Fox uses on top.
Full picture: [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md).

## Modes

| `mode` | What the mod does |
| --- | --- |
| `off` | nothing |
| `trace` (today's default) | the debug hook: every network call of the game is logged to `mods/starfoxmp/starfoxmp.log` and passed on unchanged. `net=1` also turns the mod's network on (the host's sockets) |
| `online` | the game's online services go to the server in `server` (host or `host:port`, default `127.0.0.1:8905`), trusting `ca` (default `mods/starfoxmp/lobby-ca.pem`), as player `name` |

Settings live in SpaceAnimalsRecomp's `mod-settings/starfoxmp.ini`. For development, `SFMP_MODE`, `SFMP_NET`,
`SFMP_VERBOSE`, `SFMP_SERVER`, `SFMP_NAME`, `SFMP_TICKET` and `SFMP_CA` override them.

## Build it

Needs [Zig](https://ziglang.org) 0.15 and Python 3.

```sh
python native/build_plugin.py --test                       # the tests, against a fake runtime
python native/build_plugin.py --target all --package       # -> native/build/starfoxmp-mod-<version>.zip
python native/build_plugin.py --install "<SpaceAnimalsRecomp folder>"
```

## Repository layout

| Path | What's there |
| --- | --- |
| [`native/`](native) | the mod: `src/` (plugin, debug hook, online redirect), `tests/`, `build_plugin.py`, `hooks.txt` |
| [`docs/`](docs) | [architecture](docs/ARCHITECTURE.md), [plan](docs/PLAN.md), [reverse-engineering notes](docs/RE-STARFOX-2.0.0.md), [RPC coverage](docs/contracts/RPC-COVERAGE.md) |
| [`tools/re`](tools/re) | module dumper, xref finder, string scanner, romfs `data.zip` lister |
| [`tools/ghidra`](tools/ghidra) | headless Ghidra project, symbol import, decompile-by-address |

## Credits and license

- Built on **SpaceAnimalsRecomp** by SerenityG4K (GPL-3.0), through its plugin API.
- The design, the server and most of the online logic come from **MKWMP**.

StarFoxMP is free software under the **GNU General Public License, version 3 or later**.
