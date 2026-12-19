#!/usr/bin/env python3
"""Fetch prebuilt minimal static OpenCV and ONNX Runtime v1.20.0 for doctotext-enh."""

import argparse
import os
import platform
import shutil
import subprocess
import sys
import tarfile
import tempfile
import urllib.request
import zipfile

ORT_VERSION = "1.20.0"
DEFAULT_RELEASE_REPO = "lilucpp/doctotext"
DEFAULT_RELEASE_TAG = "v3rdparty-deps"


def detect_platform() -> str:
    sys_name = platform.system().lower()
    machine = platform.machine().lower()
    if sys_name.startswith("windows") or sys_name.startswith("mingw") or sys_name.startswith("msys"):
        return "windows-x64"
    if machine in ("aarch64", "arm64"):
        return "linux-arm64"
    return "linux-x86_64"


def download_file(url: str, dst: str) -> None:
    print(f"[download] {url}")
    if shutil.which("curl"):
        subprocess.check_call([
            "curl", "-fsSL", "--retry", "3", "--connect-timeout", "20", "-o", dst, url
        ])
        return
    urllib.request.urlretrieve(url, dst)


def extract_tar_zst(archive_path: str, dst_dir: str) -> None:
    os.makedirs(dst_dir, exist_ok=True)
    if shutil.which("zstd") and shutil.which("tar"):
        subprocess.check_call(["tar", "--zstd", "-xf", archive_path, "-C", dst_dir])
        return
    if shutil.which("7z") and shutil.which("tar"):
        p1 = subprocess.Popen(["7z", "x", archive_path, "-so"], stdout=subprocess.PIPE)
        p2 = subprocess.Popen(["tar", "-xf", "-", "-C", dst_dir], stdin=p1.stdout)
        p1.stdout.close()
        rc = p2.wait()
        p1.wait()
        if rc == 0:
            return
    raise RuntimeError("zstd (or 7z + tar) is required to extract .tar.zst archives")


def _opencv_has_openjpeg(ocv_dir: str) -> bool:
    for root, _dirs, files in os.walk(ocv_dir):
        if "cvconfig.h" in files:
            cfg_path = os.path.join(root, "cvconfig.h")
            try:
                with open(cfg_path, "r", encoding="utf-8", errors="ignore") as f:
                    for line in f:
                        stripped = line.strip()
                        if stripped.startswith("#define") and "HAVE_OPENJPEG" in stripped.split():
                            return True
            except OSError:
                return False
    return False


def install_opencv(plat: str, repo: str, tag: str, enh_root: str) -> None:
    dst_dir = os.path.join(enh_root, "third_party", "opencv", plat)
    if os.path.exists(os.path.join(dst_dir, "lib", "cmake", "opencv4", "OpenCVConfig.cmake")) or \
       os.path.exists(os.path.join(dst_dir, "OpenCVConfig.cmake")):
        if _opencv_has_openjpeg(dst_dir):
            print(f"[OpenCV] Already installed in {dst_dir}")
            return
        print(f"[OpenCV] Cached directory {dst_dir} lacks OpenJPEG (HAVE_OPENJPEG); re-fetching...")
        shutil.rmtree(dst_dir, ignore_errors=True)

    archive_name = f"opencv-4.10.0-minimal-{plat}.tar.zst"
    urls = [
        f"https://github.com/{repo}/releases/download/{tag}/{archive_name}",
        f"https://github.com/lilucpp/snowrevery/releases/download/third-party-v1/{archive_name}",
    ]
    with tempfile.TemporaryDirectory() as tmp:
        tmp_archive = os.path.join(tmp, archive_name)
        last_err = None
        for url in urls:
            try:
                download_file(url, tmp_archive)
                shutil.rmtree(dst_dir, ignore_errors=True)
                extract_tar_zst(tmp_archive, dst_dir)
                if not _opencv_has_openjpeg(dst_dir):
                    shutil.rmtree(dst_dir, ignore_errors=True)
                    raise RuntimeError("archive lacks OpenJPEG (HAVE_OPENJPEG)")
                print(f"[OpenCV] Installed to {dst_dir}")
                return
            except Exception as exc:
                last_err = exc
                print(f"[OpenCV] Mirror failed ({url}): {exc}", file=sys.stderr)
        raise RuntimeError(f"Failed to download minimal static OpenCV with OpenJPEG for {plat}: {last_err}")


