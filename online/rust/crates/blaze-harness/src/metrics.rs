//! Process and machine measurements (Windows and Linux): the server's CPU time, working set and private
//! bytes every 100 ms, the machine's CPU use by other processes over the same samples, and the
//! machine description a baseline records (no host or user names, no paths).

use std::path::Path;
use std::process::{Command, Stdio};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Mutex};
use std::thread::JoinHandle;
use std::time::{Duration, Instant};

use serde_json::{json, Value as Json};

#[derive(Clone, Copy, Debug, Default)]
pub struct Sample {
    pub at: Duration,
    /// Server CPU time so far (kernel + user).
    pub cpu: Duration,
    pub working_set: u64,
    pub private: u64,
    /// Since the previous sample, in % of all logical CPUs.
    pub server_pct: f64,
    pub others_pct: f64,
}

#[cfg(windows)]
mod win {
    use windows_sys::Win32::Foundation::{FILETIME, HANDLE};
    use windows_sys::Win32::System::ProcessStatus::{GetProcessMemoryInfo, PROCESS_MEMORY_COUNTERS, PROCESS_MEMORY_COUNTERS_EX};
    use windows_sys::Win32::System::Threading::{GetCurrentProcess, GetProcessTimes, GetSystemTimes};

    fn ft(f: FILETIME) -> u64 {
        (f.dwHighDateTime as u64) << 32 | f.dwLowDateTime as u64
    }

    /// Kernel + user time of a process in 100 ns units.
    pub fn cpu(h: HANDLE) -> u64 {
        let z = FILETIME { dwLowDateTime: 0, dwHighDateTime: 0 };
        let (mut a, mut b, mut k, mut u) = (z, z, z, z);
        unsafe { GetProcessTimes(h, &mut a, &mut b, &mut k, &mut u) };
        ft(k) + ft(u)
    }

    pub fn own_cpu() -> u64 {
        cpu(unsafe { GetCurrentProcess() })
    }

    pub fn memory(h: HANDLE) -> (u64, u64) {
        let mut m: PROCESS_MEMORY_COUNTERS_EX = unsafe { std::mem::zeroed() };
        m.cb = std::mem::size_of::<PROCESS_MEMORY_COUNTERS_EX>() as u32;
        unsafe { GetProcessMemoryInfo(h, &mut m as *mut _ as *mut PROCESS_MEMORY_COUNTERS, m.cb) };
        (m.WorkingSetSize as u64, m.PrivateUsage as u64)
    }

    /// (busy, total) machine time in 100 ns units, summed over CPUs.
    pub fn system() -> (u64, u64) {
        let z = FILETIME { dwLowDateTime: 0, dwHighDateTime: 0 };
        let (mut idle, mut kernel, mut user) = (z, z, z);
        unsafe { GetSystemTimes(&mut idle, &mut kernel, &mut user) };
        let total = ft(kernel) + ft(user);
        (total - ft(idle), total)
    }
}

/// The same from /proc; a "handle" is a process id, private bytes are RssAnon.
#[cfg(target_os = "linux")]
mod os {
    use std::fs::read_to_string;

    /// Clock ticks (USER_HZ, 100 a second everywhere) in 100 ns units.
    const TICK: u64 = 100_000;

    fn stat_cpu(path: &str) -> u64 {
        let s = read_to_string(path).unwrap_or_default();
        // The name, field 2, may hold spaces: fields 14 and 15 counted from its closing bracket.
        let f: Vec<&str> = s.rsplit(')').next().unwrap_or("").split_whitespace().collect();
        let n = |i: usize| f.get(i).and_then(|v| v.parse::<u64>().ok()).unwrap_or(0);
        (n(11) + n(12)) * TICK
    }

    pub fn cpu(pid: usize) -> u64 {
        stat_cpu(&format!("/proc/{pid}/stat"))
    }

    pub fn own_cpu() -> u64 {
        stat_cpu("/proc/self/stat")
    }

    pub fn memory(pid: usize) -> (u64, u64) {
        let s = read_to_string(format!("/proc/{pid}/status")).unwrap_or_default();
        let kb = |k: &str| s.lines().find_map(|l| l.strip_prefix(k)?.split_whitespace().next()?.parse::<u64>().ok()).unwrap_or(0);
        (kb("VmRSS:") << 10, kb("RssAnon:") << 10)
    }

    pub fn system() -> (u64, u64) {
        let s = read_to_string("/proc/stat").unwrap_or_default();
        let v: Vec<u64> = s.lines().next().unwrap_or("").split_whitespace().skip(1).take(8).filter_map(|x| x.parse().ok()).collect();
        let total: u64 = v.iter().sum();
        (total - v.get(3).unwrap_or(&0) - v.get(4).unwrap_or(&0), total)
    }
}
#[cfg(windows)]
use win as os;

pub struct Sampler {
    stop: Arc<AtomicBool>,
    samples: Arc<Mutex<Vec<Sample>>>,
    thread: Option<JoinHandle<()>>,
}

