"""Hockey Ultimate Team player cards from the roster every player has (the roster pack:
<game>/_mods/db/nhlng.db, else the game's own), so HUT has the current players.

A player card's id is the player's game_id in the roster (the game draws the card from
the roster entry), so the card set must come from the same roster as the players' games:
a card whose player the roster lacks stops HUT at "Loading Hockey Ultimate Team".

Per player on a team the game has jersey art for (with --photos-only, only those with a headshot: the roster's hasportrait; a card of another shows a silhouette): position (C 0, LW 1, RW 2, left D 3, right D 4, G 5), team, jersey number,
country, the game overall from the player's ratings and the five card ratings, each the mean of
the roster's ratings it stands for (skaters: skating, shooting, hands, checking, defence; goalies: glove, stick,
five hole, rebounds, positioning). A Legacy card is his self in the game as it shipped: the overall and ratings of
the game's own roster (_compiled/db/nhlng.db), the legends' too. The NHL 12 set's legends (Gretzky, Lemieux, Roy)
keep that set's card ids and teams when the roster has their player.

The game draws a card's design from its id's bits 28-30: 0 the normal cards, 1 the Team of the Week's, 2 the
legends'. Legacy cards are the Team of the Week's not rare design, legends the legends'.

Writes a pg_dump-style file (CREATE TABLE + COPY) the Blaze server loads into
fcc_playercards (online/blazeserver/UltimateTeamHost.cs):

    python tools/content/hut_cards.py --game "<...>/NHL Legacy/game" --puckpeak <Puck Peak repo>
"""
import argparse
import pathlib
import sys

ROOT = pathlib.Path(__file__).resolve().parent
DEFAULT_OUT = ROOT.parents[1] / "online" / "zamboni" / "ZamboniUltimateTeam" / "Static" / "fcc12_playercards.sql"
OLD_SET = ROOT.parents[1] / "online" / "zamboni" / "ZamboniUltimateTeam" / "Static" / "source" / "nhl12_playercards.sql"

SKATER_GROUPS = (
    ("Acceleration", "Agility", "Balance", "Speed", "Endurance"),
    ("Slap Shot Accuracy", "Slap Shot Power", "Wrist Shot Accuracy", "Wrist Shot Power"),
    ("Deking", "Hand-Eye", "Passing", "Puck Control"),
    ("Body Checking", "Strength", "Aggressiveness", "Durability"),
    ("Defensive Awareness", "Shot Blocking", "Stick Checking", "Faceoffs"),
)
GOALIE_GROUPS = (
    ("Glove Side High", "Glove Side Low"),
    ("Stick Side High", "Stick Side Low"),
    ("Five Hole", "Angles", "Breakaway"),
    ("Rebound Control", "Shot Recover", "Poke Check"),
    ("Vision", "Poise", "Agility", "Speed"),
)
# w . (five group means) + b, per forwards / defence / goalies (least squares on the NHL 12 card set): the hidden
# grade (zrating, rare) that set would give a player. pack_odds hands it out; no pack rolls by it.
OVERALL = {
    "F": ((0.073, 0.010, 0.342, 0.239, 0.254), 3.439),
    "D": ((0.255, -0.167, 0.274, 0.098, 0.490), 1.932),
    "G": ((0.484, -0.186, 0.349, -0.232, 0.570), -2.161),
}
# The game's own order of a player's ratings (online/client/hut/hut_boosts.cpp), slots 1 on.
SKATER_SLOTS = ("Acceleration", "Aggressiveness", "Agility", "Balance", "Body Checking", "Defensive Awareness", "Deking",
                "Discipline", "Durability", "Endurance", "Faceoffs", "Fighting Skill", "Hand-Eye", "Offensive Awareness",
                "Passing", "Poise", "Puck Control", "Shot Blocking", "Slap Shot Accuracy", "Slap Shot Power", "Speed",
                "Stick Checking", "Strength", "Wrist Shot Accuracy", "Wrist Shot Power")
