//! Controlled chroot process supervisor with allow-listed actions only.
//! No arbitrary shell commands are accepted over IPC.

use crate::config::{RuntimeConfig, DEFAULT_DESKTOP_GID, DEFAULT_DESKTOP_UID, DEFAULT_SUPPLEMENTAL_GIDS};
use crate::sys::{
    linux_chroot, linux_kill, linux_setgid, linux_setgroups, linux_setsid, linux_setuid, SIGKILL,
    SIGTERM,
};
use std::fs;
use std::os::unix::process::CommandExt;
use std::path::Path;
use std::process::{Child, Command, Stdio};
use std::thread;
use std::time::{Duration, Instant};

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum AllowedAction {
    FirstBoot,
    SysInfo,
    PacmanVersion,
    VerifyUserspace,
    CheckNetwork,
    // Stage 4 — KDE Plasma 6 & Wayland IPC Bridge
    WaylandProbe,
    InstallKde,
    StartKde,
    StartKdeKgsl,
    StopKde,
    KdeStatus,
}

impl AllowedAction {
    pub fn parse(s: &str) -> Option<Self> {
        match s.trim().to_ascii_lowercase().as_str() {
            "firstboot" | "first-boot" => Some(Self::FirstBoot),
            "sysinfo" | "sys-info" => Some(Self::SysInfo),
            "pacman-version" | "pacman" => Some(Self::PacmanVersion),
            "verify-userspace" | "verify" => Some(Self::VerifyUserspace),
            "check-network" | "net" => Some(Self::CheckNetwork),
            "wl-probe" | "wayland-probe" => Some(Self::WaylandProbe),
            "install-kde" => Some(Self::InstallKde),
            "start-kde" | "start-kde-sw" => Some(Self::StartKde),
            "start-kde-kgsl" => Some(Self::StartKdeKgsl),
            "stop-kde" => Some(Self::StopKde),
            "kde-status" => Some(Self::KdeStatus),
            _ => None,
        }
    }

    pub fn as_str(&self) -> &'static str {
        match self {
            Self::FirstBoot => "firstboot",
            Self::SysInfo => "sysinfo",
            Self::PacmanVersion => "pacman-version",
            Self::VerifyUserspace => "verify-userspace",
            Self::CheckNetwork => "check-network",
            Self::WaylandProbe => "wl-probe",
            Self::InstallKde => "install-kde",
            Self::StartKde => "start-kde",
            Self::StartKdeKgsl => "start-kde-kgsl",
            Self::StopKde => "stop-kde",
            Self::KdeStatus => "kde-status",
        }
    }

    pub fn program_and_args(&self) -> (&'static str, &'static [&'static str], bool) {
        // Tuple: (program, args, drop_to_desktop_user)
        match self {
            Self::FirstBoot => ("/usr/local/bin/zapexy-firstboot-init", &[], false),
            Self::SysInfo => ("/usr/local/bin/zapexy-sysinfo", &[], false),
            Self::PacmanVersion => ("/usr/bin/pacman", &["--version"], true),
            Self::VerifyUserspace => (
                "/usr/bin/bash",
                &[
                    "-c",
                    "echo arch=$(uname -m); echo glibc=$(/usr/bin/ldd --version | head -n1); id; ls -l /dev/kgsl-3d0 /dev/ion 2>&1",
                ],
                true,
            ),
            Self::CheckNetwork => (
                "/usr/bin/curl",
                &["-sI", "--max-time", "8", "http://mirror.archlinuxarm.org/aarch64/core/core.db"],
                true,
            ),
            Self::WaylandProbe => ("/usr/local/bin/zapexy-wayland-probe", &[], true),
            Self::InstallKde => ("/usr/local/bin/zapexy-install-kde", &[], false),
            Self::StartKde => ("/usr/local/bin/zapexy-plasma-session", &["--software"], true),
            Self::StartKdeKgsl => ("/usr/local/bin/zapexy-plasma-session", &["--kgsl"], true),
            Self::StopKde => (
                "/usr/bin/bash",
                &[
                    "-c",
                    "pkill -TERM -f 'startplasma-wayland|kwin_wayland|plasmashell|dbus-daemon' 2>/dev/null || true; sleep 0.5; pkill -KILL -f 'kwin_wayland|plasmashell' 2>/dev/null || true; echo kde_stopped=true",
                ],
                false,
            ),
            Self::KdeStatus => ("/usr/local/bin/zapexy-kde-status", &[], true),
        }
    }
}

#[derive(Debug, Clone)]
pub struct ExecOutput {
    pub action: String,
    pub exit_code: i32,
    pub stdout: String,
    pub stderr: String,
}

#[derive(Default)]
pub struct ProcessSupervisor {
    tracked_pids: Vec<i32>,
}

impl ProcessSupervisor {
    pub fn new() -> Self {
        Self {
            tracked_pids: Vec::new(),
        }
    }

    pub fn tracked_pids(&self) -> &[i32] {
        &self.tracked_pids
    }

    pub fn prune_dead(&mut self) {
        self.tracked_pids.retain(|&pid| is_pid_alive(pid));
    }