def ensure_linux_soname_links(lib_dir: str) -> None:
    versioned = os.path.join(lib_dir, f"libonnxruntime.so.{ORT_VERSION}")
    plain = os.path.join(lib_dir, "libonnxruntime.so")
    soname = os.path.join(lib_dir, "libonnxruntime.so.1")
    if os.path.exists(plain) and not os.path.islink(plain) and not os.path.exists(versioned):
        shutil.move(plain, versioned)
    if os.path.exists(versioned):
        if os.path.lexists(soname):
            os.unlink(soname)
        os.symlink(f"libonnxruntime.so.{ORT_VERSION}", soname)
        if os.path.lexists(plain):
            os.unlink(plain)
        os.symlink("libonnxruntime.so.1", plain)


def install_ort_from_nuget(plat: str, inc_dir: str, lib_dir: str) -> None:
    nuget_url = (
        f"https://api.nuget.org/v3-flatcontainer/microsoft.ml.onnxruntime/"
        f"{ORT_VERSION}/microsoft.ml.onnxruntime.{ORT_VERSION}.nupkg"
    )
    runtime_prefix = {
        "windows-x64": "runtimes/win-x64/native/",
        "linux-x86_64": "runtimes/linux-x64/native/",
        "linux-arm64": "runtimes/linux-arm64/native/",
    }[plat]

    with tempfile.TemporaryDirectory() as tmp:
        pkg = os.path.join(tmp, "ort.nupkg")
        download_file(nuget_url, pkg)
        with zipfile.ZipFile(pkg) as zf:
            for name in zf.namelist():
                base = os.path.basename(name)
                if not base:
                    continue
                if name.startswith("build/native/include/") and name.endswith((".h", ".hpp")):
                    rel = name[len("build/native/include/"):]
                    target = os.path.join(inc_dir, rel)
                    os.makedirs(os.path.dirname(target), exist_ok=True)
                    with zf.open(name) as src, open(target, "wb") as out:
                        shutil.copyfileobj(src, out)
                elif name.startswith(runtime_prefix) and name.endswith((".dll", ".lib", ".so")):
                    target = os.path.join(lib_dir, base)
                    with zf.open(name) as src, open(target, "wb") as out:
                        shutil.copyfileobj(src, out)
                    if base.endswith(".so"):
                        os.chmod(target, 0o755)
    if plat != "windows-x64":
        ensure_linux_soname_links(lib_dir)