GOALIE_SLOTS = ("Aggressiveness", "Agility", "Angles", "Breakaway", "Durability", "Endurance", "Five Hole",
                "Glove Side High", "Glove Side Low", "Passing", "Poise", "Poke Check", "Puck Playing Frequency",
                "Rebound Control", "Shot Recover", "Speed", "Stick Side High", "Stick Side Low", "Vision")
LEGACY_RATINGS = ROOT.parents[1] / "online" / "client" / "hut" / "hut_legacy_ratings.inc"
LEGACY = 24  # a Legacy card's id: this over the player's id: the Team of the Week's design (24 >> 4 is 1)
LEGEND = 40  # the id of a legend (LEGENDS) without an NHL 12 card: the legends' design (40 >> 4 is 2)
LEGENDS = {2096: 8}  # legends of the roster without an NHL 12 legend card: Sakic, Colorado
NATIONAL = 8  # the national teams' league (Austria, Canada, ...)
# The PWHL expansion (tools/content/pwhl_merge.py) has no player in HUT: its players (ids from 16384) are not carded
# and its teams (league 16, which leagues() leaves out) are not player_teams; main() checks both. Its teams' logo and
# jersey cards are in (team_cards), and so are its teams in fcc12_leagues, which My Collection's lists join.
PWHL_LEAGUE, FIRST_PWHL_PLAYER = 16, 16384
RARE_FROM = 80  # gold "rare" cards: the NHL 12 set's are 67-93, its common ones at most 81
COLUMNS = ("carddbid", "attribute1", "stat1", "attribute8", "attribute6", "firstname", "lastname", "stat3",
           "preferredposition", "commonname", "stat4", "attribute5", "stat2", "nation", "stat5", "teamid",
           "rating", "injury", "fieldpos", "formationid", "attribute4", "attribute2", "attribute3",
           "injuryduration", "attribute7", "rare", "zrating", "zvictory", "zlegendary", "legacy", "jerseynum")
TEXT = {"firstname", "lastname", "commonname"}


def read_dump(path):
    """{carddbid: {column: value}} of a pg_dump of fcc_playercards."""
    rows, cols, inside = {}, None, False
    for line in pathlib.Path(path).read_text(encoding="utf-8").splitlines():
        if line.startswith("COPY ") and "fcc" in line and "playercards" in line:
            cols = line[line.index("(") + 1:line.index(")")].replace(" ", "").split(",")
            inside = True
            continue
        if inside:
            if line == "\\.":
                break
            vals = line.split("\t")
            row = dict(zip(cols, vals))
            rows[int(row["carddbid"])] = row
    return rows


def clamp(v, lo=40, hi=99):
    return max(lo, min(hi, int(round(v))))


ARTASSETS = (pathlib.Path("_compiled") / "fe" / "ion" / "artassets", pathlib.Path("_mods") / "fe" / "ion" / "artassets")


def art_ids(db):
    """{team: its art id} from the roster's teams (exhibitionteams). A card's team counts as the
    game's teams do, from 0 (Anaheim 0, Winnipeg 1, ..., Bakersfield 33, Belleville 34): the
    roster's team id less one. The art files are named by the team's art id instead, which is the
    team for the NHL's 32 only (Belleville's logo is t131, t34 is Austria's)."""
    teams = db.tables["ttOk"]
    return {teams.get(r, "qEfv"): teams.get(r, "rnOl") for r in range(teams.cur_rec)}


def art_teams(game, arts):
    """Teams the game has jersey art for (a card of another team stops HUT's lists waiting for
    its pictures; jersey_<style>_<art id>_<n>)."""
    art = {int(p.name.split("_")[2]) for a in ARTASSETS for p in (game / a / "jerseys").glob("jersey_*_*_*.big")}
    return {team for team, art_id in arts.items() if art_id in art}


def logo_teams(game, arts):
    """Teams the game has a logo for (teamlogos/t<art id>) and a logo card picture for
    (teamlogosdynasty/d<art id>, which a logo card draws)."""
    def ids(folder, prefix):
        return {int(p.stem[1:]) for a in ARTASSETS for p in (game / a / folder).glob(f"{prefix}*.big")
                if p.stem[1:].isdigit()}
    art = ids("teamlogos", "t") & ids("teamlogosdynasty", "d")
    return {team for team, art_id in arts.items() if art_id in art}


