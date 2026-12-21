#!/usr/bin/env python3
"""
Safely prune PC/kernel/bootloader/firmware packages from an extracted Arch Linux ARM64
rootfs, verify pacman local DB dependency integrity, and emit a deterministic package manifest.

Usage:
  prune_pacman_db.py <rootfs_dir> <manifest_out> <removed_out> <report_json_out>
"""
from __future__ import annotations

import json
import pathlib
import re
import shutil
import sys
from typing import Dict, List, Set

# Packages explicitly stripped from a kernel-less Android chroot userspace.
# Only removed if no remaining package declares a hard DEPENDS on them.
CANDIDATE_PREFIXES = (
    "linux-aarch64",
    "linux-firmware",
    "mkinitcpio",
    "uboot-",
    "grub",
    "efibootmgr",
    "efivar",
    "amd-ucode",
    "intel-ucode",
    "wpa_supplicant",
    "wireless-regdb",
    "crda",
)

CANDIDATE_EXACT = {
    "linux-api-headers": False,  # KEEP! Needed for glibc / compiling native packages
    "kmod": False,               # KEEP if systemd/udev libs reference libkmod
    "dhcpcd": True,
    "netctl": True,
    "haveged": True,
    "mdadm": True,
    "lvm2": True,
    "thin-provisioning-tools": True,
    "cryptsetup": True,
    "btrfs-progs": True,
    "xfsprogs": True,
    "jfsutils": True,
    "reiserfsprogs": True,
    "dosfstools": True,
    "e2fsprogs": False,          # KEEP (libext2fs/uuid/blkid often depended on)
    "man-db": False,
    "dialog": True,
    "vi": False,
}


def parse_desc(desc_path: pathlib.Path) -> Dict[str, List[str]]:
    sections: Dict[str, List[str]] = {}
    current = None
    for raw in desc_path.read_text(encoding="utf-8", errors="replace").splitlines():
        line = raw.strip()
        if not line:
            continue
        m = re.fullmatch(r"%([A-Z0-9_]+)%", line)
        if m:
            current = m.group(1)
            sections.setdefault(current, [])
        elif current is not None:
            sections[current].append(line)
    return sections


def parse_files(files_path: pathlib.Path) -> List[str]:
    out: List[str] = []
    in_files = False
    for raw in files_path.read_text(encoding="utf-8", errors="replace").splitlines():
        line = raw.strip()
        if line == "%FILES%":
            in_files = True
            continue
        if line.startswith("%") and line.endswith("%"):
            in_files = False
            continue
        if in_files and line:
            out.append(line)
    return out


def strip_version_req(dep: str) -> str:
    return re.split(r"[<>=:]", dep, maxsplit=1)[0].strip()


def is_candidate(name: str) -> bool:
    if name in CANDIDATE_EXACT:
        return CANDIDATE_EXACT[name]
    return name.startswith(CANDIDATE_PREFIXES)


