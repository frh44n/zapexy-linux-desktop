//! Scoped, idempotent, reverse-unmounting chroot mount manager.
//!
//! Security boundary:
//!   - Fresh tmpfs on `<rootfs>/dev` instead of bind-mounting the entire Android `/dev`.
//!   - Only explicitly allow-listed device nodes are bind-mounted into `<rootfs>/dev`.
//!   - `/dev/kgsl-3d0` and `/dev/ion` are exposed (verified on Xiaomi Pad 6 / pipa).
//!   - `/dev/dri/*` (msm_drm display-only SDE controller) and `/data/data` are NOT exposed.

use crate::config::{RuntimeConfig, ION_NODE, KGSL_NODE};
use crate::sys::{linux_chmod, linux_chown, linux_mount, linux_umount2, MNT_DETACH, MS_BIND, MS_NODEV, MS_NOEXEC, MS_NOSUID};
use std::collections::HashSet;
use std::fs::{self, OpenOptions};
use std::io;
use std::os::unix::fs::symlink;
use std::path::{Path, PathBuf};
use std::thread;
use std::time::Duration;

#[derive(Debug, Clone)]
pub struct MountEntry {
    pub source: String,
    pub target_rel: String,
    pub fstype: Option<String>,
    pub flags: u64,
    pub data: Option<String>,
    pub required: bool,
    pub is_file_bind: bool,
}

#[derive(Debug, Clone)]
pub struct MountReport {
    pub mounted: Vec<String>,
    pub already_mounted: Vec<String>,
    pub skipped_optional: Vec<String>,
}

#[derive(Debug, Clone)]
pub struct UnmountReport {
    pub unmounted: Vec<String>,
    pub detached: Vec<String>,
    pub already_unmounted: Vec<String>,
    pub errors: Vec<String>,
}

const STANDARD_DEV_NODES: &[&str] = &[
    "/dev/null",
    "/dev/zero",
    "/dev/full",
    "/dev/random",
    "/dev/urandom",
    "/dev/tty",
    "/dev/ptmx",
];

pub fn build_mount_plan(cfg: &RuntimeConfig) -> Vec<MountEntry> {
    let mut plan = vec![
        MountEntry {
            source: "proc".to_string(),
            target_rel: "proc".to_string(),
            fstype: Some("proc".to_string()),
            flags: MS_NOSUID | MS_NODEV | MS_NOEXEC,
            data: None,
            required: true,
            is_file_bind: false,
        },
        MountEntry {
            source: "sysfs".to_string(),
            target_rel: "sys".to_string(),
            fstype: Some("sysfs".to_string()),
            flags: MS_NOSUID | MS_NODEV | MS_NOEXEC,
            data: None,
            required: true,
            is_file_bind: false,
        },
        // Minimal isolated /dev tmpfs (prevents leaking Android block/partition/modem nodes)
        MountEntry {
            source: "tmpfs".to_string(),
            target_rel: "dev".to_string(),
            fstype: Some("tmpfs".to_string()),
            flags: MS_NOSUID,
            data: Some("mode=0755,size=16M".to_string()),
            required: true,
            is_file_bind: false,
        },
        MountEntry {
            source: "devpts".to_string(),
            target_rel: "dev/pts".to_string(),
            fstype: Some("devpts".to_string()),
            flags: MS_NOSUID | MS_NOEXEC,
            data: Some("gid=5,mode=0620,ptmxmode=0666".to_string()),
            required: true,
            is_file_bind: false,
        },
        MountEntry {
            source: "tmpfs".to_string(),
            target_rel: "dev/shm".to_string(),
            fstype: Some("tmpfs".to_string()),
            flags: MS_NOSUID | MS_NODEV,
            data: Some("mode=1777,size=512M".to_string()),
            required: true,
            is_file_bind: false,
        },
    ];

    for node in STANDARD_DEV_NODES {
        plan.push(MountEntry {
            source: (*node).to_string(),
            target_rel: node.trim_start_matches('/').to_string(),
            fstype: None,
            flags: MS_BIND,
            data: None,
            required: true,
            is_file_bind: true,
        });
    }

    // Verified Stage 0 Xiaomi Pad 6 hardware nodes
    plan.push(MountEntry {
        source: KGSL_NODE.to_string(),
        target_rel: "dev/kgsl-3d0".to_string(),
        fstype: None,
        flags: MS_BIND,
        data: None,
        required: false,
        is_file_bind: true,
    });
    plan.push(MountEntry {
        source: ION_NODE.to_string(),
        target_rel: "dev/ion".to_string(),
        fstype: None,
        flags: MS_BIND,
        data: None,
        required: false,
        is_file_bind: true,
    });

    // Dedicated IPC directory for ZapexyCompositor Wayland socket (no Android data exposure)
    plan.push(MountEntry {
        source: cfg.ipc_dir.to_string_lossy().to_string(),
        target_rel: "run/user/1000".to_string(),
        fstype: None,
        flags: MS_BIND,
        data: None,
        required: true,
        is_file_bind: false,
    });

    plan
}

