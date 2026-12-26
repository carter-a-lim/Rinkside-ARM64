//! ClubsComponent (11): EA SPORTS Hockey League's clubs (C# `ClubsComponent.cs` on `Clubs.cs`; the
//! database part is db/clubs.rs). Every command C# answers, with its checks and errors; news,
//! records, awards, rivals, bans and the ticker stay empty, as in C#.

use std::collections::{BTreeMap, HashMap, HashSet};
use std::sync::{Arc, Mutex, OnceLock};
use std::time::Duration;

use blaze_proto::tdf::{ObjectId, ObjectType};
use blaze_proto::types::*;
use blaze_proto::{Message, Struct};

use crate::db::clubs::{ClubError, ClubMessageRow, ClubRow, Member, Messages, DOMAIN, MAX_GMS, MAX_MEMBERS};
use crate::db::Db;
use crate::log::{log_info, log_warn};
use crate::net::dispatch::{Answer, Fail, ERR_AUTHENTICATION_REQUIRED, ERR_SYSTEM};
use crate::net::Conn;
use crate::state::{Player, Server, NOTIFY_EXTENDED_DATA_UPDATE, USER_SESSIONS};

pub const CLUBS: u16 = 11;
const NOTIFY_FIND_CLUBS_ASYNC: u16 = 0;
const NOTIFY_GET_MEMBERS_ASYNC: u16 = 2;
/// NHL 16's "Send A Join Request" (not in the SDK's list).
pub const JOIN_OR_PETITION_CLUB: u16 = 3310;

// Blaze3RpcError values (BlazeSDK Blaze3RpcError.cs).
const CLUBS_ERR_INVALID_ARGUMENT: u32 = 65667083;
const CLUBS_ERR_MAX_CLUBS: u32 = 65732619;
const CLUBS_ERR_CLUB_NAME_IN_USE: u32 = 65798155;
const CLUBS_ERR_NO_PRIVILEGE: u32 = 65994763;
const CLUBS_ERR_INVALID_CLUB_ID: u32 = 66125835;
const CLUBS_ERR_INVALID_CLUBNAME_SIZE: u32 = 66256907;
const CLUBS_ERR_INVALID_CLUBNAME_EMPTY: u32 = 78708747;
const CLUBS_ERR_USER_NOT_MEMBER: u32 = 85262347;
const CLUBS_ERR_CANNOT_KICK_OWNER: u32 = 85393419;
const CLUBS_ERR_ALREADY_GM: u32 = 85458955;
const CLUBS_ERR_CLUB_FULL: u32 = 85917707;
const CLUBS_ERR_TOO_MANY_GMS: u32 = 85983243;
const CLUBS_ERR_INVITATION_ALREADY_SENT: u32 = 86048779;
const CLUBS_ERR_DEMOTE_MEMBER: u32 = 88473611;
const CLUBS_ERR_DEMOTE_OWNER: u32 = 88539147;
const CLUBS_ERR_TRANSFER_OWNERSHIP_TO_OWNER: u32 = 89194507;
const CLUBS_ERR_ALREADY_MEMBER: u32 = 91815947;
const CLUBS_ERR_PETITION_DISABLED: u32 = 91881483;
const CLUBS_ERR_PETITION_ALREADY_SENT: u32 = 91947019;
const CLUBS_ERR_JOIN_DISABLED: u32 = 92012555;
const CLUBS_ERR_WRONG_PASSWORD: u32 = 124583947;

const OWNER: MembershipStatus = MembershipStatus::CLUBS_OWNER;
const GM: MembershipStatus = MembershipStatus::CLUBS_GM;
const MEMBER: MembershipStatus = MembershipStatus::CLUBS_MEMBER;
const PETITION: MessageType = MessageType::CLUBS_PETITION;
const INVITATION: MessageType = MessageType::CLUBS_INVITATION;

/// Who is in which club, for the players online (Clubs.OnlineClub).
#[derive(Default)]
struct OnlineClubs {
    of: HashMap<i64, u32>,
    /// The other way round: a club list counts each club's online members, which through every player took
    /// two thirds of the server's CPU with 4,000 online. Some may have left since (Server::count_online).
    members: HashMap<u32, HashSet<i64>>,
}

impl OnlineClubs {
    /// 0: none.
    fn set(&mut self, player: i64, club: u32) {
        let old = if club == 0 { self.of.remove(&player) } else { self.of.insert(player, club) };
        if let Some(old) = old {
            if let Some(m) = self.members.get_mut(&old) {
                m.remove(&player);
                if m.is_empty() {
                    self.members.remove(&old);
                }
            }
        }
        if club != 0 {
            self.members.entry(club).or_default().insert(player);
        }
    }
}

fn online_club() -> &'static Mutex<OnlineClubs> {
    static M: OnceLock<Mutex<OnlineClubs>> = OnceLock::new();
    M.get_or_init(Default::default)
}

fn sys(e: impl std::fmt::Display) -> Fail {
    log_warn!("ClubsComponent", "{e}");
    Fail::Code(ERR_SYSTEM)
}

fn club_err(e: ClubError) -> Fail {
    sys(e)
}

fn code(c: u32) -> Fail {
    Fail::Code(c)
}

fn db(srv: &Server) -> Result<&Arc<Db>, Fail> {
    srv.db.as_ref().ok_or(Fail::Code(ERR_SYSTEM))
}

fn me(srv: &Server, conn: &Conn) -> Result<Arc<Player>, Fail> {
    srv.player_of(conn).ok_or(Fail::Code(ERR_AUTHENTICATION_REQUIRED))
}

