"""Patches to the game's menus (Apt UI scripts inside fe/ion *.big archives),
written to <game>/_mods like the rosters, so tools/content/roster_pack.py ships them
in the roster pack.

Online Versus: Ranked Quick Match and Play a Friend only (no Custom Match Search, no
"Invite Xbox Live Party Member" / "Invite Xbox Live Party": friends are invited from Play a
Friend). matchmakingscreen's script gives its carousel

    numAssets = (_global.PLATFORM == "PS3") ? 3 : 4

and the tiles are quick match, custom, friend, party, so the party tile goes with 3. The
friend tile changes places with custom (MATCHMAKING_ORDER) and the count becomes 2. In Apt
bytecode:
    ... a2 66 49 12 9d <6> b5 03 99 <4> 02 b5 04 87    ("PS3" Equals Not If, push 3, Jump, push 4, StoreRegister)

Play > Online: GM Connected (its league service is online/matchserver/gmconnected.py),
Online Versus Play, Online Team Play, Online Shootout and the EA SPORTS Hockey League.
mainmenuitems' script fills objMainMenu.itemOnline with six itemOnline.push()
calls; EA SPORTS Arena's
({cbDynamic: gDynamicArenaMenuCB, ...}) becomes "push 0, pop" (59 17) of the
same length. Community stays as a root menu, with Lobby (OSDK_LOBBY) and
Leaderboards. Its Player Hub (OSDK_AP_VIEW_HUB) and My Highlights (TXT_LOCAL_MEDIA)
are dropped. Hockey Ultimate Team drops Team of the Week only (older packs also dropped
Trading, Stats and Tournaments). Leaderboards: A and R3
on a row do nothing (no player popup, no Player Hub).

Online period lengths: 3 minutes besides 5/10/15/20 (the setting itself is
native, see online/client/match/period_length.cpp; this is the search criteria's list). onlinehelpers' script
fills ePeriodLength.OPTION_LABELS (text keys) and .OPTIONS (minutes) with two
initArray blocks; they are rewritten in place (the same length, the spare bytes
"push 0, pop") with a 3MIN label (a new string in the archive's constant file,
the text added by tools/content/roster_default.py) and 3.

Apt bytecode: push reg b9 nn, push constant a3 hi lo (constant file item = the
index + 6 in onlinehelpers), push byte b5 nn, getMember 4e, setMember 4f,
initArray 42, pop 17.

The archive entry is RefPack-compressed. When the bytes to change are all
literals in the compressed stream they are changed in place (the archive stays
the same size and nearly every byte the same, which keeps the pack small);
otherwise the entry is stored recompressed (literal runs only).

    python tools/content/ui_patch.py --game "<...>/NHL Legacy/game"
"""
import argparse
import pathlib
import struct
import zlib

import roster_pack

MATCHMAKING = "fe/ion/online/screens/matchmaking/matchmakingscreen.big"
# push "PS3" (constant 0x66), Equals2, Not, If: then push 3 / push 4 for the tile count.
PS3_TEST = bytes((0xA2, 0x66, 0x49, 0x12, 0x9D))
TILE_COUNTS = bytes((0xB5, 0x03, 0x99, 0, 0, 0, 0, 0x02, 0xB5, 0x04, 0x87))

# The carousel's tiles by index: the OPTION_* and BUTTON_INDEX_* numbers, the tile names and
# help texts (arrays of 4, pushed last first), the search functions (initiateSearchQuick r7,
# Custom r8, InviteFriend r9, InviteParty r6) and the setting views of each tile. Custom (1)
# and Play a Friend (2) change places everywhere, so a carousel of 2 is quick match, friend.
# The tile's picture is matchMakingCarouselIcons/match_<index + 1>: match_2 becomes match_3's
# (MATCHMAKING_ICON).
def _swap_pushes(prefix, a, b, rest):
    return (bytes.fromhex(prefix + a + b + rest), bytes.fromhex(prefix + b + a + rest))


MATCHMAKING_ORDER = (
    # BUTTON_INDEX_SEARCH_SPECIFIC = 1, BUTTON_INDEX_INVITE_FRIEND = 2
    (bytes.fromhex("b901a301635a4fb901a30164b5024f"), bytes.fromhex("b901a301645a4fb901a30163b5024f")),
    # OPTION_CUSTOM_MATCH = 1, OPTION_PLAY_FRIEND = 2
    (bytes.fromhex("b901a2e65a4fb901a2e7b5024f"), bytes.fromhex("b901a2e75a4fb901a2e6b5024f")),
    _swap_pushes("b901a241a301ca", "a301cb", "a301cc", "a301cdb50442"),  # GAME_MODE_HELP_TEXT
    _swap_pushes("b901a242a301ce", "a301cf", "a301cc", "a301d0b50442"),  # ..._MULTIPLAYER
    _swap_pushes("b901a243a301d1", "a301cb", "a301cc", "a301cdb50442"),  # ..._NO_PARTY
    _swap_pushes("b901a244a301d1", "a301cf", "a301cc", "a301d0b50442"),  # ..._NO_PARTY_MULTIPLAYER
    _swap_pushes("b901a24da301d2", "a301d3", "a301d4", "a301d5b50442"),  # GAME_MODE_OPTION_NAMES
    _swap_pushes("b901a24ba301d6", "a301d7", "a301d4", "a301d8b50442"),  # ..._MULTIPLAYER_UNRANKED
    _swap_pushes("b901a24ca301d6", "a301d7", "a301d4", "a301d5b50442"),  # ..._MULTIPLAYER_RANKED
    _swap_pushes("a287b906", "b909", "b908", "b907b50442"),            # mArrMatchmakingFunctions
    _swap_pushes("", "59b901af07a28a52", "59b901af07a28b52", "59b901af07a24552b50442"),  # mArrButtonViews
)
MATCHMAKING_TILES = 2
MATCHMAKING_ICONS = "fe/ion/external/ion_online/artassets/matchmakingcarouselicons/"
MATCHMAKING_ICON = {MATCHMAKING_ICONS + "match_2.big": MATCHMAKING_ICONS + "match_3.big"}


MAIN_MENU = "fe/ion/game/menus/mainmenuitems.big"
# The menu items to drop: Play > Online's EA SPORTS Arena and Online Team Play (Team Play
# sessions are made in Lobby > Team Play Lobby); Community's Player Hub and My Highlights
# (Community itself is gone, see ROOT_MENU_ITEMS).
DROPPED_MENU_ITEMS = tuple(bytes.fromhex(h) for h in (
    "a200a244a3019a71af43a302c174b503435aae2ca302c04ea3018c5d",
    "a200a22aa20ea20fb502435aae2ca302c04ea3018c5d",
    "a200a302cfa20ea20fb502435aae2ca302444ea3018c5d",
    "a200a302b4a20e75a22e73b503435aae2ca302444ea3018c5d",
))
# objMainMenu.arrRootMenu.push(item) of one item object (the object's code, then this).
ROOT_PUSH = bytes.fromhex("5aae2ca3019d4ea3018c5d")
# The main menu: Play, Leaderboards, Lobby, Customize, then the Featured header and its modes.
# Community ({name: TXT_COMMUNITY, subMenu: arrCommunity}) becomes Leaderboards ({name:
# Leaderboards, screenID: "$online$"}, as Community > Leaderboards was; the menu callback
# goes by the name). Featured's Hockey Ultimate Team, the rivalry item (only shown while a
# rivalry is on), Live The Life and NHL 94 Anniversary Mode become Online Versus Play
# ({name, screenID: "$online$"}), EA SPORTS Hockey League (buildEASHLMenu(), as Play >
# Online's), Hockey Ultimate Team and GM Connected ({name: TXT_UNICORN_MODE, subMenu:
# arrMudMenu}), the same items as Play's; the bytes left over are no-ops. Live The Life
# and NHL 94 stay in Play (Career and Single Game).
COMMUNITY_ITEM = bytes.fromhex("a200a301c1a201ae2ca302ce4eb50243")
LEADERBOARDS_ITEM = bytes.fromhex("a200a302d0a20ea20f") + bytes.fromhex("59175917") + bytes.fromhex("b50243")
HUT_ITEM = bytes.fromhex("a200a301a7a20e75a301bc59ae2ca3021a52b50343") + ROOT_PUSH
FEATURED_ITEMS = HUT_ITEM + (
    bytes.fromhex("a200a244a3019a71a302c64eb50243") + ROOT_PUSH +   # rivalry (cbDynamic)
    bytes.fromhex("a200a301b8a201ae2ca302294eb50243") + ROOT_PUSH +  # TXT_BE_A_PRO_MODE
    bytes.fromhex("a200a302c7a20e75a22e74b50343") + ROOT_PUSH)       # TXT_CLASSIC_MODE
NEW_FEATURED_ITEMS = (
    bytes.fromhex("a200a228a20ea20fb50243") + ROOT_PUSH +     # OnlineVersusPlay
    bytes.fromhex("59a2423d") + ROOT_PUSH +                   # buildEASHLMenu()
    HUT_ITEM +
    bytes.fromhex("a200a231a201ae2caf32b50243") + ROOT_PUSH)  # TXT_UNICORN_MODE (GM Connected)


# Under Leaderboards, the lobby: {name: OSDK_LOBBY, screenID: "$online$"}, the item Community > Lobby
# was and EASHL > Lobby opens (the menu callback goes by the name: gLoginMenuAction with
# gLoadRoomListCb). Both are pushed by one arrRootMenu.push(Leaderboards, Lobby) (arguments last
# first, then their count), and the items after them move down into the Featured items' spare bytes.
LOBBY_ITEM = bytes.fromhex("a200a302d1a20ea20fb50243")
LEADERBOARDS_AND_LOBBY = (LOBBY_ITEM + bytes.fromhex("a200a302d0a20ea20fb50243") +
                          bytes.fromhex("b502ae2ca3019d4ea3018c5d"))


def root_menu_items(script):
    """The main menu script with Leaderboards and Lobby for Community and the new Featured modes."""
    if script.count(COMMUNITY_ITEM + ROOT_PUSH) != 1 or script.count(FEATURED_ITEMS) != 1:
        raise ValueError("the main menu's items were not found (unexpected game version?)")
    start = script.index(COMMUNITY_ITEM + ROOT_PUSH)
    middle_at = start + len(COMMUNITY_ITEM + ROOT_PUSH)
    featured_at = script.index(FEATURED_ITEMS)
    end = featured_at + len(FEATURED_ITEMS)
    if featured_at < middle_at:
        raise ValueError("the main menu's items are not in the expected order (unexpected game version?)")
    code = LEADERBOARDS_AND_LOBBY + script[middle_at:featured_at] + NEW_FEATURED_ITEMS
    if len(code) > end - start:
        raise ValueError("the main menu's Lobby does not fit")
    return script[:start] + code + no_op(end - start - len(code)) + script[end:]

LEADERBOARD = "fe/ion/online/screens/stats/leaderboardscreen.big"
# The leaderboard's input handler: `input == INPUTCODE.SELECT` (a row's player popup,
# with View Player HUB) and `input == INPUTCODE.R3` (the Player Hub) compare with a member
# INPUTCODE does not have (INPUTCODE.INPUTCODE, INPUTCODE.GetSelectedRow): never true, so
# the rows only show the players.
LEADERBOARD_INPUTS = (
    (bytes.fromhex("b902a301454ea301494e669d"), bytes.fromhex("b902a301454ea301454e669d")),
    (bytes.fromhex("b902a301454eafaa669d"), bytes.fromhex("b902a301454eaf9f669d")),
    # IsAPUActionEnabled(id), which the player popup asks of every action of a row:
    # `return false` first (push false, return), so a row offers none.
    (bytes.fromhex("b903a3016049129d"), bytes.fromhex("743e") + bytes.fromhex("a3016049129d")),
    # GetHelpItems: R3 "Access My Player Hub" only `if (false == mIsDDFFlow)`; `true ==` skips it.
    (bytes.fromhex("74b901af1849129d00000022a2a9"), bytes.fromhex("73b901af1849129d00000022a2a9")),
)

# The spreadsheets (the online components' base and the leaderboard's own copy): PRIMARY_SELECT
# without a selection callback opens the row's player popup, `gEaso.gAPU.show(key)` (push key,
# 1, gEaso.gAPU, "show", call method and pop): gone, a row is only its player's name.
COMPONENTS = "fe/ion/online/components/framework.big"
LEADERBOARD_COMPONENT = "fe/ion/online/components/stats/leaderboardcomponent.big"
ROW_POPUP = bytes.fromhex("b9035ab902af94a301134ea301145d")

ROOM = "fe/ion/external/ion_online/screens/online/lobby/room.big"
# A lobby room's member rows (custom_SetUserRowAtributes(index, attributes), row clip r2,
# attributes r3): a member in a game gets the controller icon (r2.controller, or
# r2.controllerlock for a private game), from the room's game list entry
# osdk.api.Adaptor.GetLobbyRoom().GetLobbyGame(gameid)[0], whose Blaze attributes are its members.
# The Blaze server gives Team Play games a "band" attribute, "3v3" or "5v5"
# (online/blazeserver GameManager.ListedAttributes); the row shows it beside the controller in
# its skill text field, r2.txtSkillLevel (hidden in the lobby's rooms: m_bDisplaySkill is off).
# The function can only name strings its frame's constant pool (267 entries) already has, hence
# "band" (a clip name there; no game object has such a member). The controller block (238 bytes, from `if (!m_bCanCreateGame)` up to `if (!m_bDisplayHeadset)`) is rewritten
# in place without its traces ("can create, is host", "locked", "unlocked", "none").
# if (!m_bCanCreateGame) ... trace("can create, is host " + attributes.ishost)
ROOM_CONTROLLER_START = bytes.fromhex("ae5a129d0000000000d4a25bb903af5c4726")
ROOM_CONTROLLER_END = bytes.fromhex("ae6f129d")     # if (!m_bDisplayHeadset)
ROOM_CONTROLLER_SIZE = 238
ROOM_CONTROLLER_SIGNATURE = bytes.fromhex("ae62af63af64a26552a26652")  # osdk.api.Adaptor.GetLobbyRoom().GetLobbyGame


