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
SYMBOL_VER_RE = re.compile(r"\*UND\*.*?\b(GLIBC|GLIBCXX|CXXABI)_([0-9]+(?:\.[0-9]+)+)\b")


def parse_ver_tuple(ver_str: str) -> tuple[int, ...]:
    """Parse dot-separated version string into an integer tuple."""
    parts = ver_str.strip().split(".")
    if not parts or any(not p.isdigit() for p in parts):
        raise RuntimeError(f"Invalid symbol version string '{ver_str}' (expected dot-separated integers)")
    return tuple(int(part) for part in parts)


def verify_abi_ceiling(
    target_dir: str,
    lib_dir: str,
    max_glibc: str | None,
    max_glibcxx: str | None,
    max_cxxabi: str | None = None,
) -> None:
    """Verify no shipped ELF binary requires GLIBC/GLIBCXX/CXXABI symbols above the target floor."""
    ceilings = {
        kind: (ver, parse_ver_tuple(ver))
        for kind, ver in (("GLIBC", max_glibc), ("GLIBCXX", max_glibcxx), ("CXXABI", max_cxxabi))
        if ver
    }
    if not ceilings:
        return
    objdump_bin = shutil.which("objdump")
    if not objdump_bin:
        raise RuntimeError("objdump is required for ABI ceiling verification (--max-glibc/--max-glibcxx/--max-cxxabi)")

    violations: list[str] = []

    for elf_path in iter_elf_targets(target_dir, os.path.realpath(lib_dir)):
        proc = subprocess.run(
            [objdump_bin, "-T", elf_path],
            capture_output=True,
            text=True,
            check=False,
        )
        if proc.returncode != 0:
            raise RuntimeError(f"objdump -T failed for {elf_path}: {proc.stderr.strip()}")
        max_found: dict[str, tuple[int, ...]] = {}
        for line in proc.stdout.splitlines():
            m = SYMBOL_VER_RE.search(line)
            if not m:
                continue
            kind, ver_str = m.group(1), m.group(2)
            ver_t = parse_ver_tuple(ver_str)
            if kind not in max_found or ver_t > max_found[kind]:
                max_found[kind] = ver_t

        for kind, (limit_str, limit_t) in ceilings.items():
            if kind in max_found and max_found[kind] > limit_t:
                found_s = ".".join(str(x) for x in max_found[kind])
                violations.append(f"{os.path.basename(elf_path)} requires {kind}_{found_s} (> {limit_str})")

    if violations:
        raise RuntimeError("ABI ceiling check failed:\n  " + "\n  ".join(violations))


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
    parser.add_argument(
        "--max-glibc",
        default=None,
        help="Optional maximum allowed GLIBC version (e.g. 2.31)",
    )
    parser.add_argument(
        "--max-glibcxx",
        default=None,
        help="Optional maximum allowed GLIBCXX version (e.g. 3.4.28)",
    )
    parser.add_argument(
        "--max-cxxabi",
        default=None,
        help="Optional maximum allowed CXXABI version (e.g. 1.3.12)",
    )
    args = parser.parse_args()

    try:
        copied = collect_deps(args.target_dir, args.lib_dir)
        verify_abi_ceiling(
            args.target_dir, args.lib_dir, args.max_glibc, args.max_glibcxx, args.max_cxxabi
        )
    except RuntimeError as exc:
        print(f"Error: {exc}", file=sys.stderr)
        return 1

    print(f"Collected {len(copied)} transitive shared library dependency(ies):")
    for item in copied:
        print(f"  {item}")
    if args.max_glibc or args.max_glibcxx or args.max_cxxabi:
        print(
            f"ABI ceiling check passed (max-glibc={args.max_glibc or 'any'}, "
            f"max-glibcxx={args.max_glibcxx or 'any'}, "
            f"max-cxxabi={args.max_cxxabi or 'any'})."
        )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
