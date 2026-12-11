//! The game's sessions through the lobby's transport API, with the engine's game-like test client (`lobby::testkit`):
//! the party lobby and the matchmaking lobby beside it, the 28-character user ids, the peers' account ids.

use std::sync::Arc;

use lobby::testkit::*;
use lobby::value::{Fields, Value};
use lobby::wire::{self, Msg};
use lobby::{CoreConfig, Policy};
use starfox_rules::{StarFoxRules, TENANT};

/// A lobby of the game, as SpaceAnimalsMP.
fn world() -> World {
    product::install(starfox_rules::PRODUCT);
    World::with_rules(CoreConfig::default(), Policy::default(), Arc::new(StarFoxRules))
}

#[test]
fn starfox_party_members_also_sit_in_the_matchmaking_lobby() {
    let w = world();
    let fox = sign_in(&w, &dev_ticket("FoxMcCloud"));
    let falco = sign_in(&w, &dev_ticket("FalcoLombardi"));
    let player = Msg::new().bytes(1, "tenants/current/users/current");
    let join = |p: &Player, session: &str| {
        w.unary(p.conn, &format!("{GSS}JoinGameSession"), Some(&p.token), &Msg::new().bytes(1, session).msg(3, &player).0).unwrap()
    };
    let id = |name: &str| name.rsplit('/').next().unwrap().to_owned();

    // Each has its own party lobby (8 players); Falco then joins Fox's and leaves his own.
    let (party, gs) = create_room(&w, &fox, "play");
    assert_eq!(wire::varint_field(&gs, 2).unwrap(), Some(8), "a session of the game holds 8");
    let (fox_party_conn, fox_party_token, ..) = open_gamesync(&w, &fox);
    create_room(&w, &falco, "play");
    assert_eq!(w.core.counts()["play"].lobbies, 2);
    join(&falco, &party);
    let (falco_party_conn, falco_party_token, ..) = open_gamesync(&w, &falco);
    assert_eq!((w.core.counts()["play"].lobbies, w.core.counts()["play"].players), (1, 2));

    // The party starts: Fox creates the matchmaking lobby and stays in the party.
    let (matching, gs) = create_room(&w, &fox, "matchmaking");
    assert_eq!(wire::varint_field(&gs, 2).unwrap(), Some(8));
    assert_eq!(w.core.counts()["play"].players, 2, "the party seat is kept");
    assert_eq!(w.core.counts()["matchmaking"].players, 1);
    // Its Gamesync connection is the matchmaking lobby's; the party's connection still is the party's.
    let (fox_match_conn, fox_match_token, fox_match_stream, mut fox_match_rx) = open_gamesync(&w, &fox);
    assert_eq!(gsid(&w, fox_match_conn, &fox_match_token), format!("gs-{}", id(&matching)));
    assert_eq!(gsid(&w, fox_party_conn, &fox_party_token), format!("gs-{}", id(&party)));
    // The voice room and the roster's room stay the party's.
    assert_eq!(w.core.voice_room(&fox.uid).map(|r| r.lobby.to_string()), Some(id(&party)));

    // Falco follows his leader into it, and stays in the party too.
    let joined = join(&falco, &matching);
    assert_eq!(wire::repeated_bytes(wire::bytes_field(&joined, 2).unwrap().unwrap(), 12).unwrap().len(), 2);
    assert_eq!((w.core.counts()["play"].players, w.core.counts()["matchmaking"].players), (2, 2));
    let (falco_match_conn, falco_match_token, ..) = open_gamesync(&w, &falco);
    assert_eq!(gsid(&w, falco_match_conn, &falco_match_token), format!("gs-{}", id(&matching)));
    assert_eq!(gsid(&w, falco_party_conn, &falco_party_token), format!("gs-{}", id(&party)));
    // Joining again changes nothing (the game repeats the call).
    join(&falco, &matching);
    assert_eq!((w.core.counts()["play"].players, w.core.counts()["matchmaking"].players), (2, 2));

    // A document of the matchmaking lobby (the host's server key) reaches its listeners there, not the party.
    let _ = messages(&mut fox_match_rx);
    w.core.message(fox_match_conn, fox_match_stream, &Msg::new().bytes(1, "userSessions/current").msg(3, &listen(2, true, "docs/col")).0);
    let _ = messages(&mut fox_match_rx);
    let doc = Msg::new().bytes(1, "docs/col/server_key").msg(2, &Fields::new().with("server_key", Value::str("k")).encode());
    let body = Msg::new().msg(1, &Msg::new().msg(1, &Msg::new().msg(1, &doc))).into_bytes();
    w.unary(falco_match_conn, WRITE, Some(&falco_match_token), &body).unwrap();
    let c = changes(&messages(&mut fox_match_rx));
    assert_eq!(c.len(), 1);
    assert_eq!(c[0].2, "docs/col/server_key");
    let read = |conn: u64, token: &str| w.unary(conn, GET, Some(token), &Msg::new().bytes(1, "docs/col/server_key").0).unwrap();
    assert!(!read(fox_match_conn, &fox_match_token).is_empty());
    assert!(read(fox_party_conn, &fox_party_token).is_empty(), "the party lobby has its own documents");

    // The matchmaking session ends for Falco when its connection closes; his party seat stays.
    w.core.connection_closed(falco_match_conn);
    w.advance(6.0);
    assert_eq!((w.core.counts()["play"].players, w.core.counts()["matchmaking"].players), (2, 1));
    // Moving to another party leaves the old party only.
    let (other, _) = create_room(&w, &falco, "play");
    assert_ne!(other, party);
    assert_eq!((w.core.counts()["play"].lobbies, w.core.counts()["play"].players), (2, 2));
}

