//! The launcher's behavior: what each page's buttons do (`call`), and a tick
//! (10 a second) that collects finished background work and refreshes the
//! view the window shows.

use std::collections::{BTreeMap, BTreeSet};
use std::path::{Path, PathBuf};
use std::process::Child;
use std::sync::atomic::{AtomicBool, AtomicU32, AtomicU64, Ordering};
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant, SystemTime};

use serde_json::{json, Value};
use tauri::{AppHandle, Emitter, Manager};
use tauri_plugin_dialog::{DialogExt, FilePath};

use rinkside_core::audio_devices;
use rinkside_core::config::Config;
use rinkside_core::game_settings::GameSettings;
use rinkside_core::http::{self, Body, HttpResult};
use rinkside_core::pad::layout_view;

/// Older launchers wrote this blanket Switch swap automatically. It is now treated as
/// launcher-owned legacy state only when no explicit user marker exists, and is cleared
/// rather than being applied to a newly detected controller.
const PAD_SWITCH_SWAP_OLD: &str = "B,A,Y,X,LB,RB,LT,RT,L3,R3,BACK,START,DPAD_UP,DPAD_DOWN,DPAD_LEFT,DPAD_RIGHT";
/// Config::pad_remap_auto for a remap the player set themselves (set_controller), so it is
/// never mistaken for the launcher's own even when it equals the old swap.
const PAD_REMAP_USER: &str = "user";
/// The verified PowerA Core (Plus) Wired profile's remap (pad::switch_remap); a remap still
/// holding it with no marker recorded yet is the launcher's own.
const PAD_POWERA_REMAP: &str = "B,Y,A,X,LB,RB,LT,RT,L3,R3,BACK,START,DPAD_UP,DPAD_DOWN,DPAD_LEFT,DPAD_RIGHT";
use rinkside_core::runner::{self, Runner};
use rinkside_core::{graphics_mod, launch, launcher_log, mods, mover, music, packs, paths, playtime, roster_saves, updater};

use crate::gmc_leagues;
use crate::gmc_roster;
use crate::installer::{self, InstallState};
use crate::jobs::Job;
use crate::profile;
use crate::view::{Friend, LiveItem, OnlinePlayer, Profile, View};

const TOAST_FOR: Duration = Duration::from_secs(8);
/// How often the Profile page's banners ask for the collection again.
const BANNERS_EVERY: Duration = Duration::from_secs(45);
const NOTICE_FOR: Duration = Duration::from_secs(30);
/// The game's advanced controller settings (shared/input/pad_tuning.h): key, default, lowest, highest.
const PAD_INTS: [(&str, i32, i32, i32); 9] = [
    ("pad_ls_sens", 100, 100, 300),
    ("pad_ls_antidz", 0, 0, 35),
    ("pad_ls_outer", 100, 70, 100),
    ("pad_ls_curve", 0, 0, 3),
    ("pad_rs_sens", 100, 100, 300),
    ("pad_rs_antidz", 0, 0, 35),
    ("pad_rs_outer", 100, 70, 100),
    ("pad_rs_curve", 0, 0, 3),
    ("pad_rumble", 100, 0, 100),
];
/// pad_remap's inputs, in order; each entry names one of them.
const PAD_BUTTONS: [&str; 16] = [
    "A", "B", "X", "Y", "LB", "RB", "LT", "RT", "L3", "R3", "BACK", "START", "DPAD_UP", "DPAD_DOWN", "DPAD_LEFT",
    "DPAD_RIGHT",
];
/// Historical automatic Switch face-button mapping.  Kept only to recognise and remove
/// old launcher-generated settings; player-created Custom mappings use the same format.
#[cfg(target_os = "macos")]
use rinkside_core::macos::{Engine, Graphics, EFFECTS, FPS_CAPS, WINDOW_SIZES};
#[cfg(target_os = "macos")]
const EFFECT_NAMES: [&str; 4] = ["System fit (fast)", "Bilinear", "MetalFX Spatial", "1:1 (borders)"];

// Frame rate (shared/performance/frame_pacing.cpp): 0 = the game's own 30/60, -1 = uncapped.
#[cfg(not(target_os = "macos"))]
const FPS_CAPS: [i32; 7] = [0, 60, 120, 144, 165, 240, -1];
#[cfg(not(target_os = "macos"))]
const WINDOW_SIZES: [(i32, i32); 5] = [(1280, 720), (1600, 900), (1920, 1080), (2560, 1440), (3840, 2160)];
// Upscaling (ffx_effect, shared/app/nhllegacy_app.h).
#[cfg(not(target_os = "macos"))]
const EFFECTS: [&str; 3] = ["bilinear", "fsr", "cas"];
#[cfg(not(target_os = "macos"))]
const EFFECT_NAMES: [&str; 3] = ["Off (plain scaling)", "AMD FSR 1 (sharper upscale)", "AMD CAS (sharpen only)"];

struct LaunchPrep {
    result: HttpResult,
    updated: bool,
    /// Why the pictures couldn't be brought up to date (empty: they are).
    art_error: String,
    ticket: String,
    /// The server turned the game ticket down: a newer release is out (why, to show).
    outdated: String,
    /// The server refused the game ticket (403): the account or this computer is banned, or the
    /// server needs a newer launcher; the reason, to show. The game is not started online.
    refused: String,
    /// The Visual C++ runtime downloaded into the game folder: DLLs fetched (0 when Windows
    /// already has a recent one), or why it couldn't be (`updater::ensure_vc_runtime`).
    runtime: Result<usize, String>,
    /// The mods laid down for this game: files written, or why they couldn't be.
    mods: Result<usize, String>,
}

impl LaunchPrep {
    fn new() -> Self {
        LaunchPrep {
            result: HttpResult::done(String::new()),
            updated: false,
            art_error: String::new(),
            ticket: String::new(),
            outdated: String::new(),
            refused: String::new(),
            runtime: Ok(0),
            mods: Ok(0),
        }
    }
}

/// Puts every roster save of a mod into the game's saves, named after it in the game (or the mod).
fn install_roster_saves(saves: &Path, info: &mods::ModInfo) -> Result<String, String> {
    let mut names = Vec::new();
    for (k, save) in info.roster_saves.iter().enumerate() {
        // Named as the mod is in the launcher, so the game's list matches.
        let name = if info.roster_saves.len() > 1 { format!("{} {}", info.name, k + 1) } else { info.name.clone() };
        roster_saves::install(saves, save, &name)?;
        names.push(name);
    }
    Ok(roster_save_note(&names.join("\", \"")))
}

/// The status line for the roster and picture downloads running (they can run side by side).
fn pack_downloads(rosters: Option<&packs::Progress>, pictures: Option<&packs::Progress>) -> String {
    let left = |p: &&packs::Progress| p.done() < p.total();
    let (what, done, total) = match (rosters.filter(left), pictures.filter(left)) {
        (Some(r), Some(p)) => ("rosters and photos", r.done() + p.done(), r.total() + p.total()),
        (Some(r), None) => ("rosters", r.done(), r.total()),
        (None, Some(p)) => ("photos and logos", p.done(), p.total()),
        (None, None) => return String::new(),
    };
    // The percentage stays last: app.js takes it from the end, for windows too small for the rest.
    format!("Downloading {what} ({} of {})... {}%", bytes_text(done), bytes_text(total), done * 100 / total)
}

/// "512 MB" or "1.2 GB".
fn bytes_text(bytes: u64) -> String {
    if bytes >= 1_000_000_000 {
        format!("{:.1} GB", bytes as f64 / 1e9)
    } else {
        format!("{} MB", bytes / 1_000_000)
    }
}

fn roster_save_note(name: &str) -> String {
    format!("Roster \"{name}\" is in your saves - load it in the game from your saved rosters")
}

/// What a Music page job finished with.
enum MusicDone {
    Slots(Vec<music::Slot>),
    /// A .wav to play, and what it is.
    Preview(PathBuf, String),
    /// A picked song read and ready to trim: it, how loud it is, and how loud the song it replaces is.
    Staged(StagedSong, music::Loudness, Option<music::Loudness>),
    /// Songs written: what to say, and the slots now.
    Written(String, Vec<music::Slot>),
}

/// A song the player picked, waiting to be trimmed and put in.
#[derive(Clone)]
struct StagedSong {
    /// It as 16-bit .wav (in the preview folder, so the window can play it).
    src: PathBuf,
    /// The .sps picked, to use as it is when nothing is changed.
    sps: Option<PathBuf>,
    name: String,
    slots: Vec<usize>,
}

/// Trim and volume for a staged song: from `start` to `end` seconds (0: its end), `gain` dB.
#[derive(Clone, Copy)]
struct SongEdit {
    start: f64,
    end: f64,
    gain: f64,
}

impl SongEdit {
    fn unchanged(&self, seconds: f64) -> bool {
        self.start <= 0.0 && (self.end <= 0.0 || self.end >= seconds - 0.01) && self.gain.abs() < 0.05
    }
}

pub struct App {
    cfg: Config,
    exe_dir: PathBuf,
    handle: Option<AppHandle>,
    pub view: View,
    toast: String,
    toast_at: Instant,

    auth: Job<HttpResult>,
    update: Job<Result<updater::UpdateResult, String>>,
    update_progress: Arc<AtomicU32>,
    update_note: String,
    roster: Job<Result<bool, String>>,
    /// A roster or picture choice waiting for the downloads or the game to finish.
    packs_changed: bool,
    art: Job<Result<(), String>>,
    art_progress: Arc<packs::Progress>,
    roster_progress: Arc<packs::Progress>,
    /// Adding or removing a mod in the library: what to tell the player, or what went wrong.
    mods_job: Job<Result<String, String>>,
    /// The Enhanced graphics switch at work on the game's files: what to say after.
    graphics_mod_job: Job<String>,
    /// At start: see whether an older launcher made its files.
    graphics_mod_check: bool,
    /// The Music page's work: reading the songs, converting, playing, writing.
    music_job: Job<Result<MusicDone, String>>,
    /// The slots the next picked song goes into.
    music_targets: Vec<usize>,
    /// A picked song waiting for "Put it in".
    music_staged: Option<StagedSong>,
    music_read: bool,
    preview_n: u32,
    /// The library as last read (mods::list_mods); None to read it again.
    mods_list: Option<Vec<mods::ModInfo>>,
    report: Job<HttpResult>,
    /// The game's crash reports (logs/crash_*.txt, shared/diagnostics/crash_report.cpp) being sent.
    crash_upload: Job<(PathBuf, HttpResult)>,
    /// Look for unsent crash reports: at start and each time the game ends.
    crash_scan: bool,
    game_was_running: bool,
    launch: Job<LaunchPrep>,
    launch_env: BTreeMap<String, String>,
    /// Whether the game being started goes online (Play online) or not (Play offline).
    launch_online: bool,
    /// The game being started uses the game's own rosters (no syncs: `start_game_classic`).
    launch_classic: bool,
    stats: Job<HttpResult>,
    stats_for: Option<String>,
    /// The player card backgrounds (/api/card-backgrounds), for this token, read at this moment.
    banners: Job<HttpResult>,
    banners_for: String,
    banners_at: Option<Instant>,
    banner_redeem: Job<HttpResult>,
    banner_equip: Job<HttpResult>,
    /// The colours for the player's name (/api/name-colors), asked for with the banners.
    name_colors: Job<HttpResult>,
    name_color_equip: Job<HttpResult>,
    friends: Job<HttpResult>,
    friend_action: Job<HttpResult>,
    /// Join on the Lobbies page (POST /api/join): the game takes it, started first if need be.
    join_action: Job<HttpResult>,
    join_watches: bool, // join_action is a Spectate
    friends_body: Value,
    friends_for: String,
    friends_at: Option<Instant>,
    /// Who is online (/api/online), polled with the friends.
    online: Job<HttpResult>,
    online_body: Value,
    /// The friends answer, the online answer and the username the people
    /// lists were last built from (refresh_people).
    people_from: (Value, Value, String),
    /// Games, queues and lobby rooms (/api/lobbies), polled on the Play page.
    lobbies: Job<HttpResult>,
    lobbies_at: Option<Instant>,
    known_incoming: BTreeSet<String>,
    friends_first: bool,
    password: Job<HttpResult>,
    password_changes: i32,
    /// A username change (/api/account/username).
    rename: Job<HttpResult>,
    renames: i32,
    /// Sign in or link with Discord: the browser flow, waited on here (discord_flow).
    discord: Job<HttpResult>,
    discord_cancel: Arc<AtomicBool>,
    /// The code the browser's confirm page shows too, once the server gave it.
    discord_code: Arc<Mutex<String>>,
    discord_unlink: Job<HttpResult>,
    /// After a "forgot password" Discord sign-in: the one-time key that sets a new
    /// password without the old one.
    reset_key: String,
    /// The account's Discord link and whether it has a password (/api/me), for this token.
    me: Job<HttpResult>,
    me_for: Option<String>,
    /// The staging server's address (/api/staging, which answers dev accounts only), for this token.
    staging: Job<HttpResult>,
    staging_for: Option<String>,
    staging_url: String,
    /// Signing in to the staging server with this main-server session: (staging's address, its answer).
    staging_auth: Job<(String, HttpResult)>,
    /// The account's GM Connected custom roster (/api/gmc/roster): asking, sending or removing it
    /// (what was asked: "get", "upload", "remove"), and the token it was asked for.
    gmc_roster: Job<(&'static str, HttpResult)>,
    gmc_roster_for: Option<String>,
    /// The GM Connected leagues this account runs (/api/gmc/leagues): (the league asked to delete, whether it
    /// was, the answer: the list, or the delete's failure), and the token they were listed for.
    gmc_leagues: Job<(Option<i64>, bool, HttpResult)>,
    gmc_leagues_for: Option<String>,
    /// A file or folder the player picked: (what it was for, the path).
    picked: Arc<Mutex<Option<(String, PathBuf)>>>,
    /// Moving the game to another folder (mover): the new folder and a note.
    moving: Job<Result<(PathBuf, String), String>>,
    move_done: Arc<AtomicU64>,
    move_total: Arc<AtomicU64>,

    install: Arc<Mutex<InstallState>>,
    install_failure: String,
    game: Option<Child>,
    #[cfg(windows)]
    game_launch: Option<rinkside_core::launch_diagnosis::LaunchSpec>,
    #[cfg(windows)]
    diagnosis: Job<rinkside_core::launch_diagnosis::Diagnosis>,
    #[cfg(windows)]
    diagnosing: bool,
    #[cfg(windows)]
    report_after_diagnosis: bool,
    /// When the game was started; taken when its exit is logged (`note_game_exit`).
    game_started: Option<Instant>,
    /// Lifetime playtime on this PC, saved to `<config dir>/playtime.json`.
    playtime: playtime::Playtime,
    /// The sessions from before the counter, read once from the game's logs.
    playtime_logs: Job<Vec<playtime::Session>>,

    settings: Option<GameSettings>,
    settings_for: String,
    settings_at: Instant,
    settings_key: String,
    /// The microphones (voice chat's input device), listed when Settings opens.
    mics: Job<Vec<String>>,
    mic_names: Vec<String>,
    /// The microphones were listed on this visit to Settings (each listing starts PowerShell).
    mics_listed: bool,
    runners: Vec<Runner>,
    runner_key: String,
    pub quit: bool,
}

pub type Shared = Arc<Mutex<App>>;

impl App {
    pub fn new(cfg: Config, exe_dir: PathBuf) -> Self {
        let runners = runner::detect_all(&cfg.proton_dir);
        let install_to = if cfg!(target_os = "macos") {
            paths::config_dir().join("NHL Legacy").to_string_lossy().into_owned()
        } else if cfg.install_dir.is_empty() {
            exe_dir.join("NHL Legacy").to_string_lossy().into_owned()
        } else {
            cfg.install_dir.clone()
        };
        let start_on_play = cfg.installed() || !game_runs_here();
        let mut page = if start_on_play { "Play" } else { "Install" }.to_string();
        // NHLLAUNCHER_TAB=<page>: open on that page (design review).
        if let Ok(tab) = std::env::var("NHLLAUNCHER_TAB") {
            page = tab;
        }
        let playtime = playtime::Playtime::load(&playtime::path());
        let recent = playtime.recent_seconds(SystemTime::now());
        let view = View {
            page,
            friends_open: true,
            theme: cfg.theme.clone(),
            server: cfg.server.clone(),
            version: updater::release_version(&exe_dir),
            packaged: updater::packaged_release(&exe_dir),
            auto_update: cfg.auto_update,
            game_supported: game_runs_here(),
            apple_silicon: cfg!(target_os = "macos"),
            bundle_updates: cfg!(rinkside_sparkle),
            show_runner: cfg!(target_os = "linux") && game_runs_here(),
            proton_dir: cfg.proton_dir.clone(),
            iso_path: cfg.last_iso.clone(),
            install_to,
            window_sizes: WINDOW_SIZES.iter().map(|(w, h)| format!("{w} x {h}")).collect(),
            upscale_names: App::upscale_names(EFFECTS[0]),
            has_password: true,
            playtime_secs: playtime.seconds,
            playtime_recent_secs: recent,
            playtime_text: playtime::format_hours(playtime.seconds),
            playtime_recent_text: playtime::format_hours(recent),
            ..View::default()
        };
        Self {
            cfg,
            exe_dir,
            handle: None,
            view,
            toast: String::new(),
            toast_at: Instant::now(),
            auth: Job::default(),
            update: Job::default(),
            update_progress: Arc::default(),
            update_note: if updater::SERVER_UPDATES { String::new() } else { updater::NO_SERVER_UPDATES.to_string() },
            roster: Job::default(),
            packs_changed: false,
            art: Job::default(),
            art_progress: Arc::default(),
            roster_progress: Arc::default(),
            mods_job: Job::default(),
            graphics_mod_job: Job::default(),
            graphics_mod_check: true,
            music_job: Job::default(),
            music_targets: Vec::new(),
            music_staged: None,
            music_read: false,
            preview_n: 0,
            mods_list: None,
            report: Job::default(),
            crash_upload: Job::default(),
            crash_scan: true,
            game_was_running: false,
            launch: Job::default(),
            launch_env: BTreeMap::new(),
            launch_online: false,
            launch_classic: false,
            stats: Job::default(),
            stats_for: None,
            banners: Job::default(),
            banners_for: String::new(),
            banners_at: None,
            banner_redeem: Job::default(),
            banner_equip: Job::default(),
            name_colors: Job::default(),
            name_color_equip: Job::default(),
            friends: Job::default(),
            friend_action: Job::default(),
            join_action: Job::default(),
            join_watches: false,
            friends_body: Value::Null,
            friends_for: String::new(),
            friends_at: None,
            online: Job::default(),
            online_body: Value::Null,
            people_from: (Value::Null, Value::Null, String::new()),
            lobbies: Job::default(),
            lobbies_at: None,
            known_incoming: BTreeSet::new(),
            friends_first: true,
            password: Job::default(),
            rename: Job::default(),
            renames: 0,
            discord: Job::default(),
            discord_cancel: Arc::default(),
            discord_code: Arc::default(),
            discord_unlink: Job::default(),
            reset_key: String::new(),
            me: Job::default(),
            me_for: None,
            staging: Job::default(),
            staging_for: None,
            staging_url: String::new(),
            staging_auth: Job::default(),
            password_changes: 0,
            gmc_roster: Job::default(),
            gmc_roster_for: None,
            gmc_leagues: Job::default(),
            gmc_leagues_for: None,
            picked: Arc::default(),
            moving: Job::default(),
            move_done: Arc::default(),
            move_total: Arc::default(),
            install: Arc::default(),
            install_failure: String::new(),
            game: None,
            #[cfg(windows)]
            game_launch: None,
            #[cfg(windows)]
            diagnosis: Job::default(),
            #[cfg(windows)]
            diagnosing: false,
            #[cfg(windows)]
            report_after_diagnosis: false,
            game_started: None,
            playtime,
            playtime_logs: Job::default(),
            settings: None,
            settings_for: String::new(),
            settings_at: Instant::now(),
            settings_key: String::new(),
            mics: Job::default(),
            mic_names: Vec::new(),
            mics_listed: false,
            runners,
            runner_key: String::new(),
            quit: false,
        }
    }

