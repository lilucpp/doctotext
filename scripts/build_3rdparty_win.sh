#!/usr/bin/env bash
set -euo pipefail

# Build Windows (win32 / win64) C++ third-party static libraries
# (libcharsetdetect, wv2, htmlcxx) from source using the active MinGW toolchain.
# This avoids ABI/calling-convention (__cdecl vs __thiscall) and SJLJ mismatch
# bugs present in the legacy 2012-2014 prebuilt -win32/-win64 archives.

ARCH="${ARCH:-win32}"
ONLY="all"
for arg in "$@"; do
    case "${arg}" in
        --arch=*) ARCH="${arg#*=}" ;;
        --only=*) ONLY="${arg#*=}" ;;
        win32|win64) ARCH="${arg}" ;;
        *)
            echo "Unknown argument: ${arg}" >&2
            echo "Usage: $0 [--arch=win32|win64] [--only=all|libcharsetdetect|wv2|htmlcxx]" >&2
            exit 1
            ;;
    esac
done

case "${ARCH}" in
    win32)
        LIBDIR="lib"
        SIZEOF_VOID_P=4
        HOST_TRIPLET="i686-w64-mingw32"
        ARCH_PATTERN='i[3-6]86.*mingw32'
        ;;
    win64)
        LIBDIR="lib64"
        SIZEOF_VOID_P=8
        HOST_TRIPLET="x86_64-w64-mingw32"
        ARCH_PATTERN='x86_64.*mingw32'
        ;;
    *)
        echo "Unsupported ARCH=${ARCH}; expected win32 or win64" >&2
        exit 1
        ;;
esac

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"
JOBS="${JOBS:-$(nproc 2>/dev/null || echo 4)}"
MAKE_BIN="${MAKE:-make}"
MIRROR_BASE="${MIRROR_BASE:-https://github.com/lilucpp/doctotext/releases/download/v3rdparty-deps}"

resolve_tool() {
    local current="$1"
    local native_name="$2"
    local cross_name="${HOST_TRIPLET}-${native_name}"
    if [[ -n "${current}" ]] && command -v "${current}" >/dev/null 2>&1; then
        case "${native_name}" in
            gcc|g++)
                if "${current}" -dumpmachine 2>/dev/null | grep -qE "${ARCH_PATTERN}"; then
                    command -v "${current}"
                    return 0
                fi
                ;;
            *)
                if [[ "${current}" != "${native_name}" ]] || (command -v g++ >/dev/null 2>&1 && g++ -dumpmachine 2>/dev/null | grep -qE "${ARCH_PATTERN}"); then
                    command -v "${current}"
                    return 0
                fi
                ;;
        esac
    fi
    if command -v g++ >/dev/null 2>&1 && g++ -dumpmachine 2>/dev/null | grep -qE "${ARCH_PATTERN}"; then
        command -v "${native_name}"
        return 0
    fi
    if command -v "${cross_name}" >/dev/null 2>&1; then
        command -v "${cross_name}"
        return 0
    fi
    echo "Error: cannot find ${native_name} or ${cross_name} for ARCH=${ARCH}" >&2
    exit 1
}

to_native_path() {
    local p="$1"
    if command -v cygpath >/dev/null 2>&1; then
        cygpath -m "${p}"
    else
        echo "${p}"
    fi
}

resolve_cmake_tool() {
    local p="$1"
    if [[ "${p}" != *.exe && -f "${p}.exe" ]]; then
        p="${p}.exe"
    fi
    to_native_path "${p}"
}

CC_BIN="$(resolve_tool "${CC:-}" gcc)"
CXX_BIN="$(resolve_tool "${CXX:-}" g++)"
AR_BIN="$(resolve_tool "${AR:-}" ar)"
RANLIB_BIN="$(resolve_tool "${RANLIB:-}" ranlib)"
NM_BIN="$(command -v "${HOST_TRIPLET}-nm" 2>/dev/null || command -v nm 2>/dev/null || true)"

echo "=== Building Windows (${ARCH}) 3rdparty C++ libs ==="
echo "CC=${CC_BIN} CXX=${CXX_BIN} AR=${AR_BIN}"

ensure_libiconv() {
    if [[ ! -f "${REPO_ROOT}/3rdparty/libiconv/include/iconv.h" ]]; then
        ARCH="${ARCH}" "${MAKE_BIN}" -C "${REPO_ROOT}/3rdparty" libiconv
    fi
}

fetch_url() {
    curl -s -f -L -A "Mozilla/5.0" --retry 2 "$1" -o "$2"
}

TMP_ROOT="$(mktemp -d "${TMPDIR:-/tmp}/doctotext-${ARCH}-deps.XXXXXX")"
cleanup() { rm -rf "${TMP_ROOT}"; }
trap cleanup EXIT

