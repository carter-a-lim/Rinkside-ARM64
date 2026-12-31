//! Everything the window shows, sent to it as one JSON object (the "state"
//! event) whenever any of it changes.

use std::collections::BTreeMap;

use serde::Serialize;

#[derive(Serialize, Clone, Default, PartialEq)]
pub struct Friend {
    pub name: String,
    pub initial: String,
    /// Their Discord picture; "" shows the initial.
    pub avatar: String,
    pub online: bool,
    /// What they're doing ("In menus", "Queue: Ranked", "Playing Versus"); "" offline.
    pub status: String,
}

/// A line of what's going on online, for the Play page (/api/lobbies): "EASHL Drop-In"
/// with "4 spots open", "Ranked" with "2 searching", "3 games" with "being played".
#[derive(Serialize, Clone, Default, PartialEq)]
pub struct LiveItem {
    pub what: String,
    pub detail: String,
    /// "open": a game you can still join (shown first, in green); else "".
    pub tone: String,
}

/// Someone online now (/api/online).
#[derive(Serialize, Clone, Default, PartialEq)]
pub struct OnlinePlayer {
    pub name: String,
    pub initial: String,
    pub avatar: String,
    pub in_game: bool,
    pub status: String,
    /// "": can be added; else why not ("You", "Friend", "Request sent").
    pub relation: String,
}

#[derive(Serialize, Clone, Default, PartialEq)]
pub struct RecentGame {
    pub opponent: String,
    pub opponent_elo: i32,
    pub score: String,
    /// 0 = not final, 1 = win, 2 = loss, 3 = draw
    pub result: i32,
    pub elo_text: String,
    /// 0 = muted, 1 = gained, 2 = lost
    pub elo_tone: i32,
}

/// A mod in the library, in load order (the Mods page).
#[derive(Serialize, Clone, Default, PartialEq)]
pub struct ModRow {
    pub id: String,
    pub name: String,
    pub version: String,
    pub author: String,
    pub description: String,
    pub files: i32,
    /// What it changes: "Rosters", "Textures", "Menus", "Audio", "Other".
    pub tags: Vec<String>,
    /// Switched on: its files (all but its rosters) go into the game.
    pub on: bool,
    /// It carries rosters, which can be picked on the Rosters card.
    pub has_rosters: bool,
    /// Its rosters are the ones in use.
    pub rosters_in_use: bool,
    /// Roster saves in it, which go into the game's saves to load in the game.
    pub roster_saves: i32,
}

#[derive(Serialize, Clone, Default, PartialEq)]
pub struct Profile {
    pub loaded: bool,
    pub username: String,
    pub joined: String,
    pub elo: i32,
    pub rank: String,
    pub rank_index: i32,
    pub placed: bool,
    pub placement: String,
    pub wins: i32,
    pub losses: i32,
    pub draws: i32,
    pub games: i32,
    pub goals_for: i32,
    pub goals_against: i32,
    /// The Discord picture; "" when none.
    pub avatar: String,
}

#[derive(Serialize, Clone, Default, PartialEq)]
pub struct View {
    // --- Frame ---
    pub page: String,
    pub toast: String,
    /// "Updating... 40%" or the picture download.
    pub activity: String,
    pub signed_in: bool,
    pub username: String,
    pub initial: String,
    pub incoming_requests: i32,
    pub friends_open: bool,
    /// "light", "dark" or "system".
    pub theme: String,

    // --- Account ---
    pub auth_busy: bool,
    /// Signing in or linking with Discord: waiting on the browser.
    pub discord_busy: bool,
    /// That wait is for linking (Settings), not signing in (Account page).
    pub discord_link_busy: bool,
    pub discord_unlink_busy: bool,
    /// While waiting: the code the browser's confirm page must show too.
    pub discord_code: String,
    /// The linked Discord account ("" when none) and its picture URL.
    pub discord_name: String,
    pub discord_avatar: String,
    /// False for an account made with Discord until it sets a password.
    pub has_password: bool,
    pub server: String,
    /// The "Use the staging server" switch: shown to dev accounts (and while on staging).
    pub staging_available: bool,
    pub staging_on: bool,
    /// While on staging, the server the switch goes back to.
    pub main_server: String,

