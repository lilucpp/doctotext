export TZ ?= America/New_York

ifneq (,$(filter $(ARCH),win32 win64))
	EXEC = PATH="$$PATH:../build" &&
	TIME_EXEC = time $(EXEC)
	EXEEXT = .exe
	SOPRE =
	SOEXT = .dll
	ifeq ($(ARCH),win32)
		CC = i686-w64-mingw32-gcc
		CXX = i686-w64-mingw32-g++
		STRIP = i686-w64-mingw32-strip
		LIBDIR = lib
	else
		CC = x86_64-w64-mingw32-gcc
		CXX = x86_64-w64-mingw32-g++
		STRIP = strip
		LIBDIR = lib64
	endif
	FILE_OWNER = stat -c %U
	WIN = 1
else
ifeq ($(ARCH),x86-linux)
	EXEEXT =
	SOPRE = lib
	LIB_PATH = LD_LIBRARY_PATH=../build
	SOEXT = .so
	FILE_OWNER = stat -c %U
	ARCH_FLAGS = -m32
	EXEC = TZ=America/New_York $(LIB_PATH)
	TIME_EXEC = $(LIB_PATH) time
	CC = gcc
	CXX = g++
	STRIP = strip
	WIN = 0
else
	EXEEXT =
	SOPRE = lib
	UNAME = $(shell uname)
	ifeq ($(UNAME),Darwin)
		LIB_PATH = DYLD_LIBRARY_PATH=../build
		SOEXT = .dylib
		ARCH_FLAGS += -arch x86_64
		FILE_OWNER = stat -f %Su
		CXX = /usr/local/bin/g++-10
		CC = /usr/local/bin/gcc-10
		STRIP = strip -x
	else
		LIB_PATH = LD_LIBRARY_PATH=../build
		SOEXT = .so
		FILE_OWNER = stat -c %U
		ARCH_FLAGS =
		CC = gcc
		CXX = g++
		STRIP = strip
	endif
	EXEC = TZ=America/New_York $(LIB_PATH)
	TIME_EXEC = $(LIB_PATH) time
	WIN = 0
endif
endif

ifneq ($(ARCH),aarch64-linux)
CXXFLAGS += -D_GLIBCXX_USE_CXX11_ABI=0
endif

ifeq ($(WIN),1)
CFLAGS += -I../3rdparty/pthreads/include
CXXFLAGS += -I../3rdparty/pthreads/include
LDFLAGS += -L../3rdparty/pthreads/lib -lpthreadGC2 
else
LDFLAGS += -lpthread -Wl,-rpath-link=../build
endif

SKIP_TESTS = ! $(shell file ../build/doctotext$(EXEEXT) | grep i386 > /dev/null && ! uname -m | grep 64 > /dev/null; echo $$?)

test: c_api_test$(EXEEXT) c_api_status_test$(EXEEXT) c_api_embedded_test$(EXEEXT) pdf_embedded_and_glyph_test$(EXEEXT) office_embedded_test$(EXEEXT) ofd_uof_test$(EXEEXT) cpp_api_test$(EXEEXT) multithreading_test$(EXEEXT) read_from_buffer_test$(EXEEXT) pdf_image_callback_test$(EXEEXT)
ifeq ($(SKIP_TESTS),0)
	@echo
	@echo WARNING! TESTING 64-BIT BINARIES REQUIRES 64-BIT MACHINE. SKIPPING.
	@echo
