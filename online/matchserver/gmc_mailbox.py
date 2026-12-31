"""Who sees, accepts and deletes a league's mail (the Rust server's gmconnected/mailbox.rs). A league has one mailbox
(the mailBoxItem records): what each member is listed, and what his delete does, is worked out here from the members."""
import json

JOIN_MAIL = "join"  # a join request in the commissioner's mailbox (gmconnected.member_route)
# Mailbox item types (the game's own names) of a trade: offered to a GM, accepted (by the CPU team or
# the GM, waiting for the next advance), and processed (the advance carries it out). The advance's
# processtick also lists waiver_request: a waiver the game posts at the end of a tick (waiver/add).
TRADE_REQUEST, TRADE_ACCEPTED, TRADE_DONE = "trade_request", "trade_gm_accept", "trade_accept"
# a GM's trade offer waiting for the other GM: only he sees it and accepts it (sees, trade_route)
GM_OFFERS = (TRADE_REQUEST, "trade_request_mobile")
TRADE_COMMISH_REJECT = "trade_commish_reject"  # the game's own type for a trade its commissioner turned down
FA_ANSWERS = ("fa_offer_accept", "fa_offer_reject")  # the advance's own mail (mailboxitem/add)
TRADE_GM_REJECT = "trade_gm_reject"
TRADE_TURNED_DOWN = ("trade_league_reject", TRADE_GM_REJECT)
WAIVER_REQUEST = "waiver_request"
# a GM's claim on a waiver (waiver/<id>/accept): the advance's waiver step moves the player to the team of the
# member in senderId (sub_83173BD0 matches it to member/list?role=gm)
WAIVER_CLAIM = "waiver_accept"
MEMBER_MAIL = "member_mail"  # League Members > Send Mail: to one member, or to the whole league (recipient -1)
# The offer sheet a GM (or, in an advance, a CPU team) signs with a restricted free agent (rfaoffer/add): one to the GM
# of the player's team, who matches it or not, and one for the advance (recipientType "commish"), whose game settles
# the offer and then deletes it (sub_83171778).
RFA_OFFER = "rfa_offer_request"
RFA_ANSWERS = ("rfa_offer_accept", "rfa_offer_matched", "rfa_offer_not_matched")
VOTE_MAIL = "getcommish"  # a GM asks to be the commissioner (gmc_voting.py): Accept is a yes, Decline deletes it
NO_MEMBER = -2  # the sender or recipient of a CPU team's mail, as the game itself writes it


def as_id(v):
    """A number a record holds as an id (1, 1.0, True), else None."""
    if isinstance(v, int) or isinstance(v, float) and v.is_integer():
        return int(v)
    return None


def active(members):
    return [x for x in members if x.get("role") != "pending"]


def meta(item):
    """The entries of a mail's metaData (a JSON list as text)."""
    try:
        parts = json.loads(item.get("metaData") or "[]")
    except (TypeError, ValueError):
        return []
    return [p for p in parts if isinstance(p, dict)] if isinstance(parts, list) else []


def is_offer(item):
    return item.get("mailBoxItemType") in GM_OFFERS


def named(members, item):
    """The members a mail names: recipientId is a member id (a persona is taken too)."""
    to = as_id(item.get("recipientId"))
    if to is None or to == -1:
        return set()
    return {x["personaid"] for x in active(members) if to in (x.get("id"), x.get("personaid"))}


def sender(members, item):
    """The persona that sent a mail: senderId is his member id (the game's own mail, and the service's
    since 2026-12-12) or his persona (older mail)."""
    from_ = item.get("senderId")
    return next((x["personaid"] for x in active(members) if x.get("id") == from_), from_)


def trade_recipients(members, item):
    """The personas a GM-to-GM trade went to: the member the game named, else the GMs of the other teams in its
    metaData (the teams giving something, the sender's aside)."""
    to = named(members, item)
    if to:
        return to
    from_ = sender(members, item)
    mine = {x.get("teamid") for x in active(members) if x.get("personaid") == from_}
    teams = {as_id(p.get("teamid")) for p in meta(item)} - mine - {None, -1}
    return {x["personaid"] for x in active(members) if x.get("teamid") in teams and x["personaid"] != from_}


def trade_teams(item):
    """The teams giving something in a trade (metaData lists each piece with the team it leaves)."""
    return {t for t in (as_id(p.get("teamid")) for p in meta(item)) if t is not None and t >= 0}


