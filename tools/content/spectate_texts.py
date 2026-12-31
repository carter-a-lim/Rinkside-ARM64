"""The texts of the spectating front end (online/client/spectating/spectate_ui_assets.inc, documentation/online/spectate-ui.md).

The patched movies ask the game's localizer for these keys (ltxt, the menus' item names,
popup messages). tools/content/roster_default.py writes them into every text database
(<game>/_mods/fe/loc/nhl_*.db) with the menu patches' other texts. Only English exists:
every language gets the English text. A text needing a byte the file's Huffman tree
cannot encode is left out of that file (the key then shows), as rinkside_texts does.
"""

# <0> is the game's own placeholder (gEaso.formatString).
TEXTS = {
    # Game browser: the status column of a match in progress, the A legend.
    "RS_GB_LIVE": "In Progress",
    "RS_GB_LIVE_WATCHING": "In Progress - <0> Watching",
    "RS_SPECTATE": "Spectate",
    # A match from the room that takes mid-match joins (Blaze's RSMID, RSNOPEN: open positions).
    "RS_GB_MIDGAME": "Mid-Game - <0> Open",
    "RS_GB_MIDGAME_FULL": "Mid-Game - Full",
    "RS_GB_JOIN_MIDGAME": "Join Mid-Game",
    # The tag under the scorebug while spectating, and its controls line.
    "RS_SPECTATING": "SPECTATING",
    "RS_SPEC_LIVE": "LIVE",
    "RS_SPEC_CATCHUP": "Catching up...",
    "RS_SPEC_LEGEND": "LB/RB  Camera     Y  Next Player     START  Menu",
    # Spectator pause menu.
    "RS_CAMERA": "Camera",
    "RS_CAM_BROADCAST": "Broadcast",
    "RS_CAM_PUCK": "Follow Puck",
    "RS_CAM_PLAYER": "Follow Player",
    "RS_NEXT_PLAYER": "Next Player",
    "RS_PREV_PLAYER": "Previous Player",
    "RS_STOP_SPECTATING": "Stop Spectating",
    "RS_STOP_SPECTATING_CONFIRM": "Stop spectating this match and return to the menus?",
    # Create Session, under Use EASHL Player (online/client/lobby/session_settings.cpp).
    "RS_ARCADE_THREES": "Arcade Threes",
    "RS_DROP_IN_FORMAT_HELP": "Choose 5 vs 5, outdoor 3 vs 3 or Arcade Threes. Arcade uses created pros, three-minute periods and MoneyPucks. First to 7 wins.",
    "RS_MID_JOINS": "Allow Mid-Game Joining",
    "RS_MID_JOINS_HELP": "On: players can join open positions while the game is being played. Off: nobody can join once it has started.",
    # Joining the match from the spectator's pause menu (online/client/spectating/seat_request.cpp): the
    # positions are RS_SEAT_<i>, i = team * 6 + (G LD RD LW C RW), team 0 home.
    "RS_JOIN_MATCH": "Join Match",
    # Instead of YourOpponentHasLeftTheMatch when a side of a Team Play match is empty (version_refusal.cpp).
    "RS_OPPONENTS_LEFT": "All opponents have left the game. You win!",
    # The same box on the copy of someone who was only watching.
    "RS_WATCH_ENDED": "The match you were watching has ended, or your connection to it was lost.",
    "RS_JOIN_CANCEL": "Cancel Join",
    **{f"RS_SEAT_{t * 6 + i}": f"{side} {pos}"
       for t, side in enumerate(("Home", "Away"))
       for i, pos in enumerate(("Goalie", "Left Defense", "Right Defense", "Left Wing", "Center", "Right Wing"))},
    # The controls line under the tag (RS_LEGEND_<n>, online/client/spectating/spectate_ui_assets.h SpectateState::legend;
    # <0> a position). The host reads these buttons itself (src/online/observer_camera.cpp).
    "RS_LEGEND_0": "LB/RB  Camera     Y  Next Player",
    "RS_LEGEND_1": "LB/RB  Camera     Y  Next Player     BACK  Join Match",
    # Choosing (<1> the position, <2> the team, <3> its humans now): UP/DOWN the team,
    # LEFT/RIGHT the position on it.
    "RS_LEGEND_2": "Team: <2> (<3> playing)  UP/DOWN     Position: <1>  LEFT/RIGHT     A  Join     B  Cancel",
    "RS_TEAM_0": "Home",
    "RS_TEAM_1": "Away",
    **{f"RS_POS_{t * 6 + i}": pos
       for t in range(2)
       for i, pos in enumerate(("Goalie", "Left Defense", "Right Defense", "Left Wing", "Center", "Right Wing"))},
    "RS_LEGEND_3": "Asking for <0>...     BACK  Cancel",
    "RS_LEGEND_4": "<0>: you join at the next faceoff     BACK  Cancel",
    "RS_LEGEND_5": "Joining as <0>...",
    "RS_LEGEND_6": "That position is no longer open     BACK  Join Match",
    "RS_LEGEND_7": "Match full: watching until a position opens     LB/RB  Camera",
    "RS_LEGEND_8": "LB/RB  Camera     START  Menu",
    "RS_LEGEND_9": "LB/RB  Camera     BACK  Drop In     START  Menu",
    "RS_CAM_CLASSIC": "Classic",
    # A match in progress in a Team Play room or the game browser.
    "RS_WATCH_SESSION": "Spectate Game Session",
    "RS_DROP_IN": "Drop In",
    "RS_ASK_DROP_IN": "This match is being played. Do you want to drop in and play, or spectate?",
    "RS_ASK_WATCH_FULL": "Every position in this match is taken. Do you want to spectate?",
    "RS_ASK_WATCH": "This match is being played. Do you want to spectate?",
    # Players' pause menu.
    "RS_N_WATCHING": "<0> Watching",
    # Its Forfeit item (team games, online/client/match/forfeit.h) and the confirm.
    "RS_FORFEIT": "Forfeit",
    "RS_FORFEIT_CONFIRM": "Are you sure you want to start a vote to forfeit?",
    # Blaze refused a new game: a draining slot or an outdated game (online/client/network/version_refusal.cpp).
    "RS_VERSION_OUT_OF_SYNC": "Client version and server version out of sync, please update your game.",
    # HUT My Team: the jersey pages, the button in Line Assistant's place and its question.
    "RS_HUT_HOME_JERSEY": "Home Jersey",
    "RS_HUT_AWAY_JERSEY": "Away Jersey",
    "RS_HUT_EQUIP_BEST": "Equip Best Team",
    "RS_HUT_EQUIP_BEST_CONFIRM":
        "Equip your best team? The best players and head coach you own will replace your current lines. "
        "Your jerseys, logo and arena stay.",
}


# Wordings an earlier pack shipped, replaced by TEXTS' (a pack built on top of one gets the new one).
PREVIOUS = {
    "RS_LEGEND_2": ("Join as  < <0> >     A  Confirm     B  Cancel",),
}


def spectate_texts(text):
    """Adds the missing TEXTS to `text` (a loc.LocFile), and replaces one of our earlier
    wordings (PREVIOUS) with the current one; any other text there (a translation) stays.
    The number of texts added or replaced."""
    codes = text._codes(text.tree)
    added = 0
    for key, value in TEXTS.items():
        have = text.get(key)
        if have and have not in PREVIOUS.get(key, ()):
            continue
        if not all(c in codes for c in (key + value).encode("utf-8")):
            continue
        text.set(key, value)
        added += 1
    return added