impl Sampler {
    /// Samples the process behind `handle` (a raw process handle that outlives the sampler; on Linux its id).
    pub fn start(handle: usize, period: Duration) -> Sampler {
        let stop = Arc::new(AtomicBool::new(false));
        let samples = Arc::new(Mutex::new(Vec::new()));
        let (st, sm) = (stop.clone(), samples.clone());
        let thread = std::thread::spawn(move || {
            #[cfg(windows)]
            let h = handle as windows_sys::Win32::Foundation::HANDLE;
            #[cfg(not(windows))]
            let h = handle;
            let cpus = std::thread::available_parallelism().map(|n| n.get()).unwrap_or(1) as f64;
            let t0 = Instant::now();
            let (mut last_t, mut last_cpu, mut last_own, mut last_sys) = (t0, os::cpu(h), os::own_cpu(), os::system());
            while !st.load(Ordering::Relaxed) {
                std::thread::sleep(period);
                let now = Instant::now();
                let (cpu, own, sys) = (os::cpu(h), os::own_cpu(), os::system());
                let (ws, private) = os::memory(h);
                let wall = (now - last_t).as_nanos() as f64 / 100.0 * cpus;
                let pct = |d: u64| if wall > 0.0 { 100.0 * d as f64 / wall } else { 0.0 };
                let busy = if sys.1 > last_sys.1 { 100.0 * (sys.0 - last_sys.0) as f64 / (sys.1 - last_sys.1) as f64 } else { 0.0 };
                let server = pct(cpu - last_cpu);
                let harness = pct(own - last_own);
                sm.lock().unwrap().push(Sample {
                    at: now - t0,
                    cpu: Duration::from_nanos(cpu * 100),
                    working_set: ws,
                    private,
                    server_pct: server,
                    others_pct: (busy - server - harness).max(0.0),
                });
                (last_t, last_cpu, last_own, last_sys) = (now, cpu, own, sys);
            }
        });
        Sampler { stop, samples, thread: Some(thread) }
    }

    pub fn samples(&self) -> Vec<Sample> {
        self.samples.lock().unwrap().clone()
    }

    pub fn stop(mut self) -> Vec<Sample> {
        self.stop.store(true, Ordering::Relaxed);
        if let Some(t) = self.thread.take() {
            let _ = t.join();
        }
        self.samples()
    }
}

/// Summary of the samples within [from, to).
pub fn window(samples: &[Sample], from: Duration, to: Duration) -> Json {
    let s: Vec<&Sample> = samples.iter().filter(|s| s.at >= from && s.at < to).collect();
    if s.is_empty() {
        return json!(null);
    }
    let avg = |f: fn(&Sample) -> f64| s.iter().map(|x| f(x)).sum::<f64>() / s.len() as f64;
    let mb = |b: u64| (b as f64 / 1048576.0 * 10.0).round() / 10.0;
    json!({
        "seconds": ((to - from).as_secs_f64() * 10.0).round() / 10.0,
        "server_cpu_ms": (s.last().unwrap().cpu.saturating_sub(s.first().unwrap().cpu)).as_millis() as u64,
        "server_cpu_pct_avg": round1(avg(|x| x.server_pct)),
        "working_set_mb_peak": mb(s.iter().map(|x| x.working_set).max().unwrap()),
        "working_set_mb_end": mb(s.last().unwrap().working_set),
        "private_mb_peak": mb(s.iter().map(|x| x.private).max().unwrap()),
        "private_mb_end": mb(s.last().unwrap().private),
        "others_cpu_pct_avg": round1(avg(|x| x.others_pct)),
        "others_cpu_pct_max": round1(s.iter().map(|x| x.others_pct).fold(0.0, f64::max)),
        "samples": s.len(),
    })
}

pub fn round1(v: f64) -> f64 {
    (v * 10.0).round() / 10.0
}

/// Runs a short command; its trimmed stdout, or "" (killed after `timeout`).
pub fn run(cmd: &str, args: &[&str], dir: Option<&Path>, timeout: Duration) -> String {
    let mut c = Command::new(cmd);
    c.args(args).stdin(Stdio::null()).stdout(Stdio::piped()).stderr(Stdio::null());
    if let Some(d) = dir {
        c.current_dir(d);
    }
    let Ok(mut child) = c.spawn() else { return String::new() };
    let deadline = Instant::now() + timeout;
    loop {
        match child.try_wait() {
            Ok(Some(_)) => break,
            Ok(None) if Instant::now() < deadline => std::thread::sleep(Duration::from_millis(20)),
            _ => {
                let _ = child.kill();
                let _ = child.wait();
                return String::new();
            }
        }
    }
    let mut out = String::new();
    if let Some(mut so) = child.stdout.take() {
        use std::io::Read;
        let _ = so.read_to_string(&mut out);
    }
    out.trim().to_string()
}

