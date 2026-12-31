"""Make an updated roster the game's built-in one (no Load needed).

The game's own roster lives in db/nhlng.db; its roster tables are the ones a
roster save holds (tools/content/roster_xbox.py). This copies a roster's tables into a
copy of nhlng.db and writes it to <game>/_mods/db/nhlng.db, which the loose
tree device serves instead of _compiled/db/nhlng.db (the install is left as
it is). The menus take team names from the text databases (fe/loc/nhl_*.db),
so those get the roster's names too (Utah Mammoth in Arizona's slot...). Tables the game stores exactly full grow to a roster save's room, as
the Puck Peak roster updater's own game patch does.

Without --roster, the roster is made with the Puck Peak roster updater
(github.com/MatusRiedl/puckpeak-nhl-legacy-rosters, MIT) from the game's own
roster and the data shipped with it (offline), so every player who runs the
same updater version gets the same file and online roster version.

  python tools/content/roster_default.py --game "<...>/NHL Legacy/game" --puckpeak <repo>
  python tools/content/roster_default.py --game ... --puckpeak <repo> --roster SYS-DATA
  python tools/content/roster_default.py --game ... --remove
  python tools/content/roster_default.py --game ... --puckpeak <repo> --link-hut-cards
      (only links the HUT card players into the roster already in _mods)

The players then come from tools/content/data/player_gear.SYS-DATA (a community roster): its
teams' players and lines, ratings, potential and growth, contracts, draft picks and free
agents, with the Puck Peak roster's game ids, faces and photos (tools/content/roster_sysdata.py;
--no-players keeps Puck Peak's). Their equipment comes from the same roster
(tools/content/roster_gear.py).
"""
import argparse
import re
import hashlib
import pathlib
import sys

from spectate_texts import spectate_texts


def load_puckpeak(repo):
    sys.path.insert(0, str(repo))
    from legacy_roster import datasource, pipeline, stock, tdb  # noqa: F401
    return datasource, pipeline, stock, tdb


def parse_db(tdb, data):
    f = tdb.RosterFile.__new__(tdb.RosterFile)
    f._parse_db(data)
    return f


# Portrait numbers given out (Puck Peak's art.portraits.Registry), kept with the
# repo so every build gives a player the same number: the roster pack ships the
# roster and the pictures together, so every player has the same roster online.
PORTRAIT_IDS = pathlib.Path(__file__).resolve().parent / "data" / "portrait_ids.json"


def build_roster(pp, db, photos=False):
    """(SYS-DATA bytes, menu team names, art plan or None): the game's own roster brought up to
    date by Puck Peak (offline). `photos`: players get portrait numbers (PORTRAIT_IDS) and the
    plan lists the photos and logos to draw (tools/content/art_x360.py)."""
    datasource, pipeline, stock, _ = pp
    from legacy_roster.roster import Roster
    src = stock.save_from_database(db)
    pack = datasource.load_pack(print, True)
    steps = pipeline.default_steps(pack)
    data = datasource.gather(Roster(src), set(steps), pack, print, True)
    registry = None
    if photos:
        from legacy_roster.art import portraits as art_portraits
        PORTRAIT_IDS.parent.mkdir(parents=True, exist_ok=True)
        registry = art_portraits.Registry(str(PORTRAIT_IDS))
    result = pipeline.build(src, data, steps, print, art_registry=registry)
    if registry is not None:
        registry.save()
    for line in result.summary():
        print(line)
    if not result.ok:
        for p in result.problems[:40]:
            print("problem:", p)
        raise SystemExit("the updated roster failed Puck Peak's checks; nothing written")
    from legacy_roster.art import portraits
    return result.data, portraits.names(result.builder), getattr(result, "art", None), result.builder