def has_art(card_team, art):
    """Whether a card of this team (counted from 0) goes in the set: the game has its art."""
    return card_team in art


def player_teams(game, db, arts):
    """The teams whose players are carded: those the game has jersey art for (by art id) in a
    league My Collection lists (fcc_leagues, leagues 0-11: its search inner joins it). The set
    used to read the jersey files' art ids as teams, which is right for the NHL only: it left
    74 other clubs (11 AHL, every European and junior league's most) with no cards at all.
    National teams (league NATIONAL) are not clubs: their players have no club in the roster
    and the roster never retires them, so they are not carded."""
    return art_teams(game, arts) & {team for team, league in leagues(db).items() if league != NATIONAL}


def dressed(db):
    """{player id: the teams whose roster (exhibitionrostertable) dresses him}: the roster
    table names a player by his link (exhibitionplayers: index -> player id)."""
    links = db.tables["caBZ"]
    link = {links.get(i, "qEfv"): links.get(i, "qFky") for i in range(links.cur_rec)}
    roster, out = db.tables["ulGe"], {}
    for i in range(roster.cur_rec):
        out.setdefault(link.get(roster.get(i, "TWSX")), set()).add(roster.get(i, "BSXd"))
    return out


def ratings_of(db):
    """{player id: the five card category means} from a roster's ratings."""
    from legacy_roster.schema import LIST_SKATER, LIST_GOALIE
    ratings = {}
    for table, groups, fields in ((db.tables["yvSd"], SKATER_GROUPS, LIST_SKATER),
                                  (db.tables["yuHm"], GOALIE_GROUPS, LIST_GOALIE)):
        for i in range(table.cur_rec):
            ratings[table.get(i, "game_id")] = [
                sum(table.get(i, fields[n]) + 36 for n in names) / len(names) for names in groups]
    return ratings


def overalls_of(db):
    """Use all 25 ratings for both current and historical skaters. Keep stored goalie overalls."""
    from legacy_roster.schema import LIST_SKATER
    from skater_overall import stored_overall
    bio, skaters, goalies = db.tables["cPbu"], db.tables["yvSd"], db.tables["yuHm"]
    positions = {bio.get(i, "game_id"): bio.get(i, "position") for i in range(bio.cur_rec)}
    fields = [LIST_SKATER[name] for name in SKATER_SLOTS]
    results = {}
    for i in range(skaters.cur_rec):
        pid = skaters.get(i, "game_id")
        value = stored_overall(positions.get(pid), [skaters.get(i, field) for field in fields])
        if value is not None:
            results[pid] = value + 36
    for i in range(goalies.cur_rec):
        if goalies.get(i, "c_overall"):
            results[goalies.get(i, "game_id")] = goalies.get(i, "c_overall") + 36
    return results


def card(bio, i, means, team, card_id, prev, legacy, overall=None):
    """A player card: rated `overall` (none stored in the roster: as the NHL 12 set rates him) with his plain ratings.
    Its team is the roster's team id less one (a card's team counts from 0: Anaheim 0, Winnipeg 1, Boston 2, ...)."""
    pos = bio.get(i, "position")
    if pos == 4:
        card_pos, group = 5, "G"
    elif pos == 3:
        card_pos, group = (4 if bio.get(i, "handedness") else 3), "D"
    else:
        card_pos, group = pos, "F"
    weights, bias = OVERALL[group]
    ranked = clamp(sum(w * m for w, m in zip(weights, means)) + bias)
    attrs = [clamp(m) for m in means]
    overall = ranked if overall is None else overall
    return {
        "carddbid": card_id, "firstname": bio.get(i, "firstname"), "lastname": bio.get(i, "lastname"),
        "commonname": None, "preferredposition": card_pos, "fieldpos": card_pos, "teamid": team - 1,
        "nation": bio.get(i, "intlcountry"), "rating": overall,
        "attribute1": attrs[0], "attribute2": attrs[1], "attribute3": attrs[2], "attribute4": attrs[3],
        "attribute5": attrs[4], "attribute6": 0,
        "attribute7": int(prev.get("attribute7", 1)), "attribute8": int(prev.get("attribute8", 80)),
        "stat1": 0, "stat2": 0, "stat3": 0, "stat4": 0, "stat5": 0, "injury": 0, "injuryduration": 0,
        "formationid": 1, "rare": int(ranked >= RARE_FROM and card_id >> 24 != LEGACY), "zrating": ranked - 3,
        "zvictory": 0, "zlegendary": 0, "legacy": legacy, "jerseynum": bio.get(i, "jersey"),
    }


