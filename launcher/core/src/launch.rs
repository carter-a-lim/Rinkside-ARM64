//! Starting the game and other programs.

use std::collections::BTreeMap;
use std::ffi::{OsStr, OsString};
use std::path::{Path, PathBuf};
use std::process::{Child, Command};

use crate::config::Config;
use crate::game_settings::GameSettings;
use crate::pad::{layout_view, pad_kind, PadKind};
#[cfg(not(target_os = "macos"))]
use std::process::Stdio;
#[cfg(not(target_os = "macos"))]
use crate::paths;
#[cfg(not(target_os = "macos"))]
use crate::runner;

/// Windows: no console window for a console program started from the launcher.
#[cfg(windows)]
pub fn hide_console(cmd: &mut Command) {
    use std::os::windows::process::CommandExt;
    const CREATE_NO_WINDOW: u32 = 0x0800_0000;
    cmd.creation_flags(CREATE_NO_WINDOW);
}

#[cfg(not(windows))]
pub fn hide_console(_cmd: &mut Command) {}

/// The environment every game start gets: the player's name and the match
/// server (gamertag tags, the menu's ranked-game notice, online/client/profile/name_tags.h) and
/// the session (the F1 menu's Friends and Profile tabs, online/client/profile/account.h).
pub fn game_env(cfg: &Config) -> BTreeMap<String, String> {
    let mut env = BTreeMap::new();
    let name = if cfg.username.is_empty() { "Player" } else { &cfg.username };
    env.insert("NHL_PROFILE_NAME".into(), name.to_string());
    // The XUID (saves, clubs, friends) stays built from the sign-up name.
    if !cfg.username.is_empty() {
        env.insert("NHL_PROFILE_ID".into(), cfg.id_name().to_string());
    }
    env.insert("NHL_MATCH_SERVER".into(), cfg.server.clone());
    if !cfg.token.is_empty() {
        env.insert("NHL_ACCOUNT_TOKEN".into(), cfg.token.clone());
    }
    // Cheat Happens' "Aurora" trainer puts a Vulkan layer into every Vulkan program; its own
    // manifest turns it off with this variable. Every crash of one player's game, AMD RX 7800 XT
    // with the layer loaded, was the GPU hanging and Windows resetting it ("device lost", four
    // times on 2026-11-09/10), while a player with the same card, driver and settings and no
    // layer never had one. A trainer has no place in an online game anyway.
    env.insert("DISABLE_CH_LAYER".into(), "1".into());
    // Controller layout (Settings > Controller): PlayStation forces the PlayStation button
    // icons, Switch maps the face buttons by label (the game's own Xbox icons with the
    // A/B and X/Y swap in pad_remap), Xbox the Xbox art. Auto leaves the icons to the
    // game's own detection, except a Switch pad, which maps by label like the Switch
    // layout. Custom (and unset) leaves the icons to the game's own detection.
    let layout = if cfg.install_dir.is_empty() {
        String::new()
    } else {
        let gs = GameSettings::load(Path::new(&cfg.install_dir));
        layout_view(&gs.str("pad_layout", ""), &gs.str("pad_remap", "")).to_string()
    };
    if let Some((key, value)) = layout_env(&layout, pad_kind()) {
        env.insert(key.into(), value.into());
    }
    env
}

/// The environment a controller layout adds: (variable, value), or None to leave
/// the game's own detection (shared/input/ps_buttons.h). The Switch layout maps the
/// face buttons by label the way Steam does: the game's own Xbox icons, with the
/// A/B and X/Y swap in pad_remap (written by the launcher). Auto does the same for a
/// Switch pad and otherwise leaves the icons to the game's own Sony detection.
fn layout_env(layout: &str, kind: PadKind) -> Option<(&'static str, &'static str)> {
    match layout {
        "playstation" => Some(("NHL_BUTTON_ICONS", "playstation")),
        "switch" => Some(("NHL_BUTTON_ICONS", "switch")),
        "xbox" => Some(("NHL_BUTTON_ICONS", "xbox")),
        "auto" if kind == PadKind::Switch => Some(("NHL_BUTTON_ICONS", "switch")),
        _ => None,
    }
}

/// Starts the installed game with `env` added: directly on Windows, through
/// the configured Proton or Wine on Linux.
#[cfg(target_os = "macos")]
pub use crate::macos::start as start_game;
#[cfg(not(target_os = "macos"))]
pub fn start_game(cfg: &Config, env: &BTreeMap<String, String>) -> Result<Child, String> {
    if !crate::GAME_RUNS_HERE {
        return Err("NHL Legacy can't run on a Mac yet. Mac support is coming soon.".into());
    }
    let exe = cfg.game_path();
    let runner = runner::resolve(&cfg.runner, &cfg.proton_dir).ok_or_else(|| {
        "no way to run the game here: install Steam with Proton, or wine (Settings shows what was found)".to_string()
    })?;
    let mut cmd = runner.command(&exe);
    cmd.arg("--user_data_root").arg(paths::guest_path(&cfg.save_dir()));
    cmd.envs(env);
    cmd.current_dir(&cfg.install_dir);
    cmd.stdin(Stdio::null());
    cmd.spawn().map_err(|e| format!("couldn't start {}: {e}", paths::GAME_EXE))
}

