#!/usr/bin/env python3
"""Automated PE runtime dependency collector for MinGW Win64 doctotext-enh packages."""

import argparse
import os
import shutil
import subprocess
import sys

SYSTEM_DLL_PREFIXES = ("api-ms-win-", "ext-ms-win-")

SYSTEM_DLLS = {
    "advapi32.dll", "bcrypt.dll", "cfgmgr32.dll", "comctl32.dll", "comdlg32.dll",
    "crypt32.dll", "cryptnet.dll", "gdi32.dll", "imm32.dll", "iphlpapi.dll",
    "kernel32.dll", "kernelbase.dll", "mpr.dll", "msvcrt.dll", "msvcp140.dll",
    "msvcp140_1.dll", "msvcp140_2.dll", "msvcp140_atomic_wait.dll", "concrt140.dll",
    "ncrypt.dll", "netapi32.dll", "normaliz.dll", "ntdll.dll", "ole32.dll",
    "oleaut32.dll", "propsys.dll", "psapi.dll", "rpcrt4.dll", "rsaenh.dll",
    "secur32.dll", "setupapi.dll", "shcore.dll", "shell32.dll", "shlwapi.dll",
    "sspicli.dll", "user32.dll", "userenv.dll", "uuid.dll", "vcruntime140.dll",
    "vcruntime140_1.dll", "version.dll", "winmm.dll", "wldap32.dll", "ws2_32.dll",
    "wsock32.dll",
}


def is_system_dll(name: str) -> bool:
    low = name.lower()
    return low in SYSTEM_DLLS or any(low.startswith(p) for p in SYSTEM_DLL_PREFIXES)


def find_objdump(custom_path: str = None) -> str:
    candidates = [custom_path] if custom_path else []
    candidates.extend(["x86_64-w64-mingw32-objdump", "objdump", "llvm-objdump"])
    for cand in candidates:
        if cand and shutil.which(cand):
            return cand
    return custom_path or "objdump"


def get_pe_imports(filepath: str, objdump_bin: str) -> list:
    out = subprocess.check_output([objdump_bin, "-p", filepath], text=True, stderr=subprocess.DEVNULL)
    imports = []
    for line in out.splitlines():
        if "DLL Name:" in line:
            imports.append(line.split("DLL Name:", 1)[1].strip())
    return imports


def main() -> int:
    parser = argparse.ArgumentParser(description="Collect MinGW Win64 runtime DLL dependencies.")
    parser.add_argument("--target-dir", required=True)
    parser.add_argument("--search-dirs", nargs="+", required=True)
    parser.add_argument("--objdump", default=None)
    args = parser.parse_args()

    objdump_bin = find_objdump(args.objdump)
    target_dir = os.path.abspath(args.target_dir)
    search_dirs = [os.path.abspath(d) for d in args.search_dirs if os.path.isdir(d)]

    dir_cache = {}
    for sdir in search_dirs:
        dir_cache[sdir] = {entry.lower(): os.path.join(sdir, entry) for entry in os.listdir(sdir)}

    collected = {
        f.lower()
        for _, _, files in os.walk(target_dir)
        for f in files if f.lower().endswith(".dll")
    }
    unresolved = set()

    while True:
        added = False
        binaries = [
            os.path.join(root, f)
            for root, _, files in os.walk(target_dir)
            for f in files if f.lower().endswith((".exe", ".dll"))
        ]
        for binary in binaries:
            for imp in get_pe_imports(binary, objdump_bin):
                if is_system_dll(imp):
                    continue
                low = imp.lower()
                if low in collected:
                    continue
                found = None
                for sdir in search_dirs:
                    if low in dir_cache[sdir]:
                        found = dir_cache[sdir][low]
                        break
                if found:
                    shutil.copy2(found, os.path.join(target_dir, os.path.basename(found)))
                    collected.add(low)
                    added = True
                else:
                    unresolved.add(imp)
        if not added:
            break

    print(f"[collect_win64_deps] Collected {len(collected)} DLLs in {target_dir}")
    if unresolved:
        print(f"[collect_win64_deps] Unresolved non-system DLLs: {sorted(unresolved)}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