def cards(db, old, teams, photos_only=False):
    """The current players' cards (the roster pack's ratings and teams): active players only,
    each dressed on his club's roster (not a free agent, not left off his team's roster)."""
    bio, ratings, on_roster, overall = db.tables["cPbu"], ratings_of(db), dressed(db), overalls_of(db)
    out, have = [], set()
    for i in range(bio.cur_rec):
        pid, team = bio.get(i, "game_id"), bio.get(i, "team")
        if not pid or not team or not has_art(team - 1, teams) or pid in have or pid not in ratings or team - 1 not in on_roster.get(pid, ()) or (photos_only and not bio.get(i, "hasportrait")):
            continue
        out.append(card(bio, i, ratings[pid], team, pid, old.get(pid, {}), 0, overall.get(pid)))
        have.add(pid)
    return out


def pack_odds(rows):
    """Distribute the original hidden grades in displayed overall order. Pack bands use the displayed rating."""
    spread = sorted((r["zrating"], r["rare"]) for r in rows)
    for r, (zrating, rare) in zip(sorted(rows, key=lambda r: (r["rating"], r["zrating"], -r["carddbid"])), spread):
        r["zrating"], r["rare"] = zrating, rare


def kept_cards(prev, orig, db, have):
    """Cards of the previous set (`prev`, {carddbid: row}) that the new one drops (a player off
    his club's roster after an update) are kept when the roster still has him under that id
    and name (the name in the game's original roster or on the previous card: a roster pack can
    give an id to someone else): a player who owns the card keeps it. The card keeps its
    previous team; position, number and ratings are the roster's (as in his games)."""
    now, first = names_of(db), names_of(orig)
    bio, ratings, overall = db.tables["cPbu"], ratings_of(db), overalls_of(db)
    row_of = {bio.get(i, "game_id"): i for i in range(bio.cur_rec)}
    out = []
    for cid, row in prev.items():
        if cid >= 1 << 24 or cid in have or cid not in ratings or cid not in row_of:
            continue
        if not now.get(cid) or now[cid][:2] not in (first.get(cid, (None, None))[:2], (row["firstname"], row["lastname"])):
            continue
        out.append(card(bio, row_of[cid], ratings[cid], int(row["teamid"]) + 1, cid, row, 0, overall.get(cid)))
    return out


def names_of(db):
    bio = db.tables["cPbu"]
    return {bio.get(i, "game_id"): (bio.get(i, "firstname"), bio.get(i, "lastname"), bio.get(i, "hasportrait"),
                                    bio.get(i, "jersey"))
            for i in range(bio.cur_rec)}