def room_controller():
    """The member row's controller block with the game's format label (see ROOM)."""
    controller, lock, visible, goto = "6a", "6b", "a203", "b26c"
    def show(clip, on):  # r2.<clip>._visible = on
        return bytes.fromhex(f"b902af{clip}{visible}{'73' if on else '74'}4f")
    return [
        bytes.fromhex("ae5a12"), ("if", "none"),                       # !m_bCanCreateGame
        bytes.fromhex("b901af5da25e47"), ("store", 4),                  # r4 = this.PLATFORM + "W"
        bytes.fromhex("b903af5fa26049"), ("if", "none"),                # attributes.gameid == "0"
        bytes.fromhex("b903af5fa26149"), ("if", "none"),                # attributes.gameid == "-1"
        bytes.fromhex("b903af5f5a59") + ROOM_CONTROLLER_SIGNATURE, ("store", 5),  # games = ...GetLobbyGame(gameid)
        bytes.fromhex("b905af67596712"), ("if", "unlocked"),            # !(games.length > 0): game stays undefined
        bytes.fromhex("b905594e"), ("store", 6),                        # game = games[0]
        bytes.fromhex("b906af6812"), ("if", "unlocked"),                # !game.bPrivate
        show(controller, False), show(lock, True),
        bytes.fromhex(f"b9045ab902af{lock}{goto}"), ("jump", "format"), # lock.gotoAndStop(r4)
        ("label", "unlocked"),
        show(controller, True),
        bytes.fromhex(f"b9045ab902af{controller}{goto}"),               # controller.gotoAndStop(r4)
        show(lock, False),
        ("label", "format"),
        bytes.fromhex("b906afaf"), ("store", 0),                        # label = game.band
        bytes.fromhex("b9007649"), ("if", "end"),                       # label == undefined
        bytes.fromhex("b902af54a250b9004f"),                            # r2.txtSkillLevel.text = label
        bytes.fromhex(f"b902af54{visible}734f"),                        # r2.txtSkillLevel._visible = true
        ("jump", "end"),
        ("label", "none"),
        show(controller, False), show(lock, False),
        ("label", "end"),
    ]


def room_format_label(script):
    """The room script with the member rows' format label (see ROOM)."""
    if script.count(ROOM_CONTROLLER_START) != 1:
        raise ValueError("the room's member row controller code was not found (unexpected game version?)")
    start = script.index(ROOM_CONTROLLER_START)
    block = script[start:start + ROOM_CONTROLLER_SIZE]
    if script[start + ROOM_CONTROLLER_SIZE:start + ROOM_CONTROLLER_SIZE + 4] != ROOM_CONTROLLER_END or \
            block.count(ROOM_CONTROLLER_SIGNATURE) != 1:
        raise ValueError("the room's member row controller code is not the expected one (unexpected game version?)")
    code = assemble(room_controller(), start)
    if len(code) > ROOM_CONTROLLER_SIZE - 2:
        raise ValueError("the room's format label does not fit")
    out = bytearray(script)
    out[start:start + ROOM_CONTROLLER_SIZE] = code + no_op(ROOM_CONTROLLER_SIZE - len(code))
    return bytes(out)


def patch_room(raw):
    out, how = replace_entry(raw, "0", room_format_label(entry_data(raw, "0")))
    return out, 1, how


ROOM_LIST = "fe/ion/online/screens/rooms/roomlistscreen.big"
# Community > Lobby's room list: its view carousel (one view, RinkSide) has ◀ ▶ arrows that
# lead nowhere. `this.mcCarousel.SetArrowVerticalPosition(RoomListScreen.CAROUSEL_ARROW_POSITION)`
# gets -10000 instead (push short), so the arrows sit far off the screen; the shared carousel
# (Online Versus' tiles and the rest) is left alone.
ROOM_LIST_ARROW_ARG = bytes.fromhex("ae01af03af04af05a301334e")
ROOM_LIST_ARROW_CALL = bytes.fromhex("5ab901af58a301345d")
ROOM_LIST_ARROW_OFFSCREEN = bytes.fromhex("b6d8f0")  # push short -10000
# The view's tile is its name over a picture (the view's OSDK.image0, from the Blaze server: how
# the lobby works), fitted in CAROUSEL_ASSET_WIDTH x _HEIGHT (199 x 160) on a 250-wide panel, a
# thumbnail in the middle of the empty band. Panel and picture get the band's width instead
# (RoomListScreen's statics: push register 1, push constant, push short <value>, set member).
ROOM_LIST_SIZES = bytes.fromhex("b901a30126b600fa4f" "b901a30124b600e34f" "b901a3013bb600c74f" "b901a3013ab600a04f")
ROOM_LIST_SIZES_WIDE = bytes.fromhex("b901a30126b603c04f" "b901a30124b600e34f" "b901a3013bb603984f" "b901a3013ab600c84f")

ZONE_ONLINE_MAIN = "fe/ion/external/ion_online/main/zoneonlinemain.big"
# PlayerHubModule, which every online screen asks before it offers the Player Hub (R3, the
# player popups' View Player HUB): IsPlayerHubEnabled() returns false, Show() returns at once,
# and registerActions() no longer adds View Player HUB (OSDK_AP_VIEW_HUB) to the popups.
def player_hub_off():
    """(old, new) bytecode pairs, each found once in zoneonlinemain's script."""
    return (
        # IsPlayerHubEnabled: `return false` in place of `this.m_bShowEnabled && ...`.
        (bytes.fromhex("b901af074c12"), bytes.fromhex("743e") + no_op(4)),
        # Show: `return` (push undefined, return) in place of trace("PlayerHubModule::Show()").
        (bytes.fromhex("a21026ae01af11b901af12481212"),
         bytes.fromhex("763e") + no_op(3) + bytes.fromhex("af11b901af12481212")),
        # registerActions: gEaso.gAPU.registerAction(ActionShowPlayerHub, "OSDK_AP_VIEW_HUB").
        (bytes.fromhex("b901af24af25af53a254b502b901af24af29b255"), no_op(20)),
        # HandleInput: `return false` first, so R3 is left to the screen.
        returning_first("743e", "ae01af11b901af124812129d0000000274"),
        # AddHint and SetTickerHint (the help bar's "Access My Player Hub"): `return` first.
        returning_first("763e", "ae01af11b901af124812129d00000002763e5959ae09af0aaf0ba20c52a20d528700000000"
                                "0000031773b903494c129d000000081774b901af074912129d000000000018"),
        returning_first("763e", "ae01af11b901af124812129d00000002763e5959ae09af0aaf0ba20c52a20d528700000000"
                                "0000031773b903494c129d000000081774b901af074912129d000000000015"),
    )


def returning_first(ret, body):
    """(body, body with its first two bytes replaced by `ret`, a 2-byte return)."""
    old = bytes.fromhex(body)
    return old, bytes.fromhex(ret) + old[2:]

FUT_MENU = "fe/ion/game/menus/cards/futmenuitems.big"
# Hockey Ultimate Team's menu items to drop: Team of the Week ({name: TXT_HUT_TEAM_OF_THE_WEEK,
# screenID}; no server runs it). Packs up to 0.33.12 also dropped Trading ({name: FUT_TRADING,
# subMenu: arrTrading}), Stats ({name: TXT_STATS, subMenu: arrStats}) and Play's Tournaments
# ({name: EnterTournament, screenID} in arrPlayMatch) while HUT was a sandbox; HUT has a real
# economy and auction house now, so those are back.
DROPPED_FUT_ITEMS = tuple(bytes.fromhex(h) for h in (
    "a201a2f5a20675b502435ab0f1",
))
# The main menu's Redeem Coins screen (coins earned outside Hockey Ultimate Team) only opened HUT: the coins
# stayed in the save until the player found Extras > Redeem Coin Reward. Now its Redeem Coins sets
# _global.gRedeemCoins, and HUT's menu, when it shows, redeems them as that Extras item does.
PUCK_REDEMPTION = "fe/ion/game/screens/puckrewards/puckredemptionscreen.big"
REDEEM_FLAG = "gRedeemCoins"
# OnUpdateRostersSuccess: `trace(CLASS_TAG + "OnUpdateRostersSuccess()"); gEnterCardsMode()`. The trace's string
# (constant 0x9d, item 163 of the constant file) becomes the flag's name, the trace `_global.gRedeemCoins = true`.
REDEEM_ENTER_TRACE = bytes.fromhex("ae01af03af04af05af06a29d4726")
REDEEM_ENTER_CALL = bytes.fromhex("59b901b29e")
REDEEM_ENTER_NAME, REDEEM_ENTER_ITEM = 0x9D, 163
# futmenuitems: ModifyItemsForDemo (only a demo ran it, the others delete it) becomes the redeeming, called by
# OnShowMenuCallback in place of its last call, gESPNTicker.showHelp(), which moves into it. The flag's name takes
# a trace's string (FCC_deleteUserSuccess).
FUT_DEMO_HEADER = bytes.fromhex("000000000007002a")  # no parameters, 7 registers, flags
FUT_DEMO_HEADER_GLOBAL = bytes.fromhex("000000000007012a")  # + _global in register 1
FUT_DEMO_SIZE = 0xC4
FUT_DEMO_BODY = bytes.fromhex("aec2")
FUT_DEMO_NAME, FUT_DEMO_DELETE = 0x16A, bytes.fromhex("a3016a3b17")
FUT_SHOW_HELP = bytes.fromhex("59b901af84b28a")
FUT_SHOW_TAIL = bytes.fromhex("59b901af09b2e5") + FUT_SHOW_HELP  # ION_Scenario.CheckIfRewardsAvailable(), showHelp()
FUT_FLAG_ITEM, FUT_FLAG_WAS = 127, "Quit to main menu"
FUT_ION_SCENARIO, FUT_REWARDS_AVAILABLE, FUT_GRANT = 9, 10, 0x14B