    fn toast(&mut self, text: impl Into<String>) {
        self.toast = text.into();
        launcher_log::line(format!("notice: {}", self.toast));
        self.toast_at = Instant::now();
    }

    /// A toast that stays up longer (NOTICE_FOR): a refusal the player needs to read, such as a
    /// ban's reason and end.
    fn notice(&mut self, text: impl Into<String>) {
        self.toast(text);
        self.toast_at = Instant::now() + NOTICE_FOR.saturating_sub(TOAST_FOR);
    }

    fn install_path(&self) -> PathBuf {
        PathBuf::from(&self.cfg.install_dir)
    }

    fn game_running(&mut self) -> bool {
        #[cfg(windows)]
        if self.diagnosing { return true; }
        launch::running(&mut self.game)
    }

    /// A sign-in the server no longer accepts (another server, expired): back
    /// to signed out. True for any 401; one to a session already replaced (a
    /// password change, back from staging) changes nothing.
    fn signed_out(&mut self, r: &HttpResult) -> bool {
        if r.status != 401 {
            return false;
        }
        if r.token != self.cfg.token {
            return true;
        }
        self.cfg.token.clear();
        self.cfg.offline = false;
        self.cfg.save();
        let server = self.cfg.server.clone();
        self.toast(format!("Please sign in to {server} again"));
        true
    }

    /// Signs out here, and ends the sign-in on the server too (fire and forget:
    /// signed out here either way).
    fn sign_out(&mut self) {
        let (server, token) = (self.cfg.server.clone(), self.cfg.token.clone());
        std::thread::spawn(move || http::request("POST", &server, "/api/logout", Body::Json(&json!({})), &token));
        self.cfg.token.clear();
        self.cfg.save();
        self.stats_for = None;
        self.me_for = None;
    }

    fn api(&self, method: &'static str, path: String, body: Option<Value>) -> impl FnOnce() -> HttpResult + Send + 'static {
        let (server, token) = (self.cfg.server.clone(), self.cfg.token.clone());
        move || match body {
            Some(b) => http::request(method, &server, &path, Body::Json(&b), &token),
            None => http::request(method, &server, &path, Body::None, &token),
        }
    }

    /// Sends a roster save to be this account's GM Connected custom roster.
    fn upload_gmc_roster(&mut self, path: PathBuf, name: String) {
        let (server, token) = (self.cfg.server.clone(), self.cfg.token.clone());
        if self.gmc_roster.run(move || ("upload", gmc_roster::upload(&server, &token, &path, &name))) {
            self.view.gmc_roster_busy = true;
        }
    }

    fn gmc_roster_request(&mut self, what: &'static str, method: &'static str) {
        let work = self.api(method, "/api/gmc/roster".into(), None);
        if self.gmc_roster.run(move || (what, work())) {
            self.view.gmc_roster_busy = true;
        }
    }

    /// The custom roster's answer: what the Rosters card shows, and a note for what the player did.
    fn finish_gmc_roster(&mut self, what: &str, r: HttpResult) {
        self.view.gmc_roster_busy = false;
        if r.ok() {
            let body = if what == "remove" { json!({"roster": null}) } else { r.body.clone() };
            (self.view.gmc_roster_name, self.view.gmc_roster_note) = gmc_roster::describe(&body);
            match what {
                "upload" => self.toast(format!("GM Connected leagues you create now start from \"{}\"", self.view.gmc_roster_name)),
                "remove" => self.toast("GM Connected leagues you create use the official roster again"),
                _ => {}
            }
        } else if !self.signed_out(&r) {
            if what == "get" {
                self.view.gmc_roster_note = if r.status == 404 { "GM Connected is off on this server.".into() } else { String::new() };
                if r.status == 0 {
                    self.gmc_roster_for = None; // ask again when the server answers
                }
            } else {
                self.toast(format!("Couldn't use that roster: {}", r.error));
            }
        }
    }

    /// Lists this account's GM Connected leagues, or deletes one (`delete`: its id) and lists them after.
    fn gmc_leagues_request(&mut self, delete: Option<i64>) {
        let list = self.api("GET", "/api/gmc/leagues".into(), None);
        let remove = delete.map(|id| self.api("DELETE", format!("/api/gmc/leagues/{id}"), None));
        let started = self.gmc_leagues.run(move || match remove {
            Some(remove) => {
                let r = remove();
                if r.ok() { (delete, true, list()) } else { (delete, false, r) }
            }
            None => (None, false, list()),
        });
        if started {
            self.view.gmc_leagues_busy = true;
        }
    }

    fn finish_gmc_leagues(&mut self, asked: Option<i64>, deleted: bool, r: HttpResult) {
        self.view.gmc_leagues_busy = false;
        let name = asked.and_then(|id| self.view.gmc_leagues.iter().find(|l| l.id == id)).map(|l| l.name.clone());
        if deleted {
            self.toast(format!("GM Connected league \"{}\" deleted", name.unwrap_or_default()));
        }
        if r.ok() {
            let now = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map_or(0.0, |d| d.as_secs_f64());
            self.view.gmc_leagues = gmc_leagues::leagues(&r.body, now);
        } else if !self.signed_out(&r) {
            if asked.is_some() && !deleted {
                self.toast(format!("Couldn't delete that league: {}", r.error));
            } else if r.status == 0 {
                self.gmc_leagues_for = None; // ask again when the server answers
            }
        }
    }

    /// RINKSIDE_TEST_PICKS=<file>: rigs answer the pickers; each pick takes the file's first
    /// line as the chosen path (and removes it) instead of opening a dialog.
    fn test_pick(&self, kind: &'static str) -> bool {
        let Some(list) = std::env::var_os("RINKSIDE_TEST_PICKS") else { return false };
        let text = std::fs::read_to_string(&list).unwrap_or_default();
        let mut lines = text.lines().filter(|l| !l.trim().is_empty());
        if let Some(first) = lines.next() {
            *self.picked.lock().unwrap() = Some((kind.to_string(), PathBuf::from(first.trim())));
        }
        let _ = std::fs::write(&list, lines.collect::<Vec<_>>().join("\n"));
        true
    }

    /// Opens the system's file or folder picker; the choice lands in `picked`.
    fn pick(&self, kind: &'static str, title: &str, folder: bool, iso: bool) {
        if self.test_pick(kind) {
            return;
        }
        let Some(h) = &self.handle else { return };
        let mut dialog = h.dialog().file().set_title(title);
        if iso {
            dialog = dialog.add_filter("Disc image", &["iso", "ISO"]);
        }
        if let Some(w) = h.get_webview_window("main") {
            dialog = dialog.set_parent(&w);
        }
        let slot = Arc::clone(&self.picked);
        let done = move |p: Option<FilePath>| {
            if let Some(path) = p.and_then(|p| p.into_path().ok()) {
                *slot.lock().unwrap() = Some((kind.to_string(), path));
            }
        };
        if folder {
            dialog.pick_folder(done);
        } else {
            dialog.pick_file(done);
        }
    }

    // ------------------------------------------------------------ discord --

    /// Sign in (or sign up) with Discord, link it to this account, or sign in to set
    /// a forgotten password ("login", "link", "reset"): the server gives a Discord page
    /// to open in the browser, then the outcome to ask for.
    fn start_discord(&mut self, mode: &'static str) {
        let link = mode == "link";
        if self.discord.busy() || (link && self.cfg.token.is_empty()) {
            return;
        }
        let (server, token) = (self.cfg.server.clone(), if link { self.cfg.token.clone() } else { String::new() });
        let cancel = Arc::clone(&self.discord_cancel);
        cancel.store(false, Ordering::Relaxed);
        let code = Arc::clone(&self.discord_code);
        code.lock().unwrap().clear();
        self.view.discord_link_busy = link;
        self.discord.run(move || discord_flow(&server, &token, mode, &cancel, &code));
    }

    fn finish_discord(&mut self) {
        if let Some(r) = self.discord.take() {
            if !r.ok() {
                let linking = self.view.discord_link_busy;
                if r.status == 403 && !linking {
                    self.notice(r.error); // a ban: its reason and end
                } else if r.status != 499 && !(linking && self.signed_out(&r)) {
                    self.toast(r.error);
                }
            } else if r.str("status") == "signed_in" {
                self.cfg.token = r.str("token");
                self.cfg.username = r.str("username");
                self.cfg.id_name = r.str("id_name");
                self.cfg.offline = false;
                self.cfg.save();
                self.me_for = Some(self.cfg.token.clone());
                self.apply_discord(&r.body);
                self.apply_names(&r.body);
                self.stats_for = None;
                let user = self.cfg.username.clone();
                self.reset_key = r.str("reset");
                if self.reset_key.is_empty() {
                    self.view.page = "Play".into();
                    self.toast(format!("Signed in with Discord as {user}"));
                } else {
                    // A forgotten password: straight to setting a new one.
                    self.view.page = "Settings".into();
                    self.toast(format!("Signed in as {user}. Set a new password below"));
                }
            } else {
                self.apply_discord(&r.body);
                let name = self.view.discord_name.clone();
                self.toast(format!("Discord account {name} linked"));
            }
        }
        if let Some(r) = self.discord_unlink.take() {
            if r.ok() {
                self.apply_discord(&r.body);
                self.toast("Discord unlinked");
            } else if !self.signed_out(&r) {
                self.toast(r.error);
            }
        }
        self.view.discord_busy = self.discord.busy();
        self.view.discord_code = if self.view.discord_busy { self.discord_code.lock().unwrap().clone() } else { String::new() };
        self.view.discord_unlink_busy = self.discord_unlink.busy();
    }

    /// The username, the sign-up name and when the username may change again, from
    /// /api/me (or a sign-in or rename answer). A change made on the website shows here.
    fn apply_names(&mut self, body: &Value) {
        let mut changed = false;
        if let Some(name) = body["username"].as_str().filter(|n| !n.is_empty() && *n != self.cfg.username) {
            self.cfg.username = name.to_string();
            self.stats_for = None;
            changed = true;
        }
        if let Some(id) = body["id_name"].as_str().filter(|n| *n != self.cfg.id_name) {
            self.cfg.id_name = id.to_string();
            changed = true;
        }
        if changed {
            self.cfg.save();
        }
        self.view.next_rename = body["next_rename"].as_f64().unwrap_or(0.0);
    }

    /// The Discord link and password state from /api/me (or a Discord answer).
    fn apply_discord(&mut self, body: &Value) {
        let d = &body["discord"];
        self.view.discord_name = d["name"].as_str().unwrap_or("").to_string();
        self.view.discord_avatar = d["avatar"].as_str().unwrap_or("").to_string();
        self.view.has_password = body["has_password"].as_bool().unwrap_or(true);
    }

    // ------------------------------------------------------------ updates --

    #[cfg(rinkside_sparkle)]
    pub fn can_replace_bundle(&mut self) -> bool {
        !self.game_running() && !self.busy_with_game_files()
            && self.install.try_lock().is_ok_and(|install| !install.running)
    }

    /// Who looks at the HUT page (hut_page.rs).
    pub fn hut_visitor(&self) -> crate::hut_page::Visitor {
        crate::hut_page::Visitor {
            server: self.cfg.server.clone(),
            token: self.cfg.token.clone(),
            username: self.cfg.username.clone(),
            theme: self.cfg.theme.clone(),
        }
    }

    pub fn start_update(&mut self) {
        // A build with no server update channel never pulls the server's releases.
        if !updater::SERVER_UPDATES {
            self.update_note = updater::NO_SERVER_UPDATES.to_string();
            return;
        }
        // A Mac bundle must stay intact. Never run the loose-file updater on it.
        if !rinkside_core::GAME_RUNS_HERE || !updater::packaged_release(&self.exe_dir) || self.update.busy() || self.game_running() {
            return;
        }
        // An install reads the payload and a move or a game start uses the
        // install folder; and a self-update restart would cut them off.
        if self.install.lock().unwrap().running || self.moving.busy() || self.launch.busy() {
            return;
        }
        self.update_progress.store(0, Ordering::Relaxed);
        #[cfg(target_os = "macos")]
        {
            let server = self.cfg.server.clone();
            let app_dir = self.exe_dir.clone();
            self.update.run(move || updater::check_mac_release(&server, &app_dir));
        }
        #[cfg(not(target_os = "macos"))]
        {
            let (server, token) = (self.cfg.server.clone(), self.cfg.token.clone());
            let app_dir = self.exe_dir.clone();
            let install = (!self.cfg.install_dir.is_empty()).then(|| self.install_path());
            let progress = Arc::clone(&self.update_progress);
            self.update.run(move || {
                updater::run_update(&server, &app_dir, install.as_deref(), paths::config_dir().join("hashes.json"), &progress, &token)
            });
        }
    }

    fn finish_update(&mut self) {
        let Some(r) = self.update.take() else { return };
        match r {
            Err(e) => {
                self.update_note = format!("Update failed: {e}");
                let note = self.update_note.clone();
                self.toast(note);
            }
            Ok(u) => {
                if cfg!(target_os = "macos") {
                    self.update_note = if u.version == updater::release_version(&self.exe_dir) {
                        format!("Mac build matches RinkSide {}", u.version)
                    } else {
                        let notice = if cfg!(rinkside_sparkle) {
                            format!("The server lists RinkSide {}. Check for a compatible Mac update.", u.version)
                        } else {
                            format!("RinkSide {} is available. A new Mac build is required.", u.version)
                        };
                        self.toast(notice.clone());
                        notice
                    };
                    return;
                }
                self.update_note = if u.changed > 0 { format!("Updated to {}", u.version) } else { "Up to date".into() };
                if u.changed > 0 {
                    let note = self.update_note.clone();
                    self.toast(note);
                }
                if u.restart && launch::start_detached(&paths::self_path()).is_ok() {
                    self.quit = true; // the new launcher is starting
                }
            }
        }
    }

    // ---------------------------------------------------- rosters and art --

    pub fn start_art_sync(&mut self) {
        if (cfg!(target_os = "macos") && !self.cfg.installed()) || self.cfg.install_dir.is_empty() || !self.cfg.wants_art() || self.art.busy() {
            return;
        }
        let (server, install, options) = (self.cfg.server.clone(), self.install_path(), self.cfg.art_options());
        let progress = Arc::clone(&self.art_progress);
        progress.start(0);
        self.art.run(move || {
            mods::remove_mods(&install);
            packs::sync_art_packs(&server, &install, &options, &progress)
        });
    }

    fn finish_art_sync(&mut self) {
        match self.art.take() {
            Some(Err(e)) => self.toast(format!("Photos and logos not updated: {e}")),
            Some(Ok(())) if self.art_progress.total() > 0 => self.toast("Player photos and team logos are up to date"),
            _ => {}
        }
    }

    /// The rosters are the server's (online, everyone needs the same ones),
    /// unless the player picked the game's own for offline play.
    pub fn sync_rosters_now(&mut self) {
        if (cfg!(target_os = "macos") && !self.cfg.installed()) || self.cfg.install_dir.is_empty() || self.cfg.classic_rosters || self.roster.busy() {
            return;
        }
        let (server, install) = (self.cfg.server.clone(), self.install_path());
        let progress = Arc::clone(&self.roster_progress);
        progress.start(0);
        self.roster.run(move || {
            mods::remove_mods(&install);
            packs::sync_roster_pack(&server, &install, &progress)
        });
    }

    /// Brings the game folder in line with the roster and picture choices,
    /// once nothing else is writing there and the game is closed.
    fn apply_pack_choices(&mut self) {
        if self.cfg.install_dir.is_empty() {
            return;
        }
        if self.game_running() || self.busy_with_game_files() {
            self.packs_changed = true;
            return;
        }
        self.packs_changed = false;
        self.sync_roster_saves();
        let install = self.install_path();
        if self.cfg.classic_rosters {
            mods::remove_mods(&install);
            packs::remove_roster_pack(&install);
            self.remove_art_packs(install);
            return;
        }
        self.sync_rosters_now();
        if self.cfg.wants_art() {
            self.start_art_sync();
        } else {
            self.remove_art_packs(install);
        }
    }

    /// Only the picked roster save is in the game's saves: the others are taken out, so the
    /// game (which loads saved rosters itself) goes back to the rosters picked here.
    fn sync_roster_saves(&mut self) {
        if self.cfg.install_dir.is_empty() {
            return;
        }
        let picked = if self.cfg.classic_rosters { self.cfg.roster_mod.clone() } else { String::new() };
        let saves = self.cfg.save_dir();
        let list = self.mods().to_vec();
        for m in list.iter().filter(|m| !m.roster_saves.is_empty()) {
            if m.id == picked {
                if let Err(e) = install_roster_saves(&saves, m) {
                    self.toast(format!("Roster save: {e}"));
                }
            } else {
                let gone: usize = m.roster_saves.iter().map(|s| roster_saves::uninstall(&saves, s)).sum();
                if gone > 0 {
                    launcher_log::line(format!("rosters: took {} out of the game's saves", m.name));
                }
            }
        }
        // And any the launcher put in for a mod that's no longer in the library.
        let keep: Vec<PathBuf> = list.iter().filter(|m| m.id == picked).flat_map(|m| m.roster_saves.clone()).collect();
        let gone = roster_saves::uninstall_all_except(&saves, &keep);
        if gone > 0 {
            launcher_log::line(format!("rosters: took {gone} roster save(s) of removed mods out of the game's saves"));
        }
    }

    /// The picture packs' files (thousands) are removed on the art job's
    /// thread: on this one the window froze until they were gone.
    fn remove_art_packs(&mut self, install: PathBuf) {
        self.art_progress.start(0);
        self.art.run(move || {
            mods::remove_mods(&install);
            packs::remove_art_packs(&install);
            Ok(())
        });
    }

    // --------------------------------------------------------------- mods --

    /// The library, read again when something changed it; the saved order
    /// keeps up with it (new mods at the end, removed ones dropped).
    fn mods(&mut self) -> &[mods::ModInfo] {
        if self.mods_list.is_none() {
            let list = if self.cfg.install_dir.is_empty() { Vec::new() } else { mods::list_mods(&self.install_path()) };
            let before = self.cfg.mods.clone();
            self.cfg.mods.retain(|(id, _)| list.iter().any(|m| &m.id == id));
            for m in &list {
                if !self.cfg.mods.iter().any(|(id, _)| id == &m.id) {
                    self.cfg.mods.push((m.id.clone(), true));
                }
            }
            if !self.cfg.roster_mod.is_empty() && !list.iter().any(|m| m.id == self.cfg.roster_mod && (m.rosters || !m.roster_saves.is_empty())) {
                self.cfg.roster_mod.clear();
            }
            if before != self.cfg.mods {
                self.cfg.save();
            }
            self.mods_list = Some(list);
        }
        self.mods_list.as_deref().unwrap_or_default()
    }

    /// The switched-on mods in order, and the mod whose rosters are used ("" for none).
    fn mods_plan(&mut self) -> (Vec<String>, String) {
        self.mods();
        let mut enabled: Vec<String> = self.cfg.mods.iter().filter(|(_, on)| *on).map(|(id, _)| id.clone()).collect();
        // My music is a whole copy of the music (songs and their names): it goes last, so
        // another mod's music_musicboxdata.bin can't put old titles over its songs.
        if let Some(i) = enabled.iter().position(|id| id == music::MOD_ID) {
            let id = enabled.remove(i);
            enabled.push(id);
            if !self.cfg.install_dir.is_empty() {
                // Built on the other mods' music, so it changes only the player's songs.
                if let Err(e) = music::set_music_under(&self.install_path(), &enabled) {
                    launcher_log::line(format!("music: couldn't build My music on the mods' music: {e}"));
                }
                music::ensure_music_box(&self.install_path());
            }
        }
        let roster_mod = if self.cfg.classic_rosters { self.cfg.roster_mod.clone() } else { String::new() };
        (enabled, roster_mod)
    }

    /// The switched-on mods, first to last.
    fn enabled_mod_ids(&self) -> Vec<String> {
        self.cfg.mods.iter().filter(|(_, on)| *on).map(|(id, _)| id.clone()).collect()
    }

    fn mod_name(&mut self, id: &str) -> String {
        self.mods().iter().find(|m| m.id == id).map(|m| m.name.clone()).unwrap_or_else(|| id.to_string())
    }

    /// Mods change only while nothing else writes the game folder and the game is closed.
    fn mods_can_change(&mut self) -> bool {
        if self.cfg.install_dir.is_empty() {
            self.toast("Install the game first");
            return false;
        }
        if self.game_running() || self.busy_with_game_files() {
            self.toast("Close the game and wait for the downloads first");
            return false;
        }
        true
    }

    /// Copies a folder the player picked into the library (`rosters_only`: a roster they load).
    fn add_mod(&mut self, from: PathBuf, rosters_only: bool) {
        if !self.mods_can_change() {
            return;
        }
        let (install, saves) = (self.install_path(), self.cfg.save_dir());
        self.mods_job.run(move || {
            let id = mods::import_mod(&from, &install, rosters_only)?;
            if !rosters_only {
                return Ok(format!("mod:{id}"));
            }
            // A roster folder: its db files become the rosters in use, its roster saves go to the saves.
            let info = mods::read_mod(&mods::library_dir(&install).join(&id)).ok_or("the roster went missing")?;
            let note = if info.roster_saves.is_empty() { String::new() } else { install_roster_saves(&saves, &info)? };
            Ok(if info.rosters { format!("roster:{id}\n{note}") } else { note })
        });
    }

    /// Brings a roster save (a file the player picked) into the library as rosters of its
    /// own, puts it in the game's saves and picks it; then asks for its name.
    fn add_roster_save(&mut self, file: PathBuf) {
        if !self.mods_can_change() {
            return;
        }
        let (install, saves) = (self.install_path(), self.cfg.save_dir());
        self.mods_job.run(move || {
            let name = match roster_saves::save_name(&file) {
                n if n.is_empty() || n.starts_with("ROSTER ") => "Imported roster".to_string(),
                n => n,
            };
            let id = mods::import_roster_save(&file, &install, &name)?;
            let info = mods::read_mod(&mods::library_dir(&install).join(&id)).ok_or("the roster went missing")?;
            let note = install_roster_saves(&saves, &info)?;
            Ok(format!("rosternew:{id}\n{note}"))
        });
    }

    /// Puts a mod's roster saves into the game's saves.
    fn add_mod_roster_saves(&mut self, id: String) {
        let Some(info) = self.mods().iter().find(|m| m.id == id).cloned() else { return };
        if info.roster_saves.is_empty() || !self.mods_can_change() {
            return;
        }
        let saves = self.cfg.save_dir();
        self.mods_job.run(move || install_roster_saves(&saves, &info));
    }

    fn finish_mods_job(&mut self) {
        let Some(r) = self.mods_job.take() else { return };
        self.mods_list = None;
        match r {
            Ok(done) => {
                if let Some(rest) = done.strip_prefix("rosternew:") {
                    // A roster save just added: picked, and its name asked for.
                    let (id, note) = rest.split_once('\n').unwrap_or((rest, ""));
                    let (id, note) = (id.to_string(), note.to_string());
                    self.mods_list = None;
                    self.use_roster_mod(id.clone());
                    self.view.rename_prompt = id;
                    if !note.is_empty() {
                        self.toast(note);
                    }
                } else if let Some(rest) = done.strip_prefix("roster:") {
                    // A roster the player loaded: used from now on (offline).
                    let (id, note) = rest.split_once('\n').unwrap_or((rest, ""));
                    let (id, note) = (id.to_string(), note.to_string());
                    self.use_roster_mod(id);
                    if !note.is_empty() {
                        self.toast(note);
                    }
                } else if let Some(id) = done.strip_prefix("mod:") {
                    let name = self.mod_name(id);
                    self.toast(format!("Added {name} - it's on, and goes into the game when you press Play"));
                } else if !done.is_empty() {
                    self.toast(done);
                }
            }
            Err(e) => self.toast(e),
        }
    }

    /// The rosters of mod `id` instead of the server's (offline only, like the game's own).
    fn use_roster_mod(&mut self, id: String) {
        let name = self.mod_name(&id);
        self.cfg.roster_mod = id;
        self.cfg.classic_rosters = true;
        self.cfg.save();
        self.apply_pack_choices();
        let current = self.cfg.roster_mod.clone();
        let info = self.mods().iter().find(|m| m.id == current).cloned();
        match info {
            // A roster save: into the game's saves (again, if it was taken out), to load in the game.
            Some(info) if !info.roster_saves.is_empty() && !self.mods_job.busy() => {
                let saves = self.cfg.save_dir();
                self.mods_job.run(move || {
                    install_roster_saves(&saves, &info)?;
                    Ok(format!("Using {} - offline only. In the game, load \"{}\" from your saved rosters", info.name, info.name))
                });
            }
            _ => self.toast(format!("Using the {name} rosters - offline only")),
        }
    }

    /// Gives a mod (or roster save) the name the launcher shows, and the game for a roster save.
    fn rename_mod(&mut self, id: String, name: String) {
        let name = name.trim().to_string();
        self.view.rename_prompt.clear();
        if name.is_empty() || !self.mods_can_change() {
            return;
        }
        let info = self.mods().iter().find(|m| m.id == id).cloned();
        let (install, saves) = (self.install_path(), self.cfg.save_dir());
        self.mods_job.run(move || {
            mods::rename_mod(&install, &id, &name)?;
            if let Some(mut info) = info.filter(|i| !i.roster_saves.is_empty()) {
                info.name = name.clone();
                let _ = install_roster_saves(&saves, &info);
            }
            Ok(format!("Renamed to {name}"))
        });
    }

    fn move_mod(&mut self, id: &str, by: i32) {
        let Some(i) = self.cfg.mods.iter().position(|(m, _)| m == id) else { return };
        let j = i as i32 + by;
        if j < 0 || j as usize >= self.cfg.mods.len() {
            return;
        }
        self.cfg.mods.swap(i, j as usize);
        self.cfg.save();
    }

    /// What the Mods page shows: the library in load order.
    fn mods_view(&mut self) -> Vec<crate::view::ModRow> {
        let list = self.mods().to_vec();
        let roster = if self.cfg.classic_rosters { self.cfg.roster_mod.clone() } else { String::new() };
        self.cfg
            .mods
            .iter()
            .filter_map(|(id, on)| {
                let m = list.iter().find(|m| &m.id == id)?;
                Some(crate::view::ModRow {
                    id: m.id.clone(),
                    name: m.name.clone(),
                    version: m.version.clone(),
                    author: m.author.clone(),
                    description: m.description.clone(),
                    files: m.files as i32,
                    tags: m.tags.clone(),
                    on: *on,
                    has_rosters: m.rosters,
                    rosters_in_use: m.id == roster,
                    roster_saves: m.roster_saves.len() as i32,
                })
            })
            .collect()
    }

    // -------------------------------------------------------------- music --

    fn music_tools(&self) -> PathBuf {
        paths::config_dir().join("tools")
    }

    /// EA's Sound eXchange: the one in the launcher's tools folder, else one the player chose (Windows only).
    fn find_sx(&self) -> Option<PathBuf> {
        if !cfg!(windows) {
            return None;
        }
        let here = self.exe_dir.join("tools").join("sx").join("sx.exe");
        if here.is_file() {
            return Some(here);
        }
        Some(PathBuf::from(&self.cfg.sx_path)).filter(|p| !self.cfg.sx_path.is_empty() && p.is_file())
    }

    /// Finds vgmstream (the launcher's tools folder, the PATH, the downloaded one) or downloads it.
    fn vgmstream_finder(&self) -> impl Fn(bool) -> Result<PathBuf, String> + Send + 'static {
        let (bundled, tools) = (self.exe_dir.join("tools"), self.music_tools());
        move |allow_download| {
            music::find_vgmstream(&bundled)
                .or_else(|| music::find_vgmstream(&tools))
                .map(Ok)
                .unwrap_or_else(|| {
                    if allow_download {
                        music::fetch_vgmstream(&tools)
                    } else {
                        Err("no local decoder for volume matching".into())
                    }
                })
        }
    }

