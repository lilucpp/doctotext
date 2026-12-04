#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"

UNAME_M="$(uname -m)"
if [[ "${UNAME_M}" == "aarch64" || "${UNAME_M}" == "arm64" ]]; then
    DEFAULT_PLATFORM="linux-arm64"
    DEFAULT_ARCH="aarch64-linux"
else
    DEFAULT_PLATFORM="linux-x86_64"
    DEFAULT_ARCH="x86_64-linux"
fi

PLATFORM="${1:-${ENH_PLATFORM:-${DEFAULT_PLATFORM}}}"
ARCH="${ARCH:-${DEFAULT_ARCH}}"
BUILD_CORE="${BUILD_CORE:-1}"
SKIP_DEPS_FETCH="${SKIP_DEPS_FETCH:-0}"

CORE_BUILD_DIR="${PROJECT_ROOT}/build"
ENH_BUILD_DIR="${PROJECT_ROOT}/enh/build_${PLATFORM}"
DIST_DIR="${PROJECT_ROOT}/dist"
STAGE_NAME="doctotext-enh-${PLATFORM}"
STAGE_DIR="${DIST_DIR}/${STAGE_NAME}"
ARCHIVE_PATH="${DIST_DIR}/${STAGE_NAME}.tar.gz"

echo "========================================================"
echo "  DocToText-Enhanced (doctotext-enh) Linux Packager"
echo "  Platform: ${PLATFORM}  |  ARCH: ${ARCH}"
echo "========================================================"

if [[ "${BUILD_CORE}" == "1" ]]; then
    echo "[1/5] Building core libdoctotext..."
    RUN_TESTS=0 ARCH="${ARCH}" make -C "${PROJECT_ROOT}" -j"$(nproc 2>/dev/null || echo 4)"
fi

if [[ "${SKIP_DEPS_FETCH}" != "1" ]]; then
    echo "[2/5] Ensuring prebuilt OpenCV & ONNX Runtime (${PLATFORM})..."
    python3 "${PROJECT_ROOT}/scripts/fetch_enh_deps.py" --platform "${PLATFORM}"
fi

echo "[3/5] Building doctotext-enh (Release)..."
CMAKE_ARGS=(-DCMAKE_BUILD_TYPE=Release -DBUILD_ENH_TESTS=OFF -DCMAKE_BUILD_WITH_INSTALL_RPATH=ON)
if command -v ninja >/dev/null 2>&1; then
    CMAKE_ARGS+=(-G Ninja)
fi
if [[ -n "${OpenCV_DIR:-}" ]]; then
    CMAKE_ARGS+=("-DOpenCV_DIR=${OpenCV_DIR}")
fi
if [[ -n "${ONNXRUNTIME_ROOT:-}" ]]; then
    CMAKE_ARGS+=("-DONNXRUNTIME_ROOT=${ONNXRUNTIME_ROOT}")
fi

cmake -S "${PROJECT_ROOT}/enh" -B "${ENH_BUILD_DIR}" "${CMAKE_ARGS[@]}"
cmake --build "${ENH_BUILD_DIR}" --target doctotext-enh -j"$(nproc 2>/dev/null || echo 4)"

echo "[4/5] Staging self-contained distribution directory..."
rm -rf "${STAGE_DIR}" "${ARCHIVE_PATH}"
mkdir -p "${STAGE_DIR}/lib" "${STAGE_DIR}/models" "${STAGE_DIR}/resources"

cp -p "${ENH_BUILD_DIR}/doctotext-enh" "${STAGE_DIR}/doctotext-enh"
strip "${STAGE_DIR}/doctotext-enh" 2>/dev/null || true

# Copy core libdoctotext and its bundled third-party shared libraries
cp -P "${CORE_BUILD_DIR}"/libdoctotext.so* "${STAGE_DIR}/lib/" 2>/dev/null || true
cp -P "${CORE_BUILD_DIR}"/libwv2.so* "${STAGE_DIR}/lib/" 2>/dev/null || true
cp -P "${CORE_BUILD_DIR}"/libmimetic.so* "${STAGE_DIR}/lib/" 2>/dev/null || true
cp -P "${CORE_BUILD_DIR}"/libhtmlcxx.so* "${STAGE_DIR}/lib/" 2>/dev/null || true
cp -P "${CORE_BUILD_DIR}"/libcharsetdetect.so* "${STAGE_DIR}/lib/" 2>/dev/null || true

# On ARM64, mimetic/htmlcxx may be installed via system apt rather than 3rdparty/
if [[ "${PLATFORM}" == "linux-arm64" ]]; then
    for lib_glob in "/usr/lib/aarch64-linux-gnu/libmimetic.so*" "/usr/lib/aarch64-linux-gnu/libhtmlcxx.so*"; do
        cp -P ${lib_glob} "${STAGE_DIR}/lib/" 2>/dev/null || true
    done
fi

# Copy ONNX Runtime shared libraries
ORT_LIB_DIR="${ONNXRUNTIME_ROOT:-${PROJECT_ROOT}/enh/third_party/onnxruntime/${PLATFORM}}/lib"
cp -P "${ORT_LIB_DIR}"/libonnxruntime*.so* "${STAGE_DIR}/lib/"

# Collect non-base transitive shared library dependencies (e.g. libxml2, libicu*, liblzma)
COLLECT_ARGS=(--target-dir "${STAGE_DIR}" --lib-dir "${STAGE_DIR}/lib")
if [[ -n "${MAX_GLIBC_VERSION:-}" ]]; then
    COLLECT_ARGS+=(--max-glibc "${MAX_GLIBC_VERSION}")
fi
if [[ -n "${MAX_GLIBCXX_VERSION:-}" ]]; then
    COLLECT_ARGS+=(--max-glibcxx "${MAX_GLIBCXX_VERSION}")
fi
if [[ -n "${MAX_CXXABI_VERSION:-}" ]]; then
    COLLECT_ARGS+=(--max-cxxabi "${MAX_CXXABI_VERSION}")
fi
python3 "${PROJECT_ROOT}/scripts/collect_linux_deps.py" "${COLLECT_ARGS[@]}"

chmod u+w "${STAGE_DIR}/lib/"*.so* 2>/dev/null || true
strip "${STAGE_DIR}/lib/"*.so* 2>/dev/null || true

# Copy built-in PP-OCRv6 tiny models and PDF font metrics
cp -rp "${PROJECT_ROOT}/models/ppocr_v6" "${STAGE_DIR}/models/"
cp -p "${PROJECT_ROOT}/3rdparty/pdf_font_metrics.txt" "${STAGE_DIR}/resources/"
cp -p "${PROJECT_ROOT}/README.md" "${PROJECT_ROOT}/README_zh.md" "${PROJECT_ROOT}/ChangeLog" "${PROJECT_ROOT}/VERSION" "${STAGE_DIR}/"

echo "[5/5] Verifying dynamic library linkage & creating tarball..."
ldd "${STAGE_DIR}/doctotext-enh"
if ldd "${STAGE_DIR}/doctotext-enh" | grep -q "not found"; then
    echo "Error: Missing shared library detected in ${STAGE_DIR}/doctotext-enh" >&2
    exit 1
fi

mkdir -p "${DIST_DIR}"
tar -czf "${ARCHIVE_PATH}" -C "${DIST_DIR}" "${STAGE_NAME}"
echo "Done: ${ARCHIVE_PATH} ($(du -h "${ARCHIVE_PATH}" | cut -f1))"
