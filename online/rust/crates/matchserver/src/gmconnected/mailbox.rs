//! Whose mail is whose. The game lists the league's one mailbox with only `mailBoxItemType` and `status`
//! filters (sub_83139248, sub_83139FB0) and never matches the recipient itself, so the service filters each list
//! and refuses a trade action from anyone the trade is not for (gmconnected.py `own_mail`, `trade_recipients`).

use super::json::{eq_s, J, R};
use super::routes::{members, JOIN_MAIL};
use super::store::Inner;
use std::collections::HashSet;

pub(crate) const TRADE_REQUEST: &str = "trade_request";
pub(crate) const TRADE_ACCEPTED: &str = "trade_gm_accept";
pub(crate) const TRADE_DONE: &str = "trade_accept";
/// The game's own type for a trade its commissioner turned down (TXT_TRADE_COMMISH_REJECT).
pub(crate) const TRADE_COMMISH_REJECT: &str = "trade_commish_reject";
pub(crate) const WAIVER_REQUEST: &str = "waiver_request";
/// A GM's claim on a waiver (`waiver/<id>/accept`): the advance's waiver step lists these with the waivers and moves
/// each claimed player to the team of the member in `senderId` (sub_83173BD0 matches it to `member/list?role=gm`).
pub(crate) const WAIVER_CLAIM: &str = "waiver_accept";
/// League Members > Send Mail: from one member to another, or to the whole league (recipient -1).
pub(crate) const MEMBER_MAIL: &str = "member_mail";
/// The offer sheet a GM (or, in an advance, a CPU team) signs with a restricted free agent (`rfaoffer/add`): one to
/// the GM of the player's team, who matches it or not, and one for the advance (`recipientType` "commish"), whose
/// game settles the offer and then deletes it (sub_83171778).
pub(crate) const RFA_OFFER: &str = "rfa_offer_request";
/// A GM asks to be the commissioner (voting.rs): the game's Accept is his yes, Decline deletes it.
pub(crate) const VOTE_MAIL: &str = "getcommish";
const RFA_ANSWERS: [&str; 3] = ["rfa_offer_accept", "rfa_offer_matched", "rfa_offer_not_matched"];
/// The sender or recipient of a CPU team's mail, as the game itself writes it.
pub(crate) const NO_MEMBER: i64 = -2;
/// The advance's own mail (mailboxitem/add from the commissioner's game).
const FA_ANSWERS: [&str; 2] = ["fa_offer_accept", "fa_offer_reject"];
const TRADE_GM_REJECT: &str = "trade_gm_reject";
const TRADE_TURNED_DOWN: [&str; 2] = ["trade_league_reject", TRADE_GM_REJECT];
/// A GM's trade offer waiting for the other GM: only he sees it and accepts it.
pub(crate) const GM_OFFERS: [&str; 2] = [TRADE_REQUEST, "trade_request_mobile"];

pub(crate) fn is_offer(item: &J) -> bool {
    GM_OFFERS.iter().any(|k| eq_s(item.g("mailBoxItemType"), k))
}

/// The members a mail names: `recipientId` is a member id (a persona is taken too).
fn named(members: &[J], item: &J) -> HashSet<i64> {
    let to = item.g("recipientId");
    if to.as_id().is_none_or(|t| t == -1) {
        return HashSet::new();
    }
    members
        .iter()
        .filter(|x| !eq_s(x.g("role"), "pending") && (super::json::eq(x.g("id"), to) || super::json::eq(x.g("personaid"), to)))
        .filter_map(|x| x.g("personaid").as_id())
        .collect()
}

/// The persona that sent a mail: `senderId` is his member id (the game's own mail, and the service's since
/// 2026-12-12) or his persona (older mail).
pub(crate) fn sender(members: &[J], item: &J) -> Option<i64> {
    let from = item.g("senderId");
    members
        .iter()
        .find(|x| !eq_s(x.g("role"), "pending") && super::json::eq(x.g("id"), from))
        .and_then(|x| x.g("personaid").as_id())
        .or_else(|| from.as_id())
}