    /// A new file to decode a preview into (a new name each time, so the window reloads it).
    fn next_preview(&mut self) -> PathBuf {
        self.preview_n += 1;
        let dir = paths::config_dir().join("music-preview");
        // Earlier previews go; the one playing may still be open on Windows (then it stays).
        if let Ok(entries) = std::fs::read_dir(&dir) {
            for e in entries.flatten() {
                // The staged song's own .wav stays while it's staged.
                if !e.file_name().to_string_lossy().starts_with("source-") {
                    let _ = std::fs::remove_file(e.path());
                }
            }
        }
        dir.join(format!("preview-{}-{}.wav", std::process::id(), self.preview_n))
    }

    fn music_can_change(&mut self) -> bool {
        if self.cfg.install_dir.is_empty() {
            self.toast("Install the game first");
            return false;
        }
        if self.game_running() || self.busy_with_game_files() {
            self.toast("Close the game and wait for the downloads first");
            return false;
        }
        true
    }

    fn read_music(&mut self) {
        if self.cfg.install_dir.is_empty() || self.busy_with_game_files() {
            return;
        }
        self.music_read = true;
        let running = self.game_running();
        let (install, under) = (self.install_path(), self.enabled_mod_ids());
        self.music_job.run(move || {
            // Never pull the active bank out from under a running game.
            if running {
                return music::list_slots(&install).map(MusicDone::Slots);
            }
            mods::remove_mods(&install);
            if let Err(e) = music::set_music_under(&install, &under) {
                launcher_log::line(format!("music: couldn't build My music on the mods' music: {e}"));
            }
            music::list_slots(&install).map(MusicDone::Slots)
        });
    }

    /// Plays slot `index` (`disc`: the disc's song in it).
    fn play_slot(&mut self, index: usize, disc: bool) {
        if self.cfg.install_dir.is_empty() || self.music_job.busy() {
            return;
        }
        let (install, vgm, out) = (self.install_path(), self.vgmstream_finder(), self.next_preview());
        let label = self
            .view
            .music_slots
            .get(index)
            .map(|s| if disc { format!("{} (RinkSide's)", s.base_song) } else { s.song.clone() })
            .unwrap_or_default();
        self.view.music_status = "Getting the song ready to play...".into();
        self.music_job.run(move || {
            let sps = out.with_extension("sps");
            music::extract_slot(&install, index, disc, &sps)?;
            music::decode(|| vgm(true), &sps, &out)?;
            let _ = std::fs::remove_file(&sps);
            Ok(MusicDone::Preview(out, label))
        });
    }

    /// Reads the picked song (a .wav, or a converted .sps) to trim and play, and how
    /// loud the song it replaces is, to match it.
    fn stage_song(&mut self, file: PathBuf) {
        if self.music_targets.is_empty() || !self.music_can_change() {
            return;
        }
        let is_wav = file.extension().map(|e| e.eq_ignore_ascii_case("wav")).unwrap_or(false);
        self.drop_staged();
        let name = file
            .file_stem()
            .map(|s| s.to_string_lossy().replace("_converted", ""))
            .unwrap_or_default();
        let (install, vgm, out) = (self.install_path(), self.vgmstream_finder(), self.next_preview());
        let slots = self.music_targets.clone();
        self.view.music_status = format!("Reading {name}...");
        self.music_job.run(move || {
            let dir = out.parent().unwrap().to_path_buf();
            let n = out.file_stem().unwrap().to_string_lossy().replace("preview-", "");
            let src = dir.join(format!("source-{n}.wav"));
            let mut sps = None;
            if is_wav {
                // Any .wav (24-bit, float ...) to plain 16-bit, which also checks it reads.
                music::edit_wav(&file, &src, 0.0, 0.0, 0.0)?;
            } else {
                let copy = dir.join(format!("source-{n}.sps"));
                std::fs::copy(&file, &copy).map_err(|e| format!("can't read {}: {e}", file.display()))?;
                music::decode(|| vgm(true), &copy, &src)?;
                sps = Some(copy);
            }
            let loud = music::measure_wav(&src)?;
            // The song in the first slot now, to match its volume.
            let replaced = (|| {
                let old = dir.join(format!("old-{n}.sps"));
                let old_wav = dir.join(format!("old-{n}.wav"));
                mods::remove_mods(&install);
                music::extract_slot(&install, slots[0], false, &old).ok()?;
                // An optional comparison should never hold up a WAV import for a download.
                let l = music::decode(|| vgm(false), &old, &old_wav).and_then(|_| music::measure_wav(&old_wav)).ok();
                let _ = std::fs::remove_file(&old);
                let _ = std::fs::remove_file(&old_wav);
                l
            })();
            Ok(MusicDone::Staged(StagedSong { src, sps, name, slots }, loud, replaced))
        });
    }

    /// Forgets the staged song and its files.
    fn drop_staged(&mut self) {
        if let Some(st) = self.music_staged.take() {
            let _ = std::fs::remove_file(&st.src);
            if let Some(sps) = &st.sps {
                let _ = std::fs::remove_file(sps);
            }
        }
        self.view.music_edit = Default::default();
    }

    /// The staged song, trimmed and turned up or down, as a game stream (.sps bytes).
    /// Sound eXchange is optional. Without it, use the game's streamed PCM format.
    fn render_staged(st: &StagedSong, edit: SongEdit, seconds: f64, sx: Option<&Path>, work: &Path) -> Result<Vec<u8>, String> {
        if let (Some(sps), true) = (&st.sps, edit.unchanged(seconds)) {
            return std::fs::read(sps).map_err(|e| e.to_string());
        }
        let wav = work.with_extension("edit.wav");
        music::edit_wav(&st.src, &wav, edit.start, edit.end, edit.gain)?;
        let r = match sx {
            Some(sx) => music::encode_wav(sx, &wav, &work.with_extension("sx")).or_else(|e| {
                launcher_log::line(format!("music: {e}. Using uncompressed PCM instead."));
                music::encode_pcm_sps(&wav)
            }),
            None => music::encode_pcm_sps(&wav),
        };
        let _ = std::fs::remove_file(&wav);
        r
    }

    /// Plays the staged song as it will sound in the game, with its trim and volume.
    fn listen_staged(&mut self, edit: SongEdit) {
        let Some(st) = self.music_staged.clone() else { return };
        if self.music_job.busy() {
            return;
        }
        let (sx, vgm, out, seconds) = (self.find_sx(), self.vgmstream_finder(), self.next_preview(), self.view.music_edit.seconds);
        self.view.music_status = "Getting it ready to play...".into();
        self.music_job.run(move || {
            let label = format!("{} (as it will sound in the game)", st.name);
            if sx.is_none() {
                // The PCM encoder stores these samples losslessly.
                music::edit_wav(&st.src, &out, edit.start, edit.end, edit.gain)?;
                return Ok(MusicDone::Preview(out, label));
            }
            let data = Self::render_staged(&st, edit, seconds, sx.as_deref(), &out.with_extension("work"))?;
            let sps = out.with_extension("sps");
            std::fs::write(&sps, data).map_err(|e| e.to_string())?;
            music::decode(|| vgm(true), &sps, &out)?;
            let _ = std::fs::remove_file(&sps);
            Ok(MusicDone::Preview(out, label))
        });
    }

    /// Puts the staged song in its slots, trimmed, with its volume, title and artist.
    fn put_in_staged(&mut self, edit: SongEdit, title: String, artist: String) {
        let Some(st) = self.music_staged.clone() else { return };
        if !self.music_can_change() {
            return;
        }
        let (install, sx, work, seconds) = (self.install_path(), self.find_sx(), self.next_preview(), self.view.music_edit.seconds);
        let under = self.enabled_mod_ids();
        self.view.music_status = "Writing the game's music...".into();
        self.music_job.run(move || {
            let data = Self::render_staged(&st, edit, seconds, sx.as_deref(), &work.with_extension("work"))?;
            let song = music::NewSong { data: data.into(), title: title.trim().to_string(), artist: artist.trim().to_string() };
            let shown = if song.title.is_empty() { st.name.clone() } else { song.title.clone() };
            let changes: BTreeMap<usize, music::Replacement> = st.slots.iter().map(|&i| (i, Some(song.clone()))).collect();
            mods::remove_mods(&install);
            music::set_music_under(&install, &under)?;
            music::replace_slots(&install, &changes)?;
            Ok(MusicDone::Written(format!("{shown} is in the game"), music::list_slots(&install)?))
        });
    }

    /// RinkSide's songs back into `slots`.
    fn restore_songs(&mut self, slots: Vec<usize>) {
        if !self.music_can_change() {
            return;
        }
        let (install, under) = (self.install_path(), self.enabled_mod_ids());
        self.view.music_status = "Writing the game's music...".into();
        self.music_job.run(move || {
            let changes: BTreeMap<usize, music::Replacement> = slots.iter().map(|&i| (i, None)).collect();
            mods::remove_mods(&install);
            music::set_music_under(&install, &under)?;
            music::replace_slots(&install, &changes)?;
            Ok(MusicDone::Written("Back to RinkSide's song".into(), music::list_slots(&install)?))
        });
    }

    fn finish_music(&mut self) {
        let Some(r) = self.music_job.take() else { return };
        self.view.music_status.clear();
        match r {
            Ok(MusicDone::Slots(slots)) => {
                self.view.music_slots = slots;
                self.view.music_error.clear();
            }
            Ok(MusicDone::Preview(wav, label)) => {
                self.view.music_preview = wav.to_string_lossy().into_owned();
                self.view.music_preview_label = label;
            }
            Ok(MusicDone::Staged(st, loud, replaced)) => {
                self.view.music_preview = st.src.to_string_lossy().into_owned();
                self.view.music_preview_label = format!("{} (not in the game yet)", st.name);
                // To sound as loud as the song it replaces, within reason and without clipping much.
                let suggest = replaced
                    .map(|r| (r.rms_db - loud.rms_db).clamp(-12.0, 12.0).min(-loud.peak_db + 3.0))
                    .map(|g| (g * 2.0).round() / 2.0)
                    .unwrap_or(0.0);
                self.view.music_edit = crate::view::MusicEdit {
                    name: st.name.clone(),
                    slots: st.slots.clone(),
                    src: st.src.to_string_lossy().into_owned(),
                    seconds: loud.seconds,
                    suggest_gain: suggest,
                    loudness_note: match replaced {
                        Some(r) if (r.rms_db - loud.rms_db).abs() >= 1.0 => format!(
                            "Your song is {:.0} dB {} than the song it replaces",
                            (r.rms_db - loud.rms_db).abs(),
                            if loud.rms_db < r.rms_db { "quieter" } else { "louder" }
                        ),
                        Some(_) => "Your song is about as loud as the song it replaces".into(),
                        None => String::new(),
                    },
                };
                self.music_staged = Some(st);
            }
            Ok(MusicDone::Written(note, slots)) => {
                self.view.music_slots = slots;
                self.mods_list = None; // the "My music" mod came or went
                self.drop_staged();
                self.view.music_preview.clear();
                self.toast(note);
            }
            Err(e) => {
                if self.view.music_slots.is_empty() {
                    self.view.music_error = e.clone();
                }
                self.toast(format!("Music: {e}"));
            }
        }
    }

    /// Opens the system's file picker for one kind of file; the choice lands in `picked`.
    fn pick_file(&self, kind: &'static str, title: &str, filter: &str, exts: &[&str]) {
        if self.test_pick(kind) {
            return;
        }
        let Some(h) = &self.handle else { return };
        let mut dialog = h.dialog().file().set_title(title).add_filter(filter, exts);
        if let Some(w) = h.get_webview_window("main") {
            dialog = dialog.set_parent(&w);
        }
        let slot = Arc::clone(&self.picked);
        dialog.pick_file(move |p: Option<FilePath>| {
            if let Some(path) = p.and_then(|p| p.into_path().ok()) {
                *slot.lock().unwrap() = Some((kind.to_string(), path));
            }
        });
    }

    // ------------------------------------------------------------ install --

