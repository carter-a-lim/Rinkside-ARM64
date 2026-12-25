//! The one-line progress display. The launcher reads these lines too: "  12.3%
//! 45.6 MB/s  <file>" redrawn with \r is the current step's progress, and
//! "[stage] n/count text" starts the next step.
//!
//! The iOS static library installs a sink (with_sink) so the app shell gets
//! the same events without parsing stdout.

use std::cell::RefCell;
use std::io::Write;
use std::time::{Duration, Instant};

pub const STAGE_COUNT: u32 = 3;

/// One progress event for a sink (the C ABI forwards these to the app shell).
#[derive(Clone, Debug, PartialEq)]
pub enum Event {
    Stage { index: u32, count: u32, text: String },
    Progress { done: u64, total: u64, current: String },
}

pub type Sink = Box<dyn Fn(&Event) + Send>;

thread_local! {
    static SINK: RefCell<Option<Sink>> = const { RefCell::new(None) };
}

struct Restore(Option<Sink>);

impl Drop for Restore {
    fn drop(&mut self) {
        let previous = self.0.take();
        SINK.with(|slot| *slot.borrow_mut() = previous);
    }
}

/// Installs the sink for the current thread while f runs, then restores the
/// previous sink. The installer runs on one thread, so a thread-local sink
/// needs no locking and never leaks into another install.
pub fn with_sink<T>(sink: Option<Sink>, f: impl FnOnce() -> T) -> T {
    let previous = SINK.with(|slot| slot.replace(sink));
    let _restore = Restore(previous);
    f()
}

fn emit(event: Event) {
    SINK.with(|slot| {
        if let Some(sink) = slot.borrow().as_ref() {
            sink(&event);
        }
    });
}

pub fn stage(n: u32, text: &str) {
    emit(Event::Stage { index: n, count: STAGE_COUNT, text: text.to_string() });
    println!("[stage] {n}/{STAGE_COUNT} {text}");
    let _ = std::io::stdout().flush();
}

#[derive(Default)]
pub struct ProgressLine {
    start: Option<Instant>,
    last_draw: Option<Instant>,
}

impl ProgressLine {
    pub fn update(&mut self, done: u64, total: u64, current: &str) {
        let now = Instant::now();
        let start = *self.start.get_or_insert(now);
        // Throttled, but the 100% state is always drawn.
        if let Some(last) = self.last_draw {
            if done < total && now - last < Duration::from_millis(100) {
                return;
            }
        }
        self.last_draw = Some(now);
        emit(Event::Progress { done, total, current: current.to_string() });
        let pct = if total == 0 { 100.0 } else { 100.0 * done as f64 / total as f64 };
        let secs = (now - start).as_secs_f64();
        let mbps = if secs > 0.01 { done as f64 / (1024.0 * 1024.0) / secs } else { 0.0 };
        // Under a typical 120-column console: long names keep their end.
        const MAX_NAME: usize = 60;
        let chars: Vec<char> = current.chars().collect();
        let name: String = if chars.len() > MAX_NAME {
            format!("...{}", chars[chars.len() - (MAX_NAME - 3)..].iter().collect::<String>())
        } else {
            current.to_string()
        };
        print!("\r  {pct:5.1}%  {mbps:7.1} MB/s  {name:<MAX_NAME$}");
        let _ = std::io::stdout().flush();
    }

    pub fn finish(&mut self) {
        if self.last_draw.is_some() {
            println!();
            let _ = std::io::stdout().flush();
        }
    }
}