/// The player's membership in this club, at least `at` rank.
async fn membership(db: &Db, me: &Player, club: u32, at: MembershipStatus) -> Result<Member, Fail> {
    let m = db.member_of(me.id()).await.map_err(sys)?;
    match m {
        Some(m) if m.club_id == club => {
            if m.status.0 < at.0 {
                return Err(code(CLUBS_ERR_NO_PRIVILEGE));
            }
            Ok(m)
        }
        _ => Err(code(CLUBS_ERR_USER_NOT_MEMBER)),
    }
}

fn online_members(srv: &Server, club: u32) -> u32 {
    let map = online_club().lock().unwrap();
    map.members.get(&club).map_or(0, |m| srv.count_online(m)) as u32
}

fn to_club(srv: &Server, r: ClubRow) -> Club {
    let online = online_members(srv, r.id);
    Club {
        club_domain_id: DOMAIN,
        club_id: r.id,
        name: Some(r.name),
        club_settings: r.settings,
        tag_list: Some(r.tags),
        club_info: ClubInfo {
            creation_time: r.created,
            last_game_time: r.last_game_time,
            last_active_time: r.last_game_time.max(r.created),
            last_game_result: Some(r.last_result),
            last_oppo: r.last_oppo,
            last_oppo_name: Some(r.last_oppo_name),
            member_count: r.members,
            gm_count: r.gms,
            award_count: 0,
            rival_count: 0,
            member_online_status_counts: Some(vec![
                (MemberOnlineStatus::CLUBS_MEMBER_OFFLINE, r.members.saturating_sub(online) as u16),
                (MemberOnlineStatus::CLUBS_MEMBER_ONLINE_INTERACTIVE, online as u16),
            ]),
        },
    }
}

fn metadata(m: &Member) -> Vec<(String, String)> {
    serde_json::from_str::<BTreeMap<String, String>>(&m.metadata).map(|x| x.into_iter().collect()).unwrap_or_default()
}

fn to_member(srv: &Server, m: &Member) -> ClubMember {
    ClubMember {
        blaze_id: m.user_id,
        persona: Some(m.name.clone()),
        membership_status: m.status,
        membership_since_time: m.since,
        meta_data: Some(metadata(m)),
        online_status: if srv.player_by_id(m.user_id).is_some() {
            MemberOnlineStatus::CLUBS_MEMBER_ONLINE_INTERACTIVE
        } else {
            MemberOnlineStatus::CLUBS_MEMBER_OFFLINE
        },
    }
}

fn to_message(m: ClubMessageRow) -> ClubMessage {
    ClubMessage {
        club_id: m.club_id,
        club_name: Some(m.club_name),
        message_id: m.id,
        message_type: m.kind,
        sender_id: m.sender_id,
        sender_persona: Some(m.sender_name),
        receiver_id: m.receiver_id,
        receiver_persona: Some(m.receiver_name),
        time_sent: m.time,
    }
}

/// The club a signed-in player is in (its session's), or None.
pub fn club_of(_srv: &Server, player: i64) -> Option<u32> {
    online_club().lock().unwrap().of.get(&player).copied()
}

/// A player's session tells everyone which club the player is in (0: none).
pub fn set_session_club(srv: &Server, p: &Player, club: u32) {
    {
        online_club().lock().unwrap().set(p.id(), club);
    }
    let data = {
        let mut ext = p.ext.lock().unwrap();
        let mut list: Vec<ObjectId> = ext.blaze_object_id_list.take().unwrap_or_default().into_iter().filter(|o| o.ty.component != CLUBS).collect();
        if club != 0 {
            list.push(ObjectId { ty: ObjectType { component: CLUBS, ty: 1 }, id: club as i64 });
        }
        ext.blaze_object_id_list = Some(list);
        ext.clone()
    };
    let update = UserSessionExtendedDataUpdate { extended_data: data, user_id: p.user.account_id };
    for other in srv.players() {
        other.conn.notify(USER_SESSIONS, NOTIFY_EXTENDED_DATA_UPDATE, &update, false);
    }
}

/// At sign-in: the player's club, if any, into the session; a new name onto their club rows.
pub async fn player_logged_in(srv: &Arc<Server>, p: &Arc<Player>) {
    let Some(db) = srv.db.clone() else { return };
    match db.member_of(p.id()).await {
        Ok(Some(m)) => set_session_club(srv, p, m.club_id),
        Ok(None) => {}
        Err(e) => log_warn!("ClubsComponent", "Clubs: {}'s club: {e}", p.name),
    }
    let (id, name) = (p.id(), p.name.clone());
    tokio::spawn(async move {
        if let Err(e) = db.club_renamed(id, &name).await {
            log_warn!("Clubs", "Clubs: couldn't update {name}'s name: {e}");
        }
    });
}

async fn session_club_changed(srv: &Server, user: i64, club: u32) {
    if let Some(p) = srv.player_by_id(user) {
        set_session_club(srv, &p, club);
    }
}

/// A club's password goes to its own members only: anyone else read it from a listing and joined with it.
async fn without_passwords(srv: &Server, db: &Db, me: &Player, clubs: Vec<ClubRow>) -> Result<Vec<Club>, Fail> {
    let mine = db.member_of(me.id()).await.map_err(sys)?.map(|m| m.club_id);
    Ok(clubs.into_iter().map(|r| {
        let own = Some(r.id) == mine;
        let mut c = to_club(srv, r);
        if !own {
            c.club_settings.password = Some(String::new());
        }
        c
    }).collect())
}

