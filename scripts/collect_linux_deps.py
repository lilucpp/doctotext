#!/usr/bin/env python3
"""Collect non-base transitive ELF shared-library dependencies on Linux.

Scans all ELF binaries and shared libraries under ``target_dir`` (and
``lib_dir``) iteratively with ``ldd`` until a fixed point, copying every
resolved non-base dependency (e.g. libxml2, libicu*, liblzma) into
``lib_dir`` by its DT_NEEDED / ldd basename.
"""

from __future__ import annotations

import argparse
import os
import re
import shutil
import stat
import subprocess
import sys

# Core runtime/system libraries that must remain host-provided so the
# executable binds against the target system's dynamic linker and libc/C++ ABI.
BASE_LIB_PREFIXES = (
    "linux-vdso.",
    "ld-linux",
    "libc.so.",
    "libm.so.",
    "libpthread.so.",
    "libdl.so.",
    "librt.so.",
    "libresolv.so.",
    "libutil.so.",
    "libnsl.so.",
    "libanl.so.",
    "libgcc_s.so.",
    "libstdc++.so.",
    "libz.so.",
)

LDD_ARROW_RE = re.compile(r"^\s*(\S+)\s+=>\s+(\S+)\s+\(0x[0-9a-fA-F]+\)")
LDD_NOT_FOUND_RE = re.compile(r"^\s*(\S+)\s+=>\s+not found")


def is_elf_file(path: str) -> bool:
    """Return True if path is a regular non-symlink file starting with ELF magic."""
    if not os.path.isfile(path) or os.path.islink(path):
        return False
    try:
        with open(path, "rb") as fh:
            return fh.read(4) == b"\x7fELF"
    except OSError:
        return False


def is_base_library(soname: str) -> bool:
    """Return True for core libc/dynamic-linker/C++ runtime libraries."""
    return soname.startswith(BASE_LIB_PREFIXES)


def iter_elf_targets(target_dir: str, lib_dir: str) -> list[str]:
    """Collect candidate ELF binaries in target_dir and shared libs in lib_dir."""
    targets: list[str] = []
    for directory in (target_dir, lib_dir):
        if not os.path.isdir(directory):
            continue
        for entry in sorted(os.listdir(directory)):
            full_path = os.path.join(directory, entry)
            if is_elf_file(full_path):
                targets.append(full_path)
    return targets


def run_ldd(elf_path: str, lib_dir: str) -> str:
    """Run ldd against elf_path with lib_dir prioritized in LD_LIBRARY_PATH."""
    env = os.environ.copy()
    existing_ld = env.get("LD_LIBRARY_PATH", "")
    env["LD_LIBRARY_PATH"] = f"{lib_dir}:{existing_ld}" if existing_ld else lib_dir
    proc = subprocess.run(
        ["ldd", elf_path],
        env=env,
        capture_output=True,
        text=True,
        check=False,
    )
    if proc.returncode != 0:
        raise RuntimeError(f"ldd failed for {elf_path}: {proc.stderr.strip()}")
    return proc.stdout


def collect_deps(target_dir: str, lib_dir: str) -> list[str]:
    """Iteratively resolve and copy non-base transitive ELF dependencies."""
    abs_lib_dir = os.path.realpath(lib_dir)
    os.makedirs(abs_lib_dir, exist_ok=True)
    copied: list[str] = []
    scanned_paths: set[str] = set()

    while True:
        added_this_round = False
        for elf_path in iter_elf_targets(target_dir, abs_lib_dir):
            real_elf = os.path.realpath(elf_path)
            if real_elf in scanned_paths:
                continue
            scanned_paths.add(real_elf)

            output = run_ldd(elf_path, abs_lib_dir)
            for line in output.splitlines():
                nf_match = LDD_NOT_FOUND_RE.match(line)
                if nf_match:
                    raise RuntimeError(
                        f"Missing shared library '{nf_match.group(1)}' required by {elf_path}"
                    )

                match = LDD_ARROW_RE.match(line)
                if not match:
                    continue
                soname, resolved_path = match.group(1), match.group(2)
                if is_base_library(soname):
                    continue

                real_resolved = os.path.realpath(resolved_path)
                if os.path.dirname(real_resolved) == abs_lib_dir:
                    continue

                dest_path = os.path.join(abs_lib_dir, soname)
                if os.path.lexists(dest_path):
                    continue

                shutil.copy2(real_resolved, dest_path)
                os.chmod(dest_path, os.stat(dest_path).st_mode | stat.S_IWUSR)
                copied.append(f"{soname} <- {real_resolved}")
                added_this_round = True

        if not added_this_round:
            break

    return copied


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--target-dir",
        required=True,
        help="Staging root directory containing the doctotext-enh executable",
    )
    parser.add_argument(
        "--lib-dir",
        required=True,
        help="Library directory inside the staging root where deps are placed",
    )
    args = parser.parse_args()

    try:
        copied = collect_deps(args.target_dir, args.lib_dir)
    except RuntimeError as exc:
        print(f"Error: {exc}", file=sys.stderr)
        return 1

    print(f"Collected {len(copied)} transitive shared library dependency(ies):")
    for item in copied:
        print(f"  {item}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
