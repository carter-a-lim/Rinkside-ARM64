# EASHL > Lobby

The game still ships EA's OSDK lobby (NHL 360-era "Community > Lobby"; on RinkSide it is
EA SPORTS Hockey League > Lobby, where Drop-In Game was, and the main menu has no Community): a room
list, rooms with their members, chat and the games made from them, and the
game's own Create Game Session / side select / lineup screens. RinkSide
serves it from the Blaze server. The full-screen frontend draws its own session browser
using that same room subscription and join flow.

## Native lobbies and Lobby Setup

With the native theme enabled, the Lobby screen displays a room and session guide
in place of the server's Xbox-only image. Team Play shows member and session
shortcuts above the player list. Both read the footer's controller preference
when the screen opens. Set `NHL_BUTTON_ICONS=ps` or `NHL_BUTTON_ICONS=xbox` before
launch to override detection when both controllers are connected.

`WithLobbyForm` (`online/client/lobby/lobby_menu_assets.inc`, the same appended
ActionScript block the main menu's `WithDirectLobby` uses) wraps
`setFiltersVisible` to always hide the view carousel: hiding `mcCarousel` once
in `initializeFilterCarousel` is not enough, because `setStateByRoomCount`
re-shows it via `setFiltersVisible(true)` when the room list loads, and its
`l.png` picture then bleeds over the guide's card backgrounds.

In a standard Team Play session with Club Rules, the Side Select header shows the current
format. The host can open **Lobby Setup** with PlayStation Create/Share, Xbox
View or F6. Use left/right to pick the format and Cross, A or Enter to apply.
Circle, B or Escape cancels. This small dialog works with the full-screen menu off.

- Going to 5v5 keeps current teams and positions.
- Going to 3v3 requires eight or fewer players. Everyone returns to the middle
  and picks a legal position again.

The native Side Select timer reports the session count every 250 ms. The shortcut
expires on exit or after 1.5 seconds without an update. The server checks host
authority, session state and capacity. Everyone must reach Side Select with a
compatible client, and changes must be at least four seconds apart.

## Full-screen Team Play

Choose Team Play with A or create a custom room with Y. When both formats have open sessions,
**EASHL Drop-In** and **Threes Arcade** each have a row of three cards. Move up or down
between rows and left or right to see more sessions. A single group uses both rows.
Threes Arcade cards have a blue background and an orange stripe. The classic room list
marks Arcade before the host name. The session ID, format, occupancy and free slots identify a game. The cursor follows the game ID across
refreshes. Move with the stick or D-pad, press A to confirm joining, X to create and B to leave.
RB is a room invite. To invite friends directly to a session, first create or join it and
click the left stick at Side Select when using the game tunnel. Custom rooms use the same session cards. The classic menu retains member-based browsing.

In **Create Game Session**, set **Private** on and **Use EASHL Player** off. Use left and
right on **Custom Roster** to choose a roster save or leave it Off. Invite friends from Side
Select. Guests who need a download automatically get the roster save list. They can save
a copy or back out to join without saving. Starting waits for all accepted guests to load. See [Private roster saves](client-online.md#private-roster-saves).

Click a room or session to select it directly. In Create Lobby, type a name and optionally a
password (3 to 12 characters, no spaces in passwords). Tab or LB switches fields. Enter or Start
advances from the name and submits from the password. D-pad moves around the keyboard, A types,
Y changes case, X deletes and B cancels. Locked rooms prompt for a masked password before joining.
The full-screen editor uses the first room logo and default game options.

`WithLobbyForm` wraps the room list and create movie. The host submits through onCreateRoom
and guests use attemptJoinSelectedRoomWithPassword. Form text passes through one-shot Apt string
replies on the guest thread. The password is never put into an RSgrid trace. The server
checks the password. Classic mode retains the native keyboard.

`WithSessionGrid` in `shared/frontend/branding_assets.cpp` appends an action to the cached room movie.
Every 500 ms the visible grid looks up distinct game IDs in the room's member data through
GetLobbyGame. Private entries, and matches that take no joiner, are excluded; a match that takes
one is listed with its open positions (`RSNOPEN`) and "IN PROGRESS" with its period and clock. The
same script rewrites each game row's name field (see the classic room flow). The Apt trace callback publishes
RSgrid records to `online/client/lobby/lobby_positions.cpp`, which swaps complete snapshots and excludes
full sessions. Each synchronous query reads its reply once on the same Apt thread through
the existing IsSelectPlayNowOnBoot handler. The room's custom input callback handles navigation
and resolves the chosen game back to a member for onJoinSelected. Roster downloads retain the
selected game ID. No member action menu is required.

## Classic room flow

1. **EASHL > Lobby** (also the main menu's Lobby, under Leaderboards): the room list. A view ("RinkSide") with one permanent
   room, *Team Play Lobby*, whose population is everyone in Team Play now
   (searching, in a session's lobby or playing: `RoomsComponent.Population`,
   refreshed every 5 s by Presence), with skill / DNF / type (Unranked) / mode
   details; Y makes a player room (Player Rooms category, Team Play too), with a
   password if its maker gives one: it shows a lock and asks for the password. A player room is always
   Team Play (the server sets its OSDK mode, whatever Create Room's Game Mode says).
   The band over the list (the view carousel's tile, widened by `ui_patch.patch_room_list`)
   shows the view's picture `l.png`: how the lobby works (a room's screen gets the room's
   `r.png`, empty: without it, it would show the room list's) (`tools/content/lobby_picture.py` draws them into `online/matchserver/web/`). The game loads
   them with ProtoHttp from `RoomsComponent.PictureUrl`: plain HTTP to the match server's port
   at CoreServerIp, an address of at most 31 characters (the game cuts longer ones, and then
   the extension check fails), `.png`/`.gif`/`.jpg`.
2. **A room**: everyone in it (sorted by gamertag), chat (LB), invite to the
   room (RB). Each game is one row (the Rust server, `rooms.rs` `sync`): its first player's,
   with a controller icon, reading "Player1's Lobby   5v5  2/12" while it is set up and
   "Player1's Lobby   5v5  2nd 12:34" while it plays; its other players are not listed
   apart ([mid-match-join.md](mid-match-join.md)). The server adds the `band` game-list
   attribute ("5v5  2/12"); `tools/content/ui_patch.py` patches `room.big` to show it in the
   member row's narrow `txtSkillLevel` field, and the room script (`WithSessionGrid`) moves it
   into the name field, where it fits. Selecting them
   shows that game's players and open slots; A on them offers
   **Join Game Session**. X **Create Session** opens the game's Create Game
   Session screen (the host's settings: mode, players, DNF, private, co-op /
   club rules, period length, rules). A Private (invite-only) session is in no
   room's game list (`GameManager.Matches`): its players invite friends to it.
   **Invite to Game** on a player makes a session and sends them an invite, and
   RS **Invite Friends** in a session opens the overlay's friends list (`XamShowFriendsUI`,
   `online/client/social/friends_invites.cpp`). Both go through the match server's game tunnel, which
   delivers invites between friends, GM Connected league mates and players in one lobby
   room (the Blaze server's presence: `Presence.room_mates`). Without the tunnel (a test
   rig without `-Tunnel`) the game's own Xbox Live invite fails with a server error.
   OTP Club Rules start on and an Ejections row (off) follows Penalties; the session
   carries `Ejections` and `online/client/match/match_rules.cpp` decides by it
   (`online/client/lobby/session_settings.cpp`; the lobby's sessions use the room view
   `O_V_ROOM`).
3. **The session** is the mode's normal game setup: Versus goes to Select
   Teams (sides, Ready) and Select Jerseys; Team Play to Side Select (sides,
   the countdown) and Starting Lineups, on a dedicated game server. Leaving,
   host departure, disconnects and players joining during the countdown are
   handled by those flows as in Play a Friend / Play With Friends.

## How it works

| Piece | Where |
|---|---|
| Menu: EASHL's Drop-In Game is Lobby; the main menu has Leaderboards, no Community | `tools/content/ui_patch.py` (`club_lobby`, `root_menu_items`) |
| Rooms (component 21): views, categories, rooms, members | `online/blazeserver/Components/Blaze/RoomsComponent.cs` |
| Room chat (Messaging to component 21) | `MessagingComponent.cs` |
| A room's games: `getUserSetGameListSubscription` | `GameManager.SubscribeUserSet`, answered in `ZamboniCoreServer.cs` |
| Game browser lists (per subscription, criteria, removals) | `GameManager.cs` (`GameList`, `Matches`, `SubscribeUserSet`, `UpdateGameLobbies`) |
| Who is in which game (session data ULST, game objects 4/1) | `ServerManager.SetUserGame`, called from `ServerGame.cs` |
| Team Play's room category for the client | `UtilComponent.cs` (`OSDK_OTP_ROOM_CAT_ID`) |

Protocol, in the order the game uses it:

- At sign-in: `selectViewUpdates(1)` (the server answers, then sends
  `RoomViewAdded`) and `toggleJoinedRoomNotifications`.
- Room list: `selectCategoryUpdates(view)` -> `RoomCategoryAdded` and
  `RoomAdded` for each, after the answer; `RoomPopulationUpdated` as rooms fill.
- `joinRoom` -> `JoinRoomResponse` (view, category, room, member); then, for
  each member pair, `UserSessions UserAdded` + extended data *before*
  `RoomMemberJoined` (a member is only a Blaze id; without the user the game
  does not list them). `leaveRoom`, sign-off -> `RoomMemberLeft`; a host who
  leaves -> `RoomHostTransfer`; an empty player room -> `RoomRemoved`.
- The room screen subscribes to the room's games with
  `GameManager::getUserSetGameListSubscription` (user set = the room,
  `21/1:<room id>`); the SDK declares no response, the game wants a
  `GetGameListResponse`. Then `NotifyGameListUpdate` for that list.
- Create Session: Versus -> `createGame` (peer to peer), Team Play ->
  `resetDedicatedServer`; both carry `OSDK_roomId`, `OSDK_categoryId`,
  `OSDK_gameMode`, `OSDK_rosterVersion`. Join -> `joinGame` (JOIN_BY_BROWSING).

### What the game wants (found in its code)

Found with runtime probes (temporary `REX_FUNC` overrides logging the OSDK
lobby adaptor's calls) and the recompiled code; the guest addresses are the
NHL Legacy title's.

- The client's Rooms TDF tables (guest `0x823280F0`...) have the SDK's
  members, so the SDK's Rooms structs are used as they are.
- The room module lists a view only if all its checks pass (`sub_82E870C0`);
  one looks the view's `OSDK.sponsoredeventid` up among the sponsored events
  and hides the view when there is none (`sub_82F264D0`). So: no sponsored
  event id at all.
- OSDK metadata booleans are true only when the value starts with T/t/Y/y
  (`sub_82EABA58`): `"true"`, never `"1"`.
- `OSDK.games` on a room = Create Session (room meta `bCanCreateGame`,
  `sub_82E9EE48`); `OSDK.createrooms` on the view = Create Room;
  `OSDK.type` 1 = Unranked; `OSDK.mode` 1 = Online Versus Play, 3 = Online
  Team Play. The keys the game reads are in the table at guest `0x83A57140`.
- The room's player list asks each user for their game (`sub_832C0878`) and
  looks it up in the room's game list; Blaze keeps it in the user's session
  data object list (ULST).

## Testing

`tools\e2e\online_test.ps1 [-Otp]` with the dev pad (see
[in-game-chat](in-game-chat.md)). The menu patch must be in the test game's
`_mods` (`py tools\content\ui_patch.py --game <game>` writes all menu patches).

Tested with two copies (2026-10-31):

- Room list, rooms, populations, Create Room offered; both players see each
  other in a room; leaving a room; a killed copy is taken out of its room and
  the others' list updates.
- Versus: P1 creates a session from the Versus Lobby room; P2 sees it on P1
  in the room, Join Game Session, both in Select Teams, Ready, Select Jerseys;
  the host leaving ends it for both.
- Team Play (`-Otp`): P1 creates a session from the Team Play Lobby room (a
  dedicated game server starts), P2 joins it from the room, both in Side
  Select with the countdown, pick sides, Starting Lineups.

- Player rooms (the game's own keyboard, driven with the dpad): Create Room
  with a name, password and logo; it appears with a lock in the other copy's
  list; a wrong password is refused ("incorrect password"), the right one
  admits; when the host leaves the next member becomes host (the list's
  "Room Host" shows the creator); when the last member leaves the room
  disappears from the others' lists.
- Room chat (`rcht` messages to the room) reaches the server and comes back
  to the sender, but other members' screens do not show it. Not pursued:
  RinkSide's own chat covers it.

What the game itself does not offer here:

- Kick / ban and handing over the host are lounge actions
  (`OSDK_AP_LOUNGE_KICK`); a normal room's player menu has only Invite to
  Game, Report Abuse, Send Message, Gamer Card and Player HUB. The server's
  kickUser / transferRoomHost are ready if lounge rooms are ever turned on.
- "Invite a player to this room" (RB) opens the Player Hub address book,
  which RinkSide turns off, so it does nothing.

## Limitations

- Rooms are not stored: a server restart empties them (players sign in
  again anyway).
- Team Play sessions need the dedicated game servers, as Play With Friends.
- The room screens still show the "Access My Player Hub" (R3) and "Invite a
  player to this room" (RB) hints; both need the Player Hub, which is off
  (`ui_patch.player_hub_off`), so they do nothing.
- One view and two permanent rooms; more (per mode, per region) are a list
  in `RoomsComponent`'s static constructor.

Tested 2026-11-05 (rig with `-Tunnel`): the room list's and a room's pictures; Invite to
Game from a room to a player who isn't a friend (delivered, accepted, both in Side Select);
RS Invite Friends opening the friends list (its list is the overlay's, driven by a real
controller, not the test pad).

Tested 2026-11-05 (rig, `menu-revamp`): EASHL > Lobby, Team Play Lobby count (0, 1, 2), a
lobby session (Club Rules on, Ejections off/on, both copies deciding the same rules), the
second copy joining it, an invite-only session hidden (no Join Game Session), and a password
room (lock, wrong password refused, right one admits, its session is Team Play and joinable).