def install_onnxruntime(plat: str, enh_root: str) -> None:
    dst_dir = os.path.join(enh_root, "third_party", "onnxruntime", plat)
    inc_dir = os.path.join(dst_dir, "include")
    lib_dir = os.path.join(dst_dir, "lib")
    marker = os.path.join(lib_dir, "onnxruntime.lib" if plat == "windows-x64" else f"libonnxruntime.so.{ORT_VERSION}")
    if os.path.exists(marker) and os.path.exists(os.path.join(inc_dir, "onnxruntime_cxx_api.h")):
        print(f"[ONNXRuntime] Already installed in {dst_dir}")
        return

    os.makedirs(inc_dir, exist_ok=True)
    os.makedirs(lib_dir, exist_ok=True)

    if plat == "windows-x64":
        urls = [
            f"https://github.com/lilucpp/snowrevery/releases/download/win-env-v1/onnxruntime-win-x64-{ORT_VERSION}.zip",
            f"https://github.com/microsoft/onnxruntime/releases/download/v{ORT_VERSION}/onnxruntime-win-x64-{ORT_VERSION}.zip",
        ]
        with tempfile.TemporaryDirectory() as tmp:
            pkg = os.path.join(tmp, "ort.zip")
            for url in urls:
                try:
                    download_file(url, pkg)
                    with zipfile.ZipFile(pkg) as zf:
                        for name in zf.namelist():
                            base = os.path.basename(name)
                            if not base:
                                continue
                            if "/include/" in name and name.endswith((".h", ".hpp")):
                                rel = name.split("/include/", 1)[1]
                                target = os.path.join(inc_dir, rel)
                                os.makedirs(os.path.dirname(target), exist_ok=True)
                                with zf.open(name) as src, open(target, "wb") as out:
                                    shutil.copyfileobj(src, out)
                            elif name.endswith((".dll", ".lib")) and ("/lib/" in name or "runtimes/win-x64/native/" in name):
                                target = os.path.join(lib_dir, base)
                                with zf.open(name) as src, open(target, "wb") as out:
                                    shutil.copyfileobj(src, out)
                    if os.path.exists(marker):
                        print(f"[ONNXRuntime] Installed win-x64 v{ORT_VERSION} to {dst_dir}")
                        return
                except Exception as exc:
                    print(f"[ONNXRuntime] Mirror failed ({url}): {exc}", file=sys.stderr)
        install_ort_from_nuget(plat, inc_dir, lib_dir)
        if not os.path.exists(marker):
            raise RuntimeError(f"Failed to install ONNX Runtime win-x64 v{ORT_VERSION}")
        print(f"[ONNXRuntime] Installed win-x64 v{ORT_VERSION} (NuGet) to {dst_dir}")
        return

    ort_arch = "aarch64" if plat == "linux-arm64" else "x64"
    tgz_name = f"onnxruntime-linux-{ort_arch}-{ORT_VERSION}.tgz"
    url = f"https://github.com/microsoft/onnxruntime/releases/download/v{ORT_VERSION}/{tgz_name}"
    try:
        with tempfile.TemporaryDirectory() as tmp:
            tgz_path = os.path.join(tmp, tgz_name)
            download_file(url, tgz_path)
            with tarfile.open(tgz_path, "r:gz") as tf:
                tf.extractall(tmp)
            extracted_root = os.path.join(tmp, f"onnxruntime-linux-{ort_arch}-{ORT_VERSION}")
            shutil.copytree(os.path.join(extracted_root, "include"), inc_dir, dirs_exist_ok=True)
            for entry in os.listdir(os.path.join(extracted_root, "lib")):
                src = os.path.join(extracted_root, "lib", entry)
                dst = os.path.join(lib_dir, entry)
                if os.path.islink(src):
                    if os.path.lexists(dst):
                        os.unlink(dst)
                    os.symlink(os.readlink(src), dst)
                elif os.path.isfile(src):
                    shutil.copy2(src, dst)
        if os.path.exists(marker):
            print(f"[ONNXRuntime] Installed {plat} v{ORT_VERSION} to {dst_dir}")
            return
    except Exception as exc:
        print(f"[ONNXRuntime] GitHub archive unavailable ({exc}); falling back to NuGet.", file=sys.stderr)

    install_ort_from_nuget(plat, inc_dir, lib_dir)
    if not os.path.exists(marker):
        raise RuntimeError(f"Failed to install ONNX Runtime {plat} v{ORT_VERSION}")
    print(f"[ONNXRuntime] Installed {plat} v{ORT_VERSION} (NuGet) to {dst_dir}")


def main() -> int:
    parser = argparse.ArgumentParser(description="Fetch prebuilt dependencies for doctotext-enh.")
    parser.add_argument("--platform", default="auto", choices=["auto", "linux-x86_64", "linux-arm64", "windows-x64"])
    parser.add_argument("--repo", default=DEFAULT_RELEASE_REPO)
    parser.add_argument("--tag", default=DEFAULT_RELEASE_TAG)
    parser.add_argument("--ort-only", action="store_true", help="Only fetch ONNX Runtime (use system OpenCV)")
    parser.add_argument("--opencv-only", action="store_true", help="Only fetch minimal static OpenCV")
    args = parser.parse_args()

    plat = detect_platform() if args.platform == "auto" else args.platform
    repo_root = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
    enh_root = os.path.join(repo_root, "enh")

    if not args.ort_only:
        install_opencv(plat, args.repo, args.tag, enh_root)
    if not args.opencv_only:
        install_onnxruntime(plat, enh_root)
    return 0


if __name__ == "__main__":
    sys.exit(main())