build_libcharsetdetect() {
    echo "=== Building libcharsetdetect (${ARCH}) ==="
    local csd_tgz="${TMP_ROOT}/libcharsetdetect-1.0-src.tar.gz"
    if fetch_url "${MIRROR_BASE}/libcharsetdetect-1.0-src.tar.gz" "${csd_tgz}"; then
        mkdir -p "${TMP_ROOT}/libcharsetdetect"
        tar -xzf "${csd_tgz}" --strip-components=1 -C "${TMP_ROOT}/libcharsetdetect"
    else
        git clone --depth 1 https://github.com/batterseapower/libcharsetdetect.git "${TMP_ROOT}/libcharsetdetect"
    fi
    local csd_src_native
    local csd_bld_native
    csd_src_native="$(to_native_path "${TMP_ROOT}/libcharsetdetect")"
    csd_bld_native="$(to_native_path "${TMP_ROOT}/libcharsetdetect/build")"
    local cmake_args=(
        -S "${csd_src_native}"
        -B "${csd_bld_native}"
        -DCMAKE_POLICY_VERSION_MINIMUM=3.5
        -DCMAKE_C_COMPILER="$(resolve_cmake_tool "${CC_BIN}")"
        -DCMAKE_CXX_COMPILER="$(resolve_cmake_tool "${CXX_BIN}")"
        -DCMAKE_AR="$(resolve_cmake_tool "${AR_BIN}")"
        -DCMAKE_RANLIB="$(resolve_cmake_tool "${RANLIB_BIN}")"
        -DCMAKE_C_FLAGS="-O2 -DWIN32"
        -DCMAKE_CXX_FLAGS="-O2 -std=gnu++14 -D_GLIBCXX_USE_CXX11_ABI=0 -DWIN32"
    )
    if ! uname -s | grep -qiE 'mingw|msys|cygwin'; then
        cmake_args+=(-DCMAKE_SYSTEM_NAME=Windows)
    fi
    if command -v ninja >/dev/null 2>&1; then
        cmake_args+=(-G Ninja)
    elif uname -s | grep -qiE 'mingw|msys'; then
        cmake_args+=(-G "MSYS Makefiles")
    fi
    cmake "${cmake_args[@]}"
    cmake --build "${csd_bld_native}" -j"${JOBS}"

    local lib_file
    lib_file="$(find "${TMP_ROOT}/libcharsetdetect/build" -name "libcharsetdetect.a" | head -n 1)"
    if [[ -z "${lib_file}" ]]; then
        echo "Error: libcharsetdetect.a was not produced" >&2
        exit 1
    fi
    rm -rf "${REPO_ROOT}/3rdparty/libcharsetdetect"
    mkdir -p "${REPO_ROOT}/3rdparty/libcharsetdetect/include" "${REPO_ROOT}/3rdparty/libcharsetdetect/lib"
    cp "${TMP_ROOT}/libcharsetdetect/charsetdetect.h" "${REPO_ROOT}/3rdparty/libcharsetdetect/include/"
    cp "${lib_file}" "${REPO_ROOT}/3rdparty/libcharsetdetect/lib/libcharsetdetect.a"
    touch "${REPO_ROOT}/3rdparty/libcharsetdetect"
}

