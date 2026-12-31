"""Register expansion leagues in the PWHL-capable RinkSide Apt menus."""

import hashlib
import struct
from pathlib import Path

# Each range is one existing PWHL case, up to the next instruction. Copy
# it before the original, changing IDs, labels and team arrays together.
# Guard these byte offsets against any different screen revision.
SCREENS = {
    "menus/mainmenuitems.big": (
        "52ceb576fb27a053e63cc3463aaf3cc4ddd0703bae8fbc4a58b322d106e6f1b5",
        [(0x1FC67, 0x1FC8A), (0x20A14, 0x20A24)],
    ),
    "screens/dynasty/dm29_teammanagement.big": (
        "c6eaa6f0b68b21aec7d2710d81ede9085c48ffbe7d21af074556fca1310dc710",
        [(0x9A9D, 0x9AEC)],
    ),
    "screens/rosters/20_editlinesnew.big": (
        "71548eb2e4908125276731c7d2b5ca6991934487419eff6d2c9975f93ba0a8ea",
        [(0xB1BC, 0xB1DE), (0xC054, 0xC098)],
    ),
    "screens/rosters/19_teamrosters.big": (
        "22ebb4168d83ea1af8e48322c43365ef9bc431a5234ceba198f4231efb3c4818",
        [(0x7CD5, 0x7CE2), (0x7D21, 0x7D4C), (0x7E74, 0x7EB0)],
    ),
    "screens/rosters/21_jerseynumbers.big": (
        "a0ecd5315fec2d86e22d56744055504605c6b91a320bdfcfcf56382e77a07c18",
        [(0x540A, 0x541A), (0x5471, 0x5498), (0x55A4, 0x55EC)],
    ),
    "screens/createplayer/cp4_editplayer.big": (
        "826056681037cb6d404c03a6a03b3eb3401406bba84ee8ca2a66835fdcee0e35",
        [(0x31FC, 0x3240), (0x3BC5, 0x3C06), (0x3C78, 0x3C9C)],
    ),
    # Sprite 5 supplies both Versus TeamStrategy and the OTP / EASHL
    # GetLeaguesForSelector code. Keep the ranked display screen intact.
    "custom/customlibrary.big": (
        "7b608d94c0389b2f1928cb84dd394043c1111ddfcb72c7665ac424a8aef9d357",
        [
            (0x25C51, 0x25C92),
            (0x25CE5, 0x25D26),
            (0x25D7F, 0x25DA0),
            (0x25EAB, 0x25EE8),
            (0x25FDC, 0x25FF1),
            (0x261B8, 0x261ED),
        ],
    ),
}


def make_case(data, instructions, lo, hi, league):
    import menu, feapt

    teams = [club["team"] for club in league["teams"]]
    number = league["id"]
    code = menu.Code(lo, data)
    ops = [i for i in instructions if lo <= i.off < hi]
    if not ops or ops[0].off != lo or ops[-1].end != hi:
        raise ValueError(f"Wrong Apt instruction boundaries at {lo:x}")
    skip = 0
    fallthrough = []
    for idx, i in enumerate(ops):
        if idx < skip:
            continue
        if i.name == "PushShort" and i.args == (487,):
            values = ops[idx : idx + 13]
            if values[-1].args != (12,) or ops[idx + 13].name != "InitArray":
                raise ValueError("Unexpected team array")
            for team in reversed(teams):
                code.emit(menu.num(team))
            code.emit(menu.num(len(teams)))
            # Keep the following Apt instructions at their original alignment.
            extra = 3 * (len(teams) - 12)
            while extra % 4:
                padding = b"\xb5\x00\x17" if extra % 2 else b"\x59\x17"
                code.emit(padding)
                extra += len(padding)
            skip = idx + 13
        elif i.name == "PushShort" and i.args[0] in (16, 1016, 478):
            code.emit(
                menu.num({16: number, 1016: 1000 + number, 478: teams[0]}[i.args[0]])
            )
        elif i.name == "PushString" and i.args == ("PWHL",):
            code.string(league["name"])
        elif i.name in feapt.BRANCHES:
            if i.target == hi:
                fallthrough.append(code.jump(data[i.off]))
            elif i.target > hi:
                code.jump(data[i.off], i.target)
            else:
                raise ValueError(f"Unexpected branch at {i.off:x}")
        else:
            code.emit(data[i.off : i.end])
    for edge in fallthrough:
        code.here(edge)
    code.finish()
    return code


