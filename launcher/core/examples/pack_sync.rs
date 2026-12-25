//! Runs the launcher's roster and picture pack sync (`packs::sync_roster_pack`,
//! `packs::sync_art_packs`) against a server, as the launcher does after an install or update:
//! for checking a content release on a copy of an install before it goes live.
//!
//!   pack_sync <server> <install dir> [option ...]
//!
//! Prints one JSON line: what each returned and how many bytes of packs it fetched.

use rinkside_core::packs;

fn main() {
    let a: Vec<String> = std::env::args().collect();
    let (server, install) = (&a[1], std::path::PathBuf::from(&a[2]));
    let options: Vec<&str> = a[3..].iter().map(String::as_str).collect();
    let (rosters, pictures) = (packs::Progress::default(), packs::Progress::default());
    let roster = packs::sync_roster_pack(server, &install, &rosters);
    let art = packs::sync_art_packs(server, &install, &options, &pictures);
    println!(
        "{}",
        serde_json::json!({
            "roster": format!("{roster:?}"),
            "art": format!("{art:?}"),
            "roster_bytes": [rosters.done(), rosters.total()],
            "art_bytes": [pictures.done(), pictures.total()],
        })
    );
    if roster.is_err() || art.is_err() {
        std::process::exit(1);
    }
}
