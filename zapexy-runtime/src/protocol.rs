//! Line-delimited JSON IPC protocol helpers (zero external dependencies).

use crate::installer::HardwareProbeReport;
use crate::mounts::{MountReport, UnmountReport};
use crate::process::ExecOutput;

pub fn json_escape(s: &str) -> String {
    let mut out = String::with_capacity(s.len() + 8);
    for ch in s.chars() {
        match ch {
            '"' => out.push_str("\\\""),
            '\\' => out.push_str("\\\\"),
            '\n' => out.push_str("\\n"),
            '\r' => out.push_str("\\r"),
            '\t' => out.push_str("\\t"),
            c if (c as u32) < 0x20 => {
                use std::fmt::Write;
                let _ = write!(&mut out, "\\u{:04x}", c as u32);
            }
            c => out.push(c),
        }
    }
    out
}

pub fn json_string_array(items: &[String]) -> String {
    let mut out = String::from("[");
    for (i, item) in items.iter().enumerate() {
        if i > 0 {
            out.push(',');
        }
        out.push('"');
        out.push_str(&json_escape(item));
        out.push('"');
    }
    out.push(']');
    out
}

/// Extracts a simple top-level string field `"key":"value"` from a flat JSON object.
pub fn extract_json_string(json: &str, key: &str) -> Option<String> {
    let needle = format!("\"{}\"", key);
    let idx = json.find(&needle)?;
    let rest = &json[idx + needle.len()..];
    let colon = rest.find(':')?;
    let val = rest[colon + 1..].trim_start();
    if !val.starts_with('"') {
        return None;
    }
    let mut out = String::new();
    let mut chars = val[1..].chars();
    while let Some(c) = chars.next() {
        match c {
            '"' => return Some(out),
            '\\' => match chars.next()? {
                '"' => out.push('"'),
                '\\' => out.push('\\'),
                'n' => out.push('\n'),
                'r' => out.push('\r'),
                't' => out.push('\t'),
                other => out.push(other),
            },
            other => out.push(other),
        }
    }
    None
}

pub fn ok_response(payload_fields: &str) -> String {
    if payload_fields.is_empty() {
        "{\"ok\":true}".to_string()
    } else {
        format!("{{\"ok\":true,{}}}", payload_fields)
    }
}

pub fn err_response(message: &str) -> String {
    format!("{{\"ok\":false,\"error\":\"{}\"}}", json_escape(message))
}

pub fn format_probe_json(p: &HardwareProbeReport) -> String {
    format!(
        "\"kernel\":\"{}\",\"arch\":\"{}\",\"selinux\":\"{}\",\"kgsl\":{},\"kgslModel\":\"{}\",\"kgslMaxClk\":\"{}\",\"ion\":{},\"dmaHeap\":{},\"driCard0Driver\":\"{}\",\"driRenderDriver\":\"{}\"",
        json_escape(&p.kernel_release),
        json_escape(&p.arch),
        json_escape(&p.selinux),
        p.kgsl_exists,
        json_escape(&p.kgsl_model),
        json_escape(&p.kgsl_max_clk),
        p.ion_exists,
        p.dma_heap_exists,
        json_escape(&p.dri_card0_driver),
        json_escape(&p.dri_render_driver)
    )
}

pub fn format_mount_report_json(r: &MountReport) -> String {
    format!(
        "\"mounted\":{},\"alreadyMounted\":{},\"skippedOptional\":{}",
        json_string_array(&r.mounted),
        json_string_array(&r.already_mounted),
        json_string_array(&r.skipped_optional)
    )
}

pub fn format_unmount_report_json(r: &UnmountReport) -> String {
    format!(
        "\"unmounted\":{},\"detached\":{},\"alreadyUnmounted\":{},\"errors\":{}",
        json_string_array(&r.unmounted),
        json_string_array(&r.detached),
        json_string_array(&r.already_unmounted),
        json_string_array(&r.errors)
    )
}

pub fn format_exec_json(out: &ExecOutput) -> String {
    format!(
        "\"action\":\"{}\",\"exitCode\":{},\"stdout\":\"{}\",\"stderr\":\"{}\"",
        json_escape(&out.action),
        out.exit_code,
        json_escape(&out.stdout),
        json_escape(&out.stderr)
    )
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn parses_flat_json_commands() {
        let line = r#"{"cmd":"exec","action":"sysinfo"}"#;
        assert_eq!(extract_json_string(line, "cmd").as_deref(), Some("exec"));
        assert_eq!(extract_json_string(line, "action").as_deref(), Some("sysinfo"));
        assert_eq!(extract_json_string(line, "missing"), None);
    }

    #[test]
    fn escapes_control_chars_and_quotes() {
        assert_eq!(json_escape("a\"b\nc\\d"), "a\\\"b\\nc\\\\d");
    }
}
