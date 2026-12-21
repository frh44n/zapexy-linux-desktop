//! Unix domain socket IPC server loop for zapexy-rootd.

use crate::auth::authorize_peer;
use crate::config::RuntimeConfig;
use crate::installer::{install_rootfs_verified, run_hardware_probe};
use crate::mounts::{active_zapexy_mounts, mount_all, unmount_all};
use crate::process::{is_pid_alive, AllowedAction, ProcessSupervisor};
use crate::protocol::{
    err_response, extract_json_string, format_exec_json, format_mount_report_json,
    format_probe_json, format_unmount_report_json, json_escape, json_string_array, ok_response,
};
use crate::sys::{current_euid, enable_child_subreaper, linux_chmod, linux_chown};
use std::fs;
use std::io::{BufRead, BufReader, Write};
use std::os::unix::net::{UnixListener, UnixStream};
use std::path::Path;
use std::time::{Duration, Instant};

pub fn run_daemon(cfg: &RuntimeConfig) -> Result<(), String> {
    cfg.validate()?;
    let _ = enable_child_subreaper();

    fs::create_dir_all(&cfg.run_dir)
        .map_err(|e| format!("mkdir '{}': {}", cfg.run_dir.display(), e))?;
    if cfg.socket_path.exists() {
        let _ = fs::remove_file(&cfg.socket_path);
    }

    let listener = UnixListener::bind(&cfg.socket_path)
        .map_err(|e| format!("bind '{}': {}", cfg.socket_path.display(), e))?;
    listener
        .set_nonblocking(true)
        .map_err(|e| format!("set_nonblocking failed: {}", e))?;

    if let Some(uid) = cfg.allowed_uid {
        let _ = linux_chown(&cfg.socket_path, uid, uid);
    }
    let _ = linux_chmod(&cfg.socket_path, 0o600);

    let start_time = Instant::now();
    let mut supervisor = ProcessSupervisor::new();
    let mut shutdown_requested = false;

    eprintln!(
        "[zapexy-rootd] listening on {} (euid={}, allowed_uid={:?}, watch_pid={:?})",
        cfg.socket_path.display(),
        current_euid(),
        cfg.allowed_uid,
        cfg.watch_pid
    );

    while !shutdown_requested {
        if let Some(wpid) = cfg.watch_pid {
            if !is_pid_alive(wpid) {
                eprintln!("[zapexy-rootd] watched Android PID {} exited; tearing down cleanly", wpid);
                break;
            }
        }

        match listener.accept() {
            Ok((stream, _addr)) => {
                if let Err(e) = handle_client(cfg, &mut supervisor, stream, start_time, &mut shutdown_requested) {
                    eprintln!("[zapexy-rootd] client error: {}", e);
                }
            }
            Err(e) if e.kind() == std::io::ErrorKind::WouldBlock => {
                supervisor.prune_dead();
                std::thread::sleep(Duration::from_millis(50));
            }
            Err(e) => {
                eprintln!("[zapexy-rootd] accept error: {}", e);
                std::thread::sleep(Duration::from_millis(100));
            }
        }
    }

    // Always clean up supervised chroot processes and mounts on daemon exit
    let killed = supervisor.terminate_all_in_rootfs(cfg);
    let umount_res = unmount_all(cfg);
    let _ = fs::remove_file(&cfg.socket_path);
    eprintln!(
        "[zapexy-rootd] stopped (terminated={:?}, unmount={:?})",
        killed,
        umount_res.map(|r| r.unmounted.len())
    );
    Ok(())
}

