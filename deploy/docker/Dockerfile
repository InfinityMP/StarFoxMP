# The SpaceAnimalsMP server (`server seat` + `server lobby`), built from this checkout (with npln/: git submodule update --init).
# Used by compose.yaml at the repo root.

FROM rust:1-bookworm AS build
WORKDIR /src
COPY rust/ rust/
COPY npln/rust/ npln/rust/
COPY npln/contracts/ npln/contracts/
# One fixed cache id for the registry and one for the build dir.
RUN --mount=type=cache,id=starfoxmp-cargo-registry,target=/usr/local/cargo/registry \
    --mount=type=cache,id=starfoxmp-cargo-target,target=/src/rust/target \
    cargo build --release --locked --manifest-path rust/Cargo.toml -p starfoxmp-server \
 && cp rust/target/release/server /usr/local/bin/server

FROM debian:bookworm-slim
RUN apt-get update \
 && apt-get install -y --no-install-recommends ca-certificates \
 && rm -rf /var/lib/apt/lists/* \
 && useradd --system --uid 10001 --home-dir /data starfoxmp \
 && install -d -o starfoxmp -g starfoxmp /data
COPY --from=build /usr/local/bin/server /usr/local/bin/server
USER starfoxmp
WORKDIR /data
VOLUME /data
# First start creates keys, certificate, config and registry in /data;
# settings come from STARFOXMP_* (see .env.example).
ENV STARFOXMP_DATA=/data
CMD ["server", "host"]