def build_in_place(text, original):
    """`text` (a loc.LocFile with names applied) as bytes that keep `original`'s compressed
    strings where they are and append only new or changed ones, so a roster pack
    (tools/content/roster_pack.py) carries the new names and not the whole text file. None when a new
    text needs a byte the file's Huffman tree cannot encode."""
    import struct
    from legacy_roster.art import loc
    d = original
    dbsize = struct.unpack_from(">I", d, 8)[0]
    t = d[0x20:dbsize]
    nf = t[0x1C]
    rec_len, n = struct.unpack_from(">I", t, 8)[0], struct.unpack_from(">H", t, 0x16)[0]
    r0 = 0x28 + nf * 16
    tail = t[r0 + n * rec_len:]
    end = struct.unpack_from(">I", t, 0x10)[0]
    orig = loc.LocFile(original)
    old = {}  # hash -> (key offset, text offset, key, text)
    for i in range(n):
        a, b, h = struct.unpack_from(">III", t, r0 + i * rec_len)
        e = orig.by_hash[h]
        old[h] = (a, b, e[1], e[2])
    codes = text._codes(text.tree)
    data = bytearray(tail[:end])

    def put(s, width, absent):
        if absent and not s:
            return loc.NO_STRING
        raw = s.encode("utf-8")
        if any(c not in codes for c in raw):
            raise KeyError
        off = len(data)
        bits = "".join(codes[c] for c in raw)
        data.extend(len(raw).to_bytes(width, "big"))
        bits += "0" * (8 - len(bits) % 8)
        data.extend(int(bits[i:i + 8], 2) for i in range(0, len(bits), 8))
        return off

    records = bytearray()
    try:
        for e in sorted(text.entries, key=lambda e: e[0]):
            prev = old.get(e[0])
            a = prev[0] if prev and prev[2] == e[1] else put(e[1], 1, e[3])
            b = prev[1] if prev and prev[3] == e[2] else put(e[2], 2, e[4])
            rec = bytearray(rec_len)
            struct.pack_into(">III", rec, 0, a, b, e[0])
            records += rec
    except KeyError:
        return None
    new_end = len(data)
    data += bytes(-len(data) % 8)
    h = bytearray(t[:0x28])
    count = len(text.entries)
    struct.pack_into(">HH", h, 0x14, count, count)
    struct.pack_into(">I", h, 0x10, new_end)
    struct.pack_into(">I", h, 0x24, loc.crc32_mpeg2(h[4:0x24]))
    table = bytearray(h + t[0x28:r0] + records + data)
    index = d[0x18:0x20]
    struct.pack_into(">I", table, 0, loc.crc32_mpeg2(index))
    table += struct.pack(">I", loc.crc32_mpeg2(table[0x28:]))
    dbh = bytearray(d[:0x18])
    struct.pack_into(">I", dbh, 8, 0x20 + len(table))
    struct.pack_into(">I", dbh, 0x14, loc.crc32_mpeg2(dbh[:0x14]))
    return bytes(dbh) + index + bytes(table)


# The overtime texts of the current NHL rules (shared/gameplay/overtime.cpp plays 3 on 3): the tie
# break options, their help, and the overtime lines. The texts that name the
# situation on the ice ("4-ON-4") stay: they are right when the teams are 4 on 4.
OVERTIME_KEYS = ("5MinThenShootout", "5MINTHENSHOOTOUT", "TXT_5_44_SO", "SingleOt4on4", "SINGLEOT4ON4",
                 "TXT_SINGLEOT_4", "TXT_SINGLE_OT_4_ON_4", "TieBreak_Desc", "TIEBREAK_DESC",
                 "Overtime1", "Overtime2", "Overtime3", "Overtime1_ABRV", "Overtime2_ABRV", "Overtime3_ABRV",
                 "TXT_OTD1", "TXT_OTD2", "TXT_OTD3", "TXT_OTF1", "TXT_OTF2", "TXT_OTF3",
                 "overtimePage1", "overtimePage2")
FOUR_ON_FOUR = re.compile(r"4(\s?(?:on|v|vs\.?|-|na|x|gg\.?|contre|gegen|mot|vastaan|на|против)\s?)4", re.I)


def overtime_texts(text):
    """3 on 3 for 4 on 4 in the overtime texts (every language writes it with two 4s)."""
    changed = 0
    for e in text.entries:
        if e[1] in OVERTIME_KEYS and e[2]:
            new = FOUR_ON_FOUR.sub(lambda m: "3" + m.group(1) + "3", e[2])
            if new != e[2]:
                e[2] = new
                changed += 1
    return changed


