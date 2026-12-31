//! RinkSide, the NHL Legacy launcher, on Tauri: install the game from your own
//! disc, play online against the community server, profile and friends. The
//! window is ui/ (HTML, CSS, JS); everything it does is app.rs.
//!
//! Layout it expects (a release): the launcher beside nhl-legacy-builder and
//! payload/; the game lives in the install folder the player picks.

#![cfg_attr(windows, windows_subsystem = "windows")]

mod app;
mod gmc_leagues;
mod gmc_roster;
mod hut_page;
mod installer;
#[cfg(rinkside_sparkle)]
mod mac_updates;
mod jobs;
mod profile;
mod view;

use std::path::Path;
use std::sync::{Arc, Mutex};
use std::time::Duration;

use rinkside_core::config::Config;
use rinkside_core::http::{self, Body};
use rinkside_core::{launch, launcher_log, packs, paths, updater};

/// Headless: --apply-roster-pack <pack> <install folder> (scripts, tests).
fn apply_roster_pack(pack: &str, install: &str) -> i32 {
    let result = std::fs::read(pack)
        .map_err(|_| "can't read the pack".to_string())
        .and_then(|bytes| packs::apply_roster_pack(&bytes, Path::new(install)));
    match result {
        Ok(()) => 0,
        Err(e) => {
            eprintln!("roster pack: {e}");
            1
        }
    }
}

/// Windows 11 rounds a frameless window's corners only when asked (Windows 10
/// has no rounded windows and ignores this).
#[cfg(windows)]
fn round_corners(window: &tauri::WebviewWindow) {
    #[link(name = "dwmapi")]
    extern "system" {
        fn DwmSetWindowAttribute(hwnd: *mut std::ffi::c_void, attribute: u32, value: *const std::ffi::c_void, size: u32) -> i32;
    }
    const DWMWA_WINDOW_CORNER_PREFERENCE: u32 = 33;
    const DWMWCP_ROUND: u32 = 2;
    if let Ok(hwnd) = window.hwnd() {
        unsafe {
            DwmSetWindowAttribute(hwnd.0, DWMWA_WINDOW_CORNER_PREFERENCE, &DWMWCP_ROUND as *const u32 as *const _, 4);
        }
    }
}