else
	@echo
	@echo TESTING PLAIN TEXT EXTRACTOR...
	@echo
	@for f in [1-9]*.odt; do \
		f=`basename $$f .odt`; \
		for e in odt fodt ods fods odp fodp odg fodg rtf doc xls xlsb pdf ppt docx xlsx pptx pages numbers key html; do \
			echo TESTING $$f.$$e; \
			if ! $(EXEC) ../build/doctotext $$f.$$e | tr -d '\r' | diff -u - $$f.$$e.out; then \
				exit 1; \
			fi; \
			echo TESTING READ FROM BUFFER FOR FILE $$f.$$e; \
			if ! $(EXEC) ./read_from_buffer_test $$f.$$e | tr -d '\r' | diff -u - $$f.$$e.out; then \
				exit 1; \
			fi; \
		done; \
	done
	@for f in biff5.xls hebrew_*.rtf japanese.xls embedded_spreadsheet.doc encoding_in_table.doc fields.doc fields.docx crash_test.xls special_para_cmds.rtf \
			header_footer.doc shared_strings.xls shared_strings.xlsb \
			ole.odt ole.fodt nested_tables.html first.eml second.eml third.eml fourth.eml \
			html_with_doc_ext.doc html_with_xls_ext.xls rtf_with_doc_ext.doc \
			$(addprefix comments_libreoffice_3.5.,odt doc docx rtf) \
			testAnnotations.pdf testAppleSingleFile.pdf testComment.pdf testExtraSpaces.pdf testJournalParser.pdf testChinese.pdf testOverlappingText.pdf testPDF.pdf \
			testPDFFileEmbInAnnotation.pdf testPDFFileEmbInAnnotation_noContents.pdf testPDFEmbeddedDocx.pdf testPDFEmbeddedDoc.pdf testPDFVarious.pdf testPDF_JBIG2.pdf testPDF_CCITT_G4.pdf testPDF_CCITT_G3.pdf \
			testPDF_XFA_govdocs1_258578.pdf testPDF_acroform3.pdf testPDF_bad_page_303226.pdf \
			testPDF_diffTitles.pdf testPPT_EmbeddedPDF.ppt testPPT_diagramData.pptx \
			testPPT_masterText.ppt testPPT_masterText2.ppt testPPT_masterText.pptx testPPT_masterText2.pptx \
			testRTFTIKA_1713.rtf testRTFTIKA_2500.rtf \
			testMasterFooter.odp testKeynote2013.key testKeynote2018.key testNumbers2013.numbers testPages2013.pages \
			testEXCEL_4.xls testEXCEL_diagramData.xlsx testEXCEL_embeddedPDF_mac.xlsx testEXCEL_embeddedPDF_mac.xls testEXCEL_WORKBOOK_in_capitals.xls \
			testPDF_no_extract_no_accessibility_owner_empty.pdf testPDF_protected.pdf; do \
		echo TESTING $$f; \
		if ! $(EXEC) ../build/doctotext $$f | tr -d '\r' | diff -u - $$f.out; then \
			exit 1; \
		fi; \
		echo TESTING READ FROM BUFFER FOR FILE $$f; \
		if ! $(EXEC) ./read_from_buffer_test $$f | tr -d '\r' | diff -u - $$f.out; then \
			exit 1; \
		fi; \
	done
	@
	@echo TESTING TXT PARSER...
	@
	@for f in gb18030_without_bom.text utf16_with_bom.text; do \
		echo TESTING $$f; \
		if ! $(EXEC) ../build/doctotext $$f | tr -d '\r' | diff -u - $$f.out; then \
			exit 1; \
		fi; \
	done
	@echo
	@echo TESTING CSS TXT-FALLBACK AND MULTI-ENCODING...
	@echo
	@for f in test_utf8.css test_gbk.css test_utf16le.css; do \
		echo TESTING $$f; \
		if ! $(EXEC) ../build/doctotext --txt $$f | tr -d '\r' | diff -u - $$f.out; then \
			exit 1; \
		fi; \
	done
	@echo
	@echo TESTING METADATA EXTRACTOR...
	@echo
	@for f in $(addprefix meta_*.,odt ods odp odg rtf doc xls ppt docx xlsx pptx html); do \
		echo TESTING $$f; \
		touch -t 1211041503.20 $$f; \
		if ! $(EXEC) ../build/doctotext --meta $$f | sed s/`$(FILE_OWNER) $$f`/OWNER/g | tr -d '\r' | diff -u - $$f.out; then \
			exit 1; \
		fi; \
	done
	@echo
	@echo TESTING SPEED OF CONVERTER...
	@echo
	@for f in *.gz; do \
		f=`basename $$f .gz`; \
		echo TESTING $$f; \
		gunzip -c $$f.gz > $$f; \
		$(TIME_EXEC) ../build/doctotext $$f > /dev/null; \
		rm $$f; \
	done
	@echo
	@echo TESTING LIBRARY C API...
	@echo
ifneq (,$(filter $(ARCH),win32 win64))
	$(EXEC) if ! ./c_api_test --verbose 1.html | tr -d '\r' | diff -u - c_api_test.out; then \
		exit 1; \
	fi
else
	if ! $(EXEC) ./c_api_test --verbose 1.html | tr -d '\r' | diff -u - c_api_test.out; then \
		exit 1; \
	fi
endif
	if ! cat c_api_test.log.out | tr -d '\r' | diff -u - 1.html.log; then \
			exit 1; \
		fi; \
	rm c_api_test.log.out
	@echo
	@echo TESTING LIBRARY C++ API...
	@echo
