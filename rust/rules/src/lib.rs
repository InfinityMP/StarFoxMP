//! The game on the shared NPLN engine: SpaceAnimalsMP's identity ([`PRODUCT`]) and the game's rules ([`StarFoxRules`]).

use lobby::{GameRules, TeamMember};

/// SpaceAnimalsMP's names: seat tickets start with `sfmp1.`, user ids come from `starfoxmp-user/<gamertag>`, the server
/// reads `STARFOXMP_*` and keeps its files in `starfoxmp-data`. The directory knows the game as `spaceanimalsmp`.
pub const PRODUCT: product::Product =
    product::Product { name: "SpaceAnimalsMP", id: "starfoxmp", game: "spaceanimalsmp", ticket_prefix: "sfmp1", env_prefix: "STARFOXMP", version: env!("CARGO_PKG_VERSION") };

/// The tenant the game signs in to.
pub const TENANT: &str = "tenants/t-42c42fb5-lp1";
/// The characters of a user id the game keeps: it compares them with the id as it arrives, so its players sign in
/// under an id of that length.
pub const USER_ID_LEN: usize = 28;
/// Players in a session.
pub const CAPACITY: usize = 8;
/// The party lobby's configs, and the matchmaking lobby's own.
pub const PARTY_MODES: [&str; 2] = ["play", "mm_debug_config_party"];
pub const MATCH_MODE: &str = "matchmaking";

/// The config of a private match's lobby: its players choose their sides in the game.
pub const PRIVATE_MODE: &str = "mm_config_eight_player_party";
/// The names of the two sides (the game also takes "human" for "fox"), and the players of one.
pub const TEAMS: [&str; 2] = ["fox", "wolf"];
pub const TEAM_SIZE: usize = 4;
/// The queue of every public search. The game searches with "mm_config_rookie" until it counts a few games played and
/// with "mm_config_eight_player_backfill" after that; on a server with few players online the two must meet.
pub const PUBLIC_QUEUE: &str = "public";

fn config(mode: &str) -> &str {
    mode.rsplit('/').next().unwrap_or(mode)
}

/// The matchmaking lobby (the game's second lobby), as opposed to its party lobby: "matchmaking", and the configs the
/// game searches or creates with (`mm_config_*`). The player stays in the party lobby meanwhile.
pub fn match_mode(mode: &str) -> bool {
    let mode = config(mode);
    mode == MATCH_MODE || mode.starts_with("mm_config_")
}

/// A session of the game: party or matchmaking.
pub fn starfox_mode(mode: &str) -> bool {
    PARTY_MODES.contains(&config(mode)) || match_mode(mode)
}

/// The id a player signs in under: the first [`USER_ID_LEN`] characters of the seat-ticket id.
pub fn user_id(name: &str) -> String {
    let mut id = lobby::users::ticket_user_id(name);
    id.truncate(USER_ID_LEN);
    id
}

/// A matchmade session, whose players the server puts on a side: without a side the game's pilot selection stays black
/// (it makes its roster only once the player's team name is "fox" or "wolf").
pub fn matchmade(mode: &str) -> bool {
    let mode = config(mode);
    mode.starts_with("mm_config_") && mode != PRIVATE_MODE
}

/// Each member's side. A party stays together, on the side one of it already has, else on the smaller one (fox when
/// equal); the biggest party goes first, so that it finds room. A side takes [`TEAM_SIZE`] players: a party with more
/// than either side has left is split, member by member.
fn sides(members: &[TeamMember]) -> Vec<usize> {
    let mut side: Vec<Option<usize>> = members.iter().map(|m| TEAMS.iter().position(|t| m.team.as_deref() == Some(*t))).collect();
    let mut filled = [0; 2];
    for (m, s) in members.iter().zip(&side) {
        if let Some(s) = *s {
            filled[s] += m.players;
        }
    }
    // The parties with someone to place: (players to place, their members), the biggest first, else in join order.
    let mut parties: Vec<(usize, Vec<usize>)> = Vec::new();
    for (i, m) in members.iter().enumerate().filter(|(i, _)| side[*i].is_none()) {
        match parties.iter_mut().find(|(_, p)| members[p[0]].party == m.party) {
            Some((players, p)) => {
                *players += m.players;
                p.push(i);
            }
            None => parties.push((m.players, vec![i])),
        }
    }
    parties.sort_by_key(|(players, _)| std::cmp::Reverse(*players));
    for (players, party) in parties {
        let own = members.iter().zip(&side).find(|(m, s)| m.party == members[party[0]].party && s.is_some()).and_then(|(_, s)| *s);
        let pick = |filled: &[usize; 2], players: usize| {
            let smaller = usize::from(filled[1] < filled[0]);
            own.into_iter().chain([smaller, 1 - smaller]).find(|s| filled[*s] + players <= TEAM_SIZE)
        };
        let together = pick(&filled, players);
        for i in party {
            let s = together.or_else(|| pick(&filled, members[i].players)).unwrap_or(usize::from(filled[1] < filled[0]));
            filled[s] += members[i].players;
            side[i] = Some(s);
        }
    }
    side.into_iter().flatten().collect()
}