def legacy_cards(orig, db, old, teams):
    """The Legacy Pack's cards: NHL Legacy's own 2014 NHL players (its teams 1-30) with their
    overalls, ratings and teams of the game's original roster, for those the current roster still has under the same id (a
    card shows its player's name and headshot from the roster), and the legends."""
    now = names_of(db)
    bio, ratings, overall = orig.tables["cPbu"], ratings_of(orig), overalls_of(orig)
    out, have = [], set()
    for i in range(bio.cur_rec):
        pid, team = bio.get(i, "game_id"), bio.get(i, "team")
        if pid in LEGENDS and pid in ratings and now.get(pid, (None, None, 0))[1] == bio.get(i, "lastname"):
            team = LEGENDS[pid]
        elif not pid or not 1 <= team <= 30 or not has_art(team - 1, teams) or pid not in ratings or pid in have:
            continue
        if now.get(pid, (None, None, 0))[:2] != (bio.get(i, "firstname"), bio.get(i, "lastname")) or not now[pid][2]:
            continue
        if any(cid & 0xFFFFFF == pid for cid in old if cid >= 1 << 24):
            continue  # an NHL 12 legend card of his comes below
        out.append(card(bio, i, ratings[pid], team, (LEGEND if pid in LEGENDS else LEGACY) << 24 | pid, old.get(pid, {}), 1,
                        overall.get(pid)))
        have.add(pid)
    # The NHL 12 set's legend cards (ids above 2^24: a variant over the player's id) whose
    # player the roster has.
    for cid, row in old.items():
        if cid >= 1 << 24 and now.get(cid & 0xFFFFFF, (None, None))[1] == row["lastname"]:
            legend = {c: (None if row.get(c) in (None, "\\N") else (row[c] if c in TEXT else int(row[c])))
                      for c in COLUMNS if c not in ("legacy", "jerseynum")}
            pid = cid & 0xFFFFFF
            if pid in ratings and pid in overall:  # the shipped game has him: its numbers, not NHL 12's
                legend.update({f"attribute{k}": clamp(m) for k, m in enumerate(ratings[pid], 1)}, rating=overall[pid])
            out.append({**legend, "legacy": 1, "jerseynum": now[pid][3]})
    return out


def write_legacy_ratings(orig, legacy, path):
    """The ratings a Legacy card's player has in a match (online/client/hut/hut_legacy.cpp): the shipped game's, as its
    roster stores them (less 36). The game itself would take the current roster's."""
    from legacy_roster.schema import LIST_SKATER, LIST_GOALIE
    pids, lines = {r["carddbid"] & 0xFFFFFF for r in legacy}, []
    for table, slots, fields, goalie in ((orig.tables["yvSd"], SKATER_SLOTS, LIST_SKATER, 0),
                                         (orig.tables["yuHm"], GOALIE_SLOTS, LIST_GOALIE, 1)):
        for i in range(table.cur_rec):
            pid = table.get(i, "game_id")
            if pid in pids:
                values = [table.get(i, fields[n]) for n in slots]
                lines.append((pid, "{%d, %d, {%s}}," % (pid, goalie, ", ".join(map(str, values)))))
    head = "// Made by tools/content/hut_cards.py: {player id, goalie, {the shipped game's ratings less 36}}, by player id."
    pathlib.Path(path).write_text("\n".join([head] + [t for _, t in sorted(lines)] + [""]), encoding="utf-8", newline="\n")
    return len(lines)


def write_dump(rows, path):
    def cell(v):
        if v is None:
            return "\\N"
        return str(v).replace("\\", "\\\\").replace("\t", " ").replace("\n", " ")
    lines = ["-- Hockey Ultimate Team player cards (tools/content/hut_cards.py)", "",
             "CREATE TABLE public.fcc_playercards ("]
    lines += [f"    {c} {'character varying' if c in TEXT else 'integer'}{',' if k < len(COLUMNS) - 1 else ''}"
              for k, c in enumerate(COLUMNS)]
    lines += [");", "", f"COPY public.fcc_playercards ({', '.join(COLUMNS)}) FROM stdin;"]
    lines += ["\t".join(cell(r[c]) for c in COLUMNS) for r in rows]
    lines += ["\\.", ""]
    pathlib.Path(path).write_text("\n".join(lines), encoding="utf-8", newline="\n")


