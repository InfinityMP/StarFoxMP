# Changelog

What changed for players in each SpaceAnimalsMP release, newest first. The Release workflow takes a release's notes from
its entry here: a `## <version>` heading, then the entry, with no other `## ` heading inside it.

## 0.3.4 - 2026-12-12

These are changes to the server: they reach you when the server you play on is updated. The mod itself is the same as 0.3.3.

- **A safer lobby.** A malformed request can no longer bring the lobby down, and requests from players who haven't signed in are refused.
- **A stricter relay.** A public server's relay only carries game traffic between players.

## 0.3.3 - 2026-12-11

- **A changed privacy policy is asked about again.** When the server's privacy policy changes, the mod asks you to read and accept the new one at the next start. Until you do, friends and invitations are paused. If the server requires it before you play, accept it and the game connects without a restart.
- **A search keeps its place.** On updated servers, a search waiting for a seat in a match no longer moves to a match that opened in the meantime.
- **For server hosts.** The built-in privacy policy no longer names the mod. A server that uses it now serves a new version, so its players are asked to accept it once more.

## 0.3.2 - 2026-12-11

These are changes to the server: they reach you when the server you play on is updated. The mod itself is the same as 0.3.1.

- **Public matches fill up.** A search now joins a match that has a free seat, even one already being played, and a new match opens only when every other one is full. Before, a match took nobody after it started, so players ended up spread over several half-empty ones.
- **Matches start on busy servers.** Once 16 players had signed in to a server since it started, a match made only of later players had no host and never began.
- **The player who made the party leads it.** Before, a friend who had signed in to the server earlier could take the lead on joining.

## 0.3.1 - 2026-12-11

- **A new name.** StarFoxMP is now SpaceAnimalsMP, the online mod for SpaceAnimalsRecomp. Your gamertag, friends and settings stay as they are, and the mod still updates by itself. Its files are still called `starfoxmp`.
- **Friends on 0.3.0.** You still see and invite friends who haven't updated yet.
- **For server hosts.** One option, `--identity`, lets a server use the players' Infinity accounts.

## 0.3.0 - 2026-12-10

- **An official server.** The server list is filled in: open ONLINE and the mod finds SpaceAnimalsMP's servers by itself. You can still type the address of a friend's server.
- **One gamertag for every Infinity game.** On the official server, your gamertag, PIN and friends are kept by Infinity, the account service shared with MKWMP. If you already have a gamertag there, sign in with it and its PIN. Other servers can still keep their own accounts. The provider in the ONLINE tab is now called Infinity.
- **See what your friends play.** The friends list names the game each friend is in, this one or another Infinity game. Friends in another game aren't offered an invitation to this one.
- **ONLINE BATTLE takes you through the setup.** Without a gamertag, it opens the setup first and goes on by itself when you finish. An account made there works right away, without restarting the game.
- **Searching with friends.** A party now searches together and stays together. New and experienced players meet in the same search, each team gets at least one player, and a search can last up to an hour.
- **Invitations.** They now work from the main menu, after a match and after a search that failed.
- **Works on a fresh install.** The mod now gets the server's certificate from the server itself. Before, a copy without that file stayed offline.
- **Clearer updates.** If an update can't be installed, the mod says why at once and how to install it by hand.
- **Linux.** The mod now runs on older systems too, including Steam's own runtime.

**Known limit:** matches between players on two different home networks haven't been tested yet. If one doesn't connect, please send a report from ONLINE > Report a bug.

**Runtime:** use [the latest SpaceAnimalsRecomp](https://github.com/InfinityMP/SpaceAnimalsRecomp/releases/latest). If you have an older version, install this one by hand once: older launchers won't offer it.

## 0.2.0 - 2026-12-08

- **ONLINE tab.** The mod's tab is now called ONLINE. It walks you through getting connected in four steps: choose a provider, choose a server, register or sign in with a gamertag, and accept the server's privacy policy. Connection, Servers and Profile appear once you're set up.
- **Servers.** A server browser shows each server's ping, players, region and version. You can also type an address and check it before using it, and the directory address moves under Advanced.
- **Connection.** Shows which server you're on, its version and whether your mod is compatible, the ping, your privacy policy status, and buttons to switch server or disconnect.
- **Profile.** Your gamertag card. Your PIN stays hidden until you ask to see it. From here you can check your sign-in, use another gamertag, sign out, or delete your profile.
- **Friends drawer.** Open it with **Y** (F on a keyboard) while the overlay is open. It lists friends in the game first, then online, then offline, with invites, pending requests and Add friend.
- **Friend notices.** You get a notice when a friend comes online, sends you a request or accepts yours, and after each friends action you take.
- **Hold to accept.** Invitations and friend requests show a ring: hold A to accept, press B to dismiss. This needs [SpaceAnimalsRecomp 1.2.1 or newer](https://github.com/anarqz/SpaceAnimalsRecomp/releases/latest); older versions show a text bar instead.
- **Discord welcome.** It appears once, the first time you open the ONLINE tab, never at game start.
- **25 languages.** The menus follow the runtime's menu language.

**Runtime:** use [SpaceAnimalsRecomp 1.2.1 or newer](https://github.com/anarqz/SpaceAnimalsRecomp/releases/latest). Coming from the official 1.2.0, install it once by hand: a 1.2.0 launcher only checks the official repository for updates.

## 0.1.1 - 2026-12-08

- **Hitch report.** When a frame runs slow in online mode, the mod's log now says where the time went.

## 0.1.0 - 2026-12-08

- **First release.** The mod connects the game's online mode to community SpaceAnimalsMP servers.
- **The mod's page.** In the runtime's menu: Online, Debug mode, Report a bug, Updates and Community.
- **Servers.** A server browser, filled from a server directory you choose.
- **Friends.** Game invitations between friends.
- **Updates.** The mod finds its new versions and installs them with its own updater.