#[test]
fn starfox_peers_are_resolved_to_their_account_ids() {
    const QUERY: &str = "/nn.npln.auth.v1.UserService/QueryUserExternalIds";
    let w = world();
    let fox = sign_in(&w, &dev_ticket("FoxMcCloud"));
    let falco = sign_in(&w, &dev_ticket("FalcoLombardi"));
    // The request as the game builds it: parent, {users, packed [1]}; the game cuts ids to 28 characters.
    let cut = format!("tenants/current/users/{}", &falco.uid[..28]);
    let whole = format!("tenants/current/users/{}", fox.uid);
    let gone = "tenants/current/users/00000000-1111-2222-3333-444444444444";
    let ask = Msg::new().bytes(1, &cut).bytes(1, &whole).bytes(1, gone).bytes(2, [1u8]);
    let reply = w.unary(fox.conn, QUERY, Some(&fox.token), &Msg::new().bytes(1, "tenants/current").msg(3, &ask).0).unwrap();
    let entries = wire::repeated_bytes(&reply, 1).unwrap();
    assert_eq!(entries.len(), 2, "an unknown user is left out");
    let read = |e: &[u8]| {
        let ext = wire::bytes_field(e, 3).unwrap().unwrap();
        (wire::str_field(e, 2).unwrap().unwrap(), wire::varint_field(ext, 1).unwrap(), wire::str_field(ext, 2).unwrap().unwrap())
    };
    // The user is echoed as asked (the game's key); the id is the mod's account id, in hex: the user id's first 8 bytes,
    // top bit cleared (Falco's id starts ab9bb63b-29cc-5a5b, Fox's 3f1ae3c2-e9b4-5da0).
    assert_eq!(read(entries[0]), (cut, Some(1), "2b9bb63b29cc5a5b".to_owned()));
    assert_eq!(read(entries[1]), (whole, Some(1), "3f1ae3c2e9b45da0".to_owned()));
    assert_eq!(lobby::ticket_account_id("FALCOLOMBARDI"), 0x2b9b_b63b_29cc_5a5b);
    assert_eq!(lobby::ticket_account_id("FoxMcCloud"), lobby::account_id(&fox.uid));
}

