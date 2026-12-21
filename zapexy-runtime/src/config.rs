use std::path::{Component, Path, PathBuf};

/// Default Android runtime paths (strictly isolated under /data/local/zapexy).
pub const DEFAULT_BASE_DIR: &str = "/data/local/zapexy";
pub const DEFAULT_ROOTFS_SUBDIR: &str = "rootfs";
pub const DEFAULT_RUN_SUBDIR: &str = "run";
pub const DEFAULT_IPC_SUBDIR: &str = "ipc";
pub const DEFAULT_SOCKET_NAME: &str = "rootd.sock";

/// Verified Stage 0 Xiaomi Pad 6 (pipa) device nodes.
pub const KGSL_NODE: &str = "/dev/kgsl-3d0";
pub const ION_NODE: &str = "/dev/ion";
pub const DMA_HEAP_DIR: &str = "/dev/dma_heap";
pub const DRI_RENDER_NODE: &str = "/dev/dri/renderD128";
pub const DRI_CARD_NODE: &str = "/dev/dri/card0";

/// Default desktop user inside the Arch Linux ARM64 chroot.
pub const DEFAULT_DESKTOP_UID: u32 = 1000;
pub const DEFAULT_DESKTOP_GID: u32 = 1000;

/// Android supplemental GIDs required for networking (CONFIG_ANDROID_PARANOID_NETWORK)
/// and graphics/input/audio device access.
pub const AID_GRAPHICS: u32 = 1003;
pub const AID_INPUT: u32 = 1004;
pub const AID_AUDIO: u32 = 1005;
pub const AID_INET: u32 = 3003;
pub const AID_NET_RAW: u32 = 3004;

pub const DEFAULT_SUPPLEMENTAL_GIDS: &[u32] = &[
    AID_GRAPHICS,
    AID_INPUT,
    AID_AUDIO,
    AID_INET,
    AID_NET_RAW,
];

#[derive(Debug, Clone)]
pub struct RuntimeConfig {
    pub base_dir: PathBuf,
    pub rootfs_dir: PathBuf,
    pub run_dir: PathBuf,
    pub ipc_dir: PathBuf,
    /// True when ipc_dir is an external Android app directory (must NOT be chowned to uid=1000).
    pub external_ipc_dir: bool,
    pub socket_path: PathBuf,
    /// Android app UID explicitly permitted to connect via SO_PEERCRED (in addition to uid=0).
    pub allowed_uid: Option<u32>,
    /// Optional Android app PID to watch; daemon cleanly stops and unmounts if it exits.
    pub watch_pid: Option<i32>,
}

impl Default for RuntimeConfig {
    fn default() -> Self {
        Self::from_base_dir(PathBuf::from(DEFAULT_BASE_DIR))
    }
}

impl RuntimeConfig {
    pub fn from_base_dir(base_dir: PathBuf) -> Self {
        let rootfs_dir = base_dir.join(DEFAULT_ROOTFS_SUBDIR);
        let run_dir = base_dir.join(DEFAULT_RUN_SUBDIR);
        let ipc_dir = base_dir.join(DEFAULT_IPC_SUBDIR);
        let socket_path = run_dir.join(DEFAULT_SOCKET_NAME);
        Self {
            base_dir,
            rootfs_dir,
            run_dir,
            ipc_dir,
            external_ipc_dir: false,
            socket_path,
            allowed_uid: None,
            watch_pid: None,
        }
    }

    pub fn set_external_ipc_dir(&mut self, dir: PathBuf) {
        self.ipc_dir = dir;
        self.external_ipc_dir = true;
    }

    /// Rejects relative paths, parent-directory traversals (`..`), and dangerous root targets.
    pub fn validate(&self) -> Result<(), String> {
        for (label, path) in [
            ("base_dir", &self.base_dir),
            ("rootfs_dir", &self.rootfs_dir),
            ("run_dir", &self.run_dir),
            ("ipc_dir", &self.ipc_dir),
            ("socket_path", &self.socket_path),
        ] {
            validate_safe_abs_path(label, path)?;
        }
        if self.rootfs_dir == Path::new("/") || self.rootfs_dir == Path::new("/data") {
            return Err(format!(
                "refusing unsafe rootfs_dir '{}'",
                self.rootfs_dir.display()
            ));
        }
        Ok(())
    }
}

pub fn validate_safe_abs_path(label: &str, path: &Path) -> Result<(), String> {
    if !path.is_absolute() {
        return Err(format!("{} must be an absolute path: '{}'", label, path.display()));
    }
    for comp in path.components() {
        if matches!(comp, Component::ParentDir) {
            return Err(format!(
                "{} must not contain '..' traversal: '{}'",
                label,
                path.display()
            ));
        }
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn default_config_is_valid() {
        let cfg = RuntimeConfig::default();
        assert!(cfg.validate().is_ok());
        assert_eq!(cfg.rootfs_dir, PathBuf::from("/data/local/zapexy/rootfs"));
        assert_eq!(cfg.socket_path, PathBuf::from("/data/local/zapexy/run/rootd.sock"));
    }

    #[test]
    fn rejects_traversal_and_relative_paths() {
        let mut cfg = RuntimeConfig::default();
        cfg.rootfs_dir = PathBuf::from("/data/local/zapexy/../escape");
        assert!(cfg.validate().is_err());

        cfg.rootfs_dir = PathBuf::from("relative/rootfs");
        assert!(cfg.validate().is_err());
    }
}
