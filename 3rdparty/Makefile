LIBICONV_VERSION=1.11
ZLIB_VERSION=1.2.7
LIBXML2_VERSION=2.7.7
WV2_VERSION=0.2.3_patched_4
HTMLCXX_VERSION=0.85
PTHREADS_VERSION=2.9.1
KOREAN_CMAP_VERSION=1-2
JAPAN_CMAP_VERSION=1-6
GB_CMAP_VERSION=1-5
CNS_CMAP_VERSION=1-6
TO_UNICODE_CMAP_VERSION=20091116
LIBCHARSETDETECT_VERSION=1.0

ifneq (,$(filter $(ARCH),win32 win64))
	ifeq ($(ARCH),win32)
		LIBDIR = lib
	else
		LIBDIR = lib64
	endif
	CONFIG_ARGS =
	ARCH_FLAGS =
	WGET = wget
	WIN = 1
else
ifeq ($(ARCH),x86-linux)
	ARCH_FLAGS = -m32
	WGET = wget
	WIN=0
else
	UNAME = $(shell uname)
	ifeq ($(UNAME),Darwin)
		ARCH = i386-x86_64-macosx
		ifdef MACOSX_ARCH
			ARCH_FLAGS = -arch $(MACOSX_ARCH)
		else
			ARCH_FLAGS = -arch x86_64
		endif
		CONFIG_ARGS = --disable-dependency-tracking
		WGET = curl -O -L
		CC=/usr/local/bin/gcc-10
		CXX=/usr/local/bin/g++-10
	else
		UNAME_M = $(shell uname -m)
		CXX ?= g++
		ifeq ($(UNAME_M),x86_64)
			ARCH = x86_64-linux
			ARCH_FLAGS = -fPIC
		else ifeq ($(UNAME_M),aarch64)
			ARCH = aarch64-linux
			ARCH_FLAGS = -fPIC
		else ifeq ($(UNAME_M),arm64)
			ARCH = aarch64-linux
			ARCH_FLAGS = -fPIC
		else
			ARCH = x86-linux
			ARCH_FLAGS =
		endif
		WGET = wget
	endif
	WIN = 0
endif
endif

pwd = $(shell pwd)

MIRROR_BASE ?= https://github.com/lilucpp/doctotext/releases/download/v3rdparty-deps
SILVER_BASE ?= http://silvercoders.com/download/3rdparty

define download_dep
	@if [ ! -f $(1) ]; then \
		echo "Downloading $(1)..."; \
		curl -s -f -L -A "Mozilla/5.0 (X11; Linux x86_64)" --retry 2 "$(MIRROR_BASE)/$(1)" -o $(1) || \
		curl -s -f -L -A "Mozilla/5.0 (X11; Linux x86_64)" --retry 2 "$(SILVER_BASE)/$(1)" -o $(1) || \
		wget -q --user-agent="Mozilla/5.0 (X11; Linux x86_64)" "$(SILVER_BASE)/$(1)" || \
		(echo "Error: Failed to download $(1) from all sources!" && exit 1); \
	fi
endef

ifeq ($(WIN),1)

ifeq ($(ARCH),win32)
	CC ?= gcc
else
	CC ?= gcc
endif

pthreads: pthreads-$(PTHREADS_VERSION)-$(ARCH).tar.bz2 pthreads-$(PTHREADS_VERSION)-$(ARCH).tar.bz2.sha1
	if [ -f pthreads-$(PTHREADS_VERSION)-$(ARCH).tar.bz2.sha1 ]; then sha1sum -c pthreads-$(PTHREADS_VERSION)-$(ARCH).tar.bz2.sha1 || true; fi
	tar -xjvf pthreads-$(PTHREADS_VERSION)-$(ARCH).tar.bz2
	touch pthreads
	
pthreads-$(PTHREADS_VERSION)-$(ARCH).tar.bz2:
	$(call download_dep,$@)
pthreads-$(PTHREADS_VERSION)-$(ARCH).tar.bz2.sha1:
	$(call download_dep,$@)

libiconv: libiconv-$(LIBICONV_VERSION)-$(ARCH).tar.bz2 libiconv-$(LIBICONV_VERSION)-$(ARCH).tar.bz2.sha1
	if [ -f libiconv-$(LIBICONV_VERSION)-$(ARCH).tar.bz2.sha1 ]; then sha1sum -c libiconv-$(LIBICONV_VERSION)-$(ARCH).tar.bz2.sha1 || true; fi
	tar -xjvf libiconv-$(LIBICONV_VERSION)-$(ARCH).tar.bz2
	touch libiconv

