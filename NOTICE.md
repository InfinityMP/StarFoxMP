# NOTICE

StarFoxMP is free software under the **GNU General Public License, version 3 or later** (`LICENSE`).
Copyright (C) 2026 Alexandre and contributors.

## NobodyPlaysLonelyNow and MKWMP

The server's engine and the mod's game-independent modules are NobodyPlaysLonelyNow's
(github.com/InfinityMP/NobodyPlaysLonelyNow, the git submodule `npln/`), Copyright (C) 2026 Alexandre and
contributors, GNU General Public License, version 3 or later. That code is adapted from MKWMP
(github.com/InfinityMP/mkwmp, same copyright and license) at its commit 7d3682a (release 1.9.1); `npln/NOTICE.md`
says how.

What is in this repository:

- **The server** (`rust/`): StarFoxMP's identity and Star Fox's rules (`rust/rules`) and the server program
  (`rust/server`), on `npln/rust`. `config/`, `deploy/docker/`, `compose.yaml`, `.env.example` and `tools/host/` are
  adapted from MKWMP.
- **The mod** (`native/src/`): StarFoxMP's own code, on `npln/mod-core`; it follows the design adapted from MKWMP
  where its comments say so.

## Third-party components

| Component | Where | License |
| --- | --- | --- |
| Rust crates (tokio, axum, reqwest, rustls, ed25519-dalek, serde and others) | the server | MIT and/or Apache-2.0 (each crate's own license; `rust/Cargo.lock` lists them) |
| stb_image 2.34 by Sean Barrett | the mod (`native/src/stb_image.h`) | public domain or MIT, at your choice (the license at the end of the file) |

## SpaceAnimalsRecomp

The mod is a plugin that SpaceAnimalsRecomp by SerenityG4K (github.com/SerenityG4K/SpaceAnimalsRecomp, GPL-3.0)
loads from its `mods` folder; StarFoxMP does not ship it. SpaceAnimalsRecomp contains no game code or assets: it
builds the game on the player's device from the player's own copy.

Star Fox belongs to its owner. StarFoxMP ships none of the game's code or assets, and it is not affiliated with or
endorsed by SpaceAnimalsRecomp's author or by the game's publisher.