pub fn get_clubs_component_settings() -> Answer {
    Ok(ClubsComponentSettings {
        club_division_size: 100,
        max_events: 50,
        max_rivals_per_club: 0,
        purge_hour: 4,
        season_rollover_time: 0,
        season_start_time: 0,
        award_settings: Some(vec![]),
        record_settings: Some(vec![]),
        domain_list: Some(vec![ClubDomain {
            club_domain_id: DOMAIN,
            domain_name: Some("NHL".into()),
            allow_member_to_retrieve_password: true,
            max_g_ms_per_club: MAX_GMS as u16,
            max_inactive_days_per_club: 0,
            max_invitations_per_user_or_club: 50,
            max_members_per_club: MAX_MEMBERS as u32,
            max_memberships_per_user: 1,
            max_news_items_per_club: 50,
            track_membership_in_ued: true,
        }]),
    }.to_struct())
}

pub async fn get_clubs_component_info(srv: &Server) -> Answer {
    let (clubs, members) = match &srv.db {
        Some(db) => db.club_counts().await.map_err(sys)?,
        None => (0, 0),
    };
    Ok(GetClubsComponentInfoResponse {
        clubs_component_info: ClubsComponentInfo {
            clubs_count: clubs,
            members_count: members,
            clubs_by_domain: Some(vec![(DOMAIN, clubs)]),
            members_by_domain: Some(vec![(DOMAIN, members)]),
        },
    }.to_struct())
}

pub async fn create_club(srv: &Server, conn: &Conn, req: &Struct) -> Answer {
    let req = CreateClubRequest::from_struct(req)?;
    let db = db(srv)?;
    let me = me(srv, conn)?;
    let name = req.name.as_deref().unwrap_or("").trim().to_string();
    if name.is_empty() {
        return Err(code(CLUBS_ERR_INVALID_CLUBNAME_EMPTY));
    }
    if name.chars().count() > 30 {
        return Err(code(CLUBS_ERR_INVALID_CLUBNAME_SIZE));
    }
    if db.member_of(me.id()).await.map_err(sys)?.is_some() {
        return Err(code(CLUBS_ERR_MAX_CLUBS));
    }
    if db.name_taken(&name, 0).await.map_err(sys)? {
        return Err(code(CLUBS_ERR_CLUB_NAME_IN_USE));
    }
    let id = db.create_club(&name, &req.club_settings, req.tag_list.as_deref().unwrap_or(&[]), me.id(), &me.name).await.map_err(sys)?;
    log_info!("Clubs", "Clubs: {} made club {id} \"{name}\"", me.name);
    set_session_club(srv, &me, id);
    Ok(CreateClubResponse { club_id: id }.to_struct())
}

pub async fn get_clubs(srv: &Server, conn: &Conn, req: &Struct) -> Answer {
    let req = GetClubsRequest::from_struct(req)?;
    let me = me(srv, conn)?;
    let Some(db) = &srv.db else { return Ok(GetClubsResponse { club_list: Some(vec![]), total_count: 0 }.to_struct()) };
    let rows = db.clubs(req.club_id_list.as_deref().unwrap_or(&[])).await.map_err(club_err)?;
    let clubs = without_passwords(srv, db, &me, rows).await?;
    Ok(GetClubsResponse { total_count: clubs.len() as u32, club_list: Some(clubs) }.to_struct())
}

/// Clubs.Find: the database's rows, the filters on the settings, then the page.
async fn find(srv: &Server, me: &Player, f: &FindClubsRequest) -> Result<(Vec<Club>, u32), Fail> {
    let Some(db) = &srv.db else { return Ok((vec![], 0)) };
    let rows = db.find_clubs(f).await.map_err(club_err)?;
    let rows: Vec<ClubRow> = rows.into_iter().filter(|c| {
        let s = &c.settings;
        if !f.any_team_id && f.team_id != 0 && s.team_id != f.team_id {
            return false;
        }
        if f.region != 0 && s.region != 0 && s.region != f.region {
            return false;
        }
        let (fl, sl) = (f.language.as_deref().unwrap_or(""), s.language.as_deref().unwrap_or(""));
        if !fl.is_empty() && !sl.is_empty() && sl != fl {
            return false;
        }
        if f.min_member_count > 0 && c.members < f.min_member_count {
            return false;
        }
        if f.max_member_count > 0 && c.members > f.max_member_count {
            return false;
        }
        if f.password_option == PasswordOption::CLUB_PASSWORD_NOT_PROTECTED && s.has_password {
            return false;
        }
        if f.password_option == PasswordOption::CLUB_PASSWORD_PROTECTED && !s.has_password {
            return false;
        }
        if let Some(wanted) = f.tag_list.as_ref().filter(|l| !l.is_empty()) {
            let tags: HashSet<String> = c.tags.iter().map(|t| t.to_lowercase()).collect();
            let mut w = wanted.iter().map(|t| t.to_lowercase());
            let ok = if f.tag_search_operation == TagSearchOperation::CLUB_TAG_SEARCH_MATCH_ALL { w.all(|t| tags.contains(&t)) } else { w.any(|t| tags.contains(&t)) };
            if !ok {
                return false;
            }
        }
        true
    }).collect();
    let total = rows.len() as u32;
    let count = if f.max_result_count == 0 { 50 } else { f.max_result_count.min(100) as usize };
    let page: Vec<ClubRow> = rows.into_iter().skip(f.offset as usize).take(count).collect();
    Ok((without_passwords(srv, db, me, page).await?, total))
}

