//! Server state: the signed-in players (C# `ServerManager`, `ServerPlayer`), the users seen this
//! run (`KnownUsers`, kept in known_users too when the database is on), and what the presence answer says.

pub mod club_games;
pub mod drain;
pub mod events;
pub mod forfeit;
pub mod games;
pub mod join_access;
pub mod midmatch;
pub mod midmatch_flow;
pub mod midmatch_results;
pub mod observers;
pub mod patch_notes;
pub mod presence;
pub mod private_roster;
pub mod ranked;
pub mod regions;
pub mod result_queue;
pub mod results;
pub mod telemetry;
pub mod walkover;

use std::collections::{HashMap, HashSet};
use std::sync::atomic::{AtomicBool, AtomicUsize};
use std::sync::{Arc, Mutex};

use blaze_proto::types::{NotifyUserAdded, NotifyUserAuthenticated, PlayerRemovedReason, UserIdentification, UserSessionExtendedData, UserSessionExtendedDataUpdate};

use crate::config::Config;
use crate::log::{log_info, log_warn};
use crate::net::Conn;

pub const USER_SESSIONS: u16 = 30722;
pub const NOTIFY_EXTENDED_DATA_UPDATE: u16 = 1;
pub const NOTIFY_USER_ADDED: u16 = 2;
pub const NOTIFY_USER_SESSION_DISCONNECTED: u16 = 4;
pub const NOTIFY_USER_AUTHENTICATED: u16 = 8;

pub struct Player {
    pub conn: Arc<Conn>,
    pub user: UserIdentification,
    pub name: String,
    pub ext: Mutex<UserSessionExtendedData>,
    /// An observer's session: its ticket (an in-game spectator's while it watches).
    pub observer: Mutex<Option<Arc<observers::Ticket>>>,
}

impl Player {
    pub fn id(&self) -> i64 {
        self.user.account_id
    }

    pub fn observer(&self) -> Option<Arc<observers::Ticket>> {
        self.observer.lock().unwrap().clone()
    }
}

#[derive(Default)]
struct Players {
    by_id: HashMap<i64, Arc<Player>>,
    by_conn: HashMap<u64, Arc<Player>>,
    /// Upper-cased: C# looks names up ignoring case.
    by_name: HashMap<String, Arc<Player>>,
}

pub struct Server {
    pub cfg: Config,
    pub regions: regions::Regions,
    /// CoreServerIp, or the public address when it is "auto" (C# `Program.GameServerIp`).
    pub game_server_ip: String,
    /// PostgreSQL; None when it is off.
    pub db: Option<Arc<crate::db::Db>>,
    /// Hockey Ultimate Team, set at start when it is on (CardHouse is registered only then).
    pub hut: std::sync::OnceLock<Arc<crate::hut::Hut>>,
    // ponytail: one lock for every player; shard by id if sign-ins ever contend on it.
    players: Mutex<Players>,
    /// Blaze id -> identity, every sign-in this run (KnownUsers without its database table).
    pub known: Mutex<HashMap<i64, UserIdentification>>,
    /// Ids nobody could name, with when (KnownUsers.Misses).
    pub misses: Mutex<HashMap<i64, std::time::Instant>>,
    /// Upper-cased names the match server's presence answer calls outdated.
    pub outdated: Mutex<HashSet<String>>,
    /// Upper-cased names an admin muted in chat, and banned (the presence answer's "chat_muted"
    /// and "banned", the match server's Moderation): their game chat goes to no one.
    pub chat_muted: Mutex<HashSet<String>>,
    pub banned: Mutex<HashSet<String>>,
    unported_logged: Mutex<HashSet<(u16, u16)>>,
    /// Games, searches and game lists (one lock; see games.rs).
    pub gm: Mutex<games::Gm>,
    pub telemetry: telemetry::Telemetry,
    /// Chat and game events for the match server's Discord webhook.
    pub events: events::Events,
    /// The drain file is there: no new games.
    pub draining: AtomicBool,
    /// Result posts not yet answered (a draining server waits for them).
    pub results_waiting: AtomicUsize,
    /// Something game lists show changed (a lobby pass follows within 100 ms).
    pub lobby: tokio::sync::Notify,
    /// The game server link (ZProtocol, the provider in this process, the node link).
    pub link: crate::links::gameserver::Link,
    pub observers: observers::Observers,
    /// Players allowed to take a position in a private or friends' match in progress.
    pub join_grants: join_access::Grants,
    /// The news popup's text: NewsText, then the newest release's notes once read.
    pub news_text: Mutex<String>,
}

impl Server {
    pub fn new(cfg: Config, game_server_ip: String, db: Option<Arc<crate::db::Db>>) -> Server {
        Server {
            news_text: Mutex::new(cfg.news_text.clone()),
            regions: regions::Regions::load(&cfg.ip_regions_file),
            cfg,
            game_server_ip,
            db,
            hut: Default::default(),
            players: Mutex::default(),
            known: Mutex::default(),
            misses: Mutex::default(),
            outdated: Mutex::default(),
            chat_muted: Mutex::default(),
            banned: Mutex::default(),
            unported_logged: Mutex::default(),
            gm: Mutex::default(),
            telemetry: Default::default(),
            events: Default::default(),
            draining: AtomicBool::new(false),
            results_waiting: AtomicUsize::new(0),
            lobby: tokio::sync::Notify::new(),
            link: Default::default(),
            join_grants: Default::default(),
            observers: Default::default(),
        }
    }

    pub fn lobby_changed(&self) {
        self.lobby.notify_one();
    }

    pub fn is_outdated(&self, name: &str) -> bool {
        self.outdated.lock().unwrap().contains(&name.to_uppercase())
    }