def filter_dump(src, dst, keep, edit=None):
    """A copy of the pg_dump `src` with only the COPY rows keep(row dict) accepts, each changed
    by edit(row dict) when given."""
    out, cols, inside, kept = [], None, False, 0
    for line in pathlib.Path(src).read_text(encoding="utf-8").splitlines():
        if line.startswith("COPY "):
            cols = line[line.index("(") + 1:line.index(")")].replace(" ", "").split(",")
            inside = True
        elif inside and line == "\\.":
            inside = False
        elif inside:
            row = dict(zip(cols, line.split("\t")))
            if not keep(row):
                continue
            if edit:
                row = edit(row)
                line = "\t".join(str(row[c]) for c in cols)
            kept += 1
        out.append(line)
    pathlib.Path(dst).write_text("\n".join(out) + "\n", encoding="utf-8", newline="\n")
    return kept


# Leagues whose teams get no jersey or logo card: the national teams, the custom teams (13: "Custom Team 00",
# ...) and the EASHL's (15).
NO_TEAM_CARDS = {NATIONAL, 13, 15}
# A jersey card of one of a team's other jerseys (its third, retro, Winter Classic, Hometown Remix, ... jerseys, any
# but the current home and away ones of fcc12_kituniforms): 6500000 + 50000 for a light (away) one + its number *
# 1000 + its team. The game takes the team, the number and home or away from the DBID
# (online/client/hut/uniforms.cpp) and the servers send the number as the card's jersey (UniformOf).
OTHER_JERSEYS, AWAY_JERSEY = 6500000, 50000


def jersey_art(game, arts, db):
    """{(team, number): light} of every team's jersey the game has the picture of:
    jersey_<style>_<art id>_<picture> (stockteamjerseys' RLVc and TccF, as the game names it)."""
    files = {p.stem for a in ARTASSETS for p in (game / a / "jerseys").glob("jersey_*_*_*.big")}
    return {(team, number): light for team, number, light, style, picture in roster_jerseys(db)
            if team in arts and f"jersey_{style}_{arts[team]}_{picture}" in files}


def roster_jerseys(db):
    """[(team, number, light, style, picture)] of stockteamjerseys."""
    j = db.tables["wgjx"]
    return [tuple(j.get(r, f) for f in ("gXCm", "xnYt", "rhgU", "RLVc", "TccF")) for r in range(j.cur_rec)]


def team_cards(game, static, arts, db, uniforms):
    """Jersey and logo cards only for teams the game has the art for (a card without it
    stops HUT's item lists waiting for the picture), and a jersey card only with the picture of the very jersey it
    is: a roster update can give a team a jersey with no picture while its old one's is still there (SHL team 65 in
    the 2026-12-19 roster: a pack with its card left the club's New Items blank for good, issue 541). A logo card is 6000000 + its team's art
    id: My Collection draws a logo card's picture from its DBID (online/client/hut/uniforms.cpp,
    sub_82FE5670), and the server maps it back to the team (UltimateTeam.LogoOf).
    NHL 12's home and away jersey cards (Static/source; not its alternative ones, 6500000-6500248, which the game
    never drew) and logo cards first, then the teams they lack (the WHL's, the new AHL clubs, the Winter
    Classic teams, ...) and every team's other jerseys (OTHER_JERSEYS)."""
    jerseys, logos = art_teams(game, arts), logo_teams(game, arts)
    clubs = {team for team, league in db_leagues(db).items() if league not in NO_TEAM_CARDS}
    kit_rows, badge_rows, no_picture = [], [], []
    art = jersey_art(game, arts, db)

    def drawn(row):
        """The jersey a home or away card is (as the servers' UniformOf: the team's, else Anaheim's numbers)."""
        team = int(row["teamid"])
        if (team, uniforms.get(team, uniforms[0])[row["isaway"] == "t"]) in art:
            return True
        no_picture.append(int(row["carddbid"]))
        return False
    kits = filter_dump(static / "source" / "nhl12_kitcards.sql", static / "fcc12_kitcards.sql",
                       lambda r: int(r["carddbid"]) < OTHER_JERSEYS and has_art(int(r["teamid"]), jerseys)
                       and drawn(r) and not kit_rows.append(int(r["carddbid"])))
    badges = filter_dump(static / "source" / "nhl12_badges.sql", static / "fcc12_badges.sql",
                         lambda r: has_art(int(r["teamid"]), logos) and not badge_rows.append(arts[int(r["teamid"])]),
                         lambda r: {**r, "carddbid": 6000000 + arts[int(r["teamid"])]})
    have_kits, have_logos = set(kit_rows), set(badge_rows)
    new_kits, new_badges = [], []
    print(f"{len(no_picture)} jersey cards left out, the game has no picture of the jersey: {no_picture}")
    for team in sorted(clubs & jerseys):
        for dbid, away, number in ((6300000 + team, "f", uniforms.get(team, (None,))[0]),
                                   (6400000 + team, "t", uniforms.get(team, (None, None))[1])):
            if dbid not in have_kits and (team, number) in art:
                new_kits.append((dbid, "f", team, away))
    for team in sorted(clubs & logos):
        if arts[team] not in have_logos:
            have_logos.add(arts[team])
            new_badges.append((6000000 + arts[team], team))
    for (team, number), light in sorted(art.items()):
        if team not in clubs or team >= 1000 or number >= 50 or number in uniforms.get(team, ()):
            continue
        dbid = OTHER_JERSEYS + (AWAY_JERSEY if light else 0) + number * 1000 + team
        new_kits.append((dbid, "t", team, "t" if light else "f"))
    append_rows(static / "fcc12_kitcards.sql", new_kits)
    append_rows(static / "fcc12_badges.sql", new_badges)
    return kits + len(new_kits), badges + len(new_badges)