# Create Game Session's Ejections row (online/client/lobby/session_settings.cpp), in English in every
# language (a text needing a byte the language's Huffman tree lacks is left out).
EJECTION_TEXTS = {
    "TXT_EJECTIONS": "Ejections",
    "TXT_EJECTIONS_HELP": "Game misconducts. Off: a player who gets a major serves his 5 minutes and "
                          "comes back. On: a game misconduct sends him off for the rest of the game.",
    # Its Format row (OTP Club Rules on only): 5 vs 5, or EASHL 3 vs 3 (online/client/match/three_on_three.cpp)
    "TXT_SKATERS": "Format",
    "TXT_SKATERS_HELP": "5 vs 5, or 3 vs 3: three skaters and a goalie a side (8 players at most: C, D and one "
                        "wing), played outdoors.",
    "TXT_SKATERS_5": "5 vs 5",
    "TXT_SKATERS_3": "3 vs 3",
    # The club dressing room's (Captain's Options, tools/content/ui_patch.py CLUB_DRESSING_ROOM)
    "TXT_CLUBS_SKATERS_HELP": "5 vs 5 or 3 vs 3. A 3 vs 3 club brings 4 members at most: C, one D, one wing and G. "
                              "Challenges are always 5 vs 5.",
    "TXT_CLUBS_3V3_LINEUP": "3 vs 3 takes C, one D, one wing and G (4 members at most). Change positions, or set Format "
                            "to 5 vs 5 in Captain's Options.",
}


# Create Game Session's OTP Club Rules row reads "Use EASHL Player" (on: everyone plays their
# EASHL pro; off: any player, as before). Only the row's name changes, in English in every
# language; its help text ("Turn on to play with your online Pro.") already says what it does.
# The Redeem Coins screen told players to look in HUT's Extras menu; its button redeems now
# (tools/content/ui_patch.py PUCK_REDEMPTION).
RENAMED_TEXTS = {
    "TXT_OTP_CLUB_RULES_HEADER": "Use EASHL Player",
    "TXT_REDEEM_BLURB": "Playing other modes earns Hockey Ultimate Team Coins. Select 'Redeem Coins' to enter "
                        "Hockey Ultimate Team and add them to your club.",
}


def renamed_texts(text):
    """The RENAMED_TEXTS texts the game has, rewritten (in capitals where the game's text is:
    the capitals-only file has no lower-case Latin letters; a text needing a byte the file
    cannot encode stays). The number of texts changed."""
    codes = text._codes(text.tree)
    changed = 0
    for e in text.entries:
        new = RENAMED_TEXTS.get(e[1])
        if new and e[2] and e[2].isupper():
            new = new.upper()
        if new and e[2] != new and all(c in codes for c in new.encode("utf-8")):
            e[2] = new
            changed += 1
    return changed


def menu_texts(text):
    """Texts the menu patches (tools/content/ui_patch.py) and the game's own additions need: the 3
    minute online period, "3MIN", written as the language writes "5MIN", and the Ejections
    row's texts. The number of texts added."""
    added = 0
    five = text.get("5MIN")
    if five and "5" in five and not text.get("3MIN"):
        text.set("3MIN", five.replace("5", "3"))
        added += 1
    codes = text._codes(text.tree)
    for key, value in EJECTION_TEXTS.items():
        if text.get(key) is None and all(c in codes for c in value.encode("utf-8")):
            text.set(key, value)
            added += 1
    return added


# GM Connected's server errors (sub_8316D6B8 shows one of them) all read "This RinkSide
# server is currently not available": each gets its cause after it, in English, so a
# player's screenshot says which went wrong (a sign-in, a reply the game could not read,
# the connection, its cache).
SERVER_ERROR_CAUSES = {
    "TXT_MUD_SERVER_ERROR_NOT_AUTHORIZED": "sign-in",
    "TXT_MUD_SERVER_ERROR_PARSING_PROBLEM": "reply",
    "TXT_MUD_SERVER_ERROR_FORMATTING_PROBLEM": "request",
    "TXT_MUD_SERVER_ERROR_COMMUNICATION_PROBLEM": "connection",
    "TXT_MUD_SERVER_ERROR_CACHING_PROBLEM": "cache",
}


def server_error_texts(text):
    """Each GM Connected server error with its cause: " (error: sign-in)". Texts needing a
    byte the file cannot encode stay. The number of texts changed."""
    codes = text._codes(text.tree)
    changed = 0
    for e in text.entries:
        cause = SERVER_ERROR_CAUSES.get(e[1])
        if not cause or not e[2] or "(error:" in e[2]:
            continue
        new = f"{e[2]} (error: {cause})"
        if all(c in codes for c in new.encode("utf-8")):
            e[2] = new
            changed += 1
    return changed