    // --- Install ---
    pub iso_path: String,
    pub install_to: String,
    pub installing: bool,
    pub install_step: String,
    pub install_progress: f32,
    pub install_detail: String,
    pub install_failure: String,
    pub install_log: String,
    pub installed: bool,
    pub game_supported: bool,
    pub apple_silicon: bool,
    pub bundle_updates: bool,
    pub current_install: String,
    pub classic_rosters: bool,
    /// With classic_rosters: the mod whose rosters are used ("" for the game's own).
    pub roster_mod: String,
    /// Its name ("" for none).
    pub roster_mod_name: String,
    /// A mod or roster save just added whose name to ask for ("" for none).
    pub rename_prompt: String,
    pub rosters_busy: bool,

    // --- Music (game/audio/music) ---
    /// Every song slot, with the song in it now; empty when the game's music can't be read.
    pub music_slots: Vec<rinkside_core::music::Slot>,
    /// Why the music can't be read ("" when it can).
    pub music_error: String,
    /// Converting, decoding or writing songs.
    pub music_busy: bool,
    pub music_status: String,
    /// A .wav to play now (a path; the window plays it) and what it is. Changes for every new one.
    pub music_preview: String,
    pub music_preview_label: String,
    /// A picked song waiting to be trimmed and put in (name "" for none).
    pub music_edit: MusicEdit,

    // --- Mods ---
    pub mods: Vec<ModRow>,
    /// Adding or removing a mod.
    pub mods_busy: bool,
    /// GM Connected: the custom roster this account's new leagues start from ("" = the official one), what
    /// the card says about it, the roster saves the game wrote (to pick from), and a request going on.
    pub gmc_roster_name: String,
    pub gmc_roster_note: String,
    pub gmc_roster_saves: Vec<crate::gmc_roster::RosterSave>,
    pub gmc_roster_busy: bool,
    /// The GM Connected leagues this account is the commissioner of (to delete one), and a request going on.
    pub gmc_leagues: Vec<crate::gmc_leagues::GmcLeague>,
    pub gmc_leagues_busy: bool,
    pub moving: bool,
    pub game_running: bool,

    // --- Play ---
    pub launch_busy: bool,
    /// The game being started goes offline (Play offline).
    pub launch_offline: bool,
    pub server_host: String,
    pub report_busy: bool,
    /// Lifetime playtime on this PC in seconds (including the running game), the last two
    /// weeks, and how they read ("107.5 hrs", "30.2 hrs").
    pub playtime_secs: u64,
    pub playtime_recent_secs: u64,
    pub playtime_text: String,
    pub playtime_recent_text: String,

    // --- Profile ---
    pub profile: Profile,
    pub recent: Vec<RecentGame>,
    pub profile_busy: bool,

    // --- Profile: banners (the player card backgrounds) ---
    /// /api/card-backgrounds as the server sent it ({equipped, line, backgrounds, redeem}; null before
    /// the first answer), drawn by the Profile page.
    pub banners: serde_json::Value,
    pub banners_busy: bool,
    /// The last request for them failed.
    pub banners_failed: bool,
    /// Redeeming one, or putting one on (its id).
    pub banner_redeeming: bool,
    pub banner_equipping: String,
    /// The one just redeemed ("" for none yet), and a count of them (the page shows each once).
    pub banner_won: String,
    pub banners_won: i32,

    // --- Profile: name colours ---
    /// /api/name-colors as the server sent it ({equipped, colors}; null before the first answer or
    /// from a server without them: the section is hidden).
    pub name_colors: serde_json::Value,
    /// The one being put on.
    pub name_color_equipping: String,

    // --- Friends ---
    pub friends: Vec<Friend>,
    pub incoming: Vec<String>,
    pub outgoing: Vec<String>,
    /// Discord pictures of the people in friend requests, by name.
    pub request_avatars: BTreeMap<String, String>,
    pub friends_online: i32,
    pub friends_loaded: bool,
    pub friends_busy: bool,
    pub friend_action_busy: bool,
    pub online_players: Vec<OnlinePlayer>,
    /// What's going on online right now (the Play page's live line).
    pub live: Vec<LiveItem>,
    /// The Lobbies page: /api/lobbies as the server sent it ({rooms, games, queues,
    /// players}; null before the first answer), drawn as the website draws it.
    pub lobbies: serde_json::Value,
    /// The last /api/lobbies request failed.
    pub lobbies_failed: bool,