/// The personas a GM-to-GM trade went to: the member the game named, else the GMs of the other teams in its
/// `metaData` (the teams giving something, the sender's aside).
pub(crate) fn trade_recipients(members: &[J], item: &J) -> R<HashSet<i64>> {
    let to = named(members, item);
    if !to.is_empty() {
        return Ok(to);
    }
    let from = sender(members, item);
    let active: Vec<&J> = members.iter().filter(|x| !eq_s(x.g("role"), "pending")).collect();
    let mine: HashSet<i64> = active.iter().filter(|x| x.g("personaid").as_id() == from).filter_map(|x| x.g("teamid").as_id()).collect();
    let parts = meta(item);
    let teams: HashSet<i64> = parts
        .as_arr()
        .map(|a| a.iter().filter_map(|p| p.g("teamid").as_id()).filter(|t| *t != -1 && !mine.contains(t)).collect())
        .unwrap_or_default();
    Ok(active
        .iter()
        .filter(|x| x.g("teamid").as_id().is_some_and(|t| teams.contains(&t)) && x.g("personaid").as_id() != from)
        .filter_map(|x| x.g("personaid").as_id())
        .collect())
}

/// The teams giving something in a trade (`metaData` lists each piece with the team it leaves).
pub(crate) fn trade_teams(item: &J) -> HashSet<i64> {
    let parts = meta(item);
    parts.as_arr().map(|a| a.iter().filter_map(|p| p.g("teamid").as_id()).filter(|t| *t >= 0).collect()).unwrap_or_default()
}

/// The teams a trade's pieces (`teamid`) or an offer sheet (`offerteamid`) name; None when one cannot be read as a
/// number, as the game might then read another than the service checked.
pub(crate) fn giving(item: &J, key: &str) -> Option<HashSet<i64>> {
    let all: Option<HashSet<i64>> = meta(item).as_arr()?.iter().map(|p| p.g(key).as_id()).collect();
    all.map(|t| t.into_iter().filter(|t| *t >= 0).collect())
}

pub(crate) fn offered_players(item: &J) -> Vec<i64> {
    meta(item).as_arr().into_iter().flatten().filter_map(|p| p.g("playerid").as_id()).collect()
}

/// A single waiver for a team with no active GM. The caller checks the player's rights against the league.
pub(crate) fn cpu_waiver(members: &[J], item: &J) -> Option<(i64, i64)> {
    let parts = meta(item);
    let [part] = parts.as_arr()?.as_slice() else { return None };
    let team = part.g("teamid").as_id()?;
    let player = part.g("playerid").as_id()?;
    (team >= 0 && player >= 0 && gms_of(members, team).is_empty()).then_some((team, player))
}

/// The `recipientId` of `me`'s offer: a GM of the one other team in it, the member named if he is one. None when it is
/// not his to make: he runs no team, or it takes from two others.
pub(crate) fn asked(members: &[J], item: &J, me: i64) -> R<Option<i64>> {
    let mine = team_of(members, me);
    let Some(others) = giving(item, "teamid").filter(|_| mine >= 0) else { return Ok(None) };
    let others: Vec<i64> = others.into_iter().filter(|t| *t != mine).collect();
    let to = named(members, item);
    let theirs = others.first().copied();
    if others.len() > 1 {
        return Ok(None);
    }
    if theirs.is_none() || !to.is_empty() && to.iter().all(|p| Some(team_of(members, *p)) == theirs) {
        return Ok(Some(item.g("recipientId").as_id().unwrap_or(-1)));
    }
    Ok(offer_to(members, theirs))
}

/// Mail a GM's game posts itself: his own to a member, his no to a trade, his answer to an offer sheet, and its copy of
/// a trade he accepts. All other mail is the advance's or has a route of its own, which checks whose it is.
pub(crate) fn members_own(item: &J, verb: &str) -> bool {
    let kind = item.g("mailBoxItemType");
    [MEMBER_MAIL, TRADE_GM_REJECT].iter().chain(&RFA_ANSWERS).any(|k| eq_s(kind, k)) || verb == "add" && eq_s(kind, TRADE_ACCEPTED)
}

