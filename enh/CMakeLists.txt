cmake_minimum_required(VERSION 3.16)
if(POLICY CMP0167)
    cmake_policy(SET CMP0167 OLD)
endif()

file(READ "${CMAKE_CURRENT_SOURCE_DIR}/../VERSION" _DOCTOTEXT_RAW_VERSION)
string(STRIP "${_DOCTOTEXT_RAW_VERSION}" DOCTOTEXT_PROJECT_VERSION)

project(doctotext_enh VERSION ${DOCTOTEXT_PROJECT_VERSION} LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

option(BUILD_ENH_TESTS "Build unit and integration tests for doctotext-enh" ON)

set(DOCTOTEXT_SRC_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../src" CACHE PATH "Path to doctotext src directory")
set(DOCTOTEXT_BUILD_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../build" CACHE PATH "Path to built doctotext libraries")

# ----------------------------------------------------------------------------
# 1. Locate Minimal Static OpenCV (prebuilt archive or system fallback)
# ----------------------------------------------------------------------------
if(WIN32)
    set(_ENH_PLATFORM "windows-x64")
elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64|ARM64)$")
    set(_ENH_PLATFORM "linux-arm64")
else()
    set(_ENH_PLATFORM "linux-x86_64")
endif()

if(NOT DEFINED OpenCV_DIR OR OpenCV_DIR STREQUAL "")
    set(_OCV_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/third_party/opencv/${_ENH_PLATFORM}")
    foreach(_CAND
        "${_OCV_ROOT}/lib/cmake/opencv4"
        "${_OCV_ROOT}/x64/mingw/staticlib"
        "${_OCV_ROOT}/x64/mingw/lib"
        "${_OCV_ROOT}"
    )
        if(EXISTS "${_CAND}/OpenCVConfig.cmake")
            set(OpenCV_DIR "${_CAND}")
            if(WIN32 AND NOT DEFINED OpenCV_STATIC)
                set(OpenCV_STATIC ON)
            endif()
            message(STATUS "[OpenCV] Using prebuilt OpenCV from: ${OpenCV_DIR}")
            break()
        endif()
    endforeach()
endif()
find_package(OpenCV REQUIRED COMPONENTS core imgproc imgcodecs)

find_file(_ENH_OPENCV_CVCONFIG_H
    NAMES opencv2/cvconfig.h
    PATHS ${OpenCV_INCLUDE_DIRS}
    NO_DEFAULT_PATH
)
if(_ENH_OPENCV_CVCONFIG_H)
    file(READ "${_ENH_OPENCV_CVCONFIG_H}" _ENH_OPENCV_CVCONFIG_CONTENT)
    string(REGEX MATCH "(^|\n)[ \t]*#define[ \t]+HAVE_OPENJPEG([ \t\r\n]|$)" _ENH_OPENCV_HAS_OPENJPEG "${_ENH_OPENCV_CVCONFIG_CONTENT}")
    if(NOT _ENH_OPENCV_HAS_OPENJPEG)
        message(FATAL_ERROR "OpenCV at '${OpenCV_DIR}' lacks OpenJPEG (HAVE_OPENJPEG in ${_ENH_OPENCV_CVCONFIG_H}). Refresh or rebuild OpenCV with -DBUILD_OPENJPEG=ON -DWITH_OPENJPEG=ON.")
    endif()
endif()

# Work around prebuilt MinGW static OpenCV archives that embed builder-local MSYS2 paths
# (e.g. D:/msys64/mingw64/lib/libz.dll.a) inside OpenCVModules.cmake INTERFACE_LINK_LIBRARIES.
if(WIN32)
    set(_ENH_ZLIB_FALLBACK "")
    foreach(_ZLIB_CAND
        "${CMAKE_CURRENT_SOURCE_DIR}/../3rdparty/zlib/lib/libz.a"
        "${CMAKE_CURRENT_SOURCE_DIR}/../3rdparty/zlib/lib/libz.dll.a"
    )
        if(EXISTS "${_ZLIB_CAND}")
            set(_ENH_ZLIB_FALLBACK "${_ZLIB_CAND}")
            break()
        endif()
    endforeach()
    if(_ENH_ZLIB_FALLBACK STREQUAL "")
        find_library(_ENH_WIN_ZLIB_PATH NAMES z libz zlib)
        if(_ENH_WIN_ZLIB_PATH)
            set(_ENH_ZLIB_FALLBACK "${_ENH_WIN_ZLIB_PATH}")
        else()
            set(_ENH_ZLIB_FALLBACK "-lz")
        endif()
    endif()
    foreach(_OCV_TGT IN ITEMS opencv_core opencv_imgproc opencv_imgcodecs libpng libtiff libjpeg-turbo libwebp libopenjp2)
        if(TARGET ${_OCV_TGT})
            get_target_property(_TGT_LIBS ${_OCV_TGT} INTERFACE_LINK_LIBRARIES)
            if(_TGT_LIBS)
                set(_NEW_TGT_LIBS "")
                set(_CHANGED OFF)
                foreach(_LIB IN LISTS _TGT_LIBS)
                    if(_LIB MATCHES "^(\\$<LINK_ONLY:)?([^>]*libz(\\.dll)?\\.a)(>)?$" AND NOT EXISTS "${CMAKE_MATCH_2}")
                        list(APPEND _NEW_TGT_LIBS "${CMAKE_MATCH_1}${_ENH_ZLIB_FALLBACK}${CMAKE_MATCH_4}")
                        set(_CHANGED ON)
                    else()
                        list(APPEND _NEW_TGT_LIBS "${_LIB}")
                    endif()
                endforeach()
                if(_CHANGED)
                    set_target_properties(${_OCV_TGT} PROPERTIES INTERFACE_LINK_LIBRARIES "${_NEW_TGT_LIBS}")
                endif()
            endif()
        endif()
    endforeach()
endif()

# ----------------------------------------------------------------------------
# 2. Locate ONNX Runtime
# ----------------------------------------------------------------------------
if(NOT DEFINED ONNXRUNTIME_ROOT OR ONNXRUNTIME_ROOT STREQUAL "")
    if(DEFINED ENV{ONNXRUNTIME_ROOT} AND NOT "$ENV{ONNXRUNTIME_ROOT}" STREQUAL "")
        set(ONNXRUNTIME_ROOT "$ENV{ONNXRUNTIME_ROOT}")
    else()
        set(ONNXRUNTIME_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/third_party/onnxruntime/${_ENH_PLATFORM}")
    endif()
endif()

find_path(ONNXRUNTIME_INCLUDE_DIR
    NAMES onnxruntime_cxx_api.h
    PATHS
        "${ONNXRUNTIME_ROOT}/include"
        "${ONNXRUNTIME_ROOT}/include/onnxruntime/core/session"
        /usr/local/include/onnxruntime
        /usr/include/onnxruntime
)
if(NOT ONNXRUNTIME_INCLUDE_DIR)
    message(FATAL_ERROR "ONNX Runtime include directory (onnxruntime_cxx_api.h) not found under ${ONNXRUNTIME_ROOT}")
endif()

find_library(ONNXRUNTIME_LIBRARY
    NAMES onnxruntime
    PATHS
        "${ONNXRUNTIME_ROOT}/lib"
        /usr/local/lib
        /usr/lib
)
if(NOT ONNXRUNTIME_LIBRARY)
    message(FATAL_ERROR "ONNX Runtime library (onnxruntime) not found under ${ONNXRUNTIME_ROOT}")
endif()
message(STATUS "[ONNXRuntime] Include: ${ONNXRUNTIME_INCLUDE_DIR}")
message(STATUS "[ONNXRuntime] Library: ${ONNXRUNTIME_LIBRARY}")

# ----------------------------------------------------------------------------
# 3. Locate DocToText Core Library (C ABI only)
# ----------------------------------------------------------------------------
if(WIN32)
    find_library(DOCTOTEXT_CORE_LIBRARY
        NAMES doctotext libdoctotext.a libdoctotext.dll.a
        PATHS "${DOCTOTEXT_BUILD_DIR}" "${DOCTOTEXT_SRC_DIR}"
    )
else()
    find_library(DOCTOTEXT_CORE_LIBRARY
        NAMES doctotext
        PATHS "${DOCTOTEXT_BUILD_DIR}" "${DOCTOTEXT_SRC_DIR}"
        NO_DEFAULT_PATH
    )
endif()
if(NOT DOCTOTEXT_CORE_LIBRARY)
    message(FATAL_ERROR "DocToText core library not found in ${DOCTOTEXT_BUILD_DIR} or ${DOCTOTEXT_SRC_DIR}")
endif()
message(STATUS "[DocToText] Core library: ${DOCTOTEXT_CORE_LIBRARY}")

# ----------------------------------------------------------------------------
# 4. Portable RPATH (Linux) & Flags
# ----------------------------------------------------------------------------
if(UNIX AND NOT APPLE)
    add_link_options("-Wl,--disable-new-dtags")
    set(CMAKE_INSTALL_RPATH "\$ORIGIN;\$ORIGIN/lib")
    set(CMAKE_INSTALL_RPATH_USE_LINK_PATH FALSE)
    if(NOT CMAKE_BUILD_WITH_INSTALL_RPATH)
        set(CMAKE_BUILD_RPATH
            "${DOCTOTEXT_BUILD_DIR}"
            "${ONNXRUNTIME_ROOT}/lib"
            "\$ORIGIN"
            "\$ORIGIN/lib"
            "\$ORIGIN/../lib"
        )
    endif()
endif()

if(WIN32)
    add_compile_definitions(NOMINMAX WIN32_LEAN_AND_MEAN)
endif()

# ----------------------------------------------------------------------------
# 5. Core OCR Static Library
# ----------------------------------------------------------------------------
add_library(doctotext_enh_core STATIC
    third_party/onnxruntimehelper/OnnxRuntimeHelper.cpp
    ocr/image_filter.cpp
    ocr/model_locator.cpp
    ocr/ppocr_v6_engine.cpp
    ocr/ocr_engine_factory.cpp
)

target_include_directories(doctotext_enh_core PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/onnxruntimehelper"
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/stb"
    "${ONNXRUNTIME_INCLUDE_DIR}"
    ${OpenCV_INCLUDE_DIRS}
)

target_link_libraries(doctotext_enh_core PUBLIC
    ${OpenCV_LIBS}
    ${ONNXRUNTIME_LIBRARY}
)
if(UNIX AND NOT APPLE)
    target_link_libraries(doctotext_enh_core PUBLIC pthread dl)
endif()

# ----------------------------------------------------------------------------
# 6. doctotext-enh Executable
# ----------------------------------------------------------------------------
add_executable(doctotext-enh
    main_enh.cpp
)

target_compile_definitions(doctotext-enh PRIVATE
    DOCTOTEXT_ENH_VERSION="${DOCTOTEXT_PROJECT_VERSION}"
)

target_include_directories(doctotext-enh PRIVATE
    "${DOCTOTEXT_SRC_DIR}"
)

target_link_libraries(doctotext-enh PRIVATE
    doctotext_enh_core
    "${DOCTOTEXT_CORE_LIBRARY}"
)

install(TARGETS doctotext-enh RUNTIME DESTINATION .)

# ----------------------------------------------------------------------------
# 7. Tests
# ----------------------------------------------------------------------------
if(BUILD_ENH_TESTS)
    enable_testing()
    add_executable(test_enh_unit
        tests/test_enh_unit.cpp
    )
    target_compile_definitions(test_enh_unit PRIVATE
        DOCTOTEXT_TEST_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/.."
    )
    target_include_directories(test_enh_unit PRIVATE
        "${DOCTOTEXT_SRC_DIR}"
    )
    target_link_libraries(test_enh_unit PRIVATE
        doctotext_enh_core
        "${DOCTOTEXT_CORE_LIBRARY}"
    )

    add_test(NAME enh_unit_tests COMMAND test_enh_unit)
    add_test(
        NAME enh_cli_help
        COMMAND doctotext-enh --help
    )
    add_test(
        NAME enh_cli_version
        COMMAND doctotext-enh --version
    )
    add_test(
        NAME enh_cli_scanned_pdf
        COMMAND doctotext-enh
            "--ocr-models=${CMAKE_CURRENT_SOURCE_DIR}/../models/ppocr_v6"
            "${CMAKE_CURRENT_SOURCE_DIR}/../tests_img/scanned_image.pdf"
    )
    add_test(
        NAME enh_cli_standalone_png
        COMMAND doctotext-enh
            "--ocr-models=${CMAKE_CURRENT_SOURCE_DIR}/../models/ppocr_v6"
            "${CMAKE_CURRENT_SOURCE_DIR}/../tests_img/standalone.png"
    )
    add_test(
        NAME enh_cli_card_mode
        COMMAND doctotext-enh
            "--ocr-card"
            "--ocr-models=${CMAKE_CURRENT_SOURCE_DIR}/../models/ppocr_v6"
            "${CMAKE_CURRENT_SOURCE_DIR}/../tests_img/standalone.png"
    )
    add_test(
        NAME enh_cli_standalone_tiff
        COMMAND doctotext-enh
            "--ocr-models=${CMAKE_CURRENT_SOURCE_DIR}/../models/ppocr_v6"
            "${CMAKE_CURRENT_SOURCE_DIR}/../tests_img/standalone.tiff"
    )
    add_test(
        NAME enh_cli_standalone_gif
        COMMAND doctotext-enh
            "--ocr-models=${CMAKE_CURRENT_SOURCE_DIR}/../models/ppocr_v6"
            "${CMAKE_CURRENT_SOURCE_DIR}/../tests_img/standalone.gif"
    )
    add_test(
        NAME enh_cli_embedded_docx
        COMMAND doctotext-enh
            "--ocr-models=${CMAKE_CURRENT_SOURCE_DIR}/../models/ppocr_v6"
            "${CMAKE_CURRENT_SOURCE_DIR}/../tests_img/embedded_image.docx"
    )
    add_test(
        NAME enh_cli_embedded_pptx
        COMMAND doctotext-enh
            "--ocr-models=${CMAKE_CURRENT_SOURCE_DIR}/../models/ppocr_v6"
            "${CMAKE_CURRENT_SOURCE_DIR}/../tests_img/embedded_image.pptx"
    )
    add_test(
        NAME enh_cli_no_ocr_docx
        COMMAND doctotext-enh --no-ocr "${CMAKE_CURRENT_SOURCE_DIR}/../tests_img/embedded_image.docx"
    )
    add_test(
        NAME enh_cli_no_ocr_scanned_pdf
        COMMAND doctotext-enh --no-ocr "${CMAKE_CURRENT_SOURCE_DIR}/../tests_img/scanned_image.pdf"
    )
    set_tests_properties(enh_cli_scanned_pdf PROPERTIES PASS_REGULAR_EXPRESSION "Happy New Year")
    set_tests_properties(enh_cli_standalone_png PROPERTIES PASS_REGULAR_EXPRESSION "The quick brown fox")
    set_tests_properties(enh_cli_card_mode PROPERTIES PASS_REGULAR_EXPRESSION "The quick brown fox")
    set_tests_properties(enh_cli_standalone_tiff PROPERTIES PASS_REGULAR_EXPRESSION "TIFF Sample")
    set_tests_properties(enh_cli_standalone_gif PROPERTIES PASS_REGULAR_EXPRESSION "GIF")
    set_tests_properties(enh_cli_embedded_docx PROPERTIES PASS_REGULAR_EXPRESSION "考虑io问题")
    set_tests_properties(enh_cli_embedded_pptx PROPERTIES PASS_REGULAR_EXPRESSION "考虑io问题")
    set_tests_properties(enh_cli_no_ocr_docx PROPERTIES
        PASS_REGULAR_EXPRESSION "lilucpp develop"
        FAIL_REGULAR_EXPRESSION "考虑io问题"
    )
    set_tests_properties(enh_cli_no_ocr_scanned_pdf PROPERTIES FAIL_REGULAR_EXPRESSION "Happy New Year")
endif()