def patch(path, ranges, leagues, library):
    import feapt, febg, menu

    movie, strings = feapt.load_movie(str(path))
    frame = movie.apt.chars[0].frames[0]
    item = next(
        i for i in frame if (i.type == 8 and i.sprite == 5 if library else i.type == 1)
    )
    data = bytearray(movie.apt.data)
    start = item.code

    def parse(at):
        parser = feapt.Code(data, strings)
        parser.trace = []
        end = parser.parse(at)[-1].end
        return sorted(parser.trace, key=lambda i: i.off), end

    ins, end = parse(start)
    data.extend(bytes(menu.align(len(data))))
    # Each failed comparison falls through to the next league, then PWHL.
    cases = {}
    for lo, hi in ranges:
        combined = menu.Code(lo, data)
        for league in leagues:
            case = make_case(data, ins, lo, hi, league)
            base = len(combined.data)
            combined.refs.extend((base + off, dest) for off, dest in case.refs)
            combined.emit(case.data)
        cases[lo] = combined

    def relocated(addr):
        return addr + sum(len(case.data) for site, case in cases.items() if site < addr)

    body = data[start:end]
    for i in ins:
        if i.name in feapt.BRANCHES:
            struct.pack_into(
                ">i", body, i.end - 4 - start, relocated(i.target) - relocated(i.end)
            )
        if i.name in ("DefineFunction2", "DefineFunction"):
            at = ((i.off + 4) & ~3) + (16 if i.name == "DefineFunction2" else 12)
            size = feapt.u32(data, at)
            struct.pack_into(
                ">I", body, at - start, relocated(i.end) - relocated(i.end - size)
            )
    for site, case in sorted(cases.items(), reverse=True):
        for offset, target in case.refs:
            struct.pack_into(
                ">i",
                case.data,
                offset - 4,
                relocated(target) - relocated(site) - offset,
            )
        body[site - start : site - start] = case.data
    entry = len(data)
    struct.pack_into(">I", data, item.off + (8 if library else 4), entry)
    data.extend(body)
    data.extend(bytes(menu.align(len(data))))
    updated, new_end = parse(entry)
    targets = {i.off for i in updated} | {i.end for i in updated}
    if new_end != entry + len(body) or any(
        i.target not in targets for i in updated if i.name in feapt.BRANCHES
    ):
        raise ValueError(f"Invalid relocated Apt code in {path}")
    movie.big.put("0", febg.pack_like(bytes(data), movie.raw["0"][1]))
    return febg.build_bigf(movie.big)


def build(game, output, leagues):
    import uniforms

    for name, (digest, ranges) in SCREENS.items():
        rel = Path("fe/ion/game") / name
        path = game / "_mods" / rel
        if hashlib.sha256(path.read_bytes()).hexdigest() != digest:
            raise ValueError(f"Unrecognized screen {name}")
        uniforms.write(
            output / rel, patch(path, ranges, leagues, name.startswith("custom/"))
        )


def league_label(game, output, leagues):
    # The main menu resolves the league mnemonic as a localization key.
    import names
    from locdb import LocDb

    path = output / "fe/loc/nhl_eng_us.db"
    loc = LocDb(
        path.read_bytes(),
        names.load_meta(game / "_compiled/fe/loc/nhl_eng_us-meta.xml"),
    )
    for league in leagues:
        loc.put(league["name"], league["name"])
    loc.db.fix()
    if loc.db.verify():
        raise ValueError("Invalid English team labels")
    path.write_bytes(loc.db.d)


def roster_ages(game, output, snapshot, ages):
    """Display age on the roster date in the expansion Player Info popup only.

    ION exposes a season age, not a birth date. Keep the original age on
    the Apt stack unless both IDs match this save in a non-career screen.
    """
    import menu, uniforms

    rel = Path("fe/ion/game/screens/playerinfo/23_playerinfopopup.big")
    path = game / "_compiled" / rel
    if (game / "_mods" / rel).exists() or hashlib.sha256(
        path.read_bytes()
    ).hexdigest() != (
        "5d7c304291473c92c00c2470776357e30b4439b0e11826052911035708e651ca"
    ):
        raise ValueError("Unrecognized Player Info popup")

    def display(data, instructions):
        site = 0x398A  # getPlayerInfoObject, just after m_playerData.AGE
        code = menu.Code(site, data)
        # STATE == _global.Notification.eState.STATE_NONE
        code.emit(bytes.fromhex("ae80 b901 af06 af09 af0d 49 12"))
        done = [code.jump(0x9D)]
        for team, players in sorted(ages.items()):
            code.emit(b"\xae\x5b" + menu.num(team) + b"\x49\x12")
            skip_team = code.jump(0x9D)
            for player, born in sorted(players.items()):
                age = (
                    snapshot.year
                    - born.year
                    - ((snapshot.month, snapshot.day) < (born.month, born.day))
                )
                if not 0 < age < 100:
                    raise ValueError(f"Invalid age for expansion player {player}")
                code.emit(b"\xae\x5e" + menu.num(player) + b"\x49\x12")
                skip_player = code.jump(0x9D)
                code.emit(b"\x17" + menu.num(age))
                done.append(code.jump(0x99))
                code.here(skip_player)
            code.here(skip_team)
        for branch in done:
            code.here(branch)
        return {site: code}

    uniforms.write(output / rel, menu.modify(path, display))
