//! nhl-legacy-builder: turns your own NHL Legacy disc dump into a playable
//! install, on Windows and Linux. Same commands and output as the old C++
//! builder (tools/packager, removed 2026-12-06).
//!
//! With arguments: the command line below. With none (double-clicked):
//! prompts for the dump and the install folder, then installs.

use nhl_builder::install;
use std::io::{BufRead, Write};
use std::path::PathBuf;
use std::process::ExitCode;

const VERSION: &str = env!("CARGO_PKG_VERSION");

const USAGE: &str = "NHL Legacy Recomp Builder - turns your NHL Legacy disc dump into a playable PC port.

Usage:
  nhl-legacy-builder install --iso <path-to.iso> --out <dir>
  nhl-legacy-builder install --from <extracted-folder> --out <dir>
  nhl-legacy-builder verify  --iso <path-to.iso>
  nhl-legacy-builder verify  --from <extracted-folder>

Commands:
  install   Validate the dump, extract game files and assemble a
            ready-to-run install at <dir>.
  verify    Validate the dump only (no extraction). Reports the
            detected disc layout and whether default.xex matches
            the supported game build.

Options:
  --iso <path>      Path to a raw Xbox 360 disc image (.iso).
  --from <dir>      Path to an already-extracted game folder
                    (must contain default.xex).
  --out <dir>       Install destination (created if missing).
  --payload <dir>   Override the payload directory (default: the
                    'payload' folder next to this executable).
  --runner <path>   Linux: the Proton 'proton' script or 'wine' program
                    that runs the Windows archive unpacker (default:
                    the launcher's setting, else the newest Proton).
  --help            Show this help.
  --version         Show version information.

Run with no arguments for interactive mode.";

#[derive(Default)]
struct Args {
    command: Option<String>,
    iso: Option<PathBuf>,
    from: Option<PathBuf>,
    out: Option<PathBuf>,
    payload: Option<PathBuf>,
    runner: Option<String>,
}

fn parse_args(argv: &[String]) -> Result<Args, String> {
    let mut a = Args::default();
    let mut it = argv.iter();
    while let Some(arg) = it.next() {
        let mut value = |flag: &str| it.next().cloned().ok_or_else(|| format!("{flag} requires a value"));
        match arg.as_str() {
            "install" | "verify" => a.command = Some(arg.clone()),
            "--help" | "-h" | "/?" => {
                a.command = Some("help".into());
                return Ok(a);
            }
            "--version" => {
                a.command = Some("version".into());
                return Ok(a);
            }
            "--iso" => a.iso = Some(value("--iso")?.into()),
            "--from" => a.from = Some(value("--from")?.into()),
            "--out" => a.out = Some(value("--out")?.into()),
            "--payload" => a.payload = Some(value("--payload")?.into()),
            "--runner" => a.runner = Some(value("--runner")?),
            other => return Err(format!("unknown argument: {other}")),
        }
    }
    match a.command.as_deref() {
        None => return Err("no command given (expected 'install' or 'verify')".into()),
        Some("install") if a.out.is_none() => return Err("install requires --out <dir>".into()),
        _ => {}
    }
    match (&a.iso, &a.from) {
        (Some(_), Some(_)) => Err("--iso and --from are mutually exclusive".into()),
        (None, None) => Err("an input is required: --iso <path> or --from <dir>".into()),
        _ => Ok(a),
    }
}

fn default_payload() -> PathBuf {
    rinkside_core::paths::payload_dir(&rinkside_core::paths::exe_dir())
}

/// The launcher's runner setting, so installs from the launcher and by hand
/// pick the same Proton.
fn default_runner() -> String {
    rinkside_core::config::Config::load().runner
}

fn run(opts: &install::Options) -> ExitCode {
    match install::run(opts) {
        Ok(()) => ExitCode::SUCCESS,
        Err(e) => {
            let _ = std::io::stdout().flush();
            eprintln!("\nERROR: {}", e.describe());
            ExitCode::FAILURE
        }
    }
}

fn prompt(text: &str) -> String {
    print!("{text}");
    let _ = std::io::stdout().flush();
    let mut line = String::new();
    let _ = std::io::stdin().lock().read_line(&mut line);
    // Trim whitespace and quotes ("Copy as path" and drag-and-drop add them).
    line.trim().trim_matches(['"', '\'']).trim().to_string()
}

fn interactive() -> ExitCode {
    println!(
        "NHL Legacy Recomp Builder v{VERSION}\n----------------------------------------\n\
         Turns your own NHL Legacy disc dump into a playable PC port.\n\
         You need either a raw .iso of the disc or an already-extracted\n\
         game folder (containing default.xex).\n"
    );
    let input = prompt("Path to your NHL Legacy .iso or extracted folder: ");
    if input.is_empty() {
        eprintln!("No input given - nothing to do.");
        return ExitCode::from(2);
    }
    let mut out = prompt("Install location [NHL Legacy]: ");
    if out.is_empty() {
        out = "NHL Legacy".into();
    }
    let input = PathBuf::from(input);
    let opts = install::Options {
        input_is_folder: input.is_dir(),
        input,
        out_dir: out.into(),
        payload_dir: default_payload(),
        verify_only: false,
        runner: default_runner(),
        proton_dir: rinkside_core::config::Config::load().proton_dir,
        cancel: None,
    };
    println!();
    let code = run(&opts);
    print!("\nPress Enter to exit.");
    let _ = std::io::stdout().flush();
    let _ = std::io::stdin().lock().read_line(&mut String::new());
    code
}

fn main() -> ExitCode {
    let argv: Vec<String> = std::env::args().skip(1).collect();
    if argv.is_empty() {
        return interactive();
    }
    let args = match parse_args(&argv) {
        Ok(a) => a,
        Err(e) => {
            eprintln!("ERROR: {e}\n\n{USAGE}");
            return ExitCode::from(2);
        }
    };
    match args.command.as_deref() {
        Some("help") => {
            println!("{USAGE}");
            return ExitCode::SUCCESS;
        }
        Some("version") => {
            println!("nhl-legacy-builder {VERSION}");
            return ExitCode::SUCCESS;
        }
        _ => {}
    }
    let opts = install::Options {
        input_is_folder: args.from.is_some(),
        input: args.iso.or(args.from).expect("checked by parse_args"),
        out_dir: args.out.unwrap_or_default(),
        payload_dir: args.payload.unwrap_or_else(default_payload),
        verify_only: args.command.as_deref() == Some("verify"),
        runner: args.runner.unwrap_or_else(default_runner),
        proton_dir: rinkside_core::config::Config::load().proton_dir,
        cancel: None,
    };
    run(&opts)
}