# Hockey Ultimate Team's refused bids, Buy Nows and trade offers: the auction screens show the text of the
# server's error code (guest sub_82F95520), and all but two of them read "An error has occurred. Please try
# again.". These are the reasons RinkSide's servers give (online/rust/crates/blazeserver/src/hut/trade.rs
# insert_offer, HutTradeManager.InsertOffer), in English for every language.
HUT_TRADE_ERRORS = {
    "CARDS_CB_ERR_CARD_MISMATCH": "Your offer is more than this item can be sold for. Please offer fewer Coins.",
    "CARDS_CB_ERR_TRADE_YOUR_CARD": "This is your own auction. You cannot bid on it.",
    "CARDS_CB_ERR_TRADE_CARD_ALREADY_OFFERED": "An item in your offer is already up for trade. Please remove it and try again.",
    "CARDS_CB_ERR_TRADE_MISMATCH": "Another team has already bid this much or more. Please make a higher bid.",
}


def hut_trade_texts(text):
    """HUT_TRADE_ERRORS over the generic texts. Texts needing a byte the file cannot encode stay.
    The number of texts changed."""
    codes = text._codes(text.tree)
    changed = 0
    for e in text.entries:
        new = HUT_TRADE_ERRORS.get(e[1])
        if new and e[2] != new and all(c in codes for c in new.encode("utf-8")):
            e[2] = new
            changed += 1
    return changed


# The Online Versus queue's player counts: the game's own server counted them, ours
# doesn't (the website shows who is online), so they always said 0. They become a
# single space: the census lines then show nothing. An empty text crashes the game
# on Online Versus (a jump to 0x6161206C, 2026-10-28).
QUEUE_COUNT_KEYS = ("OSDK_TOT_PLAYERS_ONLINE99", "OSDK_TOT_PLAYERS_INGAME99", "OSDK_TOT_PLAYERS_SEARCHING")


def queue_counts(text):
    """The queue's player count lines blanked. The number of texts changed."""
    changed = 0
    for e in text.entries:
        if e[1] in QUEUE_COUNT_KEYS and e[2] != " ":
            e[2] = " "
            changed += 1
    return changed


# An online lobby's footer shows "LS List members" (OSDK_USER_LIST): the left stick opens
# RinkSide's invite list there (shared/input/input_block.cpp NoteInviteButton), so the footer says so,
# with the language's own "Invite Friends" text (OSDK_INVITE_FRIENDS).
def invite_footer_texts(text):
    """The left stick's lobby footer text as the language's Invite Friends. The number of
    texts changed."""
    invite = text.get("OSDK_INVITE_FRIENDS")
    if not invite or text.get("OSDK_USER_LIST") in (None, invite):
        return 0
    codes = text._codes(text.tree)
    if not all(c in codes for c in invite.encode("utf-8")):
        return 0
    changed = 0
    for e in text.entries:
        if e[1] == "OSDK_USER_LIST" and e[2] != invite:
            e[2] = invite
            changed += 1
    return changed


# The online texts that name EA's servers ("<0> is connecting to the EA Servers...",
# "Lost connection to EA Servers"...) name RinkSide's: our servers answer them. The texts
# are picked in English (an EA server / connection / sign-in line); the terms, account and
# credits texts stay EA's. In every language only the bare EA becomes RinkSide ("serveurs
# EA", "EA-Servern", "EA:n palvelimiin" -> "RinkSiden"); "EA SPORTS" (the brand), "EA®"
# and "EA Access" stay, while "EA Sports" (only ever "the EA Sports servers") goes.
RINKSIDE = "RinkSide"
EA_SERVER_TEXT = re.compile(r"\bEA(?: Sports)? servers?\b|\b(?:signed in|connected) to EA\b", re.I)
EA_KEEP_KEYS = re.compile(r"TOS|TOC|TERMS|RTRTC|ACCT|ACCOUNT|CREDITS|ORIGIN|DISCLAIMER|CONFTOC|UNDERAGE_ERROR_DDP", re.I)
EA_POSSESSIVE = re.compile(r"(?<![\w-])EA:(n|s)\b")  # Finnish EA:n, Swedish EA:s
EA_SPORTS_SERVERS = re.compile(r"(?<![\w-])EA Sports\b(?! Season)")
BARE_EA = re.compile(r"(?<![\w-])EA(?![\w®™]|\s?SPORTS|\s?Access)")