fn handle_client(
    cfg: &RuntimeConfig,
    supervisor: &mut ProcessSupervisor,
    stream: UnixStream,
    start_time: Instant,
    shutdown_requested: &mut bool,
) -> Result<(), String> {
    let peer = authorize_peer(&stream, cfg.allowed_uid)
        .map_err(|e| format!("auth rejected: {}", e))?;
    let _ = stream.set_read_timeout(Some(Duration::from_secs(5)));
    let _ = stream.set_write_timeout(Some(Duration::from_secs(5)));

    let mut write_stream = stream.try_clone().map_err(|e| e.to_string())?;
    let mut reader = BufReader::new(stream);
    let mut line = String::new();
    let n = reader.read_line(&mut line).map_err(|e| e.to_string())?;
    if n == 0 {
        return Ok(());
    }

    let response = dispatch_command(cfg, supervisor, &line, peer.uid, start_time, shutdown_requested);
    writeln!(write_stream, "{}", response).map_err(|e| e.to_string())?;
    let _ = write_stream.flush();
    Ok(())
}

fn dispatch_command(
    cfg: &RuntimeConfig,
    supervisor: &mut ProcessSupervisor,
    line: &str,
    peer_uid: u32,
    start_time: Instant,
    shutdown_requested: &mut bool,
) -> String {
    let Some(cmd) = extract_json_string(line, "cmd") else {
        return err_response("missing 'cmd' field");
    };

    match cmd.as_str() {
        "ping" => ok_response(&format!(
            "\"version\":\"{}\",\"pid\":{},\"euid\":{},\"peerUid\":{},\"uptimeSec\":{}",
            env!("CARGO_PKG_VERSION"),
            std::process::id(),
            current_euid(),
            peer_uid,
            start_time.elapsed().as_secs()
        )),
        "status" => {
            supervisor.prune_dead();
            let mounts = active_zapexy_mounts(cfg);
            let pids: Vec<String> = supervisor.tracked_pids().iter().map(|p| p.to_string()).collect();
            let rootfs_present = cfg.rootfs_dir.join("usr/bin/bash").exists();
            ok_response(&format!(
                "\"rootfsDir\":\"{}\",\"rootfsPresent\":{},\"activeMounts\":{},\"trackedPids\":{}",
                json_escape(&cfg.rootfs_dir.to_string_lossy()),
                rootfs_present,
                json_string_array(&mounts),
                json_string_array(&pids)
            ))
        }
        "probe" => {
            let report = run_hardware_probe();
            ok_response(&format_probe_json(&report))
        }
        "install" => {
            let Some(archive) = extract_json_string(line, "archive") else {
                return err_response("missing 'archive' field");
            };
            let Some(sha256) = extract_json_string(line, "sha256") else {
                return err_response("missing 'sha256' field");
            };
            match install_rootfs_verified(cfg, Path::new(&archive), &sha256) {
                Ok(verified) => ok_response(&format!("\"sha256\":\"{}\"", verified)),
                Err(e) => err_response(&e),
            }
        }
        "mount" => match mount_all(cfg) {
            Ok(rep) => ok_response(&format_mount_report_json(&rep)),
            Err(e) => err_response(&e),
        },
        "exec" => {
            let Some(action_str) = extract_json_string(line, "action") else {
                return err_response("missing 'action' field");
            };
            let Some(action) = AllowedAction::parse(&action_str) else {
                return err_response(&format!(
                    "disallowed action '{}'; use one of: firstboot, sysinfo, pacman-version, verify-userspace, check-network",
                    action_str
                ));
            };
            match supervisor.run_allowed_action(cfg, action, Duration::from_secs(60)) {
                Ok(out) => ok_response(&format_exec_json(&out)),
                Err(e) => err_response(&e),
            }
        }
        "stop" => {
            let killed = supervisor.terminate_all_in_rootfs(cfg);
            match unmount_all(cfg) {
                Ok(rep) => {
                    let killed_strs: Vec<String> = killed.iter().map(|p| p.to_string()).collect();
                    ok_response(&format!(
                        "\"terminatedPids\":{},{}",
                        json_string_array(&killed_strs),
                        format_unmount_report_json(&rep)
                    ))
                }
                Err(e) => err_response(&e),
            }
        }
        "shutdown" => {
            *shutdown_requested = true;
            ok_response("\"shuttingDown\":true")
        }
        other => err_response(&format!("unknown command '{}'", other)),
    }
}