build_wv2() {
    ensure_libiconv
    local iconv_inc
    iconv_inc="$(to_native_path "${REPO_ROOT}/3rdparty/libiconv/include")"
    echo "=== Building wv2 (${ARCH}) ==="
    local wv2_tgz="${TMP_ROOT}/wv2-0.2.3_patched_4-src.tar.gz"
    if fetch_url "${MIRROR_BASE}/wv2-0.2.3_patched_4-src.tar.gz" "${wv2_tgz}"; then
        mkdir -p "${TMP_ROOT}/wv2"
        tar -xzf "${wv2_tgz}" --strip-components=1 -C "${TMP_ROOT}/wv2"
    else
        git clone https://github.com/TidyHuang/WV2.git "${TMP_ROOT}/wv2"
        (
            cd "${TMP_ROOT}/wv2"
            # Commit 89443c8 ("bypass 2000 series") introduces a fatal UAF/double-free in setupParser().
            git -c user.name=ci -c user.email=ci@localhost revert --no-commit 89443c8641f737da0e6c18d7db3602a38bdd88e0
        )
    fi

    local iconv_const=1
    if "${CXX_BIN}" -x c++ -c - -I"${iconv_inc}" -o "${TMP_ROOT}/iconv_probe.o" >/dev/null 2>&1 << 'EOF'
#include <iconv.h>
void f(iconv_t h, const char* in, size_t ib, char* out, size_t ob) {
    iconv(h, const_cast<char**>(&in), &ib, &out, &ob);
}
EOF
    then
        iconv_const=0
    fi

    cat > "${TMP_ROOT}/wv2/config.h" << EOF
#ifndef LIBWV2_CONFIG_H
#define LIBWV2_CONFIG_H
#define HAVE_ERRNO_H 1
#define HAVE_FLOAT_H 1
#define HAVE_FUNC__FINITE 1
#define HAVE_ICONV_H 1
#define HAVE_INTTYPES_H 1
#define HAVE_MATH_H 1
#define HAVE_MEMORY_H 1
#define HAVE_STDINT_H 1
#define HAVE_STDLIB_H 1
#define HAVE_STRINGS_H 1
#define HAVE_STRING_H 1
#define HAVE_SYS_STAT_H 1
#define HAVE_SYS_TYPES_H 1
#define HAVE_UNISTD_H 1
#define ICONV_REQUIRES_CONST ${iconv_const}
#define PACKAGE "wv2"
#define VERSION "0.2.3"
#define SIZEOF_CHAR 1
#define SIZEOF_SHORT 2
#define SIZEOF_INT 4
#define SIZEOF_LONG 4
#define SIZEOF_VOID_P ${SIZEOF_VOID_P}
#define STDC_HEADERS 1
#if ICONV_REQUIRES_CONST
#define ICONV_CONST const
#else
#define ICONV_CONST
#endif
#endif
EOF

    # Fix size_t overload ambiguity in wvlog on LLP64 Windows (win64).
    sed -i 's/<< outputLen/<< static_cast<unsigned long>(outputLen)/g' "${TMP_ROOT}/wv2/src/textconverter.cpp"

    cat > "${TMP_ROOT}/wv2/src/Makefile.doctotext" << EOF
CXX := ${CXX_BIN}
CC := ${CC_BIN}
AR := ${AR_BIN}
CXXFLAGS := -O2 -DNDEBUG -std=gnu++14 -D_GLIBCXX_USE_CXX11_ABI=0 -Wno-deprecated-declarations -DHAVE_CONFIG_H -DPACKAGE=\"wv2\" -DVERSION=\"0.2.3\" -I.. -I. -I../include -I'${iconv_inc}'
CFLAGS := -O2 -DNDEBUG -DHAVE_CONFIG_H -I.. -I.

CPP_SRCS := olestream.cpp word97_generated.cpp word97_helper.cpp word95_helper.cpp \
	word_helper.cpp word95_generated.cpp convert.cpp global.cpp \
	parser.cpp parser9x.cpp parser95.cpp parser97.cpp parserfactory.cpp \
	ustring.cpp textconverter.cpp styles.cpp handlers.cpp \
	properties97.cpp fonts.cpp lists.cpp paragraphproperties.cpp \
	headers.cpp headers95.cpp headers97.cpp footnotes97.cpp functor.cpp \
	functordata.cpp associatedstrings.cpp fields.cpp utilities.cpp wvlog.cpp

OBJS := \$(patsubst %.cpp,obj/%.o,\$(CPP_SRCS)) obj/crc32.o

all: libwv2.a

obj:
	mkdir -p obj

obj/%.o: %.cpp | obj
	\$(CXX) \$(CXXFLAGS) -c \$< -o \$@

obj/crc32.o: crc32.c | obj
	\$(CC) \$(CFLAGS) -c \$< -o \$@

libwv2.a: \$(OBJS)
	\$(AR) rcs \$@ \$^
EOF

    "${MAKE_BIN}" -C "${TMP_ROOT}/wv2/src" -f Makefile.doctotext -j"${JOBS}"

    rm -rf "${REPO_ROOT}/3rdparty/wv2"
    mkdir -p "${REPO_ROOT}/3rdparty/wv2/include/wv2" "${REPO_ROOT}/3rdparty/wv2/${LIBDIR}"
    cp "${TMP_ROOT}/wv2/src/"*.h "${REPO_ROOT}/3rdparty/wv2/include/wv2/"
    cp "${TMP_ROOT}/wv2/src/libwv2.a" "${REPO_ROOT}/3rdparty/wv2/${LIBDIR}/libwv2.a"
    touch "${REPO_ROOT}/3rdparty/wv2"
}