/// The member ids of a team's GMs.
pub(crate) fn gms_of(members: &[J], team: i64) -> Vec<i64> {
    members.iter().filter(|x| !eq_s(x.g("role"), "pending") && x.g("teamid").as_id() == Some(team))
        .filter_map(|x| x.g("id").as_id()).collect()
}

/// An offer for the GMs of `teams`: to the one there is, else (friends sharing a team) by the trade's own teams.
pub(crate) fn offer_to(members: &[J], teams: impl IntoIterator<Item = i64>) -> Option<i64> {
    let ids: Vec<i64> = teams.into_iter().flat_map(|t| gms_of(members, t)).collect();
    match ids.len() {
        0 => None,
        1 => Some(ids[0]),
        _ => Some(-1),
    }
}

/// The offer sheet's half for the advance.
pub(crate) fn for_advance(item: &J) -> bool {
    eq_s(item.g("mailBoxItemType"), RFA_OFFER) && eq_s(item.g("recipientType"), "commish")
}

/// The team a member runs, -1 for none.
pub(crate) fn team_of(members: &[J], me: i64) -> i64 {
    members.iter().find(|x| x.g("personaid").as_id() == Some(me) && !eq_s(x.g("role"), "pending"))
        .and_then(|x| x.g("teamid").as_id()).unwrap_or(-1)
}

fn meta(item: &J) -> J {
    item.g("metaData").as_str().and_then(|s| Inner::parse(s).ok()).unwrap_or(J::Null)
}

/// The GMs of the teams that made a free agent the offers a mail answers (`offerteamid`); none for a CPU team.
fn offer_gms(members: &[J], item: &J) -> HashSet<i64> {
    let teams: HashSet<i64> = meta(item).as_arr().map(|a| a.iter().filter_map(|p| p.g("offerteamid").as_id()).collect()).unwrap_or_default();
    members
        .iter()
        .filter(|x| !eq_s(x.g("role"), "pending") && x.g("teamid").as_id().is_some_and(|t| teams.contains(&t)))
        .filter_map(|x| x.g("personaid").as_id())
        .collect()
}

/// The trade's two sides: its sender and its recipients.
fn parties(members: &[J], item: &J, me: i64) -> R<bool> {
    Ok(sender(members, item) == Some(me) || trade_recipients(members, item)?.contains(&me))
}

/// Whether `me` sees `item` in his mailbox: a join request is the commissioner's; a trade offer only its
/// recipients' (it showed in every GM's mailbox, and its sender accepted it for the other GM); an accepted or
/// processed trade its two GMs' and the commissioner's (who may turn it down before the advance carries it out);
/// one the commissioner turned down, its two GMs'; a waiver every member's (any GM may claim it; the game names
/// member 1 for every waiver); a claim its sender's and the commissioner's (whose game runs the advance); a free agent's
/// answer the GM of the team that made the offer (the game names member 1, the commissioner, for every team), a CPU
/// team's the commissioner; a trade the league or a GM turned down the member it names, else the other team's GM.
/// A vote on a new commissioner, the other GMs'. Everything else is everyone's.
pub(crate) fn sees(members: &[J], item: &J, me: i64, commish: bool) -> R<bool> {
    let kind = item.g("mailBoxItemType");
    Ok(if eq_s(kind, JOIN_MAIL) {
        commish
    } else if eq_s(kind, VOTE_MAIL) {
        !commish && sender(members, item) != Some(me) && team_of(members, me) >= 0
    } else if is_offer(item) {
        trade_recipients(members, item)?.contains(&me)
    } else if eq_s(kind, TRADE_ACCEPTED) || eq_s(kind, TRADE_DONE) {
        commish || parties(members, item, me)?
    } else if eq_s(kind, TRADE_COMMISH_REJECT) {
        parties(members, item, me)?
    } else if eq_s(kind, WAIVER_CLAIM) {
        commish || sender(members, item) == Some(me)
    } else if FA_ANSWERS.iter().any(|k| eq_s(kind, k)) {
        let gms = offer_gms(members, item);
        gms.contains(&me) || (gms.is_empty() && commish)
    } else if eq_s(kind, MEMBER_MAIL) {
        // private when it names a member; one that names a member who left is nobody else's
        item.g("recipientId").as_id().is_none_or(|t| t == -1) || sender(members, item) == Some(me)
            || named(members, item).contains(&me)
    } else if eq_s(kind, RFA_OFFER) || RFA_ANSWERS.iter().any(|k| eq_s(kind, k)) {
        if for_advance(item) { commish } else { named(members, item).contains(&me) }
    } else if TRADE_TURNED_DOWN.iter().any(|k| eq_s(kind, k)) {
        trade_recipients(members, item)?.contains(&me)
    } else {
        true
    })
}

