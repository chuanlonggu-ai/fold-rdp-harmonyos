//! Open the target through the verified system VPN. The operating system owns the tunnel.
use std::io;
use std::net::TcpStream;
use std::time::Duration;

pub(crate) fn denied() -> io::Error {
    io::Error::new(io::ErrorKind::PermissionDenied,
        "请确认当前组网提供到已授权目标的路由。旧版 RustDesk 协议需要到目标设备的加密通道。")
}

pub(crate) fn dial(host: &str, port: u16, timeout: Duration) -> io::Result<TcpStream> {
    let host = crate::net::canonicalize_tcp_host(host, "VPN peer")?;
    if port == 0 || timeout.is_zero() {
        return Err(io::Error::new(io::ErrorKind::InvalidInput, "invalid VPN dial"));
    }
    #[cfg(test)]
    if FIXTURE_PORT.with(|v| v.get() == port) && (host == "127.0.0.1" || host == "localhost") {
        return TcpStream::connect_timeout(&([127, 0, 0, 1], port).into(), timeout);
    }
    #[cfg(target_env = "ohos")]
    {
        use std::ffi::{c_char, c_int, CString};
        use std::os::fd::FromRawFd;
        extern "C" {
            fn fold_system_vpn_dial(host: *const c_char, port: u16, timeout_ms: u32) -> c_int;
        }
        let host = CString::new(host.as_str()).map_err(|_| denied())?;
        let millis = timeout.as_millis().clamp(1, u32::MAX as u128) as u32;
        // The bridge transfers ownership of a route-verified, blocking TCP fd.
        let fd = unsafe { fold_system_vpn_dial(host.as_ptr(), port, millis) };
        if fd >= 0 {
            return Ok(unsafe { TcpStream::from_raw_fd(fd) });
        }
    }
    let _ = host;
    Err(denied())
}

#[cfg(test)]
thread_local! {
    static FIXTURE_PORT: std::cell::Cell<u16> = const { std::cell::Cell::new(0) };
}

#[cfg(test)]
pub(crate) fn authorize_mock_peer(port: u16) {
    FIXTURE_PORT.with(|slot| slot.set(port));
}

#[cfg(test)]
mod tests {
    #[test]
    fn address_text_cannot_authorize_a_plaintext_connection() {
        for host in ["100.100.1.2", "fd7a:115c:a1e0::1", "peer.example.ts.net", "127.0.0.1", "203.0.113.8"] {
            assert_eq!(super::dial(host, 21118, std::time::Duration::from_millis(50))
                .unwrap_err().kind(), std::io::ErrorKind::PermissionDenied);
        }
    }
}
