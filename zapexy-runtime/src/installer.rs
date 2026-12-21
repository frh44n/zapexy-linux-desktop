//! Hardware probe and SHA-256-verified rootfs installer for Stage 2.

use crate::config::{validate_safe_abs_path, RuntimeConfig, DMA_HEAP_DIR, DRI_CARD_NODE, DRI_RENDER_NODE, ION_NODE, KGSL_NODE};
use crate::sha256::sha256_file_hex;
use std::fs;
use std::path::Path;
use std::process::Command;

#[derive(Debug, Clone)]
pub struct HardwareProbeReport {
    pub kernel_release: String,
    pub arch: String,
    pub selinux: String,
    pub kgsl_exists: bool,
    pub kgsl_model: String,
    pub kgsl_max_clk: String,
    pub ion_exists: bool,
    pub dma_heap_exists: bool,
    pub dri_card0_driver: String,
    pub dri_render_driver: String,
}

fn read_trim(path: &str) -> String {
    fs::read_to_string(path)
        .map(|s| s.trim().to_string())
        .unwrap_or_default()
}

fn read_driver_basename(sysfs_link: &str) -> String {
    match fs::read_link(sysfs_link) {
        Ok(p) => p
            .file_name()
            .and_then(|n| n.to_str())
            .unwrap_or("unknown")
            .to_string(),
        Err(_) => "absent".to_string(),
    }
}

pub fn run_hardware_probe() -> HardwareProbeReport {
    let kernel_release = read_trim("/proc/sys/kernel/osrelease");
    let arch = std::env::consts::ARCH.to_string();
    let selinux = match read_trim("/sys/fs/selinux/enforce").as_str() {
        "1" => "Enforcing".to_string(),
        "0" => "Permissive".to_string(),
        _ => "Unknown/Restricted".to_string(),
    };

    HardwareProbeReport {
        kernel_release,
        arch,
        selinux,
        kgsl_exists: Path::new(KGSL_NODE).exists(),
        kgsl_model: read_trim("/sys/class/kgsl/kgsl-3d0/gpu_model"),
        kgsl_max_clk: read_trim("/sys/class/kgsl/kgsl-3d0/max_gpuclk"),
        ion_exists: Path::new(ION_NODE).exists(),
        dma_heap_exists: Path::new(DMA_HEAP_DIR).exists(),
        dri_card0_driver: if Path::new(DRI_CARD_NODE).exists() {
            read_driver_basename("/sys/class/drm/card0/device/driver")
        } else {
            "absent".to_string()
        },
        dri_render_driver: if Path::new(DRI_RENDER_NODE).exists() {
            read_driver_basename("/sys/class/drm/renderD128/device/driver")
        } else {
            "absent".to_string()
        },
    }
}

/// Verifies SHA-256 of `archive_path` against `expected_sha256` and extracts it into
/// `cfg.rootfs_dir` preserving numeric ownership, symlinks, and permissions.
pub fn install_rootfs_verified(
    cfg: &RuntimeConfig,
    archive_path: &Path,
    expected_sha256: &str,
) -> Result<String, String> {
    cfg.validate()?;
    validate_safe_abs_path("archive_path", archive_path)?;

    if !archive_path.is_file() {
        return Err(format!("archive not found: '{}'", archive_path.display()));
    }

    let expected = expected_sha256.trim().to_ascii_lowercase();
    if expected.len() != 64 || !expected.bytes().all(|b| b.is_ascii_hexdigit()) {
        return Err("expected_sha256 must be a 64-character hex string".to_string());
    }

    let actual = sha256_file_hex(archive_path)
        .map_err(|e| format!("failed to hash '{}': {}", archive_path.display(), e))?;
    if actual != expected {
        return Err(format!(
            "SHA-256 mismatch! expected={} actual={}",
            expected, actual
        ));
    }

    fs::create_dir_all(&cfg.rootfs_dir)
        .map_err(|e| format!("failed to create rootfs_dir: {}", e))?;

    // Check if an existing rootfs is already populated
    if cfg.rootfs_dir.join("usr/bin/bash").exists() {
        return Err(format!(
            "rootfs already populated at '{}'; refusing to overwrite (remove or stop first)",
            cfg.rootfs_dir.display()
        ));
    }

    // Prefer system tar with zstd; fall back to piped `zstd -dc | tar -xpf -`
    let tar_status = Command::new("tar")
        .args([
            "-I",
            "zstd",
            "-xpf",
            &archive_path.to_string_lossy(),
            "--numeric-owner",
            "-C",
            &cfg.rootfs_dir.to_string_lossy(),
        ])
        .status();

    match tar_status {
        Ok(st) if st.success() => Ok(actual),
        _ => {
            // Fallback using explicit zstd + tar pipeline (handles toybox tar on Android)
            let cmd = format!(
                "zstd -dc -- '{}' | tar -xpf - -C '{}'",
                archive_path.to_string_lossy().replace('\'', "'\\''"),
                cfg.rootfs_dir.to_string_lossy().replace('\'', "'\\''")
            );
            let st = Command::new("/system/bin/sh")
                .args(["-c", &cmd])
                .status()
                .map_err(|e| format!("fallback extract failed: {}", e))?;
            if st.success() {
                Ok(actual)
            } else {
                Err(format!(
                    "rootfs extraction failed (exit={:?}); ensure zstd and GNU/bsdtar are available",
                    st.code()
                ))
            }
        }
    }
}