def giving(item, key="teamid"):
    """The teams a trade's pieces (teamid) or an offer sheet (offerteamid) name; None when one cannot be read as a
    number, as the game might then read another than the service checked."""
    try:
        parts = json.loads(item.get("metaData"))
    except (TypeError, ValueError):
        return None
    if not isinstance(parts, list):
        return None
    ids = [as_id(p.get(key)) if isinstance(p, dict) else None for p in parts]
    return None if None in ids else {t for t in ids if t >= 0}


def cpu_waiver(members, item):
    """A single waiver for a team with no active GM. The caller checks the player's rights against the league."""
    parts = meta(item)
    if len(parts) != 1:
        return None
    team, player = as_id(parts[0].get("teamid")), as_id(parts[0].get("playerid"))
    if team is None or team < 0 or player is None or player < 0 or any(m.get("teamid") == team for m in active(members)):
        return None
    return team, player


def asked(members, item, me):
    """The recipientId of `me`'s offer: a GM of the one other team in it, the member named if he is one. None when it is
    not his to make: he runs no team, or it takes from two others."""
    mine, teams = team_of(members, me), giving(item)
    if mine < 0 or teams is None or len(teams - {mine}) > 1:
        return None
    theirs = next(iter(teams - {mine}), None)
    to = named(members, item)
    if theirs is None or to and all(team_of(members, p) == theirs for p in to):
        to = as_id(item.get("recipientId"))
        return -1 if to is None else to
    return offer_to(members, [theirs])


def members_own(item, verb):
    """Mail a GM's game posts itself: his own to a member, his no to a trade, his answer to an offer sheet, and its copy
    of a trade he accepts. All other mail is the advance's or has a route of its own, which checks whose it is."""
    kind = item.get("mailBoxItemType")
    return kind in (MEMBER_MAIL, TRADE_GM_REJECT, *RFA_ANSWERS) or verb == "add" and kind == TRADE_ACCEPTED


def offer_to(members, teams):
    """The recipientId of an offer for the GMs of `teams`: the one there is, -1 for several (friends sharing a team:
    the trade's own teams say who), None without one."""
    ids = [x["id"] for t in teams for x in active(members) if x.get("teamid") == t]
    return None if not ids else ids[0] if len(ids) == 1 else -1


def for_advance(item):
    """The offer sheet's half for the advance."""
    return item.get("mailBoxItemType") == RFA_OFFER and item.get("recipientType") == "commish"


def team_of(members, me):
    """The team a member runs, -1 for none."""
    team = next((as_id(x.get("teamid")) for x in active(members) if x.get("personaid") == me), None)
    return -1 if team is None else team


def party(members, item, me):
    """Whether `me` is one of a trade's two sides."""
    return me == sender(members, item) or me in trade_recipients(members, item)


def sees(members, item, me, commish):
    """Whether `me` sees `item` in his mailbox: a join request is the commissioner's; a trade offer
    is only its recipient's (it showed in every GM's mailbox, and its sender could accept it for the other
    GM); an accepted or processed one, its two GMs' and the commissioner's (who may turn it down before the
    advance carries it out); one he turned down, its two GMs'; a waiver, everyone's (any GM may claim it;
    the game names member 1 for every waiver); a claim, its sender's and the commissioner's (whose game runs
    the advance); a free agent's answer, the GM of the team that made the offer (a CPU team's, the commissioner);
    a trade the league or a GM turned down, the member it names, else the other team's GM; a member's mail and an
    offer sheet, the member it names; a vote on a new commissioner, the other GMs'. Everything else is everyone's."""
    kind = item.get("mailBoxItemType")
    if kind == JOIN_MAIL:
        return commish
    if kind == VOTE_MAIL:
        return not commish and me != sender(members, item) and team_of(members, me) >= 0
    if kind in GM_OFFERS:
        return me in trade_recipients(members, item)
    if kind in (TRADE_ACCEPTED, TRADE_DONE):
        return commish or party(members, item, me)
    if kind == TRADE_COMMISH_REJECT:
        return party(members, item, me)
    if kind == WAIVER_CLAIM:
        return commish or me == sender(members, item)
    if kind in FA_ANSWERS:
        # the game names member 1 (the commissioner) for every team: the offering team's GM is in metaData
        teams = {as_id(p.get("offerteamid")) for p in meta(item)} - {None}
        gms = {x["personaid"] for x in active(members) if x.get("teamid") in teams}
        return me in gms or (not gms and commish)
    if kind == MEMBER_MAIL:
        # private when it names a member; one that names a member who left is nobody else's
        return as_id(item.get("recipientId")) in (None, -1) or me == sender(members, item) or me in named(members, item)
    if kind == RFA_OFFER or kind in RFA_ANSWERS:
        return commish if for_advance(item) else me in named(members, item)
    if kind in TRADE_TURNED_DOWN:  # the member it names, else the other team's GM (a decline names -1)
        return me in trade_recipients(members, item)
    return True


