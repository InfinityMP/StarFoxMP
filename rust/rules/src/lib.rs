//! Star Fox on the shared NPLN engine: StarFoxMP's identity ([`PRODUCT`]) and the game's rules ([`StarFoxRules`]).

use lobby::GameRules;

/// StarFoxMP's names: seat tickets start with `sfmp1.`, user ids come from `starfoxmp-user/<gamertag>`, the server
/// reads `STARFOXMP_*` and keeps its files in `starfoxmp-data`.
pub const PRODUCT: product::Product =
    product::Product { name: "StarFoxMP", id: "starfoxmp", ticket_prefix: "sfmp1", env_prefix: "STARFOXMP", version: env!("CARGO_PKG_VERSION") };

/// The tenant Star Fox signs in to.
pub const TENANT: &str = "tenants/t-42c42fb5-lp1";
/// The characters of a user id the game keeps: it compares them with the id as it arrives, so its players sign in
/// under an id of that length.
pub const USER_ID_LEN: usize = 28;
/// Players in a session.
pub const CAPACITY: usize = 8;
/// The party lobby's configs, and the matchmaking lobby's own.
pub const PARTY_MODES: [&str; 2] = ["play", "mm_debug_config_party"];
pub const MATCH_MODE: &str = "matchmaking";

fn config(mode: &str) -> &str {
    mode.rsplit('/').next().unwrap_or(mode)
}

/// The matchmaking lobby (the game's second lobby), as opposed to its party lobby: "matchmaking", and the configs the
/// game searches or creates with (`mm_config_*`). The player stays in the party lobby meanwhile.
pub fn match_mode(mode: &str) -> bool {
    let mode = config(mode);
    mode == MATCH_MODE || mode.starts_with("mm_config_")
}

/// A session of Star Fox: party or matchmaking.
pub fn starfox_mode(mode: &str) -> bool {
    PARTY_MODES.contains(&config(mode)) || match_mode(mode)
}

/// The id a Star Fox player signs in under: the first [`USER_ID_LEN`] characters of the seat-ticket id.
pub fn user_id(name: &str) -> String {
    let mut id = lobby::users::ticket_user_id(name);
    id.truncate(USER_ID_LEN);
    id
}

/// Star Fox's rules.
pub struct StarFoxRules;

impl GameRules for StarFoxRules {
    fn default_tenant(&self) -> &str {
        TENANT
    }
    fn user_id(&self, tenant: &str, id: &str) -> String {
        if tenant == TENANT { id.get(..USER_ID_LEN).unwrap_or(id).to_owned() } else { id.to_owned() }
    }
    fn capacity(&self, mode: &str) -> Option<usize> {
        starfox_mode(mode).then_some(CAPACITY)
    }
    fn default_room_mode(&self) -> &str {
        PARTY_MODES[0]
    }
    fn dual_sessions(&self, mode: &str) -> bool {
        starfox_mode(mode)
    }
    fn side_session(&self, mode: &str) -> bool {
        match_mode(mode)
    }
    /// The game keys a member by a UUID: the member's number in its last group.
    fn member_document_id(&self, mode: &str, ussid: u32) -> String {
        if starfox_mode(mode) { format!("00000000-0000-4000-8000-{ussid:012x}") } else { ussid.to_string() }
    }
    fn traces_documents(&self, mode: &str) -> bool {
        starfox_mode(mode)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn sessions() {
        assert!(starfox_mode("play") && starfox_mode("tenants/current/matchmakingConfigs/matchmaking"));
        assert!(match_mode("matchmaking") && !match_mode("play") && !starfox_mode("other"));
        assert!(match_mode("tenants/current/matchmakingConfigs/mm_config_rookie") && starfox_mode("mm_config_eight_player_party"));
        assert!(!match_mode("mm_debug_config_party") && starfox_mode("mm_debug_config_party"));
        assert_eq!(StarFoxRules.capacity("play"), Some(8));
        assert_eq!(StarFoxRules.member_document_id("play", 0x2a), "00000000-0000-4000-8000-00000000002a");
    }
}