libiconv-$(LIBICONV_VERSION)-$(ARCH).tar.bz2:
	$(call download_dep,$@)
libiconv-$(LIBICONV_VERSION)-$(ARCH).tar.bz2.sha1:
	$(call download_dep,$@)

zlib: zlib-$(ZLIB_VERSION)-$(ARCH).tar.bz2 zlib-$(ZLIB_VERSION)-$(ARCH).tar.bz2.sha1
	if [ -f zlib-$(ZLIB_VERSION)-$(ARCH).tar.bz2.sha1 ]; then sha1sum -c zlib-$(ZLIB_VERSION)-$(ARCH).tar.bz2.sha1 || true; fi
	tar -xjvf zlib-$(ZLIB_VERSION)-$(ARCH).tar.bz2
	touch zlib

zlib-$(ZLIB_VERSION)-$(ARCH).tar.bz2:
	$(call download_dep,$@)
zlib-$(ZLIB_VERSION)-$(ARCH).tar.bz2.sha1:
	$(call download_dep,$@)

libxml2: libxml2-$(LIBXML2_VERSION)-$(ARCH).tar.bz2 libxml2-$(LIBXML2_VERSION)-$(ARCH).tar.bz2.sha1
	if [ -f libxml2-$(LIBXML2_VERSION)-$(ARCH).tar.bz2.sha1 ]; then sha1sum -c libxml2-$(LIBXML2_VERSION)-$(ARCH).tar.bz2.sha1 || true; fi
	tar -xjvf libxml2-$(LIBXML2_VERSION)-$(ARCH).tar.bz2
	touch libxml2

libxml2-$(LIBXML2_VERSION)-$(ARCH).tar.bz2:
	$(call download_dep,$@)
libxml2-$(LIBXML2_VERSION)-$(ARCH).tar.bz2.sha1:
	$(call download_dep,$@)

endif

ifeq ($(ARCH),aarch64-linux)

wv2:
	@echo "Using pre-configured wv2 for aarch64"
	touch wv2

htmlcxx:
	@echo "Using pre-configured htmlcxx for aarch64"
	mkdir -p htmlcxx/include htmlcxx/lib
	touch htmlcxx

libcharsetdetect:
	@echo "Using pre-configured libcharsetdetect for aarch64"
	touch libcharsetdetect

else

ifeq ($(WIN),1)
ifneq ($(USE_PREBUILT_WIN_DEPS),1)

WIN_TOOL_ENV = \
	$(if $(filter-out default,$(origin CC)),CC="$(CC)",) \
	$(if $(filter-out default,$(origin CXX)),CXX="$(CXX)",) \
	$(if $(filter-out default,$(origin AR)),AR="$(AR)",) \
	$(if $(filter-out default,$(origin RANLIB)),RANLIB="$(RANLIB)",)

wv2: libiconv
	ARCH=$(ARCH) $(WIN_TOOL_ENV) ../scripts/build_3rdparty_win.sh --only=wv2

htmlcxx: libiconv
	ARCH=$(ARCH) $(WIN_TOOL_ENV) ../scripts/build_3rdparty_win.sh --only=htmlcxx

libcharsetdetect:
	ARCH=$(ARCH) $(WIN_TOOL_ENV) ../scripts/build_3rdparty_win.sh --only=libcharsetdetect

else
wv2_deps = libiconv

