//! The newest release's patch notes under NewsText on the loading screen's What's New page, read from GitHub
//! (PatchNotesUrl) every ten minutes, so a new or edited release shows without a deploy.

use std::sync::Arc;
use std::time::Duration;

use serde_json::Value as Json;

use super::Server;
use crate::log::{log_info, log_warn};

const EVERY: Duration = Duration::from_secs(600);
/// The game's MessagePart.DATA holds 0x28B bytes with its NUL (TDF member table at 0x820EB0D4).
const MAX_BYTES: usize = 0x28B - 1;
/// The page clips what is below its 12th line; a line holds about 60 letters (the font is proportional).
const MAX_LINES: usize = 12;
const LINE_CHARS: usize = 57;

pub async fn run(srv: Arc<Server>) {
    let welcome = srv.cfg.news_text.trim();
    if srv.cfg.patch_notes_url.is_empty() || welcome.is_empty() {
        return;
    }
    loop {
        let url = srv.cfg.patch_notes_url.clone();
        let got = tokio::task::spawn_blocking(move || {
            ureq::get(&url).timeout(Duration::from_secs(10)).call().map_err(|e| e.to_string())?.into_json::<Json>().map_err(|e| e.to_string())
        });
        match got.await.unwrap_or_else(|e| Err(e.to_string())) {
            Ok(release) => {
                let version = release["tag_name"].as_str().unwrap_or_default().trim_start_matches('v');
                let text = with_notes(welcome, version, release["body"].as_str().unwrap_or_default());
                let mut news = srv.news_text.lock().unwrap();
                if *news != text {
                    log_info!("PatchNotes", "What's New: the notes of {version} ({} bytes)", text.len());
                    *news = text;
                }
            }
            // The last notes stay up.
            Err(e) => log_warn!("PatchNotes", "release notes: {e}"),
        }
        tokio::time::sleep(EVERY).await;
    }
}

/// `welcome`, then the release's bullet points: whole when they all fit, else each one's first
/// sentence, as many as fit and how many are left. Without bullet points (the text release.yml
/// writes until someone edits it), `welcome` alone.
fn with_notes(welcome: &str, version: &str, body: &str) -> String {
    let full: Vec<String> = body.lines().filter_map(bullet).collect();
    if full.is_empty() {
        return welcome.to_string();
    }
    let head = format!("{welcome}\nNew in {version}:");
    let all = full.iter().fold(head.clone(), |t, b| t + "\n- " + b);
    if fits(&all) {
        return all;
    }
    let mut text = head;
    for (i, b) in full.iter().enumerate() {
        let line = format!("\n- {}", b.split_once(". ").map_or(b.as_str(), |(first, _)| first).trim_end_matches('.'));
        let left = full.len() - i - 1;
        let more = |n: usize| if n == 0 { String::new() } else { format!("\n+ {n} more") };
        if !fits(&format!("{text}{line}{}", more(left))) {
            // The heading alone says nothing.
            return if i == 0 { welcome.to_string() } else { text + &more(left + 1) };
        }
        text += &line;
    }
    text
}

fn fits(text: &str) -> bool {
    let lines: usize = text.lines().map(|line| {
        let (mut rows, mut used) = (1, 0);
        for word in line.split(' ').map(|w| w.chars().count()) {
            if used > 0 && used + 1 + word > LINE_CHARS {
                rows += 1;
                used = word;
            } else {
                used += word + usize::from(used > 0);
            }
        }
        rows
    }).sum();
    text.len() <= MAX_BYTES && lines <= MAX_LINES
}

/// A Markdown list item as plain text: no bold, code marks, link targets or issue numbers.
fn bullet(line: &str) -> Option<String> {
    let line = line.trim();
    let mut rest = line.strip_prefix("- ").or_else(|| line.strip_prefix("* "))?;
    let mut out = String::new();
    while let Some(open) = rest.find(['[', '(']) {
        let (before, at) = rest.split_at(open);
        out += before;
        let link = at.strip_prefix('[').and_then(|l| l.split_once("](")).and_then(|(label, l)| Some((label, l.split_once(')')?.1)));
        let issue = at.strip_prefix("(#").and_then(|l| l.split_once(')'))
            .filter(|(n, _)| n.chars().all(|c| c.is_ascii_digit() || ", #".contains(c)));
        if let Some((label, after)) = link {
            out += label;
            rest = after;
        } else if let Some((_, after)) = issue {
            out.truncate(out.trim_end().len());
            rest = after;
        } else {
            out += &at[..1];
            rest = &at[1..];
        }
    }
    let text = (out + rest).replace("**", "").replace('`', "").trim().to_string();
    (!text.is_empty()).then_some(text)
}