#[cfg(windows)]
fn reg(path: &str, value: &str) -> String {
    use windows_sys::Win32::System::Registry::{RegGetValueW, HKEY_LOCAL_MACHINE, RRF_RT_REG_SZ};
    let w = |s: &str| s.encode_utf16().chain(Some(0)).collect::<Vec<u16>>();
    let (p, v) = (w(path), w(value));
    let mut buf = [0u16; 256];
    let mut len = (buf.len() * 2) as u32;
    let r = unsafe { RegGetValueW(HKEY_LOCAL_MACHINE, p.as_ptr(), v.as_ptr(), RRF_RT_REG_SZ, std::ptr::null_mut(), buf.as_mut_ptr() as *mut _, &mut len) };
    if r != 0 {
        return String::new();
    }
    String::from_utf16_lossy(&buf[..(len as usize / 2).saturating_sub(1)]).trim().to_string()
}

#[cfg(windows)]
fn physical_cores() -> usize {
    use windows_sys::Win32::System::SystemInformation::{GetLogicalProcessorInformation, RelationProcessorCore, SYSTEM_LOGICAL_PROCESSOR_INFORMATION};
    let mut len = 0u32;
    unsafe { GetLogicalProcessorInformation(std::ptr::null_mut(), &mut len) };
    let n = len as usize / std::mem::size_of::<SYSTEM_LOGICAL_PROCESSOR_INFORMATION>();
    let mut v: Vec<SYSTEM_LOGICAL_PROCESSOR_INFORMATION> = vec![unsafe { std::mem::zeroed() }; n];
    if unsafe { GetLogicalProcessorInformation(v.as_mut_ptr(), &mut len) } == 0 {
        return 0;
    }
    v.iter().filter(|i| i.Relationship == RelationProcessorCore).count()
}

#[cfg(windows)]
fn ram_gb() -> f64 {
    use windows_sys::Win32::System::SystemInformation::{GlobalMemoryStatusEx, MEMORYSTATUSEX};
    let mut m: MEMORYSTATUSEX = unsafe { std::mem::zeroed() };
    m.dwLength = std::mem::size_of::<MEMORYSTATUSEX>() as u32;
    unsafe { GlobalMemoryStatusEx(&mut m) };
    round1(m.ullTotalPhys as f64 / (1u64 << 30) as f64)
}

#[cfg(target_os = "linux")]
pub fn machine(repo: &Path, _blaze_dir: &Path) -> Json {
    let first = |file: &str, key: &str| std::fs::read_to_string(file).unwrap_or_default().lines().find(|l| l.starts_with(key))
        .and_then(|l| l.split_once(':')).map(|(_, v)| v.trim().to_string()).unwrap_or_default();
    let t = Duration::from_secs(20);
    json!({
        "cpu": first("/proc/cpuinfo", "model name"),
        "logical_cpus": std::thread::available_parallelism().map(|n| n.get()).unwrap_or(0),
        "ram": first("/proc/meminfo", "MemTotal"),
        "os": std::fs::read_to_string("/proc/sys/kernel/osrelease").unwrap_or_default().trim(),
        "rustc": run("rustc", &["--version"], None, t),
        "git_commit": run("git", &["rev-parse", "HEAD"], Some(repo), t),
    })
}

/// What a baseline was measured on. No host name, user name or home path.
#[cfg(windows)]
pub fn machine(repo: &Path, blaze_dir: &Path) -> Json {
    let nt = "SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion";
    let build: u32 = reg(nt, "CurrentBuild").parse().unwrap_or(0);
    let t = Duration::from_secs(20);
    let runtimes = run("dotnet", &["--list-runtimes"], Some(blaze_dir), t);
    let net8 = runtimes.lines().filter(|l| l.starts_with("Microsoft.NETCore.App 8."))
        .filter_map(|l| l.split_whitespace().nth(1)).last().unwrap_or("").to_string();
    let commit = run("git", &["rev-parse", "HEAD"], Some(repo), t);
    let dirty = !run("git", &["status", "--porcelain", "--untracked-files=no"], Some(repo), t).is_empty();
    json!({
        "cpu": reg("HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", "ProcessorNameString"),
        "physical_cores": physical_cores(),
        "logical_cpus": std::thread::available_parallelism().map(|n| n.get()).unwrap_or(0),
        "ram_gb": ram_gb(),
        // ProductName says "Windows 10" on Windows 11 too; builds from 22000 are Windows 11.
        "os": format!("{} {} (build {build}{})", reg(nt, "ProductName"), reg(nt, "DisplayVersion"), if build >= 22000 { ", Windows 11" } else { "" }),
        "dotnet_runtime": format!("Microsoft.NETCore.App {net8}"),
        "dotnet_sdk": run("dotnet", &["--version"], Some(blaze_dir), t),
        "rustc": run("rustc", &["--version"], None, t),
        "git_commit": commit,
        "git_dirty": dirty,
    })
}
