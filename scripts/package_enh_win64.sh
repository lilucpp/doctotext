#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"

PLATFORM="windows-x64"
BUILD_CORE="${BUILD_CORE:-1}"
SKIP_DEPS_FETCH="${SKIP_DEPS_FETCH:-0}"
MINGW_BIN="${MINGW_BIN:-$(dirname "$(command -v g++)")}"

CORE_BUILD_DIR="${PROJECT_ROOT}/build"
ENH_BUILD_DIR="${PROJECT_ROOT}/enh/build_${PLATFORM}"
DIST_DIR="${PROJECT_ROOT}/dist"
STAGE_NAME="doctotext-enh-${PLATFORM}"
STAGE_DIR="${DIST_DIR}/${STAGE_NAME}"
ZIP_PATH="${DIST_DIR}/${STAGE_NAME}.zip"

echo "========================================================"
echo "  DocToText-Enhanced (doctotext-enh) Windows x64 Packager"
echo "========================================================"

if [[ "${BUILD_CORE}" == "1" ]]; then
    echo "[1/5] Building core doctotext.dll & libdoctotext.a..."
    RUN_TESTS=0 ARCH=win64 make -C "${PROJECT_ROOT}" -j4
fi

if [[ "${SKIP_DEPS_FETCH}" != "1" ]]; then
    echo "[2/5] Ensuring prebuilt OpenCV & ONNX Runtime (${PLATFORM})..."
    python3 "${PROJECT_ROOT}/scripts/fetch_enh_deps.py" --platform "${PLATFORM}"
fi

echo "[3/5] Building doctotext-enh.exe (Release)..."
CMAKE_ARGS=(-DCMAKE_BUILD_TYPE=Release -DBUILD_ENH_TESTS=OFF)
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
cmake --build "${ENH_BUILD_DIR}" --target doctotext-enh -j4

echo "[4/5] Staging flat self-contained Windows distribution..."
rm -rf "${STAGE_DIR}" "${ZIP_PATH}"
mkdir -p "${STAGE_DIR}/models" "${STAGE_DIR}/resources"

cp -p "${ENH_BUILD_DIR}/doctotext-enh.exe" "${STAGE_DIR}/"
strip "${STAGE_DIR}/doctotext-enh.exe" 2>/dev/null || true

# Copy core doctotext.dll and its Win64 dependencies
cp -p "${CORE_BUILD_DIR}/"*.dll "${STAGE_DIR}/" 2>/dev/null || true

# Copy ONNX Runtime DLLs
ORT_LIB_DIR="${ONNXRUNTIME_ROOT:-${PROJECT_ROOT}/enh/third_party/onnxruntime/${PLATFORM}}/lib"
cp -p "${ORT_LIB_DIR}/"*.dll "${STAGE_DIR}/" 2>/dev/null || true

# Ensure modern MinGW C++ runtime DLLs are present
cp -p "${MINGW_BIN}/libgcc"*.dll "${STAGE_DIR}/" 2>/dev/null || true
cp -p "${MINGW_BIN}/libstdc"*.dll "${STAGE_DIR}/" 2>/dev/null || true
cp -p "${MINGW_BIN}/libwinpthread"*.dll "${STAGE_DIR}/" 2>/dev/null || true

# Resolve any transitive PE DLL dependencies automatically
python3 "${PROJECT_ROOT}/scripts/collect_win64_deps.py" \
    --target-dir "${STAGE_DIR}" \
    --search-dirs "${MINGW_BIN}" "${CORE_BUILD_DIR}" "${ORT_LIB_DIR}"

cp -rp "${PROJECT_ROOT}/models/ppocr_v6" "${STAGE_DIR}/models/"
cp -p "${PROJECT_ROOT}/3rdparty/pdf_font_metrics.txt" "${STAGE_DIR}/resources/"
cp -p "${PROJECT_ROOT}/README.md" "${PROJECT_ROOT}/README_zh.md" "${PROJECT_ROOT}/ChangeLog" "${PROJECT_ROOT}/VERSION" "${STAGE_DIR}/"

echo "[5/5] Creating ${ZIP_PATH}..."
mkdir -p "${DIST_DIR}"
(cd "${DIST_DIR}" && (zip -r -q "${STAGE_NAME}.zip" "${STAGE_NAME}" || 7z a -tzip "${STAGE_NAME}.zip" "${STAGE_NAME}"))
echo "Done: ${ZIP_PATH} ($(du -h "${ZIP_PATH}" | cut -f1))"
