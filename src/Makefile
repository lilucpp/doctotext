CXXFLAGS = -O2 -std=c++14 -I../3rdparty/wv2/include -I../3rdparty/unzip101e -I../3rdparty/htmlcxx/include -I../3rdparty/jbig2dec -I../3rdparty/poppler_ccitt -I../3rdparty/poppler_decrypt -I../3rdparty/gmssl_lite/include -I../3rdparty/snappy
LDFLAGS = ../3rdparty/unzip101e/ioapi.o ../3rdparty/unzip101e/unzip.o ../3rdparty/jbig2dec/libjbig2dec.a ../3rdparty/poppler_ccitt/libpoppler_ccitt.a ../3rdparty/poppler_decrypt/libpoppler_decrypt.a ../3rdparty/gmssl_lite/libgmssl_lite.a ../3rdparty/snappy/libsnappy.a

COMMON_OBJECTS = data_stream.o doc_parser.o embedded_object_extractor.o entities.o exception.o list_style.o rtf_parser.o odf_ooxml_parser.o html_parser.o iwork_parser.o iwork_iwa_parser.o metadata.o misc.o xml_fixer.o doctotext_unzip.o \
	oshared.o pdf_parser.o plain_text_extractor.o ppt_parser.o xls_parser.o xlsb_parser.o thread_safe_ole_storage.o thread_safe_ole_stream_reader.o txt_parser.o \
	attachment.o eml_parser.o variant.o link.o odfxml_parser.o common_xml_document_parser.o xml_stream.o ofd_parser.o uof_parser.o xps_parser.o officexml_parser.o cebx_parser.o

ifneq (,$(filter $(ARCH),win32 win64))
COMMON_OBJECTS += sjlj_compat.o
endif

OBJECTS = doctotext.o $(COMMON_OBJECTS)
LIB_OBJECTS = doctotext_c_api.o $(COMMON_OBJECTS)
ALL_OBJECTS = doctotext.o doctotext_c_api.o $(COMMON_OBJECTS)

HEADERS = ../version.h data_stream.h doc_parser.h embedded_object_extractor.h exception.h html_parser.h iwork_parser.h iwork_iwa_parser.h metadata.h oshared.h rtf_parser.h odf_ooxml_parser.h misc.h \
	xml_fixer.h doctotext_unzip.h pdf_parser.h ppt_parser.h xls_parser.h xlsb_parser.h thread_safe_ole_storage.h thread_safe_ole_stream_reader.h txt_parser.h \
	attachment.h eml_parser.h variant.h doctotext_c_api.h odfxml_parser.h xml_stream.h common_xml_document_parser.h ofd_parser.h uof_parser.h xps_parser.h officexml_parser.h cebx_parser.h xml_dom_utils.h

ifneq ($(ARCH),aarch64-linux)
CXXFLAGS += -D_GLIBCXX_USE_CXX11_ABI=0
endif

ifneq (,$(filter $(ARCH),win32 win64))
	STRIP ?= strip
	CXX ?= g++
	ifeq ($(ARCH),win32)
		LIBDIR = lib
	else
		LIBDIR = lib64
	endif
    EXEEXT = .exe
    SOPRE =
    SOEXT = .dll
    CXXFLAGS += -I../3rdparty/libiconv/include -I../3rdparty/libcharsetdetect/include -I../3rdparty/zlib/include -I../3rdparty/libxml2/include/libxml2 -I../3rdparty/pthreads/include -I../3rdparty/mimetic/include
    LDFLAGS += ../3rdparty/unzip101e/iowin32.o \
        ../3rdparty/wv2/$(LIBDIR)/libwv2.a \
        -L../3rdparty/htmlcxx/$(LIBDIR) -lhtmlcxx \
        -L../3rdparty/libcharsetdetect/lib -lcharsetdetect \
        -L../3rdparty/mimetic/lib -lmimetic \
        -L../3rdparty/libxml2/$(LIBDIR) -lxml2 \
        -L../3rdparty/libiconv/$(LIBDIR) -liconv \
        -L../3rdparty/zlib/lib -lz \
        -L../3rdparty/pthreads/$(LIBDIR) -lpthreadGC2 \
        -ladvapi32 -lws2_32 -lole32 -loleaut32 -luuid -Wl,--allow-multiple-definition \
        -static-libgcc -static-libstdc++
    DLL_LDFLAGS = -Wl,--out-implib,libdoctotext.a -Wl,--exclude-libs,ALL -Wl,--version-script,doctotext.version
    SHARED = -shared