pub async fn find_clubs(srv: &Server, conn: &Conn, req: &Struct) -> Answer {
    let req = FindClubsRequest::from_struct(req)?;
    let me = me(srv, conn)?;
    let (clubs, total) = find(srv, &me, &req).await?;
    Ok(FindClubsResponse { club_list: Some(clubs), total_count: total }.to_struct())
}

pub async fn find_clubs2(srv: &Server, conn: &Conn, req: &Struct) -> Answer {
    let req = FindClubs2Request::from_struct(req)?;
    find_clubs(srv, conn, &req.params.to_struct()).await
}

/// The async finds: the count first, then each club as a notification (50 ms later, as C#).
pub async fn find_clubs_async(srv: &Server, conn: &Arc<Conn>, req: &Struct, seq: u32) -> Answer {
    let req = FindClubsRequest::from_struct(req)?;
    let me = me(srv, conn)?;
    let (clubs, total) = find(srv, &me, &req).await?;
    let count = clubs.len() as u32;
    let conn = conn.clone();
    tokio::spawn(async move {
        tokio::time::sleep(Duration::from_millis(50)).await;
        for club in clubs {
            conn.notify(CLUBS, NOTIFY_FIND_CLUBS_ASYNC, &FindClubsAsyncResult { club, sequence_id: seq }, false);
        }
    });
    Ok(FindClubsAsyncResponse { count, total_count: total, sequence_id: seq }.to_struct())
}

pub async fn find_clubs2_async(srv: &Server, conn: &Arc<Conn>, req: &Struct, seq: u32) -> Answer {
    let req = FindClubs2Request::from_struct(req)?;
    find_clubs_async(srv, conn, &req.params.to_struct(), seq).await
}

async fn members_list(srv: &Server, req: &GetMembersRequest) -> Result<Vec<ClubMember>, Fail> {
    let Some(db) = &srv.db else { return Ok(vec![]) };
    let pattern = req.persona_name_pattern.as_deref().unwrap_or("").trim_matches(|c| c == '*' || c == '%').to_lowercase();
    let members = db.members(req.club_id).await.map_err(sys)?;
    let count = if req.max_result_count == 0 { MAX_MEMBERS } else { req.max_result_count as usize };
    Ok(members.iter()
        .filter(|m| match req.member_type {
            MemberTypeFilter::GM_MEMBERS => m.status.0 > MEMBER.0,
            MemberTypeFilter::NON_GM_MEMBERS => m.status == MEMBER,
            _ => true,
        })
        .filter(|m| req.persona_name_pattern.as_deref().is_none_or(str::is_empty) || m.name.to_lowercase().contains(&pattern))
        .skip(req.offset as usize).take(count).map(|m| to_member(srv, m)).collect())
}

pub async fn get_members(srv: &Server, conn: &Conn, req: &Struct) -> Answer {
    let req = GetMembersRequest::from_struct(req)?;
    me(srv, conn)?;
    let members = members_list(srv, &req).await?;
    Ok(GetMembersResponse { total_count: members.len() as u32, club_member_list: Some(members) }.to_struct())
}

pub async fn get_members_async(srv: &Server, conn: &Arc<Conn>, req: &Struct, seq: u32) -> Answer {
    let req = GetMembersRequest::from_struct(req)?;
    me(srv, conn)?;
    let members = members_list(srv, &req).await?;
    let count = members.len() as u32;
    let conn = conn.clone();
    tokio::spawn(async move {
        tokio::time::sleep(Duration::from_millis(50)).await;
        for club_member in members {
            conn.notify(CLUBS, NOTIFY_GET_MEMBERS_ASYNC, &GetMembersAsyncResult { club_member, sequence_id: seq }, false);
        }
    });
    Ok(GetMembersAsyncResponse { count, total_count: count, sequence_id: seq }.to_struct())
}

pub async fn get_club_membership_for_users(srv: &Server, conn: &Conn, req: &Struct) -> Answer {
    let req = GetClubMembershipForUsersRequest::from_struct(req)?;
    me(srv, conn)?;
    let mut map = BTreeMap::new();
    if let (Some(db), Some(ids)) = (&srv.db, req.blaze_id_list.as_ref().filter(|l| !l.is_empty())) {
        let members = db.members_of(ids).await.map_err(sys)?;
        let mut club_ids: Vec<u32> = members.iter().map(|m| m.club_id).collect();
        club_ids.dedup();
        let names: HashMap<u32, String> = db.clubs(&club_ids).await.map_err(club_err)?.into_iter().map(|c| (c.id, c.name)).collect();
        for m in members {
            map.insert(m.user_id, ClubMemberships {
                club_membership_list: Some(vec![ClubMembership {
                    club_domain_id: DOMAIN,
                    club_id: m.club_id,
                    club_member: to_member(srv, &m),
                    club_name: Some(names.get(&m.club_id).cloned().unwrap_or_default()),
                }]),
            });
        }
    }
    Ok(GetClubMembershipForUsersResponse { membership_map: Some(map.into_iter().collect()) }.to_struct())
}

pub async fn update_club_settings(srv: &Server, conn: &Conn, req: &Struct) -> Answer {
    let req = UpdateClubSettingsRequest::from_struct(req)?;
    let db = db(srv)?;
    membership(db, &*me(srv, conn)?, req.club_id, GM).await?;
    db.update_club_settings(req.club_id, &req.club_settings, req.tag_list.as_deref()).await.map_err(sys)?;
    Ok(Struct::new())
}