pub(crate) fn own_mail(db: &Inner, league: i64, records: Vec<std::sync::Arc<J>>, me: i64, commish: bool) -> R<Vec<std::sync::Arc<J>>> {
    let members = members(db, league)?;
    // The commissioner's game lists the waivers it carries out as it advances: one he declined counts there too.
    let advance = commish && db.advancing(league)?;
    let hidden = if advance { HashSet::new() } else { hidden_from(db, league, me)? };
    let mut out = Vec::with_capacity(records.len());
    for d in records {
        if d.g("mailBoxItemId").as_id().is_some_and(|id| hidden.contains(&id)) || for_advance(&d) && !advance {
            continue;
        }
        if sees(&members, &d, me, commish)? {
            out.push(d);
        }
    }
    Ok(out)
}

/// What a `mailboxitem/<id>/delete` of a trade does. An offer: its two GMs withdraw or decline it. An accepted
/// trade: only the commissioner turns it down (the GMs' delete leaves it, so reading the notice never undoes a
/// trade both GMs agreed to).
pub(crate) enum TradeDelete {
    Refuse,
    Keep,
    Delete,
    CommishReject,
}

pub(crate) fn trade_delete(db: &Inner, league: i64, item: &J, me: i64, commish: bool) -> R<Option<TradeDelete>> {
    let members = members(db, league)?;
    let kind = item.g("mailBoxItemType");
    Ok(Some(if is_offer(item) {
        if commish || parties(&members, item, me)? { TradeDelete::Delete } else { TradeDelete::Refuse }
    } else if eq_s(kind, TRADE_ACCEPTED) {
        if commish {
            TradeDelete::CommishReject
        } else if parties(&members, item, me)? {
            TradeDelete::Keep
        } else {
            TradeDelete::Refuse
        }
    } else {
        return Ok(None);
    }))
}

fn hidden_from(db: &Inner, league: i64, me: i64) -> R<HashSet<i64>> {
    let mut st = db.conn.prepare_cached("SELECT mail FROM gmc_mail_hidden WHERE league = ? AND persona = ?")?;
    let out = st.query_map([league, me], |r| r.get(0))?.collect::<Result<_, _>>()?;
    Ok(out)
}

/// What a delete of any other mail does. A mail several members see is one record: it leaves the mailbox of the
/// member who deletes it, and goes for good once nobody sees it (one GM's Decline took a waiver from every GM).
/// A waiver stays for the advance, whose game deletes it itself.
pub(crate) enum MailDelete {
    Refuse,
    Hide,
    Delete,
}

