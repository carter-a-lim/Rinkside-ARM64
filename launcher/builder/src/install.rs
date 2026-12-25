//! The install: check the dump against the supported build, copy the game off
//! it, lay down the prebuilt port from the payload, and unpack the game's .big
//! archives into a loose tree (game/_compiled) for modding.

#[cfg(not(any(target_os = "macos", target_os = "ios")))]
use std::collections::BTreeMap;
#[cfg(not(any(target_os = "macos", target_os = "ios")))]
use std::io::{BufRead, BufReader, Read};
use std::path::{Path, PathBuf};
#[cfg(not(any(target_os = "macos", target_os = "ios")))]
use std::process::{Command, Stdio};
#[cfg(not(any(target_os = "macos", target_os = "ios")))]
use std::sync::mpsc;
#[cfg(any(test, not(any(target_os = "macos", target_os = "ios"))))]
use std::time::{Duration, Instant};

#[cfg(not(any(target_os = "macos", target_os = "ios")))]
use rinkside_core::paths::guest_path;
#[cfg(not(any(target_os = "macos", target_os = "ios")))]
use rinkside_core::runner::{self, Runner};

use crate::errors::{Code, Error, Result};
use crate::manifest;
use crate::progress::{stage, ProgressLine};
use crate::source::Source;

/// Headroom on top of the exact byte total, so the copy doesn't leave the
/// drive at 0 bytes free.
const DISK_SLACK: u64 = if cfg!(any(target_os = "macos", target_os = "ios")) { 15 << 30 } else { 256 << 20 };

pub struct Options<'a> {
    pub input: PathBuf,
    pub input_is_folder: bool,
    pub out_dir: PathBuf,
    pub payload_dir: PathBuf,
    pub verify_only: bool,
    /// Linux: how to run the Windows archive unpacker ("auto" or a path).
    #[cfg_attr(any(target_os = "macos", target_os = "ios"), allow(dead_code))]
    pub runner: String,
    /// The launcher's "Proton folder" setting (runner::detect_all).
    #[cfg_attr(any(target_os = "macos", target_os = "ios"), allow(dead_code))]
    pub proton_dir: String,
    /// Polled between copy chunks and archive files; true stops the install
    /// with Code::Cancelled (the iOS app shell's Cancel button).
    pub cancel: Option<&'a dyn Fn() -> bool>,
}

fn cancelled(opts: &Options) -> bool {
    opts.cancel.is_some_and(|cancel| cancel())
}

fn dir_size(dir: &Path) -> u64 {
    let Ok(entries) = std::fs::read_dir(dir) else { return 0 };
    entries
        .flatten()
        .map(|e| match e.file_type() {
            Ok(t) if t.is_dir() => dir_size(&e.path()),
            Ok(t) if t.is_file() => e.metadata().map(|m| m.len()).unwrap_or(0),
            _ => 0,
        })
        .sum()
}

/// The unpacked tree's size for the progress bar. Walking it costs more as it
/// grows (tens of thousands of files), so it is walked again only once 20 times
/// as long as the last walk took has passed; until then the last size stands.
#[cfg(any(test, not(any(target_os = "macos", target_os = "ios"))))]
struct TreeSize {
    size: u64,
    due: Instant,
}

#[cfg(any(test, not(any(target_os = "macos", target_os = "ios"))))]
impl TreeSize {
    fn new() -> Self {
        Self { size: 0, due: Instant::now() }
    }

    fn get(&mut self, dir: &Path) -> u64 {
        let start = Instant::now();
        if start >= self.due {
            self.size = dir_size(dir);
            self.due = start + start.elapsed() * 20;
        }
        self.size
    }
}

/// Payload files that are documentation or metadata, not part of the install.
fn is_payload_metadata(name: &str) -> bool {
    name == "manifest.toml" || name.ends_with(".md") || name.starts_with("README")
}

fn is_inside(inner: &Path, outer: &Path) -> bool {
    let canon = |p: &Path| {
        std::fs::canonicalize(p).unwrap_or_else(|_| {
            // Not created yet: canonicalize the part that exists.
            let mut existing = p.to_path_buf();
            let mut rest = Vec::new();
            while !existing.exists() {
                match (existing.file_name().map(|n| n.to_owned()), existing.parent()) {
                    (Some(name), Some(parent)) => {
                        rest.push(name);
                        existing = parent.to_path_buf();
                    }
                    _ => break,
                }
            }
            let mut c = std::fs::canonicalize(&existing).unwrap_or(existing);
            for name in rest.into_iter().rev() {
                c.push(name);
            }
            c
        })
    };
    canon(inner).starts_with(canon(outer))
}