    // --- Settings: graphics (the game's nhl_enhancements.ini) ---
    pub fps_index: i32,
    pub display_index: i32,
    /// Available Mac helpers in menu order. The PC selector has two fixed choices.
    pub mac_engines: Vec<String>,
    pub mac_resolutions: Vec<String>,
    pub engine_available: bool,
    pub engine_index: i32,
    pub engine_failed: bool,
    pub window_sizes: Vec<String>,
    pub window_size_index: i32,
    pub render_index: i32,
    pub upscale_names: Vec<String>,
    pub upscale_index: i32,
    pub aniso_index: i32,
    pub aa_index: i32,
    /// V-Sync, soft shadows and the on-screen counter (F1 > Graphics), as the game
    /// reads them (shared/renderer/core/nhl_settings.h defaults).
    pub vsync: bool,
    pub soft_shadows: bool,
    pub hud_fps: bool,
    pub hud_ping: bool,
    /// 0 top left, 1 top right, 2 bottom left, 3 bottom right.
    pub hud_corner: i32,
    pub hud_box: bool,
    pub hud_details: bool,
    /// The card over a player who scores in EASHL.
    pub goal_cards: bool,
    /// Voice chat's microphone: "System default", then the microphones by name.
    pub voice_inputs: Vec<String>,
    pub voice_input_index: i32,
    /// Voice chat on (the game's `voice`; on unless turned off).
    pub voice_enabled: bool,
    /// Enhanced graphics is on (rinkside_core::graphics_mod), or being switched.
    pub graphics_mod: bool,
    pub graphics_mod_busy: bool,
    /// Advanced controller settings (the game's `pad_*` keys, shared/input/pad_tuning.h): every
    /// integer key with its value (its default when unset), plus the remap list
    /// (empty = each input is itself) and "ignore extra controllers".
    pub pad_values: BTreeMap<String, i32>,
    pub pad_remap: String,
    pub pad_mute_p2: bool,
    /// Controller layout: "auto" (default: the game's own detection), "xbox", "switch"
    /// (Switch labels: the Xbox art with A/B and X/Y swapped), "playstation" or "custom"
    /// (the manual pad_remap).
    pub pad_layout: String,
    /// A Sony pad is connected: the Auto layout's picture shows the PlayStation icons
    /// the game will auto-detect.
    pub pad_sony: bool,
    /// A Switch-style pad is connected: the Auto layout's picture shows the Switch art
    /// and maps the face buttons by label.
    pub pad_switch: bool,
    /// A raw HID pad's browser buttons 0..3 as game inputs (before pad_remap), so the
    /// live picture lights what the game will do.
    pub pad_raw: Vec<String>,
    /// Keyboard controls and menu mouse input (the game's `menu_kbm`, shared/input/menu_kbm.h).
    pub menu_kbm: bool,

    // --- Settings: Linux, how the game starts ---
    pub show_runner: bool,
    pub runner_names: Vec<String>,
    pub runner_index: i32,
    pub runner_note: String,
    pub proton_dir: String,

    // --- Settings: version and account ---
    pub version: String,
    pub packaged: bool,
    pub update_busy: bool,
    pub update_note: String,
    pub auto_update: bool,
    pub password_busy: bool,
    /// Signed in with Discord after a forgotten password: a new one needs no current one.
    pub password_reset: bool,
    /// Counts finished password changes (the page clears its fields).
    pub password_changes: i32,
    /// When the username may change again (Unix seconds; 0: now).
    pub next_rename: f64,
    pub rename_busy: bool,
    /// Counts finished username changes (the page clears its field).
    pub renames: i32,
}

/// A picked song on the Music page, before it goes in.
#[derive(Clone, Debug, Default, PartialEq, Serialize)]
pub struct MusicEdit {
    pub name: String,
    pub slots: Vec<usize>,
    /// The song as .wav, to play while trimming.
    pub src: String,
    pub seconds: f64,
    /// dB to sound as loud as the song it replaces.
    pub suggest_gain: f64,
    pub loudness_note: String,
}