/// Verifies SHA-256 of an overlay tarball (e.g. Stage 4 KDE configs/launchers) and extracts it
/// on top of an existing rootfs without wiping user data.
pub fn apply_overlay_verified(
    cfg: &RuntimeConfig,
    archive_path: &Path,
    expected_sha256: &str,
) -> Result<String, String> {
    cfg.validate()?;
    validate_safe_abs_path("archive_path", archive_path)?;
    if !archive_path.is_file() {
        return Err(format!("overlay archive not found: '{}'", archive_path.display()));
    }
    if !cfg.rootfs_dir.join("usr/bin/bash").exists() {
        return Err(format!(
            "rootfs not installed at '{}'; install Stage 1 base rootfs first",
            cfg.rootfs_dir.display()
        ));
    }

    let expected = expected_sha256.trim().to_ascii_lowercase();
    if expected.len() != 64 || !expected.bytes().all(|b| b.is_ascii_hexdigit()) {
        return Err("expected_sha256 must be a 64-character hex string".to_string());
    }

    let actual = sha256_file_hex(archive_path)
        .map_err(|e| format!("failed to hash '{}': {}", archive_path.display(), e))?;
    if actual != expected {
        return Err(format!("SHA-256 mismatch! expected={} actual={}", expected, actual));
    }

    let arch_str = archive_path.to_string_lossy().to_string();
    let rootfs_str = cfg.rootfs_dir.to_string_lossy().to_string();
    let is_plain_tar = arch_str.ends_with(".tar");
    let is_gzip = arch_str.ends_with(".tar.gz") || arch_str.ends_with(".tgz");

    if is_plain_tar {
        let tar_gnu = Command::new("tar")
            .args(["-xpf", &arch_str, "--numeric-owner", "-C", &rootfs_str])
            .status();
        if matches!(tar_gnu, Ok(st) if st.success()) {
            return Ok(actual);
        }
        let tar_toy = Command::new("tar")
            .args(["-xf", &arch_str, "-C", &rootfs_str])
            .status()
            .map_err(|e| format!("tar overlay extract failed: {}", e))?;
        return if tar_toy.success() {
            Ok(actual)
        } else {
            Err(format!("tar overlay extraction failed (exit={:?})", tar_toy.code()))
        };
    }

    if is_gzip {
        // Android built-in toybox tar supports `-xzf` and `-C` without needing Termux or zstd.
        let tar_gz = Command::new("tar")
            .args(["-xzpf", &arch_str, "--numeric-owner", "-C", &rootfs_str])
            .status();
        if matches!(tar_gz, Ok(st) if st.success()) {
            return Ok(actual);
        }
        let toybox_gz = Command::new("tar")
            .args(["-xzf", &arch_str, "-C", &rootfs_str])
            .status();
        if matches!(toybox_gz, Ok(st) if st.success()) {
            return Ok(actual);
        }
        let cmd = format!(
            "gzip -dc -- '{}' | tar -xf - -C '{}'",
            arch_str.replace('\'', "'\\''"),
            rootfs_str.replace('\'', "'\\''")
        );
        let st = Command::new("/system/bin/sh")
            .args(["-c", &cmd])
            .status()
            .map_err(|e| format!("gzip overlay extract failed: {}", e))?;
        return if st.success() {
            Ok(actual)
        } else {
            Err(format!("gzip overlay extraction failed (exit={:?})", st.code()))
        };
    }

    let tar_status = Command::new("tar")
        .args([
            "-I",
            "zstd",
            "-xpf",
            &arch_str,
            "--numeric-owner",
            "-C",
            &rootfs_str,
        ])
        .status();

    match tar_status {
        Ok(st) if st.success() => Ok(actual),
        _ => {
            let cmd = format!(
                "zstd -dc -- '{}' | tar -xpf - -C '{}'",
                arch_str.replace('\'', "'\\''"),
                rootfs_str.replace('\'', "'\\''")
            );
            let st = Command::new("/system/bin/sh")
                .args(["-c", &cmd])
                .status()
                .map_err(|e| format!("fallback overlay extract failed: {}", e))?;
            if st.success() {
                Ok(actual)
            } else {
                Err(format!(
                    "overlay extraction failed (exit={:?}); ensure zstd and tar are available",
                    st.code()
                ))
            }
        }
    }
}
