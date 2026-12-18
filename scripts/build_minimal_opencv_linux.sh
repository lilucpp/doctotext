#!/usr/bin/env bash
set -euo pipefail

# Build minimal static OpenCV (core, imgproc, imgcodecs) on Linux.
# Usage: scripts/build_minimal_opencv_linux.sh <install_dir> [opencv_version]

INSTALL_DIR="${1:?install_dir is required}"
VER="${2:-4.10.0}"
WORK_DIR="$(mktemp -d /tmp/ocv-build.XXXXXX)"
cleanup() { rm -rf "${WORK_DIR}"; }
trap cleanup EXIT

mkdir -p "${INSTALL_DIR}"
cd "${WORK_DIR}"
curl -L --fail --retry 3 -o "opencv-${VER}.tar.gz" \
    "https://github.com/opencv/opencv/archive/refs/tags/${VER}.tar.gz"

EXPECTED_SHA256="${OPENCV_SHA256:-}"
if [[ -z "${EXPECTED_SHA256}" && "${VER}" == "4.10.0" ]]; then
    EXPECTED_SHA256="b2171af5be6b26f7a06b1229948bbb2bdaa74fcf5cd097e0af6378fce50a6eb9"
fi
if [[ -n "${EXPECTED_SHA256}" ]]; then
    echo "${EXPECTED_SHA256}  opencv-${VER}.tar.gz" | sha256sum -c -
fi
tar -xzf "opencv-${VER}.tar.gz"

CMAKE_EXTRA=()
if command -v ninja >/dev/null 2>&1; then
    CMAKE_EXTRA+=(-G Ninja)
fi

cmake -B "${WORK_DIR}/build" -S "${WORK_DIR}/opencv-${VER}" "${CMAKE_EXTRA[@]}" \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_INSTALL_PREFIX="${INSTALL_DIR}" \
    -DCMAKE_INSTALL_LIBDIR=lib \
    -DCMAKE_POSITION_INDEPENDENT_CODE=ON \
    -DBUILD_SHARED_LIBS=OFF \
    -DBUILD_LIST=core,imgproc,imgcodecs \
    -DBUILD_ZLIB=OFF \
    -DBUILD_JPEG=ON -DWITH_JPEG=ON \
    -DBUILD_PNG=ON -DWITH_PNG=ON \
    -DBUILD_TIFF=ON -DWITH_TIFF=ON \
    -DBUILD_WEBP=ON -DWITH_WEBP=ON \
    -DWITH_GDAL=OFF -DWITH_IPP=OFF -DWITH_ITT=OFF -DWITH_ADE=OFF \
    -DWITH_PROTOBUF=OFF -DWITH_FFMPEG=OFF -DWITH_GSTREAMER=OFF \
    -DWITH_OPENEXR=OFF -DWITH_JASPER=OFF -DBUILD_OPENJPEG=ON -DWITH_OPENJPEG=ON \
    -DWITH_GTK=OFF -DWITH_QT=OFF -DWITH_V4L=OFF -DWITH_1394=OFF \
    -DWITH_CUDA=OFF -DWITH_OPENCL=OFF -DWITH_LAPACK=OFF -DWITH_EIGEN=OFF \
    -DWITH_TBB=OFF -DWITH_OPENMP=OFF \
    -DBUILD_TESTS=OFF -DBUILD_PERF_TESTS=OFF -DBUILD_EXAMPLES=OFF \
    -DBUILD_opencv_apps=OFF -DBUILD_DOCS=OFF -DOPENCV_GENERATE_PKGCONFIG=OFF

cmake --build "${WORK_DIR}/build" -j"$(nproc 2>/dev/null || echo 4)"
cmake --install "${WORK_DIR}/build"
rm -rf "${INSTALL_DIR}/share/opencv4/haarcascades" "${INSTALL_DIR}/share/opencv4/lbpcascades"
find "${INSTALL_DIR}" -maxdepth 4 -name "OpenCVConfig.cmake"
find "${INSTALL_DIR}" -name "*openjp2*.a" | grep -q .
du -sh "${INSTALL_DIR}"