/// The game keeps 28 characters of a user id and compares them with the id as it arrives: a player's id is that long, and is still the seat-ticket player everywhere.
#[test]
fn starfox_user_ids_are_the_28_characters_the_game_keeps() {
    const FRIENDS: &str = "/nn.npln.friends.v1.Friends/SubscribeFriendUsers";
    const RECV: &str = "/nn.npln.messaging.v1.Messaging/RecvMessage";
    const SEND: &str = "/nn.npln.messaging.v1.Messaging/SendMessage";
    let w = world();
    let tenant = TENANT;
    let fox = sign_in_tenant(&w, tenant, &dev_ticket("FoxMcCloud"), None).unwrap();
    let falco = sign_in_tenant(&w, tenant, &dev_ticket("FalcoLombardi"), None).unwrap();
    assert_eq!(fox.uid, starfox_rules::user_id("FoxMcCloud"));
    assert_eq!((fox.uid.len(), falco.uid.len()), (28, 28));
    assert!(lobby::users::ticket_user_id("FoxMcCloud").starts_with(&fox.uid) && fox.user.starts_with(tenant));
    // Another game's player keeps the whole id.
    assert_eq!(sign_in(&w, &dev_ticket("Ana")).uid, lobby::users::ticket_user_id("Ana"));

    // The seat roster's friends (by name) are found for the short id, and named in the short form.
    let entry = |name: &str, friend: &str| lobby::RosterEntry { session_id: String::new(), name: name.into(), alive: true, friends: vec![friend.into()] };
    w.core.roster(vec![entry("FoxMcCloud", "FalcoLombardi"), entry("FalcoLombardi", "FoxMcCloud")]);
    let (_, mut rx) = w.call(fox.conn, FRIENDS, Some(&fox.token), Some(&Msg::new().bytes(1, &fox.user).0), true);
    let first = messages(&mut rx).into_iter().next().expect("the friend list");
    let groups = wire::repeated_bytes(&first, 1).unwrap();
    assert_eq!(groups.len(), 1);
    let friend = wire::str_field(wire::bytes_field(groups[0], 2).unwrap().unwrap(), 2).unwrap().unwrap();
    assert_eq!(friend, falco.user);

    // The party: sessions, Gamesync by the short id, the member's number.
    let (party, _) = create_room(&w, &fox, "play");
    let player = Msg::new().bytes(1, "tenants/current/users/current");
    let joined = w.unary(falco.conn, &format!("{GSS}JoinGameSession"), Some(&falco.token), &Msg::new().bytes(1, &party).msg(3, &player).0).unwrap();
    assert_eq!(wire::repeated_bytes(wire::bytes_field(&joined, 2).unwrap().unwrap(), 12).unwrap().len(), 2);
    let (conn, token, ..) = open_gamesync(&w, &falco);
    assert_eq!(gsid(&w, conn, &token), format!("gs-{}", party.rsplit('/').next().unwrap()));

    // The delegation token goes to the leader under the id the game holds, which now is the whole id.
    let (_, mut inbox) = w.call(fox.conn, RECV, Some(&fox.token), Some(&Msg::new().bytes(1, &fox.user).0), true);
    let _ = messages(&mut inbox);
    let message = Msg::new().bytes(1, "reissue_delegation_token");
    let send = Msg::new().bytes(1, "tenants/current/users/current").bytes(2, format!("tenants/current/users/{}", fox.uid)).msg(3, &message).bytes(4, "r1");
    w.unary(falco.conn, SEND, Some(&falco.token), &send.0).unwrap();
    let got = messages(&mut inbox);
    assert_eq!(got.len(), 1);
    assert!(got[0].windows(falco.user.len()).any(|x| x == falco.user.as_bytes()), "the sender, by the id its sessions carry");
}