    pub fn run_allowed_action(
        &mut self,
        cfg: &RuntimeConfig,
        action: AllowedAction,
        timeout: Duration,
    ) -> Result<ExecOutput, String> {
        cfg.validate()?;
        let (prog, args, drop_privs) = action.program_and_args();
        let rootfs = cfg.rootfs_dir.clone();

        let mut cmd = Command::new(prog);
        cmd.args(args)
            .env_clear()
            .env("PATH", "/usr/local/sbin:/usr/local/bin:/usr/bin:/usr/sbin:/bin")
            .env("TERM", "xterm-256color")
            .env("LANG", "en_US.UTF-8")
            .env("ZAPEXY_TARGET", "pipa")
            .env("MESA_LOADER_DRIVER_OVERRIDE", "kgsl")
            .env("FD_KGSL_ENABLE_DMABUF", "1")
            .env("XDG_RUNTIME_DIR", "/run/user/1000")
            .env("WAYLAND_DISPLAY", "wayland-zapexy")
            .env("HOME", if drop_privs { "/home/zapexy" } else { "/root" })
            .stdout(Stdio::piped())
            .stderr(Stdio::piped())
            .stdin(Stdio::null());

        unsafe {
            cmd.pre_exec(move || {
                linux_setsid()?;
                linux_chroot(&rootfs)?;
                std::env::set_current_dir("/")?;
                linux_setgroups(DEFAULT_SUPPLEMENTAL_GIDS)?;
                if drop_privs {
                    linux_setgid(DEFAULT_DESKTOP_GID)?;
                    linux_setuid(DEFAULT_DESKTOP_UID)?;
                }
                Ok(())
            });
        }

        let mut child: Child = cmd
            .spawn()
            .map_err(|e| format!("failed to spawn '{}': {}", prog, e))?;
        let pid = child.id() as i32;
        self.tracked_pids.push(pid);

        let start = Instant::now();
        loop {
            match child.try_wait() {
                Ok(Some(_)) => break,
                Ok(None) => {
                    if start.elapsed() >= timeout {
                        let _ = linux_kill(-pid, SIGTERM);
                        thread::sleep(Duration::from_millis(200));
                        let _ = linux_kill(-pid, SIGKILL);
                        let _ = child.wait();
                        self.prune_dead();
                        return Err(format!("action '{}' timed out after {:?}", action.as_str(), timeout));
                    }
                    thread::sleep(Duration::from_millis(25));
                }
                Err(e) => {
                    self.prune_dead();
                    return Err(format!("wait failed for '{}': {}", action.as_str(), e));
                }
            }
        }

        let output = child
            .wait_with_output()
            .map_err(|e| format!("failed to collect output: {}", e))?;
        self.prune_dead();

        Ok(ExecOutput {
            action: action.as_str().to_string(),
            exit_code: output.status.code().unwrap_or(-1),
            stdout: String::from_utf8_lossy(&output.stdout).to_string(),
            stderr: String::from_utf8_lossy(&output.stderr).to_string(),
        })
    }

    /// Terminates all tracked PIDs plus any lingering processes whose `/proc/<pid>/root`
    /// points inside `cfg.rootfs_dir`.
    pub fn terminate_all_in_rootfs(&mut self, cfg: &RuntimeConfig) -> Vec<i32> {
        let mut targets = self.tracked_pids.clone();
        for pid in find_pids_in_rootfs(&cfg.rootfs_dir) {
            if !targets.contains(&pid) {
                targets.push(pid);
            }
        }
        let self_pid = std::process::id() as i32;
        targets.retain(|&p| p > 1 && p != self_pid);

        if targets.is_empty() {
            self.tracked_pids.clear();
            return Vec::new();
        }

        for &pid in &targets {
            let _ = linux_kill(pid, SIGTERM);
        }

        let deadline = Instant::now() + Duration::from_secs(2);
        while Instant::now() < deadline {
            if targets.iter().all(|&p| !is_pid_alive(p)) {
                break;
            }
            thread::sleep(Duration::from_millis(100));
        }

        for &pid in &targets {
            if is_pid_alive(pid) {
                let _ = linux_kill(pid, SIGKILL);
            }
        }

        self.tracked_pids.clear();
        targets
    }
}

pub fn is_pid_alive(pid: i32) -> bool {
    if pid <= 0 {
        return false;
    }
    linux_kill(pid, 0).is_ok()
}

pub fn find_pids_in_rootfs(rootfs: &Path) -> Vec<i32> {
    let mut result = Vec::new();
    let rootfs_canon = fs::canonicalize(rootfs).unwrap_or_else(|_| rootfs.to_path_buf());
    let Ok(proc_dir) = fs::read_dir("/proc") else {
        return result;
    };
    for entry in proc_dir.flatten() {
        let name = entry.file_name();
        let Some(name_str) = name.to_str() else {
            continue;
        };
        let Ok(pid) = name_str.parse::<i32>() else {
            continue;
        };
        let root_link = entry.path().join("root");
        if let Ok(target) = fs::read_link(&root_link) {
            if target == rootfs_canon || target == rootfs {
                result.push(pid);
            }
        }
    }
    result.sort();
    result
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn rejects_unknown_or_arbitrary_actions() {
        assert!(AllowedAction::parse("sysinfo").is_some());
        assert!(AllowedAction::parse("firstboot").is_some());
        assert!(AllowedAction::parse("pacman-version").is_some());
        assert!(AllowedAction::parse("rm -rf /").is_none());
        assert!(AllowedAction::parse("sh -c id").is_none());
    }
}