async fn club_or_invalid(db: &Db, id: u32) -> Result<ClubRow, Fail> {
    db.club(id).await.map_err(club_err)?.ok_or(code(CLUBS_ERR_INVALID_CLUB_ID))
}

pub async fn change_club_strings(srv: &Server, conn: &Conn, req: &Struct) -> Answer {
    let req = ChangeClubStringsRequest::from_struct(req)?;
    let db = db(srv)?;
    membership(db, &*me(srv, conn)?, req.club_id, GM).await?;
    let club = club_or_invalid(db, req.club_id).await?;
    let name = req.name.as_deref().unwrap_or("").trim();
    if !name.is_empty() && name != club.name {
        if name.chars().count() > 30 {
            return Err(code(CLUBS_ERR_INVALID_CLUBNAME_SIZE));
        }
        if db.name_taken(name, req.club_id).await.map_err(sys)? {
            return Err(code(CLUBS_ERR_CLUB_NAME_IN_USE));
        }
        db.rename_club(req.club_id, name).await.map_err(sys)?;
    }
    let mut settings = club.settings;
    if req.description.is_some() {
        settings.description = req.description;
    }
    if req.non_unique_name.as_deref().is_some_and(|n| !n.is_empty()) {
        settings.non_unique_name = req.non_unique_name;
    }
    db.update_club_settings(req.club_id, &settings, None).await.map_err(sys)?;
    Ok(Struct::new())
}

pub async fn set_metadata(srv: &Server, conn: &Conn, req: &Struct, second: bool) -> Answer {
    let req = SetMetadataRequest::from_struct(req)?;
    let db = db(srv)?;
    membership(db, &*me(srv, conn)?, req.club_id, GM).await?;
    let mut settings = club_or_invalid(db, req.club_id).await?.settings;
    if second {
        settings.meta_data2 = req.meta_data;
        settings.meta_data_type2 = req.meta_data_type;
    } else {
        settings.meta_data = req.meta_data;
        settings.meta_data_type = req.meta_data_type;
    }
    db.update_club_settings(req.club_id, &settings, None).await.map_err(sys)?;
    Ok(Struct::new())
}

pub async fn update_member_metadata(srv: &Server, conn: &Conn, req: &Struct) -> Answer {
    let req = UpdateMemberMetadataRequest::from_struct(req)?;
    let db = db(srv)?;
    let me = me(srv, conn)?;
    membership(db, &me, req.club_id, MEMBER).await?;
    db.set_member_metadata(me.id(), req.meta_data.as_deref().unwrap_or(&[])).await.map_err(sys)?;
    Ok(Struct::new())
}

// ---- joining ----

async fn check_room(db: &Db, club: u32) -> Result<(), Fail> {
    if db.members(club).await.map_err(sys)?.len() >= MAX_MEMBERS {
        return Err(code(CLUBS_ERR_CLUB_FULL));
    }
    Ok(())
}

fn check_password(s: &ClubSettings, password: Option<&str>) -> Result<(), Fail> {
    let p = s.password.as_deref().unwrap_or("");
    if s.has_password && !p.is_empty() && p != password.unwrap_or("") {
        return Err(code(CLUBS_ERR_WRONG_PASSWORD));
    }
    Ok(())
}

/// Not in a club yet (else ALREADY_MEMBER of this one, MAX_CLUBS of another).
async fn not_member(db: &Db, user: i64, club: u32) -> Result<(), Fail> {
    match db.member_of(user).await.map_err(sys)? {
        Some(m) => Err(code(if m.club_id == club { CLUBS_ERR_ALREADY_MEMBER } else { CLUBS_ERR_MAX_CLUBS })),
        None => Ok(()),
    }
}

async fn join(srv: &Server, me: &Player, club_id: u32, password: Option<&str>) -> Result<(), Fail> {
    let db = db(srv)?;
    let club = club_or_invalid(db, club_id).await?;
    not_member(db, me.id(), club_id).await?;
    if club.settings.join_acceptance == RequestorAcceptance::CLUB_ACCEPT_NONE {
        return Err(code(CLUBS_ERR_JOIN_DISABLED));
    }
    check_password(&club.settings, password)?;
    check_room(db, club_id).await?;
    db.add_member(club_id, me.id(), &me.name).await.map_err(sys)?;
    log_info!("Clubs", "Clubs: {} joined club {club_id}", me.name);
    set_session_club(srv, me, club_id);
    Ok(())
}

pub async fn join_club(srv: &Server, conn: &Conn, req: &Struct) -> Answer {
    let req = JoinClubRequest::from_struct(req)?;
    db(srv)?;
    let me = me(srv, conn)?;
    join(srv, &me, req.club_id, req.password.as_deref()).await?;
    Ok(Struct::new())
}

async fn petition(srv: &Server, me: &Player, club_id: u32, password: Option<&str>) -> Result<(), Fail> {
    let db = db(srv)?;
    let club = club_or_invalid(db, club_id).await?;
    not_member(db, me.id(), club_id).await?;
    if club.settings.petition_acceptance == RequestorAcceptance::CLUB_ACCEPT_NONE {
        return Err(code(CLUBS_ERR_PETITION_DISABLED));
    }
    if !db.club_messages(Messages::Sent(PETITION, club_id, me.id())).await.map_err(sys)?.is_empty() {
        return Err(code(CLUBS_ERR_PETITION_ALREADY_SENT));
    }
    check_password(&club.settings, password)?;
    db.send_club_message(PETITION, club_id, me.id(), &me.name, 0, &club.name).await.map_err(sys)?;
    Ok(())
}

