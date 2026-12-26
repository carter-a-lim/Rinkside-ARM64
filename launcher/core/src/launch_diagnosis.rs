//! Windows loader diagnostics. Creation, waiting and continuing stay on one worker thread.
use crate::{config::Config, launcher_log as log, paths};
use std::collections::BTreeMap;
use std::ffi::OsString;
use std::os::windows::{ffi::OsStringExt, io::AsRawHandle, process::CommandExt};
use std::path::PathBuf;
use std::process::{Child, Command, Stdio};
use std::time::{Duration, Instant};
use windows_sys::Win32::{
    Foundation::*,
    Globalization::{MultiByteToWideChar, CP_ACP},
    Storage::FileSystem::GetFinalPathNameByHandleW,
    System::{Diagnostics::Debug::*, Threading::DEBUG_ONLY_THIS_PROCESS},
};

/// Freeze everything at the first start, including inherited environment and relative paths.
pub struct LaunchSpec {
    exe: PathBuf,
    cwd: PathBuf,
    args: Vec<OsString>,
    env: Vec<(OsString, OsString)>,
}
impl LaunchSpec {
    pub fn new(cfg: &Config, extra: &BTreeMap<String, String>) -> Self {
        let mut env: Vec<_> = std::env::vars_os().collect();
        for (key, value) in extra {
            env.retain(|(k, _)| !k.to_string_lossy().eq_ignore_ascii_case(key));
            env.push((key.into(), value.into()));
        }
        Self {
            exe: std::path::absolute(cfg.game_path()).unwrap_or_else(|_| cfg.game_path()),
            cwd: std::path::absolute(&cfg.install_dir)
                .unwrap_or_else(|_| cfg.install_dir.clone().into()),
            args: vec![
                "--user_data_root".into(),
                paths::guest_path(&cfg.save_dir()).into(),
            ],
            env,
        }
    }
    fn command(&self) -> Command {
        let mut cmd = Command::new(&self.exe);
        cmd.args(&self.args)
            .current_dir(&self.cwd)
            .env_clear()
            .envs(self.env.iter().cloned())
            .stdin(Stdio::null());
        cmd
    }
    pub fn start(&self) -> Result<Child, String> {
        self.command()
            .spawn()
            .map_err(|e| format!("couldn't start {}: {e}", paths::GAME_EXE))
    }
    pub fn diagnose(self, original_code: u32) -> Diagnosis {
        let mut out = Diagnosis {
            child: None,
            notice: String::new(),
        };
        let mut lines = vec![format!(
            "--- DLL diagnosis: original exit {original_code:#010X} ---"
        )];
        // std's Windows Command uses CreateProcessW; this adds DEBUG_ONLY_THIS_PROCESS to it.
        let spawned = self
            .command()
            .creation_flags(DEBUG_ONLY_THIS_PROCESS)
            .spawn();
        let mut child = match spawned {
            Ok(c) => c,
            Err(e) => {
                lines.push(format!("diagnostic CreateProcessW failed: {e}"));
                log::line(lines.join("\n"));
                out.notice = format!("DLL diagnosis couldn't start: {e}. Press Report a problem to send the details.");
                return out;
            }
        };
        lines.push(format!("diagnostic game started (pid {})", child.id()));
        let process = child.as_raw_handle();
        let mut modules: BTreeMap<usize, Module> = BTreeMap::new();
        let mut loads = Vec::new();
        let mut initial_breakpoint = true;
        let mut saw_exit = false;
        let mut known_failure = None;
        // One-shot breakpoints on each DLL's entry point: the loader runs DLL entry points one at
        // a time on its thread, so the last one reached before a 0xC0000142 exit is the DLL whose
        // DLL_PROCESS_ATTACH failed (Windows prints nothing a debugger can read about it).
        let mut entries: BTreeMap<usize, (PathBuf, Vec<u8>)> = BTreeMap::new();
        let mut initializing: Option<PathBuf> = None;
        let start = Instant::now();
        unsafe {
            // Also protects a successful retry if the launcher closes during diagnosis.
            if DebugSetProcessKillOnExit(0) == 0 {
                lines.push(format!(
                    "DebugSetProcessKillOnExit failed: {}",
                    std::io::Error::last_os_error()
                ));
            }
            loop {
                if start.elapsed() >= Duration::from_secs(15) {
                    clear_entries(process, &mut entries);
                    if DebugActiveProcessStop(child.id()) != 0 {
                        lines.push("the second start worked; detached after 15 s".into());
                        out.notice =
                            "The second start worked. The game is running normally.".into();
                        out.child = Some(child);
                        break;
                    }
                    lines.push(format!(
                        "DebugActiveProcessStop failed: {}",
                        std::io::Error::last_os_error()
                    ));
                    // Keep pumping events rather than abandoning a suspended debuggee.
                }
                let mut event: DEBUG_EVENT = std::mem::zeroed();
                if WaitForDebugEvent(&mut event, 100) == 0 {
                    let error = GetLastError();
                    if error == ERROR_SEM_TIMEOUT {
                        continue;
                    }
                    lines.push(format!("WaitForDebugEvent failed: {error}"));
                    clear_entries(process, &mut entries);
                    if DebugActiveProcessStop(child.id()) != 0 {
                        out.child = Some(child);
                    }
                    break;
                }
                let mut status = DBG_CONTINUE;
                let mut exited = false;
                match event.dwDebugEventCode {
                    CREATE_PROCESS_DEBUG_EVENT => {
                        let info = event.u.CreateProcessInfo;
                        let path = take_path(info.hFile).unwrap_or_else(|| self.exe.clone());
                        let base = info.lpBaseOfImage as usize;
                        modules.insert(base, Module::new(path, base));
                        // Windows owns the event process/thread handles and closes them on
                        // the corresponding exit event. Only hFile belongs to us.
                    }
                    CREATE_THREAD_DEBUG_EVENT => {}
                    LOAD_DLL_DEBUG_EVENT => {
                        let info = event.u.LoadDll;
                        let base = info.lpBaseOfDll as usize;
                        let path = take_path(info.hFile);
                        let module = Module::new(
                            path.unwrap_or_else(|| {
                                PathBuf::from(format!("<unknown DLL at {base:#X}>"))
                            }),
                            base,
                        );
                        if let Some(entry) = entry_point(process, base) {
                            let mut orig = vec![0u8; BREAKPOINT.len()];
                            if read(process, entry, &mut orig) && write(process, entry, BREAKPOINT) {
                                entries.insert(entry, (module.path.clone(), orig));
                            }
                        }
                        let description = log::file_description(&module.path);
                        lines.push(format!("LOAD_DLL {base:#X}: {description}"));
                        loads.push(description);
                        modules.insert(base, module);
                    }
                    UNLOAD_DLL_DEBUG_EVENT => {
                        let base = event.u.UnloadDll.lpBaseOfDll as usize;
                        let name = modules
                            .remove(&base)
                            .map(|m| m.path.display().to_string())
                            .unwrap_or_else(|| "unknown".into());
                        lines.push(format!("UNLOAD_DLL {base:#X}: {name}"));
                    }
                    OUTPUT_DEBUG_STRING_EVENT => {
                        let info = event.u.DebugString;
                        let len = info.nDebugStringLength as usize;
                        let mut bytes = vec![0u8; len * if info.fUnicode != 0 { 2 } else { 1 }];
                        let mut read = 0;
                        if ReadProcessMemory(
                            process,
                            info.lpDebugStringData as _,
                            bytes.as_mut_ptr() as _,
                            bytes.len(),
                            &mut read,
                        ) != 0
                        {
                            bytes.truncate(read);
                            let text = if info.fUnicode != 0 {
                                String::from_utf16_lossy(
                                    &bytes
                                        .chunks_exact(2)
                                        .map(|b| u16::from_le_bytes([b[0], b[1]]))
                                        .collect::<Vec<_>>(),
                                )
                            } else {
                                let mut wide = vec![0u16; bytes.len()];
                                let len = MultiByteToWideChar(
                                    CP_ACP,
                                    0,
                                    bytes.as_ptr(),
                                    bytes.len() as i32,
                                    wide.as_mut_ptr(),
                                    wide.len() as i32,
                                );
                                if len > 0 {
                                    String::from_utf16_lossy(&wide[..len as usize])
                                } else {
                                    String::from_utf8_lossy(&bytes).into_owned()
                                }
                            };
                            let text = text.trim_end_matches('\0');
                            // Only identify a failure from an explicit loader error, never load order alone.
                            if text.to_ascii_lowercase().contains("failed") {
                                // Quoted paths also identify a missing DLL that never had a load event.
                                let named = text
                                    .split(['"', '\''])
                                    .find(|part| part.to_ascii_lowercase().ends_with(".dll"));
                                known_failure = named
                                    .map(PathBuf::from)
                                    .or_else(|| {
                                        modules
                                            .values()
                                            .find(|m| {
                                                m.path.file_name().is_some_and(|n| {
                                                    text.to_lowercase().contains(
                                                        &n.to_string_lossy().to_lowercase(),
                                                    )
                                                })
                                            })
                                            .map(|m| m.path.clone())
                                    })
                                    .or(known_failure);
                            }
                            lines.push(format!("OUTPUT_DEBUG_STRING: {text}"));
                        } else {
                            lines.push("OUTPUT_DEBUG_STRING: <ReadProcessMemory failed>".into());
                        }
                    }
                    EXCEPTION_DEBUG_EVENT => {
                        let info = event.u.Exception;
                        let code = info.ExceptionRecord.ExceptionCode;
                        let address = info.ExceptionRecord.ExceptionAddress as usize;
                        let module = modules
                            .values()
                            .find(|m| address >= m.base && address - m.base < m.size);
                        lines.push(format!(
                            "{}-chance exception {code:#010X} at {address:#X}; module: {}",
                            if info.dwFirstChance != 0 {
                                "first"
                            } else {
                                "second"
                            },
                            module
                                .map(|m| m.path.display().to_string())
                                .unwrap_or_else(|| "unknown".into())
                        ));
                        if code == STATUS_BREAKPOINT && info.dwFirstChance != 0 && entries.contains_key(&address) {
                            let (path, orig) = entries.remove(&address).unwrap();
                            write(process, address, &orig);
                            rewind(event.dwThreadId, address);
                            lines.pop(); // not a fault: the entry-point breakpoint
                            lines.push(format!("DLL init: {}", path.display()));
                            initializing = Some(path);
                        } else if code == STATUS_BREAKPOINT
                            && info.dwFirstChance != 0
                            && initial_breakpoint
                        {
                            initial_breakpoint = false;
                        } else {
                            status = DBG_EXCEPTION_NOT_HANDLED;
                        }
                    }
                    EXIT_PROCESS_DEBUG_EVENT => {
                        let code = event.u.ExitProcess.dwExitCode;
                        lines.push(format!("EXIT_PROCESS {code:#010X}"));
                        saw_exit = true;
                        exited = true;
                    }
                    _ => {} // Thread exits and RIP events need no resources released.
                }
                if ContinueDebugEvent(event.dwProcessId, event.dwThreadId, status) == 0 {
                    lines.push(format!(
                        "ContinueDebugEvent failed: {}",
                        std::io::Error::last_os_error()
                    ));
                    clear_entries(process, &mut entries);
                    if DebugActiveProcessStop(child.id()) != 0 {
                        out.child = Some(child);
                    }
                    break;
                }
                if exited {
                    let _ = child.wait();
                    break;
                }
            }
        }
        let last = loads
            .last()
            .map(String::as_str)
            .unwrap_or("unknown (no DLL load event)");
        // The loader prints the failing DLL by name only: name the loaded copy (its full path,
        // version and size) when one was loaded. Load order alone is a clue (a failing DLL's own
        // dependencies load after it), so the last load is logged as that.
        // An entry point reached and then the exit with the original code: that DLL's init failed.
        if saw_exit && known_failure.is_none() {
            known_failure = initializing.clone();
        }
        let known_failure = known_failure.map(|named| {
            let name = named.file_name().map(|n| n.to_string_lossy().to_lowercase());
            modules
                .values()
                .find(|m| name.is_some() && m.path.file_name().map(|n| n.to_string_lossy().to_lowercase()) == name)
                .map(|m| m.path.clone())
                .unwrap_or(named)
        });
        if let Some(path) = &known_failure {
            let shown = PathBuf::from(path.to_string_lossy().trim_start_matches(r"\\?\"));
            lines.push(format!("failing DLL: {}", log::file_description(&shown)));
        }
        if saw_exit {
            lines.push(format!("last DLL loaded before the exit (a clue, not proof): {last}"));
        } else {
            lines.push(format!("last DLL loaded (no exit observed): {last}"));
        }
        lines.push(format!(
            "full DLL load list (in order):\n{}",
            loads.join("\n")
        ));
        lines.push("--- end DLL diagnosis ---".into());
        log::line(lines.join("\n"));
        if out.notice.is_empty() {
            let detail = known_failure
                .map(|p| format!("Failing DLL: {}.", p.file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_else(|| p.display().to_string())))
                .unwrap_or_else(|| {
                    format!("Last DLL loaded: {last} (a clue, not proof of failure).")
                });
            let meaning = log::exit_code_text(original_code).unwrap_or("Windows couldn't load it");
            let meaning = meaning.split(": ").nth(1).unwrap_or(meaning);
            out.notice = format!("The game couldn't start (error {original_code:#010X}: {meaning}). {detail} Press Report a problem to send the details.");
        }
        out
    }
}
pub struct Diagnosis {
    pub child: Option<Child>,
    pub notice: String,
}
struct Module {
    path: PathBuf,
    base: usize,
    size: usize,
}
impl Module {
    fn new(path: PathBuf, base: usize) -> Self {
        // SizeOfImage, not file length: PE sections are mapped at virtual offsets.
        let size = (|| -> Option<usize> {
            use std::io::{Read, Seek, SeekFrom};
            let mut file = std::fs::File::open(&path).ok()?;
            let mut dos = [0u8; 64];
            file.read_exact(&mut dos).ok()?;
            if &dos[..2] != b"MZ" {
                return None;
            }
            let pe = u32::from_le_bytes(dos[60..64].try_into().ok()?) as u64;
            file.seek(SeekFrom::Start(pe)).ok()?;
            let mut header = [0u8; 84];
            file.read_exact(&mut header).ok()?;
            if &header[..4] != b"PE\0\0" {
                return None;
            }
            Some(u32::from_le_bytes(header[80..84].try_into().ok()?) as usize)
        })()
        .unwrap_or(0);
        Self { path, base, size }
    }
}
unsafe fn close(handle: HANDLE) {
    if !handle.is_null() && handle != INVALID_HANDLE_VALUE {
        CloseHandle(handle);
    }
}
unsafe fn take_path(handle: HANDLE) -> Option<PathBuf> {
    if handle.is_null() || handle == INVALID_HANDLE_VALUE {
        return None;
    }
    let mut buf = vec![0u16; 32768];
    let len = GetFinalPathNameByHandleW(handle, buf.as_mut_ptr(), buf.len() as u32, 0) as usize;
    close(handle);
    if len == 0 || len >= buf.len() {
        return None;
    }
    Some(PathBuf::from(OsString::from_wide(&buf[..len])))
}

// The entry point of a PE image mapped at `base` in the debuggee (0 for resource-only DLLs).
unsafe fn entry_point(process: HANDLE, base: usize) -> Option<usize> {
    let mut lfanew = [0u8; 4];
    if !read(process, base + 0x3C, &mut lfanew) {
        return None;
    }
    let nt = base + u32::from_le_bytes(lfanew) as usize;
    let mut rva = [0u8; 4];
    if !read(process, nt + 0x28, &mut rva) {
        return None;
    }
    let rva = u32::from_le_bytes(rva) as usize;
    (rva != 0).then_some(base + rva)
}
unsafe fn read(process: HANDLE, at: usize, buf: &mut [u8]) -> bool {
    let mut done = 0;
    ReadProcessMemory(process, at as _, buf.as_mut_ptr() as _, buf.len(), &mut done) != 0 && done == buf.len()
}
unsafe fn write(process: HANDLE, at: usize, bytes: &[u8]) -> bool {
    use windows_sys::Win32::System::Memory::{VirtualProtectEx, PAGE_EXECUTE_READWRITE};
    let mut old = 0;
    if VirtualProtectEx(process, at as _, bytes.len(), PAGE_EXECUTE_READWRITE, &mut old) == 0 {
        return false;
    }
    let mut done = 0;
    let ok = WriteProcessMemory(process, at as _, bytes.as_ptr() as _, bytes.len(), &mut done) != 0;
    VirtualProtectEx(process, at as _, bytes.len(), old, &mut old);
    FlushInstructionCache(process, at as _, bytes.len());
    ok && done == bytes.len()
}
// The one-shot breakpoint written at a DLL entry point: int3 on x86-64, BRK #0xF000 on ARM64.
#[cfg(target_arch = "aarch64")]
const BREAKPOINT: &[u8] = &[0x00, 0x00, 0x3E, 0xD4];
#[cfg(not(target_arch = "aarch64"))]
const BREAKPOINT: &[u8] = &[0xCC];
// Puts a thread stopped by the breakpoint at `address` back on that instruction (now restored).
unsafe fn rewind(thread_id: u32, address: usize) {
    use windows_sys::Win32::System::Threading::{OpenThread, THREAD_GET_CONTEXT, THREAD_SET_CONTEXT};
    let thread = OpenThread(THREAD_GET_CONTEXT | THREAD_SET_CONTEXT, 0, thread_id);
    if thread.is_null() {
        return;
    }
    let mut context: CONTEXT = std::mem::zeroed();
    #[cfg(target_arch = "aarch64")]
    {
        context.ContextFlags = CONTEXT_CONTROL_ARM64;
        if GetThreadContext(thread, &mut context) != 0 {
            context.Pc = address as u64;
            SetThreadContext(thread, &context);
        }
    }
    #[cfg(target_arch = "x86_64")]
    {
        context.ContextFlags = CONTEXT_CONTROL_AMD64;
        if GetThreadContext(thread, &mut context) != 0 {
            context.Rip = address as u64;
            SetThreadContext(thread, &context);
        }
    }
    close(thread);
}
// Restores every entry point not reached yet, so a detached game never meets our breakpoint.
unsafe fn clear_entries(process: HANDLE, entries: &mut BTreeMap<usize, (PathBuf, Vec<u8>)>) {
    for (at, (_, orig)) in std::mem::take(entries) {
        write(process, at, &orig);
    }
}