/// What an AppImage's startup sets just for itself: the AppImage runtime
/// (APPIMAGE, APPDIR, ARGV0, OWD) and linuxdeploy's GTK hook, which point GTK
/// and GLib at the copies inside it. Removed for the programs it starts.
const APPIMAGE_VARS: &[&str] = &[
    "APPIMAGE", "APPDIR", "ARGV0", "OWD",
    "GTK_DATA_PREFIX", "GTK_THEME", "GSETTINGS_SCHEMA_DIR", "GI_TYPELIB_PATH", "GIO_MODULE_DIR",
    "GTK_EXE_PREFIX", "GTK_PATH", "GTK_IM_MODULE_FILE", "GDK_PIXBUF_MODULE_FILE",
];

/// Search paths the AppImage's AppRun puts its own folders in front of (the
/// player's own value follows them): PATH, LD_LIBRARY_PATH, Python's and Perl's
/// module paths, Qt's and GStreamer's plugin paths, XDG_DATA_DIRS. Programs it
/// starts get them back without the AppImage's folders. Left in, Proton's
/// Python looked for its standard library inside the AppImage
/// ("No module named 'encodings'"), and Wine would load the AppImage's libraries.
const APPIMAGE_PATH_VARS: &[&str] = &[
    "PATH", "LD_LIBRARY_PATH", "PYTHONPATH", "PERLLIB", "QT_PLUGIN_PATH",
    "GST_PLUGIN_SYSTEM_PATH", "GST_PLUGIN_SYSTEM_PATH_1_0", "XDG_DATA_DIRS",
];

/// Set by AppRun to a value of its own (PYTHONHOME is the AppImage's usr/):
/// removed when it points into the AppImage.
const APPIMAGE_SET_VARS: &[&str] = &["PYTHONHOME", "PYTHONDONTWRITEBYTECODE"];