    pub fn is_banned(&self, name: &str) -> bool {
        self.banned.lock().unwrap().contains(&name.to_uppercase())
    }

    /// Muted in chat or banned (Moderation.IsChatMuted).
    pub fn is_chat_muted(&self, name: &str) -> bool {
        let upper = name.to_uppercase();
        self.chat_muted.lock().unwrap().contains(&upper) || self.banned.lock().unwrap().contains(&upper)
    }

    /// True the first time an unported command is seen.
    pub fn first_unported(&self, component: u16, command: u16) -> bool {
        self.unported_logged.lock().unwrap().insert((component, command))
    }

    pub fn player_of(&self, conn: &Conn) -> Option<Arc<Player>> {
        self.players.lock().unwrap().by_conn.get(&conn.id).cloned()
    }

    pub fn player_by_id(&self, id: i64) -> Option<Arc<Player>> {
        self.players.lock().unwrap().by_id.get(&id).cloned()
    }

    pub fn player_by_name(&self, name: &str) -> Option<Arc<Player>> {
        self.players.lock().unwrap().by_name.get(&name.to_uppercase()).cloned()
    }

    /// How many of `ids` are signed in.
    pub fn count_online<'a>(&self, ids: impl IntoIterator<Item = &'a i64>) -> usize {
        let ps = self.players.lock().unwrap();
        ids.into_iter().filter(|id| ps.by_id.contains_key(id)).count()
    }

    pub fn players(&self) -> Vec<Arc<Player>> {
        self.players.lock().unwrap().by_id.values().cloned().collect()
    }

    /// A sign-in (ServerManager.AddServerPlayer): an older session under the same name or id is
    /// dropped (its connection stays open, as in C#), then the game is told it is authenticated.
    pub fn add_player(self: &Arc<Self>, p: Arc<Player>) {
        let old = {
            let mut ps = self.players.lock().unwrap();
            let old = ps.by_name.get(&p.name.to_uppercase()).cloned().or_else(|| ps.by_id.get(&p.id()).cloned());
            if let Some(old) = &old {
                log_info!("ServerManager", "{}: logged in again, old session dropped", old.name);
                forget(&mut ps, old);
            }
            if let Some(replaced) = ps.by_id.get(&p.id()).cloned() {
                forget(&mut ps, &replaced);
            }
            ps.by_id.insert(p.id(), p.clone());
            ps.by_conn.insert(p.conn.id, p.clone());
            ps.by_name.insert(p.name.to_uppercase(), p.clone());
            old
        };
        // Its search and game go too, or they linger on a dead connection.
        if let Some(old) = old {
            self.session_ended(&old);
        }
        let c = &p.conn;
        c.notify(USER_SESSIONS, NOTIFY_USER_AUTHENTICATED, &NotifyUserAuthenticated { subs: true, blaze_user_id: p.id() }, true);
        c.notify(USER_SESSIONS, NOTIFY_USER_ADDED, &NotifyUserAdded { user_info: p.user.clone() }, true);
        c.notify(USER_SESSIONS, NOTIFY_EXTENDED_DATA_UPDATE,
            &UserSessionExtendedDataUpdate { extended_data: UserSessionExtendedData::default(), user_id: p.id() }, true);
    }

    /// The connection closed (ZamboniCoreServer.OnProtoFireDisconnectAsync).
    pub fn disconnected(self: &Arc<Self>, conn: &Conn) {
        let p = {
            let mut ps = self.players.lock().unwrap();
            let p = ps.by_conn.get(&conn.id).cloned();
            if let Some(p) = &p {
                log_info!("ZamboniCoreServer", "{}: disconnected", p.name);
                forget(&mut ps, p);
            }
            p
        };
        if let Some(p) = p {
            self.session_ended(&p);
        }
    }

    /// ServerManager.ForgetPlayer past the player list: their search, game, lists and room.
    fn session_ended(self: &Arc<Self>, p: &Arc<Player>) {
        games::forget(self, p, PlayerRemovedReason::BLAZESERVER_CONN_LOST);
        crate::components::rooms::player_left(self, p);
        crate::components::playgroups::player_left(p);
        crate::components::stats::forget(p.conn.id);
    }

    pub fn remember(&self, user: &UserIdentification) {
        self.known.lock().unwrap().insert(user.blaze_id, user.clone());
        // Off the sign-in: a slow or lost database must not hold the login up.
        if let Some(db) = self.db.clone() {
            let (id, xuid, name) = (user.blaze_id, user.external_id, user.name.clone().unwrap_or_default());
            tokio::spawn(async move {
                if let Err(e) = db.store_known_user(id, xuid, &name).await {
                    log_warn!("KnownUsers", "known_users: couldn't remember {name}: {e}");
                }
            });
        }
    }
}

/// Out of every index, if these are still this player's entries.
fn forget(ps: &mut Players, p: &Arc<Player>) {
    if ps.by_id.get(&p.id()).is_some_and(|x| Arc::ptr_eq(x, p)) {
        ps.by_id.remove(&p.id());
    }
    if ps.by_conn.get(&p.conn.id).is_some_and(|x| Arc::ptr_eq(x, p)) {
        ps.by_conn.remove(&p.conn.id);
    }
    let key = p.name.to_uppercase();
    if ps.by_name.get(&key).is_some_and(|x| Arc::ptr_eq(x, p)) {
        ps.by_name.remove(&key);
    }
}

/// An identity as AuthenticationComponent makes a sign-in's (KnownUsers.Identity).
pub fn identity(id: i64, xuid: u64, name: &str) -> UserIdentification {
    UserIdentification {
        account_id: id,
        account_locale: 1701729619,
        blaze_id: id,
        external_id: xuid,
        name: Some(name.to_string()),
        orig: xuid,
        ..Default::default()
    }
}