def main() -> int:
    if len(sys.argv) != 5:
        print(
            f"Usage: {sys.argv[0]} <rootfs_dir> <manifest_out> <removed_out> <report_json_out>",
            file=sys.stderr,
        )
        return 2

    rootfs = pathlib.Path(sys.argv[1]).resolve()
    manifest_out = pathlib.Path(sys.argv[2])
    removed_out = pathlib.Path(sys.argv[3])
    report_out = pathlib.Path(sys.argv[4])

    local_db = rootfs / "var/lib/pacman/local"
    if not local_db.is_dir():
        print(f"ERROR: pacman local DB not found at {local_db}", file=sys.stderr)
        return 1

    packages: Dict[str, dict] = {}
    for entry in sorted(local_db.iterdir()):
        if not entry.is_dir():
            continue
        desc_path = entry / "desc"
        if not desc_path.is_file():
            continue
        sec = parse_desc(desc_path)
        name_list = sec.get("NAME", [])
        ver_list = sec.get("VERSION", [])
        if not name_list or not ver_list:
            continue
        name = name_list[0]
        packages[name] = {
            "name": name,
            "version": ver_list[0],
            "dir": entry,
            "size": int(sec["SIZE"][0]) if sec.get("SIZE") else 0,
            "depends": [strip_version_req(d) for d in sec.get("DEPENDS", [])],
            "provides": [strip_version_req(p) for p in sec.get("PROVIDES", [])],
            "desc_summary": sec.get("DESC", [""])[0],
        }

    # Iteratively find safe-to-remove candidates:
    # A candidate is kept if ANY remaining package hard-depends on its name or provides.
    def compute_required_by(pkg_set: Set[str]) -> Dict[str, Set[str]]:
        provider_map: Dict[str, Set[str]] = {}
        for pname in pkg_set:
            provider_map.setdefault(pname, set()).add(pname)
            for prov in packages[pname]["provides"]:
                provider_map.setdefault(prov, set()).add(pname)

        req_by: Dict[str, Set[str]] = {p: set() for p in pkg_set}
        for pname in pkg_set:
            for dep in packages[pname]["depends"]:
                targets = provider_map.get(dep, set())
                # If multiple providers exist, only protect if this is the sole provider
                if len(targets) == 1:
                    t = next(iter(targets))
                    if t != pname:
                        req_by[t].add(pname)
        return req_by

    remaining: Set[str] = set(packages.keys())
    removed: List[dict] = []
    skipped_candidates: Dict[str, List[str]] = {}

    changed = True
    while changed:
        changed = False
        req_by = compute_required_by(remaining)
        for pname in sorted(list(remaining)):
            if not is_candidate(pname):
                continue
            holders = sorted(req_by.get(pname, set()))
            if holders:
                skipped_candidates[pname] = holders
                continue
            remaining.remove(pname)
            skipped_candidates.pop(pname, None)
            removed.append(packages[pname])
            changed = True

    # Build set of files still owned by remaining packages so shared files/dirs stay intact
    owned_by_remaining: Set[str] = set()
    for pname in remaining:
        fp = packages[pname]["dir"] / "files"
        if fp.is_file():
            for rel in parse_files(fp):
                owned_by_remaining.add(rel)

    # Delete files exclusively owned by removed packages (files first, then empty dirs)
    dirs_to_try: List[str] = []
    removed_file_count = 0
    for info in removed:
        fp = info["dir"] / "files"
        if fp.is_file():
            for rel in parse_files(fp):
                if rel in owned_by_remaining:
                    continue
                target = rootfs / rel
                # Guard against escaping rootfs
                try:
                    target.relative_to(rootfs)
                except ValueError:
                    continue
                if rel.endswith("/"):
                    dirs_to_try.append(rel)
                elif target.is_symlink() or target.is_file():
                    try:
                        target.unlink()
                        removed_file_count += 1
                    except OSError:
                        pass
        shutil.rmtree(info["dir"], ignore_errors=True)

    # Remove empty directories deepest-first
    for rel in sorted(set(dirs_to_try), key=lambda s: s.count("/"), reverse=True):
        target = rootfs / rel.rstrip("/")
        if target.is_dir() and not target.is_symlink():
            # Never remove top-level FHS dirs
            if rel.count("/") <= 1:
                continue
            try:
                target.rmdir()
            except OSError:
                pass

    # Verify zero broken hard dependencies in remaining DB
    provider_names: Set[str] = set()
    for pname in remaining:
        provider_names.add(pname)
        for prov in packages[pname]["provides"]:
            provider_names.add(prov)

    broken_deps: List[dict] = []
    for pname in sorted(remaining):
        for dep in packages[pname]["depends"]:
            # Skip library soname deps (e.g. libfoo.so=1-64) which are provided via pacman metadata
            if ".so" in dep:
                continue
            if dep not in provider_names:
                broken_deps.append({"package": pname, "missing_dep": dep})

    # Write deterministic package manifest (sorted by name)
    manifest_out.parent.mkdir(parents=True, exist_ok=True)
    manifest_lines = [
        f"{packages[p]['name']} {packages[p]['version']}"
        for p in sorted(remaining)
    ]
    manifest_out.write_text("\n".join(manifest_lines) + "\n", encoding="utf-8")

    removed_lines = [
        f"{info['name']} {info['version']} ({info['size']} bytes) - {info['desc_summary']}"
        for info in sorted(removed, key=lambda x: x["name"])
    ]
    removed_out.write_text("\n".join(removed_lines) + "\n", encoding="utf-8")

    total_removed_bytes = sum(i["size"] for i in removed)
    total_remaining_bytes = sum(packages[p]["size"] for p in remaining)

    report = {
        "initial_package_count": len(packages),
        "remaining_package_count": len(remaining),
        "removed_package_count": len(removed),
        "removed_file_entries": removed_file_count,
        "removed_installed_bytes": total_removed_bytes,
        "remaining_installed_bytes": total_remaining_bytes,
        "skipped_candidates_due_to_deps": skipped_candidates,
        "broken_non_soname_deps": broken_deps,
        "removed_packages": [f"{i['name']} {i['version']}" for i in sorted(removed, key=lambda x: x["name"])],
    }
    report_out.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")

    print(
        f"[prune_pacman_db] Initial={len(packages)} | Removed={len(removed)} "
        f"({total_removed_bytes / (1024 * 1024):.1f} MiB) | Remaining={len(remaining)} | "
        f"BrokenDeps={len(broken_deps)}"
    )
    if skipped_candidates:
        print(f"[prune_pacman_db] Kept due to deps: {skipped_candidates}")
    return 0 if not broken_deps else 3


if __name__ == "__main__":
    raise SystemExit(main())