pub async fn send_petition(srv: &Server, conn: &Conn, req: &Struct) -> Answer {
    let req = SendPetitionRequest::from_struct(req)?;
    db(srv)?;
    let me = me(srv, conn)?;
    petition(srv, &me, req.club_id, req.password.as_deref()).await?;
    Ok(Struct::new())
}

/// Joins when the club lets anyone join, else leaves a petition for its GMs. The request carries
/// no password: a password club answers CLUBS_ERR_WRONG_PASSWORD.
pub async fn join_or_petition_club(srv: &Server, conn: &Conn, req: &Struct) -> Answer {
    let req = JoinOrPetitionClubRequest::from_struct(req)?;
    let db = db(srv)?;
    let club = club_or_invalid(db, req.club_id).await?;
    let me = me(srv, conn)?;
    let result = if club.settings.join_acceptance == RequestorAcceptance::CLUB_ACCEPT_ALL {
        join(srv, &me, req.club_id, None).await?;
        JoinOrPetitionClubResult::CLUB_JOIN_SUCCESS
    } else if club.settings.petition_acceptance == RequestorAcceptance::CLUB_ACCEPT_NONE {
        return Err(code(CLUBS_ERR_PETITION_DISABLED));
    } else {
        petition(srv, &me, req.club_id, None).await?;
        JoinOrPetitionClubResult::CLUB_PETITION_SUCCESS
    };
    Ok(JoinOrPetitionClubResponse { result }.to_struct())
}

pub async fn get_petitions(srv: &Server, conn: &Conn, req: &Struct) -> Answer {
    let req = GetPetitionsRequest::from_struct(req)?;
    let mut list = vec![];
    if let Some(db) = &srv.db {
        let me = me(srv, conn)?;
        // A club's petitions are for its own members to see.
        let rows = if req.petitions_type == PetitionsType::CLUBS_PETITION_SENT_BY_ME {
            db.club_messages(Messages::BySender(PETITION, me.id())).await.map_err(sys)?
        } else if db.member_of(me.id()).await.map_err(sys)?.map(|m| m.club_id) == Some(req.club_id) {
            db.club_messages(Messages::ByClub(PETITION, req.club_id)).await.map_err(sys)?
        } else {
            vec![]
        };
        list = rows.into_iter().map(to_message).collect();
    }
    Ok(GetPetitionsResponse { club_petitions_list: Some(list) }.to_struct())
}

pub async fn get_petitions_for_clubs(srv: &Server, conn: &Conn, req: &Struct) -> Answer {
    let req = GetPetitionsForClubsRequest::from_struct(req)?;
    let mut map = BTreeMap::new();
    if let Some(db) = &srv.db {
        let mine = db.member_of(me(srv, conn)?.id()).await.map_err(sys)?.map(|m| m.club_id);
        for club in req.club_id_list.unwrap_or_default() {
            let list = if Some(club) != mine { vec![] } else {
                db.club_messages(Messages::ByClub(PETITION, club)).await.map_err(sys)?.into_iter().map(to_message).collect()
            };
            map.insert(club, list);
        }
    }
    Ok(GetPetitionsForClubsResponse { club_petition_list_map: Some(map.into_iter().collect()) }.to_struct())
}

async fn message_of(db: &Db, id: u32, kind: MessageType) -> Result<ClubMessageRow, Fail> {
    db.club_messages(Messages::Id(id)).await.map_err(sys)?.into_iter().find(|m| m.kind == kind).ok_or(code(CLUBS_ERR_INVALID_ARGUMENT))
}

pub async fn accept_petition(srv: &Server, conn: &Conn, req: &Struct) -> Answer {
    let req = ProcessPetitionRequest::from_struct(req)?;
    let db = db(srv)?;
    let p = message_of(db, req.petition_id, PETITION).await?;
    membership(db, &*me(srv, conn)?, p.club_id, GM).await?;
    db.delete_club_message(p.id).await.map_err(sys)?;
    if db.member_of(p.sender_id).await.map_err(sys)?.is_some() {
        return Err(code(CLUBS_ERR_MAX_CLUBS));
    }
    check_room(db, p.club_id).await?;
    db.add_member(p.club_id, p.sender_id, &p.sender_name).await.map_err(sys)?;
    log_info!("Clubs", "Clubs: {} joined club {}", p.sender_name, p.club_id);
    session_club_changed(srv, p.sender_id, p.club_id).await;
    Ok(Struct::new())
}

pub async fn decline_petition(srv: &Server, conn: &Conn, req: &Struct) -> Answer {
    let req = ProcessPetitionRequest::from_struct(req)?;
    let db = db(srv)?;
    let p = message_of(db, req.petition_id, PETITION).await?;
    membership(db, &*me(srv, conn)?, p.club_id, GM).await?;
    db.delete_club_message(p.id).await.map_err(sys)?;
    Ok(Struct::new())
}

pub async fn revoke_petition(srv: &Server, conn: &Conn, req: &Struct) -> Answer {
    let req = ProcessPetitionRequest::from_struct(req)?;
    let db = db(srv)?;
    let p = message_of(db, req.petition_id, PETITION).await?;
    if p.sender_id != me(srv, conn)?.id() {
        return Err(code(CLUBS_ERR_NO_PRIVILEGE));
    }
    db.delete_club_message(p.id).await.map_err(sys)?;
    Ok(Struct::new())
}

