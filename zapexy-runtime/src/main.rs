mod auth;
mod config;
mod installer;
mod mounts;
mod process;
mod protocol;
mod server;
mod sha256;
mod sys;

use crate::auth::recommended_ksu_sepolicy_rules;
use crate::config::RuntimeConfig;
use crate::installer::{apply_overlay_verified, install_rootfs_verified, run_hardware_probe};
use crate::mounts::{active_zapexy_mounts, mount_all, unmount_all};
use crate::process::{AllowedAction, ProcessSupervisor};
use crate::protocol::{
    format_exec_json, format_mount_report_json, format_probe_json, format_unmount_report_json,
    ok_response,
};
use crate::server::run_daemon;
use std::env;
use std::io::{BufRead, BufReader, Write};
use std::os::unix::net::UnixStream;
use std::path::PathBuf;
use std::time::Duration;

fn print_usage() {
    eprintln!(
        "zapexy-rootd {} — ZAPEXY Privileged Chroot & Process Supervisor\n\n\
         USAGE:\n\
           zapexy-rootd probe\n\
           zapexy-rootd status [--base-dir DIR]\n\
           zapexy-rootd sepolicy\n\
           zapexy-rootd install --archive PATH --sha256 HEX [--base-dir DIR]\n\
           zapexy-rootd apply-overlay --archive PATH --sha256 HEX [--base-dir DIR]\n\
           zapexy-rootd mount [--base-dir DIR] [--ipc-dir DIR]\n\
           zapexy-rootd exec --action ACTION [--base-dir DIR] [--ipc-dir DIR]\n\
           zapexy-rootd smoke-test [--base-dir DIR]\n\
           zapexy-rootd stop [--base-dir DIR]\n\
           zapexy-rootd serve [--base-dir DIR] [--ipc-dir DIR] [--allow-uid UID] [--watch-pid PID]\n\
           zapexy-rootd ping-daemon [--socket PATH]\n\n\
         ALLOWED ACTIONS:\n\
           firstboot | sysinfo | pacman-version | verify-userspace | check-network |\n\
           wl-probe | install-kde | start-kde | start-kde-kgsl | stop-kde | kde-status",
        env!("CARGO_PKG_VERSION")
    );
}

fn flag_value(args: &[String], name: &str) -> Option<String> {
    let mut i = 0;
    while i + 1 < args.len() {
        if args[i] == name {
            return Some(args[i + 1].clone());
        }
        i += 1;
    }
    None
}

fn build_config(args: &[String]) -> Result<RuntimeConfig, String> {
    let mut cfg = match flag_value(args, "--base-dir") {
        Some(dir) => RuntimeConfig::from_base_dir(PathBuf::from(dir)),
        None => RuntimeConfig::default(),
    };
    if let Some(ipc) = flag_value(args, "--ipc-dir") {
        cfg.set_external_ipc_dir(PathBuf::from(ipc));
    }
    if let Some(sock) = flag_value(args, "--socket") {
        cfg.socket_path = PathBuf::from(sock);
    }
    if let Some(uid_str) = flag_value(args, "--allow-uid") {
        cfg.allowed_uid = Some(
            uid_str
                .parse::<u32>()
                .map_err(|e| format!("invalid --allow-uid '{}': {}", uid_str, e))?,
        );
    }
    if let Some(pid_str) = flag_value(args, "--watch-pid") {
        cfg.watch_pid = Some(
            pid_str
                .parse::<i32>()
                .map_err(|e| format!("invalid --watch-pid '{}': {}", pid_str, e))?,
        );
    }
    cfg.validate()?;
    Ok(cfg)
}