pub(crate) fn mail_delete(db: &Inner, league: i64, item: &J, me: i64, commish: bool) -> R<MailDelete> {
    let kind = item.g("mailBoxItemType");
    if commish && db.advancing(league)? || eq_s(kind, JOIN_MAIL) || eq_s(kind, WAIVER_CLAIM) && commish {
        return Ok(MailDelete::Delete);
    }
    let members = members(db, league)?;
    if !sees(&members, item, me, commish)? {
        return Ok(MailDelete::Refuse);
    }
    let Some(id) = item.g("mailBoxItemId").as_id() else { return Ok(MailDelete::Delete) };
    if eq_s(kind, WAIVER_REQUEST) {
        return Ok(MailDelete::Hide);
    }
    if eq_s(kind, WAIVER_CLAIM) {
        return Ok(MailDelete::Delete);
    }
    for x in members.iter().filter(|x| !eq_s(x.g("role"), "pending")) {
        let Some(who) = x.g("personaid").as_id().filter(|w| *w != me) else { continue };
        if sees(&members, item, who, eq_s(x.g("role"), "commish"))?
            && !db.exists("SELECT 1 FROM gmc_mail_hidden WHERE league = ? AND mail = ? AND persona = ?", [league, id, who])?
        {
            return Ok(MailDelete::Hide);
        }
    }
    Ok(MailDelete::Delete)
}

/// The mail that goes with a member who leaves or is kicked: the open offers and claims he sent or got, and the
/// private mail to him.
pub(crate) fn member_gone(db: &mut Inner, league: i64, member: &J) -> R<()> {
    let is_him = |v: &J| super::json::eq(v, member.g("id")) || super::json::eq(v, member.g("personaid"));
    let gone: Vec<String> = db.doc_map(league, "mailBoxItem")?.iter()
        .filter(|(_, d)| {
            let kind = d.g("mailBoxItemType");
            let (from, to) = (is_him(d.g("senderId")), is_him(d.g("recipientId")));
            (is_offer(d) || eq_s(kind, WAIVER_CLAIM)) && (from || to) || eq_s(kind, VOTE_MAIL) && from || eq_s(kind, MEMBER_MAIL) && to
                || eq_s(kind, RFA_OFFER) && (from || to && !for_advance(d))
        })
        .map(|(k, _)| k.to_string())
        .collect();
    db.delete_keys(league, "mailBoxItem", &gone)
}

/// The mail that goes with players the league no longer has (`player/delete`: they retired). The advance asks for the
/// player of every waiver, claim, trade and offer sheet it carries out, and fails as a whole when he is gone.
pub(crate) fn players_gone(db: &mut Inner, league: i64, players: &[String]) -> R<()> {
    let gone: Vec<String> = db.doc_map(league, "mailBoxItem")?.iter()
        .filter(|(_, d)| offered_players(d).iter().any(|p| players.contains(&p.to_string())))
        .map(|(k, _)| k.to_string())
        .collect();
    db.delete_keys(league, "mailBoxItem", &gone)
}

/// The accepting GM's game posts its own `trade_gm_accept` for a trade the service already holds as one (same
/// metaData). Kept, the advance carried the trade out twice: the second failed and its sender got a
/// trade_league_reject for a trade that went through.
pub(crate) fn is_accept_copy(held: &[std::sync::Arc<J>], x: &J) -> bool {
    eq_s(x.g("mailBoxItemType"), TRADE_ACCEPTED)
        && held.iter().any(|d| {
            eq_s(d.g("mailBoxItemType"), TRADE_ACCEPTED) && super::json::eq(d.g("metaData"), x.g("metaData"))
                && !super::json::eq(d.g("mailBoxItemId"), x.g("mailBoxItemId"))
        })
}

/// Whether `me` may accept this trade: an offer only by a GM it went to, for his own team, and not one his team made
/// (either may have changed teams since).
pub(crate) fn may_accept(db: &Inner, league: i64, item: &J, me: i64) -> R<bool> {
    if !is_offer(item) {
        return Ok(true);
    }
    let members = members(db, league)?;
    if !trade_recipients(&members, item)?.contains(&me) {
        return Ok(false);
    }
    let mine = team_of(&members, me);
    let Some(others) = giving(item, "teamid") else { return Ok(false) };
    if super::json::eq_i(item.g("senderId"), NO_MEMBER) {
        return Ok(others.contains(&mine));
    }
    let theirs = sender(&members, item).map_or(-1, |p| team_of(&members, p));
    Ok(theirs != mine && others.iter().all(|t| *t == mine || *t == theirs))
}