pub async fn send_invitation(srv: &Server, conn: &Conn, req: &Struct) -> Answer {
    let req = SendInvitationRequest::from_struct(req)?;
    let db = db(srv)?;
    let me = me(srv, conn)?;
    membership(db, &me, req.club_id, GM).await?;
    not_member(db, req.user_id, req.club_id).await?;
    if !db.club_messages(Messages::ToUserFromClub(INVITATION, req.club_id, req.user_id)).await.map_err(sys)?.is_empty() {
        return Err(code(CLUBS_ERR_INVITATION_ALREADY_SENT));
    }
    let name = srv.player_by_id(req.user_id).map(|p| p.name.clone()).unwrap_or_default();
    db.send_club_message(INVITATION, req.club_id, me.id(), &me.name, req.user_id, &name).await.map_err(sys)?;
    Ok(Struct::new())
}

pub async fn get_invitations(srv: &Server, conn: &Conn, req: &Struct) -> Answer {
    let req = GetInvitationsRequest::from_struct(req)?;
    let mut list = vec![];
    if let Some(db) = &srv.db {
        let me = me(srv, conn)?;
        let by = match req.invitations_type {
            InvitationsType::CLUBS_SENT_BY_ME => Messages::BySender(INVITATION, me.id()),
            InvitationsType::CLUBS_SENT_BY_CLUB => Messages::ByClub(INVITATION, req.club_id),
            _ => Messages::ByReceiver(INVITATION, me.id()),
        };
        list = db.club_messages(by).await.map_err(sys)?.into_iter().map(to_message).collect();
    }
    Ok(GetInvitationsResponse { club_inv_list: Some(list) }.to_struct())
}

pub async fn accept_invitation(srv: &Server, conn: &Conn, req: &Struct) -> Answer {
    let req = ProcessInvitationRequest::from_struct(req)?;
    let db = db(srv)?;
    let me = me(srv, conn)?;
    let inv = message_of(db, req.invitation_id, INVITATION).await?;
    if inv.receiver_id != me.id() {
        return Err(code(CLUBS_ERR_NO_PRIVILEGE));
    }
    if db.member_of(me.id()).await.map_err(sys)?.is_some() {
        return Err(code(CLUBS_ERR_MAX_CLUBS));
    }
    if db.club(inv.club_id).await.map_err(club_err)?.is_none() {
        db.delete_club_message(inv.id).await.map_err(sys)?;
        return Err(code(CLUBS_ERR_INVALID_CLUB_ID));
    }
    check_room(db, inv.club_id).await?;
    db.delete_club_message(inv.id).await.map_err(sys)?;
    db.add_member(inv.club_id, me.id(), &me.name).await.map_err(sys)?;
    log_info!("Clubs", "Clubs: {} joined club {}", me.name, inv.club_id);
    set_session_club(srv, &me, inv.club_id);
    Ok(Struct::new())
}

pub async fn decline_invitation(srv: &Server, conn: &Conn, req: &Struct) -> Answer {
    let req = ProcessInvitationRequest::from_struct(req)?;
    let db = db(srv)?;
    let inv = message_of(db, req.invitation_id, INVITATION).await?;
    if inv.receiver_id != me(srv, conn)?.id() {
        return Err(code(CLUBS_ERR_NO_PRIVILEGE));
    }
    db.delete_club_message(inv.id).await.map_err(sys)?;
    Ok(Struct::new())
}

pub async fn revoke_invitation(srv: &Server, conn: &Conn, req: &Struct) -> Answer {
    let req = ProcessInvitationRequest::from_struct(req)?;
    let db = db(srv)?;
    let inv = message_of(db, req.invitation_id, INVITATION).await?;
    membership(db, &*me(srv, conn)?, inv.club_id, GM).await?;
    db.delete_club_message(inv.id).await.map_err(sys)?;
    Ok(Struct::new())
}

pub async fn count_messages(srv: &Server, conn: &Conn, req: &Struct) -> Answer {
    let req = CountMessagesRequest::from_struct(req)?;
    let Some(db) = &srv.db else { return Ok(CountMessagesResponse::default().to_struct()) };
    let me = me(srv, conn)?;
    let by = if req.message_type == PETITION { Messages::ByClub(PETITION, req.club_id) } else { Messages::ByReceiver(INVITATION, me.id()) };
    let count = db.club_messages(by).await.map_err(sys)?.len() as u32;
    Ok(CountMessagesResponse { count }.to_struct())
}

// ---- members and ranks ----

async fn target_member(db: &Db, user: i64, club: u32) -> Result<Member, Fail> {
    db.member_of(user).await.map_err(sys)?.filter(|m| m.club_id == club).ok_or(code(CLUBS_ERR_USER_NOT_MEMBER))
}

async fn remove(srv: &Server, conn: &Conn, club_id: u32, user: i64) -> Answer {
    let db = db(srv)?;
    let me = me(srv, conn)?;
    let mine = membership(db, &me, club_id, MEMBER).await?;
    let target = target_member(db, user, club_id).await?;
    let members = db.members(club_id).await.map_err(sys)?;
    if user == me.id() {
        // Leaving: the owner hands the club to a GM (or the longest member); the last one out disbands it.
        if members.len() == 1 {
            db.disband_club(club_id).await.map_err(sys)?;
            log_info!("Clubs", "Clubs: club {club_id} disbanded");
            set_session_club(srv, &me, 0);
            return Ok(Struct::new());
        }
        if mine.status == OWNER {
            let mut rest: Vec<&Member> = members.iter().filter(|m| m.user_id != me.id()).collect();
            rest.sort_by(|a, b| b.status.0.cmp(&a.status.0).then(a.since.cmp(&b.since)));
            if let Some(heir) = rest.first() {
                db.set_member_status(club_id, heir.user_id, OWNER).await.map_err(sys)?;
            }
        }
    } else {
        if mine.status.0 < GM.0 {
            return Err(code(CLUBS_ERR_NO_PRIVILEGE));
        }
        if target.status == OWNER {
            return Err(code(CLUBS_ERR_CANNOT_KICK_OWNER));
        }
        if target.status == GM && mine.status != OWNER {
            return Err(code(CLUBS_ERR_NO_PRIVILEGE));
        }
    }
    db.remove_member(club_id, user).await.map_err(sys)?;
    session_club_changed(srv, user, 0).await;
    Ok(Struct::new())
}