ifneq (,$(filter $(ARCH),win32 win64))
	$(EXEC) if ! ./cpp_api_test meta_libreoffice_3.5_modified.odt | tr -d '\r' | diff -u - cpp_api_test.out; then \
		exit 1; \
	fi
else
	if ! $(EXEC) ./cpp_api_test meta_libreoffice_3.5_modified.odt | tr -d '\r' | diff -u - cpp_api_test.out; then \
		exit 1; \
	fi
endif
	@echo
	@echo TESTING LIBRARY C++ API IN MULTITHREAD ENVIRONMENT...
	@echo
	# not including eml - eml is not threadsafe and will cause a rare crash
ifneq (,$(filter $(ARCH),win32 win64))
	$(EXEC) if ! ./multithreading_test $(addprefix *.,odt fodt ods fods odp fodp odg fodg rtf doc xls xlsb pdf ppt docx xlsx pptx pages numbers key html text) > /dev/null; then \
		exit 1; \
	fi
else
	if ! $(EXEC) ./multithreading_test $(addprefix *.,odt fodt ods fods odp fodp odg fodg rtf doc xls xlsb pdf ppt docx xlsx pptx pages numbers key html text) > /dev/null; then \
		exit 1; \
	fi
endif
	@echo
	@echo TESTING LOGS REDIRECTION...
	@echo
	for e in odt fodt ods fods odp fodp odg fodg rtf doc xls xlsb pdf ppt docx xlsx pptx pages html; do \
		$(EXEC) ../build/doctotext --verbose --log-file=log.txt 1.$$e > /dev/null; \
		if ! cat log.txt | tr -d '\r' | diff -u - 1.$$e.log; then \
			exit 1; \
		fi; \
	done
	for e in numbers key; do \
		$(EXEC) ../build/doctotext --verbose --log-file=log.txt 1.$$e > /dev/null; \
		if ! cat log.txt | diff -u - 1.$$e.log; then \
			exit 1; \
		fi; \
	done
	rm log.txt
	@echo
	@echo TESTING PDF JBIG2 / CCITT IMAGE CALLBACK DECODING...
	@echo
ifneq (,$(filter $(ARCH),win32 win64))
	$(EXEC) ./pdf_image_callback_test$(EXEEXT)
else
	$(EXEC) ./pdf_image_callback_test$(EXEEXT)
endif
	@echo
	@echo TESTING C API STATUS REPORTING AND ENCRYPTED PDF HANDLING...
	@echo
	$(EXEC) ./c_api_status_test$(EXEEXT)
	@echo
	@echo TESTING PDF EMBEDDED FILES AND XOBJECT FONT SCOPING...
	@echo
	$(EXEC) ./pdf_embedded_and_glyph_test$(EXEEXT)
	@echo
	@echo TESTING UNIFIED OFFICE AND PDF EMBEDDED FILES...
	@echo
	$(EXEC) ./office_embedded_test$(EXEEXT)
	@echo
	@echo TESTING C API EMBEDDED FILES AND MULTI-ENCODING COVERAGE...
	@echo
	$(EXEC) ./c_api_embedded_test$(EXEEXT)
	@echo
	@echo TESTING OFD AND UOF FORMAT DETECTION, LAYOUT, AUXILIARY CONTENT AND ENCRYPTION...
	@echo
	$(EXEC) ./ofd_uof_test$(EXEEXT)
	@echo
	@echo TESTS COMPLETE.
	@echo
endif