def no_op(length):
    """Bytecode of `length` (2 or more) bytes that does nothing: push 0, pop."""
    if length < 2:
        raise ValueError("no 1-byte no-op")
    head = bytes((0xB5, 0, 0x17)) if length % 2 else b""
    return head + bytes((0x59, 0x17)) * ((length - len(head)) // 2)


def drop_menu_items(script):
    """(script without the dropped menu items, how many were found)."""
    count = 0
    for item in DROPPED_MENU_ITEMS:
        if script.count(item) == 1:
            script = script.replace(item, no_op(len(item)))
            count += 1
    return script, count

HUT_SELECT_TEAMS = "fe/ion/game/screens/playnow/01_selectteams08.big"
# Hockey Ultimate Team's Select Jerseys (single player): a club's jerseys are its active home
# and away jersey cards' NHL jerseys (online/client/hut/uniforms.cpp lists them), which keep their own
# names (`if (!isHut) skip the HUT label` becomes `if (true) skip`): ION_Card.GetHutJerseyLabel
# names only the squad's own kit ids.
HUT_JERSEY_LABEL = (bytes.fromhex("b909129d000000000015aef0"),
                    bytes.fromhex("735917" "9d000000000015aef0"))

HUT_HUB = "fe/ion/game/screens/cards/gamehub.big"
# Hockey Ultimate Team's hub: no "Getting Started" overlay (it shows the menu items RinkSide
# dropped). _InitTutorial's `if (!(showSetting == 0 || menuLevel != 1)) hide the panel` becomes
# `pop; jump hide the panel`.
HUT_TUTORIAL_OFF = (bytes.fromhex("5a4912" "9d00000000" "10"), bytes.fromhex("5a4917" "9900000000" "10"))

HUT_COLLECTION = "fe/ion/game/screens/cards/cardshop/sa1_stickeralbum.big"
# Hockey Ultimate Team's My Collection with a PWHL tab (its teams' jersey and logo cards, tools/content/hut_cards.py):
# initData lists the leagues of ION_League.GetIDs(FILTER_SHIPPED), which leaves out league 16 (Play Now's
# FILTER_UNFILTERED has it). After `ids = GetIDs(...)` the dead `r4 = undefined` (r4 is set to 0 next) becomes
# `ids.push(16)`: push 16, push 1, push r11, CallNamedMethodPop 'push' (constant 0x5f); `r4 = 0` moves up a byte,
# its StoreRegister operand still on a 4-byte boundary (two pad bytes in place of one). Same length: no jump moves.
HUT_PWHL_TAB = (bytes.fromhex("aff5a301d2528700000000000b1776870000000004175987000000000417"),
                bytes.fromhex("aff5a301d2528700000000000b17b5105ab90bb25f598700000000000417"))

CLUB_CAMPUS_MENU = "fe/ion/game/screens/online/clubs/clubcampusmenu.big"
# EASHL's hub: Around the League's League History ({name: OSDK_CLUBS_LEAGUE_HISTORY, screenID}: past
# seasons' awards, which the server has none of) and Club Info's Recent Games ({name:
# OSDK_CLUBS_MNU_RECENT_GAMES, screenID}: on RinkSide's website). Around the League itself (Player
# Rankings, Club Rankings, Search Club) was left out too until 2026-12-23: the server has its boards.
DROPPED_CLUB_ITEMS = tuple(bytes.fromhex(h) for h in (
    "a202a273a226ae27b502435ab901b22a",
    "a202a26da226ae27b502435ab901b22a",
))

# EASHL's Drop-In Game becomes Lobby, the main menu's old Community > Lobby (the game's own
# lobby rooms, where Team Play sessions are made and joined; RinkSide has no Drop-In queue).
# The item and the menu callback both name it by the constant TXT_EASHL_RANKED_QUICKMATCH,
# which now holds "OSDK_LOBBY" (so it reads "Lobby"). The callback's search,
# `new online.core.matchmaking.QuickMatch().Search(VIEWID_QUICKMATCH_OTP_RANKED, ...)`, becomes
# what the main menu's Lobby does once signed in (EASHL is):
#   _global.gLoadRoomListCb({selectedFilterId: "default"})
# (zoneonlinemain: the lobby's default view, then EA_ZONE.gSM.changeMainScreen(ONLINE_ROOMS_LIST);
# r2 is _global there; the club house's inputs are already handed over, as for the search).
# The main menu's way, gLoginMenuAction(controller, gLoadRoomListCb, ...), leaves a blank
# screen from the club house.
# Code reaches constants through its block's constant pool (ConstantPool: a list of constant
# file items), which a new string is not in: the strings come from constants only the search
# used (QuickMatch, ONLINE_SIDESELECT, MatchmakingScreenCustomization), their pool slots being
# their numbers.
CLUB_DROP_IN_NAME = 0x2F
CLUB_DROP_IN_SEARCH = bytes.fromhex("59ae0eaf0fafe6a2e753870000000717aee8aee9b902af48afeaaeebafcaafecafedb504b907b2ee")
CLUB_LOBBY_STRINGS = (  # (constant, what it held, what it holds)
    (0xE7, "QuickMatch", "gLoadRoomListCb"),
    (0xEA, "ONLINE_SIDESELECT", "selectedFilterId"),
    (0xEC, "MatchmakingScreenCustomization", "default"),
)


def const_string(const, index):
    """The string constant `index` of a constant file (None when it is not a string)."""
    items = struct.unpack_from(">I", const, 0x1C)[0]
    kind, at = struct.unpack_from(">II", const, items + 8 * index)
    return const[at:const.index(b"\0", at)].decode("latin1") if kind == 1 else None


def set_string(const, index, text):
    """The constant file with item `index` (a string) reading `text` (added as a new string)."""
    const, item = add_string(const, text)
    const = bytearray(const)
    items = struct.unpack_from(">I", const, 0x1C)[0]
    if struct.unpack_from(">I", const, items + 8 * index)[0] != 1:
        raise ValueError("constant %d is not a string" % index)
    struct.pack_into(">II", const, items + 8 * index, *struct.unpack_from(">II", const, items + 8 * item))
    return bytes(const)


def club_lobby(script, const):
    """(script, constant file) with EASHL's Drop-In Game opening the lobby."""
    if script.count(CLUB_DROP_IN_SEARCH) != 1 or const_string(const, CLUB_DROP_IN_NAME) != "TXT_EASHL_RANKED_QUICKMATCH"             or any(const_string(const, i) != was for i, was, _ in CLUB_LOBBY_STRINGS):
        raise ValueError("EASHL's Drop-In search was not found (unexpected game version?)")
    const = set_string(const, CLUB_DROP_IN_NAME, "OSDK_LOBBY")
    ids = {}
    for index, _, text in CLUB_LOBBY_STRINGS:
        const = set_string(const, index, text)
        ids[text] = index
    # {selectedFilterId: "default"}, 1 argument, _global, "gLoadRoomListCb", call method and pop.
    code = (push_const(ids["selectedFilterId"]) + push_const(ids["default"]) + bytes.fromhex("5a43") +
            bytes.fromhex("5a") + push_reg(2) + push_const(ids["gLoadRoomListCb"]) + bytes((0x5D,)))
    if len(code) > len(CLUB_DROP_IN_SEARCH):
        raise ValueError("the lobby call does not fit")
    code += no_op(len(CLUB_DROP_IN_SEARCH) - len(code))
    return script.replace(CLUB_DROP_IN_SEARCH, code), const


SIDE_SELECT = "fe/ion/game/screens/online/gamesetup/otp/nhlsideselectscreen.big"
# Team Play / EASHL Drop-In side select: a team's captain readies it by pressing A again
# (_SetReady -> NHLOTPGroup.RequestReadyTeam_Async). When the countdown runs out with a team
# not readied, the arbitrator advances anyway and the match that starts falls apart: everyone
# is disconnected as it loads. So with 5 seconds or less to go, a captain whose team is not
# ready readies it, as pressing A would.
#
# The arbitrator sends the countdown to every copy once a second (MSG_TIMER, -1 when it is
# off), which calls the screen's OnTimerUpdate(secondsRemaining). Its first statement,
# `this._Trace("OnTimerUpdate secondsRemaining = " + ...)` (20 bytes; _Trace only traces),
# becomes `this.OnUpdateHeadset(secondsRemaining)`. OnUpdateHeadset(user) is the screen's
# voice headset callback (RinkSide has no Xbox voice, so it never comes) and its body (400
# bytes, 9 registers: r1 this, r6 the argument) becomes the auto-ready:
#
#   if (this.mIsMudGame) return;               // GM Connected's games ready their own way
#   if (!(s < 6) || !(0 < s + 1)) return;      // 0..5 seconds (a headset event's user: NaN)
#   if (!this.mIsOTPRankedGames || this.mIsClubPractice) return;
#   var group = this.mSession.GetLocalUser().GetGroup();      // r5
#   if (!group || !this._IsLocalUserCaptain()) return;
#   var pos = NHLOTPUser(this.mSession.GetLocalUser()).GetPosition();   // r7
#   if (pos == undefined || pos == NHLOTPUser.POSITION_NONE) return;
#   group = NHLOTPGroup(group);
#   if (!group.IsTeamReady()) group.RequestReadyTeam_Async();
#
# (_SetReady also waits for the players still in the middle column to pick a side; with
# 5 seconds left they are about to be dropped from the session, so the captain doesn't wait.)
# GM Connected's own input handler (_MudLocalEventHandlerNormalPlayer, which its head-to-head
# side select needs) is left alone. Constants are this script's (its first code block's
# constant pool is the identity).
SIDE_SELECT_TRACE = bytes.fromhex("a3026ab90347a3026b47b901af29475ab901b233")
SIDE_SELECT_HEADSET_HEADER = bytes.fromhex("a3029b8e")  # push "OnUpdateHeadset", DefineFunction2
SIDE_SELECT_HEADSET_SIZE = 400
SIDE_SELECT_HEADSET_REGS = 9
SIDE_SELECT_HEADSET_NAME = 0x29B


def side_select_auto_ready():
    """The auto-ready body as an assembly list (see SIDE_SELECT)."""
    otp = bytes.fromhex("ae01af03af04af05af06")       # game.screens.online.gamesetup.otp
    local_user = bytes.fromhex("59b901af5fa2 7d52".replace(" ", ""))  # this.mSession.GetLocalUser()
    return [
        bytes.fromhex("b901 af2c"), ("if", "end"),                         # this.mIsMudGame
        bytes.fromhex("b906 b506 48 12".replace(" ", "")), ("if", "end"),  # !(s < 6)
        bytes.fromhex("59 b906 b501 47 48 12".replace(" ", "")), ("if", "end"),  # !(0 < s + 1)
        bytes.fromhex("b901 af2d 12"), ("if", "end"),                      # !this.mIsOTPRankedGames (as _SetReady)
        bytes.fromhex("b901 af52"), ("if", "end"),                         # this.mIsClubPractice
        bytes.fromhex("59") + local_user + bytes.fromhex("a27e52"), ("store", 5),  # GetGroup()
        bytes.fromhex("b905 12"), ("if", "end"),
        bytes.fromhex("59b901a3010a52 12"), ("if", "end"),                 # this._IsLocalUserCaptain()
        otp + bytes.fromhex("a301404e") + local_user + bytes.fromhex("2b"), ("store", 7),
        bytes.fromhex("59b907a3014352"), ("store", 7),                     # .GetPosition()
        bytes.fromhex("b907 76 49"), ("if", "end"),                        # == undefined
        bytes.fromhex("b907") + otp + bytes.fromhex("a301404e a301444e 49"), ("if", "end"),  # == POSITION_NONE
        otp + bytes.fromhex("a3011d4e b905 2b"), ("store", 5),            # NHLOTPGroup(group)
        bytes.fromhex("59b905a3011e52"), ("if", "end"),                    # .IsTeamReady()
        bytes.fromhex("59b905a301b95d"),                                   # .RequestReadyTeam_Async()
        ("label", "end"),
        bytes.fromhex("763e"),                                             # return undefined
    ]


def assemble(items, base):
    """Apt bytecode at script offset `base`: bytes, ("if"|"jump", label), ("store", register)
    (store, then pop) and ("label", name). Branch and register operands are 4-byte aligned in
    the script, as the game's own."""
    def layout(labels):
        out = bytearray()
        for item in items:
            if isinstance(item, bytes):
                out += item
            elif item[0] == "label":
                labels[item[1]] = base + len(out)
            else:
                out.append({"if": 0x9D, "jump": 0x99, "store": 0x87}[item[0]])
                out += bytes(-(base + len(out)) % 4)
                if item[0] == "store":
                    out += struct.pack(">I", item[1]) + POP
                else:
                    out += struct.pack(">i", labels.get(item[1], 0) - (base + len(out) + 4))
        return bytes(out)
    labels = {}
    layout(labels)
    return layout(labels)


def auto_ready_team(script):
    """The side select script with the auto-ready (count of changes)."""
    if script.count(SIDE_SELECT_TRACE) != 1 or script.count(SIDE_SELECT_HEADSET_HEADER) != 1:
        raise ValueError("the side select's timer code was not found (unexpected game version?)")
    # DefineFunction2: aligned name, parameter count, (0, registers, flags16), parameters, size,
    # (the byte at +9 is the register count: OnTimerUpdate's is 4 with r3 its last register,
    # _SetReady's 12 with r11)
    # a marker word, then 12 34 56 78 and the body.
    at = script.index(SIDE_SELECT_HEADSET_HEADER) + len(SIDE_SELECT_HEADSET_HEADER)
    header = at + (-at % 4)
    regs = script[header + 9]
    size = struct.unpack_from(">I", script, header + 16)[0]
    body = header + 28
    if (regs, size, script[body - 4:body]) != (SIDE_SELECT_HEADSET_REGS, SIDE_SELECT_HEADSET_SIZE,
                                               bytes.fromhex("12345678")):
        raise ValueError("the side select's headset callback is not the expected one (unexpected game version?)")
    code = assemble(side_select_auto_ready(), body)
    if len(code) > size:
        raise ValueError("the auto-ready does not fit")
    out = bytearray(script)
    out[body:body + size] = code + no_op(size - len(code))
    # this.OnUpdateHeadset(secondsRemaining), returned value dropped.
    call = (push_reg(3) + bytes((0x5A,)) + push_reg(1) + push_const(SIDE_SELECT_HEADSET_NAME) + bytes((0x52,)) + POP)
    trace = script.index(SIDE_SELECT_TRACE)
    out[trace:trace + len(SIDE_SELECT_TRACE)] = call + no_op(len(SIDE_SELECT_TRACE) - len(call))
    return bytes(out), 2


ONLINE_HELPERS = "fe/ion/game/pods/helpers/onlinehelpers.big"
HELPERS_CONST_SHIFT = 6  # constant index in the script + 6 = item in the constant file


def push_reg(n):
    return bytes((0xB9, n))


def push_const(i):
    return bytes((0xA3, i >> 8, i & 0xFF))


def push_byte(v):
    return bytes((0xB5, v))


GET_MEMBER, SET_MEMBER, INIT_ARRAY, POP = bytes((0x4E,)), bytes((0x4F,)), bytes((0x42,)), bytes((0x17,))
# onlinehelpers' constants: ePeriodLength, OPTION_LABELS, OPTIONS, the labels 20MIN..5MIN
# and the members TWENTY..FIVE.
E_PERIOD, LABELS, OPTIONS = 0x151, 0x14C, 0x14D
PERIOD_LABELS = (0x157, 0x158, 0x159, 0x15A)
PERIOD_NAMES = (0x155, 0x154, 0x153, 0x152)
PERIOD_MINUTES = (20, 15, 10, 5)
E_PERIOD_MEMBER = push_reg(2) + push_const(E_PERIOD) + GET_MEMBER


def period_block(labels, options):
    """ePeriodLength.OPTION_LABELS = [labels], ePeriodLength.OPTIONS = [options] (each pushed
    code; arrays are pushed last element first)."""
    out = E_PERIOD_MEMBER + push_const(LABELS) + b"".join(push_const(i) for i in labels)
    out += push_byte(len(labels)) + INIT_ARRAY + SET_MEMBER
    out += E_PERIOD_MEMBER + push_const(OPTIONS) + b"".join(options)
    return out + push_byte(len(options)) + INIT_ARRAY + SET_MEMBER


def add_string(const, text):
    """The constant file with one more string (each later string moves 8 bytes for its item);
    (file, the new item's index)."""
    head, count, items = struct.unpack_from(">III", const, 0x14)
    table = [struct.unpack_from(">II", const, items + 8 * i) for i in range(count)]
    strings = items + 8 * count
    if any(t == 1 and v < strings for t, v in table):
        raise ValueError("constant file strings are not after the items")
    body = const[strings:]
    end = strings + 8 + len(body)
    end += -end % 8
    out = bytearray(const[:0x14]) + struct.pack(">III", head, count + 1, items) + const[0x20:items]
    for t, v in table:
        out += struct.pack(">II", t, v + 8 if t == 1 else v)
    out += struct.pack(">II", 1, end) + body
    out += bytes(end - len(out)) + text.encode() + b"\0"
    return bytes(out), count


def three_minute_periods(script, const):
    """(script, constant file) with a 3 minute period option, or None when already there."""
    old = period_block(PERIOD_LABELS, [E_PERIOD_MEMBER + push_const(n) + GET_MEMBER for n in PERIOD_NAMES])
    at = script.find(old)
    if at < 0:
        return None
    const, item = add_string(const, "3MIN")
    new = period_block(PERIOD_LABELS + (item - HELPERS_CONST_SHIFT,),
                       [push_byte(m) for m in PERIOD_MINUTES + (3,)])
    spare = len(old) - len(new)
    if spare < 0 or spare % 3:
        raise ValueError("the period options do not fit")
    new += (push_byte(0) + POP) * (spare // 3)
    return script[:at] + new + script[at + len(old):], const


def refpack_ops(d):
    """The stream as ops: ("lit", bytes) and ("copy", count, distance)."""
    if len(d) < 5 or d[1] != 0xFB:
        raise ValueError("not RefPack")
    size_len = 4 if d[0] & 0x80 else 3
    pos = 2 + size_len * (2 if d[0] & 0x01 else 1)
    ops = []
    while pos < len(d):
        b0 = d[pos]
        if b0 < 0x80:
            b1 = d[pos + 1]
            lit, cnt, off, pos = b0 & 3, ((b0 >> 2) & 7) + 3, ((b0 & 0x60) << 3) + b1 + 1, pos + 2
        elif b0 < 0xC0:
            b1, b2 = d[pos + 1], d[pos + 2]
            lit, cnt, off, pos = b1 >> 6, (b0 & 0x3F) + 4, ((b1 & 0x3F) << 8) + b2 + 1, pos + 3
        elif b0 < 0xE0:
            b1, b2, b3 = d[pos + 1], d[pos + 2], d[pos + 3]
            lit, cnt, off, pos = (b0 & 3, ((b0 & 0x0C) << 6) + b3 + 5,
                                  ((b0 & 0x10) << 12) + (b1 << 8) + b2 + 1, pos + 4)
        elif b0 < 0xFC:
            n = ((b0 & 0x1F) << 2) + 4
            ops.append(("lit", d[pos + 1:pos + 1 + n]))
            pos += 1 + n
            continue
        else:
            ops.append(("lit", d[pos + 1:pos + 1 + (b0 & 3)]))
            break
        if lit:
            ops.append(("lit", d[pos:pos + lit]))
        pos += lit
        ops.append(("copy", cnt, off))
    return ops


def refpack_build(ops, size):
    """RefPack stream of ops (literal runs merged and split as the format needs)."""
    out = bytearray(b"\x10\xfb" + size.to_bytes(3, "big"))
    pending = bytearray()

    def flush_runs():
        nonlocal pending
        while len(pending) >= 4:
            n = min(112, len(pending) & ~3)
            out.append(0xE0 | ((n - 4) >> 2))
            out.extend(pending[:n])
            del pending[:n]

    for op in ops:
        if op[0] == "lit":
            pending += op[1]
            continue
        flush_runs()
        lit, (cnt, off) = len(pending), op[1:]
        o = off - 1
        if cnt <= 10 and off <= 1024:
            out += bytes((((o >> 3) & 0x60) | ((cnt - 3) << 2) | lit, o & 0xFF))
        elif 4 <= cnt <= 67 and off <= 16384:
            out += bytes((0x80 | (cnt - 4), (lit << 6) | (o >> 8), o & 0xFF))
        else:
            c = cnt - 5
            out += bytes((0xC0 | ((o >> 12) & 0x10) | ((c >> 6) & 0x0C) | lit, (o >> 8) & 0xFF, o & 0xFF, c & 0xFF))
        out += pending
        pending = bytearray()
    flush_runs()
    out.append(0xFC | len(pending))
    out += pending
    return bytes(out)


def refpack_decode(d):
    """(output, source): source[i] is the stream offset of output byte i when it was a
    literal, else -1."""
    if len(d) < 5 or d[1] != 0xFB:
        raise ValueError("not RefPack")
    size_len = 4 if d[0] & 0x80 else 3
    out_len = int.from_bytes(d[2:2 + size_len], "big")
    pos = 2 + size_len * (2 if d[0] & 0x01 else 1)
    out, src = bytearray(), []

    def literal(n):
        nonlocal pos
        out.extend(d[pos:pos + n])
        src.extend(range(pos, pos + n))
        pos += n

    while pos < len(d):
        b0 = d[pos]
        if b0 < 0x80:
            b1 = d[pos + 1]
            pos += 2
            literal(b0 & 3)
            cnt, off = ((b0 >> 2) & 7) + 3, ((b0 & 0x60) << 3) + b1 + 1
        elif b0 < 0xC0:
            b1, b2 = d[pos + 1], d[pos + 2]
            pos += 3
            literal(b1 >> 6)
            cnt, off = (b0 & 0x3F) + 4, ((b1 & 0x3F) << 8) + b2 + 1
        elif b0 < 0xE0:
            b1, b2, b3 = d[pos + 1], d[pos + 2], d[pos + 3]
            pos += 4
            literal(b0 & 3)
            cnt, off = ((b0 & 0x0C) << 6) + b3 + 5, ((b0 & 0x10) << 12) + (b1 << 8) + b2 + 1
        elif b0 < 0xFC:
            pos += 1
            literal(((b0 & 0x1F) << 2) + 4)
            continue
        else:
            pos += 1
            literal(b0 & 3)
            break
        start = len(out) - off
        for i in range(cnt):
            out.append(out[start + i])
            src.append(-1)
    return bytes(out[:out_len]), src[:out_len]


def refpack_encode(data):
    """RefPack with literal runs only (valid, just not smaller)."""
    out = bytearray(b"\x10\xfb" + len(data).to_bytes(3, "big"))
    pos = 0
    while len(data) - pos >= 4:
        n = min(112, (len(data) - pos) & ~3)
        out.append(0xE0 | ((n - 4) >> 2))
        out += data[pos:pos + n]
        pos += n
    out.append(0xFC | (len(data) - pos))
    out += data[pos:]
    return bytes(out)


def big_entries(raw):
    """[(name, offset, size)] of a BIGF archive."""
    if raw[:4] != b"BIGF":
        raise ValueError("not a BIGF archive")
    count = struct.unpack_from(">I", raw, 8)[0]
    pos, out = 16, []
    for _ in range(count):
        off, size = struct.unpack_from(">II", raw, pos)
        end = raw.index(b"\0", pos + 8)
        out.append((raw[pos + 8:end].decode(), off, size))
        pos = end + 1
    return out


def big_replace(raw, name, blob):
    """The archive with one entry's data replaced (later entries move, laid out as the game's are)."""
    entries = big_entries(raw)
    header_end = entries[0][1]
    out = bytearray(raw[:header_end])
    pos, table = 16, []
    for n, off, size in entries:
        data = blob if n == name else raw[off:off + size]
        if n != entries[0][0]:  # the game's archives: entries on the next 64-byte boundary
            out += bytes((len(out) // 64 + 1) * 64 - len(out))
        struct.pack_into(">II", out, pos, len(out), len(data))
        pos = out.index(b"\0", pos + 8) + 1
        out += data
    struct.pack_into("<I", out, 4, len(out))
    return bytes(out)


def drop_party_tile(script):
    """The script with the carousel's tiles quick match and friend on every platform (count
    of changes; 0 when the carousel was not found)."""
    at = script.find(PS3_TEST)
    tiles = script.find(TILE_COUNTS, at, at + 32) if at >= 0 else -1
    if tiles < 0:
        return script, 0
    out = bytearray(script)
    out[tiles + 9] = MATCHMAKING_TILES
    script = bytes(out)
    for old, new in MATCHMAKING_ORDER:
        if script.count(old) != 1:
            return script, 0
        script = script.replace(old, new)
    return script, 1 + len(MATCHMAKING_ORDER)


def entry_data(raw, name):
    """An archive entry's data, decompressed."""
    _, off, size = next(e for e in big_entries(raw) if e[0] == name)
    return refpack_decode(raw[off:off + size])[0]


def patch_matchmaking(raw):
    patched, count = drop_party_tile(entry_data(raw, "0"))
    if not count:
        raise ValueError("the carousel's tile count was not found (unexpected game version?)")
    out, how = replace_entry(raw, "0", patched)
    return out, count, how


def patch_online_helpers(raw):
    result = three_minute_periods(entry_data(raw, "0"), entry_data(raw, "1"))
    if result is None:
        raise ValueError("the period options were not found (unexpected game version?)")
    script, const = result
    raw, how = replace_entry(raw, "0", script)
    raw, how_const = replace_entry(raw, "1", const)
    return raw, 1, f"{how}, constants {how_const}"


def patch_main_menu(raw):
    script, count = drop_menu_items(entry_data(raw, "0"))
    if count != len(DROPPED_MENU_ITEMS):
        raise ValueError("the menu items to drop were not found (unexpected game version?)")
    script = root_menu_items(script)
    out, how = replace_entry(raw, "0", script)
    return out, count + 2, how


def patch_leaderboard(raw):
    script = entry_data(raw, "0")
    for old, new in LEADERBOARD_INPUTS:
        if script.count(old) != 1:
            raise ValueError("the leaderboard's input handler was not found (unexpected game version?)")
        script = script.replace(old, new)
    out, how = replace_entry(raw, "0", script)
    return out, len(LEADERBOARD_INPUTS), how


def patch_row_popup(raw):
    script = entry_data(raw, "0")
    if script.count(ROW_POPUP) != 1:
        raise ValueError("the row popup was not found (unexpected game version?)")
    out, how = replace_entry(raw, "0", script.replace(ROW_POPUP, no_op(len(ROW_POPUP))))
    return out, 1, how


def patch_zone_online_main(raw):
    script = entry_data(raw, "0")
    for old, new in player_hub_off():
        if script.count(old) != 1 or len(old) != len(new):
            raise ValueError("the Player Hub module was not found (unexpected game version?)")
        script = script.replace(old, new)
    out, how = replace_entry(raw, "0", script)
    return out, len(player_hub_off()), how


def patch_room_list(raw):
    script = entry_data(raw, "0")
    old = ROOM_LIST_ARROW_ARG + ROOM_LIST_ARROW_CALL
    if script.count(old) != 1:
        raise ValueError("the room list's carousel arrows were not found (unexpected game version?)")
    pad = len(ROOM_LIST_ARROW_ARG) - len(ROOM_LIST_ARROW_OFFSCREEN)
    new = no_op(pad) + ROOM_LIST_ARROW_OFFSCREEN + ROOM_LIST_ARROW_CALL
    if script.count(ROOM_LIST_SIZES) != 1:
        raise ValueError("the room list's carousel sizes were not found (unexpected game version?)")
    script = script.replace(old, new).replace(ROOM_LIST_SIZES, ROOM_LIST_SIZES_WIDE)
    out, how = replace_entry(raw, "0", script)
    return out, 2, how


CAROUSEL = "fe/ion/ion/component/branded/carousel.big"
# The shared carousel (ion.component.branded.Carousel) always lays out 9 slots, the selected
# item in the middle (slot 4) and the others repeated around it, and _SetAlphaArraysValues
# picks which slots show by the item count: with 1 or 2 items only the middle one does, so
# Online Versus' two tiles (Ranked Quick Match, Play a Friend) showed one at a time and Play a
# Friend went unseen until the player pressed a direction. With 2 items the slot right of the
# middle (the other item) now shows too, at 75%, so both tiles sit side by side; 1, 3-4, 5-6
# and 7+ items keep their alphas. The function's body (200 bytes, registers 0 and 1) becomes:
#
#   var n = this.m_numAssets;
#   if (n < 2) a = [0,0,0,0,100,0,0,0,0];   else if (n < 3) a = [0,0,0,0,100,75,0,0,0];
#   else if (n < 5) a = [0,0,0,75,100,75,0,0,0]; else if (n < 7) a = [0,0,65,85,100,85,65,0,0];
#   else a = [0,65,75,90,100,90,75,65,0];  this.m_arrAlphaValues = a;
#
# (the original tested 1..6 with ===, 0 fell to the 7+ alphas).
CAROUSEL_ALPHA_HEADER = bytes.fromhex("a21c8e")  # push "_SetAlphaArraysValues", DefineFunction2
CAROUSEL_ALPHA_BODY_START = bytes.fromhex("b901af1787")  # this.m_numAssets, StoreRegister
CAROUSEL_ALPHA_SIZE = 200


def carousel_alphas():
    """The new _SetAlphaArraysValues body as an assembly list (see CAROUSEL)."""
    def alphas(values):  # this.m_arrAlphaValues = [values] (initArray takes the last item first)
        pushes = b"".join(bytes((0x59,)) if v == 0 else bytes((0xB5, v)) for v in reversed(values))
        return bytes.fromhex("b901a21e") + pushes + bytes.fromhex("b509424f")
    items = [bytes.fromhex("b901af17"), ("store", 0)]
    for count, label in ((2, "one"), (3, "two"), (5, "four"), (7, "six")):
        items += [bytes.fromhex("b900b5%02x48" % count), ("if", label)]   # n < count
    return items + [
        alphas([0, 65, 75, 90, 100, 90, 75, 65, 0]), ("jump", "end"),
        ("label", "one"), alphas([0, 0, 0, 0, 100, 0, 0, 0, 0]), ("jump", "end"),
        ("label", "two"), alphas([0, 0, 0, 0, 100, 75, 0, 0, 0]), ("jump", "end"),
        ("label", "four"), alphas([0, 0, 0, 75, 100, 75, 0, 0, 0]), ("jump", "end"),
        ("label", "six"), alphas([0, 0, 65, 85, 100, 85, 65, 0, 0]),
        ("label", "end"),
    ]


def two_item_carousel(script):
    """The carousel script showing both items of a 2-item carousel (see CAROUSEL)."""
    if script.count(CAROUSEL_ALPHA_HEADER) != 1:
        raise ValueError("the carousel's _SetAlphaArraysValues was not found (unexpected game version?)")
    at = script.index(CAROUSEL_ALPHA_HEADER) + len(CAROUSEL_ALPHA_HEADER)
    header = at + (-at % 4)
    size = struct.unpack_from(">I", script, header + 16)[0]
    body = header + 28
    if (size, script[body - 4:body]) != (CAROUSEL_ALPHA_SIZE, bytes.fromhex("12345678")) or             not script[body:].startswith(CAROUSEL_ALPHA_BODY_START):
        raise ValueError("the carousel's _SetAlphaArraysValues is not the expected one (unexpected game version?)")
    code = assemble(carousel_alphas(), body)
    if len(code) > size:
        raise ValueError("the carousel's alphas do not fit")
    out = bytearray(script)
    out[body:body + size] = code + no_op(size - len(code))
    return bytes(out)


def patch_carousel(raw):
    out, how = replace_entry(raw, "0", two_item_carousel(entry_data(raw, "0")))
    return out, 1, how


def redeem_on_menu(script, const):
    """(script, constant file) of HUT's menu, which redeems the coins the Redeem Coins screen was left for."""
    found = [i for i in range(len(script)) if script.startswith(FUT_DEMO_HEADER, i)
             and struct.unpack_from(">I", script, i + 12)[0] == FUT_DEMO_SIZE
             and script[i + 20:i + 24] == bytes.fromhex("12345678")
             and script.startswith(FUT_DEMO_BODY, i + 24)]
    if len(found) != 1 or script.count(FUT_SHOW_TAIL) != 1 or script.count(FUT_DEMO_DELETE) != 1 or [
            const_string(const, i) for i in (FUT_FLAG_ITEM, FUT_ION_SCENARIO, FUT_REWARDS_AVAILABLE, FUT_GRANT,
                                             FUT_DEMO_NAME)] != [
            FUT_FLAG_WAS, "ION_Scenario", "IsScenarioRewardsAvailable", "_GrantPuckRewards", "ModifyItemsForDemo"]:
        raise ValueError("Hockey Ultimate Team's menu callback was not found (unexpected game version?)")
    body = found[0] + 24
    flag = push_reg(1) + push_const(FUT_FLAG_ITEM)
    code = assemble([
        FUT_SHOW_HELP,
        flag + GET_MEMBER + b"\x12", ("if", "end"),                       # if (_global.gRedeemCoins
        bytes.fromhex("59") + push_reg(1) + push_const(FUT_ION_SCENARIO) + GET_MEMBER +
        push_const(FUT_REWARDS_AVAILABLE) + bytes.fromhex("5212"), ("if", "end"),  # && IsScenarioRewardsAvailable())
        flag + b"\x74" + SET_MEMBER,                                      # _global.gRedeemCoins = false
        bytes.fromhex("59") + push_const(FUT_GRANT) + b"\x5b",            # _GrantPuckRewards()
        ("label", "end")], body)
    out = bytearray(script)
    out[found[0]:found[0] + len(FUT_DEMO_HEADER)] = FUT_DEMO_HEADER_GLOBAL
    out[body:body + FUT_DEMO_SIZE] = code + no_op(FUT_DEMO_SIZE - len(code))
    call = bytes.fromhex("59") + push_const(FUT_DEMO_NAME) + b"\x5b"
    at = script.index(FUT_SHOW_TAIL) + len(FUT_SHOW_TAIL) - len(FUT_SHOW_HELP)
    out[at:at + len(FUT_SHOW_HELP)] = call + no_op(len(FUT_SHOW_HELP) - len(call))
    out = bytes(out).replace(FUT_DEMO_DELETE, no_op(len(FUT_DEMO_DELETE)))
    return out, set_string(const, FUT_FLAG_ITEM, REDEEM_FLAG)


def patch_fut_menu(raw):
    script = entry_data(raw, "0")
    for item in DROPPED_FUT_ITEMS:
        if script.count(item) != 1:
            raise ValueError("a Hockey Ultimate Team menu item was not found (unexpected game version?)")
        script = script.replace(item, no_op(len(item)))
    script, const = redeem_on_menu(script, entry_data(raw, "1"))
    out, how = replace_entry(raw, "0", script)
    return big_replace(out, "1", refpack_encode(const)), len(DROPPED_FUT_ITEMS) + 1, how


def patch_puck_redemption(raw):
    script, const = entry_data(raw, "0"), entry_data(raw, "1")
    old = REDEEM_ENTER_TRACE + REDEEM_ENTER_CALL
    if script.count(old) != 1 or const_string(const, REDEEM_ENTER_ITEM) != "OnUpdateRostersSuccess()":
        raise ValueError("the Redeem Coins screen's way into Hockey Ultimate Team was not found (unexpected game version?)")
    new = push_reg(1) + push_const(REDEEM_ENTER_NAME) + b"\x73" + SET_MEMBER
    script = script.replace(old, new + no_op(len(REDEEM_ENTER_TRACE) - len(new)) + REDEEM_ENTER_CALL)
    out, how = replace_entry(raw, "0", script)
    return big_replace(out, "1", refpack_encode(set_string(const, REDEEM_ENTER_ITEM, REDEEM_FLAG))), 1, how


def patch_hut_select_teams(raw):
    script = entry_data(raw, "0")
    for old, new in (HUT_JERSEY_LABEL,):
        if script.count(old) != 1 or len(old) != len(new):
            raise ValueError("Hockey Ultimate Team's Select Jerseys code was not found (unexpected game version?)")
        script = script.replace(old, new)
    out, how = replace_entry(raw, "0", script)
    return out, 1, how


def patch_hut_hub(raw):
    script = entry_data(raw, "0")
    old, new = HUT_TUTORIAL_OFF
    if script.count(old) != 1:
        raise ValueError("Hockey Ultimate Team's hub tutorial code was not found (unexpected game version?)")
    out, how = replace_entry(raw, "0", script.replace(old, new))
    return out, 1, how


def patch_hut_collection(raw):
    script = entry_data(raw, "0")
    old, new = HUT_PWHL_TAB
    if script.count(old) != 1 or len(old) != len(new):
        raise ValueError("Hockey Ultimate Team's My Collection league list was not found (unexpected game version?)")
    out, how = replace_entry(raw, "0", script.replace(old, new))
    return out, 1, how


# A lobby session with OTP Club Rules on is ranked (online/blazeserver GameManager
# LobbyDropInSettings: the game runs EASHL Drop-In's game setup only for ranked games, where
# team captains ready their teams). The side select lets nobody invite into a ranked session
# (_CanInviteUsers: `if (this.mSession.IsRanked() == true) return false;`), but lobby sessions
# are made to invite friends into (RS), so that test never holds: `IsRanked() == true` (push
# true, Equals2, Not, If) becomes `pop, push false, Not, If`, which always jumps past the return.
SIDE_SELECT_RANKED_INVITES = (bytes.fromhex("59b901af5fa2915273 49 12 9d".replace(" ", "")),
                              bytes.fromhex("59b901af5fa2915217 74 12 9d".replace(" ", "")))


def invites_in_ranked(script):
    """The side select script inviting into ranked sessions too (see SIDE_SELECT_RANKED_INVITES)."""
    old, new = SIDE_SELECT_RANKED_INVITES
    if script.count(old) != 1:
        raise ValueError("the side select's invite test was not found (unexpected game version?)")
    return script.replace(old, new)


# Drop-In's arbitrator (NHLRankedOTPArbitrator, in the side select script and, the copy the game
# runs, in the custom library: CUSTOM_LIBRARY) starts the game when every player is ready and
# _IsTeamsReady: both teams readied by their captains. With every player on one side there is
# no captain on the other to ready it, and the game never started, though Team Play (and a
# Club Rules lobby session) can play a side of players against a team of CPUs. A team nobody
# is on now counts as ready: its body (148 bytes, registers 3 and 4 the two teams, as the
# game's own) becomes
#
#   var left = NHLOTPGroup(this.mSession.GetGroupAtIndex(VersusSession.GROUP_LEFT));
#   var right = NHLOTPGroup(this.mSession.GetGroupAtIndex(VersusSession.GROUP_RIGHT));
#   if (!left.IsTeamReady() && 0 < left.GetUserCount()) return false;
#   if (!right.IsTeamReady() && 0 < right.GetUserCount()) return false;
#   return true;
#
# With players on both sides both captains still ready their teams. GetUserCount is not in
# the function's constant pool, so its slot 0x39 (the "::_IsTeamsReady" trace text, used by
# nothing else) now names it.
TEAMS_READY_BODY = bytes.fromhex(
    "ae01af03af04af05af06af07af08a239472673870000000217"            # trace, ready = true
    "ae01af03af04af05af06af35ae04af11af05af25af32af335ab901af1ca236522b870000000003 17"
    "ae01af03af04af05af06af35ae04af11af05af25af32af345ab901af1ca236522b8700000000 0417"
    "59b903a23752124c9d0000000000081759b904a2375212129d000000000009748700000000000217b9023e".replace(" ", ""))
TEAMS_READY_SIZE = 148
TEAMS_READY_SLOT, TEAMS_READY_POOL, GET_USER_COUNT = 0x39, 60, "GetUserCount"


def teams_ready_without_players(script, const):
    """The side select script where a team without players counts as ready (see TEAMS_READY_BODY)."""
    if script.count(TEAMS_READY_BODY) != 1:
        raise ValueError("the side select's _IsTeamsReady was not found (unexpected game version?)")
    body = script.index(TEAMS_READY_BODY)
    # The constant pool in force there: the last ConstantPool (0x88, aligned count and table
    # offset) before the body.
    pool = script.rindex(b"\x88", 0, body)
    while True:
        at = pool + 1 + (-(pool + 1) % 4)
        count, table = struct.unpack_from(">II", script, at)
        if count == TEAMS_READY_POOL:
            break
        pool = script.rindex(b"\x88", 0, pool)
    slot = table + 4 * TEAMS_READY_SLOT
    names = [const_string(const, i) for i in range(struct.unpack_from(">I", const, 0x18)[0])]
    if const_string(const, struct.unpack_from(">I", script, slot)[0]) != "::_IsTeamsReady" or             GET_USER_COUNT not in names:
        raise ValueError("the side select's constant pool is not the expected one (unexpected game version?)")
    group = "ae01af03af04af05af06af35ae04af11af05af25af32af%02x5ab901af1ca236522b"  # NHLOTPGroup(...(side))
    items = [bytes.fromhex(group % 0x33), ("store", 3), bytes.fromhex(group % 0x34), ("store", 4)]
    for reg in (3, 4):
        items += [bytes.fromhex("59b9%02xa23752" % reg), ("if", "ok%d" % reg),                  # .IsTeamReady()
                  bytes.fromhex("5959b9%02xa2%02x5248" % (reg, TEAMS_READY_SLOT)), ("if", "no"),  # 0 < .GetUserCount()
                  ("label", "ok%d" % reg)]
    items += [bytes.fromhex("733e"), ("label", "no"), bytes.fromhex("743e")]  # return true / false
    code = assemble(items, body)
    if len(code) > TEAMS_READY_SIZE:
        raise ValueError("the side select's _IsTeamsReady does not fit")
    out = bytearray(script)
    out[body:body + TEAMS_READY_SIZE] = code + no_op(TEAMS_READY_SIZE - len(code))
    struct.pack_into(">I", out, slot, names.index(GET_USER_COUNT))
    return bytes(out)


# When an unranked Team Play session (a lobby session with OTP Club Rules off) is ready, the side
# select opens Position Lock if ION_GameSetup.IsClubRulesEnabled() == true and Starting Lineups
# otherwise. Position Lock is where Club Rules off lists "Any" (control any player) before the
# positions (the custom library's NPlayerStrategy.GetPositionNames, from the same native, which
# online/client/match/match_rules.cpp makes every copy answer from the session's ClubRules), so the test
# never holds: `IsClubRulesEnabled() == true` (push true, Equals2, Not, If) becomes `pop, push
# true, Not, If`, which never jumps to Starting Lineups. Ranked sessions (Club Rules on) leave
# the side select through their captains' path above it.
SIDE_SELECT_POSITION_LOCK = (bytes.fromhex("59b903af5ba25c52 7349 12 9d".replace(" ", "")),
                             bytes.fromhex("59b903af5ba25c52 1773 12 9d".replace(" ", "")))


def always_position_lock(script):
    """The side select script always going on to Position Lock (see SIDE_SELECT_POSITION_LOCK)."""
    old, new = SIDE_SELECT_POSITION_LOCK
    if script.count(old) != 1:
        raise ValueError("the side select's next screen test was not found (unexpected game version?)")
    return script.replace(old, new)


# The side select's _RowNavigation moves the local player's cursor row and empties the row he left
# only `if (group.IsPositionAvailable(oldRow))`. In 3 on 3 a wing is not available while a teammate
# holds the other one (and RD never is), so the row he left kept him: the same player in two rows.
# The row is now always emptied: the _RefreshAllGroupUserLists right after puts back anyone else
# whose position it is.
SIDE_SELECT_ROW_CLEAR_TEST = bytes.fromhex(
    "b9035aae01af03af04af05af06a3011d4eb9062ba301b252129d000000000b")  # through If -> keep the row


def always_clear_left_row(script):
    """The side select script emptying the row the cursor leaves (see SIDE_SELECT_ROW_CLEAR_TEST)."""
    if script.count(SIDE_SELECT_ROW_CLEAR_TEST) != 1:
        raise ValueError("the side select's row clear test was not found (unexpected game version?)")
    return script.replace(SIDE_SELECT_ROW_CLEAR_TEST, no_op(len(SIDE_SELECT_ROW_CLEAR_TEST)))


# Moving onto a side, a player starts at GetNextFreePositionIdx(side): the first row nobody is in.
# In EASHL 3 on 3 that row can be one the rules refuse (RD, or the other wing while a teammate holds
# a wing), and the arbitrator then refuses the move: with C and LW taken a third player, and with
# three skaters ready a fourth (the goalie), could not get onto the side at all. Its body (131
# bytes, r5 the side, r2 the row, r4 the answer, as the game's own) becomes the first row nobody is
# in that the side's group also says is available (NHLVersusGroup.IsPositionAvailable: in 5 on 5
# every empty row is):
#   r4 = NHLOTPUser.POSITION_NONE;
#   for (r2 = 0; r2 < 6; r2++)   // SIDES_DISPLAY_ROW_COUNT
#     if (this.mGroupUserCacheByPositions[r5][r2] == undefined &&
#         this.mSession.GetGroupAtIndex(r5).IsPositionAvailable(r2)) { r4 = r2; break; }
#   return r4;
SIDE_SELECT_FREE_ROW_HEAD = bytes.fromhex("ae01af03af04af05af06a301404ea301444e87")
SIDE_SELECT_FREE_ROW_TAIL = bytes.fromhex("b9043e")
SIDE_SELECT_FREE_ROW_SIZE = 0x83


def first_allowed_free_row(script):
    """The side select script where a player moving onto a side starts at a row he may take
    (see SIDE_SELECT_FREE_ROW_HEAD)."""
    # Its start (POSITION_NONE into r4), its end (return r4) and SIDES_DISPLAY_ROW_COUNT between.
    hits = [i for i in range(len(script)) if script.startswith(SIDE_SELECT_FREE_ROW_HEAD, i)
            and script[i + SIDE_SELECT_FREE_ROW_SIZE - 3:i + SIDE_SELECT_FREE_ROW_SIZE] == SIDE_SELECT_FREE_ROW_TAIL
            and bytes.fromhex("a3012f") in script[i:i + SIDE_SELECT_FREE_ROW_SIZE]]
    if len(hits) != 1:
        raise ValueError("the side select's GetNextFreePositionIdx was not found (unexpected game version?)")
    at = hits[0]
    B = bytes.fromhex
    items = [B("ae01af03af04af05af06a301404ea301444e"), ("store", 4),   # POSITION_NONE
             B("59"), ("store", 2),
             ("label", "top"), B("b902b50648 12"), ("if", "end"),         # r2 < 6
             B("76b901af21b9054eb9024e49 12"), ("if", "next"),            # cache[r5][r2] == undefined
             B("b9025ab9055ab901af5fa29c52a301b252 12"), ("if", "next"),  # GetGroupAtIndex(r5).IsPositionAvailable(r2)
             B("b902"), ("store", 4), ("jump", "end"),
             ("label", "next"), B("b90250"), ("store", 2), ("jump", "top"),
             ("label", "end"), B("b9043e")]
    items = [i.replace(b" ", b"") if isinstance(i, bytes) else i for i in items]
    code = assemble(items, at)
    if len(code) > SIDE_SELECT_FREE_ROW_SIZE:
        raise ValueError("the side select's GetNextFreePositionIdx does not fit")
    out = bytearray(script)
    out[at:at + SIDE_SELECT_FREE_ROW_SIZE] = code + no_op(SIDE_SELECT_FREE_ROW_SIZE - len(code))
    return bytes(out)


# EASHL 3 on 3: a position nobody may take shows crossed out and dimmed on the side select (RD
# always, the other wing while a teammate holds a wing, and with three skaters on a side the
# skater rows left), so everyone sees it is a 3 on 3 lobby. _UpdateSideRows(row r4, index r6,
# side r3), ranked sessions (Drop-In and Club Rules lobby sessions; r5 the row's user, r7 the
# side's group), writes the row's position name and then places the Xbox voice headset icon beside
# the captain icon (RinkSide has no Xbox voice: the icon never shows). Those 106 bytes, up to the
# branch's jump past the unranked code, become
#   r8 = r5 == undefined && !r7.IsPositionAvailable(r6);
#   row.txtPosition.text = this.mPlayerPositionList[r6] + (r8 ? "  x" : "");   (x: U+00D7, the font has no U+2715)
#   row.txtPosition._alpha = r8 ? 35 : 100;
# (r8 is written before it is next read). In 5 on 5 every empty row is available: nothing
# changes. The cross is constant 0x266 of the screen's pool (' / mHaveMinPracticeUsersInSession:
# ', a club practice trace text).
SIDE_SELECT_ROW_LABEL = bytes.fromhex(
    "b904a3014b4ea2dbb901af97b9064e4f"                                 # row.txtPosition.text = list[index]
    "ae04af1caf05af22af23af25b9034912")                                 # GROUP_RIGHT == side ... (then the icon)
SIDE_SELECT_ROW_LABEL_SIZE = 0x6A
SIDE_SELECT_CROSS_SLOT, SIDE_SELECT_POOL = 0x266, 732
SIDE_SELECT_CROSS_WAS, SIDE_SELECT_CROSS = " / mHaveMinPracticeUsersInSession: ", "  " + chr(0xD7)


def crossed_out_rows(script, const):
    """(script, constant file) with positions nobody may take crossed out (see SIDE_SELECT_ROW_LABEL)."""
    if script.count(SIDE_SELECT_ROW_LABEL) != 1:
        raise ValueError("the side select's row label code was not found (unexpected game version?)")
    at = script.index(SIDE_SELECT_ROW_LABEL)
    if script[at + SIDE_SELECT_ROW_LABEL_SIZE] != 0x99:
        raise ValueError("the side select's row label code ends elsewhere (unexpected game version?)")
    pool = script.rindex(bytes((0x88,)), 0, at)
    while True:
        p = pool + 1 + (-(pool + 1) % 4)
        count, table = struct.unpack_from(">II", script, p)
        if count == SIDE_SELECT_POOL:
            break
        pool = script.rindex(bytes((0x88,)), 0, pool)
    item = struct.unpack_from(">I", script, table + 4 * SIDE_SELECT_CROSS_SLOT)[0]
    if const_string(const, item) != SIDE_SELECT_CROSS_WAS:
        raise ValueError("the side select's constant pool is not the expected one (unexpected game version?)")
    const = set_string(const, item, SIDE_SELECT_CROSS)
    B = bytes.fromhex
    items = [B("76b90549"), B("4c12"), ("if", "set"), B("17"),        # r5 == undefined && ...
             B("b9065ab907a301b25212"),                               # !r7.IsPositionAvailable(r6)
             ("label", "set"), ("store", 8),
             B("b904a3014b4ea2dbb901af97b9064e"), B("b90812"), ("if", "plain"),
             B("a3%04x47" % SIDE_SELECT_CROSS_SLOT), ("label", "plain"), B("4f"),
             B("b904a3014b4ea3015f"), B("b908"), ("if", "dim"), B("b564"), ("jump", "alpha"),
             ("label", "dim"), B("b523"), ("label", "alpha"), B("4f")]
    code = assemble(items, at)
    if len(code) > SIDE_SELECT_ROW_LABEL_SIZE:
        raise ValueError("the side select's row label code does not fit")
    out = bytearray(script)
    out[at:at + SIDE_SELECT_ROW_LABEL_SIZE] = code + no_op(SIDE_SELECT_ROW_LABEL_SIZE - len(code))
    return bytes(out), const


# EASHL practice with one player. Three minimums of 2 stopped it: the dressing room's Start Practice (the
# practice types' minimums, SOLO_PRACTICE_MIN_PLAYERS), the side select's MIN_USERS_FOR_PRACTICE (fewer:
# the session is left after a few seconds) and NHLOTPSession.MIN_TOTAL_USERS_IN_GROUP (fewer: the
# arbitrator ignores a ready player). Team Play lobbies share the last one, so the side select sets it on
# entry, 1 for a club practice and 2 for the rest, where it traced four of its own values.
SIDE_SELECT_MAIN_POOL = 0x334C
SIDE_SELECT_PRACTICE_ENTRY = (0x3677, 0x4B, 0x11ce175d)
SIDE_SELECT_MIN_PRACTICE = 0xA107  # r1.MIN_USERS_FOR_PRACTICE = 2


def solo_practice(script, const):
    """(script, constant file) of the side select that one player's club practice gets through."""
    c = ClubCode(script, const, SIDE_SELECT_MAIN_POOL, (("Prace type = ", "MIN_TOTAL_USERS_IN_GROUP"),))
    this, root = push_reg(1), push_reg(3)
    is_practice = this + c.member("mIsClubPractice")
    at, size, check = SIDE_SELECT_PRACTICE_ENTRY
    c.replace(at, size, [
        this + c.text("mIsClubPractice") + c.call(root + c.member("ION_OnlineSession"), "GetClubPracticeType") +
        root + c.member("OnlineSession", "ePracticeType", "INVALID_PRACTICE") + EQUALS + NOT + SET_MEMBER,
        c.var("game", "screens", "online", "gamesetup", "otp", "NHLOTPSession") + c.text("MIN_TOTAL_USERS_IN_GROUP"),
        is_practice, ("if", "practice"), push_byte(2), ("jump", "set"),
        ("label", "practice"), b"\x5a", ("label", "set"), SET_MEMBER], check)
    at = SIDE_SELECT_MIN_PRACTICE
    if c.script[at + 4:at + 7] != b"\xb5\x02\x4f":
        raise ValueError("the side select's MIN_USERS_FOR_PRACTICE was not found (unexpected game version?)")
    c.script[at + 5] = 1
    return bytes(c.script), c.const


def patch_side_select(raw):
    script, count = auto_ready_team(entry_data(raw, "0"))
    script = invites_in_ranked(script)
    script = teams_ready_without_players(script, entry_data(raw, "1"))
    script = always_position_lock(script)
    script = always_clear_left_row(script)
    script = first_allowed_free_row(script)
    script, const = crossed_out_rows(script, entry_data(raw, "1"))
    script, const = solo_practice(script, const)
    out, how = replace_entry(raw, "0", script)
    out, how_const = replace_entry(out, "1", const)
    return out, count + 7, f"{how}, constants {how_const}"


# Team Play's session classes (game.screens.online.gamesetup.otp: Team Play's and the ranked
# one Drop-In and Club Rules lobby sessions use) want at least one player on each team of a
# ranked game before it can start (GetMinUsersPerGroup: `return this.IsRanked() == true ? 1 :
# 0;`, read by Session.IsMinimumUsersInGroups before the arbitrator advances), so a lobby
# session's players could not play a team of CPUs as Team Play's can. It now returns 0 for both
# (push 1 becomes push 0); with players on both sides both captains still ready their teams
# (TEAMS_READY_BODY), and the countdown running out started a game with a team short before.
CUSTOM_LIBRARY = "fe/ion/game/custom/customlibrary.big"
MIN_USERS_PER_GROUP = "76870000000000021759b901a2%02x527349129d0000000010%s870000000000021799000000000009598700000000000217b9023e"
MIN_USERS_IS_RANKED = (0x28, 0x26)  # the IsRanked constant of each class's function


def no_minimum_users(script):
    """The custom library with no minimum of players per team (see CUSTOM_LIBRARY)."""
    for slot in MIN_USERS_IS_RANKED:
        old, new = (bytes.fromhex(MIN_USERS_PER_GROUP % (slot, push)) for push in ("5a", "59"))
        if script.count(old) != 1:
            raise ValueError("a Team Play session's GetMinUsersPerGroup was not found (unexpected game version?)")
        script = script.replace(old, new)
    return script


# EASHL 3 on 3 (online/client/match/three_on_three.cpp: a lobby session with Skaters 3, three skaters and a
# goalie a side): C, one D and one wing. Team Play's groups decide whether a position is free with
# NHLVersusGroup.IsPositionAvailableByCache(position, users, userPositions) (Side Select's and Position
# Lock's rows and the arbitrator's check of a request alike); a position is NHLOTPUser's: C 0, RW 1,
# LW 2, RD 3, LD 4, G 5 (the rows top to bottom). Its loop (no other user holds the position) becomes,
# with the native ION_GameSetup.IsSelectPlayNowOnBoot() answering "3 on 3 session"
# (online/client/match/three_on_three.cpp):
#   other = position;
#   if (ION_GameSetup.IsSelectPlayNowOnBoot() && position != 0) other = ((position + 1) ^ 1) - 1;
#   for (i = 0; i < users.length; i++) { p = userPositions[i]; if (p == position || p == other) return false; }
#   return true;
# so either wing and either D can be taken, and once a teammate holds one the other is taken too
# (RW <-> LW, RD <-> LD; G's is 6, which nobody holds). C keeps its own: the formula gives it -1,
# POSITION_NONE, which a player who has just joined the team holds, so C could never be taken (no plain
# xor or modulo pairs both: 2026-12-05 search). Until 2026-12 RD was always taken and LD the only D.
# `other` (r6) is written on every path: 0.25.0 left it unset outside 3 on 3 and still compared with it. The stack stays balanced on every return: with a copy of p left under
# `return false`, the side select's `if (IsPositionAvailable(...))` read a taken position as free.
# The region runs from the unreachable jump after the POSITION_NONE return (it holds the returns) to
# the function's end, the AllowMultiplePositionUsers test kept where it was. Two trace texts of its
# constant block (base 3648) become the names it calls.
CL_POOL = 3648
CL_POSITIONS = (0x14DD8, bytes.fromhex(
    "990000000000008ab90459b902a21752b502b901af0aa218527349129d00000000000008733e"
    "990000000066b907af1987000000000000051776870000000006175987000000000317b903b90548129d0000003cae01af03"
    "af04af05af06af14b907b9034e2b87000000000617b908b9034eb90449129d0000000002743eb90350870000000000031799"
    "0000ffffffb9733e"))
CL_ALLOW_MULTIPLE = bytes.fromhex("b90459b902a21752b502b901af0aa218527349")  # ...AllowMultiplePositionUsers(...) == true
CL_POSITION_NAMES = ((0x27, "::RequestLockTeam_Async!!!", "IsSelectPlayNowOnBoot"),
                     (0x2F, "::RequestUnlockTeam_Async!!!", "ION_GameSetup"))


# The practice types' minimum players, [2, 2] (n vs n, 6 vs 6), pushed as an array: [1, 1] (see
# SIDE_SELECT_MAIN_POOL).
SOLO_PRACTICE_MIN_PLAYERS = (0x4EAB, bytes.fromhex("b502b502b502424f"), bytes.fromhex("b501b501b502424f"))


def one_player_practice(script):
    """The custom library whose practice types need one player."""
    at, old, new = SOLO_PRACTICE_MIN_PLAYERS
    if script[at:at + len(old)] != old:
        raise ValueError("the practice types' minimum players were not found (unexpected game version?)")
    return script[:at] + new + script[at + len(new):]


def three_on_three_positions(script, const):
    """(script, constant file) with Team Play's positions for 3 on 3 (see CL_POSITIONS)."""
    at, old = CL_POSITIONS
    if script[at:at + len(old)] != old or any(const_string(const, CL_POOL + i) != was
                                              for i, was, _ in CL_POSITION_NAMES):
        raise ValueError("Team Play's IsPositionAvailableByCache was not found (unexpected game version?)")
    for i, _, text in CL_POSITION_NAMES:
        const = set_string(const, CL_POOL + i, text)
    B = bytes.fromhex
    items = [("label", "no_pop"), B("17"), ("label", "no"), B("743e"), ("label", "done"), B("733e"), B("171717"),
             CL_ALLOW_MULTIPLE, B("12"), ("if", "check"), B("733e"),    # as the game's own (the POSITION_NONE
             ("label", "check"), B("b904"),                             # test jumps here); other = position
             B("59ae%02xa2%02x52" % (CL_POSITION_NAMES[1][0], CL_POSITION_NAMES[0][0])), B("12"), ("if", "other"),
             B("b9045949"), ("if", "other"),                      # position == C (0): other = position
             B("505a6251"),                                       # ((position + 1) ^ 1) - 1
             ("label", "other"), ("store", 6),
             B("59"), ("store", 3),
             ("label", "top"), B("b903b907af194812"), ("if", "done"),    # i < users.length
             B("b908b9034e4c"), B("b90449"), ("if", "no_pop"),   # userPositions[i] == position (drop the copy)
             B("b90649"), ("if", "no"),                           # ... == other
             B("b90350"), ("store", 3), ("jump", "top")]
    code = assemble(items, at)
    if code[8:8 + len(CL_ALLOW_MULTIPLE)] != CL_ALLOW_MULTIPLE:
        raise ValueError("the AllowMultiplePositionUsers test moved")
    if len(code) > len(old):
        raise ValueError("the 3 on 3 positions do not fit")
    out = bytearray(script)
    out[at:at + len(old)] = code + no_op(len(old) - len(code))
    return bytes(out), const


# EASHL club matches, 5 on 5 or 3 on 3: a third row, Format, in the club dressing room's Captain's
# Options (game.custom.OnlineClubsStrategy builds the rows and submits them, in the custom library; the
# popup takes any number). The native setting is ION_OnlineSession.Set/GetClubMatchupSetting(club game
# type, CLUB_FORMAT_SETTING[, true = 3 on 3]), an id the game does not have: the host answers it and
# makes the club quick match carry it (online/client). Bytecode of these functions is assembled with
# names, each looked up in the constant pool of the function's own frame (ClubCode), as an Apt function
# can name nothing else; the names a pool lacks replace texts only its functions' traces used.
#
# The dressing room (clubdressroomscreen.big) shares the choice with every member through the room's
# "formation" setting, which hockey never used (IsFormationUsedForDressRoom is false, so
# _InitFormationDropDown never ran: its body is the new code below; the arbitrator still sets it to 0 in
# a new room). OnCaptainOptionsSubmit sends it, and each copy, on its change and on entering the room,
# sets its own native setting from it (a new captain keeps the room's format) and shows it beside the
# game type. _StartQuickMatch then lets _IsThereEnoughPlayersToProceed also check a 3 on 3 lineup:
# a position is C 1, RW 2, LW 3, RD 4, LD 5, G 6 (the lineup's rows), and nobody's position ^ 1 may be
# taken (both wings or both D), which leaves C, one D, one wing and G, 4 at most.
CLUB_DRESSING_ROOM = "fe/ion/online/screens/clubs/clubdressroomscreen.big"
CLUB_FORMAT_SETTING = 100
CLUB_LIBRARY_POOL = 0x4DA0
CLUB_LIBRARY_NAMES = (
    ("::GetDressRoomCaptainOptionsParams(), gameType = ", "TXT_SKATERS"),
    ("::SubmitDressRoomCaptainOptionsParams(), gameType = ", "TXT_SKATERS_5"),
    (", newParamsData = ", "TXT_SKATERS_3"),
    ("Invalid club game type", "TXT_CLUBS_SKATERS_HELP"))
CLUB_ROOM_POOL = 0x4660
CLUB_ROOM_NAMES = (
    (" users that entered the Game Group", "ION_OnlineSession"),
    (" users that entered the Practice Group", "GetClubMatchupSetting"),
    (" users on the Lineup", "SetClubMatchupSetting"),
    ("minimum number of players required is: ", "TXT_SKATERS_3"),
    (", receivedGameSuccess = ", "TXT_CLUBS_3V3_LINEUP"),
    (", current state of ", "Contains"),
    (" is not defined", " - "))
STRICT_EQUALS, EQUALS, NOT, RETURN = b"\x66", b"\x49", b"\x12", b"\x3e"
TRUE, FALSE, UNDEFINED, ADD = b"\x73", b"\x74", b"\x76", b"\x47"


class ClubCode:
    """Bytecode by name for the functions of the frame whose ConstantPool is at `pool` in `script`."""

    def __init__(self, script, const, pool, names):
        if script[pool] != 0x88:
            raise ValueError("a club screen's constant pool was not found (unexpected game version?)")
        at = pool + 1 + -(pool + 1) % 4
        count, array = struct.unpack_from(">II", script, at)
        records = struct.unpack_from(">%dI" % count, script, array)
        texts = [const_string(const, i) for i in records]
        for old, new in names:
            if texts.count(old) != 1:
                raise ValueError("a club screen's constant %r was not found (unexpected game version?)" % old)
            const = set_string(const, records[texts.index(old)], new)
            texts[texts.index(old)] = new
        self.script, self.const, self.slots = bytearray(script), const, {}
        for i, text in enumerate(texts):
            self.slots.setdefault(text, i)

    def text(self, name):
        i = self.slots[name]
        return bytes((0xA2, i)) if i < 256 else push_const(i)

    def member(self, *names):
        """The value on the stack's member, and that one's member..."""
        return b"".join(bytes((0xAF, self.slots[n])) if self.slots[n] < 256 else self.text(n) + GET_MEMBER for n in names)

    def var(self, name, *members):
        return bytes((0xAE, self.slots[name])) + self.member(*members)

    def call(self, target, name, *args, pop=False):
        """target.name(args); a call whose value is not used pops it."""
        return b"".join(reversed(args)) + (push_byte(len(args)) if args else b"\x59") + target + self.text(name) + (b"\x5d" if pop else b"\x52")

    def replace(self, at, size, items, check):
        """`size` bytes at `at`, whose CRC-32 is `check`, become `items` assembled."""
        if zlib.crc32(self.script[at:at + size]) != check:
            raise ValueError("a club dressing room function at %#x is not the expected one (unexpected game version?)" % at)
        code = assemble(items, at)
        if len(code) > size or len(code) == size - 1:
            raise ValueError("the club format code at %#x does not fit (%d of %d bytes)" % (at, len(code), size))
        self.script[at:at + size] = code + (no_op(size - len(code)) if len(code) < size else b"")


def club_format_options(script, const):
    """(script, constant file) of the custom library with the Format row (see CLUB_DRESSING_ROOM)."""
    c = ClubCode(script, const, CLUB_LIBRARY_POOL, CLUB_LIBRARY_NAMES)
    r = push_reg
    session = r(1) + c.member("ION_OnlineSession")
    setting = {name: r(1) + c.member("OnlineSession", "eClubMatchupSetting", name)
               for name in ("CLUB_SETTING_MATCH_GOALIE", "CLUB_SETTING_MATCH_SIZE")}
    setting["format"] = push_byte(CLUB_FORMAT_SETTING)
    seasonal = c.var("online", "core", "clubs", "ClubDressRoom", "GAME_TYPE_SEASONAL_PLAY")

    def club_type(game, seasonal_reg, into):
        types = r(1) + c.member("OnlineSession", "eClubGameType")
        return [r(game) + seasonal + EQUALS, ("store", seasonal_reg),
                types + c.member("CLUB_GAMETYPE_REGULAR"), ("store", into),
                r(seasonal_reg) + NOT, ("if", "regular"),
                types + c.member("CLUB_GAMETYPE_PLAYOFF"), ("store", into),
                ("label", "regular")]

    # GetDressRoomCaptainOptionsParams(gameType r10): r3 the rows, r6 seasonal play, r7 the club game
    # type, r4 / r2 / r5 the goalie, club size and format settings (as before, seasonal play's goalie row
    # is fixed at On, and club practice has no row).
    def values(reg, on, off, tag):
        """toggleTextValue and toggleDataValue, the current value first (arrays are pushed last first)."""
        return [c.text("toggleTextValue") + r(reg), ("if", tag + "_on"),
                c.text(on) + c.text(off), ("jump", tag + "_text"),
                ("label", tag + "_on"), c.text(off) + c.text(on),
                ("label", tag + "_text"), push_byte(2) + INIT_ARRAY + c.text("toggleDataValue"),
                *numbers(reg, tag), push_byte(2) + INIT_ARRAY]

    def numbers(reg, tag):
        """The two values: booleans, but 0 (5 on 5) and 1 for the format, which the dressing room also sends
        as its formation (a boolean's ToNumber is undefined)."""
        if tag != "format":
            return [r(reg) + NOT + r(reg)]
        return [r(reg), ("if", "three"), b"\x5a\x59", ("jump", "numbers"), ("label", "three"), b"\x59\x5a", ("label", "numbers")]

    def row(index, label, help_text, middle):
        return [r(3) + push_byte(index) + c.text("label") + c.text(label)] + middle + [
            c.text("help") + c.text(help_text) + push_byte(5) + b"\x43" + SET_MEMBER]

    enabled = c.text("isEnabled") + TRUE
    items = [push_byte(0) + c.text("Array") + b"\x40", ("store", 3),
             c.call(r(1) + c.member("gEaso"), "getAttribute",
                    c.var("game", "custom", "ClubDressRoomScreenCustomization", "CLUB_PRACTICE_ATTRIBUTE")),
             ("if", "done")]
    items += club_type(10, 6, 7)
    for reg, name in ((4, "CLUB_SETTING_MATCH_GOALIE"), (2, "CLUB_SETTING_MATCH_SIZE"), (5, "format")):
        items += [c.call(session, "GetClubMatchupSetting", r(7), setting[name]) + TRUE + EQUALS, ("store", reg)]
    items += row(0, "TXT_CLUBS_MATCH_GOALIE_TYPE", "TXT_CLUBS_MATCH_GOALIE_TYPE_HELP", [
        r(6), ("if", "fixed")] + values(4, "TXT_ON", "TXT_OFF", "goalie") + [enabled, ("jump", "goalie"),
        ("label", "fixed"), c.text("toggleTextValue") + c.text("TXT_ON") + push_byte(1) + INIT_ARRAY +
        c.text("toggleDataValue") + TRUE + push_byte(1) + INIT_ARRAY + c.text("isEnabled") + FALSE,
        ("label", "goalie")])
    items += row(1, "TXT_CLUBS_MATCH_CLUB_SIZE", "TXT_CLUBS_MATCH_CLUB_SIZE_HELP",
                 values(2, "TXT_ON", "TXT_OFF", "size") + [enabled])
    items += row(2, "TXT_SKATERS", "TXT_CLUBS_SKATERS_HELP",
                 values(5, "TXT_SKATERS_3", "TXT_SKATERS_5", "format") + [enabled])
    c.replace(0x5CE8, 0x1AB, items + [("label", "done"), r(3) + RETURN], 0x2712f53d)

    # SubmitDressRoomCaptainOptionsParams(gameType r4, newParamsData r3): r2 the club game type.
    items = club_type(4, 0, 2)
    for index, name in enumerate(("CLUB_SETTING_MATCH_GOALIE", "CLUB_SETTING_MATCH_SIZE", "format")):
        value = r(3) + push_byte(index) + GET_MEMBER + (b"\x5a" + EQUALS if name == "format" else b"")
        items.append(c.call(session, "SetClubMatchupSetting", r(2), setting[name], value, pop=True))
    c.replace(0x5EB8, 0xD2, items, 0xfd11bb3e)
    return bytes(c.script), c.const


def club_format_room(script, const):
    """(script, constant file) of the club dressing room (see CLUB_DRESSING_ROOM)."""
    c = ClubCode(script, const, CLUB_ROOM_POOL, CLUB_ROOM_NAMES)
    r = push_reg
    this, native = r(1), r(2) + c.member("ION_OnlineSession")
    room, custom = this + c.member("mClubDressRoom"), this + c.member("mOnlineClubsInterface")
    game_type = this + c.member("mGameType")
    dress_room = c.var("online", "core", "clubs", "ClubDressRoom")
    practice = game_type + dress_room + c.member("GAME_TYPE_PRACTICE") + EQUALS
    show_format = c.call(this, "_InitFormationDropDown", pop=True)
    set_format = lambda value: c.call(native, "SetClubMatchupSetting", game_type, push_byte(CLUB_FORMAT_SETTING), value, pop=True)
    localized = lambda text: c.call(r(2), "ltxt", text)

    # _InitFormationDropDown(): this copy's setting and the game type's text from the room's format (r3).
    c.replace(0x56C0, 0xFF, [
        FALSE, ("store", 3),
        practice, ("if", "set"),
        c.call(room, "GetFormation") + push_byte(1) + EQUALS, ("store", 3),
        ("label", "set"), set_format(r(3)),
        practice, ("if", "end"),
        this + c.member("txtGameStateValue") + c.text("text"),
        game_type + dress_room + c.member("GAME_TYPE_REGULAR") + EQUALS, ("if", "regular"),
        localized(c.text("OSDK_CLUBS_SEASONAL_PLAYOFF")), ("jump", "format"),
        ("label", "regular"), localized(c.text("OSDK_CLUBS_REGULAR")),
        ("label", "format"), r(3) + NOT, ("if", "show"),
        c.text(" - ") + ADD + localized(c.text("TXT_SKATERS_3")) + ADD,
        ("label", "show"), SET_MEMBER,
        ("label", "end"), UNDEFINED + RETURN], 0x26d4b7c5)
    # _UpdateGameTypeText(); entering the room (OnSetArbitratorReadySuccess' trace); the room's formation
    # changed (OnSettingChanged: mcFormationDropDown.SetIndex, a drop down never shown).
    c.replace(0x9AC0, 0x48, [show_format], 0x6ffdcb71)
    c.replace(0xA980, 8, [show_format], 0x90ba84e1)
    c.replace(0xB0CC, 12, [show_format], 0xd99ba195)
    # OnCaptainOptionsSubmit(submitDataArray r3), instead of its trace and assert: the last row is the
    # format (club practice has other rows).
    c.replace(0xB71C, 0x2F, [
        practice, ("if", "end"),
        c.call(room, "SetFormation_Async", r(3) + r(3) + c.member("length") + b"\x51" + GET_MEMBER, pop=True),
        ("label", "end")], 0xcb0a9d7b)
    # _StartQuickMatch asks _IsThereEnoughPlayersToProceed(true, 0), not (true, false): the other callers
    # (challenges, a match found) pass a bool or nothing.
    c.replace(0x5EA9, 4, [TRUE + b"\x59" + TRUE + b"\xb5"], 0xb42f7dd4)

    # _IsThereEnoughPlayersToProceed(shouldShowErrorDialog r7, receivedGameSuccess r6): as before (r4 the
    # minimum, r3 the players), without its traces, then the 3 on 3 lineup (r4 the users, r3 the index).
    def in_state(name, label):
        return [r(0) + r(5) + c.member(name) + STRICT_EQUALS, ("if", label)]
    on_error = c.call(c.var("cafe", "utility", "Delegate"), "Create", this, this + c.member("_EnableEventHandler"),
                      c.var("online", "screens", "clubs", "ClubDressRoomScreen", "CLASS_NAME") +
                      c.text("_EnableEventHandler") + ADD)
    dialog = lambda callback: c.call(this, "_ShowErrorDialog", r(5), callback, TRUE, pop=True)
    items = [practice, ("if", "practice"),
             c.call(room, "GetClubGameMinPlayers"), ("jump", "minimum"),
             ("label", "practice"), c.call(custom, "GetPracticeTypeMinPlayers", this + c.member("mPracticeTypeIndex")),
             ("label", "minimum"), ("store", 4),
             push_byte(0xFF), ("store", 3),
             dress_room, ("store", 5), this + c.member("mCurrentState"), ("store", 0)]
    for name in ("STATE_NONE", "STATE_CAPTAIN_CHOOSE_OPTIONS", "STATE_CAPTAIN_FIND_CHALLENGE",
                 "STATE_CAPTAIN_CANCEL_QUICKMATCH", "STATE_CAPTAIN_QUICKMATCH_FAILURE"):
        items += in_state(name, "lineup")
    items += in_state("STATE_JOIN_GAME", "group") + in_state("STATE_JOIN_PRACTICE", "group") + [
        ("jump", "count"),
        ("label", "lineup"), c.call(room, "GetLineupUserList") + c.member("length"), ("store", 3), ("jump", "count"),
        ("label", "group"), c.call(room, "GetGameGroupUsersCount"), ("store", 3),
        ("label", "count"), c.text("OSDK_CLUBS_NOT_ENOUGH_PLAYERS"), ("store", 5),
        r(3) + r(4) + b"\x48", ("if", "error"),
        practice, ("if", "ok"),
        r(6) + b"\x59" + STRICT_EQUALS + NOT, ("if", "ok"),
        c.call(native, "GetClubMatchupSetting", game_type, push_byte(CLUB_FORMAT_SETTING)) + NOT, ("if", "ok"),
        c.text("TXT_CLUBS_3V3_LINEUP"), ("store", 5),
        c.call(room, "GetLineupUserList"), ("store", 4), push_byte(0), ("store", 3),
        ("label", "next"), r(3) + r(4) + c.member("length") + b"\x48" + NOT, ("if", "ok"),
        c.call(c.var("cafe", "utility", "ArrayUtil"), "Contains", r(4),
               r(4) + r(3) + GET_MEMBER + c.member("position") + push_byte(1) + b"\x62", c.text("position")),
        ("if", "error"),
        r(3) + b"\x50", ("store", 3), ("jump", "next"),
        ("label", "error"), TRUE + r(7) + EQUALS + NOT, ("if", "no"),
        c.call(r(2) + c.member("gEaso"), "formatString", localized(r(5)), r(4) + push_byte(1) + INIT_ARRAY), ("store", 5),
        TRUE + r(6) + EQUALS, ("if", "received"),
        dialog(on_error), ("jump", "no"),
        ("label", "received"), dialog(UNDEFINED), c.call(room, "LeaveGameGroup_Async", pop=True),
        c.call(room, "LeaveGameSession_Async", pop=True),
        ("label", "no"), FALSE + RETURN,
        ("label", "ok"), TRUE + RETURN]
    c.replace(0x91AC, 0x24A, items, 0x97629c02)
    return bytes(c.script), c.const


def patch_club_dressing_room(raw):
    script, const = club_format_room(entry_data(raw, "0"), entry_data(raw, "1"))
    raw, how = replace_entry(raw, "0", script)
    raw, how_const = replace_entry(raw, "1", const)
    return raw, 7, f"{how}, constants {how_const}"


def patch_custom_library(raw):
    script = one_player_practice(no_minimum_users(entry_data(raw, "0")))
    # The arbitrator the game runs is this library's copy of NHLRankedOTPArbitrator (the side
    # select script has the same class, patched alike).
    script = teams_ready_without_players(script, entry_data(raw, "1"))
    script, const = three_on_three_positions(script, entry_data(raw, "1"))
    script, const = club_format_options(script, const)
    out, how = replace_entry(raw, "0", script)
    out, how_const = replace_entry(out, "1", const)
    return out, len(MIN_USERS_IS_RANKED) + 5, f"{how}, constants {how_const}"


def patch_club_campus_menu(raw):
    script = entry_data(raw, "0")
    for item in DROPPED_CLUB_ITEMS:
        if script.count(item) != 1:
            raise ValueError("an EASHL hub menu item was not found (unexpected game version?)")
        script = script.replace(item, no_op(len(item)))
    script, const = club_lobby(script, entry_data(raw, "1"))
    raw, how = replace_entry(raw, "0", script)
    raw, how_const = replace_entry(raw, "1", const)
    return raw, len(DROPPED_CLUB_ITEMS) + 1, f"{how}, constants {how_const}"


def replace_entry(raw, name, patched):
    """(archive with entry `name` decompressing to `patched`, how it was stored). Changed bytes
    that are literals in the compressed stream are changed in place; a stream of the same
    length otherwise gets the copies that produce changed bytes as literals."""
    name, off, size = next(e for e in big_entries(raw) if e[0] == name)
    stream = raw[off:off + size]
    script, source = refpack_decode(stream)
    if len(script) != len(patched):
        return big_replace(raw, name, refpack_encode(patched)), "recompressed"
    changed = [i for i in range(len(script)) if script[i] != patched[i]]
    if all(source[i] >= 0 for i in changed):
        stream2 = bytearray(stream)
        for i in changed:
            stream2[source[i]] = patched[i]
        if refpack_decode(bytes(stream2))[0] == patched:
            out = bytearray(raw)
            out[off:off + size] = stream2
            return bytes(out), "in place"
    # Keep the stream, but write the copies that produce changed bytes (or copy
    # from them) as literals instead, until it decodes to the patched script.
    ops = refpack_ops(stream)
    literal = set()
    for _ in range(100):
        rebuilt, at = [], 0
        for k, op in enumerate(ops):
            n = len(op[1]) if op[0] == "lit" else op[1]
            rebuilt.append(("lit", patched[at:at + n]) if op[0] == "lit" or k in literal else op)
            at += n
        blob = refpack_build(rebuilt, len(patched))
        got = refpack_decode(blob)[0]
        if got == patched:
            return big_replace(raw, name, blob), f"{len(literal)} copies rewritten"
        bad = next(i for i in range(len(patched)) if got[i] != patched[i])
        at = 0
        for k, op in enumerate(ops):
            n = len(op[1]) if op[0] == "lit" else op[1]
            if at <= bad < at + n:
                literal.add(k)
                break
            at += n
    return big_replace(raw, name, refpack_encode(patched)), "recompressed"


PATCHES = (
    (MATCHMAKING, patch_matchmaking, "Online Versus with Quick Match and Play a Friend only"),
    (ONLINE_HELPERS, patch_online_helpers, "online period lengths with 3 minutes"),
    (MAIN_MENU, patch_main_menu, "main menu Play, Leaderboards, Lobby, Customize, Featured: Online Versus, EASHL, HUT, "
                                "GM Connected; Play > Online without Arena and Online Team Play"),
    (FUT_MENU, patch_fut_menu, "Hockey Ultimate Team without Team of the Week; redeems the coins the Redeem Coins screen was left for"),
    (PUCK_REDEMPTION, patch_puck_redemption, "the main menu's Redeem Coins redeems on entering Hockey Ultimate Team"),
    (HUT_SELECT_TEAMS, patch_hut_select_teams, "Hockey Ultimate Team's Select Jerseys with the jerseys' own names"),
    (HUT_HUB, patch_hut_hub, "Hockey Ultimate Team's hub without the Getting Started overlay"),
    (HUT_COLLECTION, patch_hut_collection, "Hockey Ultimate Team's My Collection with a PWHL tab"),
    (CLUB_CAMPUS_MENU, patch_club_campus_menu, "EASHL without League History and Club Info's Recent Games; "
                                              "Lobby for Drop-In Game"),
    (SIDE_SELECT, patch_side_select, "Team Play / EASHL side select: captains ready their team with 5 seconds left, invites in club rules lobby sessions, "
                                     "a team nobody is on needs no captain, unranked sessions go on to Position Lock, "
                                     "the row a player's cursor leaves is emptied, a player moving onto a side starts "
                                     "at a position he may take, 3 on 3 positions nobody may take are crossed out"),
    (CUSTOM_LIBRARY, patch_custom_library, "Team Play sessions (Drop-In, Club Rules lobby sessions) can start with nobody on a team: players against CPUs; "
                                           "a team nobody is on needs no captain; 3 on 3 sessions offer C, one D and one wing; "
                                           "club matches: a Format row (5 vs 5, 3 vs 3) in Captain's Options"),
    (CLUB_DRESSING_ROOM, patch_club_dressing_room, "the club dressing room shares the club match's format with its members, "
                                                   "shows 3 vs 3 and searches only with a lineup it allows"),
    (LEADERBOARD, patch_leaderboard, "leaderboard rows that only show the players (no popup, no Player Hub)"),
    (COMPONENTS, patch_row_popup, "spreadsheet rows that open nothing when pressed"),
    (LEADERBOARD_COMPONENT, patch_row_popup, "leaderboard rows that open nothing when pressed"),
    (CAROUSEL, patch_carousel, "Carousels of 2 items (Online Versus' Ranked Quick Match and Play a Friend) show both side by side"),
    (ROOM_LIST, patch_room_list, "EASHL > Lobby's room list without the view carousel's arrows, its picture as wide as the panel"),
    (ZONE_ONLINE_MAIN, patch_zone_online_main,"no Player Hub anywhere (R3, View Player HUB)"),
    (ROOM, patch_room, "a lobby room's members in a Team Play game show its format (3v3 / 5v5) beside the controller"),
)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--game", required=True, help="the game folder (holds _compiled and _mods)")
    args = ap.parse_args()
    game = pathlib.Path(args.game)
    for path, patch, what in PATCHES:
        out, _, how = patch((game / "_compiled" / path).read_bytes())
        target = game / "_mods" / path
        target.parent.mkdir(parents=True, exist_ok=True)
        target.unlink(missing_ok=True)  # a hard link into another game folder stays as it was
        target.write_bytes(out)
        print(f"{path}: {what} ({how}) -> {target}")
    for path, source in MATCHMAKING_ICON.items():
        target = game / "_mods" / path
        target.parent.mkdir(parents=True, exist_ok=True)
        target.unlink(missing_ok=True)
        target.write_bytes((game / "_compiled" / source).read_bytes())
        print(f"{path}: Online Versus' Play a Friend tile picture ({source}) -> {target}")
    for path, source in roster_pack.KIT_CARD_PICTURES.items():
        target = game / "_mods" / path
        target.parent.mkdir(parents=True, exist_ok=True)
        target.unlink(missing_ok=True)
        target.write_bytes((game / "_compiled" / source).read_bytes())
        print(f"{path}: Hockey Ultimate Team's jersey card picture ({source}) -> {target}")


if __name__ == "__main__":
    main()