/// The launcher's window couldn't open (WebView2 missing or broken, most often): the player
/// has no "Report a problem" button, so the report goes now, signed in or not able to, and a
/// plain Windows message box says what happened.
fn window_failed(what: &str, server: &str, token: &str) {
    launcher_log::line(format!("window failed: {what}"));
    let sent = !cfg!(target_os = "macos") && !token.is_empty() && {
        let mut body = format!("launcher: window failed to open: {what}
").into_bytes();
        body.extend(launcher_log::report_section(None).bytes());
        http::request("POST", server, "/api/reports", Body::Raw(&body, "text/plain; charset=utf-8"), token).ok()
    };
    let text = format!(
        "RinkSide couldn't open its window:
{what}

Repair or install the Microsoft Edge WebView2 Runtime          (Settings > Apps, or microsoft.com/edge/webview2) and try again.

{}
Log: {}",
        if sent { "A report was sent to the developers." } else { "No report could be sent (sign in first)." },
        launcher_log::path().display()
    );
    eprintln!("{text}");
    #[cfg(windows)]
    {
        #[link(name = "user32")]
        extern "system" {
            fn MessageBoxW(hwnd: *mut std::ffi::c_void, text: *const u16, caption: *const u16, kind: u32) -> i32;
        }
        let wide = |s: &str| s.encode_utf16().chain(Some(0)).collect::<Vec<u16>>();
        const MB_ICONERROR: u32 = 0x10;
        unsafe { MessageBoxW(std::ptr::null_mut(), wide(&text).as_ptr(), wide("RinkSide").as_ptr(), MB_ICONERROR) };
    }
}

fn main() {
    let args: Vec<String> = std::env::args().collect();
    if args.len() == 4 && args[1] == "--apply-roster-pack" {
        std::process::exit(apply_roster_pack(&args[2], &args[3]));
    }
    let exe_dir = paths::exe_dir();
    launcher_log::line(format!("RinkSide {} started on {} from {}", env!("CARGO_PKG_VERSION"), launcher_log::os_version(), exe_dir.display()));
    let default_hook = std::panic::take_hook();
    std::panic::set_hook(Box::new(move |info| {
        launcher_log::line(format!("panic: {info}"));
        default_hook(info);
    }));

    // The launcher under its old name, updated: RinkSide.exe (which the same
    // update brought) takes over and removes this one.
    let self_name = paths::self_path().file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_default();
    let renamed = exe_dir.join(paths::launcher_name());
    if self_name == updater::LEGACY_LAUNCHER && renamed.is_file() && launch::start_detached(&renamed).is_ok() {
        return;
    }

    // One launcher per settings folder: two would download the same update
    // files over each other and overwrite each other's settings. One that a
    // self-update just started waits for the old one to close. The lock goes
    // when this process ends.
    let lock = std::fs::OpenOptions::new().create(true).write(true).truncate(false).open(paths::config_dir().join("launcher.lock"));
    if let Ok(lock) = &lock {
        let mut tries = 0;
        while lock.try_lock().is_err() {
            tries += 1;
            if tries == 50 {
                return; // another launcher is open
            }
            std::thread::sleep(Duration::from_millis(200));
        }
    }

    // First run: a release's server.txt names the community server.
    let first_run = !Config::exists();
    let mut cfg = Config::load();
    #[cfg(target_os = "macos")]
    if first_run && std::env::var_os("RINKSIDE_CONFIG_DIR").is_none() {
        let _ = rinkside_core::macos::link_existing(&mut cfg);
    }
    if first_run {
        if let Ok(text) = std::fs::read_to_string(exe_dir.join("server.txt")) {
            if let Some(server) = text.lines().next().map(str::trim).filter(|s| !s.is_empty()) {
                cfg.server = server.to_string();
            }
        }
    }

    // The launcher a self-update replaced may still be closing for a moment.
    {
        let dir = exe_dir.clone();
        std::thread::spawn(move || {
            for _ in 0..10 {
                updater::clean_old_files(&dir);
                std::thread::sleep(Duration::from_secs(1));
            }
        });
    }

    let auto_update = cfg.auto_update;
    let (server, token) = (cfg.server.clone(), cfg.token.clone());
    let mut launcher = app::App::new(cfg, exe_dir);
    if auto_update {
        launcher.start_update();
    }
    launcher.start_art_sync();
    launcher.sync_rosters_now();
    let shared: app::Shared = Arc::new(Mutex::new(launcher));

    let for_setup = Arc::clone(&shared);
    let for_exit = Arc::clone(&shared);
    let result = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
        let app = tauri::Builder::default()
            .plugin(tauri_plugin_dialog::init())
            .manage(shared)
            .register_asynchronous_uri_scheme_protocol("hut", |ctx, req, out| {
                let shared = tauri::Manager::state::<app::Shared>(ctx.app_handle()).inner().clone();
                std::thread::spawn(move || {
                    let who = shared.lock().unwrap().hut_visitor();
                    out.respond(hut_page::answer(&who, &req));
                });
            })
            .invoke_handler(tauri::generate_handler![app::snapshot, app::call])
            .setup(move |t| {
                #[cfg(windows)]
                if let Some(w) = tauri::Manager::get_webview_window(t, "main") {
                    round_corners(&w);
                }
                // The Music page plays the songs it decodes there (asset: URLs).
                let previews = rinkside_core::paths::config_dir().join("music-preview");
                let _ = std::fs::create_dir_all(&previews);
                let _ = tauri::Manager::asset_protocol_scope(t).allow_directory(&previews, false);
                #[cfg(rinkside_sparkle)]
                mac_updates::initialize(Arc::clone(&for_setup), auto_update);
                app::start(t.handle().clone(), for_setup);
                Ok(())
            })
            .build(tauri::generate_context!())?;
        // The event loop ends the process itself (tao's run calls process::exit), so the
        // flush has to run on RunEvent::Exit, not after run() returns. The window closed
        // while the game may still be running: count the time so far.
        app.run(move |_, event| {
            if let tauri::RunEvent::Exit = event {
                if let Ok(mut a) = for_exit.lock() {
                    a.flush_playtime();
                }
            }
        });
        Ok::<(), tauri::Error>(())
    }));
    let failed = match result {
        Ok(Ok(())) => return,
        Ok(Err(e)) => e.to_string(),
        Err(p) => p.downcast_ref::<String>().cloned().or_else(|| p.downcast_ref::<&str>().map(|s| s.to_string())).unwrap_or_else(|| "panic".into()),
    };
    window_failed(&failed, &server, &token);
    std::process::exit(1);
}