def append_rows(path, rows):
    """Adds rows to a pg_dump file's (only) COPY block."""
    lines = pathlib.Path(path).read_text(encoding="utf-8").splitlines()
    end = lines.index("\\.")
    lines[end:end] = ["\t".join(map(str, row)) for row in rows]
    pathlib.Path(path).write_text("\n".join(lines) + "\n", encoding="utf-8", newline="\n")


def db_leagues(db):
    """{team: league} of every roster team (leagues() keeps My Collection's only)."""
    teams = db.tables["ttOk"]
    return {teams.get(r, "qEfv"): teams.get(r, "jjMx") for r in range(teams.cur_rec)}


def leagues(db):
    """{team: league} of the roster's teams in a league of their own (NHL 0, AHL 1, SHL 2, ...,
    the junior leagues 9-11), as My Collection lists them: the NHL 12 table put teams from 62 on
    in other leagues, so their league's search found none of their cards."""
    teams = db.tables["ttOk"]
    rows = ((teams.get(r, "qEfv"), teams.get(r, "jjMx")) for r in range(teams.cur_rec))
    return {team: league for team, league in rows if league <= 11}


def write_leagues(teams, path):
    lines = ["CREATE TABLE public.fcc12_leagues (", "    teamid integer,", "    leagueid integer", ");", "",
             "COPY public.fcc12_leagues (teamid, leagueid) FROM stdin;"]
    lines += [f"{team}\t{league}" for team, league in sorted(teams.items())]
    lines += ["\\.", ""]
    pathlib.Path(path).write_text("\n".join(lines), encoding="utf-8", newline="\n")


def kit_uniforms(db):
    """{team: (home jersey, away jersey)}: each team's default jerseys, dark for home and light
    for away, as their number among the team's jerseys (stockteamjerseys' xnYt; the game's
    uniform id is team * 100 + it), as Hockey Ultimate Team's squad names them (JEHA / JEAA)
    and as a jersey card's picture is named (its JERS): the club wears its active jersey cards'
    teams' (online/client/hut/uniforms.cpp). The NHL's are style 1; most other teams have only style 0.
    A jersey card of a team without its numbers got Anaheim's (4 and 5), which an AHL or
    European team has no picture for: My Collection froze waiting for it."""
    jerseys = db.tables["wgjx"]
    styles = {}
    for row in range(jerseys.cur_rec):
        team, style, default, light, number = (jerseys.get(row, f) for f in ("gXCm", "RLVc", "MSFy", "rhgU", "xnYt"))
        if not default:
            continue
        home, away = styles.setdefault(team, {}).get(style, (None, None))
        styles[team][style] = (home if home is not None or light else number,
                               away if away is not None or not light else number)
    out = {}
    for team, pairs in styles.items():
        home, away = pairs.get(1, pairs.get(0, (None, None)))
        if home is None and away is None:
            home, away = next(iter(pairs.values()))
        out[team] = (home if home is not None else away, away if away is not None else home)
    return out


