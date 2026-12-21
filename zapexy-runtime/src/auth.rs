//! Peer authorization (SO_PEERCRED) and scoped KernelSU SELinux policy notes.

use crate::sys::{peer_credentials, UCred};
use std::io;
use std::os::unix::net::UnixStream;

/// Authorizes an incoming IPC client using kernel-enforced SO_PEERCRED credentials.
/// Only uid=0 (root/KernelSU) or the explicitly configured ZAPEXY app UID may connect.
pub fn authorize_peer(stream: &UnixStream, allowed_uid: Option<u32>) -> io::Result<UCred> {
    let cred = peer_credentials(stream)?;
    if cred.uid == 0 {
        return Ok(cred);
    }
    if let Some(expected) = allowed_uid {
        if cred.uid == expected {
            return Ok(cred);
        }
    }
    Err(io::Error::new(
        io::ErrorKind::PermissionDenied,
        format!(
            "unauthorized IPC peer uid={} pid={} (allowed_uid={:?})",
            cred.uid, cred.pid, allowed_uid
        ),
    ))
}

/// Minimal scoped KernelSU SELinux policy statements needed when SELinux is Enforcing.
/// ZAPEXY never runs `setenforce 0`.
pub fn recommended_ksu_sepolicy_rules() -> &'static [&'static str] {
    &[
        "allow untrusted_app gpu_device chr_file { open read write ioctl getattr map }",
        "allow untrusted_app ion_device chr_file { open read write ioctl getattr }",
        "allow ksu untrusted_app unix_stream_socket { read write getattr connectto }",
        "allow untrusted_app ksu unix_stream_socket { read write getattr connectto }",
    ]
}
