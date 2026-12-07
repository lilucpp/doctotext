#!/usr/bin/env bash
set -euo pipefail

# Build ARM64 core third-party static PIC libraries (libcharsetdetect, wv2,
# htmlcxx, mimetic) so doctotext & libdoctotext.so remain self-contained without
# external mimetic/htmlcxx runtime shared libraries.
# Expects CWD to be the repository root inside the Ubuntu 20.04 Linux build environment.

JOBS="${JOBS:-$(nproc 2>/dev/null || echo 4)}"
REPO_ROOT="$(pwd)"
TMP_ROOT="$(mktemp -d /tmp/doctotext-arm64-deps.XXXXXX)"
cleanup() { rm -rf "${TMP_ROOT}"; }
trap cleanup EXIT

git clone --depth 1 https://github.com/batterseapower/libcharsetdetect.git "${TMP_ROOT}/libcharsetdetect"
sed -i "s/defined(__x86_64__)/defined(__x86_64__) || defined(__aarch64__) || defined(__arm64__)/g" \
    "${TMP_ROOT}/libcharsetdetect/nspr-emu/prcpucfg_linux.h"
cmake -S "${TMP_ROOT}/libcharsetdetect" -B "${TMP_ROOT}/libcharsetdetect/build" -DCMAKE_POSITION_INDEPENDENT_CODE=ON
cmake --build "${TMP_ROOT}/libcharsetdetect/build" -j"${JOBS}"
rm -rf 3rdparty/libcharsetdetect 3rdparty/wv2
mkdir -p 3rdparty/libcharsetdetect/include 3rdparty/libcharsetdetect/lib
cp "${TMP_ROOT}/libcharsetdetect/charsetdetect.h" 3rdparty/libcharsetdetect/include/
find "${TMP_ROOT}/libcharsetdetect" -name "libcharsetdetect.*" -exec cp -a {} 3rdparty/libcharsetdetect/lib/ \;
touch 3rdparty/libcharsetdetect

git clone https://github.com/TidyHuang/WV2.git "${TMP_ROOT}/wv2"
(
    cd "${TMP_ROOT}/wv2"
    # Commit 89443c8 ("bypass 2000 series") introduces a fatal UAF/double-free in setupParser().
    # Keep silvercoders patch 4 (b0eb397) + font init crash fix (65dcc91) by reverting 89443c8.
    git revert --no-commit 89443c8641f737da0e6c18d7db3602a38bdd88e0
    chmod +x configure
    cp -f /usr/share/misc/config.guess config.guess || true
    cp -f /usr/share/misc/config.sub config.sub || true
    sed -i "s/x86_64:Linux:\*:\*)/x86_64:Linux:\*:\* | aarch64:Linux:\*:\* | arm64:Linux:\*:\*)/g" config.guess || true
    sed -i "s/i\*86 | x86_64)/i*86 | x86_64 | aarch64 | arm64)/g" config.sub || true
    sed -i "s/| x86-\* | x86_64-\*/| x86-* | x86_64-* | aarch64-* | arm64-*/g" config.sub || true
    ./configure --enable-static --disable-shared CFLAGS="-fPIC -O2" CXXFLAGS="-fPIC -O2"
    make -j"${JOBS}"
)
mkdir -p 3rdparty/wv2/include/wv2 3rdparty/wv2/lib
cp -r "${TMP_ROOT}/wv2/src/wv2/"* 3rdparty/wv2/include/wv2/ || cp -r "${TMP_ROOT}/wv2/src/"*.h 3rdparty/wv2/include/wv2/ || true
cp "${TMP_ROOT}/wv2/src/.libs/libwv2.a" 3rdparty/wv2/lib/
curl -s -f -L https://github.com/lilucpp/doctotext/releases/download/v3rdparty-deps/wv2-0.2.3_patched_4-private_headers.tar.bz2 | \
    tar -xj --strip-components=1 -C 3rdparty/wv2/include/wv2/ || true
touch 3rdparty/wv2

if ! grep -v "canonical\.com" /etc/apt/sources.list 2>/dev/null | grep -q "^deb-src "; then
    sed -i '/canonical\.com/! s/^# *deb-src /deb-src /g' /etc/apt/sources.list
fi
APT_OPTS=(-o Acquire::Retries=3 -o Acquire::http::Timeout=20 -o Acquire::https::Timeout=20 -o Acquire::ForceIPv4=true)
apt-get "${APT_OPTS[@]}" update -qq

(
    cd "${TMP_ROOT}"
    apt-get "${APT_OPTS[@]}" source -qq htmlcxx mimetic
)

(
    cd "${TMP_ROOT}"/htmlcxx-*
    autoreconf -fi
    cp -f /usr/share/misc/config.guess config.guess || true
    cp -f /usr/share/misc/config.sub config.sub || true
    ./configure \
        --prefix="${PWD}/install_out" \
        --enable-static \
        --disable-shared \
        CFLAGS="-fPIC -O2" \
        CXXFLAGS="-fPIC -O2"
    make -j"${JOBS}"
    make install
    rm -rf "${REPO_ROOT}/3rdparty/htmlcxx"
    mkdir -p "${REPO_ROOT}/3rdparty/htmlcxx/include" "${REPO_ROOT}/3rdparty/htmlcxx/lib"
    cp -r install_out/include/htmlcxx "${REPO_ROOT}/3rdparty/htmlcxx/include/"
    cp -a install_out/lib/*.a "${REPO_ROOT}/3rdparty/htmlcxx/lib/"
)
touch 3rdparty/htmlcxx

(
    cd "${TMP_ROOT}"/mimetic-*
    cp -f /usr/share/misc/config.guess config.guess || true
    cp -f /usr/share/misc/config.sub config.sub || true
    ./configure \
        --prefix="${PWD}/install_out" \
        --enable-static \
        --disable-shared \
        CFLAGS="-fPIC -O2" \
        CXXFLAGS="-fPIC -O2"
    make -j"${JOBS}"
    make install
    rm -rf "${REPO_ROOT}/3rdparty/mimetic"
    mkdir -p "${REPO_ROOT}/3rdparty/mimetic/include" "${REPO_ROOT}/3rdparty/mimetic/lib"
    cp -r install_out/include/mimetic "${REPO_ROOT}/3rdparty/mimetic/include/"
    cp -a install_out/lib/*.a "${REPO_ROOT}/3rdparty/mimetic/lib/"
)
touch 3rdparty/mimetic