def rinkside(text):
    """`text` with RinkSide for EA (see RINKSIDE)."""
    text = EA_POSSESSIVE.sub(lambda m: RINKSIDE + m.group(1), text)
    return BARE_EA.sub(RINKSIDE, EA_SPORTS_SERVERS.sub(RINKSIDE, text))


def rinkside_keys(english):
    """The keys of the texts about EA's servers, from the English text file."""
    return {e[1] for e in english.entries
            if e[1] and e[2] and EA_SERVER_TEXT.search(e[2]) and not EA_KEEP_KEYS.search(e[1])}


def rinkside_texts(text, keys):
    """RinkSide for EA in the `keys` texts (rinkside_keys). Texts needing a byte the file's
    Huffman tree cannot encode stay as they are. The number of texts changed."""
    codes = text._codes(text.tree)
    changed = 0
    for e in text.entries:
        if e[1] not in keys or not e[2]:
            continue
        new = rinkside(e[2])
        if new != e[2] and all(c in codes for c in new.encode("utf-8")):
            e[2] = new
            changed += 1
    return changed


def write_names(game, names):
    """The text databases with the roster's team names, the overtime texts, the menu
    patches' texts, blank queue player counts, the invite footer, RinkSide for EA in the server texts and Hockey Ultimate Team's trade errors, into _mods (as Puck Peak's install_names, but written in place:
    build_in_place)."""
    from legacy_roster.art import loc
    written = 0
    loc_dir = game / "_compiled" / "fe" / "loc"
    english = loc.LocFile((loc_dir / "nhl_eng_us.db").read_bytes())
    servers = rinkside_keys(english)
    for original in sorted(loc_dir.glob("nhl_*.db")):
        raw = original.read_bytes()
        text = loc.LocFile(raw)
        limits = text.limits()
        named = loc.apply_names(text, names)
        if not (overtime_texts(text) + menu_texts(text) + spectate_texts(text) + queue_counts(text) + invite_footer_texts(text)
                + rinkside_texts(text, servers) + server_error_texts(text) + hut_trade_texts(text)
                + renamed_texts(text)) and not named:
            continue
        over = text.over_limit(limits)
        if over:  # never a text longer than the game's buffers hold
            print(f"{original.name}: names NOT written, {over[0][0]} is {over[0][1]} bytes (room {over[0][2]})")
            continue
        out = build_in_place(text, raw)
        if out is None:
            print(f"{original.name}: names NOT written (a name needs a character this file cannot store)")
            continue
        check = loc.LocFile(out)
        assert all(check.get(e[1]) == e[2] for e in text.entries if e[1])
        target = game / "_mods" / "fe" / "loc" / original.name
        target.parent.mkdir(parents=True, exist_ok=True)
        target.unlink(missing_ok=True)  # a hard link into another game folder stays as it was
        target.write_bytes(out)
        written += 1
    print(f"team names written in {written} text databases")


# Hockey Ultimate Team's card set (tools/content/hut_cards.py): a card over 2^24 is a variant of the
# player its low 24 bits name (a Legacy card, an NHL 12 legend).
HUT_CARDS = pathlib.Path(__file__).resolve().parents[2] / "online" / "zamboni" / "ZamboniUltimateTeam" / "Static" / "fcc12_playercards.sql"
LINK_LIMIT = 16000  # player links from here up are the game's own (Puck Peak's builder.LINK_LIMIT)


def link_card_players(tdb, data):
    """Every player a HUT card variant names gets a player link (caBZ, exhibitionplayers: link
    -> player id). A HUT game finds its players through it (sub_82B19F50 queries it by player id
    for the roster index): one without a link plays as a default player (a stock body, default
    ratings, a left shot). The Puck Peak update takes the links of players on no team and no
    free-agent list back, the Legacy players' among them (Datsyuk...), where the game's own
    roster links every player. A new link takes the lowest free number, as Puck Peak's do."""
    import hut_cards
    f = parse_db(tdb, data)
    links, bio = f.tables["caBZ"], f.tables["cPbu"]
    players = {bio.get(i, "game_id") for i in range(bio.cur_rec)}
    linked = {links.get(i, "qFky") for i in range(links.cur_rec)}
    used = {links.get(i, "qEfv") for i in range(links.cur_rec)}
    wanted = {card & 0xFFFFFF for card in hut_cards.read_dump(HUT_CARDS) if card >= 1 << 24}
    missing = sorted(wanted & players - linked)
    if not missing:
        return data
    if links.cur_rec + len(missing) > links.max_rec:
        raise SystemExit(f"caBZ has no room for {len(missing)} more player links")
    free = (n for n in range(LINK_LIMIT) if n not in used)
    for pid in missing:
        links.add_record({"BERR": 0, "qEfv": next(free), "qFky": pid})
    out = f.build_db()
    parse_db(tdb, out)  # re-read: every CRC must hold
    print(f"linked {len(missing)} HUT card players the roster had no link for")
    return out