wv2: $(wv2_deps) wv2-$(WV2_VERSION)-$(ARCH).tar.bz2 wv2-$(WV2_VERSION)-$(ARCH).tar.bz2.sha1 wv2-$(WV2_VERSION)-private_headers.tar.bz2 wv2-$(WV2_VERSION)-private_headers.tar.bz2.sha1
	if [ -f wv2-$(WV2_VERSION)-$(ARCH).tar.bz2.sha1 ]; then sha1sum -c wv2-$(WV2_VERSION)-$(ARCH).tar.bz2.sha1 || true; fi
	tar -xjvf wv2-$(WV2_VERSION)-$(ARCH).tar.bz2
	if [ -f wv2-$(WV2_VERSION)-private_headers.tar.bz2.sha1 ]; then sha1sum -c wv2-$(WV2_VERSION)-private_headers.tar.bz2.sha1 || true; fi
	tar -xjvf wv2-$(WV2_VERSION)-private_headers.tar.bz2
	mv wv2-$(WV2_VERSION)-private_headers/*.h wv2/include/wv2/
	rm -rf wv2-$(WV2_VERSION)-private_headers
	touch wv2

wv2-$(WV2_VERSION)-$(ARCH).tar.bz2:
	$(call download_dep,$@)
wv2-$(WV2_VERSION)-$(ARCH).tar.bz2.sha1:
	$(call download_dep,$@)

wv2-$(WV2_VERSION)-private_headers.tar.bz2:
	$(call download_dep,$@)
wv2-$(WV2_VERSION)-private_headers.tar.bz2.sha1:
	$(call download_dep,$@)

htmlcxx: htmlcxx-$(HTMLCXX_VERSION)-$(ARCH).tar.bz2 htmlcxx-$(HTMLCXX_VERSION)-$(ARCH).tar.bz2.sha1
	if [ -f htmlcxx-$(HTMLCXX_VERSION)-$(ARCH).tar.bz2.sha1 ]; then sha1sum -c htmlcxx-$(HTMLCXX_VERSION)-$(ARCH).tar.bz2.sha1 || true; fi
	tar -xjvf htmlcxx-$(HTMLCXX_VERSION)-$(ARCH).tar.bz2
	touch htmlcxx

htmlcxx-$(HTMLCXX_VERSION)-$(ARCH).tar.bz2:
	$(call download_dep,$@)
htmlcxx-$(HTMLCXX_VERSION)-$(ARCH).tar.bz2.sha1:
	$(call download_dep,$@)

libcharsetdetect: libcharsetdetect-$(LIBCHARSETDETECT_VERSION)-$(ARCH).tar.bz2 libcharsetdetect-$(LIBCHARSETDETECT_VERSION)-$(ARCH).tar.bz2.sha1
	if [ -f libcharsetdetect-$(LIBCHARSETDETECT_VERSION)-$(ARCH).tar.bz2.sha1 ]; then sha1sum -c libcharsetdetect-$(LIBCHARSETDETECT_VERSION)-$(ARCH).tar.bz2.sha1 || true; fi
	tar -xjvf libcharsetdetect-$(LIBCHARSETDETECT_VERSION)-$(ARCH).tar.bz2
	touch libcharsetdetect

libcharsetdetect-$(LIBCHARSETDETECT_VERSION)-$(ARCH).tar.bz2:
	$(call download_dep,$@)
libcharsetdetect-$(LIBCHARSETDETECT_VERSION)-$(ARCH).tar.bz2.sha1:
	$(call download_dep,$@)
endif
else

wv2_deps =

wv2: $(wv2_deps) wv2-$(WV2_VERSION)-$(ARCH).tar.bz2 wv2-$(WV2_VERSION)-$(ARCH).tar.bz2.sha1 wv2-$(WV2_VERSION)-private_headers.tar.bz2 wv2-$(WV2_VERSION)-private_headers.tar.bz2.sha1
	if [ -f wv2-$(WV2_VERSION)-$(ARCH).tar.bz2.sha1 ]; then sha1sum -c wv2-$(WV2_VERSION)-$(ARCH).tar.bz2.sha1 || true; fi
	tar -xjvf wv2-$(WV2_VERSION)-$(ARCH).tar.bz2
	if [ -f wv2-$(WV2_VERSION)-private_headers.tar.bz2.sha1 ]; then sha1sum -c wv2-$(WV2_VERSION)-private_headers.tar.bz2.sha1 || true; fi
	tar -xjvf wv2-$(WV2_VERSION)-private_headers.tar.bz2
	mv wv2-$(WV2_VERSION)-private_headers/*.h wv2/include/wv2/
	rm -rf wv2-$(WV2_VERSION)-private_headers
	touch wv2

wv2-$(WV2_VERSION)-$(ARCH).tar.bz2:
	$(call download_dep,$@)
wv2-$(WV2_VERSION)-$(ARCH).tar.bz2.sha1:
	$(call download_dep,$@)

wv2-$(WV2_VERSION)-private_headers.tar.bz2:
	$(call download_dep,$@)
wv2-$(WV2_VERSION)-private_headers.tar.bz2.sha1:
	$(call download_dep,$@)

htmlcxx: htmlcxx-$(HTMLCXX_VERSION)-$(ARCH).tar.bz2 htmlcxx-$(HTMLCXX_VERSION)-$(ARCH).tar.bz2.sha1
	if [ -f htmlcxx-$(HTMLCXX_VERSION)-$(ARCH).tar.bz2.sha1 ]; then sha1sum -c htmlcxx-$(HTMLCXX_VERSION)-$(ARCH).tar.bz2.sha1 || true; fi
	tar -xjvf htmlcxx-$(HTMLCXX_VERSION)-$(ARCH).tar.bz2
	touch htmlcxx

htmlcxx-$(HTMLCXX_VERSION)-$(ARCH).tar.bz2:
	$(call download_dep,$@)
htmlcxx-$(HTMLCXX_VERSION)-$(ARCH).tar.bz2.sha1:
	$(call download_dep,$@)
	
libcharsetdetect: libcharsetdetect-$(LIBCHARSETDETECT_VERSION)-$(ARCH).tar.bz2 libcharsetdetect-$(LIBCHARSETDETECT_VERSION)-$(ARCH).tar.bz2.sha1
	if [ -f libcharsetdetect-$(LIBCHARSETDETECT_VERSION)-$(ARCH).tar.bz2.sha1 ]; then sha1sum -c libcharsetdetect-$(LIBCHARSETDETECT_VERSION)-$(ARCH).tar.bz2.sha1 || true; fi
	tar -xjvf libcharsetdetect-$(LIBCHARSETDETECT_VERSION)-$(ARCH).tar.bz2
	touch libcharsetdetect
	
libcharsetdetect-$(LIBCHARSETDETECT_VERSION)-$(ARCH).tar.bz2:
	$(call download_dep,$@)
libcharsetdetect-$(LIBCHARSETDETECT_VERSION)-$(ARCH).tar.bz2.sha1:
	$(call download_dep,$@)

endif
endif

unzip: unzip101e/unzip.o

jbig2dec: jbig2dec/libjbig2dec.a

jbig2dec/libjbig2dec.a:
	cd jbig2dec && $(MAKE) CC="$(CC)" CFLAGS="$(ARCH_FLAGS) -O2 -std=gnu89"

poppler_ccitt: poppler_ccitt/libpoppler_ccitt.a

poppler_ccitt/libpoppler_ccitt.a:
	cd poppler_ccitt && $(MAKE) CXX="$(CXX)" CXXFLAGS="$(ARCH_FLAGS) -O2 -std=c++14"

.PHONY: jbig2dec poppler_ccitt poppler_decrypt gmssl_lite snappy mimetic mimetic_src clean

poppler_decrypt: poppler_decrypt/libpoppler_decrypt.a

poppler_decrypt/libpoppler_decrypt.a: poppler_decrypt/poppler_decrypt.cpp poppler_decrypt/poppler_decrypt.h poppler_decrypt/Makefile
	cd poppler_decrypt && $(MAKE) CXX="$(CXX)" CXXFLAGS="$(ARCH_FLAGS) -O2 -std=c++14"

SNAPPY_ABI_FLAGS = $(if $(filter aarch64-linux,$(ARCH)),,-D_GLIBCXX_USE_CXX11_ABI=0)

snappy: snappy/libsnappy.a

snappy/libsnappy.a: snappy/snappy.cc snappy/snappy-sinksource.cc snappy/snappy-stubs-internal.cc snappy/Makefile snappy/snappy-stubs-public.h
	cd snappy && $(MAKE) CXX="$(CXX)" CXXFLAGS="$(ARCH_FLAGS) -O2 -std=c++14 $(SNAPPY_ABI_FLAGS)"

mimetic: mimetic_src/libmimetic.a

mimetic_src: mimetic_src/libmimetic.a

MIMETIC_SRCS := $(wildcard mimetic_src/mimetic/*.cxx mimetic_src/mimetic/*.h mimetic_src/mimetic/*/*.cxx mimetic_src/mimetic/*/*.h)

mimetic_src/libmimetic.a: mimetic_src/Makefile $(MIMETIC_SRCS)
	cd mimetic_src && $(MAKE) CXX="$(CXX)" AR="$(AR)" CXXFLAGS="$(ARCH_FLAGS) -O2 -std=c++14 $(SNAPPY_ABI_FLAGS)"

gmssl_lite: gmssl_lite/libgmssl_lite.a

gmssl_lite/libgmssl_lite.a: gmssl_lite/Makefile gmssl_lite/src/*.c gmssl_lite/include/gmssl/*.h
	cd gmssl_lite && $(MAKE) CC="$(CC)" AR="$(AR)" CFLAGS="$(ARCH_FLAGS) -O2 -std=gnu99"

ifeq ($(WIN),1)
unzip101e/unzip.o: zlib unzip101e/.unpacked
	cd unzip101e && $(MAKE) CC=$(CC) CFLAGS="-O2 -std=gnu89 -w -I../zlib/include" unzip.o ioapi.o iowin32.o
else
unzip101e/unzip.o: unzip101e/.unpacked
	cd unzip101e && $(MAKE) CC=$(CC) CFLAGS="$(ARCH_FLAGS) -O2 -std=gnu89 -w" unzip.o ioapi.o
endif

unzip101e/.unpacked: unzip101e.zip
	unzip -o -d unzip101e unzip101e.zip
	touch unzip101e/.unpacked

unzip101e.zip:
	@if [ ! -f unzip101e.zip ]; then \
		echo "Downloading unzip101e.zip..."; \
		curl -s -f -L -A "Mozilla/5.0" --retry 2 "$(MIRROR_BASE)/unzip101e.zip" -o unzip101e.zip || \
		curl -s -f -L -A "Mozilla/5.0" --retry 2 "http://www.winimage.com/zLibDll/unzip101e.zip" -o unzip101e.zip || \
		wget -q "http://www.winimage.com/zLibDll/unzip101e.zip"; \
	fi
	
cmapresources_korean$(KOREAN_CMAP_VERSION).tar.z:
	$(WGET) http://downloads.sourceforge.net/project/cmap.adobe/cmapresources_korean$(KOREAN_CMAP_VERSION).tar.z
	
cmapresources_japan$(JAPAN_CMAP_VERSION).tar.z:
	$(WGET) http://downloads.sourceforge.net/project/cmap.adobe/cmapresources_japan$(JAPAN_CMAP_VERSION).tar.z
	
cmapresources_gb$(GB_CMAP_VERSION).tar.z:
	$(WGET) http://downloads.sourceforge.net/project/cmap.adobe/cmapresources_gb$(GB_CMAP_VERSION).tar.z
	
cmapresources_cns$(CNS_CMAP_VERSION).tar.z:
	$(WGET) http://downloads.sourceforge.net/project/cmap.adobe/cmapresources_cns$(CNS_CMAP_VERSION).tar.z
	
mappingresources4pdf_2unicode_$(TO_UNICODE_CMAP_VERSION).tar.Z:
	$(WGET) http://downloads.sourceforge.net/project/mapping-for-pdf.adobe/mappingresources4pdf_2unicode_$(TO_UNICODE_CMAP_VERSION).tar.Z
	
aj16: cmapresources_japan$(JAPAN_CMAP_VERSION).tar.z
	echo "9467d7ed73c16856d2a49b5897fc5ea477f3a111  cmapresources_japan$(JAPAN_CMAP_VERSION).tar.z" | sha1sum -c -
	tar -xvf cmapresources_japan$(JAPAN_CMAP_VERSION).tar.z
	touch aj16

ak12: cmapresources_korean$(KOREAN_CMAP_VERSION).tar.z
	echo "e4e36995cff0331d8bd5ad00c1c1453c24ab4c07  cmapresources_korean$(KOREAN_CMAP_VERSION).tar.z" | sha1sum -c -
	tar -xvf cmapresources_korean1-2.tar.z
	touch ak12
	
ag15: cmapresources_gb$(GB_CMAP_VERSION).tar.z
	echo "56e6cbd9e053185f9e00118e54fd5159ca118b39  cmapresources_gb$(GB_CMAP_VERSION).tar.z" | sha1sum -c -
	tar -xvf cmapresources_gb$(GB_CMAP_VERSION).tar.z
	touch ag15
	
ac16: cmapresources_cns$(CNS_CMAP_VERSION).tar.z
	echo "80c92cc904c9189cb9611741b913ffd22bcd4036  cmapresources_cns$(CNS_CMAP_VERSION).tar.z" | sha1sum -c -
	tar -xvf cmapresources_cns$(CNS_CMAP_VERSION).tar.z
	touch ac16
	
ToUnicode: mappingresources4pdf_2unicode_$(TO_UNICODE_CMAP_VERSION).tar.Z
	echo "aaf44cb1e5dd2043c932e641b0e41432aee2ca0d  mappingresources4pdf_2unicode_$(TO_UNICODE_CMAP_VERSION).tar.Z" | sha1sum -c -
	tar -xvf mappingresources4pdf_2unicode_$(TO_UNICODE_CMAP_VERSION).tar.Z
	touch ToUnicode
	

clean:
	rm -rf ToUnicode
	rm -rf ac16
	rm -rf ag15
	rm -rf ak12
	rm -rf aj16
	rm -rf libiconv
	rm -rf pthreads
	rm -rf zlib
	rm -rf libxml2
	rm -rf htmlcxx
	rm -rf unzip101e
	rm -rf wv2
	rm -rf libcharsetdetect
	rm -rf mimetic
	$(MAKE) -C mimetic_src clean
	$(MAKE) -C jbig2dec clean
	$(MAKE) -C poppler_ccitt clean
	$(MAKE) -C poppler_decrypt clean
	$(MAKE) -C gmssl_lite clean
	$(MAKE) -C snappy clean