pub async fn remove_member(srv: &Server, conn: &Conn, req: &Struct) -> Answer {
    let req = RemoveMemberRequest::from_struct(req)?;
    db(srv)?;
    remove(srv, conn, req.club_id, req.user_id).await
}

/// Bans are kept empty: banning removes the member.
pub async fn ban_member(srv: &Server, conn: &Conn, req: &Struct) -> Answer {
    let req = BanUnbanMemberRequest::from_struct(req)?;
    db(srv)?;
    remove(srv, conn, req.club_id, req.user_id).await
}

pub async fn promote_to_gm(srv: &Server, conn: &Conn, req: &Struct) -> Answer {
    let req = PromoteToGMRequest::from_struct(req)?;
    let db = db(srv)?;
    membership(db, &*me(srv, conn)?, req.club_id, GM).await?;
    let target = target_member(db, req.user_id, req.club_id).await?;
    if target.status != MEMBER {
        return Err(code(CLUBS_ERR_ALREADY_GM));
    }
    if db.members(req.club_id).await.map_err(sys)?.iter().filter(|m| m.status.0 > MEMBER.0).count() >= MAX_GMS {
        return Err(code(CLUBS_ERR_TOO_MANY_GMS));
    }
    db.set_member_status(req.club_id, req.user_id, GM).await.map_err(sys)?;
    Ok(Struct::new())
}

pub async fn demote_to_member(srv: &Server, conn: &Conn, req: &Struct) -> Answer {
    let req = DemoteToMemberRequest::from_struct(req)?;
    let db = db(srv)?;
    let mine = membership(db, &*me(srv, conn)?, req.club_id, GM).await?;
    let target = target_member(db, req.user_id, req.club_id).await?;
    if target.status == MEMBER {
        return Err(code(CLUBS_ERR_DEMOTE_MEMBER));
    }
    if target.status == OWNER {
        return Err(code(CLUBS_ERR_DEMOTE_OWNER));
    }
    if mine.status != OWNER && target.user_id != mine.user_id {
        return Err(code(CLUBS_ERR_NO_PRIVILEGE));
    }
    db.set_member_status(req.club_id, req.user_id, MEMBER).await.map_err(sys)?;
    Ok(Struct::new())
}

pub async fn transfer_ownership(srv: &Server, conn: &Conn, req: &Struct) -> Answer {
    let req = TransferOwnershipRequest::from_struct(req)?;
    let db = db(srv)?;
    let me = me(srv, conn)?;
    membership(db, &me, req.club_id, OWNER).await?;
    if req.user_id == me.id() {
        return Err(code(CLUBS_ERR_TRANSFER_OWNERSHIP_TO_OWNER));
    }
    target_member(db, req.user_id, req.club_id).await?;
    db.set_member_status(req.club_id, req.user_id, OWNER).await.map_err(sys)?;
    let ex = if req.ex_owners_new_status == OWNER { GM } else { req.ex_owners_new_status };
    db.set_member_status(req.club_id, me.id(), ex).await.map_err(sys)?;
    Ok(Struct::new())
}

pub async fn disband_club(srv: &Server, conn: &Conn, req: &Struct) -> Answer {
    let req = DisbandClubRequest::from_struct(req)?;
    let db = db(srv)?;
    membership(db, &*me(srv, conn)?, req.club_id, OWNER).await?;
    let members = db.members(req.club_id).await.map_err(sys)?;
    db.disband_club(req.club_id).await.map_err(sys)?;
    log_info!("Clubs", "Clubs: club {} disbanded", req.club_id);
    for m in members {
        session_club_changed(srv, m.user_id, 0).await;
    }
    Ok(Struct::new())
}

/// What clubs have but RinkSide keeps empty: news, records, awards, rivals, bans, ticker.
pub fn empty(command: u16) -> Answer {
    Ok(match command {
        2400 => GetNewsResponse { localized_news_list: Some(vec![]), total_pages: 0 }.to_struct(),
        5100 => GetNewsForClubsResponse { localized_news_list_map: Some(vec![]), total_pages: 0 }.to_struct(),
        3400 => GetClubRecordbookResponse { club_record_list: Some(vec![]) }.to_struct(),
        3600 => GetClubAwardsResponse { club_award_list: Some(vec![]) }.to_struct(),
        3900 => ListRivalsResponse { club_rival_list: Some(vec![]) }.to_struct(),
        4000 => GetClubTickerMessagesResponse { msg_list: Some(vec![]) }.to_struct(),
        4500 => GetClubBansResponse { user_id_to_ban_status_map: Some(vec![]) }.to_struct(),
        4600 => GetUserBansResponse { club_id_to_ban_status_map: Some(vec![]) }.to_struct(),
        // postNews, setNewsItemHidden, resetClubRecords, updateMemberOnlineStatus,
        // setClubTickerMessagesSubscription, unbanMember
        _ => Struct::new(),
    })
}
