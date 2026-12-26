//! The Fire listeners: the core server and the redirector (plain TCP; see README for SSL).

pub mod conn;
pub mod dispatch;

use std::net::SocketAddr;
use std::sync::Arc;

use tokio::net::TcpListener;

use crate::state::Server;
use crate::log::{log_error, log_info};
pub use conn::{Conn, Role};

/// Connects a listener queues before accepting them. Windows caps SOMAXCONN at 200 (what C#'s
/// `Listen(-1)` gets): a burst past it is refused, and Windows retries a refused connect only after
/// 500 ms. SOMAXCONN_HINT(n), a backlog of -n, asks for n (Windows clamps it to 200..65535).
#[cfg(windows)]
const BACKLOG: i32 = -4096;
/// Linux cuts it to net.core.somaxconn (setup.sh raises that from 4096).
#[cfg(not(windows))]
const BACKLOG: i32 = 16384;

pub fn bind(addr: SocketAddr) -> std::io::Result<TcpListener> {
    use socket2::{Domain, Socket, Type};
    let s = Socket::new(Domain::for_address(addr), Type::STREAM, None)?;
    // As TcpListener::bind does (C# leaves ReuseAddress off on Windows, which is the default).
    #[cfg(not(windows))]
    s.set_reuse_address(true)?;
    s.bind(&addr.into())?;
    s.listen(BACKLOG)?;
    s.set_nonblocking(true)?;
    TcpListener::from_std(s.into())
}

pub async fn listen(srv: Arc<Server>, addr: SocketAddr, role: Role, name: &str) -> std::io::Result<()> {
    let listener = match bind(addr) {
        Ok(l) => l,
        Err(e) => {
            log_error!("ProtoFireServer", "Failed to start insecure ProtoFireServer({name}) on port {}: {e}", addr.port());
            return Err(e);
        }
    };
    log_info!("ProtoFireServer", "ProtoFireServer({name}) started on {addr}.");
    loop {
        let (stream, _) = match listener.accept().await {
            Ok(x) => x,
            // A failed accept (out of handles, a reset before accept) ends that one only.
            Err(_) => {
                tokio::time::sleep(std::time::Duration::from_millis(10)).await;
                continue;
            }
        };
        tokio::spawn(conn::serve(srv.clone(), stream, role));
    }
}