/// The game's rules.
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
    fn queue<'a>(&self, mode: &'a str) -> &'a str {
        if matchmade(mode) { PUBLIC_QUEUE } else { mode }
    }
    /// Public matches fill up before another opens: a searcher takes a free seat of one being played, as the game's
    /// own "backfill" search does. No server setting changes that.
    fn fills_lobbies(&self, mode: &str) -> bool {
        matchmade(mode)
    }
    /// The host's console runs the match. When it ends everyone leaves the lobby and searches again.
    fn one_match(&self, mode: &str) -> bool {
        matchmade(mode)
    }
    /// The game makes the lowest number its host (a party's: its leader), and reads only 1 to 16: with numbers that
    /// count every player of the server, nobody would host once 16 had signed in.
    fn numbers_by_session(&self, mode: &str) -> bool {
        starfox_mode(mode)
    }
    fn teams(&self, mode: &str, members: &[TeamMember]) -> Vec<Option<String>> {
        if !matchmade(mode) {
            return Vec::new();
        }
        sides(members).into_iter().map(|s| Some(TEAMS[s].to_owned())).collect()
    }
    fn traces_documents(&self, mode: &str) -> bool {
        starfox_mode(mode)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    /// The sides of `members`, given as (party, players, side it has), as one letter each.
    fn teams(members: &[(usize, usize, &str)]) -> String {
        let members: Vec<_> = members
            .iter()
            .map(|(party, players, team)| TeamMember { party: *party, players: *players, team: (!team.is_empty()).then(|| (*team).to_owned()) })
            .collect();
        let got = StarFoxRules.teams("mm_config_rookie", &members);
        assert_eq!(got.len(), members.len(), "one answer per member");
        got.iter().map(|t| t.as_deref().unwrap()[..1].to_owned()).collect()
    }

    #[test]
    fn only_matchmade_sessions_have_teams() {
        let one = [TeamMember { party: 0, players: 1, team: None }];
        for mode in ["play", "matchmaking", PRIVATE_MODE, "mm_debug_config_party"] {
            assert!(StarFoxRules.teams(mode, &one).is_empty(), "{mode}");
        }
        assert_eq!(StarFoxRules.teams("mm_config_rookie", &one), [Some("fox".to_owned())]);
        assert_eq!(teams(&[]), "");
    }

    #[test]
    fn public_searches_share_a_queue() {
        let (new, old) = ("mm_config_rookie", "mm_config_eight_player_backfill");
        assert_eq!(StarFoxRules.queue(new), StarFoxRules.queue(old));
        assert_eq!(StarFoxRules.queue(&format!("tenants/current/matchmakingConfigs/{new}")), PUBLIC_QUEUE);
        for mode in ["play", "matchmaking", PRIVATE_MODE, "mm_debug_config_party"] {
            assert_eq!(StarFoxRules.queue(mode), mode);
        }
        // A lobby takes its first searcher's mode: what the engine asks by mode must not tell the two apart.
        let one = [TeamMember { party: 0, players: 1, team: None }];
        assert_eq!(StarFoxRules.capacity(new), StarFoxRules.capacity(old));
        assert_eq!(StarFoxRules.side_session(new), StarFoxRules.side_session(old));
        assert_eq!(StarFoxRules.teams(new, &one), StarFoxRules.teams(old, &one));
        assert_eq!(StarFoxRules.member_document_id(new, 3), StarFoxRules.member_document_id(old, 3));
    }

    #[test]
    fn parties_stay_together_on_even_sides() {
        assert_eq!(teams(&[(0, 1, ""), (1, 1, "")]), "fw");
        assert_eq!(teams(&[(0, 1, ""), (1, 1, ""), (0, 1, "")]), "fwf", "a party, whoever joined between");
        // The party of 4 came last and still gets a whole side.
        assert_eq!(teams(&[(0, 1, ""), (1, 1, ""), (2, 1, ""), (3, 1, ""), (4, 1, ""), (4, 1, ""), (4, 1, ""), (4, 1, "")]), "wwwwffff");
        assert_eq!(teams(&[(0, 1, ""), (1, 2, ""), (2, 1, "")]), "wfw", "two players on one console count as two");
    }

    #[test]
    fn a_later_join_moves_nobody() {
        assert_eq!(teams(&[(0, 1, "fox"), (1, 1, "wolf"), (2, 1, "fox"), (3, 1, "")]), "fwfw");
        assert_eq!(teams(&[(0, 1, "fox"), (1, 1, "wolf"), (0, 1, "")]), "fwf", "beside its party");
        assert_eq!(teams(&[(0, 4, "fox"), (0, 1, "")]), "fw", "its party's side is full");
        // Three a side: a party of two cannot stay together.
        assert_eq!(teams(&[(0, 3, "fox"), (1, 3, "wolf"), (2, 1, ""), (2, 1, "")]), "fwfw");
    }

    #[test]
    fn sessions() {
        assert!(starfox_mode("play") && starfox_mode("tenants/current/matchmakingConfigs/matchmaking"));
        assert!(match_mode("matchmaking") && !match_mode("play") && !starfox_mode("other"));
        assert!(match_mode("tenants/current/matchmakingConfigs/mm_config_rookie") && starfox_mode("mm_config_eight_player_party"));
        assert!(!match_mode("mm_debug_config_party") && starfox_mode("mm_debug_config_party"));
        assert_eq!(StarFoxRules.capacity("play"), Some(8));
        for (mode, public) in [("mm_config_rookie", true), ("mm_config_eight_player_backfill", true), (PRIVATE_MODE, false), (MATCH_MODE, false), ("play", false)] {
            assert_eq!((StarFoxRules.fills_lobbies(mode), StarFoxRules.one_match(mode)), (public, public), "{mode}");
            assert!(StarFoxRules.numbers_by_session(mode), "{mode}");
        }
        assert_eq!(StarFoxRules.member_document_id("play", 0x2a), "00000000-0000-4000-8000-00000000002a");
    }
}