update_tests:
	@echo
	@echo UPDATING CONVERTER TESTS...
	@echo
	@for f in [1-9]*.odt; do \
		f=`basename $$f .odt`; \
		for e in odt fodt ods fods odp fodp odg fodg rtf doc xls xlsb pdf ppt docx xlsx pptx pages numbers key html; do \
			echo PROCESSING $$f.$$e; \
			$(EXEC) ../build/doctotext $$f.$$e | tr -d '\r' > $$f.$$e.out; \
		done; \
	done
	$(EXEC) ./c_api_test 1.html | tr -d '\r' > c_api_test.out
	rm c_api_test.log.out
	@for f in biff5.xls hebrew_*.rtf japanese.xls embedded_spreadsheet.doc encoding_in_table.doc fields.doc fields.docx crash_test.xls special_para_cmds.rtf \
			header_footer.doc shared_strings.xls shared_strings.xlsb first.eml second.eml third.eml fourth.eml \
			ole.odt ole.fodt nested_tables.html gb18030_without_bom.txt utf16_with_bom.txt \
			html_with_doc_ext.doc html_with_xls_ext.xls rtf_with_doc_ext.doc \
			$(addprefix comments_libreoffice_3.5.,odt doc docx rtf) \
			testAnnotations.pdf testAppleSingleFile.pdf testComment.pdf testExtraSpaces.pdf testJournalParser.pdf testChinese.pdf testOverlappingText.pdf testPDF.pdf \
			testPDFFileEmbInAnnotation.pdf testPDFFileEmbInAnnotation_noContents.pdf testPDFEmbeddedDocx.pdf testPDFEmbeddedDoc.pdf testPDFVarious.pdf testPDF_JBIG2.pdf testPDF_CCITT_G4.pdf testPDF_CCITT_G3.pdf \
			testPDF_XFA_govdocs1_258578.pdf testPDF_acroform3.pdf testPDF_bad_page_303226.pdf \
			testPDF_diffTitles.pdf testPPT_EmbeddedPDF.ppt testPPT_diagramData.pptx \
			testPPT_masterText.ppt testPPT_masterText2.ppt testPPT_masterText.pptx testPPT_masterText2.pptx \
			testRTFTIKA_1713.rtf testRTFTIKA_2500.rtf \
			testMasterFooter.odp testKeynote2013.key testKeynote2018.key testNumbers2013.numbers testPages2013.pages \
			testEXCEL_4.xls testEXCEL_diagramData.xlsx testEXCEL_embeddedPDF_mac.xlsx testEXCEL_embeddedPDF_mac.xls testEXCEL_WORKBOOK_in_capitals.xls \
			testPDF_no_extract_no_accessibility_owner_empty.pdf testPDF_protected.pdf; do \
		echo PROCESSING $$f; \
		$(EXEC) ../build/doctotext $$f | tr -d '\r' > $$f.out; \
	done
	for f in $(addprefix meta_*.,odt ods odp odg rtf doc xls ppt docx xlsx pptx html); do \
		echo PROCESSING $$f; \
		touch -t 1211041503.20 $$f; \
		$(EXEC) ../build/doctotext --meta $$f | sed s/`stat -c %U $$f`/OWNER/g | tr -d '\r' > $$f.out; \
	done
	for e in odt fodt ods fods odp fodp odg fodg rtf doc xls xlsb pdf ppt docx xlsx pptx pages numbers key html; do \
		echo PROCESSING 1.$$e; \
		$(EXEC) ../build/doctotext --verbose --log-file=1.$$e.log.tmp 1.$$e > /dev/null; \
		cat 1.$$e.log.tmp | tr -d '\r' > 1.$$e.log; \
		rm 1.$$e.log.tmp; \
	done
	@echo
	@echo TESTS UPDATED.
	@echo

c_api_test$(EXEEXT): c_api_test.c ../build/doctotext_c_api.h ../build/$(SOPRE)doctotext$(SOEXT)
	$(LIB_PATH) $(CC) -o c_api_test$(EXEEXT) c_api_test.c -L../build/ -ldoctotext $(ARCH_FLAGS)
	$(STRIP) c_api_test$(EXEEXT)

c_api_status_test$(EXEEXT): c_api_status_test.c ../build/doctotext_c_api.h ../build/$(SOPRE)doctotext$(SOEXT)
	$(LIB_PATH) $(CC) -o c_api_status_test$(EXEEXT) c_api_status_test.c -L../build/ -ldoctotext $(ARCH_FLAGS)
	$(STRIP) c_api_status_test$(EXEEXT)

c_api_embedded_test$(EXEEXT): c_api_embedded_test.c ../build/doctotext_c_api.h ../build/$(SOPRE)doctotext$(SOEXT)
	$(LIB_PATH) $(CC) -o c_api_embedded_test$(EXEEXT) c_api_embedded_test.c -L../build/ -ldoctotext $(CFLAGS) $(LDFLAGS) $(ARCH_FLAGS)
	$(STRIP) c_api_embedded_test$(EXEEXT)

pdf_embedded_and_glyph_test$(EXEEXT): pdf_embedded_and_glyph_test.cpp ../src/pdf_parser.h ../build/plain_text_extractor.h ../build/$(SOPRE)doctotext$(SOEXT)
	$(LIB_PATH) $(CXX) -o pdf_embedded_and_glyph_test$(EXEEXT) pdf_embedded_and_glyph_test.cpp -L../build/ -ldoctotext $(LDFLAGS) $(CXXFLAGS) $(ARCH_FLAGS)
	$(STRIP) pdf_embedded_and_glyph_test$(EXEEXT)