/// The environment changes that take a program out of the AppImage the
/// launcher runs from: (variable, None to remove it or its new value).
fn appimage_cleanup(appdir: &OsStr, get: impl Fn(&str) -> Option<OsString>) -> Vec<(&'static str, Option<OsString>)> {
    let ours = Path::new(appdir);
    let inside = |v: &OsStr| Path::new(v).starts_with(ours);
    let mut out: Vec<(&'static str, Option<OsString>)> = APPIMAGE_VARS.iter().map(|v| (*v, None)).collect();
    for var in APPIMAGE_PATH_VARS {
        let Some(value) = get(var) else { continue };
        let kept: Vec<PathBuf> = std::env::split_paths(&value)
            .filter(|d| !d.as_os_str().is_empty() && !inside(d.as_os_str()))
            .collect();
        let joined = std::env::join_paths(kept).ok().filter(|j| !j.is_empty());
        if joined.as_deref() != Some(value.as_os_str()) {
            out.push((var, joined));
        }
    }
    if get("PYTHONHOME").is_some_and(|v| inside(&v)) {
        out.extend(APPIMAGE_SET_VARS.iter().map(|v| (*v, None)));
    }
    out
}

/// Run from an AppImage, a program the launcher starts (the game under Proton
/// or Wine, the installer, the browser, the launcher after an update) gets the
/// system's own environment, not the one the AppImage set up for itself.
pub fn outside_appimage(cmd: &mut Command) {
    let Some(appdir) = std::env::var_os("APPDIR").filter(|_| std::env::var_os("APPIMAGE").is_some()) else {
        return;
    };
    for (var, value) in appimage_cleanup(&appdir, |v| std::env::var_os(v)) {
        match value {
            Some(v) => cmd.env(var, v),
            None => cmd.env_remove(var),
        };
    }
}

/// Starts `exe` (a native program) with no extra setup, detached.
pub fn start_detached(exe: &Path) -> Result<Child, String> {
    let mut cmd = Command::new(exe);
    outside_appimage(&mut cmd);
    if let Some(dir) = exe.parent() {
        cmd.current_dir(dir);
    }
    cmd.spawn().map_err(|e| format!("couldn't start {}: {e}", exe.display()))
}

/// Whether a started program is still running.
pub fn running(child: &mut Option<Child>) -> bool {
    match child {
        Some(c) => matches!(c.try_wait(), Ok(None)),
        None => false,
    }
}

#[cfg(test)]
mod env_tests {
    use super::*;

    #[test]
    fn renamed_account_keeps_its_game_id() {
        let mut cfg = Config::default();
        cfg.username = "Ace".into();
        let env = game_env(&cfg);
        assert_eq!((env["NHL_PROFILE_NAME"].as_str(), env["NHL_PROFILE_ID"].as_str()), ("Ace", "Ace"));
        cfg.id_name = "Alice_1".into();
        let env = game_env(&cfg);
        assert_eq!((env["NHL_PROFILE_NAME"].as_str(), env["NHL_PROFILE_ID"].as_str()), ("Ace", "Alice_1"));
        assert_eq!(cfg.id_name(), "Alice_1");
        // Offline, no account: the game's own default.
        assert!(!game_env(&Config::default()).contains_key("NHL_PROFILE_ID"));
        assert_eq!(game_env(&Config::default())["DISABLE_CH_LAYER"], "1");
    }

    #[test]
    fn controller_layout_sets_the_button_icons() {
        // The layout's environment, by layout and connected pad.
        assert_eq!(layout_env("playstation", PadKind::Xbox), Some(("NHL_BUTTON_ICONS", "playstation")));
        assert_eq!(layout_env("switch", PadKind::Xbox), Some(("NHL_BUTTON_ICONS", "switch")));
        assert_eq!(layout_env("switch", PadKind::Switch), Some(("NHL_BUTTON_ICONS", "switch")));
        assert_eq!(layout_env("xbox", PadKind::PlayStation), Some(("NHL_BUTTON_ICONS", "xbox")));
        assert_eq!(layout_env("auto", PadKind::Switch), Some(("NHL_BUTTON_ICONS", "switch")));
        assert_eq!(layout_env("auto", PadKind::PlayStation), None);
        assert_eq!(layout_env("auto", PadKind::Xbox), None);
        assert_eq!(layout_env("custom", PadKind::Switch), None);
        assert_eq!(layout_env("", PadKind::Switch), None);
        let dir = std::env::temp_dir().join(format!("rinkside-layout-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let mut cfg = Config::default();
        cfg.install_dir = dir.to_string_lossy().into();
        let ini = dir.join("nhl_enhancements.ini");
        // Default (no key): Auto, which leaves a Sony pad to the game's own detection.
        let auto = layout_env("auto", pad_kind());
        assert_eq!(game_env(&cfg).get("NHL_BUTTON_ICONS").map(String::as_str), auto.map(|(_, v)| v));
        std::fs::write(&ini, "pad_layout=playstation\n").unwrap();
        assert_eq!(game_env(&cfg)["NHL_BUTTON_ICONS"], "playstation");
        // Switch: the game's own Switch icon set (the Xbox art with A/B and X/Y swapped: the
        // bottom prompt is the Switch's B); a Switch pad is read positionally.
        std::fs::write(&ini, "pad_layout=switch\n").unwrap();
        assert_eq!(game_env(&cfg)["NHL_BUTTON_ICONS"], "switch");
        // An explicit Xbox forces the Xbox icons even on a Sony pad.
        std::fs::write(&ini, "pad_layout=xbox\n").unwrap();
        assert_eq!(game_env(&cfg)["NHL_BUTTON_ICONS"], "xbox");
        // Custom (the manual remap) leaves the icons to the game's own detection.
        std::fs::write(&ini, "pad_layout=custom\n").unwrap();
        assert!(!game_env(&cfg).contains_key("NHL_BUTTON_ICONS"));
        // Unset with a manual remap is Custom too.
        std::fs::write(&ini, "pad_remap=B,A,Y,X,LB,RB,LT,RT,L3,R3,BACK,START,DPAD_UP,DPAD_DOWN,DPAD_LEFT,DPAD_RIGHT\n").unwrap();
        assert!(!game_env(&cfg).contains_key("NHL_BUTTON_ICONS"));
        let _ = std::fs::remove_dir_all(&dir);
    }
}

#[cfg(all(test, unix))]
mod tests {
    use super::*;

    #[test]
    fn appimage_folders_leave_the_child_environment() {
        let app = "/tmp/.mount_rinkABC";
        let env = |v: &str| -> Option<OsString> {
            match v {
                "PATH" => Some(format!("{app}/usr/bin/:{app}/usr/sbin/:/usr/local/bin:/usr/bin").into()),
                "LD_LIBRARY_PATH" => Some(format!("{app}/usr/lib/:{app}/lib/:").into()),
                "PYTHONPATH" => Some(format!("{app}/usr/share/pyshared/:").into()),
                "PYTHONHOME" => Some(format!("{app}/usr/").into()),
                "XDG_DATA_DIRS" => Some(format!("{app}/usr/share/:/usr/local/share:/usr/share").into()),
                "QT_PLUGIN_PATH" => Some("/opt/qt/plugins".into()), // the player's own: kept
                _ => None,
            }
        };
        let changes: std::collections::HashMap<_, _> = appimage_cleanup(OsStr::new(app), env).into_iter().collect();
        assert_eq!(changes["PATH"], Some(OsString::from("/usr/local/bin:/usr/bin")));
        assert_eq!(changes["LD_LIBRARY_PATH"], None);
        assert_eq!(changes["PYTHONPATH"], None);
        assert_eq!(changes["PYTHONHOME"], None);
        assert_eq!(changes["XDG_DATA_DIRS"], Some(OsString::from("/usr/local/share:/usr/share")));
        assert_eq!(changes["APPDIR"], None);
        assert!(!changes.contains_key("QT_PLUGIN_PATH"));
    }
}