# Commentary team names come from exhibitionteams.audioid: the game asks the speech bank for the
# sample of that id, not for the team's own name. A roster that renames a stock slot keeps the
# slot's recording, so the announcer calls the team it replaced: Utah Mammoth (22) still had
# Arizona's 22, and Seattle Kraken (30) and Vegas Golden Knights (31) the All-Star rows' 1378 and
# 1323. A team left on the stock custom-team value 0 gets the Anaheim Ducks (0 is their sample).
# 511 is the stock value for teams with no commentary name: Karlskrona, Malmö, KooKoo, Vålerenga,
# EASHL 1 and EASHL 2 use it.
NO_COMMENTARY_NAME = 511
TEAM_AUDIOIDS = {
    22: NO_COMMENTARY_NAME,  # Utah Mammoth: stock slot 22 was the Arizona Coyotes
    30: NO_COMMENTARY_NAME,  # Seattle Kraken: stock slot 30 was an All-Star team
    31: NO_COMMENTARY_NAME,  # Vegas Golden Knights: stock slot 31 was an All-Star team
}
ANAHEIM_TEAM = 0            # the team whose exhibitionteams.audioid is 0


def team_audioids(tdb, data):
    """`data` (a database's bytes) with NO_COMMENTARY_NAME as the commentary name of the teams
    whose stock slot's recording is not theirs (TEAM_AUDIOIDS) and of the teams still on the stock
    0 (Anaheim's, the custom-team value). The [(index, old, new, name)] changed."""
    f = parse_db(tdb, data)
    teams = f.tables["ttOk"]
    changed = []
    for i in range(teams.cur_rec):
        index = teams.get(i, "qEfv")   # index: the team rows are keyed by it
        audio = teams.get(i, "Nzao")   # audioid
        new = TEAM_AUDIOIDS.get(index)
        if new is None and audio == 0 and index != ANAHEIM_TEAM:
            new = NO_COMMENTARY_NAME
        if new is None or new == audio:
            continue
        teams.set(i, "Nzao", new)
        changed.append((index, audio, new, teams.get(i, "JkmY")))
    if not changed:
        return data, changed
    out = f.build_db()
    parse_db(tdb, out)  # re-read: every CRC must hold
    return out, changed