pub fn run(opts: &Options) -> Result<()> {
    let manifest = manifest::load(&opts.payload_dir.join("manifest.toml"))?;
    if cancelled(opts) {
        return Err(Error::new(Code::Cancelled, ""));
    }

    println!("Opening {} ...", opts.input.display());
    let source = Source::open(&opts.input, opts.input_is_folder)?;
    println!("  Detected: {}", source.describe());

    println!("Checking default.xex against the supported build ...");
    let (xex_hash, xex_size) = source.hash_default_xex()?;
    if manifest.xex_size != 0 && xex_size != manifest.xex_size {
        return Err(Error::new(
            Code::HashMismatch,
            format!("default.xex size {xex_size} differs from the supported build's {}", manifest.xex_size),
        ));
    }
    if xex_hash != manifest.xex_sha256 {
        return Err(Error::new(Code::HashMismatch, format!("expected SHA-256 {}, got {xex_hash}", manifest.xex_sha256)));
    }
    let title = if manifest.xex_title.is_empty() { "the supported build" } else { &manifest.xex_title };
    println!("  OK: default.xex matches {title} (SHA-256 {xex_hash})");

    if opts.verify_only {
        println!("\nVerification passed. This dump is supported - run 'install' to build the port.");
        return Ok(());
    }
    if cancelled(opts) {
        return Err(Error::new(Code::Cancelled, ""));
    }

    // --- The destination ---
    let game_dir = opts.out_dir.join("game");
    #[cfg(any(target_os = "macos", target_os = "ios"))]
    if opts.out_dir.exists() && std::fs::read_dir(&opts.out_dir).map_or(true, |mut d| d.next().is_some()) {
        let message = if cfg!(target_os = "ios") {
            "The install folder is not empty"
        } else {
            "Choose an empty folder for the Mac installation"
        };
        return Err(Error::new(Code::OutDirUnwritable, message));
    }
    if opts.input_is_folder && is_inside(&game_dir, &opts.input) {
        return Err(Error::new(Code::OutDirUnwritable, "the install destination is inside the input folder"));
    }
    std::fs::create_dir_all(&opts.out_dir).map_err(|_| Error::new(Code::OutDirUnwritable, opts.out_dir.display().to_string()))?;
    // Writability probe before committing to a multi-GB copy.
    let probe = opts.out_dir.join(".write_probe");
    std::fs::write(&probe, b"").map_err(|_| Error::new(Code::OutDirUnwritable, opts.out_dir.display().to_string()))?;
    let _ = std::fs::remove_file(&probe);

    let files = source.list()?;
    let total_bytes: u64 = files.iter().map(|f| f.size).sum();
    let need = total_bytes + dir_size(&opts.payload_dir) + DISK_SLACK;
    if let Ok(free) = fs2::available_space(&opts.out_dir) {
        if free < need {
            return Err(Error::new(
                Code::DiskFull,
                format!("need ~{} GB free at {}, only {} GB available", need >> 30, opts.out_dir.display(), free >> 30),
            ));
        }
    }

    std::fs::create_dir_all(&game_dir).map_err(|_| Error::new(Code::OutDirUnwritable, opts.out_dir.display().to_string()))?;
    // Marks an interrupted install; removed on success.
    let marker = opts.out_dir.join(".nhl-legacy-install.incomplete");
    std::fs::write(&marker, b"")
        .map_err(|e| Error::new(Code::OutDirUnwritable, e.to_string()))?;

    // --- 1. The game files ---
    stage(1, "Copying the game from your disc");
    println!(
        "Extracting {} game files ({:.2} GB) to {} ...",
        files.len(),
        total_bytes as f64 / (1u64 << 30) as f64,
        game_dir.display()
    );
    let mut line = ProgressLine::default();
    let extracted = source.extract_all(
        &game_dir,
        &mut |done, total, current| line.update(done, total, current),
        opts.cancel,
    );
    line.finish();
    extracted?;
    drop(source); // closes the disc image
    if cancelled(opts) {
        return Err(Error::new(Code::Cancelled, ""));
    }

    // --- 2. The prebuilt port ---
    stage(2, "Installing RinkSide");
    println!("Installing the port binaries ...");
    let entries = std::fs::read_dir(&opts.payload_dir).map_err(|_| Error::new(Code::BadPayload, opts.payload_dir.display().to_string()))?;
    for e in entries.flatten() {
        let name = e.file_name().to_string_lossy().into_owned();
        if !e.file_type().map(|t| t.is_file()).unwrap_or(false) || is_payload_metadata(&name) {
            continue;
        }
        std::fs::copy(e.path(), opts.out_dir.join(&name))
            .map_err(|err| Error::new(Code::ExtractFailed, format!("copying {name}: {err}")))?;
    }
    let exe = opts.out_dir.join(&manifest.port_exe);
    if !exe.is_file() {
        return Err(Error::new(Code::BadPayload, format!("{} missing from the payload", manifest.port_exe)));
    }

    // --- 3. The archives, unpacked. The game runs from the .big files, but
    // roster and picture packs are built from game/_compiled, so an install
    // without it is not finished (the marker stays). ---
    if cancelled(opts) {
        return Err(Error::new(Code::Cancelled, ""));
    }
    #[cfg(any(target_os = "macos", target_os = "ios"))]
    crate::mac_archives::extract(&game_dir, opts.cancel).map_err(|e| {
        if e.kind() == std::io::ErrorKind::Interrupted {
            Error::new(Code::Cancelled, "")
        } else {
            Error::new(Code::ExtractFailed, e.to_string())
        }
    })?;
    #[cfg(not(any(target_os = "macos", target_os = "ios")))]
    unpack_archives(opts, &game_dir)?;

    std::fs::remove_file(&marker)
        .map_err(|e| Error::new(Code::ExtractFailed, e.to_string()))?;
    println!("\nDone! Your NHL Legacy port is ready:\n  {}\nLaunch it from RinkSide.", exe.display());
    Ok(())
}