pub fn read_active_mounts() -> io::Result<HashSet<String>> {
    let contents = fs::read_to_string("/proc/mounts")?;
    let mut set = HashSet::new();
    for line in contents.lines() {
        let mut parts = line.split_whitespace();
        let _dev = parts.next();
        if let Some(mountpoint) = parts.next() {
            set.insert(unescape_mount_path(mountpoint));
        }
    }
    Ok(set)
}

fn unescape_mount_path(s: &str) -> String {
    s.replace("\\040", " ")
        .replace("\\011", "\t")
        .replace("\\012", "\n")
        .replace("\\134", "\\")
}

pub fn mount_all(cfg: &RuntimeConfig) -> Result<MountReport, String> {
    cfg.validate()?;
    if !cfg.rootfs_dir.is_dir() {
        return Err(format!(
            "rootfs directory does not exist: '{}'",
            cfg.rootfs_dir.display()
        ));
    }

    // Ensure host-side IPC directory exists.
    // Only chown/chmod when using rootd's private `<base_dir>/ipc`; never alter ownership
    // of an external Android app `filesDir/zapexy_ipc` directory.
    fs::create_dir_all(&cfg.ipc_dir)
        .map_err(|e| format!("failed to create ipc_dir '{}': {}", cfg.ipc_dir.display(), e))?;
    if !cfg.external_ipc_dir {
        let _ = linux_chown(&cfg.ipc_dir, 1000, 1000);
        let _ = linux_chmod(&cfg.ipc_dir, 0o700);
    }

    let active = read_active_mounts().map_err(|e| format!("failed to read /proc/mounts: {}", e))?;
    let plan = build_mount_plan(cfg);
    let mut report = MountReport {
        mounted: Vec::new(),
        already_mounted: Vec::new(),
        skipped_optional: Vec::new(),
    };

    for entry in &plan {
        let target = cfg.rootfs_dir.join(&entry.target_rel);
        let target_str = target.to_string_lossy().to_string();

        if active.contains(&target_str) {
            report.already_mounted.push(target_str);
            continue;
        }

        if entry.is_file_bind {
            let src_path = Path::new(&entry.source);
            if !src_path.exists() {
                if entry.required {
                    return Err(format!("required device node missing: {}", entry.source));
                }
                report.skipped_optional.push(entry.source.clone());
                continue;
            }
            if let Some(parent) = target.parent() {
                fs::create_dir_all(parent)
                    .map_err(|e| format!("mkdir '{}': {}", parent.display(), e))?;
            }
            if !target.exists() {
                OpenOptions::new()
                    .create(true)
                    .write(true)
                    .open(&target)
                    .map_err(|e| format!("touch bind target '{}': {}", target.display(), e))?;
            }
        } else {
            fs::create_dir_all(&target)
                .map_err(|e| format!("mkdir '{}': {}", target.display(), e))?;
        }

        linux_mount(
            &entry.source,
            &target,
            entry.fstype.as_deref(),
            entry.flags,
            entry.data.as_deref(),
        )
        .map_err(|e| {
            format!(
                "mount '{}' -> '{}' failed: {}",
                entry.source,
                target.display(),
                e
            )
        })?;
        report.mounted.push(target_str);
    }

    ensure_dev_symlinks(&cfg.rootfs_dir);
    Ok(report)
}

