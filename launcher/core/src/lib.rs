//! What the RinkSide launcher, setup and installer share: the launcher's
//! settings, the community server's API, roster and picture packs, updates,
//! and starting the game (directly on Windows, through Proton or Wine on Linux).

pub mod audio_devices;
pub mod config;
pub mod game_settings;
#[cfg(feature = "network")]
pub mod http;
pub mod hwid;
pub mod launch;
#[cfg(windows)]
pub mod launch_diagnosis;
pub mod launcher_log;
#[cfg(target_os = "macos")]
pub mod macos;
pub mod mods;
pub mod music;
pub mod pad;
pub mod roster_saves;
pub mod mover;
#[cfg(feature = "network")]
pub mod packs;
pub mod paths;
pub mod runner;
#[cfg(feature = "network")]
pub mod updater;

use sha2::{Digest, Sha256};

/// The Metal game bundle requires Apple Silicon.
pub const GAME_RUNS_HERE: bool = !cfg!(target_os = "macos") || cfg!(target_arch = "aarch64");
pub const PLATFORM: &str = std::env::consts::OS;

/// Lowercase hex SHA-256 of `data`.
pub fn sha256_hex(data: &[u8]) -> String {
    hex(&Sha256::digest(data))
}

/// Lowercase hex of `bytes`.
pub fn hex(bytes: &[u8]) -> String {
    const DIGITS: &[u8; 16] = b"0123456789abcdef";
    let mut out = String::with_capacity(bytes.len() * 2);
    for b in bytes {
        out.push(DIGITS[(b >> 4) as usize] as char);
        out.push(DIGITS[(b & 15) as usize] as char);
    }
    out
}

/// `rel`, a '/' or '\' separated path from an update manifest, a pack or a
/// disc image, joined under `base`; None for anything that could leave `base`
/// or open a device. The same names are refused on every system, so a pack
/// writes the same files everywhere.
pub fn join_rel(base: &std::path::Path, rel: &str) -> Option<std::path::PathBuf> {
    if rel.is_empty() || rel.starts_with(['/', '\\']) {
        return None;
    }
    let mut p = base.to_path_buf();
    for part in rel.split(['/', '\\']).filter(|s| !s.is_empty()) {
        if !safe_name(part) {
            return None;
        }
        p.push(part);
    }
    Some(p)
}

/// One path component Windows takes literally. ':' is a drive ("C:x" replaces
/// the whole path in PathBuf::push) or a stream; Windows drops trailing dots
/// and spaces (".. " is ".."); CON, NUL, COM1 and the like are devices in any
/// folder and with any extension.
fn safe_name(name: &str) -> bool {
    if name.contains(':') || name.ends_with(['.', ' ']) || name.chars().any(char::is_control) {
        return false;
    }
    let stem = name.split('.').next().unwrap_or("").trim_end_matches(' ').to_ascii_uppercase();
    let numbered = |prefix: &str| {
        stem.strip_prefix(prefix)
            .map(|n| n.chars().count() == 1 && n.chars().all(|c| "123456789\u{b9}\u{b2}\u{b3}".contains(c)))
            .unwrap_or(false)
    };
    !(["CON", "PRN", "AUX", "NUL", "CONIN$", "CONOUT$"].contains(&stem.as_str()) || numbered("COM") || numbered("LPT"))
}

/// SHA-256 of a file, streamed (the game program is 100+ MB).
pub fn sha256_file(path: &std::path::Path) -> std::io::Result<String> {
    let mut file = std::fs::File::open(path)?;
    sha256_reader(&mut file)
}

/// SHA-256 of any reader, streamed in fixed-size chunks.  Keeping this public
/// lets the disc installer hash a file inside an image without mapping that
/// whole image into the process address space.
pub fn sha256_reader<R: std::io::Read>(reader: &mut R) -> std::io::Result<String> {
    let mut hasher = Sha256::new();
    let mut buf = vec![0u8; 1 << 20];
    loop {
        let n = reader.read(&mut buf)?;
        if n == 0 {
            break;
        }
        hasher.update(&buf[..n]);
    }
    Ok(hex(&hasher.finalize()))
}