/// The unpacker in payload/extractor: QuickBMS with fightnight.bms (EA's
/// EB\x00\x03 .big format) driven by extract_big_cli. Native builds of both
/// are used when the payload has them; otherwise the Windows ones, through
/// Proton or Wine on Linux. None when missing or nothing can run them.
#[cfg(not(any(target_os = "macos", target_os = "ios")))]
struct Unpacker {
    cli: PathBuf,
    quickbms: PathBuf,
    bms: PathBuf,
    runner: Runner,
}

#[cfg(not(any(target_os = "macos", target_os = "ios")))]
fn find_unpacker(opts: &Options) -> Option<Unpacker> {
    let dir = opts.payload_dir.join("extractor");
    let bms = dir.join("fightnight.bms");
    if !bms.is_file() {
        return None;
    }
    let native = (dir.join(if cfg!(windows) { "extract_big_cli.exe" } else { "extract_big_cli" }),
                  dir.join(if cfg!(windows) { "quickbms.exe" } else { "quickbms" }));
    if native.0.is_file() && native.1.is_file() {
        return Some(Unpacker { cli: native.0, quickbms: native.1, bms, runner: Runner::Native });
    }
    let windows = (dir.join("extract_big_cli.exe"), dir.join("quickbms.exe"));
    if !windows.0.is_file() || !windows.1.is_file() {
        return None;
    }
    match runner::resolve(&opts.runner, &opts.proton_dir) {
        Some(r) => Some(Unpacker { cli: windows.0, quickbms: windows.1, bms, runner: r }),
        None => {
            println!("  (note: no Proton or wine found to run the archive unpacker)");
            None
        }
    }
}