build_htmlcxx() {
    ensure_libiconv
    local iconv_inc
    iconv_inc="$(to_native_path "${REPO_ROOT}/3rdparty/libiconv/include")"
    echo "=== Building htmlcxx (${ARCH}) ==="
    local htmlcxx_tgz="${TMP_ROOT}/htmlcxx.tar.gz"
    if ! fetch_url "${MIRROR_BASE}/htmlcxx-0.85.tar.gz" "${htmlcxx_tgz}" && \
       ! fetch_url "https://downloads.sourceforge.net/project/htmlcxx/htmlcxx/0.85/htmlcxx-0.85.tar.gz" "${htmlcxx_tgz}" && \
       ! fetch_url "https://deb.debian.org/debian/pool/main/h/htmlcxx/htmlcxx_0.87.orig.tar.gz" "${htmlcxx_tgz}"; then
        echo "Error: Failed to download htmlcxx source tarball from all sources" >&2
        exit 1
    fi

    mkdir -p "${TMP_ROOT}/htmlcxx_src"
    tar -xzf "${htmlcxx_tgz}" -C "${TMP_ROOT}/htmlcxx_src"
    local html_dir
    html_dir="$(find "${TMP_ROOT}/htmlcxx_src" -maxdepth 2 -type d -name "html" | head -n 1)"
    if [[ -z "${html_dir}" ]]; then
        echo "Error: cannot locate html/ directory in htmlcxx archive" >&2
        exit 1
    fi

    # Handle both const char** (libiconv-1.11) and char** (POSIX/newer iconv) signatures cleanly.
    if ! grep -q "call_iconv" "${html_dir}/CharsetConverter.cc"; then
        awk '
        BEGIN { inserted = 0 }
        {
            gsub(/iconv\(mIconvDescriptor, const_cast<char\*\*>\(&inbuf\),/, "call_iconv(iconv, mIconvDescriptor, \\&inbuf,")
            print $0
            if (!inserted && $0 ~ /^using namespace htmlcxx;/) {
                print ""
                print "template <typename T>"
                print "static inline size_t call_iconv(size_t (*fn)(iconv_t, T*, size_t*, char**, size_t*),"
                print "                                iconv_t cd, const char** in, size_t* inl, char** out, size_t* outl)"
                print "{"
                print "    return fn(cd, const_cast<T*>(in), inl, out, outl);"
                print "}"
                inserted = 1
            }
        }' "${html_dir}/CharsetConverter.cc" > "${html_dir}/CharsetConverter.cc.tmp"
        mv "${html_dir}/CharsetConverter.cc.tmp" "${html_dir}/CharsetConverter.cc"
    fi

    cat > "${html_dir}/Makefile.doctotext" << EOF
CXX := ${CXX_BIN}
AR := ${AR_BIN}
CXXFLAGS := -O2 -std=gnu++14 -D_GLIBCXX_USE_CXX11_ABI=0 -Wno-deprecated -I'${iconv_inc}' -I.
SRCS := ParserSax.cc ParserDom.cc Extensions.cc CharsetConverter.cc Uri.cc Node.cc utils.cc
OBJS := \$(patsubst %.cc,obj/%.o,\$(SRCS))

all: libhtmlcxx.a

obj:
	mkdir -p obj

obj/%.o: %.cc | obj
	\$(CXX) \$(CXXFLAGS) -c \$< -o \$@

libhtmlcxx.a: \$(OBJS)
	\$(AR) rcs \$@ \$^
EOF

    "${MAKE_BIN}" -C "${html_dir}" -f Makefile.doctotext -j"${JOBS}"

    rm -rf "${REPO_ROOT}/3rdparty/htmlcxx"
    mkdir -p "${REPO_ROOT}/3rdparty/htmlcxx/include/htmlcxx/html" "${REPO_ROOT}/3rdparty/htmlcxx/${LIBDIR}"
    cp "${html_dir}/"*.h "${html_dir}/"*.tcc "${REPO_ROOT}/3rdparty/htmlcxx/include/htmlcxx/html/"
    cp "${html_dir}/libhtmlcxx.a" "${REPO_ROOT}/3rdparty/htmlcxx/${LIBDIR}/libhtmlcxx.a"
    touch "${REPO_ROOT}/3rdparty/htmlcxx"
}

verify_no_sjlj() {
    local lib_path="$1"
    if [[ -n "${NM_BIN}" && -f "${lib_path}" ]]; then
        if "${NM_BIN}" "${lib_path}" 2>/dev/null | grep -qE '_Unwind_SjLj_|__gxx_personality_sj0'; then
            echo "Error: ${lib_path} unexpectedly contains SJLJ unwind references!" >&2
            exit 1
        fi
    fi
}

case "${ONLY}" in
    all)
        build_libcharsetdetect
        build_wv2
        build_htmlcxx
        ;;
    libcharsetdetect)
        build_libcharsetdetect
        ;;
    wv2)
        build_wv2
        ;;
    htmlcxx)
        build_htmlcxx
        ;;
    *)
        echo "Unknown --only=${ONLY}" >&2
        exit 1
        ;;
esac

verify_no_sjlj "${REPO_ROOT}/3rdparty/libcharsetdetect/lib/libcharsetdetect.a"
verify_no_sjlj "${REPO_ROOT}/3rdparty/wv2/${LIBDIR}/libwv2.a"
verify_no_sjlj "${REPO_ROOT}/3rdparty/htmlcxx/${LIBDIR}/libhtmlcxx.a"
echo "=== Windows (${ARCH}) 3rdparty C++ libs built successfully ==="
