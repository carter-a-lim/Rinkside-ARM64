//! tools/content/ui_patch.py: the menu (Apt bytecode) patches inside fe/ion *.big archives, written
//! to <game>/_mods. The Python script is the spec: every byte pattern, the reasons for each
//! patch and the bytecode notes live in its comments; this port keeps its names.
use crate::args::{self, join, pystr};
use crate::roster_pack::KIT_CARD_PICTURES;
use std::path::Path;

type R<T> = Result<T, String>;

fn hx(s: &str) -> Vec<u8> {
    let s: String = s.chars().filter(|c| !c.is_whitespace()).collect();
    (0..s.len()).step_by(2).map(|i| u8::from_str_radix(&s[i..i + 2], 16).unwrap()).collect()
}

fn cat(parts: &[&[u8]]) -> Vec<u8> {
    parts.concat()
}

fn find(h: &[u8], n: &[u8], from: usize) -> Option<usize> {
    if n.is_empty() {
        return Some(from.min(h.len()));
    }
    if from > h.len() {
        return None;
    }
    h[from..].windows(n.len()).position(|w| w == n).map(|p| p + from)
}

/// `h.find(n, start, end)`.
fn find_in(h: &[u8], n: &[u8], start: usize, end: usize) -> Option<usize> {
    let end = end.min(h.len());
    if start > end {
        return None;
    }
    find(&h[..end], n, start)
}

fn rfind(h: &[u8], n: u8, end: usize) -> R<usize> {
    h[..end.min(h.len())].iter().rposition(|&b| b == n).ok_or_else(|| "ValueError: subsection not found".to_string())
}

fn count(h: &[u8], n: &[u8]) -> usize {
    let (mut c, mut i) = (0, 0);
    while let Some(p) = find(h, n, i) {
        c += 1;
        i = p + n.len().max(1);
    }
    c
}

fn replace(h: &[u8], old: &[u8], new: &[u8]) -> Vec<u8> {
    let (mut out, mut i) = (Vec::with_capacity(h.len()), 0);
    while let Some(p) = find(h, old, i) {
        out.extend_from_slice(&h[i..p]);
        out.extend_from_slice(new);
        i = p + old.len();
    }
    out.extend_from_slice(&h[i..]);
    out
}

fn index(h: &[u8], n: &[u8]) -> R<usize> {
    find(h, n, 0).ok_or_else(|| "ValueError: subsection not found".to_string())
}

fn be32(b: &[u8], at: usize) -> u32 {
    u32::from_be_bytes(b[at..at + 4].try_into().unwrap())
}

fn put_be32(b: &mut [u8], at: usize, v: u32) {
    b[at..at + 4].copy_from_slice(&v.to_be_bytes());
}

fn pad4(at: usize) -> usize {
    (4 - at % 4) % 4
}

const MATCHMAKING: &str = "fe/ion/online/screens/matchmaking/matchmakingscreen.big";

fn swap_pushes(prefix: &str, a: &str, b: &str, rest: &str) -> (Vec<u8>, Vec<u8>) {
    (hx(&format!("{prefix}{a}{b}{rest}")), hx(&format!("{prefix}{b}{a}{rest}")))
}

fn matchmaking_order() -> Vec<(Vec<u8>, Vec<u8>)> {
    vec![
        (hx("b901a301635a4fb901a30164b5024f"), hx("b901a301645a4fb901a30163b5024f")),
        (hx("b901a2e65a4fb901a2e7b5024f"), hx("b901a2e75a4fb901a2e6b5024f")),
        swap_pushes("b901a241a301ca", "a301cb", "a301cc", "a301cdb50442"),
        swap_pushes("b901a242a301ce", "a301cf", "a301cc", "a301d0b50442"),
        swap_pushes("b901a243a301d1", "a301cb", "a301cc", "a301cdb50442"),
        swap_pushes("b901a244a301d1", "a301cf", "a301cc", "a301d0b50442"),
        swap_pushes("b901a24da301d2", "a301d3", "a301d4", "a301d5b50442"),
        swap_pushes("b901a24ba301d6", "a301d7", "a301d4", "a301d8b50442"),
        swap_pushes("b901a24ca301d6", "a301d7", "a301d4", "a301d5b50442"),
        swap_pushes("a287b906", "b909", "b908", "b907b50442"),
        swap_pushes("", "59b901af07a28a52", "59b901af07a28b52", "59b901af07a24552b50442"),
    ]
}
const MATCHMAKING_TILES: u8 = 2;
const MATCHMAKING_ICONS: &str = "fe/ion/external/ion_online/artassets/matchmakingcarouselicons/";

const MAIN_MENU: &str = "fe/ion/game/menus/mainmenuitems.big";
const DROPPED_MENU_ITEMS: [&str; 4] = [
    "a200a244a3019a71af43a302c174b503435aae2ca302c04ea3018c5d",
    "a200a22aa20ea20fb502435aae2ca302c04ea3018c5d",
    "a200a302cfa20ea20fb502435aae2ca302444ea3018c5d",
    "a200a302b4a20e75a22e73b503435aae2ca302444ea3018c5d",
];
const ROOT_PUSH: &str = "5aae2ca3019d4ea3018c5d";

fn root_menu_items(script: &[u8]) -> R<Vec<u8>> {
    let community = hx(&format!("a200a301c1a201ae2ca302ce4eb50243{ROOT_PUSH}"));
    let hut = format!("a200a301a7a20e75a301bc59ae2ca3021a52b50343{ROOT_PUSH}");
    let featured = hx(&format!(
        "{hut}a200a244a3019a71a302c64eb50243{ROOT_PUSH}a200a301b8a201ae2ca302294eb50243{ROOT_PUSH}a200a302c7a20e75a22e74b50343{ROOT_PUSH}"
    ));
    let new_featured = hx(&format!(
        "a200a228a20ea20fb50243{ROOT_PUSH}59a2423d{ROOT_PUSH}{hut}a200a231a201ae2caf32b50243{ROOT_PUSH}"
    ));
    let lobby_and_leaderboards = hx("a200a302d1a20ea20fb50243a200a302d0a20ea20fb50243b502ae2ca3019d4ea3018c5d");
    if count(script, &community) != 1 || count(script, &featured) != 1 {
        return Err("the main menu's items were not found (unexpected game version?)".into());
    }
    let start = index(script, &community)?;
    let middle_at = start + community.len();
    let featured_at = index(script, &featured)?;
    let end = featured_at + featured.len();
    if featured_at < middle_at {
        return Err("the main menu's items are not in the expected order (unexpected game version?)".into());
    }
    let code = cat(&[&lobby_and_leaderboards, &script[middle_at..featured_at], &new_featured]);
    if code.len() > end - start {
        return Err("the main menu's Lobby does not fit".into());
    }
    Ok(cat(&[&script[..start], &code, &no_op(end - start - code.len())?, &script[end..]]))
}

const LEADERBOARD: &str = "fe/ion/online/screens/stats/leaderboardscreen.big";
fn leaderboard_inputs() -> Vec<(Vec<u8>, Vec<u8>)> {
    vec![
        (hx("b902a301454ea301494e669d"), hx("b902a301454ea301454e669d")),
        (hx("b902a301454eafaa669d"), hx("b902a301454eaf9f669d")),
        (hx("b903a3016049129d"), hx("743ea3016049129d")),
        (hx("74b901af1849129d00000022a2a9"), hx("73b901af1849129d00000022a2a9")),
    ]
}

const COMPONENTS: &str = "fe/ion/online/components/framework.big";
const LEADERBOARD_COMPONENT: &str = "fe/ion/online/components/stats/leaderboardcomponent.big";
const ROW_POPUP: &str = "b9035ab902af94a301134ea301145d";

const ROOM: &str = "fe/ion/external/ion_online/screens/online/lobby/room.big";
const ROOM_CONTROLLER_START: &str = "ae5a129d0000000000d4a25bb903af5c4726";
const ROOM_CONTROLLER_END: &str = "ae6f129d";
const ROOM_CONTROLLER_SIZE: usize = 238;
const ROOM_CONTROLLER_SIGNATURE: &str = "ae62af63af64a26552a26652";

