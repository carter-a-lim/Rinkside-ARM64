//! One thread that takes the observers' and players' TCP connections for every match of a host (a thread for each
//! match otherwise sleeps in accept from its start to its end).

use super::stream::ObserverStream;
use std::collections::HashMap;
use std::net::TcpListener;
use std::os::fd::{AsRawFd, FromRawFd, OwnedFd};
use std::sync::{Mutex, OnceLock, Weak};

struct Acceptor {
    epoll: OwnedFd,
    /// By port. Dropping a listener takes it out of the epoll set and frees its port.
    listeners: Mutex<HashMap<u16, (TcpListener, Weak<ObserverStream>)>>,
}

fn acceptor() -> Option<&'static Acceptor> {
    static A: OnceLock<Option<Acceptor>> = OnceLock::new();
    static THREAD: std::sync::Once = std::sync::Once::new();
    let a = A.get_or_init(|| {
        // SAFETY: a new descriptor, owned here.
        let fd = unsafe { libc::epoll_create1(libc::EPOLL_CLOEXEC) };
        (fd >= 0).then(|| Acceptor { epoll: unsafe { OwnedFd::from_raw_fd(fd) }, listeners: Mutex::default() })
    }).as_ref()?;
    THREAD.call_once(|| {
        crate::log::tagged(0, "ObserverAccept", move || a.run());
    });
    Some(a)
}

/// False when it cannot (the match then runs a thread of its own; `listener` stays with the caller's clone).
pub fn add(port: u16, listener: &TcpListener, stream: Weak<ObserverStream>) -> bool {
    let (Some(a), Ok(l)) = (acceptor(), listener.try_clone()) else { return false };
    if l.set_nonblocking(true).is_err() {
        return false;
    }
    let mut m = a.listeners.lock().unwrap();
    let mut ev = libc::epoll_event { events: libc::EPOLLIN as u32, u64: port as u64 };
    // SAFETY: both descriptors are open, and `ev` lives through the call.
    if unsafe { libc::epoll_ctl(a.epoll.as_raw_fd(), libc::EPOLL_CTL_ADD, l.as_raw_fd(), &mut ev) } != 0 {
        let _ = l.set_nonblocking(false);
        return false;
    }
    m.insert(port, (l, stream));
    true
}

pub fn remove(port: u16) {
    if let Some(a) = acceptor() {
        a.listeners.lock().unwrap().remove(&port);
    }
}

impl Acceptor {
    fn run(&self) {
        let mut events = [libc::epoll_event { events: 0, u64: 0 }; 64];
        loop {
            // SAFETY: the array holds the 64 events asked for.
            let n = unsafe { libc::epoll_wait(self.epoll.as_raw_fd(), events.as_mut_ptr(), 64, -1) };
            for e in events.iter().take(n.max(0) as usize) {
                let port = e.u64 as u16;
                let (got, stream) = match self.listeners.lock().unwrap().get(&port) {
                    Some((l, s)) => (l.accept(), s.upgrade()),
                    None => continue,
                };
                match (got, stream) {
                    (Ok((tcp, peer)), Some(s)) => {
                        crate::log::tagged(port, "Observer", move || s.serve(tcp, peer.ip().to_canonical()));
                    }
                    // Out of descriptors: the connection waits, and so do we.
                    (Err(e), _) if e.kind() != std::io::ErrorKind::WouldBlock => std::thread::sleep(std::time::Duration::from_millis(20)),
                    _ => {}
                }
            }
        }
    }
}