fn run(args: &[String]) -> Result<(), String> {
    if args.len() < 2 {
        print_usage();
        return Err("missing subcommand".to_string());
    }

    let sub = args[1].as_str();
    let rest = &args[2..];

    match sub {
        "-h" | "--help" | "help" => {
            print_usage();
            Ok(())
        }
        "probe" => {
            let p = run_hardware_probe();
            println!("{}", ok_response(&format_probe_json(&p)));
            Ok(())
        }
        "sepolicy" => {
            for rule in recommended_ksu_sepolicy_rules() {
                println!("{}", rule);
            }
            Ok(())
        }
        "status" => {
            let cfg = build_config(rest)?;
            let mounts = active_zapexy_mounts(&cfg);
            let rootfs_ok = cfg.rootfs_dir.join("usr/bin/bash").exists();
            let kde_ok = cfg.rootfs_dir.join("usr/bin/kwin_wayland").exists();
            let overlay_ok = cfg.rootfs_dir.join("usr/local/bin/zapexy-plasma-session").exists();
            println!(
                "rootfs_dir={} rootfs_present={} overlay_present={} kde_present={} active_mounts={}",
                cfg.rootfs_dir.display(),
                rootfs_ok,
                overlay_ok,
                kde_ok,
                mounts.len()
            );
            for m in mounts {
                println!("  mounted: {}", m);
            }
            Ok(())
        }
        "install" => {
            let cfg = build_config(rest)?;
            let archive = flag_value(rest, "--archive").ok_or("--archive is required")?;
            let sha = flag_value(rest, "--sha256").ok_or("--sha256 is required")?;
            let hash = install_rootfs_verified(&cfg, std::path::Path::new(&archive), &sha)?;
            println!("{}", ok_response(&format!("\"sha256\":\"{}\"", hash)));
            Ok(())
        }
        "apply-overlay" => {
            let cfg = build_config(rest)?;
            let archive = flag_value(rest, "--archive").ok_or("--archive is required")?;
            let sha = flag_value(rest, "--sha256").ok_or("--sha256 is required")?;
            let hash = apply_overlay_verified(&cfg, std::path::Path::new(&archive), &sha)?;
            println!("{}", ok_response(&format!("\"overlay_sha256\":\"{}\"", hash)));
            Ok(())
        }
        "mount" => {
            let cfg = build_config(rest)?;
            let r = mount_all(&cfg)?;
            println!("{}", ok_response(&format_mount_report_json(&r)));
            Ok(())
        }
        "exec" => {
            let cfg = build_config(rest)?;
            let action_name = flag_value(rest, "--action").ok_or("--action is required")?;
            let action = AllowedAction::parse(&action_name)
                .ok_or_else(|| format!("disallowed action '{}'", action_name))?;
            let mut sup = ProcessSupervisor::new();
            let timeout = match action {
                AllowedAction::InstallKde => Duration::from_secs(1800),
                AllowedAction::StartKde | AllowedAction::StartKdeKgsl => Duration::from_secs(86400),
                _ => Duration::from_secs(60),
            };
            let out = sup.run_allowed_action(&cfg, action, timeout)?;
            println!("{}", ok_response(&format_exec_json(&out)));
            Ok(())
        }
        "smoke-test" => {
            let cfg = build_config(rest)?;
            let mut sup = ProcessSupervisor::new();
            mount_all(&cfg)?;
            let mut step_err: Option<String> = None;
            for action in [
                AllowedAction::FirstBoot,
                AllowedAction::SysInfo,
                AllowedAction::VerifyUserspace,
                AllowedAction::PacmanVersion,
            ] {
                println!("==> Running {}", action.as_str());
                match sup.run_allowed_action(&cfg, action, Duration::from_secs(60)) {
                    Ok(out) => {
                        println!("--- exit={} ---\n{}", out.exit_code, out.stdout.trim_end());
                        if !out.stderr.trim().is_empty() {
                            eprintln!("[stderr] {}", out.stderr.trim_end());
                        }
                        if out.exit_code != 0 {
                            step_err = Some(format!(
                                "action '{}' exited with {}",
                                action.as_str(),
                                out.exit_code
                            ));
                            break;
                        }
                    }
                    Err(e) => {
                        step_err = Some(e);
                        break;
                    }
                }
            }
            let _ = sup.terminate_all_in_rootfs(&cfg);
            let umount = unmount_all(&cfg)?;
            println!("==> Unmounted {} mountpoint(s)", umount.unmounted.len());
            if let Some(e) = step_err {
                Err(e)
            } else {
                println!("==> Stage 2 smoke-test PASSED!");
                Ok(())
            }
        }
        "stop" => {
            let cfg = build_config(rest)?;
            let mut sup = ProcessSupervisor::new();
            let killed = sup.terminate_all_in_rootfs(&cfg);
            let r = unmount_all(&cfg)?;
            println!(
                "terminated={:?} {}",
                killed,
                ok_response(&format_unmount_report_json(&r))
            );
            Ok(())
        }
        "serve" => {
            let cfg = build_config(rest)?;
            run_daemon(&cfg)
        }
        "ping-daemon" => {
            let cfg = build_config(rest)?;
            let mut stream = UnixStream::connect(&cfg.socket_path)
                .map_err(|e| format!("connect '{}': {}", cfg.socket_path.display(), e))?;
            writeln!(stream, "{{\"cmd\":\"ping\"}}").map_err(|e| e.to_string())?;
            stream.flush().map_err(|e| e.to_string())?;
            let mut reader = BufReader::new(stream);
            let mut resp = String::new();
            reader.read_line(&mut resp).map_err(|e| e.to_string())?;
            print!("{}", resp);
            Ok(())
        }
        _ => {
            print_usage();
            Err(format!("unknown subcommand '{}'", sub))
        }
    }
}

fn main() {
    let args: Vec<String> = env::args().collect();
    if let Err(e) = run(&args) {
        eprintln!("ERROR: {}", e);
        std::process::exit(1);
    }
}
