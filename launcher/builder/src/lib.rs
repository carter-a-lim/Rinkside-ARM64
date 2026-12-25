//! The builder as a library: the command-line binary (main.rs) and the iOS
//! static library (the C ABI below) share the same install code.

mod errors;
pub mod install;
#[cfg(any(target_os = "macos", target_os = "ios"))]
mod mac_archives;
mod manifest;
pub mod progress;
mod source;
mod xdvdfs;

use std::cell::{Cell, RefCell};
use std::ffi::{c_char, c_int, c_void, CStr, CString};
use std::panic::{catch_unwind, AssertUnwindSafe};
use std::path::PathBuf;
use std::sync::atomic::{AtomicI32, Ordering};

use errors::Code;

/// Result codes returned by nhl_builder_install (include/nhl_builder.h).
pub const NHL_BUILDER_OK: c_int = 0;
pub const NHL_BUILDER_ERROR: c_int = 1;
pub const NHL_BUILDER_CANCELLED: c_int = 2;
pub const NHL_BUILDER_DISK_FULL: c_int = 3;
pub const NHL_BUILDER_BAD_INPUT: c_int = 4;
pub const NHL_BUILDER_BAD_PAYLOAD: c_int = 5;
pub const NHL_BUILDER_UNWRITABLE: c_int = 6;

/// Event kinds passed to the progress callback.
pub const NHL_BUILDER_EVENT_STAGE: c_int = 0;
pub const NHL_BUILDER_EVENT_PROGRESS: c_int = 1;

/// Progress callback type (nhl_builder_progress_fn in include/nhl_builder.h).
pub type ProgressFn = extern "C" fn(
    kind: c_int,
    stage: c_int,
    stage_count: c_int,
    fraction: f64,
    done: u64,
    total: u64,
    text: *const c_char,
    user_data: *mut c_void,
);

struct SendPtr(*mut c_void);

impl SendPtr {
    fn get(&self) -> *mut c_void {
        self.0
    }
}

// The callback and its user data are only used on the thread that called
// nhl_builder_install.
unsafe impl Send for SendPtr {}

thread_local! {
    static LAST_ERROR: RefCell<CString> = RefCell::new(CString::default());
}

fn set_last_error(message: &str) {
    let text = CString::new(message.replace('\0', " ")).unwrap_or_default();
    LAST_ERROR.with(|slot| *slot.borrow_mut() = text);
}

fn code_for(code: Code) -> c_int {
    match code {
        Code::Cancelled => NHL_BUILDER_CANCELLED,
        Code::DiskFull => NHL_BUILDER_DISK_FULL,
        Code::InputMissing | Code::NotXdvdfs | Code::Truncated | Code::NoDefaultXex | Code::HashMismatch => {
            NHL_BUILDER_BAD_INPUT
        }
        Code::BadPayload => NHL_BUILDER_BAD_PAYLOAD,
        Code::OutDirUnwritable => NHL_BUILDER_UNWRITABLE,
        Code::ExtractFailed => NHL_BUILDER_ERROR,
    }
}

fn path_from_c(ptr: *const c_char) -> Option<PathBuf> {
    if ptr.is_null() {
        return None;
    }
    let text = unsafe { CStr::from_ptr(ptr) }.to_string_lossy();
    if text.is_empty() {
        return None;
    }
    Some(PathBuf::from(text.into_owned()))
}

/// Installs the game from input_path (a raw .iso, or an extracted folder when
/// input_is_folder is non-zero) into the empty out_dir, using
/// payload_dir/manifest.toml. cancel_flag may be null; when it points at a
/// non-zero int32 the install stops at the next chunk or archive file and
/// returns NHL_BUILDER_CANCELLED.
#[no_mangle]
pub extern "C" fn nhl_builder_install(
    input_path: *const c_char,
    input_is_folder: c_int,
    out_dir: *const c_char,
    payload_dir: *const c_char,
    progress: Option<ProgressFn>,
    user_data: *mut c_void,
    cancel_flag: *const i32,
) -> c_int {
    let result = catch_unwind(AssertUnwindSafe(|| {
        set_last_error("");
        let Some(input) = path_from_c(input_path) else {
            set_last_error("The input path is empty.");
            return NHL_BUILDER_BAD_INPUT;
        };
        let Some(out) = path_from_c(out_dir) else {
            set_last_error("The install destination is empty.");
            return NHL_BUILDER_UNWRITABLE;
        };
        let Some(payload) = path_from_c(payload_dir) else {
            set_last_error("The payload directory is empty.");
            return NHL_BUILDER_BAD_PAYLOAD;
        };
        let cancel = || {
            if cancel_flag.is_null() {
                return false;
            }
            // SAFETY: the caller keeps the flag alive for the whole call and
            // writes it atomically (std::atomic or __atomic_store_n).
            unsafe { AtomicI32::from_ptr(cancel_flag as *mut i32).load(Ordering::Relaxed) != 0 }
        };
        let opts = install::Options {
            input,
            input_is_folder: input_is_folder != 0,
            out_dir: out,
            payload_dir: payload,
            verify_only: false,
            runner: String::new(),
            proton_dir: String::new(),
            cancel: Some(&cancel),
        };
        let sink = progress.map(|callback| {
            let user = SendPtr(user_data);
            let stage = Cell::new((0i32, 0i32));
            let sink: progress::Sink = Box::new(move |event: &progress::Event| match event {
                progress::Event::Stage { index, count, text } => {
                    stage.set((*index as i32, *count as i32));
                    let text = CString::new(text.as_str()).unwrap_or_default();
                    callback(
                        NHL_BUILDER_EVENT_STAGE,
                        *index as c_int,
                        *count as c_int,
                        0.0,
                        0,
                        0,
                        text.as_ptr(),
                        user.get(),
                    );
                }
                progress::Event::Progress { done, total, current } => {
                    let (index, count) = stage.get();
                    let fraction = if *total == 0 { 1.0 } else { *done as f64 / *total as f64 };
                    let text = CString::new(current.as_str()).unwrap_or_default();
                    callback(
                        NHL_BUILDER_EVENT_PROGRESS,
                        index,
                        count,
                        fraction,
                        *done,
                        *total,
                        text.as_ptr(),
                        user.get(),
                    );
                }
            });
            sink
        });
        match progress::with_sink(sink, || install::run(&opts)) {
            Ok(()) => NHL_BUILDER_OK,
            Err(error) => {
                set_last_error(&error.describe());
                code_for(error.code)
            }
        }
    }));
    match result {
        Ok(code) => code,
        Err(_) => {
            set_last_error("The installer stopped unexpectedly.");
            NHL_BUILDER_ERROR
        }
    }
}

/// The last error message on this thread, as a NUL-terminated UTF-8 string.
/// The pointer stays valid until the next nhl_builder_install call on the
/// same thread.
#[no_mangle]
pub extern "C" fn nhl_builder_last_error() -> *const c_char {
    LAST_ERROR.with(|slot| slot.borrow().as_ptr())
}