office_embedded_test$(EXEEXT): office_embedded_test.cpp ../src/pdf_parser.h ../build/doctotext_c_api.h ../build/plain_text_extractor.h ../build/formatting_style.h ../build/$(SOPRE)doctotext$(SOEXT)
	$(LIB_PATH) $(CXX) -o office_embedded_test$(EXEEXT) office_embedded_test.cpp -L../build/ -ldoctotext $(LDFLAGS) $(CXXFLAGS) $(ARCH_FLAGS) -lz
	$(STRIP) office_embedded_test$(EXEEXT)

ofd_uof_test$(EXEEXT): ofd_uof_test.cpp ../src/uof_parser.h ../build/doctotext_c_api.h ../build/plain_text_extractor.h ../build/formatting_style.h ../build/metadata.h ../build/$(SOPRE)doctotext$(SOEXT) ../3rdparty/gmssl_lite/libgmssl_lite.a
	$(LIB_PATH) $(CXX) -o ofd_uof_test$(EXEEXT) ofd_uof_test.cpp -I../3rdparty/gmssl_lite/include ../3rdparty/gmssl_lite/libgmssl_lite.a -L../build/ -ldoctotext $(LDFLAGS) $(CXXFLAGS) $(ARCH_FLAGS) -lz
	$(STRIP) ofd_uof_test$(EXEEXT)

cpp_api_test$(EXEEXT): cpp_api_test.cpp ../build/plain_text_extractor.h ../build/formatting_style.h ../build/$(SOPRE)doctotext$(SOEXT)
	$(LIB_PATH) $(CXX) -o cpp_api_test$(EXEEXT) cpp_api_test.cpp -L../build/ -ldoctotext $(LDFLAGS) $(ARCH_FLAGS) $(CXXFLAGS)
	$(STRIP) cpp_api_test$(EXEEXT)

multithreading_test$(EXEEXT): multithreading_test.cpp ../build/plain_text_extractor.h ../build/formatting_style.h ../build/$(SOPRE)doctotext$(SOEXT)
	$(LIB_PATH) $(CXX) -o multithreading_test$(EXEEXT) multithreading_test.cpp -L../build/ -ldoctotext $(LDFLAGS) $(CXXFLAGS) $(ARCH_FLAGS)
	$(STRIP) multithreading_test$(EXEEXT)

read_from_buffer_test$(EXEEXT): read_from_buffer_test.cpp ../build/plain_text_extractor.h ../build/metadata.h ../build/$(SOPRE)doctotext$(SOEXT)
	$(LIB_PATH) $(CXX) -o read_from_buffer_test$(EXEEXT) read_from_buffer_test.cpp -L../build/ -ldoctotext $(LDFLAGS) $(CXXFLAGS) $(ARCH_FLAGS)
	$(STRIP) read_from_buffer_test$(EXEEXT)

test_img_runner$(EXEEXT): test_img_runner.cpp ../build/plain_text_extractor.h ../build/$(SOPRE)doctotext$(SOEXT)
	$(LIB_PATH) $(CXX) -o test_img_runner$(EXEEXT) test_img_runner.cpp -I../src -I../build -L../build/ -ldoctotext $(LDFLAGS) $(CXXFLAGS) $(ARCH_FLAGS)

pdf_image_callback_test$(EXEEXT): pdf_image_callback_test.cpp ../build/plain_text_extractor.h ../build/$(SOPRE)doctotext$(SOEXT)
	$(LIB_PATH) $(CXX) -o pdf_image_callback_test$(EXEEXT) pdf_image_callback_test.cpp -L../build/ -ldoctotext $(LDFLAGS) $(CXXFLAGS) $(ARCH_FLAGS)
	$(STRIP) pdf_image_callback_test$(EXEEXT)

test_img: test_img_runner$(EXEEXT)
	$(EXEC) ./test_img_runner$(EXEEXT) ../tests_img

clean:
	rm -f c_api_test c_api_test.exe c_api_status_test c_api_status_test.exe c_api_embedded_test c_api_embedded_test.exe pdf_embedded_and_glyph_test pdf_embedded_and_glyph_test.exe office_embedded_test office_embedded_test.exe ofd_uof_test ofd_uof_test.exe cpp_api_test cpp_api_test.exe multithreading_test multithreading_test.exe read_from_buffer_test read_from_buffer_test.exe test_img_runner test_img_runner.exe pdf_image_callback_test pdf_image_callback_test.exe