enum It {
    B(Vec<u8>),
    If(&'static str),
    Jump(&'static str),
    Store(u32),
    Label(&'static str),
}
use It::*;

fn b(s: &str) -> It {
    B(hx(s))
}

fn room_controller() -> Vec<It> {
    let (controller, lock, visible, goto) = ("6a", "6b", "a203", "b26c");
    let show = |clip: &str, on: bool| b(&format!("b902af{clip}{visible}{}4f", if on { "73" } else { "74" }));
    vec![
        b("ae5a12"), If("none"),
        b("b901af5da25e47"), Store(4),
        b("b903af5fa26049"), If("none"),
        b("b903af5fa26149"), If("none"),
        b(&format!("b903af5f5a59{ROOM_CONTROLLER_SIGNATURE}")), Store(5),
        b("b905af67596712"), If("unlocked"),
        b("b905594e"), Store(6),
        b("b906af6812"), If("unlocked"),
        show(controller, false), show(lock, true),
        b(&format!("b9045ab902af{lock}{goto}")), Jump("format"),
        Label("unlocked"),
        show(controller, true),
        b(&format!("b9045ab902af{controller}{goto}")),
        show(lock, false),
        Label("format"),
        b("b906afaf"), Store(0),
        b("b9007649"), If("end"),
        b("b902af54a250b9004f"),
        b(&format!("b902af54{visible}734f")),
        Jump("end"),
        Label("none"),
        show(controller, false), show(lock, false),
        Label("end"),
    ]
}

fn room_format_label(script: &[u8]) -> R<Vec<u8>> {
    let start_pat = hx(ROOM_CONTROLLER_START);
    if count(script, &start_pat) != 1 {
        return Err("the room's member row controller code was not found (unexpected game version?)".into());
    }
    let start = index(script, &start_pat)?;
    let block = &script[start..(start + ROOM_CONTROLLER_SIZE).min(script.len())];
    let end = script.get(start + ROOM_CONTROLLER_SIZE..start + ROOM_CONTROLLER_SIZE + 4);
    if end != Some(&hx(ROOM_CONTROLLER_END)[..]) || count(block, &hx(ROOM_CONTROLLER_SIGNATURE)) != 1 {
        return Err("the room's member row controller code is not the expected one (unexpected game version?)".into());
    }
    let code = assemble(&room_controller(), start);
    if code.len() > ROOM_CONTROLLER_SIZE - 2 {
        return Err("the room's format label does not fit".into());
    }
    let mut out = script.to_vec();
    out.splice(start..start + ROOM_CONTROLLER_SIZE, cat(&[&code, &no_op(ROOM_CONTROLLER_SIZE - code.len())?]));
    Ok(out)
}

const ROOM_LIST: &str = "fe/ion/online/screens/rooms/roomlistscreen.big";
const ROOM_LIST_ARROW_ARG: &str = "ae01af03af04af05a301334e";
const ROOM_LIST_ARROW_CALL: &str = "5ab901af58a301345d";
const ROOM_LIST_ARROW_OFFSCREEN: &str = "b6d8f0";
const ROOM_LIST_SIZES: &str = "b901a30126b600fa4fb901a30124b600e34fb901a3013bb600c74fb901a3013ab600a04f";
const ROOM_LIST_SIZES_WIDE: &str = "b901a30126b603c04fb901a30124b600e34fb901a3013bb603984fb901a3013ab600c84f";

const ZONE_ONLINE_MAIN: &str = "fe/ion/external/ion_online/main/zoneonlinemain.big";

fn returning_first(ret: &str, body: &str) -> (Vec<u8>, Vec<u8>) {
    let old = hx(body);
    let new = cat(&[&hx(ret), &old[2..]]);
    (old, new)
}

fn player_hub_off() -> R<Vec<(Vec<u8>, Vec<u8>)>> {
    let tail = "ae01af11b901af124812129d00000002763e5959ae09af0aaf0ba20c52a20d5287000000000000031773b903494c129d000000081774b901af074912129d0000000000";
    Ok(vec![
        (hx("b901af074c12"), cat(&[&hx("743e"), &no_op(4)?])),
        (hx("a21026ae01af11b901af12481212"), cat(&[&hx("763e"), &no_op(3)?, &hx("af11b901af12481212")])),
        (hx("b901af24af25af53a254b502b901af24af29b255"), no_op(20)?),
        returning_first("743e", "ae01af11b901af124812129d0000000274"),
        returning_first("763e", &format!("{tail}18")),
        returning_first("763e", &format!("{tail}15")),
    ])
}

const FUT_MENU: &str = "fe/ion/game/menus/cards/futmenuitems.big";
// Hockey Ultimate Team's menu items to drop: Team of the Week (ui_patch.py's DROPPED_FUT_ITEMS).
// Packs up to 0.33.12 also dropped Trading, Stats and Tournaments, which are back.
const DROPPED_FUT_ITEMS: [&str; 1] = ["a201a2f5a20675b502435ab0f1"];
// The Redeem Coins screen sets _global.gRedeemCoins and HUT's menu redeems (ui_patch.py PUCK_REDEMPTION, redeem_on_menu).
const PUCK_REDEMPTION: &str = "fe/ion/game/screens/puckrewards/puckredemptionscreen.big";
const REDEEM_FLAG: &str = "gRedeemCoins";
const REDEEM_ENTER_TRACE: &str = "ae01af03af04af05af06a29d4726";
const REDEEM_ENTER_CALL: &str = "59b901b29e";
const REDEEM_ENTER_NAME: usize = 0x9D;
const REDEEM_ENTER_ITEM: usize = 163;
const FUT_DEMO_HEADER: &str = "000000000007002a";
const FUT_DEMO_HEADER_GLOBAL: &str = "000000000007012a";
const FUT_DEMO_SIZE: usize = 0xC4;
const FUT_DEMO_BODY: &str = "aec2";
const FUT_DEMO_NAME: usize = 0x16A;
const FUT_DEMO_DELETE: &str = "a3016a3b17";
const FUT_SHOW_HELP: &str = "59b901af84b28a";
const FUT_SHOW_CHECK: &str = "59b901af09b2e5";
const FUT_FLAG_ITEM: usize = 127;
const FUT_ION_SCENARIO: usize = 9;
const FUT_REWARDS_AVAILABLE: usize = 10;
const FUT_GRANT: usize = 0x14B;

fn no_op(length: usize) -> R<Vec<u8>> {
    if length < 2 {
        return Err("no 1-byte no-op".into());
    }
    let mut out = if length % 2 == 1 { vec![0xB5, 0, 0x17] } else { vec![] };
    let pairs = (length - out.len()) / 2;
    for _ in 0..pairs {
        out.extend_from_slice(&[0x59, 0x17]);
    }
    Ok(out)
}

fn drop_menu_items(mut script: Vec<u8>) -> R<(Vec<u8>, usize)> {
    let mut n = 0;
    for item in DROPPED_MENU_ITEMS {
        let item = hx(item);
        if count(&script, &item) == 1 {
            script = replace(&script, &item, &no_op(item.len())?);
            n += 1;
        }
    }
    Ok((script, n))
}

const HUT_SELECT_TEAMS: &str = "fe/ion/game/screens/playnow/01_selectteams08.big";
const HUT_HUB: &str = "fe/ion/game/screens/cards/gamehub.big";
const HUT_COLLECTION: &str = "fe/ion/game/screens/cards/cardshop/sa1_stickeralbum.big";
const CLUB_CAMPUS_MENU: &str = "fe/ion/game/screens/online/clubs/clubcampusmenu.big";
const DROPPED_CLUB_ITEMS: [&str; 2] = ["59a23b3da23cb502a23d3d5aae22af23b22a", "a202a26da226ae27b502435ab901b22a"];
const CLUB_DROP_IN_NAME: usize = 0x2F;
const CLUB_DROP_IN_SEARCH: &str = "59ae0eaf0fafe6a2e753870000000717aee8aee9b902af48afeaaeebafcaafecafedb504b907b2ee";
const CLUB_LOBBY_STRINGS: [(usize, &str, &str); 3] = [
    (0xE7, "QuickMatch", "gLoadRoomListCb"),
    (0xEA, "ONLINE_SIDESELECT", "selectedFilterId"),
    (0xEC, "MatchmakingScreenCustomization", "default"),
];

/// Python decodes these with latin1: each byte is the char of that code point.
fn const_string(c: &[u8], index: usize) -> Option<String> {
    let items = be32(c, 0x1C) as usize;
    let kind = be32(c, items + 8 * index);
    let at = be32(c, items + 8 * index + 4) as usize;
    if kind != 1 {
        return None;
    }
    let end = find(c, &[0], at)?;
    Some(c[at..end].iter().map(|&x| x as char).collect())
}

fn set_string(c: &[u8], index: usize, text: &str) -> R<Vec<u8>> {
    let (c, item) = add_string(c, text)?;
    let mut c = c;
    let items = be32(&c, 0x1C) as usize;
    if be32(&c, items + 8 * index) != 1 {
        return Err(format!("constant {index} is not a string"));
    }
    let src = c[items + 8 * item..items + 8 * item + 8].to_vec();
    c[items + 8 * index..items + 8 * index + 8].copy_from_slice(&src);
    Ok(c)
}

fn club_lobby(script: &[u8], c: &[u8]) -> R<(Vec<u8>, Vec<u8>)> {
    let search = hx(CLUB_DROP_IN_SEARCH);
    if count(script, &search) != 1
        || const_string(c, CLUB_DROP_IN_NAME).as_deref() != Some("TXT_EASHL_RANKED_QUICKMATCH")
        || CLUB_LOBBY_STRINGS.iter().any(|(i, was, _)| const_string(c, *i).as_deref() != Some(*was))
    {
        return Err("EASHL's Drop-In search was not found (unexpected game version?)".into());
    }
    let mut c = set_string(c, CLUB_DROP_IN_NAME, "OSDK_LOBBY")?;
    for (i, _, text) in CLUB_LOBBY_STRINGS {
        c = set_string(&c, i, text)?;
    }
    let id = |t: &str| CLUB_LOBBY_STRINGS.iter().find(|x| x.2 == t).unwrap().0;
    let mut code = cat(&[
        &push_const(id("selectedFilterId")), &push_const(id("default")), &hx("5a43"),
        &hx("5a"), &push_reg(2), &push_const(id("gLoadRoomListCb")), &[0x5D],
    ]);
    if code.len() > search.len() {
        return Err("the lobby call does not fit".into());
    }
    code.extend(no_op(search.len() - code.len())?);
    Ok((replace(script, &search, &code), c))
}

const SIDE_SELECT: &str = "fe/ion/game/screens/online/gamesetup/otp/nhlsideselectscreen.big";
const SIDE_SELECT_TRACE: &str = "a3026ab90347a3026b47b901af29475ab901b233";
const SIDE_SELECT_HEADSET_HEADER: &str = "a3029b8e";
const SIDE_SELECT_HEADSET_SIZE: usize = 400;
const SIDE_SELECT_HEADSET_REGS: u8 = 9;
const SIDE_SELECT_HEADSET_NAME: usize = 0x29B;

fn side_select_auto_ready() -> Vec<It> {
    let otp = "ae01af03af04af05af06";
    let local_user = "59b901af5fa27d52";
    vec![
        b("b901af2c"), If("end"),
        b("b906b5064812"), If("end"),
        b("59b906b501474812"), If("end"),
        b("b901af2d12"), If("end"),
        b("b901af52"), If("end"),
        b(&format!("59{local_user}a27e52")), Store(5),
        b("b90512"), If("end"),
        b("59b901a3010a5212"), If("end"),
        b(&format!("{otp}a301404e{local_user}2b")), Store(7),
        b("59b907a3014352"), Store(7),
        b("b9077649"), If("end"),
        b(&format!("b907{otp}a301404ea301444e49")), If("end"),
        b(&format!("{otp}a3011d4eb9052b")), Store(5),
        b("59b905a3011e52"), If("end"),
        b("59b905a301b95d"),
        Label("end"),
        b("763e"),
    ]
}

/// Apt bytecode at script offset `base` (see the Python `assemble`): branch and register
/// operands 4-byte aligned in the script.
fn assemble(items: &[It], base: usize) -> Vec<u8> {
    let layout = |labels: &mut Vec<(&'static str, usize)>| {
        let mut out = Vec::new();
        for item in items {
            match item {
                B(bytes) => out.extend_from_slice(bytes),
                Label(name) => {
                    let at = base + out.len();
                    match labels.iter_mut().find(|(n, _)| n == name) {
                        Some(l) => l.1 = at,
                        None => labels.push((name, at)),
                    }
                }
                Store(reg) => {
                    out.push(0x87);
                    out.resize(out.len() + pad4(base + out.len()), 0);
                    out.extend(reg.to_be_bytes());
                    out.push(0x17);
                }
                If(l) | Jump(l) => {
                    out.push(if matches!(item, If(_)) { 0x9D } else { 0x99 });
                    out.resize(out.len() + pad4(base + out.len()), 0);
                    let target = labels.iter().find(|(n, _)| n == l).map(|x| x.1).unwrap_or(0) as i64;
                    let rel = target - (base + out.len() + 4) as i64;
                    out.extend((rel as i32).to_be_bytes());
                }
            }
        }
        out
    };
    let mut labels = Vec::new();
    layout(&mut labels);
    layout(&mut labels)
}

/// DefineFunction2 after `header_pat` (aligned): (registers, body size, body offset).
fn function_body(script: &[u8], header_pat: &[u8]) -> R<(u8, usize, usize)> {
    let at = index(script, header_pat)? + header_pat.len();
    let header = at + pad4(at);
    let regs = script[header + 9];
    let size = be32(script, header + 16) as usize;
    let body = header + 28;
    if &script[body - 4..body] != hx("12345678").as_slice() {
        return Err("marker".into());
    }
    Ok((regs, size, body))
}

fn auto_ready_team(script: &[u8]) -> R<(Vec<u8>, usize)> {
    let trace_pat = hx(SIDE_SELECT_TRACE);
    let header_pat = hx(SIDE_SELECT_HEADSET_HEADER);
    if count(script, &trace_pat) != 1 || count(script, &header_pat) != 1 {
        return Err("the side select's timer code was not found (unexpected game version?)".into());
    }
    let bad = || "the side select's headset callback is not the expected one (unexpected game version?)".to_string();
    let (regs, size, body) = function_body(script, &header_pat).map_err(|_| bad())?;
    if (regs, size) != (SIDE_SELECT_HEADSET_REGS, SIDE_SELECT_HEADSET_SIZE) {
        return Err(bad());
    }
    let code = assemble(&side_select_auto_ready(), body);
    if code.len() > size {
        return Err("the auto-ready does not fit".into());
    }
    let mut out = script.to_vec();
    out.splice(body..body + size, cat(&[&code, &no_op(size - code.len())?]));
    let call = cat(&[&push_reg(3), &[0x5A], &push_reg(1), &push_const(SIDE_SELECT_HEADSET_NAME), &[0x52], POP]);
    let trace = index(script, &trace_pat)?;
    out.splice(trace..trace + trace_pat.len(), cat(&[&call, &no_op(trace_pat.len() - call.len())?]));
    Ok((out, 2))
}

const ONLINE_HELPERS: &str = "fe/ion/game/pods/helpers/onlinehelpers.big";
const HELPERS_CONST_SHIFT: usize = 6;

fn push_reg(n: u8) -> Vec<u8> {
    vec![0xB9, n]
}
fn push_const(i: usize) -> Vec<u8> {
    vec![0xA3, (i >> 8) as u8, (i & 0xFF) as u8]
}
fn push_byte(v: u8) -> Vec<u8> {
    vec![0xB5, v]
}
const GET_MEMBER: &[u8] = &[0x4E];
const SET_MEMBER: &[u8] = &[0x4F];
const INIT_ARRAY: &[u8] = &[0x42];
const POP: &[u8] = &[0x17];
const E_PERIOD: usize = 0x151;
const LABELS: usize = 0x14C;
const OPTIONS: usize = 0x14D;
const PERIOD_LABELS: [usize; 4] = [0x157, 0x158, 0x159, 0x15A];
const PERIOD_NAMES: [usize; 4] = [0x155, 0x154, 0x153, 0x152];
const PERIOD_MINUTES: [u8; 4] = [20, 15, 10, 5];

fn e_period_member() -> Vec<u8> {
    cat(&[&push_reg(2), &push_const(E_PERIOD), GET_MEMBER])
}

fn period_block(labels: &[usize], options: &[Vec<u8>]) -> Vec<u8> {
    let mut out = cat(&[&e_period_member(), &push_const(LABELS)]);
    for &i in labels {
        out.extend(push_const(i));
    }
    out.extend(cat(&[&push_byte(labels.len() as u8), INIT_ARRAY, SET_MEMBER, &e_period_member(), &push_const(OPTIONS)]));
    for o in options {
        out.extend_from_slice(o);
    }
    out.extend(cat(&[&push_byte(options.len() as u8), INIT_ARRAY, SET_MEMBER]));
    out
}

fn add_string(c: &[u8], text: &str) -> R<(Vec<u8>, usize)> {
    let (head, n, items) = (be32(c, 0x14), be32(c, 0x18) as usize, be32(c, 0x1C) as usize);
    let table: Vec<(u32, u32)> = (0..n).map(|i| (be32(c, items + 8 * i), be32(c, items + 8 * i + 4))).collect();
    let strings = items + 8 * n;
    if table.iter().any(|&(t, v)| t == 1 && (v as usize) < strings) {
        return Err("constant file strings are not after the items".into());
    }
    let body = &c[strings..];
    let mut end = strings + 8 + body.len();
    end += (8 - end % 8) % 8;
    let mut out = c[..0x14].to_vec();
    for v in [head, n as u32 + 1, items as u32] {
        out.extend(v.to_be_bytes());
    }
    out.extend_from_slice(&c[0x20..items]);
    for &(t, v) in &table {
        out.extend(t.to_be_bytes());
        out.extend((if t == 1 { v + 8 } else { v }).to_be_bytes());
    }
    out.extend(1u32.to_be_bytes());
    out.extend((end as u32).to_be_bytes());
    out.extend_from_slice(body);
    out.resize(end.max(out.len()), 0);
    out.extend(text.as_bytes());
    out.push(0);
    Ok((out, n))
}

fn three_minute_periods(script: &[u8], c: &[u8]) -> R<Option<(Vec<u8>, Vec<u8>)>> {
    let names: Vec<Vec<u8>> = PERIOD_NAMES.iter().map(|&n| cat(&[&e_period_member(), &push_const(n), GET_MEMBER])).collect();
    let old = period_block(&PERIOD_LABELS, &names);
    let Some(at) = find(script, &old, 0) else { return Ok(None) };
    let (c, item) = add_string(c, "3MIN")?;
    let mut labels = PERIOD_LABELS.to_vec();
    labels.push(item - HELPERS_CONST_SHIFT);
    let minutes: Vec<Vec<u8>> = PERIOD_MINUTES.iter().chain([3u8].iter()).map(|&m| push_byte(m)).collect();
    let mut new = period_block(&labels, &minutes);
    if new.len() > old.len() || (old.len() - new.len()) % 3 != 0 {
        return Err("the period options do not fit".into());
    }
    let spare = old.len() - new.len();
    for _ in 0..spare / 3 {
        new.extend(cat(&[&push_byte(0), POP]));
    }
    Ok(Some((cat(&[&script[..at], &new, &script[at + old.len()..]]), c)))
}

enum Rp {
    Lit(Vec<u8>),
    Copy(usize, usize),
}

fn refpack_header(d: &[u8]) -> R<(usize, usize)> {
    if d.len() < 5 || d[1] != 0xFB {
        return Err("not RefPack".into());
    }
    let size_len = if d[0] & 0x80 != 0 { 4 } else { 3 };
    let out_len = d[2..2 + size_len].iter().fold(0usize, |a, &x| a << 8 | x as usize);
    Ok((out_len, 2 + size_len * if d[0] & 1 != 0 { 2 } else { 1 }))
}

fn sl(d: &[u8], a: usize, b: usize) -> &[u8] {
    &d[a.min(d.len())..b.min(d.len())]
}

fn refpack_ops(d: &[u8]) -> R<Vec<Rp>> {
    let (_, mut pos) = refpack_header(d)?;
    let mut ops = Vec::new();
    while pos < d.len() {
        let b0 = d[pos] as usize;
        let (lit, cnt, off);
        if b0 < 0x80 {
            let b1 = d[pos + 1] as usize;
            (lit, cnt, off) = (b0 & 3, ((b0 >> 2) & 7) + 3, ((b0 & 0x60) << 3) + b1 + 1);
            pos += 2;
        } else if b0 < 0xC0 {
            let (b1, b2) = (d[pos + 1] as usize, d[pos + 2] as usize);
            (lit, cnt, off) = (b1 >> 6, (b0 & 0x3F) + 4, ((b1 & 0x3F) << 8) + b2 + 1);
            pos += 3;
        } else if b0 < 0xE0 {
            let (b1, b2, b3) = (d[pos + 1] as usize, d[pos + 2] as usize, d[pos + 3] as usize);
            (lit, cnt, off) = (b0 & 3, ((b0 & 0x0C) << 6) + b3 + 5, ((b0 & 0x10) << 12) + (b1 << 8) + b2 + 1);
            pos += 4;
        } else if b0 < 0xFC {
            let n = ((b0 & 0x1F) << 2) + 4;
            ops.push(Rp::Lit(sl(d, pos + 1, pos + 1 + n).to_vec()));
            pos += 1 + n;
            continue;
        } else {
            ops.push(Rp::Lit(sl(d, pos + 1, pos + 1 + (b0 & 3)).to_vec()));
            break;
        }
        if lit > 0 {
            ops.push(Rp::Lit(sl(d, pos, pos + lit).to_vec()));
        }
        pos += lit;
        ops.push(Rp::Copy(cnt, off));
    }
    Ok(ops)
}

fn refpack_build(ops: &[Rp], size: usize) -> Vec<u8> {
    let mut out = vec![0x10, 0xFB, (size >> 16) as u8, (size >> 8) as u8, size as u8];
    let mut pending: Vec<u8> = Vec::new();
    fn flush_runs(out: &mut Vec<u8>, pending: &mut Vec<u8>) {
        while pending.len() >= 4 {
            let n = 112.min(pending.len() & !3);
            out.push(0xE0 | ((n - 4) >> 2) as u8);
            out.extend(pending.drain(..n));
        }
    }
    for op in ops {
        let (cnt, off) = match op {
            Rp::Lit(l) => {
                pending.extend_from_slice(l);
                continue;
            }
            Rp::Copy(c, o) => (*c, *o),
        };
        flush_runs(&mut out, &mut pending);
        let lit = pending.len();
        let o = off - 1;
        if cnt <= 10 && off <= 1024 {
            out.extend([(((o >> 3) & 0x60) | ((cnt - 3) << 2) | lit) as u8, (o & 0xFF) as u8]);
        } else if (4..=67).contains(&cnt) && off <= 16384 {
            out.extend([(0x80 | (cnt - 4)) as u8, ((lit << 6) | (o >> 8)) as u8, (o & 0xFF) as u8]);
        } else {
            let c = cnt - 5;
            out.extend([(0xC0 | ((o >> 12) & 0x10) | ((c >> 6) & 0x0C) | lit) as u8, ((o >> 8) & 0xFF) as u8, (o & 0xFF) as u8, (c & 0xFF) as u8]);
        }
        out.append(&mut pending);
    }
    flush_runs(&mut out, &mut pending);
    out.push(0xFC | pending.len() as u8);
    out.extend(pending);
    out
}

/// (output, source): source[i] is the stream offset of output byte i when it was a
/// literal, else -1.
pub fn refpack_decode(d: &[u8]) -> R<(Vec<u8>, Vec<i64>)> {
    let (out_len, mut pos) = refpack_header(d)?;
    let (mut out, mut src) = (Vec::with_capacity(out_len), Vec::with_capacity(out_len));
    let literal = |n: usize, pos: &mut usize, out: &mut Vec<u8>, src: &mut Vec<i64>| {
        let s = sl(d, *pos, *pos + n);
        out.extend_from_slice(s);
        src.extend((*pos..*pos + s.len()).map(|x| x as i64));
        *pos += n;
    };
    while pos < d.len() {
        let b0 = d[pos] as usize;
        let (cnt, off);
        if b0 < 0x80 {
            let b1 = d[pos + 1] as usize;
            pos += 2;
            literal(b0 & 3, &mut pos, &mut out, &mut src);
            (cnt, off) = (((b0 >> 2) & 7) + 3, ((b0 & 0x60) << 3) + b1 + 1);
        } else if b0 < 0xC0 {
            let (b1, b2) = (d[pos + 1] as usize, d[pos + 2] as usize);
            pos += 3;
            literal(b1 >> 6, &mut pos, &mut out, &mut src);
            (cnt, off) = ((b0 & 0x3F) + 4, ((b1 & 0x3F) << 8) + b2 + 1);
        } else if b0 < 0xE0 {
            let (b1, b2, b3) = (d[pos + 1] as usize, d[pos + 2] as usize, d[pos + 3] as usize);
            pos += 4;
            literal(b0 & 3, &mut pos, &mut out, &mut src);
            (cnt, off) = (((b0 & 0x0C) << 6) + b3 + 5, ((b0 & 0x10) << 12) + (b1 << 8) + b2 + 1);
        } else if b0 < 0xFC {
            pos += 1;
            literal(((b0 & 0x1F) << 2) + 4, &mut pos, &mut out, &mut src);
            continue;
        } else {
            pos += 1;
            literal(b0 & 3, &mut pos, &mut out, &mut src);
            break;
        }
        let start = out.len().checked_sub(off).ok_or("RefPack copy before the start")?;
        for i in 0..cnt {
            out.push(out[start + i]);
            src.push(-1);
        }
    }
    out.truncate(out_len);
    src.truncate(out_len);
    Ok((out, src))
}

fn refpack_encode(data: &[u8]) -> Vec<u8> {
    let n = data.len();
    let mut out = vec![0x10, 0xFB, (n >> 16) as u8, (n >> 8) as u8, n as u8];
    let mut pos = 0;
    while n - pos >= 4 {
        let k = 112.min((n - pos) & !3);
        out.push(0xE0 | ((k - 4) >> 2) as u8);
        out.extend_from_slice(&data[pos..pos + k]);
        pos += k;
    }
    out.push(0xFC | (n - pos) as u8);
    out.extend_from_slice(&data[pos..]);
    out
}

/// [(name, offset, size)] of a BIGF archive.
fn big_entries(raw: &[u8]) -> R<Vec<(String, usize, usize)>> {
    if !raw.starts_with(b"BIGF") {
        return Err("not a BIGF archive".into());
    }
    let n = be32(raw, 8);
    let (mut pos, mut out) = (16, Vec::new());
    for _ in 0..n {
        let (off, size) = (be32(raw, pos) as usize, be32(raw, pos + 4) as usize);
        let end = find(raw, &[0], pos + 8).ok_or("BIGF name")?;
        out.push((String::from_utf8_lossy(&raw[pos + 8..end]).into_owned(), off, size));
        pos = end + 1;
    }
    Ok(out)
}

fn big_replace(raw: &[u8], name: &str, blob: &[u8]) -> R<Vec<u8>> {
    let entries = big_entries(raw)?;
    let mut out = raw[..entries[0].1].to_vec();
    let mut pos = 16;
    for (k, (n, off, size)) in entries.iter().enumerate() {
        let data = if n == name { blob } else { &raw[*off..off + size] };
        if k != 0 && *n != entries[0].0 {
            out.resize((out.len() / 64 + 1) * 64, 0);
        }
        let (len_out, len_data) = (out.len() as u32, data.len() as u32);
        put_be32(&mut out, pos, len_out);
        put_be32(&mut out, pos + 4, len_data);
        pos = find(&out, &[0], pos + 8).ok_or("BIGF name")? + 1;
        out.extend_from_slice(data);
    }
    let total = out.len() as u32;
    out[4..8].copy_from_slice(&total.to_le_bytes());
    Ok(out)
}

fn drop_party_tile(script: Vec<u8>) -> (Vec<u8>, usize) {
    let tiles = find(&script, &[0xA2, 0x66, 0x49, 0x12, 0x9D], 0)
        .and_then(|at| find_in(&script, &[0xB5, 0x03, 0x99, 0, 0, 0, 0, 0x02, 0xB5, 0x04, 0x87], at, at + 32));
    let Some(tiles) = tiles else { return (script, 0) };
    let mut script = script;
    script[tiles + 9] = MATCHMAKING_TILES;
    let order = matchmaking_order();
    for (old, new) in &order {
        if count(&script, old) != 1 {
            return (script, 0);
        }
        script = replace(&script, old, new);
    }
    (script, 1 + order.len())
}

fn entry_data(raw: &[u8], name: &str) -> R<Vec<u8>> {
    let (_, off, size) = big_entries(raw)?.into_iter().find(|e| e.0 == name).ok_or("StopIteration")?;
    Ok(refpack_decode(&raw[off..off + size])?.0)
}

type Patched = (Vec<u8>, usize, String);

fn patch_matchmaking(raw: &[u8]) -> R<Patched> {
    let (patched, n) = drop_party_tile(entry_data(raw, "0")?);
    if n == 0 {
        return Err("the carousel's tile count was not found (unexpected game version?)".into());
    }
    let (out, how) = replace_entry(raw, "0", &patched)?;
    Ok((out, n, how))
}

fn patch_online_helpers(raw: &[u8]) -> R<Patched> {
    let (script, c) = three_minute_periods(&entry_data(raw, "0")?, &entry_data(raw, "1")?)?
        .ok_or("the period options were not found (unexpected game version?)")?;
    let (raw, how) = replace_entry(raw, "0", &script)?;
    let (raw, how_const) = replace_entry(&raw, "1", &c)?;
    Ok((raw, 1, format!("{how}, constants {how_const}")))
}

fn patch_main_menu(raw: &[u8]) -> R<Patched> {
    let (script, n) = drop_menu_items(entry_data(raw, "0")?)?;
    if n != DROPPED_MENU_ITEMS.len() {
        return Err("the menu items to drop were not found (unexpected game version?)".into());
    }
    let script = root_menu_items(&script)?;
    let (out, how) = replace_entry(raw, "0", &script)?;
    Ok((out, n + 2, how))
}

/// Each (old, new) found once, replaced (and, with `same_len`, of the same length).
fn replace_each(mut script: Vec<u8>, pairs: &[(Vec<u8>, Vec<u8>)], same_len: bool, err: &str) -> R<Vec<u8>> {
    for (old, new) in pairs {
        if count(&script, old) != 1 || (same_len && old.len() != new.len()) {
            return Err(err.into());
        }
        script = replace(&script, old, new);
    }
    Ok(script)
}

fn drop_items(script: Vec<u8>, items: &[&str], err: &str) -> R<Vec<u8>> {
    let pairs: Vec<_> = items.iter().map(|h| hx(h)).map(|i| { let n = no_op(i.len()).unwrap(); (i, n) }).collect();
    replace_each(script, &pairs, false, err)
}

fn patch_leaderboard(raw: &[u8]) -> R<Patched> {
    let pairs = leaderboard_inputs();
    let script = replace_each(entry_data(raw, "0")?, &pairs, false, "the leaderboard's input handler was not found (unexpected game version?)")?;
    let (out, how) = replace_entry(raw, "0", &script)?;
    Ok((out, pairs.len(), how))
}

fn patch_row_popup(raw: &[u8]) -> R<Patched> {
    let script = drop_items(entry_data(raw, "0")?, &[ROW_POPUP], "the row popup was not found (unexpected game version?)")?;
    let (out, how) = replace_entry(raw, "0", &script)?;
    Ok((out, 1, how))
}

fn patch_zone_online_main(raw: &[u8]) -> R<Patched> {
    let pairs = player_hub_off()?;
    let script = replace_each(entry_data(raw, "0")?, &pairs, true, "the Player Hub module was not found (unexpected game version?)")?;
    let (out, how) = replace_entry(raw, "0", &script)?;
    Ok((out, pairs.len(), how))
}

fn patch_room_list(raw: &[u8]) -> R<Patched> {
    let script = entry_data(raw, "0")?;
    let (arg, call) = (hx(ROOM_LIST_ARROW_ARG), hx(ROOM_LIST_ARROW_CALL));
    let old = cat(&[&arg, &call]);
    if count(&script, &old) != 1 {
        return Err("the room list's carousel arrows were not found (unexpected game version?)".into());
    }
    let off = hx(ROOM_LIST_ARROW_OFFSCREEN);
    let new = cat(&[&no_op(arg.len() - off.len())?, &off, &call]);
    if count(&script, &hx(ROOM_LIST_SIZES)) != 1 {
        return Err("the room list's carousel sizes were not found (unexpected game version?)".into());
    }
    let script = replace(&replace(&script, &old, &new), &hx(ROOM_LIST_SIZES), &hx(ROOM_LIST_SIZES_WIDE));
    let (out, how) = replace_entry(raw, "0", &script)?;
    Ok((out, 2, how))
}

const CAROUSEL: &str = "fe/ion/ion/component/branded/carousel.big";
const CAROUSEL_ALPHA_HEADER: &str = "a21c8e";
const CAROUSEL_ALPHA_BODY_START: &str = "b901af1787";
const CAROUSEL_ALPHA_SIZE: usize = 200;

fn carousel_alphas() -> Vec<It> {
    let alphas = |values: [u8; 9]| {
        let mut out = hx("b901a21e");
        for &v in values.iter().rev() {
            if v == 0 { out.push(0x59) } else { out.extend([0xB5, v]) }
        }
        out.extend(hx("b509424f"));
        B(out)
    };
    let mut items = vec![b("b901af17"), Store(0)];
    for (n, label) in [(2, "one"), (3, "two"), (5, "four"), (7, "six")] {
        items.push(b(&format!("b900b5{n:02x}48")));
        items.push(If(label));
    }
    items.extend([
        alphas([0, 65, 75, 90, 100, 90, 75, 65, 0]), Jump("end"),
        Label("one"), alphas([0, 0, 0, 0, 100, 0, 0, 0, 0]), Jump("end"),
        Label("two"), alphas([0, 0, 0, 0, 100, 75, 0, 0, 0]), Jump("end"),
        Label("four"), alphas([0, 0, 0, 75, 100, 75, 0, 0, 0]), Jump("end"),
        Label("six"), alphas([0, 0, 65, 85, 100, 85, 65, 0, 0]),
        Label("end"),
    ]);
    items
}

fn two_item_carousel(script: &[u8]) -> R<Vec<u8>> {
    let header_pat = hx(CAROUSEL_ALPHA_HEADER);
    if count(script, &header_pat) != 1 {
        return Err("the carousel's _SetAlphaArraysValues was not found (unexpected game version?)".into());
    }
    let bad = || "the carousel's _SetAlphaArraysValues is not the expected one (unexpected game version?)".to_string();
    let (_, size, body) = function_body(script, &header_pat).map_err(|_| bad())?;
    if size != CAROUSEL_ALPHA_SIZE || !script[body..].starts_with(&hx(CAROUSEL_ALPHA_BODY_START)) {
        return Err(bad());
    }
    let code = assemble(&carousel_alphas(), body);
    if code.len() > size {
        return Err("the carousel's alphas do not fit".into());
    }
    let mut out = script.to_vec();
    out.splice(body..body + size, cat(&[&code, &no_op(size - code.len())?]));
    Ok(out)
}

fn patch_carousel(raw: &[u8]) -> R<Patched> {
    let (out, how) = replace_entry(raw, "0", &two_item_carousel(&entry_data(raw, "0")?)?)?;
    Ok((out, 1, how))
}

/// (script, constant file) of HUT's menu, which redeems the coins the Redeem Coins screen was left for.
fn redeem_on_menu(script: &[u8], c: &[u8]) -> R<(Vec<u8>, Vec<u8>)> {
    let bad = || "Hockey Ultimate Team's menu callback was not found (unexpected game version?)".to_string();
    let (header, check, help, delete) = (hx(FUT_DEMO_HEADER), hx(FUT_SHOW_CHECK), hx(FUT_SHOW_HELP), hx(FUT_DEMO_DELETE));
    let tail = cat(&[&check, &help]);
    let found: Vec<usize> = (0..script.len().saturating_sub(26))
        .filter(|&i| {
            script[i..].starts_with(&header)
                && be32(script, i + 12) as usize == FUT_DEMO_SIZE
                && script[i + 20..].starts_with(&hx("12345678"))
                && script[i + 24..].starts_with(&hx(FUT_DEMO_BODY))
        })
        .collect();
    let names = [
        (FUT_FLAG_ITEM, "Quit to main menu"),
        (FUT_ION_SCENARIO, "ION_Scenario"),
        (FUT_REWARDS_AVAILABLE, "IsScenarioRewardsAvailable"),
        (FUT_GRANT, "_GrantPuckRewards"),
        (FUT_DEMO_NAME, "ModifyItemsForDemo"),
    ];
    if found.len() != 1
        || count(script, &tail) != 1
        || count(script, &delete) != 1
        || names.iter().any(|(i, was)| const_string(c, *i).as_deref() != Some(*was))
    {
        return Err(bad());
    }
    let body = found[0] + 24;
    let flag = cat(&[&push_reg(1), &push_const(FUT_FLAG_ITEM)]);
    let code = assemble(
        &[
            B(help.clone()),
            B(cat(&[&flag, GET_MEMBER, &[0x12]])),
            If("end"),
            B(cat(&[&[0x59], &push_reg(1), &push_const(FUT_ION_SCENARIO), GET_MEMBER, &push_const(FUT_REWARDS_AVAILABLE), &[0x52, 0x12]])),
            If("end"),
            B(cat(&[&flag, &[0x74], SET_MEMBER])),
            B(cat(&[&[0x59], &push_const(FUT_GRANT), &[0x5B]])),
            Label("end"),
        ],
        body,
    );
    let mut out = script.to_vec();
    out.splice(found[0]..found[0] + header.len(), hx(FUT_DEMO_HEADER_GLOBAL));
    out.splice(body..body + FUT_DEMO_SIZE, cat(&[&code, &no_op(FUT_DEMO_SIZE - code.len())?]));
    let call = cat(&[&[0x59], &push_const(FUT_DEMO_NAME), &[0x5B]]);
    let at = index(script, &tail)? + check.len();
    out.splice(at..at + help.len(), cat(&[&call, &no_op(help.len() - call.len())?]));
    let out = replace(&out, &delete, &no_op(delete.len())?);
    Ok((out, set_string(c, FUT_FLAG_ITEM, REDEEM_FLAG)?))
}

fn patch_puck_redemption(raw: &[u8]) -> R<Patched> {
    let (script, c) = (entry_data(raw, "0")?, entry_data(raw, "1")?);
    let (trace, call) = (hx(REDEEM_ENTER_TRACE), hx(REDEEM_ENTER_CALL));
    let old = cat(&[&trace, &call]);
    if count(&script, &old) != 1 || const_string(&c, REDEEM_ENTER_ITEM).as_deref() != Some("OnUpdateRostersSuccess()") {
        return Err("the Redeem Coins screen's way into Hockey Ultimate Team was not found (unexpected game version?)".into());
    }
    let new = cat(&[&push_reg(1), &push_const(REDEEM_ENTER_NAME), &[0x73], SET_MEMBER]);
    let script = replace(&script, &old, &cat(&[&new, &no_op(trace.len() - new.len())?, &call]));
    let (out, how) = replace_entry(raw, "0", &script)?;
    Ok((big_replace(&out, "1", &refpack_encode(&set_string(&c, REDEEM_ENTER_ITEM, REDEEM_FLAG)?))?, 1, how))
}

fn patch_fut_menu(raw: &[u8]) -> R<Patched> {
    let script = drop_items(entry_data(raw, "0")?, &DROPPED_FUT_ITEMS, "a Hockey Ultimate Team menu item was not found (unexpected game version?)")?;
    let (script, c) = redeem_on_menu(&script, &entry_data(raw, "1")?)?;
    let (out, how) = replace_entry(raw, "0", &script)?;
    Ok((big_replace(&out, "1", &refpack_encode(&c))?, DROPPED_FUT_ITEMS.len() + 1, how))
}

fn patch_hut_select_teams(raw: &[u8]) -> R<Patched> {
    let pair = (hx("b909129d000000000015aef0"), hx("7359179d000000000015aef0"));
    let script = replace_each(entry_data(raw, "0")?, &[pair], true, "Hockey Ultimate Team's Select Jerseys code was not found (unexpected game version?)")?;
    let (out, how) = replace_entry(raw, "0", &script)?;
    Ok((out, 1, how))
}

fn patch_hut_hub(raw: &[u8]) -> R<Patched> {
    let pair = (hx("5a49129d0000000010"), hx("5a4917990000000010"));
    let script = replace_each(entry_data(raw, "0")?, &[pair], false, "Hockey Ultimate Team's hub tutorial code was not found (unexpected game version?)")?;
    let (out, how) = replace_entry(raw, "0", &script)?;
    Ok((out, 1, how))
}

/// My Collection with a PWHL tab: `ids = ION_League.GetIDs(FILTER_SHIPPED)` (no league 16) is followed by
/// `ids.push(16)` in place of the dead `r4 = undefined` (ui_patch.py HUT_PWHL_TAB).
fn patch_hut_collection(raw: &[u8]) -> R<Patched> {
    let pair = (hx("aff5a301d2528700000000000b1776870000000004175987000000000417"), hx("aff5a301d2528700000000000b17b5105ab90bb25f598700000000000417"));
    let script = replace_each(entry_data(raw, "0")?, &[pair], true, "Hockey Ultimate Team's My Collection league list was not found (unexpected game version?)")?;
    let (out, how) = replace_entry(raw, "0", &script)?;
    Ok((out, 1, how))
}

fn invites_in_ranked(script: Vec<u8>) -> R<Vec<u8>> {
    let pair = (hx("59b901af5fa291527349129d"), hx("59b901af5fa291521774129d"));
    replace_each(script, &[pair], false, "the side select's invite test was not found (unexpected game version?)")
}

const TEAMS_READY_BODY: &str = concat!(
    "ae01af03af04af05af06af07af08a239472673870000000217",
    "ae01af03af04af05af06af35ae04af11af05af25af32af335ab901af1ca236522b87000000000317",
    "ae01af03af04af05af06af35ae04af11af05af25af32af345ab901af1ca236522b87000000000417",
    "59b903a23752124c9d0000000000081759b904a2375212129d000000000009748700000000000217b9023e"
);
const TEAMS_READY_SIZE: usize = 148;
const TEAMS_READY_SLOT: usize = 0x39;
const TEAMS_READY_POOL: u32 = 60;
const GET_USER_COUNT: &str = "GetUserCount";

/// The constant pool in force at `at`: the last ConstantPool (0x88, aligned count and
/// table offset) before it with `size` entries. Its table offset.
fn pool_table(script: &[u8], at: usize, size: u32) -> R<usize> {
    let mut pool = rfind(script, 0x88, at)?;
    loop {
        let p = pool + 1 + pad4(pool + 1);
        if be32(script, p) == size {
            return Ok(be32(script, p + 4) as usize);
        }
        pool = rfind(script, 0x88, pool)?;
    }
}

fn teams_ready_without_players(script: &[u8], c: &[u8]) -> R<Vec<u8>> {
    let pat = hx(TEAMS_READY_BODY);
    if count(script, &pat) != 1 {
        return Err("the side select's _IsTeamsReady was not found (unexpected game version?)".into());
    }
    let body = index(script, &pat)?;
    let slot = pool_table(script, body, TEAMS_READY_POOL)? + 4 * TEAMS_READY_SLOT;
    let names: Vec<Option<String>> = (0..be32(c, 0x18) as usize).map(|i| const_string(c, i)).collect();
    if const_string(c, be32(script, slot) as usize).as_deref() != Some("::_IsTeamsReady")
        || !names.iter().any(|n| n.as_deref() == Some(GET_USER_COUNT))
    {
        return Err("the side select's constant pool is not the expected one (unexpected game version?)".into());
    }
    let group = |side: u8| b(&format!("ae01af03af04af05af06af35ae04af11af05af25af32af{side:02x}5ab901af1ca236522b"));
    let mut items = vec![group(0x33), Store(3), group(0x34), Store(4)];
    for (reg, ok) in [(3u8, "ok3"), (4, "ok4")] {
        items.extend([
            b(&format!("59b9{reg:02x}a23752")), If(ok),
            b(&format!("5959b9{reg:02x}a2{TEAMS_READY_SLOT:02x}5248")), If("no"),
            Label(ok),
        ]);
    }
    items.extend([b("733e"), Label("no"), b("743e")]);
    let code = assemble(&items, body);
    if code.len() > TEAMS_READY_SIZE {
        return Err("the side select's _IsTeamsReady does not fit".into());
    }
    let mut out = script.to_vec();
    out.splice(body..body + TEAMS_READY_SIZE, cat(&[&code, &no_op(TEAMS_READY_SIZE - code.len())?]));
    let idx = names.iter().position(|n| n.as_deref() == Some(GET_USER_COUNT)).unwrap();
    put_be32(&mut out, slot, idx as u32);
    Ok(out)
}

fn always_position_lock(script: Vec<u8>) -> R<Vec<u8>> {
    let pair = (hx("59b903af5ba25c527349129d"), hx("59b903af5ba25c521773129d"));
    replace_each(script, &[pair], false, "the side select's next screen test was not found (unexpected game version?)")
}

fn always_clear_left_row(script: Vec<u8>) -> R<Vec<u8>> {
    drop_items(script, &["b9035aae01af03af04af05af06a3011d4eb9062ba301b252129d000000000b"],
               "the side select's row clear test was not found (unexpected game version?)")
}

const SIDE_SELECT_FREE_ROW_HEAD: &str = "ae01af03af04af05af06a301404ea301444e87";
const SIDE_SELECT_FREE_ROW_TAIL: &str = "b9043e";
const SIDE_SELECT_FREE_ROW_SIZE: usize = 0x83;

fn first_allowed_free_row(script: &[u8]) -> R<Vec<u8>> {
    let (head, tail, mark) = (hx(SIDE_SELECT_FREE_ROW_HEAD), hx(SIDE_SELECT_FREE_ROW_TAIL), hx("a3012f"));
    let size = SIDE_SELECT_FREE_ROW_SIZE;
    let hits: Vec<usize> = (0..script.len())
        .filter(|&i| {
            script[i..].starts_with(&head)
                && sl(script, i + size - 3, i + size) == tail.as_slice()
                && count(sl(script, i, i + size), &mark) > 0
        })
        .collect();
    if hits.len() != 1 {
        return Err("the side select's GetNextFreePositionIdx was not found (unexpected game version?)".into());
    }
    let at = hits[0];
    let items = vec![
        b("ae01af03af04af05af06a301404ea301444e"), Store(4),
        b("59"), Store(2),
        Label("top"), b("b902b5064812"), If("end"),
        b("76b901af21b9054eb9024e4912"), If("next"),
        b("b9025ab9055ab901af5fa29c52a301b25212"), If("next"),
        b("b902"), Store(4), Jump("end"),
        Label("next"), b("b90250"), Store(2), Jump("top"),
        Label("end"), b("b9043e"),
    ];
    let code = assemble(&items, at);
    if code.len() > size {
        return Err("the side select's GetNextFreePositionIdx does not fit".into());
    }
    let mut out = script.to_vec();
    out.splice(at..at + size, cat(&[&code, &no_op(size - code.len())?]));
    Ok(out)
}

const SIDE_SELECT_ROW_LABEL: &str = "b904a3014b4ea2dbb901af97b9064e4fae04af1caf05af22af23af25b9034912";
const SIDE_SELECT_ROW_LABEL_SIZE: usize = 0x6A;
const SIDE_SELECT_CROSS_SLOT: usize = 0x266;
const SIDE_SELECT_POOL: u32 = 732;
const SIDE_SELECT_CROSS_WAS: &str = " / mHaveMinPracticeUsersInSession: ";

fn crossed_out_rows(script: &[u8], c: &[u8]) -> R<(Vec<u8>, Vec<u8>)> {
    let pat = hx(SIDE_SELECT_ROW_LABEL);
    if count(script, &pat) != 1 {
        return Err("the side select's row label code was not found (unexpected game version?)".into());
    }
    let at = index(script, &pat)?;
    if script[at + SIDE_SELECT_ROW_LABEL_SIZE] != 0x99 {
        return Err("the side select's row label code ends elsewhere (unexpected game version?)".into());
    }
    let table = pool_table(script, at, SIDE_SELECT_POOL)?;
    let item = be32(script, table + 4 * SIDE_SELECT_CROSS_SLOT) as usize;
    if const_string(c, item).as_deref() != Some(SIDE_SELECT_CROSS_WAS) {
        return Err("the side select's constant pool is not the expected one (unexpected game version?)".into());
    }
    // "  " + chr(0xD7): Python's str.encode() writes it as UTF-8.
    let c = set_string(c, item, "  \u{D7}")?;
    let items = vec![
        b("76b90549"), b("4c12"), If("set"), b("17"),
        b("b9065ab907a301b25212"),
        Label("set"), Store(8),
        b("b904a3014b4ea2dbb901af97b9064e"), b("b90812"), If("plain"),
        b(&format!("a3{SIDE_SELECT_CROSS_SLOT:04x}47")), Label("plain"), b("4f"),
        b("b904a3014b4ea3015f"), b("b908"), If("dim"), b("b564"), Jump("alpha"),
        Label("dim"), b("b523"), Label("alpha"), b("4f"),
    ];
    let code = assemble(&items, at);
    if code.len() > SIDE_SELECT_ROW_LABEL_SIZE {
        return Err("the side select's row label code does not fit".into());
    }
    let mut out = script.to_vec();
    out.splice(at..at + SIDE_SELECT_ROW_LABEL_SIZE, cat(&[&code, &no_op(SIDE_SELECT_ROW_LABEL_SIZE - code.len())?]));
    Ok((out, c))
}

fn patch_side_select(raw: &[u8]) -> R<Patched> {
    let (script, n) = auto_ready_team(&entry_data(raw, "0")?)?;
    let c1 = entry_data(raw, "1")?;
    let script = invites_in_ranked(script)?;
    let script = teams_ready_without_players(&script, &c1)?;
    let script = always_position_lock(script)?;
    let script = always_clear_left_row(script)?;
    let script = first_allowed_free_row(&script)?;
    let (script, c) = crossed_out_rows(&script, &c1)?;
    let (out, how) = replace_entry(raw, "0", &script)?;
    let (out, how_const) = replace_entry(&out, "1", &c)?;
    Ok((out, n + 6, format!("{how}, constants {how_const}")))
}

const CUSTOM_LIBRARY: &str = "fe/ion/game/custom/customlibrary.big";
const MIN_USERS_IS_RANKED: [u8; 2] = [0x28, 0x26];

fn no_minimum_users(mut script: Vec<u8>) -> R<Vec<u8>> {
    for slot in MIN_USERS_IS_RANKED {
        let f = |push: &str| hx(&format!("76870000000000021759b901a2{slot:02x}527349129d0000000010{push}870000000000021799000000000009598700000000000217b9023e"));
        script = replace_each(script, &[(f("5a"), f("59"))], false, "a Team Play session's GetMinUsersPerGroup was not found (unexpected game version?)")?;
    }
    Ok(script)
}

const CL_POOL: usize = 3648;
const CL_POSITIONS_AT: usize = 0x14DD8;
const CL_POSITIONS: &str = concat!(
    "990000000000008ab90459b902a21752b502b901af0aa218527349129d00000000000008733e",
    "990000000066b907af1987000000000000051776870000000006175987000000000317b903b90548129d0000003cae01af03",
    "af04af05af06af14b907b9034e2b87000000000617b908b9034eb90449129d0000000002743eb90350870000000000031799",
    "0000ffffffb9733e"
);
const CL_ALLOW_MULTIPLE: &str = "b90459b902a21752b502b901af0aa218527349";
const CL_POSITION_NAMES: [(usize, &str, &str); 2] = [
    (0x27, "::RequestLockTeam_Async!!!", "IsSelectPlayNowOnBoot"),
    (0x2F, "::RequestUnlockTeam_Async!!!", "ION_GameSetup"),
];

fn three_on_three_positions(script: &[u8], c: &[u8]) -> R<(Vec<u8>, Vec<u8>)> {
    let (at, old) = (CL_POSITIONS_AT, hx(CL_POSITIONS));
    if sl(script, at, at + old.len()) != old.as_slice()
        || CL_POSITION_NAMES.iter().any(|(i, was, _)| const_string(c, CL_POOL + i).as_deref() != Some(*was))
    {
        return Err("Team Play's IsPositionAvailableByCache was not found (unexpected game version?)".into());
    }
    let mut c = c.to_vec();
    for (i, _, text) in CL_POSITION_NAMES {
        c = set_string(&c, CL_POOL + i, text)?;
    }
    let allow = hx(CL_ALLOW_MULTIPLE);
    let items = vec![
        Label("no_pop"), b("17"), Label("no"), b("743e"), Label("done"), b("733e"), b("171717"),
        B(allow.clone()), b("12"), If("check"), b("733e"),
        Label("check"), b("b904"),
        b(&format!("59ae{:02x}a2{:02x}52", CL_POSITION_NAMES[1].0, CL_POSITION_NAMES[0].0)), b("12"), If("other"),
        b("b904b50349"), If("no_pop"),
        b("b50362"),
        Label("other"), Store(6),
        b("59"), Store(3),
        Label("top"), b("b903b907af194812"), If("done"),
        b("b908b9034e4c"), b("b90449"), If("no_pop"),
        b("b90649"), If("no"),
        b("b90350"), Store(3), Jump("top"),
    ];
    let code = assemble(&items, at);
    if sl(&code, 8, 8 + allow.len()) != allow.as_slice() {
        return Err("the AllowMultiplePositionUsers test moved".into());
    }
    if code.len() > old.len() {
        return Err("the 3 on 3 positions do not fit".into());
    }
    let mut out = script.to_vec();
    out.splice(at..at + old.len(), cat(&[&code, &no_op(old.len() - code.len())?]));
    Ok((out, c))
}

fn patch_custom_library(raw: &[u8]) -> R<Patched> {
    let c1 = entry_data(raw, "1")?;
    let script = no_minimum_users(entry_data(raw, "0")?)?;
    let script = teams_ready_without_players(&script, &c1)?;
    let (script, c) = three_on_three_positions(&script, &c1)?;
    let (out, how) = replace_entry(raw, "0", &script)?;
    let (out, how_const) = replace_entry(&out, "1", &c)?;
    Ok((out, MIN_USERS_IS_RANKED.len() + 2, format!("{how}, constants {how_const}")))
}

fn patch_club_campus_menu(raw: &[u8]) -> R<Patched> {
    let script = drop_items(entry_data(raw, "0")?, &DROPPED_CLUB_ITEMS, "an EASHL hub menu item was not found (unexpected game version?)")?;
    let (script, c) = club_lobby(&script, &entry_data(raw, "1")?)?;
    let (raw, how) = replace_entry(raw, "0", &script)?;
    let (raw, how_const) = replace_entry(&raw, "1", &c)?;
    Ok((raw, DROPPED_CLUB_ITEMS.len() + 1, format!("{how}, constants {how_const}")))
}

fn patch_room(raw: &[u8]) -> R<Patched> {
    let (out, how) = replace_entry(raw, "0", &room_format_label(&entry_data(raw, "0")?)?)?;
    Ok((out, 1, how))
}

/// (archive with entry `name` decompressing to `patched`, how it was stored): see the Python
/// `replace_entry` (in place, copies rewritten as literals, or recompressed).
fn replace_entry(raw: &[u8], name: &str, patched: &[u8]) -> R<(Vec<u8>, String)> {
    let (name, off, size) = big_entries(raw)?.into_iter().find(|e| e.0 == name).ok_or("StopIteration")?;
    let stream = &raw[off..off + size];
    let (script, source) = refpack_decode(stream)?;
    if script.len() != patched.len() {
        return Ok((big_replace(raw, &name, &refpack_encode(patched))?, "recompressed".into()));
    }
    let changed: Vec<usize> = (0..script.len()).filter(|&i| script[i] != patched[i]).collect();
    if changed.iter().all(|&i| source[i] >= 0) {
        let mut stream2 = stream.to_vec();
        for &i in &changed {
            stream2[source[i] as usize] = patched[i];
        }
        if refpack_decode(&stream2)?.0 == patched {
            let mut out = raw.to_vec();
            out[off..off + size].copy_from_slice(&stream2);
            return Ok((out, "in place".into()));
        }
    }
    let ops = refpack_ops(stream)?;
    let op_len = |op: &Rp| match op {
        Rp::Lit(l) => l.len(),
        Rp::Copy(c, _) => *c,
    };
    let mut literal = std::collections::BTreeSet::new();
    for _ in 0..100 {
        let mut rebuilt = Vec::with_capacity(ops.len());
        let mut at = 0;
        for (k, op) in ops.iter().enumerate() {
            let n = op_len(op);
            rebuilt.push(match op {
                Rp::Copy(c, o) if !literal.contains(&k) => Rp::Copy(*c, *o),
                _ => Rp::Lit(sl(patched, at, at + n).to_vec()),
            });
            at += n;
        }
        let blob = refpack_build(&rebuilt, patched.len());
        let got = refpack_decode(&blob)?.0;
        if got == patched {
            return Ok((big_replace(raw, &name, &blob)?, format!("{} copies rewritten", literal.len())));
        }
        let bad = (0..patched.len()).find(|&i| got.get(i) != Some(&patched[i])).unwrap();
        let mut at = 0;
        for (k, op) in ops.iter().enumerate() {
            let n = op_len(op);
            if at <= bad && bad < at + n {
                literal.insert(k);
                break;
            }
            at += n;
        }
    }
    Ok((big_replace(raw, &name, &refpack_encode(patched))?, "recompressed".into()))
}

type Patch = fn(&[u8]) -> R<Patched>;

const PATCHES: [(&str, Patch, &str); 18] = [
    (MATCHMAKING, patch_matchmaking, "Online Versus with Quick Match and Play a Friend only"),
    (ONLINE_HELPERS, patch_online_helpers, "online period lengths with 3 minutes"),
    (MAIN_MENU, patch_main_menu, "main menu Play, Leaderboards, Lobby, Customize, Featured: Online Versus, EASHL, HUT, GM Connected; Play > Online without Arena and Online Team Play"),
    (FUT_MENU, patch_fut_menu, "Hockey Ultimate Team without Team of the Week; redeems the coins the Redeem Coins screen was left for"),
    (PUCK_REDEMPTION, patch_puck_redemption, "the main menu's Redeem Coins redeems on entering Hockey Ultimate Team"),
    (HUT_SELECT_TEAMS, patch_hut_select_teams, "Hockey Ultimate Team's Select Jerseys with the jerseys' own names"),
    (HUT_HUB, patch_hut_hub, "Hockey Ultimate Team's hub without the Getting Started overlay"),
    (HUT_COLLECTION, patch_hut_collection, "Hockey Ultimate Team's My Collection with a PWHL tab"),
    (CLUB_CAMPUS_MENU, patch_club_campus_menu, "EASHL without Around the League and Club Info's Recent Games; Lobby for Drop-In Game"),
    (SIDE_SELECT, patch_side_select, "Team Play / EASHL side select: captains ready their team with 5 seconds left, invites in club rules lobby sessions, a team nobody is on needs no captain, unranked sessions go on to Position Lock, the row a player's cursor leaves is emptied, a player moving onto a side starts at a position he may take, 3 on 3 positions nobody may take are crossed out"),
    (CUSTOM_LIBRARY, patch_custom_library, "Team Play sessions (Drop-In, Club Rules lobby sessions) can start with nobody on a team: players against CPUs; a team nobody is on needs no captain; 3 on 3 sessions offer C, D and one wing"),
    (LEADERBOARD, patch_leaderboard, "leaderboard rows that only show the players (no popup, no Player Hub)"),
    (COMPONENTS, patch_row_popup, "spreadsheet rows that open nothing when pressed"),
    (LEADERBOARD_COMPONENT, patch_row_popup, "leaderboard rows that open nothing when pressed"),
    (CAROUSEL, patch_carousel, "Carousels of 2 items (Online Versus' Ranked Quick Match and Play a Friend) show both side by side"),
    (ROOM_LIST, patch_room_list, "EASHL > Lobby's room list without the view carousel's arrows, its picture as wide as the panel"),
    (ZONE_ONLINE_MAIN, patch_zone_online_main, "no Player Hub anywhere (R3, View Player HUB)"),
    (ROOM, patch_room, "a lobby room's members in a Team Play game show its format (3v3 / 5v5) beside the controller"),
];

fn copy_file(game: &Path, path: &str, source: &str) -> std::path::PathBuf {
    let target = join(&game.join("_mods"), path);
    args::mkdirs(target.parent().unwrap());
    let _ = std::fs::remove_file(&target);
    args::write(&target, &args::read(&join(&game.join("_compiled"), source)));
    target
}

pub fn main(argv: &[String]) {
    let a = args::parse("ui_patch", argv, &[]);
    a.only(&["--game"]);
    a.positionals(0, "");
    let game = Path::new(a.req("--game"));
    for (path, patch, what) in PATCHES {
        let raw = args::read(&join(&game.join("_compiled"), path));
        let (out, _, how) = patch(&raw).unwrap_or_else(|e| args::die(&format!("ValueError: {e}")));
        let target = join(&game.join("_mods"), path);
        args::mkdirs(target.parent().unwrap());
        // A hard link into another game folder stays as it was.
        let _ = std::fs::remove_file(&target);
        args::write(&target, &out);
        println!("{path}: {what} ({how}) -> {}", pystr(&target));
    }
    let icon = format!("{MATCHMAKING_ICONS}match_2.big");
    let source = format!("{MATCHMAKING_ICONS}match_3.big");
    let target = copy_file(game, &icon, &source);
    println!("{icon}: Online Versus' Play a Friend tile picture ({source}) -> {}", pystr(&target));
    for (path, source) in KIT_CARD_PICTURES {
        let target = copy_file(game, path, source);
        println!("{path}: Hockey Ultimate Team's jersey card picture ({source}) -> {}", pystr(&target));
    }
}
