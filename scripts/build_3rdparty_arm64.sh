#!/usr/bin/env bash
set -euo pipefail

# Build ARM64 core third-party static PIC libraries (libcharsetdetect, wv2,
# htmlcxx, mimetic) so doctotext & libdoctotext.so remain self-contained without
# external mimetic/htmlcxx runtime shared libraries.
# Expects CWD to be the repository root inside the Ubuntu 20.04 Linux build environment.

JOBS="${JOBS:-$(nproc 2>/dev/null || echo 4)}"
REPO_ROOT="$(pwd)"
MIRROR_BASE="${MIRROR_BASE:-https://github.com/lilucpp/doctotext/releases/download/v3rdparty-deps}"
TMP_ROOT="$(mktemp -d /tmp/doctotext-arm64-deps.XXXXXX)"
cleanup() { rm -rf "${TMP_ROOT}"; }
trap cleanup EXIT

CSD_TGZ="${TMP_ROOT}/libcharsetdetect-1.0-src.tar.gz"
if curl -s -f -L -A "Mozilla/5.0" --retry 2 "${MIRROR_BASE}/libcharsetdetect-1.0-src.tar.gz" -o "${CSD_TGZ}"; then
    mkdir -p "${TMP_ROOT}/libcharsetdetect"
    tar -xzf "${CSD_TGZ}" --strip-components=1 -C "${TMP_ROOT}/libcharsetdetect"
else
    git clone --depth 1 https://github.com/batterseapower/libcharsetdetect.git "${TMP_ROOT}/libcharsetdetect"
fi
sed -i "s/defined(__x86_64__)/defined(__x86_64__) || defined(__aarch64__) || defined(__arm64__)/g" \
    "${TMP_ROOT}/libcharsetdetect/nspr-emu/prcpucfg_linux.h"
cmake -S "${TMP_ROOT}/libcharsetdetect" -B "${TMP_ROOT}/libcharsetdetect/build" -DCMAKE_POSITION_INDEPENDENT_CODE=ON
cmake --build "${TMP_ROOT}/libcharsetdetect/build" -j"${JOBS}"
rm -rf 3rdparty/libcharsetdetect 3rdparty/wv2
mkdir -p 3rdparty/libcharsetdetect/include 3rdparty/libcharsetdetect/lib
cp "${TMP_ROOT}/libcharsetdetect/charsetdetect.h" 3rdparty/libcharsetdetect/include/
find "${TMP_ROOT}/libcharsetdetect" -name "libcharsetdetect.*" -exec cp -a {} 3rdparty/libcharsetdetect/lib/ \;
touch 3rdparty/libcharsetdetect

WV2_TGZ="${TMP_ROOT}/wv2-0.2.3_patched_4-src.tar.gz"
if curl -s -f -L -A "Mozilla/5.0" --retry 2 "${MIRROR_BASE}/wv2-0.2.3_patched_4-src.tar.gz" -o "${WV2_TGZ}"; then
    mkdir -p "${TMP_ROOT}/wv2"
    tar -xzf "${WV2_TGZ}" --strip-components=1 -C "${TMP_ROOT}/wv2"
else
    git clone https://github.com/TidyHuang/WV2.git "${TMP_ROOT}/wv2"
    (
        cd "${TMP_ROOT}/wv2"
        # Commit 89443c8 ("bypass 2000 series") introduces a fatal UAF/double-free in setupParser().
        # Keep silvercoders patch 4 (b0eb397) + font init crash fix (65dcc91) by reverting 89443c8.
        git -c user.name=ci -c user.email=ci@localhost revert --no-commit 89443c8641f737da0e6c18d7db3602a38bdd88e0
    )
fi
(
    cd "${TMP_ROOT}/wv2"
    chmod +x configure
    cp -f /usr/share/misc/config.guess config.guess || true
    cp -f /usr/share/misc/config.sub config.sub || true
    sed -i "s/x86_64:Linux:\*:\*)/x86_64:Linux:\*:\* | aarch64:Linux:\*:\* | arm64:Linux:\*:\*)/g" config.guess || true
    sed -i "s/i\*86 | x86_64)/i*86 | x86_64 | aarch64 | arm64)/g" config.sub || true
    sed -i "s/| x86-\* | x86_64-\*/| x86-* | x86_64-* | aarch64-* | arm64-*/g" config.sub || true
    ./configure --enable-static --disable-shared CFLAGS="-fPIC -O2 -DNDEBUG" CXXFLAGS="-fPIC -O2 -DNDEBUG"
    make -j"${JOBS}"
)
mkdir -p 3rdparty/wv2/include/wv2 3rdparty/wv2/lib
cp -r "${TMP_ROOT}/wv2/src/wv2/"* 3rdparty/wv2/include/wv2/ || cp -r "${TMP_ROOT}/wv2/src/"*.h 3rdparty/wv2/include/wv2/ || true
cp "${TMP_ROOT}/wv2/src/.libs/libwv2.a" 3rdparty/wv2/lib/
curl -s -f -L "${MIRROR_BASE}/wv2-0.2.3_patched_4-private_headers.tar.bz2" | \
    tar -xj --strip-components=1 -C 3rdparty/wv2/include/wv2/ || true
touch 3rdparty/wv2

HTMLCXX_SRC_ROOT="${TMP_ROOT}/htmlcxx_src"
mkdir -p "${HTMLCXX_SRC_ROOT}"
HTMLCXX_TGZ="${TMP_ROOT}/htmlcxx.tar.gz"
if curl -s -f -L -A "Mozilla/5.0" --retry 2 "${MIRROR_BASE}/htmlcxx-0.85.tar.gz" -o "${HTMLCXX_TGZ}"; then
    tar -xzf "${HTMLCXX_TGZ}" -C "${HTMLCXX_SRC_ROOT}"
else
    if ! grep -v "canonical\.com" /etc/apt/sources.list 2>/dev/null | grep -q "^deb-src "; then
        sed -i '/canonical\.com/! s/^# *deb-src /deb-src /g' /etc/apt/sources.list
    fi
    APT_OPTS=(-o Acquire::Retries=3 -o Acquire::http::Timeout=20 -o Acquire::https::Timeout=20 -o Acquire::ForceIPv4=true)
    apt-get "${APT_OPTS[@]}" update -qq
    (
        cd "${HTMLCXX_SRC_ROOT}"
        apt-get "${APT_OPTS[@]}" source -qq htmlcxx
    )
fi

HTMLCXX_DIR="$(find "${HTMLCXX_SRC_ROOT}" -mindepth 1 -maxdepth 1 -type d -name "htmlcxx-*" | head -n 1)"
if [[ -z "${HTMLCXX_DIR}" ]]; then
    echo "Error: cannot locate extracted htmlcxx source directory" >&2
    exit 1
fi

(
    cd "${HTMLCXX_DIR}"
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
