//! Minimal, explicit Linux / Android Bionic FFI wrappers with zero external crates.

use std::ffi::CString;
use std::io;
use std::os::unix::io::AsRawFd;
use std::os::unix::net::UnixStream;
use std::path::Path;

pub const MS_NOSUID: u64 = 2;
pub const MS_NODEV: u64 = 4;
pub const MS_NOEXEC: u64 = 8;
pub const MS_BIND: u64 = 4096;

pub const MNT_DETACH: i32 = 2;

pub const PR_SET_CHILD_SUBREAPER: i32 = 36;

pub const SIGTERM: i32 = 15;
pub const SIGKILL: i32 = 9;

const SOL_SOCKET: i32 = 1;
const SO_PEERCRED: i32 = 17;

#[repr(C)]
#[derive(Debug, Clone, Copy, Default)]
pub struct UCred {
    pub pid: i32,
    pub uid: u32,
    pub gid: u32,
}

extern "C" {
    fn mount(
        source: *const u8,
        target: *const u8,
        filesystemtype: *const u8,
        mountflags: u64,
        data: *const u8,
    ) -> i32;
    fn umount2(target: *const u8, flags: i32) -> i32;
    fn chroot(path: *const u8) -> i32;
    fn prctl(option: i32, arg2: u64, arg3: u64, arg4: u64, arg5: u64) -> i32;
    fn geteuid() -> u32;
    fn setuid(uid: u32) -> i32;
    fn setgid(gid: u32) -> i32;
    fn setgroups(size: usize, list: *const u32) -> i32;
    fn setsid() -> i32;
    fn chmod(path: *const u8, mode: u32) -> i32;
    fn chown(path: *const u8, owner: u32, group: u32) -> i32;
    fn kill(pid: i32, sig: i32) -> i32;
    fn getsockopt(
        sockfd: i32,
        level: i32,
        optname: i32,
        optval: *mut u8,
        optlen: *mut u32,
    ) -> i32;
}

fn cstring_path(path: &Path) -> io::Result<CString> {
    use std::os::unix::ffi::OsStrExt;
    CString::new(path.as_os_str().as_bytes())
        .map_err(|e| io::Error::new(io::ErrorKind::InvalidInput, e))
}

pub fn current_euid() -> u32 {
    unsafe { geteuid() }
}

pub fn enable_child_subreaper() -> io::Result<()> {
    let rc = unsafe { prctl(PR_SET_CHILD_SUBREAPER, 1, 0, 0, 0) };
    if rc == 0 {
        Ok(())
    } else {
        Err(io::Error::last_os_error())
    }
}

pub fn linux_mount(
    source: &str,
    target: &Path,
    fstype: Option<&str>,
    flags: u64,
    data: Option<&str>,
) -> io::Result<()> {
    let c_src = CString::new(source).map_err(|e| io::Error::new(io::ErrorKind::InvalidInput, e))?;
    let c_tgt = cstring_path(target)?;
    let c_fs = match fstype {
        Some(f) => Some(CString::new(f).map_err(|e| io::Error::new(io::ErrorKind::InvalidInput, e))?),
        None => None,
    };
    let c_data = match data {
        Some(d) => Some(CString::new(d).map_err(|e| io::Error::new(io::ErrorKind::InvalidInput, e))?),
        None => None,
    };

    let rc = unsafe {
        mount(
            c_src.as_ptr().cast(),
            c_tgt.as_ptr().cast(),
            c_fs.as_ref().map_or(std::ptr::null(), |s| s.as_ptr().cast()),
            flags,
            c_data.as_ref().map_or(std::ptr::null(), |s| s.as_ptr().cast()),
        )
    };
    if rc == 0 {
        Ok(())
    } else {
        Err(io::Error::last_os_error())
    }
}

pub fn linux_umount2(target: &Path, flags: i32) -> io::Result<()> {
    let c_tgt = cstring_path(target)?;
    let rc = unsafe { umount2(c_tgt.as_ptr().cast(), flags) };
    if rc == 0 {
        Ok(())
    } else {
        Err(io::Error::last_os_error())
    }
}

pub fn linux_chroot(path: &Path) -> io::Result<()> {
    let c_path = cstring_path(path)?;
    let rc = unsafe { chroot(c_path.as_ptr().cast()) };
    if rc == 0 {
        Ok(())
    } else {
        Err(io::Error::last_os_error())
    }
}

pub fn linux_setsid() -> io::Result<()> {
    let rc = unsafe { setsid() };
    if rc >= 0 {
        Ok(())
    } else {
        Err(io::Error::last_os_error())
    }
}

pub fn linux_setgroups(gids: &[u32]) -> io::Result<()> {
    let rc = unsafe { setgroups(gids.len(), gids.as_ptr()) };
    if rc == 0 {
        Ok(())
    } else {
        Err(io::Error::last_os_error())
    }
}

pub fn linux_setgid(gid: u32) -> io::Result<()> {
    let rc = unsafe { setgid(gid) };
    if rc == 0 {
        Ok(())
    } else {
        Err(io::Error::last_os_error())
    }
}

pub fn linux_setuid(uid: u32) -> io::Result<()> {
    let rc = unsafe { setuid(uid) };
    if rc == 0 {
        Ok(())
    } else {
        Err(io::Error::last_os_error())
    }
}

pub fn linux_chmod(path: &Path, mode: u32) -> io::Result<()> {
    let c_path = cstring_path(path)?;
    let rc = unsafe { chmod(c_path.as_ptr().cast(), mode) };
    if rc == 0 {
        Ok(())
    } else {
        Err(io::Error::last_os_error())
    }
}

pub fn linux_chown(path: &Path, uid: u32, gid: u32) -> io::Result<()> {
    let c_path = cstring_path(path)?;
    let rc = unsafe { chown(c_path.as_ptr().cast(), uid, gid) };
    if rc == 0 {
        Ok(())
    } else {
        Err(io::Error::last_os_error())
    }
}

pub fn linux_kill(pid: i32, sig: i32) -> io::Result<()> {
    let rc = unsafe { kill(pid, sig) };
    if rc == 0 {
        Ok(())
    } else {
        Err(io::Error::last_os_error())
    }
}

pub fn peer_credentials(stream: &UnixStream) -> io::Result<UCred> {
    let mut cred = UCred::default();
    let mut len = std::mem::size_of::<UCred>() as u32;
    let rc = unsafe {
        getsockopt(
            stream.as_raw_fd(),
            SOL_SOCKET,
            SO_PEERCRED,
            (&mut cred as *mut UCred).cast(),
            &mut len,
        )
    };
    if rc == 0 {
        Ok(cred)
    } else {
        Err(io::Error::last_os_error())
    }
}
