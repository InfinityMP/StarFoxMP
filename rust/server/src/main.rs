//! The SpaceAnimalsMP server, `server` (`server.exe` on Windows): the shared NPLN server program (`npln/rust/server`, which
//! says what its commands are) as SpaceAnimalsMP, with the game's rules.

#[tokio::main]
async fn main() {
    npln_server::run(starfox_rules::PRODUCT, std::sync::Arc::new(starfox_rules::StarFoxRules)).await
}