    /// Downloads, an update or a move write into the game folder.
    fn busy_with_game_files(&self) -> bool {
        self.art.busy()
            || self.roster.busy()
            || self.launch.busy()
            || self.moving.busy()
            || self.update.busy()
            || self.mods_job.busy()
            || self.graphics_mod_job.busy()
            || self.music_job.busy()
    }

    /// Moves the game into the folder the player picked (mover::target_for).
    fn start_move(&mut self, chosen: &Path) {
        if cfg!(target_os = "macos") {
            self.toast("Select an existing installation in Install instead.");
            return;
        }
        if self.cfg.install_dir.is_empty() || self.game_running() || self.busy_with_game_files() {
            return;
        }
        let from = self.install_path();
        if self.exe_dir.starts_with(&from) {
            self.toast("RinkSide is inside the game folder; move it with File Explorer instead");
            return;
        }
        let to = mover::target_for(&from, chosen);
        let (done, total) = (Arc::clone(&self.move_done), Arc::clone(&self.move_total));
        self.moving.run(move || mover::move_install(&from, &to, &done, &total));
    }

    fn start_install(&mut self, iso: String, dir: String) {
        if !game_runs_here() {
            self.toast("Installing NHL Legacy on a Mac is coming soon");
            return;
        }
        if cfg!(target_os = "macos") && (self.game_running() || self.busy_with_game_files()) {
            self.toast("Close the game and wait for downloads to finish before installing");
            return;
        }
        if self.update.busy() {
            self.toast("Wait for the update to finish, then install");
            return;
        }
        self.install_failure.clear();
        let builder = self.exe_dir.join(paths::builder_name());
        installer::start(&self.install, builder, iso, dir, self.cfg.runner.clone());
    }

    fn finish_install(&mut self) {
        let (finished, code, error) = {
            let mut s = self.install.lock().unwrap();
            let f = std::mem::take(&mut s.finished);
            (f, s.exit_code, s.error.clone())
        };
        if !finished {
            return;
        }
        let install_to = self.view.install_to.clone();
        if code == 0 && paths::complete_install(Path::new(&install_to)) {
            self.cfg.install_dir = install_to;
            self.cfg.last_iso = self.view.iso_path.clone();
            self.cfg.save();
            self.toast("Installed. Checking for the latest rosters…");
            self.view.page = "Play".into();
            self.sync_rosters_now();
            self.start_art_sync();
        } else {
            self.install_failure = if !error.is_empty() {
                error
            } else if code == 0 && cfg!(target_os = "macos") {
                "The installation is incomplete. Choose a new empty folder and try again.".into()
            } else if code == 0 {
                format!("the install finished but {} isn't in that folder", paths::GAME_EXE)
            } else {
                format!("the installer stopped (code {code})")
            };
        }
    }

    // --------------------------------------------------------------- play --

    /// Play online (the RinkSide server, an account) or Play offline (the
    /// game on its own: no account, no server needed). Both bring the rosters
    /// and pictures up to date first when the server can be reached; offline,
    /// the game starts either way.
    fn start_game(&mut self, online: bool) {
        if !game_runs_here() {
            self.toast("This Mac game requires Apple Silicon.");
            return;
        }
        if let Some(feature) = missing_cpu_feature() {
            self.toast(format!(
                "This PC's processor lacks {feature}, which RinkSide needs (Intel Haswell, AMD Excavator or newer)."
            ));
            return;
        }
        // The startup syncs write the same files, and an update the game's
        // program: Play waits for them.
        if self.busy_with_game_files() || self.game_running() {
            return;
        }
        // Every start first makes sure the game has a Visual C++ runtime: Windows' own when
        // it's recent enough (nothing downloaded), else the release's, into the game folder.
        let (server, install, update_token) = (self.cfg.server.clone(), self.install_path(), self.cfg.token.clone());
        self.launch_classic = self.cfg.classic_rosters;
        self.sync_roster_saves();
        let (enabled, roster_mod) = self.mods_plan();
        if self.cfg.classic_rosters {
            self.launch_online = false;
            self.launch.run(move || {
                graphics_mod::keep(&install);
                let enabled: Vec<&str> = enabled.iter().map(String::as_str).collect();
                LaunchPrep {
                    runtime: updater::ensure_vc_runtime(&server, &install, &update_token),
                    mods: mods::apply_mods(&install, &mods::Plan { enabled, roster_mod: &roster_mod }),
                    ..LaunchPrep::new()
                }
            });
            return;
        }
        if online && self.cfg.token.is_empty() {
            self.view.page = "Account".into();
            return;
        }
        let mut env = launch::game_env(&self.cfg);
        if online {
            let host = self.cfg.server_host();
            env.insert("NHL_ONLINE".into(), "1".into());
            env.insert("NHL_ONLINE_SERVER".into(), host.clone());
            env.insert("NHL_ONLINE_TUNNEL".into(), format!("{host}:47801"));
            // The game shows when a newer release is out (online is only for the newest).
            env.insert("NHL_RINKSIDE_VERSION".into(), updater::release_version(&self.exe_dir));
            env.insert("NHL_RINKSIDE_PLATFORM".into(), (rinkside_core::PLATFORM).into());
        }
        self.launch_env = env;
        self.launch_online = online;
        let token = if online { self.cfg.token.clone() } else { String::new() };
        let (art, options) = (self.cfg.wants_art(), self.cfg.art_options());
        // Online is only for the newest release (everyone in a game runs the same build).
        let version = updater::release_version(&self.exe_dir);
        let platform = rinkside_core::PLATFORM;
        let (pictures, rosters) = (Arc::clone(&self.art_progress), Arc::clone(&self.roster_progress));
        pictures.start(0);
        rosters.start(0);
        self.launch.run(move || {
            let mut prep = LaunchPrep::new();
            prep.runtime = updater::ensure_vc_runtime(&server, &install, &update_token);
            // The syncs see only the packs' own files; mods go on top after them.
            mods::remove_mods(&install);
            graphics_mod::keep(&install);
            // Every game starts with the server's rosters, and its pictures
            // unless turned off (only what changed is downloaded).
            if art {
                if let Err(e) = packs::sync_art_packs(&server, &install, &options, &pictures) {
                    prep.art_error = e;
                }
            }
            match packs::sync_roster_pack(&server, &install, &rosters) {
                Ok(updated) => prep.updated = updated,
                Err(e) => prep.result.error = e,
            }
            let enabled: Vec<&str> = enabled.iter().map(String::as_str).collect();
            prep.mods = mods::apply_mods(&install, &mods::Plan { enabled, roster_mod: "" });
            // Online, the game proves the account with a game ticket (tunnel, Blaze sign-in).
            if !token.is_empty() {
                let body = json!({"version": version, "platform": platform});
                let t = http::request("POST", &server, "/api/game-ticket", Body::Json(&body), &token);
                if t.status == 401 {
                    prep.result = t;
                    return prep;
                }
                if t.status == 403 {
                    prep.refused = t.error.clone();
                    return prep;
                }
                if t.status == 426 {
                    prep.outdated = t.str("error");
                    if prep.outdated.is_empty() {
                        prep.outdated = "A new RinkSide is out: update to play online".into();
                    }
                    return prep;
                }
                if t.ok() {
                    prep.ticket = t.str("ticket");
                }
            }
            prep
        });
    }

    /// The game's own rosters: no syncs, no server (online needs the server's rosters).
    fn start_game_classic(&mut self) {
        match self.spawn_game(&launch::game_env(&self.cfg)) {
            Ok(child) => {
                self.game_spawned(child);
                let rosters = match self.cfg.roster_mod.clone() {
                    id if id.is_empty() => "the game's own 2014-15 rosters".to_string(),
                    id => format!("custom rosters from {}", self.mod_name(&id)),
                };
                self.toast(format!("Game started offline with {rosters}"));
            }
            Err(e) => self.toast(e),
        }
    }

    fn spawn_game(&mut self, env: &BTreeMap<String, String>) -> Result<Child, String> {
        self.sync_pad_remap();
        // The start itself stays launch::start_game; on Windows the same launch is kept for a
        // diagnostic retry if Windows stops the game while loading its DLLs.
        let child = launch::start_game(&self.cfg, env)?;
        #[cfg(windows)]
        {
            self.game_launch = Some(rinkside_core::launch_diagnosis::LaunchSpec::new(&self.cfg, env));
        }
        Ok(child)
    }

    fn game_spawned(&mut self, child: Child) {
        launcher_log::line(format!("game started: {} (pid {})", self.cfg.game_path().display(), child.id()));
        self.game = Some(child);
        self.game_started = Some(Instant::now());
    }

    /// Logs how the game ended. A game Windows couldn't start (0xC0000142: a DLL failed to
    /// load) writes no log and no crash report, so this line is the only trace of it: the
    /// notice points at "Report a problem", which sends it.
    fn note_game_exit(&mut self) {
        #[cfg(windows)]
        if let Some(result) = self.diagnosis.take() {
            self.diagnosing = false;
            // A detached retry is monitored, but never diagnosed recursively.
            if let Some(child) = result.child { self.game_spawned(child); }
            self.toast(result.notice);
            if std::mem::take(&mut self.report_after_diagnosis) { self.report_problem(); }
        }
        if self.game_started.is_none() {
            return;
        }
        let Some(status) = self.game.as_mut().and_then(|c| c.try_wait().ok().flatten()) else { return };
        let ran = self.game_started.take().map(|t| t.elapsed()).unwrap_or_default();
        if let Some(secs) = playtime::session_seconds(ran, status.code()) {
            self.playtime.add(Duration::from_secs(secs), SystemTime::now());
            self.playtime.save(&playtime::path());
        }
        let Some(code) = status.code() else {
            launcher_log::line(format!("game ended after {:.1} s: {status}", ran.as_secs_f32()));
            return;
        };
        let code = code as u32;
        let meaning = launcher_log::exit_code_text(code).unwrap_or("");
        launcher_log::line(format!("game ended after {:.1} s with code {code:#010X} {meaning}", ran.as_secs_f32()));
        if launcher_log::is_startup_failure(code) {
            launcher_log::line(format!(
                "runtime DLLs ({}):
{}",
                launcher_log::os_version(),
                launcher_log::runtime_dlls(&self.install_path())
            ));
            #[cfg(windows)]
            if matches!(code, 0xC000_0142 | 0xC000_0135) {
                if let Some(spec) = self.game_launch.take() {
                    self.diagnosing = true;
                    self.diagnosis.run(move || spec.diagnose(code));
                    self.toast("The game couldn't start. Checking which DLL failed (up to 15 seconds)...");
                    return;
                }
            }
            self.toast(format!(
                "The game couldn't start (error {code:#010X}: {}). Press Report a problem to send the details.",
                meaning.split(": ").nth(1).unwrap_or("Windows couldn't load it")
            ));
        }
    }

    /// Adds the time played before the launcher counted it, once: read from the game's logs
    /// on a thread, as there can be hundreds. A game started meanwhile is left to the counter.
    fn count_playtime_logs(&mut self) {
        if let Some(logs) = self.playtime_logs.take() {
            self.playtime.add_logs(&logs, SystemTime::now());
            self.playtime.save(&playtime::path());
            launcher_log::line(format!("time played: {} game logs read, now {}", logs.len(), playtime::format_hours(self.playtime.seconds)));
        }
        if self.playtime.logs || self.playtime_logs.busy() || !self.cfg.installed() || self.game_started.is_some() {
            return;
        }
        #[cfg(target_os = "macos")]
        let dirs = rinkside_core::macos::game_log_dirs();
        #[cfg(not(target_os = "macos"))]
        let dirs = vec![self.install_path().join("logs")];
        let now = SystemTime::now();
        self.playtime_logs.run(move || playtime::from_logs(&dirs, now));
    }

    /// Adds the time the running game has played so far and saves it: the launcher is
    /// closing and the game keeps running without it.
    pub fn flush_playtime(&mut self) {
        if let Some(t) = self.game_started.take() {
            self.playtime.add(t.elapsed(), SystemTime::now());
            self.playtime.save(&playtime::path());
        }
    }

    fn finish_game_start(&mut self) {
        let Some(prep) = self.launch.take() else { return };
        match &prep.runtime {
            Ok(0) => {}
            Ok(n) => launcher_log::line(format!("downloaded {n} Visual C++ runtime DLLs into the game folder")),
            // Started anyway: an older runtime Windows has may still do.
            Err(e) => launcher_log::line(format!("couldn't download the Visual C++ runtime: {e}")),
        }
        match &prep.mods {
            Ok(0) => {}
            Ok(n) => launcher_log::line(format!("mods: {n} files laid into the game")),
            Err(e) => {
                // Not started: the player expects their mods.
                self.toast(format!("Mods couldn't be applied: {e}"));
                return;
            }
        }
        if self.launch_classic {
            self.start_game_classic();
            return;
        }
        if self.launch_online && self.signed_out(&prep.result) {
            self.toast("Sign in again to play online");
            return;
        }
        if self.launch_online && !prep.refused.is_empty() {
            // Not started: a ban (with its reason and end) or a launcher too old for the server.
            self.notice(prep.refused);
            return;
        }
        if !prep.outdated.is_empty() {
            if !updater::SERVER_UPDATES {
                self.toast(updater::NO_SERVER_UPDATES.to_string());
                return;
            }
            // Not started: the game couldn't sign in online. Bring the release up to date.
            let note = if !cfg!(target_os = "macos") && updater::packaged_release(&self.exe_dir) {
                format!("{} - updating now", prep.outdated)
            } else {
                prep.outdated
            };
            self.toast(note);
            self.start_update();
            return;
        }
        if !prep.ticket.is_empty() {
            self.launch_env.insert("NHL_ONLINE_TICKET".into(), prep.ticket);
        }
        let note = if !prep.result.error.is_empty() {
            // Offline with no connection: the rosters already installed are used.
            if self.launch_online {
                format!(" (rosters not updated: {})", prep.result.error)
            } else {
                " with the rosters you have (couldn't reach the server to update them)".into()
            }
        } else if !prep.art_error.is_empty() {
            format!(" (photos and logos not updated: {})", prep.art_error)
        } else if prep.updated {
            " with the latest rosters".into()
        } else {
            String::new()
        };
        let online = self.launch_online;
        match self.spawn_game(&self.launch_env.clone()) {
            Ok(child) => {
                self.game_spawned(child);
                if online {
                    self.toast(format!("Game started{note} - go to Online Versus"));
                } else {
                    self.toast(format!("Game started offline{note}"));
                }
            }
            Err(e) => self.toast(e),
        }
    }

    /// The newest game log, for "Report a problem".
    #[cfg(target_os = "macos")]
    fn newest_game_log(&self) -> Option<PathBuf> {
        rinkside_core::macos::newest_game_log(&self.cfg)
    }

    #[cfg(not(target_os = "macos"))]
    fn newest_game_log(&self) -> Option<PathBuf> {
        std::fs::read_dir(self.install_path().join("logs"))
            .ok()?
            .flatten()
            .filter(|e| e.path().extension().map(|x| x == "log").unwrap_or(false))
            .filter_map(|e| Some((e.metadata().ok()?.modified().ok()?, e.path())))
            .max_by_key(|(t, _)| *t)
            .map(|(_, p)| p)
    }

    /// Sends the oldest unsent crash report the game wrote (with the end of the log of the
    /// session that crashed); marks it sent (".sent") once the server has it. One at a time:
    /// the next goes on the next tick.
    fn upload_crash_reports(&mut self) {
        self.note_game_exit();
        let running = self.game_running();
        if self.game_was_running && !running {
            self.crash_scan = true;
            self.banners_at = None; // games were played: maybe a banner earned
        }
        self.game_was_running = running;
        if let Some((path, r)) = self.crash_upload.take() {
            if r.ok() {
                let mut sent = path.clone().into_os_string();
                sent.push(".sent");
                let _ = std::fs::rename(&path, sent);
                self.crash_scan = true; // more waiting?
                // crash_<time>_hang.txt: the game's freeze report (shared/diagnostics/hang_watchdog.cpp).
                let froze = path.file_name().map(|n| n.to_string_lossy().contains("_hang")).unwrap_or(false);
                self.toast(if froze {
                    "The game froze - a report was sent to the developers"
                } else {
                    "The game crashed - a crash report was sent to the developers"
                });
            } else {
                let _ = self.signed_out(&r);
            }
        }
        if !self.crash_scan || running || self.crash_upload.busy() || self.cfg.token.is_empty() || !self.cfg.installed() {
            return;
        }
        self.crash_scan = false;
        let logs = self.install_path().join("logs");
        let Ok(dir) = std::fs::read_dir(&logs) else { return };
        let mut crashes: Vec<PathBuf> = dir
            .flatten()
            .map(|e| e.path())
            .filter(|p| {
                let name = p.file_name().unwrap_or_default().to_string_lossy();
                name.starts_with("crash_") && name.ends_with(".txt")
            })
            .collect();
        crashes.sort(); // crash_<UTC yyyymmdd-hhmmss>.txt: oldest first
        let Some(crash) = crashes.into_iter().next() else { return };
        let Ok(report) = std::fs::read(&crash) else { return };
        let crashed_at = std::fs::metadata(&crash).and_then(|m| m.modified()).ok();
        // The session's own log: the newest one CREATED before the crash. Not the last-written
        // time: the crashing game keeps logging for several seconds after it writes the crash
        // file (1emil 2026-11-09: ~8 s), so its log was skipped and an older session's sent.
        let log = std::fs::read_dir(&logs).ok().and_then(|d| {
            d.flatten()
                .filter(|e| e.path().extension().map(|x| x == "log").unwrap_or(false))
                .filter_map(|e| {
                    let m = e.metadata().ok()?;
                    Some((m.created().or_else(|_| m.modified()).ok()?, e.path()))
                })
                .filter(|(t, _)| crashed_at.map(|c| *t <= c + Duration::from_secs(1)).unwrap_or(true))
                .max_by_key(|(t, _)| *t)
                .map(|(_, p)| p)
        });
        let mut body = format!(
            "launcher: user {}, server {}, crash report {}\n",
            self.cfg.username,
            self.cfg.server,
            crash.file_name().unwrap_or_default().to_string_lossy()
        )
        .into_bytes();
        body.extend(report);
        if let Some(log) = log {
            // The end is what matters.
            if let Ok(text) = read_tail(&log, 2 << 20) {
                body.extend(format!("\n--- end of {} ---\n", log.file_name().unwrap_or_default().to_string_lossy()).bytes());
                body.extend(text);
            }
        }
        let (server, token) = (self.cfg.server.clone(), self.cfg.token.clone());
        self.crash_upload.run(move || {
            let r = http::request("POST", &server, "/api/reports", Body::Raw(&body, "text/plain; charset=utf-8"), &token);
            (crash, r)
        });
    }