def write_kit_uniforms(uniforms, path):
    lines = ["CREATE TABLE public.fcc12_kituniforms (", "    teamid integer,", "    home integer,",
             "    away integer", ");", "",
             "COPY public.fcc12_kituniforms (teamid, home, away) FROM stdin;"]
    lines += ["\t".join(map(str, (team, home, away))) for team, (home, away) in sorted(uniforms.items())]
    lines += ["\\.", ""]
    pathlib.Path(path).write_text("\n".join(lines), encoding="utf-8", newline="\n")


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--game", required=True, help="the game folder (holds _compiled and _mods)")
    ap.add_argument("--puckpeak", required=True, help="the Puck Peak roster updater repo (reads the database)")
    ap.add_argument("--out", default=str(DEFAULT_OUT))
    ap.add_argument("--photos-only", action="store_true", help="current players only with a headshot")
    ap.add_argument("--keep-from", help="the previous card set (default: --out as it is before this run): its "
                                        "cards of NHL Legacy's own players the new set drops are kept (kept_cards)")
    args = ap.parse_args()
    sys.path.insert(0, args.puckpeak)
    sys.path.insert(0, str(ROOT))
    from legacy_roster import tdb
    import roster_default
    game = pathlib.Path(args.game)
    roster = game / "_mods" / "db" / "nhlng.db"
    if not roster.exists():
        roster = game / "_compiled" / "db" / "nhlng.db"
    db = roster_default.parse_db(tdb, roster.read_bytes())
    arts = art_ids(db)
    old, teams = read_dump(OLD_SET), player_teams(game, db, arts)
    orig = roster_default.parse_db(tdb, (game / "_compiled" / "db" / "nhlng.db").read_bytes())
    rows = cards(db, old, teams, args.photos_only)
    prev_path = pathlib.Path(args.keep_from or args.out)
    kept = kept_cards(read_dump(prev_path), orig, db, {r["carddbid"] for r in rows}) if prev_path.exists() else []
    rows += kept
    pack_odds(rows)
    print(f"{len(kept)} cards of players still in the roster kept from {prev_path} (off a club roster now)")
    legacy = legacy_cards(orig, db, old, teams)
    rows += legacy
    pwhl_teams = {team for team, league in db_leagues(db).items() if league == PWHL_LEAGUE}
    if any(r["carddbid"] & 0xFFFFFF >= FIRST_PWHL_PLAYER for r in rows) or pwhl_teams & set(teams):  # a Legacy card: variant << 24 | player
        raise SystemExit("a PWHL player would be in HUT: only the PWHL's logo and jersey cards are")
    write_dump(rows, args.out)
    gold = sum(r["rare"] for r in rows)
    print(f"{len(rows)} player cards ({gold} gold, {len(legacy)} Legacy) from {roster} -> {args.out}")
    if pathlib.Path(args.out).resolve() == DEFAULT_OUT:
        print(f"{write_legacy_ratings(orig, legacy, LEGACY_RATINGS)} Legacy players' match ratings -> {LEGACY_RATINGS}")
    uniforms = kit_uniforms(db)
    write_kit_uniforms(uniforms, pathlib.Path(args.out).parent / "fcc12_kituniforms.sql")
    print(f"{len(uniforms)} teams' home and away uniforms for the club's jersey")
    kits, badges = team_cards(game, pathlib.Path(args.out).parent, arts, db, uniforms)
    print(f"{kits} jersey cards, {badges} logo cards (teams with art)")
    teams_leagues = {**leagues(db), **{team: PWHL_LEAGUE for team in pwhl_teams}}
    write_leagues(teams_leagues, pathlib.Path(args.out).parent / "fcc12_leagues.sql")
    print(f"{len(teams_leagues)} teams' leagues")


if __name__ == "__main__":
    main()