#[cfg(not(any(target_os = "macos", target_os = "ios")))]
fn unpack_archives(opts: &Options, game_dir: &Path) -> Result<()> {
    let failed = |why: String| Error::new(Code::ExtractFailed, format!("unpacking the game's archives: {why}"));
    let u = find_unpacker(opts).ok_or_else(|| failed("the unpacker in payload/extractor is missing or can't run".into()))?;
    let compiled = game_dir.join("_compiled");
    stage(3, "Unpacking the game's archives (a few minutes)");
    println!("Unpacking .big archives into their file structure (this enables loose-file modding) ...");

    // Progress: the unpacker names each archive as it starts ("[extract-big]
    // [k/n] extracting <name>.big"); archives are weighted by size, the one in
    // progress by how much the unpacked tree has grown since it started.
    let mut big_sizes: BTreeMap<String, u64> = BTreeMap::new();
    collect_bigs(game_dir, &mut big_sizes);
    let big_bytes: u64 = big_sizes.values().sum();

    // The program sees Windows paths when it runs under Wine.
    let p = |path: &Path| if matches!(u.runner, Runner::Native) { path.to_string_lossy().into_owned() } else { guest_path(path) };
    let mut cmd: Command = u.runner.command(&u.cli);
    cmd.args(["--quickbms", &p(&u.quickbms), "--script", &p(&u.bms), "--source", &p(game_dir), "--target", &p(&compiled)]);
    cmd.stdin(Stdio::null()).stdout(Stdio::piped()).stderr(Stdio::piped());
    let mut child = cmd.spawn().map_err(|e| failed(format!("couldn't start the unpacker: {e}")))?;
    let (tx, rx) = mpsc::channel::<String>();
    let mut readers = Vec::new();
    let pipes: Vec<Box<dyn Read + Send>> = vec![
        Box::new(child.stdout.take().expect("piped")),
        Box::new(child.stderr.take().expect("piped")),
    ];
    for pipe in pipes {
        let tx = tx.clone();
        readers.push(std::thread::spawn(move || {
            for line in BufReader::new(pipe).split(b'\n').map_while(|l| l.ok()) {
                let text = String::from_utf8_lossy(&line).trim_end_matches('\r').to_string();
                if !text.is_empty() && tx.send(text).is_err() {
                    break;
                }
            }
        }));
    }
    drop(tx);

    let mut line = ProgressLine::default();
    let (mut done_bytes, mut current_size, mut tree_at_start) = (0u64, 0u64, 0u64);
    let mut current = String::new();
    let mut tree_size = TreeSize::new();
    loop {
        match rx.recv_timeout(Duration::from_millis(500)) {
            Ok(text) => {
                println!("{text}");
                if let Some(at) = text.find(" extracting ") {
                    done_bytes += current_size;
                    current = text[at + 12..].to_string();
                    current_size = big_sizes.get(&current).copied().unwrap_or(0);
                    tree_at_start = tree_size.get(&compiled);
                }
                continue;
            }
            Err(mpsc::RecvTimeoutError::Disconnected) => break,
            Err(mpsc::RecvTimeoutError::Timeout) => {}
        }
        if big_bytes == 0 {
            continue;
        }
        let tree = tree_size.get(&compiled);
        let grown = tree.saturating_sub(tree_at_start);
        // Archives unpack to several times their size (they're compressed):
        // expect the ratio the finished ones had (2x before any finished).
        let ratio = if done_bytes > 0 { (tree_at_start as f64 / done_bytes as f64).max(1.0) } else { 2.0 };
        let partial = ((grown as f64 / ratio) as u64).min(current_size * 97 / 100);
        let label = if current.is_empty() { "archives" } else { &current };
        line.update((done_bytes + partial).min(big_bytes), big_bytes, label);
    }
    for r in readers {
        let _ = r.join();
    }
    let status = child.wait();
    if big_bytes > 0 {
        line.update(big_bytes, big_bytes, "archives");
    }
    line.finish();
    let code = status.ok().and_then(|s| s.code()).unwrap_or(-1);
    if code != 0 {
        return Err(failed(format!("the unpacker returned {code} (is the disk full?)")));
    }
    Ok(())
}

#[cfg(not(any(target_os = "macos", target_os = "ios")))]
fn collect_bigs(dir: &Path, out: &mut BTreeMap<String, u64>) {
    let Ok(entries) = std::fs::read_dir(dir) else { return };
    for e in entries.flatten() {
        let path = e.path();
        match e.file_type() {
            Ok(t) if t.is_dir() => collect_bigs(&path, out),
            Ok(t) if t.is_file() && path.extension().map(|x| x.eq_ignore_ascii_case("big")).unwrap_or(false) => {
                out.insert(e.file_name().to_string_lossy().into_owned(), e.metadata().map(|m| m.len()).unwrap_or(0));
            }
            _ => {}
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn tree_size_is_walked_again_only_when_due() {
        let dir = std::env::temp_dir().join(format!("rinkside-tree-size-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(dir.join("a")).unwrap();
        std::fs::write(dir.join("a/x"), b"1234").unwrap();
        let mut t = TreeSize::new();
        assert_eq!(t.get(&dir), 4);
        std::fs::write(dir.join("y"), b"56").unwrap();
        t.due = Instant::now() + Duration::from_secs(60);
        assert_eq!(t.get(&dir), 4);
        t.due = Instant::now();
        assert_eq!(t.get(&dir), 6);
        let _ = std::fs::remove_dir_all(&dir);
    }
}