/// A search (START MATCHMAKING) is the player's second session: the party seat stays, the matched players'
/// own Gamesync connections are the matchmaking lobby's, and the block list the game asks for there is listed.
#[test]
fn starfox_search_keeps_the_party_and_lists_the_block_list() {
    let w = world();
    let tenant = TENANT;
    let mut fox = sign_in_tenant(&w, tenant, &dev_ticket("FoxMcCloud"), None).unwrap();
    let mut falco = sign_in_tenant(&w, tenant, &dev_ticket("FalcoLombardi"), None).unwrap();
    let (fox_party, _) = create_room(&w, &fox, "play");
    let (fox_party_conn, fox_party_token, ..) = open_gamesync(&w, &fox);
    create_room(&w, &falco, "play");
    open_gamesync(&w, &falco);
    search(&w, &mut fox, "mm_config_rookie");
    search(&w, &mut falco, "mm_config_rookie");
    w.advance(40.0);
    assert_eq!(w.core.counts()["play"].players, 2, "both party seats are kept");
    let (session, members) = assignment(&mut fox).expect("matched");
    assert_eq!(members.len(), 2);
    assert!(assignment(&mut falco).is_some());
    let id = |name: &str| name.rsplit('/').next().unwrap().to_owned();
    let (conn, token, ..) = open_gamesync(&w, &fox);
    assert_eq!(gsid(&w, conn, &token), format!("gs-{}", id(&session)));
    assert_eq!(gsid(&w, fox_party_conn, &fox_party_token), format!("gs-{}", id(&fox_party)));
    // Nobody blocks anybody: an empty list, not a refusal.
    let list = Msg::new().bytes(1, "docs/__bl").varint(2, 20);
    assert_eq!(w.unary(conn, LIST, Some(&token), &list.0), Ok(Vec::new()));
    // A document of the collection is listed.
    let doc = Msg::new().bytes(1, "docs/__bl/x").msg(2, &Fields::new().with("b", Value::str("y")).encode());
    w.unary(conn, WRITE, Some(&token), &Msg::new().msg(1, &Msg::new().msg(1, &Msg::new().msg(1, &doc))).into_bytes()).unwrap();
    let listed = w.unary(conn, LIST, Some(&token), &list.0).unwrap();
    let docs = wire::repeated_bytes(&listed, 1).unwrap();
    assert_eq!(docs.len(), 1);
    assert_eq!(wire::str_field(docs[0], 1).unwrap().as_deref(), Some("docs/__bl/x"));
}

/// `n` players signed in, each in its own party lobby, as the game does before a search.
fn pilots(w: &World, n: usize) -> Vec<Player> {
    (0..n)
        .map(|i| {
            let p = sign_in_tenant(w, TENANT, &dev_ticket(&format!("Pilot{i}")), None).unwrap();
            create_room(w, &p, "play");
            p
        })
        .collect()
}

/// The lobby a search was sent to, if any yet.
fn sent_to(p: &mut Player) -> Option<String> {
    assignment(p).map(|(lobby, _)| lobby)
}

/// The members as `p` reads them in its session's member collection: user id -> (number, side).
fn members(w: &World, p: &Player) -> std::collections::BTreeMap<String, (i64, String)> {
    let (conn, _, stream, mut rx) = open_gamesync(w, p);
    let _ = messages(&mut rx);
    w.core.message(conn, stream, &Msg::new().bytes(1, "userSessions/current").msg(3, &listen(2, true, "docs/__us")).0);
    let text = |f: &Fields, k: &str| f.get(k).and_then(Value::as_str).unwrap_or_default().to_owned();
    changes(&messages(&mut rx))
        .iter()
        .map(|c| {
            let Some(Value::Int(n)) = c.3.get("ussid") else { panic!("no number") };
            (text(&c.3, "uid"), (*n, text(&c.3, "tn")))
        })
        .collect()
}