    /// Sends the end of the launcher's log (game starts and exits, errors: logs/launcher.log in
    /// the settings folder), the runtime DLLs the game would load, and the end of the newest
    /// game log. Works with no game log too: a game that never started (0xC0000142) or an
    /// install that failed leaves only the launcher's.
    fn report_problem(&mut self) {
        #[cfg(windows)]
        if self.diagnosing {
            self.report_after_diagnosis = true;
            self.toast("Finishing the DLL diagnosis before sending your report...");
            return;
        }
        if self.report.busy() || self.cfg.token.is_empty() {
            return;
        }
        let log = if self.cfg.installed() { self.newest_game_log() } else { None };
        let mut body = format!(
            "launcher: user {}, server {}, log {}
",
            self.cfg.username,
            self.cfg.server,
            log.as_ref().and_then(|l| l.file_name()).map(|n| n.to_string_lossy().into_owned()).unwrap_or_else(|| "none".into())
        )
        .into_bytes();
        let install = if self.cfg.installed() { Some(self.install_path()) } else { None };
        body.extend(launcher_log::report_section(install.as_deref()).bytes());
        // The end of the log is what matters.
        if let Some(text) = log.and_then(|l| read_tail(&l, 3 << 20).ok()) {
            body.extend(b"
--- game log ---
");
            body.extend(text);
        }
        launcher_log::line("report sent");
        let (server, token) = (self.cfg.server.clone(), self.cfg.token.clone());
        self.report.run(move || {
            http::request("POST", &server, "/api/reports", Body::Raw(&body, "text/plain; charset=utf-8"), &token)
        });
    }

    // ------------------------------------------------------------ friends --

    /// The list every 15 s while the friends list is open, every minute when it
    /// is closed, so a new friend request shows up (a notice, the badge).
    fn poll_friends(&mut self, on_page: bool) {
        if self.cfg.token.is_empty() {
            return;
        }
        if self.friends_for != self.cfg.username {
            self.friends_for = self.cfg.username.clone();
            self.friends_body = Value::Null;
            self.friends_at = None;
        }
        let every = Duration::from_secs(if on_page { 15 } else { 60 });
        let due = self.friends_at.map(|t| t.elapsed() > every).unwrap_or(true);
        if due && !self.friends.busy() {
            let work = self.api("GET", "/api/friends".into(), None);
            self.friends.run(work);
            if !self.online.busy() {
                let work = self.api("GET", "/api/online".into(), None);
                self.online.run(work);
            }
            self.friends_at = Some(Instant::now());
        }
        if let Some(r) = self.online.take() {
            if r.ok() {
                self.online_body = r.body;
            }
        }
        if let Some(r) = self.friends.take() {
            if r.ok() {
                let incoming: Vec<String> = string_list(&r.body, "incoming");
                for who in incoming {
                    if self.known_incoming.insert(who.clone()) && !self.friends_first && !on_page {
                        self.toast(format!("{who} sent you a friend request"));
                    }
                }
                self.friends_first = false;
                self.friends_body = r.body;
            } else if on_page && !self.signed_out(&r) {
                self.toast(r.error);
            }
        }
    }

    /// The Play page's live line: open drop-ins first, then who's searching, then the
    /// games being played. Polled every 15 s while the page is up.
    fn poll_lobbies(&mut self, on_page: bool, every: Duration) {
        if on_page && !self.lobbies.busy() && self.lobbies_at.map(|t| t.elapsed() > every).unwrap_or(true) {
            let work = self.api("GET", "/api/lobbies".into(), None);
            self.lobbies.run(work);
            self.lobbies_at = Some(Instant::now());
        }
        if let Some(r) = self.lobbies.take() {
            self.view.live = if r.ok() { live_items(&r.body) } else { Vec::new() };
            self.view.lobbies_failed = !r.ok();
            if r.ok() {
                self.view.lobbies = r.body;
            }
        }
    }

    fn friend_action(&mut self, method: &'static str, name: String) {
        if self.friend_action.busy() || name.is_empty() {
            return;
        }
        let work = if method == "DELETE" {
            self.api("DELETE", format!("/api/friends/{}", http::url_path(&name)), None)
        } else {
            self.api("POST", "/api/friends".into(), Some(json!({"username": name})))
        };
        self.friend_action.run(work);
        // Shown at once; the refresh after the server's answer confirms it (or puts it back).
        guess_friend_change(&mut self.friends_body, method, &name);
    }

    /// Join on the Lobbies page (documentation/online/mid-match-join.md): the match server checks
    /// the game's password or friendship and hands the join to this account's game, which this
    /// starts online when it isn't running (the game takes the join once signed in).
    fn join_game(&mut self, game: String, seat: String, password: String) {
        if self.join_action.busy() || game.is_empty() {
            return;
        }
        let mut body = json!({"gameId": game, "seat": seat});
        if !password.is_empty() {
            body["password"] = json!(password);
        }
        self.join_watches = false;
        self.join_action.run(self.api("POST", "/api/join".into(), Some(body)));
    }

    /// Spectate on the Lobbies page: as join_game, but the account's game only watches the match.
    fn watch_game(&mut self, game: String, password: String) {
        if self.join_action.busy() || game.is_empty() {
            return;
        }
        let mut body = json!({"gameId": game});
        if !password.is_empty() {
            body["password"] = json!(password);
        }
        self.join_watches = true;
        self.join_action.run(self.api("POST", "/api/spectate".into(), Some(body)));
    }

    // ----------------------------------------------------------- settings --

    /// The game's settings, re-read every couple of seconds: the in-game F1
    /// menu edits the same file.
    fn game_settings(&mut self) -> &mut GameSettings {
        let stale = self.settings.is_none()
            || self.settings_for != self.cfg.install_dir
            || self.settings_at.elapsed() > Duration::from_secs(2);
        if stale {
            self.settings = Some(GameSettings::load(&self.install_path()));
            self.settings_for = self.cfg.install_dir.clone();
            self.settings_at = Instant::now();
        }
        self.settings.as_mut().unwrap()
    }

    fn upscale_names(effect: &str) -> Vec<String> {
        let mut names: Vec<String> = EFFECT_NAMES.iter().map(|s| s.to_string()).collect();
        // Another effect picked in the F1 menu shows as is.
        if !EFFECTS.contains(&effect) {
            names.push(effect.to_string());
        }
        names
    }

    fn set_graphic(&mut self, key: &str, index: i32) {
        #[cfg(target_os = "macos")]
        if !self.cfg.installed() || !matches!(key, "engine" | "fps" | "display" | "size" | "render" | "upscale" | "vsync") {
            return;
        }
        let i = index.max(0) as usize;
        let s = self.game_settings();
        match key {
            "fps" => s.set_int("fps_cap", FPS_CAPS[i.min(FPS_CAPS.len() - 1)]),
            // The game's display_mode (0 windowed, 1 borderless, 2 fullscreen); "fullscreen"
            // too, for game builds that only know that one.
            "display" => {
                s.set_int("display_mode", i.min(2) as i32);
                s.set_bool("fullscreen", i > 0);
            }
            "size" => {
                let (w, h) = WINDOW_SIZES[i.min(WINDOW_SIZES.len() - 1)];
                s.set_int("window_width", w);
                s.set_int("window_height", h);
            }
            #[cfg(target_os = "macos")]
            "render" => Graphics::set_render_index(s, i),
            // 0 = 720p, 1 = 1080p (1.5x, render_1080p), 2 = 1440p (2x
            // supersampling); same keys as nhl_settings.h SaveRenderResolutionIndex.
            #[cfg(not(target_os = "macos"))]
            "render" => {
                s.set_bool("render_1080p", i == 1);
                s.set_int("supersampling", if i == 2 { 2 } else { 1 });
            }
            #[cfg(target_os = "macos")]
            "engine" => {
                if let Some(engine) = Engine::available().get(i) {
                    engine.save(s);
                }
            }
            // 0 = the standard engine, 1 = the new one (documentation/renderer-direct.md).
            #[cfg(not(target_os = "macos"))]
            "engine" => {
                s.set_bool("direct_renderer", i == 1);
                s.set_bool("direct_renderer_failed", false);
            }
            "upscale" if i < EFFECTS.len() => s.set_str("ffx_effect", EFFECTS[i]),
            "upscale" => return,
            "aniso" => s.set_int("anisotropic", i as i32),
            "aa" => s.set_bool("fxaa", i == 1),
            "vsync" => s.set_bool("vsync", i == 1),
            "shadows" => s.set_bool("shadow_filter_linear", i == 1),
            "hud_fps" => s.set_bool("show_fps", i == 1),
            "hud_ping" => s.set_bool("show_ping", i == 1),
            "hud_corner" => s.set_int("hud_corner", i.min(3) as i32),
            "hud_box" => s.set_bool("hud_box", i == 1),
            "hud_details" => s.set_bool("hud_details", i == 1),
            "goal_cards" => s.set_bool("goal_cards", i == 1),
            _ => return,
        }
        let saved = s.save();
        self.settings_at = Instant::now();
        let running = self.game_running();
        self.toast(match (saved, running) {
            (true, true) => "Saved - restart the game to apply",
            (true, false) => "Saved",
            (false, _) => "Couldn't save the game's settings (is the install folder writable?)",
        });
    }

    /// The "Proton folder" setting changed: save it and look for Protons again.
    fn set_proton_dir(&mut self, dir: String) {
        let dir = dir.trim().to_string();
        if dir == self.cfg.proton_dir {
            return;
        }
        self.cfg.proton_dir = dir;
        self.cfg.save();
        self.runners = runner::detect_all(&self.cfg.proton_dir);
    }

    fn runner_choices(&self) -> (Vec<String>, i32) {
        let auto = match self.runners.first() {
            Some(best) => format!("Automatic ({})", best.label()),
            None => "Automatic (nothing found)".into(),
        };
        let mut names = vec![auto];
        names.extend(self.runners.iter().map(Runner::label));
        let mut index = self.runners.iter().position(|r| r.setting() == self.cfg.runner).map(|i| i as i32 + 1).unwrap_or(0);
        if index == 0 && self.cfg.runner != "auto" && !self.cfg.runner.is_empty() {
            names.push(format!("Custom ({})", self.cfg.runner));
            index = names.len() as i32 - 1;
        }
        (names, index)
    }

    fn runner_note(&self) -> String {
        match runner::resolve(&self.cfg.runner, &self.cfg.proton_dir) {
            None => "No Proton or wine found. Install Steam (with any Proton from its library) or wine, then restart RinkSide.".into(),
            Some(Runner::Proton { proton, .. }) => format!("Uses {}", proton.display()),
            Some(r) => format!("Uses {}", r.label()),
        }
    }

    // ------------------------------------------------------- the window's --

    /// What a button, field or switch in the window asked for.
    pub fn call(&mut self, action: &str, args: &Value) {
        let text = |key: &str| args.get(key).and_then(Value::as_str).unwrap_or("").to_string();
        let flag = |key: &str| args.get(key).and_then(Value::as_bool).unwrap_or(false);
        let int = |key: &str| args.get(key).and_then(Value::as_i64).unwrap_or(0) as i32;
        match action {
            "navigate" => {
                self.view.page = text("page");
                if self.view.page == "Mods" {
                    self.mods_list = None; // the player may have changed the folder
                }
                if self.view.page == "Install" {
                    self.view.gmc_roster_saves = gmc_roster::roster_saves(&self.cfg.save_dir());
                    if !self.cfg.token.is_empty() {
                        self.gmc_leagues_request(None); // an advance or the server's cleanup may have changed them
                    }
                }
            }
            "set_friends_open" => self.view.friends_open = flag("open"),
            "set_theme" => {
                let theme = text("theme");
                if matches!(theme.as_str(), "light" | "dark" | "system") {
                    self.cfg.theme = theme.clone();
                    self.cfg.save();
                    self.view.theme = theme;
                }
            }

            "log_in" | "create_account" => {
                let body = json!({"username": text("user"), "password": text("pass")});
                let server = self.cfg.server.clone();
                let path = if action == "log_in" { "/api/login" } else { "/api/register" };
                self.auth.run(move || http::request("POST", &server, path, Body::Json(&body), ""));
            }

            "gmc_roster_use" => self.upload_gmc_roster(PathBuf::from(text("path")), text("name")),
            "gmc_roster_browse" => self.pick("gmc_roster", "Choose a roster save for GM Connected", false, false),
            "gmc_roster_remove" => self.gmc_roster_request("remove", "DELETE"),
            "gmc_league_delete" => {
                if let Some(id) = args.get("id").and_then(Value::as_i64) {
                    self.gmc_leagues_request(Some(id));
                }
            }
            "gmc_roster_refresh" => self.view.gmc_roster_saves = gmc_roster::roster_saves(&self.cfg.save_dir()),
            "choose_iso" => self.pick("iso", "Choose your NHL Legacy disc image", false, true),
            "choose_install_folder" => self.pick("dir", "Choose where to install the game", true, false),
            "browse_runner" => self.pick("runner", "Choose a Proton 'proton' script or a 'wine' program", false, false),
            "browse_proton_dir" => self.pick("proton_dir", "Choose a Proton folder, or a folder of Protons", true, false),
            "proton_dir_edited" => {
                self.view.proton_dir = text("text");
                self.set_proton_dir(text("text"));
            }
            "iso_edited" => {
                self.view.iso_path = text("text");
                self.cfg.last_iso = text("text");
                self.cfg.save();
            }
            "install_to_edited" => self.view.install_to = text("text"),
            "install" => {
                let (iso, dir) = (self.view.iso_path.clone(), self.view.install_to.clone());
                if !iso.is_empty() && !dir.is_empty() && !self.install.lock().unwrap().running {
                    self.cfg.last_iso = iso.clone();
                    self.cfg.save();
                    self.start_install(iso, dir);
                }
            }
            "move_install" => {
                if self.game_running() || self.busy_with_game_files() {
                    self.toast("Close the game and wait for the downloads before moving it");
                    return;
                }
                self.pick("move", "Choose the folder to move the game to", true, false);
            }
            "use_folder" => {
                let dir = self.view.install_to.clone();
                if cfg!(target_os = "macos") && (self.game_running() || self.busy_with_game_files() || self.install.lock().unwrap().running) {
                    self.toast("Wait for RinkSide to finish before changing folders");
                    return;
                }
                if paths::complete_install(Path::new(&dir)) {
                    self.cfg.install_dir = dir.clone();
                    self.cfg.save();
                    self.view.page = "Play".into();
                    self.toast(format!("Using {dir}"));
                    // It may hold an older game program than this release's.
                    if self.cfg.auto_update {
                        self.start_update();
                    }
                } else {
                    if cfg!(target_os = "macos") {
                        self.toast("Choose a completed installation containing the game folder");
                    } else {
                        self.toast(format!("No {} in that folder", paths::GAME_EXE));
                    }
                }
            }
            "get_rosters" => {
                // Both write the folder the syncs write.
                if self.launch.busy() || self.moving.busy() {
                    self.toast("Wait for the game start or move to finish");
                } else if !self.game_running() {
                    self.sync_rosters_now();
                    self.start_art_sync();
                }
            }
            "set_classic_rosters" => {
                let on = flag("on");
                self.cfg.classic_rosters = on;
                self.cfg.roster_mod.clear();
                self.cfg.save();
                self.apply_pack_choices();
                let waiting = self.packs_changed;
                self.toast(match (on, waiting) {
                    (true, false) => "Using the original 2014-15 rosters - offline only",
                    (true, true) => "Switching to the 2014-15 rosters once the download or game finishes",
                    (false, _) => "Using the 2026-27 rosters",
                });
            }

            "mods_add" => {
                if self.mods_can_change() {
                    self.pick("mod", "Choose a mod folder (its db, fe, rendering ... folders inside)", true, false);
                }
            }
            "roster_load" => {
                if self.mods_can_change() {
                    self.pick("roster_folder", "Choose a roster folder (a db folder or a roster save inside)", true, false);
                }
            }
            "roster_save_add" => {
                if self.mods_can_change() {
                    self.pick("roster_save", "Choose a roster save (e.g. Xenia's content\\...\\454109EC\\00000001\\ROSTER ...)", false, false);
                }
            }
            "mod_roster_save" => self.add_mod_roster_saves(text("id")),
            "mods_refresh" => self.mods_list = None,
            "mods_open_folder" => {
                if !self.cfg.install_dir.is_empty() {
                    let dir = mods::library_dir(&self.install_path());
                    let _ = std::fs::create_dir_all(&dir);
                    open_url(&dir.to_string_lossy());
                }
            }
            "mod_set" => {
                let id = text("id");
                if let Some(m) = self.cfg.mods.iter_mut().find(|(m, _)| *m == id) {
                    m.1 = flag("on");
                    self.cfg.save();
                }
            }
            "mod_move" => self.move_mod(&text("id"), int("by")),
            "mod_remove" => {
                let id = text("id");
                if self.mods_can_change() {
                    let (install, name) = (self.install_path(), self.mod_name(&id));
                    // Its roster saves leave the game's saves with it.
                    let saves = self.cfg.save_dir();
                    if let Some(m) = self.mods().iter().find(|m| m.id == id) {
                        for s in &m.roster_saves {
                            roster_saves::uninstall(&saves, s);
                        }
                    }
                    if self.cfg.roster_mod == id {
                        self.cfg.roster_mod.clear();
                        self.cfg.save();
                    }
                    self.mods_job.run(move || {
                        mods::remove_mods(&install);
                        mods::delete_mod(&install, &id)?;
                        Ok(format!("Removed {name}"))
                    });
                }
            }
            "mod_rename" => self.rename_mod(text("id"), text("name")),
            "rename_cancel" => self.view.rename_prompt.clear(),
            "use_mod_rosters" => {
                let id = text("id");
                if self.mods().iter().any(|m| m.id == id && (m.rosters || !m.roster_saves.is_empty())) {
                    self.use_roster_mod(id);
                }
            }

            "music_read" => self.read_music(),
            "music_play" => self.play_slot(int("index") as usize, flag("disc")),
            "music_stop" => self.view.music_preview.clear(),
            "music_pick" => {
                let slots: Vec<usize> = args
                    .get("slots")
                    .and_then(Value::as_array)
                    .map(|a| a.iter().filter_map(Value::as_u64).map(|i| i as usize).collect())
                    .unwrap_or_default();
                if !slots.is_empty() && self.music_can_change() {
                    self.music_targets = slots;
                    self.pick_file("song", "Choose a song (.wav, or a converted .sps)", "Songs", &["wav", "sps"]);
                }
            }
            "music_listen" | "music_put_in" => {
                let num = |k: &str| args.get(k).and_then(Value::as_f64).unwrap_or(0.0);
                let edit = SongEdit { start: num("start"), end: num("end"), gain: num("gain").clamp(-24.0, 24.0) };
                if edit.end > 0.0 && edit.end <= edit.start + 0.5 {
                    self.toast("The end has to be after the start");
                } else if action == "music_listen" {
                    self.listen_staged(edit);
                } else {
                    self.put_in_staged(edit, text("title"), text("artist"));
                }
            }
            "music_cancel" => {
                self.drop_staged();
                self.view.music_preview.clear();
            }
            "music_restore" => {
                let slots: Vec<usize> = args
                    .get("slots")
                    .and_then(Value::as_array)
                    .map(|a| a.iter().filter_map(Value::as_u64).map(|i| i as usize).collect())
                    .unwrap_or_default();
                if !slots.is_empty() {
                    self.restore_songs(slots);
                }
            }
            "music_restore_all" => {
                if self.music_can_change() {
                    let install = self.install_path();
                    self.music_job.run(move || {
                        mods::remove_mods(&install);
                        music::restore_all(&install)?;
                        Ok(MusicDone::Written("All songs are back to RinkSide's".into(), music::list_slots(&install)?))
                    });
                }
            }
            "music_choose_sx" => self.pick_file("sx", "Choose sx.exe (EA Sound eXchange)", "sx.exe", &["exe"]),

            "play_online" => self.start_game(true),
            "play_offline" => self.start_game(false),
            "report_problem" => self.report_problem(),

            "refresh_profile" => self.stats_for = None,
            "refresh_banners" => self.banners_at = None,
            "redeem_banner" => {
                let work = self.api("POST", "/api/card-backgrounds/redeem".into(), Some(json!({})));
                self.banner_redeem.run(work);
                self.view.banner_redeeming = true;
            }
            "equip_banner" => {
                let id = text("id");
                let work = self.api("POST", "/api/card-backgrounds".into(), Some(json!({"id": id})));
                if self.banner_equip.run(work) {
                    self.view.banner_equipping = id;
                }
            }
            "equip_name_color" => {
                let id = text("id");
                let work = self.api("POST", "/api/name-colors".into(), Some(json!({"id": id})));
                if self.name_color_equip.run(work) {
                    self.view.name_color_equipping = id;
                }
            }
            "open_leaderboard" => {
                let default = self.cfg.server.trim_end_matches('/') == rinkside_core::config::DEFAULT_SERVER;
                open_url(if default { rinkside_core::config::WEBSITE } else { &self.cfg.server });
            }

            "open_kofi" => open_url(KOFI_URL),
            // A link on the HUT page to another of the website's pages, or away from it.
            "open_link" => {
                let link = text("link");
                if link.starts_with('/') {
                    open_url(&format!("{}{link}", rinkside_core::config::shown_server(&self.cfg.server)));
                } else if link.starts_with("https://") {
                    open_url(&link);
                }
            }

            "accept_friend" => self.friend_action("POST", text("name")),
            "remove_friend" => self.friend_action("DELETE", text("name")),
            "add_friend" => self.friend_action("POST", text("name").trim().to_string()),
            "join_game" => self.join_game(text("game"), text("seat"), text("password")),
            "watch_game" => self.watch_game(text("game"), text("password")),
            "refresh_friends" => self.friends_at = None,

            "set_graphic" => self.set_graphic(&text("key"), int("index")),
            "set_voice_input" => self.set_voice_input(int("index")),
            "set_voice_enabled" => self.set_voice_enabled(flag("on")),
            "set_graphics_mod" => self.set_graphics_mod(flag("on")),
            "set_controller" => self.set_controller(args.get("values").unwrap_or(&Value::Null)),
            "set_runner" => {
                let index = int("index");
                let setting = match index {
                    i if i >= 1 && (i as usize) <= self.runners.len() => self.runners[i as usize - 1].setting(),
                    i if i >= 1 => return, // the custom entry: unchanged
                    _ => "auto".into(),
                };
                self.cfg.runner = setting;
                self.cfg.save();
            }
            "check_updates" => {
                #[cfg(rinkside_sparkle)]
                if !self.game_running() {
                    crate::mac_updates::check(self.cfg.auto_update, true);
                }
                if !updater::SERVER_UPDATES {
                    self.toast(updater::NO_SERVER_UPDATES.to_string());
                }
                self.start_update();
            }
            "set_auto_update" => {
                self.cfg.auto_update = flag("on");
                self.view.auto_update = self.cfg.auto_update;
                #[cfg(rinkside_sparkle)]
                crate::mac_updates::check(self.cfg.auto_update, false);
                self.cfg.save();
            }
            "discord_login" => self.start_discord("login"),
            "discord_link" => self.start_discord("link"),
            "discord_reset" => self.start_discord("reset"),
            "discord_cancel" => self.discord_cancel.store(true, Ordering::Relaxed),
            "discord_unlink" => {
                let work = self.api("POST", "/api/discord/unlink".into(), Some(json!({})));
                self.discord_unlink.run(work);
            }
            "sign_out" => self.sign_out(),
            "set_staging" => {
                if flag("on") {
                    // Signed in on the main server as a dev (staging_url comes from its /api/staging).
                    if self.cfg.main_server.is_empty() && !self.cfg.token.is_empty() && !self.staging_url.is_empty() {
                        let (url, token) = (self.staging_url.clone(), self.cfg.token.clone());
                        self.staging_auth.run(move || {
                            let r = main_sign_in(&url, &token);
                            (url, r)
                        });
                    }
                } else if !self.cfg.main_server.is_empty() {
                    self.sign_out(); // of staging
                    self.cfg.switch_to_main();
                    self.cfg.id_name.clear(); // the main account's comes with /api/me
                    self.cfg.save();
                    let server = self.cfg.server.clone();
                    self.toast(format!("Back on {server}"));
                    // Its public release replaces the staging build.
                    self.start_update();
                }
            }
            "change_username" => {
                let name = text("name").trim().to_string();
                if name.is_empty() || name == self.cfg.username || self.rename.busy() {
                    return;
                }
                let work = self.api("POST", "/api/account/username".into(), Some(json!({"username": name})));
                self.rename.run(work);
            }
            "change_password" => {
                if text("fresh") != text("again") {
                    self.toast("The new passwords don't match");
                    return;
                }
                if text("fresh").chars().count() < 8 {
                    self.toast("Use 8 or more characters for your new password");
                    return;
                }
                let body = if self.reset_key.is_empty() {
                    json!({"password": text("current"), "new_password": text("fresh")})
                } else {
                    json!({"reset": self.reset_key, "new_password": text("fresh")})
                };
                let work = self.api("POST", "/api/password".into(), Some(body));
                self.password.run(work);
            }
            _ => eprintln!("launcher: unknown action {action}"),
        }
        self.tick();
    }

    /// Collects finished work and brings the view up to date.
    pub fn tick(&mut self) {
        self.finish_update();
        self.finish_art_sync();
        let page = self.view.page.clone();

        // File and folder pickers.
        let picked = self.picked.lock().unwrap().take();
        if let Some((kind, path)) = picked {
            let text = path.to_string_lossy().into_owned();
            match kind.as_str() {
                "iso" => {
                    self.view.iso_path = text.clone();
                    self.cfg.last_iso = text;
                    self.cfg.save();
                }
                "dir" => self.view.install_to = text,
                "gmc_roster" => {
                    let name = path.file_name().unwrap_or_default().to_string_lossy().into_owned();
                    self.upload_gmc_roster(path, name);
                }
                "move" => self.start_move(&path),
                "mod" => self.add_mod(path, false),
                "song" => self.stage_song(path),
                "sx" => {
                    self.cfg.sx_path = text;
                    self.cfg.save();
                    self.toast("sx.exe set - pick your .wav again");
                }
                "roster_folder" => self.add_mod(path, true),
                "roster_save" => self.add_roster_save(path),
                "proton_dir" => {
                    self.view.proton_dir = text.clone();
                    self.set_proton_dir(text);
                }
                _ => {
                    self.cfg.runner = text;
                    self.cfg.save();
                }
            }
        }

        // Moving the game.
        match self.moving.take() {
            Some(Ok((dir, note))) => {
                let text = dir.to_string_lossy().into_owned();
                self.cfg.install_dir = text.clone();
                self.cfg.save();
                self.view.install_to = text.clone();
                self.toast(if note.is_empty() { format!("Moved to {text}") } else { format!("Moved to {text}; {note}") });
            }
            Some(Err(e)) => self.toast(format!("Not moved: {e}")),
            None => {}
        }
        self.view.moving = self.moving.busy();

        // Account.
        if let Some(r) = self.auth.take() {
            if r.ok() {
                self.cfg.token = r.str("token");
                let name = r.str("username");
                if !name.is_empty() {
                    self.cfg.username = name;
                }
                // A new account's sign-up name is its username ("").
                self.cfg.id_name = r.str("id_name");
                self.cfg.offline = false;
                self.cfg.save();
                self.view.page = "Play".into();
                let user = self.cfg.username.clone();
                self.toast(format!("Signed in as {user}"));
            } else if r.status == 403 {
                self.notice(r.error); // a ban: its reason and end
            } else {
                self.toast(r.error);
            }
        }
        self.view.auth_busy = self.auth.busy();
        if let Some((url, r)) = self.staging_auth.take() {
            if !r.ok() {
                self.toast(format!("Not switched to staging: {}", r.error));
            } else if self.cfg.switch_to_staging(&url, &r.str("token")) {
                self.cfg.username = r.str("username");
                self.cfg.id_name.clear(); // the staging account's comes with /api/me
                self.cfg.save();
                self.stats_for = None;
                let name = self.cfg.username.clone();
                self.toast(format!("On the staging server as {name}"));
                // Staging's build, served to its devs, installs now.
                self.start_update();
            }
        }
        self.finish_discord();
        if let Some(r) = self.password.take() {
            if r.ok() {
                self.cfg.token = r.str("token");
                self.cfg.save();
                self.me_for = None; // has a password now
                self.password_changes += 1;
                self.reset_key.clear();
                self.toast("Password changed - every other PC is signed out");
            } else if !self.signed_out(&r) {
                if r.status == 403 {
                    self.reset_key.clear(); // an expired reset: the current password again
                }
                self.toast(r.error);
            }
        }

        // Install.
        self.finish_install();
        {
            let st = self.install.lock().unwrap();
            self.view.installing = st.running;
            if st.running {
                self.view.install_step = if st.stage > 0 {
                    format!("Step {} of {}: {}", st.stage, st.stage_count, st.stage_text)
                } else {
                    st.stage_text.clone()
                };
                self.view.install_progress = st.overall();
                let secs = st.started.map(|t| t.elapsed().as_secs()).unwrap_or(0);
                let item = if st.item.is_empty() { String::new() } else { format!("{}   ", st.item) };
                self.view.install_detail =
                    format!("{item}{}:{:02} elapsed - keep RinkSide open until it says you're ready", secs / 60, secs % 60);
            }
            if self.view.install_log.len() != st.log.len() {
                self.view.install_log = st.log.clone();
            }
        }
        self.view.install_failure = self.install_failure.clone();
        let installed = self.cfg.installed();
        self.view.installed = installed;
        self.view.current_install = self.cfg.install_dir.clone();
        match self.roster.take() {
            Some(Ok(true)) => {
                let pack = packs::installed_pack(&self.install_path());
                self.toast(format!("Rosters installed: {pack}"));
            }
            Some(Err(e)) => self.toast(format!("Rosters not updated: {e}")),
            _ => {}
        }
        if self.packs_changed {
            self.apply_pack_choices();
        }
        self.view.classic_rosters = self.cfg.classic_rosters;
        self.view.roster_mod = if self.cfg.classic_rosters { self.cfg.roster_mod.clone() } else { String::new() };
        self.view.roster_mod_name = if self.view.roster_mod.is_empty() { String::new() } else { self.mod_name(&self.view.roster_mod.clone()) };
        self.finish_mods_job();
        self.finish_music();
        if self.view.page == "Music" && !self.music_read && self.cfg.installed() {
            self.read_music();
        }
        self.view.music_busy = self.music_job.busy();
        self.view.mods_busy = self.mods_job.busy();
        self.view.mods = self.mods_view();
        self.view.rosters_busy = self.roster.busy() || self.art.busy();

        // Play.
        self.finish_game_start();
        self.upload_crash_reports();
        self.view.game_running = self.game_running();
        self.count_playtime_logs();
        let live = self.game_started.map(|t| t.elapsed().as_secs()).unwrap_or(0);
        self.view.playtime_secs = self.playtime.seconds.saturating_add(live);
        self.view.playtime_recent_secs = self.playtime.recent_seconds(SystemTime::now()).saturating_add(live);
        self.view.playtime_text = playtime::format_hours(self.view.playtime_secs);
        self.view.playtime_recent_text = playtime::format_hours(self.view.playtime_recent_secs);
        if let Some(msg) = self.graphics_mod_job.take() {
            launcher_log::line(&msg);
            self.toast(msg);
        }
        self.update_graphics_mod();
        self.view.graphics_mod_busy = self.graphics_mod_job.busy();
        if !self.view.graphics_mod_busy {
            self.view.graphics_mod = graphics_mod::is_on(&PathBuf::from(&self.cfg.install_dir));
        }
        self.view.launch_busy = self.busy_with_game_files();
        self.view.launch_offline = self.launch.busy() && !self.launch_online;
        self.view.server_host = rinkside_core::config::shown_host(&self.cfg.server);
        if let Some(r) = self.report.take() {
            if !self.signed_out(&r) {
                let msg = if r.ok() { format!("Report sent ({}) - thanks!", r.str("report")) } else { r.error };
                self.toast(msg);
            }
        }
        if let Some(r) = self.rename.take() {
            if r.ok() {
                self.apply_names(&r.body);
                self.renames += 1;
                let user = self.cfg.username.clone();
                let note = if self.game_running() {
                    format!("You're now {user}. Restart the game to play under it")
                } else {
                    format!("You're now {user}")
                };
                self.toast(note);
            } else if !self.signed_out(&r) {
                self.toast(r.error);
            }
        }
        self.view.rename_busy = self.rename.busy();
        self.view.renames = self.renames;
        self.view.report_busy = self.report.busy();

        // Account state.
        let signed_in = !self.cfg.token.is_empty();
        self.view.signed_in = signed_in;
        self.view.username = self.cfg.username.clone();
        self.view.initial = initial(&self.cfg.username);

        // The GM Connected custom roster, once per sign-in.
        if signed_in && self.gmc_roster_for.as_deref() != Some(self.cfg.token.as_str()) && !self.gmc_roster.busy() {
            self.gmc_roster_for = Some(self.cfg.token.clone());
            self.gmc_roster_request("get", "GET");
        }
        if let Some((what, r)) = self.gmc_roster.take() {
            self.finish_gmc_roster(what, r);
        }
        if signed_in && self.gmc_leagues_for.as_deref() != Some(self.cfg.token.as_str()) && !self.gmc_leagues.busy() {
            self.gmc_leagues_for = Some(self.cfg.token.clone());
            self.gmc_leagues_request(None);
        }
        if let Some((asked, deleted, r)) = self.gmc_leagues.take() {
            self.finish_gmc_leagues(asked, deleted, r);
        }

        // The Discord link (and whether there's a password), once per sign-in.
        if signed_in && self.me_for.as_deref() != Some(self.cfg.token.as_str()) && !self.me.busy() {
            let work = self.api("GET", "/api/me".into(), None);
            self.me.run(work);
            self.me_for = Some(self.cfg.token.clone());
        }
        if let Some(r) = self.me.take() {
            if r.ok() {
                self.apply_discord(&r.body);
                self.apply_names(&r.body);
            } else {
                self.signed_out(&r);
            }
        }
        if !signed_in {
            self.view.discord_name.clear();
            self.view.discord_avatar.clear();
            self.view.has_password = true;
        }

        // The staging server: offered to dev accounts, once per sign-in. While on it,
        // the switch shows (on) whatever staging's own /api/staging says.
        if signed_in && self.staging_for.as_deref() != Some(self.cfg.token.as_str()) && !self.staging.busy() {
            let work = self.api("GET", "/api/staging".into(), None);
            self.staging.run(work);
            self.staging_for = Some(self.cfg.token.clone());
        }
        if let Some(r) = self.staging.take() {
            self.staging_url = if r.ok() { r.str("url") } else { String::new() };
        }
        if !signed_in {
            self.staging_url.clear();
        }
        self.view.staging_on = !self.cfg.main_server.is_empty();
        self.view.staging_available = self.view.staging_on || !self.staging_url.is_empty();
        self.view.main_server = rinkside_core::config::shown_server(&self.cfg.main_server);
        // Shown as zamboni.gg for the default server (it still connects to the server itself).
        self.view.server = rinkside_core::config::shown_server(&self.cfg.server);

        // Profile: loaded on the Profile page (and Play, which shows the
        // rating), again after Refresh.
        if signed_in
            && (page == "Profile" || page == "Play")
            && self.stats_for.as_deref() != Some(self.cfg.username.as_str())
            && !self.stats.busy()
        {
            let path = format!("/api/players/{}", http::url_path(&self.cfg.username));
            let work = self.api("GET", path, None);
            self.stats.run(work);
            self.stats_for = Some(self.cfg.username.clone());
        }
        if let Some(r) = self.stats.take() {
            if r.ok() {
                self.view.profile = profile::profile(&r.body, &self.cfg.username);
                self.view.recent = profile::recent_games(&r.body, &self.cfg.username);
            } else if !self.signed_out(&r) {
                self.toast(r.error);
            }
        }
        if !signed_in && self.view.profile.loaded {
            self.view.profile = Profile::default();
            self.view.recent.clear();
        }
        self.view.profile_busy = self.stats.busy();
        self.poll_banners(signed_in && page == "Profile");

        // What's going on online, while the Play page is up.
        // The Lobbies page shows the live scores: polled more often there.
        let every = Duration::from_secs(if page == "Lobbies" { 3 } else { 15 });
        self.poll_lobbies(page == "Play" || page == "Lobbies", every);

        // Friends.
        self.poll_friends(self.view.friends_open && page != "Account");
        if let Some(r) = self.join_action.take() {
            if !r.ok() {
                if !self.signed_out(&r) {
                    self.toast(r.error);
                }
            } else if self.game_running() {
                self.toast(if self.join_watches { "Your game is opening the match" } else { "Your game is joining it" });
            } else {
                self.toast(if self.join_watches {
                    "Starting the game: you'll watch once it's online"
                } else {
                    "Starting the game: it joins once it's online"
                });
                self.start_game(true);
            }
        }
        if let Some(r) = self.friend_action.take() {
            if !r.ok() {
                if !self.signed_out(&r) {
                    self.toast(r.error);
                }
            } else if r.str("status") == "requested" {
                self.toast("Friend request sent");
            }
            self.friends_at = None; // refresh now
        }
        if !signed_in {
            self.friends_body = Value::Null;
        }
        self.refresh_people();
        self.view.friends_busy = self.friends.busy();
        self.view.friend_action_busy = self.friend_action.busy();

        // Settings.
        if installed && page == "Settings" {
            if let Some(names) = self.mics.take() {
                self.mic_names = names;
            }
            if !self.mics.busy() && !self.mics_listed {
                self.mics.run(audio_devices::microphones);
                self.mics_listed = true;
            }
            self.refresh_graphics();
        } else {
            self.mics_listed = false;
        }
        let runner_key = format!("{}\n{}", self.cfg.runner, self.cfg.proton_dir);
        if cfg!(target_os = "linux") && self.runner_key != runner_key {
            let (names, index) = self.runner_choices();
            self.view.runner_names = names;
            self.view.runner_index = index;
            self.view.runner_note = self.runner_note();
            self.runner_key = runner_key;
        }
        self.view.update_busy = self.update.busy();
        self.view.update_note = self.update_note.clone();
        self.view.password_busy = self.password.busy();
        if self.cfg.token.is_empty() {
            self.reset_key.clear();
        }
        self.view.password_reset = !self.reset_key.is_empty();
        self.view.password_changes = self.password_changes;

        // The status line.
        self.view.activity = if self.update.busy() {
            format!("Updating... {}%", self.update_progress.load(Ordering::Relaxed) / 10)
        } else if self.moving.busy() {
            let (done, total) = (self.move_done.load(Ordering::Relaxed), self.move_total.load(Ordering::Relaxed));
            if total > 0 {
                format!("Moving the game... {}%", done * 100 / total)
            } else {
                "Moving the game...".into()
            }
        } else {
            let launching = self.launch.busy();
            pack_downloads(
                (self.roster.busy() || launching).then_some(&*self.roster_progress),
                (self.art.busy() || launching).then_some(&*self.art_progress),
            )
        };
        self.view.toast = if self.toast_at.elapsed() < TOAST_FOR { self.toast.clone() } else { String::new() };
        if std::env::var_os("NHLLAUNCHER_DEMO").is_some() {
            demo(&mut self.view);
        }
    }

    /// The Profile page's banners: the collection every BANNERS_EVERY while it's up, and what a redeem or an equip said.
    fn poll_banners(&mut self, on_page: bool) {
        if self.banners_for != self.cfg.token {
            // Another account (or signed out): nothing of the last one stays.
            self.banners_for = self.cfg.token.clone();
            self.banners_at = None;
            self.view.banners = Value::Null;
            self.view.name_colors = Value::Null;
            self.view.banners_failed = false;
            self.view.banner_won.clear();
        }
        if let Some(r) = self.banner_redeem.take() {
            let won = r.str("unlocked");
            if r.token != self.cfg.token {
                // the last account's
            } else if r.ok() && !won.is_empty() {
                launcher_log::line(format!("banner redeemed: {won}"));
                // Shown as unlocked at once; the next answer has the rest.
                if let Some(rows) = self.view.banners.get_mut("backgrounds").and_then(Value::as_array_mut) {
                    for row in rows.iter_mut().filter(|b| b.get("id").and_then(Value::as_str) == Some(won.as_str())) {
                        row["unlocked"] = json!(true);
                        row["granted"] = json!(true);
                        row["progress"] = json!(1);
                    }
                    self.view.banners["redeem"] = r.body.get("redeem").cloned().unwrap_or(Value::Null);
                }
                self.view.banner_won = won;
                self.view.banners_won += 1;
            } else if !self.signed_out(&r) {
                self.toast(r.error);
            }
            self.banners_at = None;
        }
        if let Some(r) = self.banner_equip.take() {
            if r.token != self.cfg.token {
                // the last account's
            } else if r.ok() {
                if self.view.banners.is_object() {
                    self.view.banners["equipped"] = json!(r.str("equipped"));
                }
            } else if !self.signed_out(&r) {
                self.toast(r.error);
            }
            self.banners_at = None;
        }
        if let Some(r) = self.name_color_equip.take() {
            if r.token != self.cfg.token {
                // the last account's
            } else if r.ok() {
                if self.view.name_colors.is_object() {
                    self.view.name_colors["equipped"] = json!(r.str("equipped"));
                }
            } else if !self.signed_out(&r) {
                self.toast(r.error);
            }
            self.banners_at = None;
        }
        if let Some(r) = self.name_colors.take() {
            // Kept when a request fails; one from before an equip would undo what is shown.
            if r.token == self.cfg.token && r.ok() && !self.name_color_equip.busy() && self.banners_at.is_some() {
                self.view.name_colors = r.body;
            }
        }
        if !self.name_color_equip.busy() {
            self.view.name_color_equipping.clear();
        }
        // An answer from before a redeem or an equip would undo what is shown: dropped, and asked for again.
        let changing = self.banner_redeem.busy() || self.banner_equip.busy() || self.name_color_equip.busy();
        if let Some(r) = self.banners.take() {
            if r.token == self.cfg.token && !changing && self.banners_at.is_some() {
                self.view.banners_failed = !r.ok();
                if r.ok() {
                    self.view.banners = r.body;
                } else {
                    self.signed_out(&r);
                }
            }
        }
        if on_page && !changing && !self.banners.busy() && self.banners_at.is_none_or(|t| t.elapsed() > BANNERS_EVERY) {
            // fresh: with the game that just ended.
            let work = self.api("GET", "/api/card-backgrounds?fresh=1".into(), None);
            self.banners.run(work);
            let work = self.api("GET", "/api/name-colors".into(), None);
            self.name_colors.run(work);
            self.banners_at = Some(Instant::now());
        }
        self.view.banners_busy = self.banners.busy();
        self.view.banner_redeeming = self.banner_redeem.busy();
        if !self.banner_equip.busy() {
            self.view.banner_equipping.clear();
        }
    }

    /// The friends list and who's online, from the server's last answers.
    fn refresh_people(&mut self) {
        let (friends, online, user) = &self.people_from;
        if *friends == self.friends_body && *online == self.online_body && *user == self.cfg.username {
            return; // nothing new: rebuilt only when an answer or the username changes
        }
        self.people_from = (self.friends_body.clone(), self.online_body.clone(), self.cfg.username.clone());
        let body = &self.friends_body;
        let friends: Vec<Friend> = body
            .get("friends")
            .and_then(Value::as_array)
            .map(|list| {
                list.iter()
                    .map(|f| {
                        let name = f.get("username").and_then(Value::as_str).unwrap_or("");
                        Friend {
                            name: name.into(),
                            initial: initial(name),
                            avatar: f.get("avatar").and_then(Value::as_str).unwrap_or("").into(),
                            online: f.get("online").and_then(Value::as_bool).unwrap_or(false),
                            status: f.get("status").and_then(Value::as_str).unwrap_or("").into(),
                        }
                    })
                    .collect()
            })
            .unwrap_or_default();
        self.view.friends_online = friends.iter().filter(|f| f.online).count() as i32;
        self.view.friends = friends;
        let incoming = string_list(body, "incoming");
        self.view.incoming_requests = incoming.len() as i32;
        self.view.incoming = incoming;
        self.view.outgoing = string_list(body, "outgoing");
        self.view.request_avatars = body
            .get("avatars")
            .and_then(Value::as_object)
            .map(|m| m.iter().filter_map(|(k, v)| Some((k.clone(), v.as_str()?.to_string()))).collect())
            .unwrap_or_default();
        self.view.friends_loaded = body.is_object();

        let me = self.cfg.username.to_lowercase();
        let among = |key: &str, name: &str| {
            let n = name.to_lowercase();
            body.get(key).and_then(Value::as_array).is_some_and(|list| {
                list.iter()
                    .any(|v| v.as_str().or_else(|| v.get("username").and_then(Value::as_str)).is_some_and(|f| f.to_lowercase() == n))
            })
        };
        self.view.online_players = self
            .online_body
            .get("players")
            .and_then(Value::as_array)
            .map(|list| {
                list.iter()
                    .filter_map(|p| {
                        let name = p.get("username").and_then(Value::as_str)?;
                        let relation = if name.to_lowercase() == me {
                            "You"
                        } else if among("friends", name) {
                            "Friend"
                        } else if among("outgoing", name) {
                            "Request sent"
                        } else if among("incoming", name) {
                            "Wants to be friends"
                        } else {
                            ""
                        };
                        Some(OnlinePlayer {
                            name: name.into(),
                            initial: initial(name),
                            avatar: p.get("avatar").and_then(Value::as_str).unwrap_or("").into(),
                            in_game: p.get("in_game").and_then(Value::as_bool).unwrap_or(false),
                            status: p.get("status").and_then(Value::as_str).unwrap_or("").into(),
                            relation: relation.into(),
                        })
                    })
                    .collect()
            })
            .unwrap_or_default();
    }

    /// The graphics choices, as the game's settings file has them now.
    fn refresh_graphics(&mut self) {
        let gs = self.game_settings().clone();
        #[cfg(target_os = "macos")]
        let graphics = Graphics::read(&gs);
        #[cfg(target_os = "macos")]
        let (fps, effect, (w, h), display) = (graphics.fps, graphics.effect.to_owned(), graphics.size, graphics.display);
        #[cfg(not(target_os = "macos"))]
        let (fps, effect, (w, h), display) = {
            let fps = gs.int("fps_cap", -1); // uncapped unless chosen (nhl_settings.h)
            let effect = gs.str("ffx_effect", "bilinear");
            let (w, h) = (gs.int("window_width", 1920), gs.int("window_height", 1080));
            // As the game reads it (nhl_settings.h LoadDisplayMode): display_mode, else the old switch.
            let display = match gs.int("display_mode", -1) {
                m @ 0..=2 => m,
                _ => gs.bool("fullscreen", false) as i32,
            };
            (fps, effect, (w, h), display)
        };
        let mic = gs.str("voice_input_device", "");
        let pad: BTreeMap<String, i32> = PAD_INTS
            .iter()
            .map(|&(k, default, lo, hi)| {
                let v = gs.int(k, default);
                (k.to_string(), if (lo..=hi).contains(&v) { v } else { default })
            })
            .collect();
        let remap = gs.str("pad_remap", "");
        // The stored layout: Auto (the game's own detection), Xbox, Switch, PlayStation,
        // or Custom (the manual pad_remap). Empty is the default: Auto, unless a manual
        // remap is set.
        let layout = layout_view(&gs.str("pad_layout", ""), &remap);
        let sony = rinkside_core::pad::sony_pad_connected();
        let switch_pad = rinkside_core::pad::switch_pad_connected();
        let pad_raw: Vec<String> = rinkside_core::pad::raw_face_inputs().iter().map(|s| s.to_string()).collect();
        // Defaults as the game's (nhl_settings.h, the SDK's vsync cvar, nhllegacy_app.h).
        let hud = (
            gs.bool("vsync", true),
            gs.bool("shadow_filter_linear", true),
            gs.bool("show_fps", true),
            gs.bool("show_ping", true),
            gs.int("hud_corner", 1),
            gs.bool("hud_box", false),
            gs.bool("hud_details", false),
            gs.bool("goal_cards", true),
        );
        #[cfg(target_os = "macos")]
        let engine = {
            let choices = Engine::available();
            let selected = graphics.engine;
            (choices.len() > 1, choices.iter().position(|&e| e == selected).unwrap_or(0), false)
        };
        #[cfg(not(target_os = "macos"))]
        let engine = (
            Path::new(&self.cfg.install_dir).join("shaderc_shared.dll").is_file(),
            gs.bool("direct_renderer", false),
            gs.bool("direct_renderer_failed", false),
        );
        let key = format!(
            "{engine:?}/{fps}/{display}/{w}x{h}/{}/{}/{effect}/{}/{}/{mic}/{}/{}/{pad:?}/{remap}/{layout}/{sony}/{switch_pad}/{pad_raw:?}/{}/{}/{hud:?}",
            gs.int("supersampling", 1),
            if cfg!(target_os = "macos") { gs.bool("macos_metal4_1080p", false) } else { gs.bool("render_1080p", false) },
            gs.int("anisotropic", 5),
            gs.bool("fxaa", false),
            self.mic_names.join("\n"),
            gs.bool("voice", true),
            gs.bool("pad_mute_p2", false),
            gs.bool("menu_kbm", true)
        );
        if self.settings_key == key {
            return;
        }
        let v = &mut self.view;
        v.fps_index = FPS_CAPS.iter().position(|&c| c == fps).unwrap_or(0) as i32;
        v.display_index = display;
        #[cfg(target_os = "macos")]
        {
            let heights = graphics.engine.render_heights();
            v.mac_resolutions = heights.iter().map(|h| format!("{h}p ({} × {h})", h * 16 / 9)).collect();
            v.render_index = heights.iter().position(|&h| h == graphics.render_height).unwrap_or(0) as i32;
            v.mac_engines = Engine::available().iter().map(|e| e.name().to_string()).collect();
        }
        v.engine_available = engine.0;
        v.engine_index = engine.1 as i32;
        v.engine_failed = engine.2;
        let mut sizes: Vec<String> = WINDOW_SIZES.iter().map(|(w, h)| format!("{w} x {h}")).collect();
        let size_index = match WINDOW_SIZES.iter().position(|&s| s == (w, h)) {
            Some(i) => i,
            None => {
                sizes.push(format!("{w} x {h}"));
                sizes.len() - 1
            }
        };
        v.window_sizes = sizes;
        v.window_size_index = size_index as i32;
        #[cfg(not(target_os = "macos"))]
        {
            v.render_index = if gs.bool("render_1080p", false) {
                1
            } else if gs.int("supersampling", 1) >= 2 {
                2
            } else {
                0
            };
        }
        let names = App::upscale_names(&effect);
        v.upscale_index = EFFECTS.iter().position(|&e| e == effect).unwrap_or(names.len() - 1) as i32;
        v.upscale_names = names;
        let aniso = gs.int("anisotropic", 5);
        v.aniso_index = if (0..=5).contains(&aniso) { aniso } else { 5 };
        v.aa_index = gs.bool("fxaa", false) as i32;
        v.vsync = hud.0;
        v.soft_shadows = hud.1;
        v.hud_fps = hud.2;
        v.hud_ping = hud.3;
        v.hud_corner = if (0..=3).contains(&hud.4) { hud.4 } else { 1 };
        v.hud_box = hud.5;
        v.hud_details = hud.6;
        v.goal_cards = hud.7;
        // Voice chat's microphone: the Windows default, or one by name (one that isn't
        // plugged in now stays chosen and shows as such; the game then uses the default).
        let mut inputs = vec!["System default".to_string()];
        inputs.extend(self.mic_names.iter().cloned());
        v.voice_input_index = if mic.is_empty() {
            0
        } else if let Some(i) = self.mic_names.iter().position(|n| n.eq_ignore_ascii_case(&mic)) {
            i as i32 + 1
        } else {
            inputs.push(format!("{mic} (not connected)"));
            inputs.len() as i32 - 1
        };
        v.voice_inputs = inputs;
        v.voice_enabled = gs.bool("voice", true);
        v.pad_values = pad;
        v.pad_remap = remap;
        v.pad_layout = layout.to_string();
        v.pad_sony = sony;
        v.pad_switch = switch_pad;
        v.pad_raw = pad_raw;
        v.pad_mute_p2 = gs.bool("pad_mute_p2", false);
        v.menu_kbm = gs.bool("menu_kbm", true);
        self.settings_key = key;
    }

    /// Removes a legacy launcher-generated face-button swap when the current automatic
    /// profile does not explicitly request one.  Controller family and VID/PID tell us
    /// which button glyphs to show, not the raw order delivered by the active Windows
    /// driver; only a verified profile may modify gameplay input.  Custom mappings always
    /// belong to the player and are never replaced or removed.
    fn sync_pad_remap(&mut self) {
        let marker = self.cfg.pad_remap_auto.clone();
        let want = rinkside_core::pad::switch_remap();
        let s = self.game_settings();
        let stored = s.str("pad_layout", "");
        let remap = s.str("pad_remap", "");
        if layout_view(&stored, &remap) == "custom" {
            return;
        }
        // A remap the launcher wrote, or one of its known remaps (the verified PowerA
        // profile, or the old blanket Switch swap) with no marker recorded yet, is the
        // launcher's: replaced or cleared as the pad changes.
        let ours = (!marker.is_empty() && remap == marker)
            || (marker.is_empty() && (remap == PAD_SWITCH_SWAP_OLD || remap == PAD_POWERA_REMAP));
        let mut set_marker: Option<String> = None;
        if let Some(want) = want {
            if remap.is_empty() || (ours && remap != want) {
                s.set_str("pad_remap", want);
                if stored.is_empty() {
                    s.set_str("pad_layout", "auto");
                }
                s.save();
                set_marker = Some(want.to_string());
            } else if stored.is_empty() {
                s.set_str("pad_layout", "auto");
                s.save();
            } else if remap == want && marker.is_empty() {
                // Adopt the verified profile's remap already in the ini as the launcher's.
                set_marker = Some(want.to_string());
            }
        } else if ours {
            s.set_str("pad_remap", "");
            s.save();
            set_marker = Some(String::new());
        }
        if let Some(m) = set_marker {
            self.cfg.pad_remap_auto = m;
            self.cfg.save();
        }
    }

    /// Controller settings: `values` maps `pad_*` keys to their new values, so a preset
    /// is one save. A value out of range or of the wrong kind is skipped. `pad_layout`
    /// picks the icon set (Auto, Xbox, Switch, PlayStation, or Custom for the manual
    /// remap). Auto never guesses a gameplay remap from controller appearance; picking
    /// Custom starts the player from an identity mapping.
    fn set_controller(&mut self, values: &Value) {
        let Some(values) = values.as_object() else { return };
        let s = self.game_settings();
        let old_layout = layout_view(&s.str("pad_layout", ""), &s.str("pad_remap", "")).to_string();
        for (key, value) in values {
            if let Some(&(_, _, lo, hi)) = PAD_INTS.iter().find(|p| p.0 == key) {
                if let Some(v) = value.as_i64().filter(|v| (lo as i64..=hi as i64).contains(v)) {
                    s.set_int(key, v as i32);
                }
            } else if key == "pad_mute_p2" || key == "menu_kbm" {
                if let Some(on) = value.as_bool() {
                    s.set_bool(key, on);
                }
            } else if key == "pad_remap" {
                let list = value.as_str().unwrap_or("");
                let names: Vec<&str> = list.split(',').collect();
                let identity = names == PAD_BUTTONS;
                if list.is_empty() || identity {
                    s.set_str(key, "");
                } else if names.len() == PAD_BUTTONS.len() && names.iter().all(|n| PAD_BUTTONS.contains(n)) {
                    s.set_str(key, list);
                }
            } else if key == "pad_layout" {
                if let Some(layout) = value.as_str() {
                    let layout = match layout {
                        "" | "auto" | "xbox" | "switch" | "playstation" | "custom" => layout,
                        _ => continue,
                    };
                    s.set_str("pad_layout", layout);
                }
            }
        }
        let mut saved = s.save();
        let new_layout = s.str("pad_layout", "");
        let new_remap = s.str("pad_remap", "");
        // A remap sent here is the player's own, not the launcher's: marked "user" so it is
        // kept even when it equals the old swap.
        let mut marker = self.cfg.pad_remap_auto.clone();
        let ours = (!marker.is_empty() && new_remap == marker)
            || (marker.is_empty() && (new_remap == PAD_SWITCH_SWAP_OLD || new_remap == PAD_POWERA_REMAP));
        if values.contains_key("pad_remap") {
            marker = if new_remap.is_empty() { String::new() } else { PAD_REMAP_USER.to_string() };
        }
        // Picking Custom hands the face buttons back to the player: a Switch pad's swap
        // written by the launcher is cleared, so Custom starts from identity. A remap
        // sent in the same call is the player's own and is kept.
        if !values.contains_key("pad_remap") && new_layout == "custom" && old_layout != "custom" && ours {
            let s = self.game_settings();
            s.set_str("pad_remap", "");
            saved = s.save();
            marker.clear();
        }
        if marker != self.cfg.pad_remap_auto {
            self.cfg.pad_remap_auto = marker;
            self.cfg.save();
        }
        self.saved_voice_setting(saved);
        self.sync_pad_remap();
        // The answer to this call carries the saved values (a preset's name, "Custom").
        self.refresh_graphics();
    }

    /// Once the game's files are free: Enhanced graphics an older launcher put on is made again.
    fn update_graphics_mod(&mut self) {
        if !self.graphics_mod_check || !self.cfg.installed() || self.game_running() || self.busy_with_game_files() {
            return;
        }
        self.graphics_mod_check = false;
        let install = self.install_path();
        if !graphics_mod::outdated(&install) {
            return;
        }
        self.toast("Updating Enhanced graphics: up to a minute");
        self.graphics_mod_job.run(move || graphics_mod::update(&install).unwrap_or_else(|e| format!("Enhanced graphics: {e}")));
    }

    fn set_graphics_mod(&mut self, on: bool) {
        if !self.mods_can_change() {
            return;
        }
        let install = self.install_path();
        if on {
            self.toast("Making Enhanced graphics from your game files: up to a minute");
        }
        self.graphics_mod_job.run(move || graphics_mod::set(&install, on).unwrap_or_else(|e| format!("Enhanced graphics: {e}")));
    }

    /// Voice chat on or off (the game's `voice`, which its F1 menu also switches).
    fn set_voice_enabled(&mut self, on: bool) {
        let s = self.game_settings();
        s.set_bool("voice", on);
        let saved = s.save();
        self.saved_voice_setting(saved);
    }

    /// Voice chat's microphone, picked in Settings: 0 is the Windows default.
    fn set_voice_input(&mut self, index: i32) {
        let name = match index {
            i if i >= 1 && (i as usize) <= self.mic_names.len() => self.mic_names[i as usize - 1].clone(),
            i if i >= 1 => return, // the "(not connected)" entry: unchanged
            _ => String::new(),
        };
        let s = self.game_settings();
        s.set_str("voice_input_device", &name);
        let saved = s.save();
        self.saved_voice_setting(saved);
    }

    fn saved_voice_setting(&mut self, saved: bool) {
        self.settings_at = Instant::now();
        self.settings_key.clear();
        let running = self.game_running();
        self.toast(match (saved, running) {
            (true, true) => "Saved - restart the game to apply",
            (true, false) => "Saved",
            (false, _) => "Couldn't save the game's settings (is the install folder writable?)",
        });
    }
}

fn string_list(body: &Value, key: &str) -> Vec<String> {
    body.get(key)
        .and_then(Value::as_array)
        .map(|a| a.iter().filter_map(Value::as_str).map(String::from).collect())
        .unwrap_or_default()
}

/// The friends list as it will be once the server takes `method` for `name`:
/// accepting moves a request into the friends, removing drops the name everywhere.
fn guess_friend_change(body: &mut Value, method: &str, name: &str) {
    let Some(map) = body.as_object_mut() else { return };
    let same = |v: &Value| {
        v.as_str().or_else(|| v.get("username").and_then(Value::as_str)).is_some_and(|n| n.eq_ignore_ascii_case(name))
    };
    let incoming = map.get("incoming").and_then(Value::as_array).is_some_and(|l| l.iter().any(same));
    if method == "DELETE" || incoming {
        for key in ["incoming", "outgoing", "friends"] {
            if let Some(list) = map.get_mut(key).and_then(Value::as_array_mut) {
                list.retain(|v| !same(v));
            }
        }
    }
    if method != "DELETE" && incoming {
        let avatar = map.get("avatars").and_then(|a| a.get(name)).cloned().unwrap_or(json!(""));
        if let Some(friends) = map.get_mut("friends").and_then(Value::as_array_mut) {
            let at = friends
                .iter()
                .position(|f| f.get("username").and_then(Value::as_str).is_some_and(|n| n.to_lowercase() > name.to_lowercase()))
                .unwrap_or(friends.len());
            friends.insert(at, json!({"username": name, "online": false, "status": null, "avatar": avatar}));
        }
    }
}

/// A person's first letter, for their avatar.
fn initial(name: &str) -> String {
    name.chars().next().map(|c| c.to_uppercase().collect()).unwrap_or_default()
}

/// Whether the game can be installed and played here. NHLLAUNCHER_PREVIEW_MAC=1
/// shows the Mac version of the pages on any system.
fn game_runs_here() -> bool {
    rinkside_core::GAME_RUNS_HERE && std::env::var_os("NHLLAUNCHER_PREVIEW_MAC").is_none()
}

/// The game is built for x86-64-v3 (tools/build/_build_vk_opt.bat): on an older processor it dies at
/// start with an illegal instruction and no message. The first feature this one lacks, if any.
fn missing_cpu_feature() -> Option<&'static str> {
    #[cfg(target_arch = "x86_64")]
    {
        if !is_x86_feature_detected!("avx2") {
            return Some("AVX2");
        }
        if !is_x86_feature_detected!("fma") {
            return Some("FMA");
        }
        if !is_x86_feature_detected!("bmi1") || !is_x86_feature_detected!("bmi2") {
            return Some("BMI");
        }
        if !is_x86_feature_detected!("lzcnt") {
            return Some("LZCNT");
        }
        if !is_x86_feature_detected!("f16c") {
            return Some("F16C");
        }
    }
    None
}

// ---------------------------------------------------------------- window --

/// The view as the window first draws it.
#[tauri::command]
pub fn snapshot(app: tauri::State<'_, Shared>) -> View {
    let mut a = app.lock().unwrap();
    a.tick();
    a.view.clone()
}

/// A button, field or switch; answers with the view after it.
#[tauri::command]
pub fn call(app: tauri::State<'_, Shared>, action: String, args: Option<Value>) -> View {
    let mut a = app.lock().unwrap();
    a.call(&action, &args.unwrap_or(Value::Null));
    a.view.clone()
}

/// Starts the tick: every 100 ms, the view goes to the window when it changed.
pub fn start(handle: AppHandle, app: Shared) {
    app.lock().unwrap().handle = Some(handle.clone());
    let h = handle.clone();
    std::thread::spawn(move || {
        let mut last = View::default();
        loop {
            std::thread::sleep(Duration::from_millis(100));
            let (changed, quit) = {
                let mut a = app.lock().unwrap();
                a.tick();
                let changed = a.view != last;
                if changed {
                    last = a.view.clone();
                }
                (changed, a.quit)
            };
            if changed {
                let _ = handle.emit("state", &last);
            }
            if quit {
                handle.exit(0);
                break;
            }
        }
    });
    // The window shows itself once it has drawn; this is in case it can't.
    std::thread::spawn(move || {
        std::thread::sleep(Duration::from_millis(2500));
        if let Some(w) = h.get_webview_window("main") {
            if !w.is_visible().unwrap_or(true) {
                let _ = w.show();
            }
        }
    });
}

/// The last `max` bytes of a file, read from there: a game log can be large.
fn read_tail(path: &Path, max: u64) -> std::io::Result<Vec<u8>> {
    use std::io::{Read, Seek, SeekFrom};
    let mut file = std::fs::File::open(path)?;
    let len = file.metadata()?.len();
    file.seek(SeekFrom::Start(len.saturating_sub(max)))?;
    let mut out = Vec::new();
    file.take(max).read_to_end(&mut out)?;
    Ok(out)
}

/// Signs in to the staging server with this main-server session, which staging checks with
/// the main server: {"token", "username"} of the dev's staging account. On a job thread.
fn main_sign_in(staging: &str, main_token: &str) -> HttpResult {
    http::request("POST", staging, "/api/auth/main", Body::Json(&json!({"token": main_token})), "")
}

/// The Discord browser flow, on a job thread: start it, open the Discord page,
/// then ask for the outcome until there is one (or it's cancelled: status 499).
fn discord_flow(server: &str, token: &str, mode: &str, cancel: &AtomicBool, code: &Mutex<String>) -> HttpResult {
    let start = http::request("POST", server, "/api/discord/start", Body::Json(&json!({"mode": mode})), token);
    if !start.ok() {
        return start;
    }
    let url = start.str("url");
    if !url.starts_with("https://discord.com/") {
        let mut r = HttpResult::done(String::new());
        r.status = 502;
        r.error = "The server sent an unexpected sign-in address".into();
        return r;
    }
    *code.lock().unwrap() = start.str("code");
    open_url(&url);
    let poll = json!({"poll": start.str("poll")});
    let until = Instant::now() + Duration::from_secs(10 * 60);
    loop {
        for _ in 0..15 {
            if cancel.load(Ordering::Relaxed) {
                let mut r = HttpResult::done(String::new());
                r.status = 499;
                return r;
            }
            std::thread::sleep(Duration::from_millis(100));
        }
        let r = http::request("POST", server, "/api/discord/poll", Body::Json(&poll), "");
        // A dropped connection is retried; anything else is the outcome.
        if (r.ok() && r.str("status") != "pending") || (!r.ok() && r.status != 0) {
            return r;
        }
        if Instant::now() > until {
            let mut r = HttpResult::done(String::new());
            r.status = 408;
            r.error = "Discord sign-in timed out; try again".into();
            return r;
        }
    }
}

/// The "Buy us a coffee" button in the top bar.
const KOFI_URL: &str = "https://ko-fi.com/rinksidedevs";

/// Opens a web address in the browser. On Linux through xdg-open, so the
/// browser starts outside the AppImage's GTK (launch::outside_appimage).
fn open_url(url: &str) {
    if cfg!(target_os = "linux") {
        let mut cmd = std::process::Command::new("xdg-open");
        cmd.arg(url).stdin(std::process::Stdio::null()).stdout(std::process::Stdio::null()).stderr(std::process::Stdio::null());
        rinkside_core::launch::outside_appimage(&mut cmd);
        let _ = cmd.spawn();
    } else {
        let _ = open::that_detached(url);
    }
}

/// NHLLAUNCHER_DEMO=1: sample data on every page, for reviewing the design
/// without a server or an install.
fn demo(v: &mut View) {
    use crate::view::{ModRow, RecentGame};
    let mode = std::env::var("NHLLAUNCHER_DEMO").unwrap_or_default();
    if mode == "music-edit" && !v.music_slots.is_empty() {
        v.music_edit = crate::view::MusicEdit {
            name: "Heroes".into(),
            slots: vec![0, 1, 2],
            src: String::new(),
            seconds: 215.4,
            suggest_gain: 4.5,
            loudness_note: "Your song is 5 dB quieter than the song it replaces".into(),
        };
        v.music_preview_label = "Heroes (not in the game yet)".into();
    }
    v.playtime_secs = 387_000;
    v.playtime_recent_secs = 108_720;
    v.playtime_text = playtime::format_hours(v.playtime_secs);
    v.playtime_recent_text = playtime::format_hours(v.playtime_recent_secs);
    let row = |id: &str, name: &str, version: &str, author: &str, files: i32, tags: &[&str], on: bool, rosters: bool| ModRow {
        id: id.into(),
        name: name.into(),
        version: version.into(),
        author: author.into(),
        description: String::new(),
        files,
        tags: tags.iter().map(|t| t.to_string()).collect(),
        on,
        has_rosters: rosters,
        rosters_in_use: false,
        roster_saves: 0,
    };
    v.mods = vec![
        row("legacy-classic", "Legacy Classic Mod", "1.0", "Sean", 412, &["Rosters", "Menus", "Textures"], true, true),
        row("arena-music", "Arena & Menu Music Revamp", "1.2", "Sean", 96, &["Audio"], true, false),
        row("retro-boards", "Retro Boards", "", "", 14, &["Textures"], false, false),
    ];
    if v.pad_values.is_empty() {
        v.pad_values = PAD_INTS.iter().map(|&(k, default, _, _)| (k.to_string(), default)).collect();
    }
    // NHLLAUNCHER_DEMO=signedout: installed, nobody signed in (discordwait: waiting
    // on a Discord sign-in in the browser).
    if mode == "signedout" || mode == "discordwait" {
        v.signed_in = false;
        v.username.clear();
        v.incoming_requests = 0;
        v.installed = true;
        v.current_install = r"D:\Games\NHL Legacy".into();
        v.server = rinkside_core::config::WEBSITE.into();
        v.discord_busy = mode == "discordwait";
        v.discord_code = if mode == "discordwait" { "K7P-4QX".into() } else { String::new() };
        return;
    }
    v.signed_in = true;
    v.username = "RinkRat".into();
    v.initial = "R".into();
    // NHLLAUNCHER_DEMO=unlinked: signed in without Discord.
    if mode != "unlinked" {
        v.discord_name = "rinkrat".into();
        v.discord_avatar = "https://cdn.discordapp.com/embed/avatars/2.png".into();
    }
    v.has_password = true;
    v.installed = true;
    v.current_install = r"D:\Games\NHL Legacy".into();
    if mode == "classic" {
        v.classic_rosters = true;
    }
    v.server_host = "zamboni.gg".into();
    v.profile = Profile {
        loaded: true,
        username: "RinkRat".into(),
        joined: "2025-09-14".into(),
        elo: 1184,
        rank: "Starter".into(),
        rank_index: 2,
        placed: true,
        placement: String::new(),
        wins: 23,
        losses: 14,
        draws: 3,
        games: 40,
        goals_for: 131,
        goals_against: 102,
        avatar: v.discord_avatar.clone(),
    };
    let game = |o: &str, elo: i32, score: &str, result: i32, e: &str, tone: i32| RecentGame {
        opponent: o.into(),
        opponent_elo: elo,
        score: score.into(),
        result,
        elo_text: e.into(),
        elo_tone: tone,
    };
    v.recent = vec![
        game("mapleleafs_fan", 1210, "4  -  2", 1, "1184  +14", 1),
        game("bigbadbruins", 1120, "1  -  3", 2, "1170  -11", 2),
        game("habs4life", 990, "2  -  2", 3, "Unranked", 0),
        game("oilerz", 1302, "5  -  4", 1, "1181  +19", 1),
    ];
    let pic = |n: &str| match n {
        "bigbadbruins" => "https://cdn.discordapp.com/embed/avatars/0.png".to_string(),
        "oilerz" => "https://cdn.discordapp.com/embed/avatars/4.png".to_string(),
        "sniper99" => "https://cdn.discordapp.com/embed/avatars/1.png".to_string(),
        _ => String::new(),
    };
    let friend = |n: &str, online: bool, status: &str| Friend {
        name: n.into(),
        initial: initial(n),
        avatar: pic(n),
        online,
        status: status.into(),
    };
    v.friends = vec![
        friend("bigbadbruins", true, "Queue: Ranked"),
        friend("habs4life", false, ""),
        friend("oilerz", true, "Playing Versus"),
    ];
    v.friends_online = 2;
    let player = |n: &str, in_game: bool, status: &str, relation: &str| OnlinePlayer {
        name: n.into(),
        initial: initial(n),
        avatar: if n == "RinkRat" { v.discord_avatar.clone() } else { pic(n) },
        in_game,
        status: status.into(),
        relation: relation.into(),
    };
    v.online_players = vec![
        player("bigbadbruins", true, "Queue: Ranked", "Friend"),
        player("RinkRat", false, "In launcher", "You"),
        player("sniper99", true, "Playing Team Play", ""),
        player("twigs", false, "In launcher", ""),
    ];
    v.live = vec![
        LiveItem { what: "EASHL Drop-In".into(), detail: "4 spots open".into(), tone: "open".into() },
        LiveItem { what: "Ranked".into(), detail: "2 searching".into(), tone: String::new() },
    ];
    v.live.push(LiveItem { what: "3 games".into(), detail: "on now".into(), tone: "games".into() });
    let p = |n: &str, pic: &str| json!({"username": n, "avatar": pic});
    let pic = "https://cdn.discordapp.com/embed/avatars/2.png";
    let at = |n: &str, position: &str| json!({"username": n, "avatar": "", "position": position});
    v.lobbies = json!({
        "queues": [{"mode": "Ranked", "players": 2}],
        "games": [
            {"mode": "EASHL Club", "playing": true, "minutes": 31, "capacity": 12,
             "players": [p("Night_Owl", pic), p("Sens_Army", ""), p("Ice_Dog", ""), p("Top_Shelf", "")],
             "clubs": [{"name": "Night Owls", "players": [p("Night_Owl", pic), p("Sens_Army", "")]},
                       {"name": "Ice Dogs", "players": [p("Ice_Dog", ""), p("Top_Shelf", "")]}],
             "sides": {"away": [at("Night_Owl", "C"), at("Sens_Army", "G")], "home": [at("Ice_Dog", "LW"), at("Top_Shelf", "RD")]},
             "score": {"away": "NOWL", "home": "ICED", "away_score": 4, "home_score": 4, "period": "OT", "clock": "2:15"}},
            {"mode": "Ranked", "playing": true, "minutes": 14, "capacity": 2, "players": [p("RinkRat", ""), p("sens_army", "")],
             "clubs": null, "score": {"away": "ANA", "home": "VAN", "away_score": 1, "home_score": 3, "period": "2nd", "clock": "8:42"}},
            {"mode": "Versus", "playing": true, "minutes": 2, "capacity": 2, "players": [p("twigs", ""), p("sniper99", "")],
             "clubs": null, "score": null},
            {"mode": "EASHL Drop-In", "playing": false, "minutes": 0, "capacity": 12, "players": [p("habs4life", ""), p("oilerz", "")],
             "clubs": null, "score": null}
        ],
        "rooms": [{"name": "Versus Lobby", "kind": "versus", "locked": false, "capacity": 100, "host": "",
                   "members": [{"username": "bigbadbruins", "avatar": pic, "status": "In menus"},
                               {"username": "oilerz", "avatar": "", "status": "Playing Versus"}]}],
        "players": 2
    });
    let random = ["capybara_spa", "beam_me_up", "donut_shop", "great_wave", "ghost_party"];
    let bg = |id: &str, stat: &str, need: i32, progress: i32| json!({"id": id, "stat": stat, "need": need, "progress": progress,
        "granted": false, "unlocked": progress >= need});
    let mut backgrounds = vec![bg("classic", "", 0, 0), bg("retro_arcade", "goals", 25, 31), bg("northern_lights", "assists", 50, 22)];
    backgrounds.extend(random.iter().enumerate().map(|(i, id)| bg(id, "random", 1, (i < 3) as i32)));
    v.banners = json!({"equipped": "beam_me_up", "line": true, "backgrounds": backgrounds,
        "redeem": {"games": 23, "every": 5, "earned": 4, "used": 3, "available": 1, "next_in": 2, "left": 37}});
    let color = |id: &str, name: &str, color: i32, glow: Option<i32>, how: &str, unlocked: bool| {
        json!({"id": id, "name": name, "color": color, "glow": glow, "how": how, "unlocked": unlocked})
    };
    v.name_colors = json!({"equipped": "gold", "colors": [
        color("auto", "Automatic", 0xB87400, Some(0xFFC52E), "Your best: leaderboard place, role, then rank", true),
        color("gold", "Gold", 0xB87400, Some(0xFFC52E), "While you're 1st on a leaderboard", true),
        color("bronze", "Bronze", 0xA6441A, Some(0xFF9455), "While you're 3rd on a leaderboard", false),
        color("all_star", "All-Star", 0x6330B5, Some(0x6330B5), "While you're All-Star in ranked (from 1300 rating)", false),
        color("rank", "Starter", 0x0643A3, None, "Your rank's, and changes with it", true),
        color("rookie", "Rookie", 0x2B2F36, None, "While you're Rookie in ranked", false)]});
    v.friends_loaded = true;
    v.incoming = vec!["sens_army".into()];
    v.incoming_requests = 1;
    v.outgoing = vec!["canucks99".into()];
}

/// What /api/lobbies says, as the Play page's live line (at most four items): open
/// drop-ins, who's searching and how many games are on (which opens the Lobbies page).
fn live_items(body: &Value) -> Vec<LiveItem> {
    let mut items = Vec::new();
    let mut playing = 0;
    for g in body.get("games").and_then(Value::as_array).into_iter().flatten() {
        let mode = g.get("mode").and_then(Value::as_str).unwrap_or("");
        let players = g.get("players").and_then(Value::as_array).map_or(0, Vec::len) as i64;
        let capacity = g.get("capacity").and_then(Value::as_i64).unwrap_or(0);
        let live = g.get("playing").and_then(Value::as_bool).unwrap_or(false);
        if live {
            playing += 1;
        } else if mode.starts_with("EASHL Drop") && capacity > players {
            let open = capacity - players;
            items.push(LiveItem {
                what: mode.into(),
                detail: format!("{open} {} open", if open == 1 { "spot" } else { "spots" }),
                tone: "open".into(),
            });
        }
    }
    for q in body.get("queues").and_then(Value::as_array).into_iter().flatten() {
        let (Some(mode), Some(n)) = (q.get("mode").and_then(Value::as_str), q.get("players").and_then(Value::as_i64)) else {
            continue;
        };
        items.push(LiveItem { what: mode.into(), detail: format!("{n} searching"), tone: String::new() });
    }
    items.truncate(3);
    if playing > 0 {
        items.push(LiveItem {
            what: format!("{playing} {}", if playing == 1 { "game" } else { "games" }),
            detail: "on now".into(),
            tone: "games".into(),
        });
    }
    items
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn staging_sign_in_sends_the_main_session() {
        use std::io::{Read, Write};
        let listener = std::net::TcpListener::bind("127.0.0.1:0").unwrap();
        let base = format!("http://{}", listener.local_addr().unwrap());
        let server = std::thread::spawn(move || {
            let (mut s, _) = listener.accept().unwrap();
            let mut got = Vec::new();
            let mut buf = [0u8; 4096];
            // One small request: read until its JSON body has arrived.
            while !got.ends_with(b"}") {
                let n = s.read(&mut buf).unwrap();
                assert!(n > 0, "request cut short");
                got.extend_from_slice(&buf[..n]);
            }
            let body = br#"{"token":"staging-tok","username":"Dev_1"}"#;
            write!(s, "HTTP/1.1 200 OK\r\nContent-Length: {}\r\nConnection: close\r\n\r\n", body.len()).unwrap();
            s.write_all(body).unwrap();
            String::from_utf8(got).unwrap()
        });
        let r = main_sign_in(&base, "main-tok");
        // Checked before the join: with no request made, the server thread would wait forever.
        assert_eq!((r.status, r.str("token"), r.str("username")), (200, "staging-tok".into(), "Dev_1".into()));
        let request = server.join().unwrap();
        assert!(request.starts_with("POST /api/auth/main "), "{request}");
        // The main token travels in the body only: it's no session of the staging server's.
        assert!(!request.to_ascii_lowercase().contains("authorization"), "{request}");
        assert!(request.ends_with(r#"{"token":"main-tok"}"#), "{request}");
    }

    #[test]
    fn controller_layout_view_shows_auto_or_custom_for_the_default() {
        assert_eq!(layout_view("", ""), "auto");
        assert_eq!(layout_view("", "B,A,Y,X,LB,RB,LT,RT,L3,R3,BACK,START,DPAD_UP,DPAD_DOWN,DPAD_LEFT,DPAD_RIGHT"), "custom");
        assert_eq!(layout_view("auto", ""), "auto");
        assert_eq!(layout_view("auto", "B,A,Y,X,LB,RB,LT,RT,L3,R3,BACK,START,DPAD_UP,DPAD_DOWN,DPAD_LEFT,DPAD_RIGHT"), "auto");
        assert_eq!(layout_view("xbox", ""), "xbox");
        assert_eq!(layout_view("switch", ""), "switch");
        assert_eq!(layout_view("playstation", ""), "playstation");
        assert_eq!(layout_view("custom", ""), "custom");
        assert_eq!(layout_view("custom", "B,A,Y,X,LB,RB,LT,RT,L3,R3,BACK,START,DPAD_UP,DPAD_DOWN,DPAD_LEFT,DPAD_RIGHT"), "custom");
        assert_eq!(layout_view("bogus", ""), "auto");
    }
}
