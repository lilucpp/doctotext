#!/usr/bin/env bash
set -euo pipefail

# Build ARM64 core third-party static libraries (libcharsetdetect, wv2) and
# create marker directories for system-provided mimetic/htmlcxx headers/libs.
# Expects CWD to be the repository root inside the Linux arm64 build environment.

JOBS="${JOBS:-$(nproc 2>/dev/null || echo 4)}"
TMP_ROOT="$(mktemp -d /tmp/doctotext-arm64-deps.XXXXXX)"
cleanup() { rm -rf "${TMP_ROOT}"; }
trap cleanup EXIT

git clone --depth 1 https://github.com/batterseapower/libcharsetdetect.git "${TMP_ROOT}/libcharsetdetect"
sed -i "s/defined(__x86_64__)/defined(__x86_64__) || defined(__aarch64__) || defined(__arm64__)/g" \
    "${TMP_ROOT}/libcharsetdetect/nspr-emu/prcpucfg_linux.h"
cmake -S "${TMP_ROOT}/libcharsetdetect" -B "${TMP_ROOT}/libcharsetdetect/build" -DCMAKE_POSITION_INDEPENDENT_CODE=ON
cmake --build "${TMP_ROOT}/libcharsetdetect/build" -j"${JOBS}"
mkdir -p 3rdparty/libcharsetdetect/include 3rdparty/libcharsetdetect/lib
cp "${TMP_ROOT}/libcharsetdetect/charsetdetect.h" 3rdparty/libcharsetdetect/include/
find "${TMP_ROOT}/libcharsetdetect" -name "libcharsetdetect.*" -exec cp -a {} 3rdparty/libcharsetdetect/lib/ \;
touch 3rdparty/libcharsetdetect

git clone --depth 1 https://github.com/TidyHuang/WV2.git "${TMP_ROOT}/wv2"
(
    cd "${TMP_ROOT}/wv2"
    chmod +x configure
    cp -f /usr/share/misc/config.guess config.guess || true
    cp -f /usr/share/misc/config.sub config.sub || true
    sed -i "s/x86_64:Linux:\*:\*)/x86_64:Linux:\*:\* | aarch64:Linux:\*:\* | arm64:Linux:\*:\*)/g" config.guess || true
    sed -i "s/i\*86 | x86_64)/i*86 | x86_64 | aarch64 | arm64)/g" config.sub || true
    sed -i "s/| x86-\* | x86_64-\*/| x86-* | x86_64-* | aarch64-* | arm64-*/g" config.sub || true
    ./configure --enable-static --disable-shared CFLAGS="-fPIC" CXXFLAGS="-fPIC"
    make -j"${JOBS}"
)
mkdir -p 3rdparty/wv2/include/wv2 3rdparty/wv2/lib
cp -r "${TMP_ROOT}/wv2/src/wv2/"* 3rdparty/wv2/include/wv2/ || cp -r "${TMP_ROOT}/wv2/src/"*.h 3rdparty/wv2/include/wv2/ || true
cp "${TMP_ROOT}/wv2/src/.libs/libwv2.a" 3rdparty/wv2/lib/
curl -s -f -L https://github.com/lilucpp/doctotext/releases/download/v3rdparty-deps/wv2-0.2.3_patched_4-private_headers.tar.bz2 | \
    tar -xj --strip-components=1 -C 3rdparty/wv2/include/wv2/ || true
touch 3rdparty/wv2

mkdir -p 3rdparty/mimetic/include 3rdparty/mimetic/lib 3rdparty/htmlcxx/include 3rdparty/htmlcxx/lib
touch 3rdparty/mimetic 3rdparty/htmlcxx