else
    EXEEXT =
    XML2_CFLAGS ?= $(shell pkg-config libxml-2.0 --cflags 2>/dev/null || echo "-I../3rdparty/libxml2/usr/include -I../3rdparty/libxml2/usr/include/libxml2 -I/usr/include/libxml2")
    XML2_LIBS ?= $(shell pkg-config libxml-2.0 --libs 2>/dev/null || echo "-lxml2")
    CXXFLAGS += $(XML2_CFLAGS) -I../3rdparty/libcharsetdetect/include -I../3rdparty/mimetic/include
    SOPRE = lib
    UNAME = $(shell uname)
    ifeq ($(UNAME),Darwin)
        CXX = /usr/local/bin/g++-10
        STRIP = strip -x
        SOEXT = .dylib
        CXXFLAGS += -arch x86_64 -mmacosx-version-min=10.9
        LDFLAGS += -arch x86_64 -mmacosx-version-min=10.9
        SHARED = -dynamiclib
        LDFLAGS += ../3rdparty/mimetic/lib/libmimetic.a  \
                   ../3rdparty/wv2/lib/libwv2.a \
                   ../3rdparty/htmlcxx/lib/libhtmlcxx.a \
                   ../3rdparty/libcharsetdetect/lib/libcharsetdetect.a \
                   /usr/local/opt/libffi/lib/libffi.a \
                   /usr/local/opt/zlib/lib/libz.a \
                   /usr/local/opt/xz/lib/liblzma.a \
                   /usr/lib/libiconv.dylib \
                   /usr/lib/libxml2.dylib \
                   -framework CoreServices \
                   -static-libgcc -static-libstdc++
    else
        CXX = g++
        STRIP = strip
        SOEXT = .so
        SHARED = -shared
        LDFLAGS += -L../3rdparty/mimetic/lib -lmimetic \
                   -L../3rdparty/wv2/lib -lwv2 \
                   -L../3rdparty/htmlcxx/lib -lhtmlcxx \
                   -L../3rdparty/libcharsetdetect/lib -lcharsetdetect \
                   -L../3rdparty/libxml2/usr/lib/x86_64-linux-gnu -L../3rdparty/libxml2/usr/lib $(XML2_LIBS) -lz \
                   -Wl,-rpath,'$$ORIGIN' -Wl,-rpath,'$$ORIGIN/lib' -Wl,-rpath,'$$ORIGIN/../lib'
        ifeq ($(ARCH),x86-linux)
            CXXFLAGS += -m32
            LDFLAGS += -m32
        else
            UNAME_M = $(shell uname -m)
            ifneq (,$(filter $(UNAME_M),x86_64 aarch64 arm64))
                CXXFLAGS += -fPIC
            endif
        endif
    endif
endif

ifeq ($(DEBUG),1)
    CXXFLAGS += -g -O0 -finstrument-functions -DDEBUG
    COMMON_OBJECTS += tracing.o
    STRIP = touch
endif

all: doctotext$(EXEEXT) $(SOPRE)doctotext$(SOEXT)

doctotext$(EXEEXT): $(OBJECTS) ../3rdparty/poppler_decrypt/libpoppler_decrypt.a ../3rdparty/gmssl_lite/libgmssl_lite.a ../3rdparty/snappy/libsnappy.a
	$(CXX) -o doctotext$(EXEEXT) $(OBJECTS) $(LDFLAGS)
	$(STRIP) doctotext$(EXEEXT)

$(SOPRE)doctotext$(SOEXT): $(LIB_OBJECTS) ../3rdparty/poppler_decrypt/libpoppler_decrypt.a ../3rdparty/gmssl_lite/libgmssl_lite.a ../3rdparty/snappy/libsnappy.a
	$(CXX) $(SHARED) -o $(SOPRE)doctotext$(SOEXT) $(LIB_OBJECTS) $(LDFLAGS) $(DLL_LDFLAGS)
	$(STRIP) $(SOPRE)doctotext$(SOEXT)

$(ALL_OBJECTS): %.o: %.cpp $(HEADERS)
	$(CXX) -c $< $(CXXFLAGS) 

clean:
	rm -f *.o doctotext doctotext.exe libdoctotext.{so,dylib} doctotext.dll libdoctotext.a