fn ensure_dev_symlinks(rootfs: &Path) {
    let dev = rootfs.join("dev");
    for (link_name, target) in [
        ("fd", "/proc/self/fd"),
        ("stdin", "/proc/self/fd/0"),
        ("stdout", "/proc/self/fd/1"),
        ("stderr", "/proc/self/fd/2"),
    ] {
        let p = dev.join(link_name);
        if !p.exists() && fs::symlink_metadata(&p).is_err() {
            let _ = symlink(target, p);
        }
    }
}

/// Unmounts all ZAPEXY chroot mounts strictly in reverse order.
pub fn unmount_all(cfg: &RuntimeConfig) -> Result<UnmountReport, String> {
    cfg.validate()?;
    let active = read_active_mounts().map_err(|e| format!("failed to read /proc/mounts: {}", e))?;
    let mut plan = build_mount_plan(cfg);
    plan.reverse();

    let mut report = UnmountReport {
        unmounted: Vec::new(),
        detached: Vec::new(),
        already_unmounted: Vec::new(),
        errors: Vec::new(),
    };

    for entry in &plan {
        let target: PathBuf = cfg.rootfs_dir.join(&entry.target_rel);
        let target_str = target.to_string_lossy().to_string();

        if !active.contains(&target_str) {
            report.already_unmounted.push(target_str);
            continue;
        }

        let mut ok = false;
        for attempt in 0..3 {
            match linux_umount2(&target, 0) {
                Ok(()) => {
                    report.unmounted.push(target_str.clone());
                    ok = true;
                    break;
                }
                Err(_) if attempt < 2 => {
                    thread::sleep(Duration::from_millis(120));
                }
                Err(_) => break,
            }
        }

        if !ok {
            match linux_umount2(&target, MNT_DETACH) {
                Ok(()) => report.detached.push(target_str),
                Err(e) => report
                    .errors
                    .push(format!("umount '{}' failed: {}", target.display(), e)),
            }
        }
    }

    Ok(report)
}

pub fn active_zapexy_mounts(cfg: &RuntimeConfig) -> Vec<String> {
    let prefix = cfg.rootfs_dir.to_string_lossy().to_string();
    match read_active_mounts() {
        Ok(set) => {
            let mut out: Vec<String> = set
                .into_iter()
                .filter(|m| m.starts_with(&prefix))
                .collect();
            out.sort();
            out
        }
        Err(_) => Vec::new(),
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn mount_plan_is_strictly_scoped() {
        let cfg = RuntimeConfig::default();
        let plan = build_mount_plan(&cfg);
        let targets: Vec<&str> = plan.iter().map(|e| e.target_rel.as_str()).collect();
        assert!(targets.contains(&"proc"));
        assert!(targets.contains(&"sys"));
        assert!(targets.contains(&"dev"));
        assert!(targets.contains(&"dev/pts"));
        assert!(targets.contains(&"dev/shm"));
        assert!(targets.contains(&"dev/kgsl-3d0"));
        assert!(targets.contains(&"dev/ion"));
        assert!(targets.contains(&"run/user/1000"));
        // Verify we do NOT leak /sdcard, /data/data, or display-only /dev/dri
        assert!(!targets.iter().any(|t| t.contains("sdcard")));
        assert!(!targets.iter().any(|t| t.contains("dri/")));
        assert!(!plan.iter().any(|e| e.source == "/dev" && e.target_rel == "dev"));
    }

    #[test]
    fn mount_order_has_dev_before_child_nodes() {
        let cfg = RuntimeConfig::default();
        let plan = build_mount_plan(&cfg);
        let dev_idx = plan.iter().position(|e| e.target_rel == "dev").unwrap();
        let pts_idx = plan.iter().position(|e| e.target_rel == "dev/pts").unwrap();
        let kgsl_idx = plan.iter().position(|e| e.target_rel == "dev/kgsl-3d0").unwrap();
        assert!(dev_idx < pts_idx);
        assert!(dev_idx < kgsl_idx);
    }
}