def merge(tdb, db, roster_bytes):
    game = parse_db(tdb, db)
    roster = tdb.RosterFile(data=roster_bytes)
    for tag in roster.order:
        T, own = roster.tables[tag], game.tables.get(tag)
        if own is None:
            raise SystemExit(f"nhlng.db has no table {tag}")
        if (T.field_defs, T.rec_len) != (own.field_defs, own.rec_len):
            raise SystemExit(f"table {tag}: the roster's fields differ from the game's")
        if T.cur_rec > own.max_rec:
            own.grow(T.max_rec)
        used = T.cur_rec * T.rec_len
        own.records[:] = T.records[:used] + bytes(len(own.records) - used)
        own.cur_rec = T.cur_rec
    out = game.build_db()
    parse_db(tdb, out)  # re-read: every CRC must hold
    if "ttOk" in game.tables:
        out, changed = team_audioids(tdb, out)
        for index, old, new, _ in changed:
            print(f"team {index}: commentary name {old} -> {new}")
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--game", required=True, help="the game folder (holds _compiled)")
    ap.add_argument("--puckpeak", help="the Puck Peak roster updater repo")
    ap.add_argument("--roster", help="use this roster save (SYS-DATA or Xbox) instead of making one")
    ap.add_argument("--remove", action="store_true", help="go back to the game's own roster")
    ap.add_argument("--photos", action="store_true",
                    help="also the menu photos and logos and Utah's, Seattle's and Vegas's jerseys and ice "
                         "(Puck Peak's pictures, tools/content/art_x360.py, tools/content/looks_x360.py)")
    ap.add_argument("--gear", help="give the players this roster save's equipment (tools/content/roster_gear.py; "
                                   "default tools/content/data/player_gear.SYS-DATA)")
    ap.add_argument("--no-gear", action="store_true", help="keep the roster's own equipment")
    ap.add_argument("--players", help="take the players of this community roster save (tools/content/roster_sysdata.py; "
                                      "default tools/content/data/player_gear.SYS-DATA)")
    ap.add_argument("--no-players", action="store_true", help="keep the Puck Peak roster's players")
    ap.add_argument("--link-hut-cards", action="store_true",
                    help="only give the HUT card players links in the roster already in _mods (link_card_players)")
    args = ap.parse_args()

    game = pathlib.Path(args.game)
    original = game / "_compiled" / "db" / "nhlng.db"
    target = game / "_mods" / "db" / "nhlng.db"
    if args.remove:
        target.unlink(missing_ok=True)
        for f in (game / "_mods" / "fe" / "loc").glob("nhl_*.db"):
            f.unlink()
        print("removed the roster and team names from _mods: the game uses its own again")
        return
    if not args.puckpeak:
        ap.error("--puckpeak is needed (its table code reads and writes the database)")
    pp = load_puckpeak(args.puckpeak)
    if args.link_hut_cards:
        out = link_card_players(pp[3], target.read_bytes())
        target.unlink()  # a hard link into another game folder stays as it was
        target.write_bytes(out)
        print(f"wrote {target} ({len(out)} bytes, sha256 {hashlib.sha256(out).hexdigest()[:16]})")
        return
    db = original.read_bytes()
    names = art = builder = None
    new_photos = {}
    if args.roster:
        roster = pathlib.Path(args.roster).read_bytes()
    else:
        roster, names, art, builder = build_roster(pp, db, args.photos)
        if not args.no_players:
            import roster_sysdata
            from legacy_roster import stock
            disc = stock.save_from_database(db)
            disc = pp[3].RosterFile(data=disc if isinstance(disc, (bytes, bytearray)) else disc.build())
            players = pathlib.Path(args.players or roster_sysdata.PLAYERS).read_bytes()
            added = set()
            roster = roster_sysdata.merge(pp[3], roster, players, disc=disc, added_ids=added)
            if art and added:  # the players new to the game: their photos, drawn with the others
                from legacy_roster.art import portraits as art_portraits
                registry = art_portraits.Registry(str(PORTRAIT_IDS))
                roster, new_photos = roster_sysdata.give_photos(pp[3], roster, added, pp[0].load_pack(None, True),
                                                                registry)
                registry.save()
                art[0].update(new_photos)
    if not args.no_gear:
        import roster_gear
        roster = roster_gear.apply_bytes(pp[3], roster, args.gear or roster_gear.GEAR)
    out = link_card_players(pp[3], merge(pp[3], db, roster))
    target.parent.mkdir(parents=True, exist_ok=True)
    target.unlink(missing_ok=True)  # a hard link into another game folder stays as it was
    target.write_bytes(out)
    print(f"wrote {target} ({len(out)} bytes, sha256 {hashlib.sha256(out).hexdigest()[:16]})")
    if names:
        write_names(game, names)
    if art:
        import art_x360
        import looks_x360
        art_x360.write(game, art)
        looks_x360.write(game, roster, builder)
        if new_photos:
            import roster_sysdata
            kept = roster_sysdata.drop_missing_photos(pp[3], roster, game, new_photos)
            if kept is not roster:
                roster = kept
                out = link_card_players(pp[3], merge(pp[3], db, roster))
                target.write_bytes(out)
                print(f"wrote {target} again ({len(out)} bytes, sha256 {hashlib.sha256(out).hexdigest()[:16]})")
    # The menu patches travel in the same pack.
    import ui_patch
    for path, patch, _ in ui_patch.PATCHES:
        patched, _, _ = patch((game / "_compiled" / path).read_bytes())
        (game / "_mods" / path).parent.mkdir(parents=True, exist_ok=True)
        (game / "_mods" / path).unlink(missing_ok=True)  # not through a hard link (as above)
        (game / "_mods" / path).write_bytes(patched)


if __name__ == "__main__":
    main()