def hidden_from(db, league, me):
    return {r[0] for r in db.execute("SELECT mail FROM gmc_mail_hidden WHERE league = ? AND persona = ?", (league, me))}


def own_mail(server, db, league, records, me, commish):
    """What of the league's one mailbox is the asker's."""
    members = server.members(db, league)
    # The commissioner's game lists the waivers it carries out as it advances: one he declined counts there too.
    advance = commish and server.store.advancing(db, league)
    hidden = set() if advance else hidden_from(db, league, me)
    return [d for d in records if as_id(d.get("mailBoxItemId")) not in hidden and (advance or not for_advance(d))
            and sees(members, d, me, commish)]


def mail_delete(server, db, league, item, me, commish):
    """What a member's delete of a mail does: "refuse"; "keep" (nothing); "reject" (the commissioner turns an accepted
    trade down); "hide" (from him alone); "delete" (for good).

    A trade offer: its two GMs withdraw or decline it. An accepted trade: only the commissioner turns it down (the GMs'
    delete leaves it, so reading the notice never undoes a trade both GMs agreed to). Any other mail several members see
    is one record: it leaves the mailbox of the member who deletes it, and goes for good once nobody sees it (one GM's
    Decline took a waiver from every GM). A waiver stays for the advance, whose game deletes it itself."""
    members = server.members(db, league)
    kind = item.get("mailBoxItemType")
    if kind in GM_OFFERS:
        return "delete" if commish or party(members, item, me) else "refuse"
    if kind == TRADE_ACCEPTED:
        return "reject" if commish else "keep" if party(members, item, me) else "refuse"
    if kind == JOIN_MAIL or commish and (kind == WAIVER_CLAIM or server.store.advancing(db, league)):
        return "delete"
    if not sees(members, item, me, commish):
        return "refuse"
    mail = as_id(item.get("mailBoxItemId"))
    if mail is None or kind == WAIVER_CLAIM:
        return "delete"
    if kind == WAIVER_REQUEST:
        return "hide"
    gone = {r[0] for r in db.execute("SELECT persona FROM gmc_mail_hidden WHERE league = ? AND mail = ?", (league, mail))}
    left = any(x["personaid"] != me and x["personaid"] not in gone
               and sees(members, item, x["personaid"], x.get("role") == "commish") for x in active(members))
    return "hide" if left else "delete"


def member_gone(server, db, league, member):
    """The mail that goes with a member who leaves or is kicked: the open offers and claims he sent or got, and the
    private mail to him."""
    him = (member.get("id"), member.get("personaid"))

    def goes(d):
        kind, from_, to = d.get("mailBoxItemType"), d.get("senderId") in him, d.get("recipientId") in him
        return ((kind in GM_OFFERS or kind == WAIVER_CLAIM) and (from_ or to) or kind == VOTE_MAIL and from_ or kind == MEMBER_MAIL and to
                or kind == RFA_OFFER and (from_ or to and not for_advance(d)))
    server.delete_keys(db, league, "mailBoxItem",
                       [k for k, d in server.doc_map(db, league, "mailBoxItem").items() if goes(d)])


def players_gone(server, db, league, players):
    """The mail that goes with players the league no longer has (player/delete: they retired). The advance asks for the
    player of every waiver, claim, trade and offer sheet it carries out, and fails as a whole when he is gone."""
    server.delete_keys(db, league, "mailBoxItem",
                       [k for k, d in server.doc_map(db, league, "mailBoxItem").items()
                        if any(str(as_id(p.get("playerid"))) in players for p in meta(d))])


def is_accept_copy(held, x):
    """The accepting GM's game posts its own trade_gm_accept for a trade held as one already (the same metaData): kept,
    the advance carried the trade out twice and its sender got a trade_league_reject for one that went through."""
    return x.get("mailBoxItemType") == TRADE_ACCEPTED and any(
        d.get("mailBoxItemType") == TRADE_ACCEPTED and d.get("metaData") == x.get("metaData")
        and d.get("mailBoxItemId") != x.get("mailBoxItemId") for d in held)


def may_accept(members, item, me):
    """Whether `me` may accept this trade: an offer only by a GM it went to, for his own team, and not one his team made
    (either may have changed teams since)."""
    if not is_offer(item):
        return True
    teams, mine = giving(item), team_of(members, me)
    if teams is None or me not in trade_recipients(members, item):
        return False
    if item.get("senderId") == NO_MEMBER:
        return mine in teams
    theirs = team_of(members, sender(members, item))
    return theirs != mine and teams <= {mine, theirs}
