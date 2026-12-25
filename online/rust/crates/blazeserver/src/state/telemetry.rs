//! Telemetry to the match server (C# `TelemetryForwarder`, `TelemetrySink`, `TelemetryUploader`):
//! the server's own game events as NDJSON lines, sent every 10 s to `/api/server/telemetry`. Slots
//! only, never names, addresses or account ids. On unless `Telemetry: false` or the match server
//! is unset. Never blocks, never holds more than 20,000 lines; when the match server cannot be
//! reached what is queued is dropped.

use std::collections::VecDeque;
use std::sync::atomic::{AtomicBool, AtomicU64, Ordering};
use std::sync::{Arc, Mutex};
use std::time::Duration;

use serde_json::{json, Value as Json};

use crate::links::matchserver;
use crate::log::{log_info, log_warn};
use crate::state::Server;

const MAX_QUEUED: usize = 20_000;
const MAX_BATCH: usize = 256 * 1024;

#[derive(Default)]
pub struct Telemetry {
    enabled: AtomicBool,
    lines: Mutex<VecDeque<String>>,
    dropped: AtomicU64,
}

impl Telemetry {
    pub fn event(&self, game: u64, evt: &str, slot: Option<u8>, reason: Option<String>, detail: Option<Json>) {
        self.event_from("blaze", game, evt, slot, reason, detail);
    }

    /// On once the uploader runs (Telemetry on, a match server and its key set).
    pub fn enabled(&self) -> bool {
        self.enabled.load(Ordering::Relaxed)
    }

    /// An event line from `src` ("blaze", or "relay" for the provider in this process).
    pub fn event_from(&self, src: &str, game: u64, evt: &str, slot: Option<u8>, reason: Option<String>, detail: Option<Json>) {
        if !self.enabled() {
            return;
        }
        let mut line = event_line(src, game, evt, detail);
        if let Some(s) = slot {
            line["slot"] = json!(s);
        }
        if let Some(r) = reason {
            line["reason"] = json!(r);
        }
        self.line(line.to_string());
    }

    /// A finished line: ours, or one from a relay of the provider in this process.
    pub fn line(&self, line: String) {
        if !self.enabled() || line.is_empty() {
            return;
        }
        let mut q = self.lines.lock().unwrap();
        if q.len() >= MAX_QUEUED {
            self.dropped.fetch_add(1, Ordering::Relaxed);
        } else {
            q.push_back(line);
        }
    }

    fn take_batch(&self) -> Option<String> {
        let mut q = self.lines.lock().unwrap();
        let mut body = String::new();
        while let Some(l) = q.front() {
            if body.len() + l.len() + 1 > MAX_BATCH && !body.is_empty() {
                break;
            }
            let l = q.pop_front().unwrap();
            if l.len() + 1 > MAX_BATCH {
                self.dropped.fetch_add(1, Ordering::Relaxed);
                continue;
            }
            body.push_str(&l);
            body.push('\n');
        }
        (!body.is_empty()).then_some(body)
    }

    fn drop_queued(&self, batch: &str) {
        let mut q = self.lines.lock().unwrap();
        let n = batch.matches('\n').count() + q.len();
        q.clear();
        self.dropped.fetch_add(n as u64, Ordering::Relaxed);
    }
}

/// The contract's common fields, then the event and its detail (slot and reason are added after).
pub fn event_line(src: &str, game: u64, evt: &str, detail: Option<Json>) -> Json {
    let ts = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map(|d| d.as_millis() as u64).unwrap_or(0);
    let mut line = json!({"v": 1, "src": src, "game": game, "ts": ts, "kind": "event", "event": evt});
    if let Some(d) = detail {
        line["detail"] = d;
    }
    line
}

/// Telemetry on, and a match server and its key to post it with.
pub fn configured(cfg: &crate::config::Config) -> bool {
    cfg.telemetry && !cfg.match_server_url.is_empty() && !cfg.match_server_key.is_empty()
}

pub async fn run(srv: Arc<Server>) {
    let cfg = &srv.cfg;
    if !configured(cfg) {
        return;
    }
    let t = &srv.telemetry;
    t.enabled.store(true, Ordering::Relaxed);
    let mut failing = false;
    loop {
        tokio::time::sleep(Duration::from_secs(10)).await;
        while let Some(body) = t.take_batch() {
            match matchserver::post(cfg, "/api/server/telemetry", "application/x-ndjson", body.clone(), &[], Duration::from_secs(5)).await {
                Ok(code) if (200..300).contains(&code) => {
                    if failing {
                        log_info!("TelemetryUploader", "telemetry: the match server answers again ({} lines dropped so far)", t.dropped.load(Ordering::Relaxed));
                    }
                    failing = false;
                }
                other => {
                    if !failing {
                        log_warn!("TelemetryUploader", "telemetry not sent, dropping it until the match server answers: {}",
                            other.map_or_else(|e| e, |c| format!("status {c}")));
                    }
                    failing = true;
                    t.drop_queued(&body);
                    break;
                }
            }
        }
    }
}