/// Everyone meets in one match until it has 8 players, also once it is being played; only then does another open.
#[test]
fn public_matches_fill_up_before_another_opens() {
    let w = world();
    let mut p = pilots(&w, 10);
    // The two kinds of search meet (a newcomer's and a regular's). Two players are enough to start.
    search(&w, &mut p[0], "mm_config_rookie");
    search(&w, &mut p[1], "mm_config_eight_player_backfill");
    w.advance(11.0);
    let first = sent_to(&mut p[0]).expect("started");
    assert_eq!(sent_to(&mut p[1]), Some(first.clone()));
    open_gamesync(&w, &p[0]);
    // Minutes into the match, the next six take its free seats at once.
    w.advance(60.0);
    for i in 2..8 {
        search(&w, &mut p[i], if i % 2 == 0 { "mm_config_rookie" } else { "mm_config_eight_player_backfill" });
        assert_eq!(sent_to(&mut p[i]), Some(first.clone()), "player {i}");
    }
    let seen = members(&w, &p[7]);
    assert_eq!(seen.len(), 8);
    assert_eq!(seen[&p[0].uid].0, 1, "the host keeps the lowest number");
    assert_eq!(seen.values().filter(|m| m.1 == "fox").count(), 4, "four on each side");
    // It is full: the next two start another.
    search(&w, &mut p[8], "mm_config_rookie");
    search(&w, &mut p[9], "mm_config_rookie");
    assert_eq!(sent_to(&mut p[8]), None);
    w.advance(11.0);
    let second = sent_to(&mut p[8]).expect("started");
    assert_ne!(second, first);
    assert_eq!(sent_to(&mut p[9]), Some(second));
}

/// The game reads only the numbers 1 to 16 and makes the lowest the host (and a party's leader): a session counts its
/// own members, however many players the server has seen, and in the order they came.
#[test]
fn members_are_numbered_in_their_session() {
    let w = world();
    let mut p = pilots(&w, 20);
    // The party of the 20th player: the 1st joins it, and the 20th still leads.
    let (party, _) = create_room(&w, &p[19], "play");
    let player = Msg::new().bytes(1, "tenants/current/users/current");
    w.unary(p[0].conn, &format!("{GSS}JoinGameSession"), Some(&p[0].token), &Msg::new().bytes(1, &party).msg(3, &player).0).unwrap();
    let seen = members(&w, &p[0]);
    assert_eq!((seen[&p[19].uid].0, seen[&p[0].uid].0), (1, 2));
    // A match of the last to come.
    search(&w, &mut p[18], "mm_config_rookie");
    search(&w, &mut p[17], "mm_config_rookie");
    w.advance(11.0);
    assert!(sent_to(&mut p[18]).is_some() && sent_to(&mut p[17]).is_some());
    let seen = members(&w, &p[17]);
    assert_eq!((seen[&p[18].uid].0, seen[&p[17].uid].0), (1, 2));
}

/// The match is the host's: once they are gone nobody is sent to it, and a private match is nobody's to fill.
#[test]
fn a_match_without_its_host_takes_nobody() {
    let w = world();
    let mut p = pilots(&w, 5);
    create_room(&w, &p[4], starfox_rules::PRIVATE_MODE);
    search(&w, &mut p[0], "mm_config_rookie");
    search(&w, &mut p[1], "mm_config_rookie");
    w.advance(11.0);
    let first = sent_to(&mut p[0]).expect("started");
    let (host, ..) = open_gamesync(&w, &p[0]);
    open_gamesync(&w, &p[1]);
    w.core.connection_closed(host);
    w.advance(6.0);
    assert_eq!(w.core.counts()["mm_config_rookie"].players, 1, "the other one has not left yet");
    search(&w, &mut p[2], "mm_config_rookie");
    search(&w, &mut p[3], "mm_config_rookie");
    w.advance(11.0);
    let second = sent_to(&mut p[2]).expect("started");
    assert_ne!(second, first);
    assert_eq!(sent_to(&mut p[3]), Some(second));
    assert_eq!(w.core.counts()[starfox_rules::PRIVATE_MODE].players, 1);
}
