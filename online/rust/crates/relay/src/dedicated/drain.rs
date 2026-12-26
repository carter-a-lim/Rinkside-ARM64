//! Linux: what arrived since the last tick, read by the tick itself. The kernel stamps each datagram as it
//! arrives (SO_TIMESTAMPNS), so nothing has to wake for it: a thread of its own woke 64 times a second for a 1v1,
//! more of the relay's CPU than all its work, for packets that are only used on the next tick.

use std::cell::RefCell;
use std::io;
use std::mem::{size_of, zeroed};
use std::net::{Ipv4Addr, SocketAddr, UdpSocket};
use std::os::fd::AsRawFd;
use std::ptr::null_mut;

const BATCH: usize = 16;
const SIZE: usize = 65536;
const CONTROL: usize = 64;

/// BATCH buffers of the largest datagram. Only the pages datagrams touched are ever in memory.
struct Buffers {
    data: Vec<u8>,
    control: Vec<u64>,
}

thread_local! {
    /// One set for all the matches a thread ticks.
    static BUFFERS: RefCell<Buffers> = RefCell::new(Buffers { data: vec![0; BATCH * SIZE], control: vec![0; BATCH * CONTROL / 8] });
}

/// False when the kernel does not stamp what arrives (the receive thread is used then).
pub fn stamp(sock: &UdpSocket) -> bool {
    let on: libc::c_int = 1;
    // SAFETY: a valid descriptor and a c_int option value.
    unsafe { libc::setsockopt(sock.as_raw_fd(), libc::SOL_SOCKET, libc::SO_TIMESTAMPNS, (&on as *const libc::c_int).cast(), size_of::<libc::c_int>() as u32) == 0 }
}

/// Calls `f` with each waiting datagram, in arrival order, and how many ms ago it arrived. Reads at most `max`.
pub fn read(sock: &UdpSocket, max: usize, f: impl FnMut(SocketAddr, &[u8], f64)) {
    BUFFERS.with_borrow_mut(|b| b.read(sock, max, f))
}

impl Buffers {
    fn read(&mut self, sock: &UdpSocket, max: usize, mut f: impl FnMut(SocketAddr, &[u8], f64)) {
        let mut got = 0;
        while got < max {
            // SAFETY: every pointer is into these buffers or these arrays, which outlive the call; the kernel
            // writes at most the lengths given, and only the first `n` messages are read back.
            let n = unsafe {
                let mut names: [libc::sockaddr_in; BATCH] = zeroed();
                let mut iov: [libc::iovec; BATCH] = zeroed();
                let mut msgs: [libc::mmsghdr; BATCH] = zeroed();
                for i in 0..BATCH {
                    iov[i] = libc::iovec { iov_base: self.data.as_mut_ptr().add(i * SIZE).cast(), iov_len: SIZE };
                    let h = &mut msgs[i].msg_hdr;
                    h.msg_name = (&mut names[i] as *mut libc::sockaddr_in).cast();
                    h.msg_namelen = size_of::<libc::sockaddr_in>() as u32;
                    h.msg_iov = &mut iov[i];
                    h.msg_iovlen = 1;
                    h.msg_control = self.control.as_mut_ptr().cast::<u8>().add(i * CONTROL).cast();
                    h.msg_controllen = CONTROL as _;
                }
                let n = libc::recvmmsg(sock.as_raw_fd(), msgs.as_mut_ptr(), BATCH as u32, libc::MSG_DONTWAIT as _, null_mut());
                if n < 0 {
                    if io::Error::last_os_error().kind() == io::ErrorKind::Interrupted {
                        continue;
                    }
                    return;
                }
                let mut now: libc::timespec = zeroed();
                libc::clock_gettime(libc::CLOCK_REALTIME, &mut now);
                for i in 0..n as usize {
                    let h = &msgs[i].msg_hdr;
                    let mut age = 0.0;
                    let c = libc::CMSG_FIRSTHDR(h);
                    if !c.is_null() && (*c).cmsg_level == libc::SOL_SOCKET && (*c).cmsg_type == libc::SCM_TIMESTAMPNS {
                        let at: libc::timespec = std::ptr::read_unaligned(libc::CMSG_DATA(c).cast());
                        age = (now.tv_sec - at.tv_sec) as f64 * 1000.0 + (now.tv_nsec - at.tv_nsec) as f64 / 1e6;
                    }
                    let from = SocketAddr::from((Ipv4Addr::from(u32::from_be(names[i].sin_addr.s_addr)), u16::from_be(names[i].sin_port)));
                    // The system's clock may have been set in between.
                    f(from, &self.data[i * SIZE..i * SIZE + msgs[i].msg_len as usize], age.clamp(0.0, 1000.0));
                }
                n as usize
            };
            got += n;
            if n < BATCH {
                return;
            }
        }
    }
}
