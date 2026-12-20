# DocToText-Enhanced (DocToText-enh)

[English](README.md) | [简体中文](README_zh.md)

[![Release](https://img.shields.io/github/v/release/lilucpp/doctotext?include_prereleases)](https://github.com/lilucpp/doctotext/releases)
[![Core Build](https://github.com/lilucpp/doctotext/actions/workflows/build.yml/badge.svg)](https://github.com/lilucpp/doctotext/actions/workflows/build.yml)
[![Enh OCR Build](https://github.com/lilucpp/doctotext/actions/workflows/build-enh.yml/badge.svg)](https://github.com/lilucpp/doctotext/actions/workflows/build-enh.yml)
[![License: GPL v2](https://img.shields.io/badge/License-GPL_v2-blue.svg)](COPYING.GPL)

**DocToText-Enhanced (`DocToText-enh`)** is a pure C/C++ document parsing and text extraction library/CLI with zero JVM or Python runtime dependencies. It extracts plain text, comments, hyperlinks, forms, embedded objects, and metadata across Office, PDF, China national/electronic e-documents (`OFD`, `UOF`, `CEBX`), `XPS`, `iWork`, email (`EML` / `MHTML`), multi-encoding plain text/source code, and raster images.

It ships in two complementary forms:
- **Lightweight Core (`libdoctotext` / `doctotext`)**: Zero heavy ML/CV dependencies; extracts structured documents natively and delegates standalone images, document graphics, and embedded archives to caller callbacks in exact reading order.
- **Standalone Offline OCR CLI (`doctotext-enh`)**: Self-contained CLI ([`enh/README.md`](enh/README.md)) bundling **PP-OCRv6** (`ONNX Runtime` + minimal static `OpenCV` + `OpenJPEG` + `stb_image`, ~6.1 MB `tiny` models) with lazy initialization, 3-tier noise filtering, default-on 360° orientation recovery, and layout/table reconstruction.

> Release history and per-version changelogs are maintained in [ChangeLog](ChangeLog) and [GitHub Releases](https://github.com/lilucpp/doctotext/releases).

**Quick Navigation**: [Quick Start](#quick-start) · [Architecture](#architecture-highlights) · [Comparison](#comparison-with-upstream) · [Format Matrix](#format-support-matrix) · [Archive Handling](#two-tier-archive-handling) · [API Samples](#api-usage--code-samples) · [CLI](#command-line-interface-cli) · [Build & Test](#building-from-source)

---

## Quick Start

```bash
# 1. Build core library & CLI (Linux)
RUN_TESTS=0 make -j$(nproc)

# 2. Extract text (core CLI, pure native parsing)
./build/doctotext sample.docx
./build/doctotext --compact-whitespace report.pdf

# 3. Extract text + embedded documents + offline PP-OCRv6 OCR (doctotext-enh)
./doctotext-enh scanned_or_mixed.pdf
./doctotext-enh --ocr-tag embedded_presentation.pptx

# 4. Link against core C API from C/C++
gcc example.c -I./build -L./build -ldoctotext -Wl,-rpath,./build -o example && ./example
```

---

## Architecture Highlights

- **Decoupled Core Library + Batteries-Included OCR CLI**:
  - Core `libdoctotext` forwards raw standalone/embedded image bytes via `doctotext_extractor_params_set_image_parser_callback()` and optional embedded archives via `doctotext_extractor_params_set_archive_parser_callback()`, stitching returned UTF-8 text back into the document flow while automatically skipping dual-layer PDF background scan images.
  - Standalone **`doctotext-enh`** ([enh/README.md](enh/README.md)) embeds offline **PP-OCRv6** with `LazyOcrContext` (zero inference/load overhead on pure-text files), 3-tier icon/stripe/blank filtering, EXIF and default-on 360° orientation recovery (`--[no-]ocr-auto-rotate`), card/ticket layout (`--ocr-card`), wired/borderless table & XY-Cut multi-column reading order, and hot-swappable `tiny` / `medium` / `high` model profiles (`--ocr-profile`, `--ocr-models`, `DOCTOTEXT_OCR_MODELS`).
- **Unified Native Parsing & Thread Safety**:
  - Self-contained native parsers for legacy binary OLE2/BIFF, OOXML, ODF, Office XML, `OFD`, `UOF`, `CEBX`, `XPS`, `iWork`, `PDF`, `RTF`, `HTML`/`MHTML`, and `EML`, backed by vendored static, lock-free thread-safe `mimetic 0.9.8` (no external `libmimetic.so` dependency), `gmssl_lite` (SM3/SM4), `snappy`, and `libcharsetdetect`.
- **Decryption & Password Callback Architecture**:
  - Supports explicit passwords and dynamic multi-attempt password callbacks (`doctotext_extractor_params_set_password_callback()`) across password-protected `DOC`, `XLS`, `PPT`, `OOXML`, `XLSB`, `PDF`, and Yozo `UOF 3.0`, alongside distinct `DOCTOTEXT_STATUS_ENCRYPTED` status reporting.
- **Stable C ABI & Portable Deployment**:
  - Pure C interface ([src/doctotext_c_api.h](src/doctotext_c_api.h), `__cdecl` on Win32) isolates compiler/STL ABI differences across MSVC, MinGW, Python, Go, Rust, and C#. Binaries load sibling libraries via `$ORIGIN` RPATH on Linux and executable-adjacent DLLs on Windows without root install.

---

## Comparison with Upstream

Originally authored by SILVERCODERS (2006–2013) and maintained by lithiumFlower (2020–2022), this active branch (maintained by lilucpp) extends DocToText for production indexing, DLP, and RAG pipelines:

| Capability / Feature | Original (0.2.x) | lithiumFlower Fork | This Branch (DocToText-enh) |
| :--- | :---: | :---: | :--- |
| Standard & E-Document Formats | Office / ODF / RTF | + PDF / EML / iWork 09 | + `OFD`, `UOF` (1.x–3.x), `CEBX`, `XPS`/`OXPS`, Office XML/Flat OPC, `MHTML`/`.mso`, iWork 13/18+ |
| PDF Layout, Annotations & Images | None | Basic PDF | 2D XY-Cut reading order, formula baseline grouping, `/EmbeddedFiles`, `/Annots`, forms, chained filters, `JPXDecode` (JP2/J2K), Inline `BI`/`ID`/`EI` |
| Dual-Layer PDF & Scan Fallback | None | None | Auto-skips background OCR on searchable PDFs; dispatches pure-scan pages via callback |
| Recursive Embedded Objects & Archives | Basic DOC/XLS | Basic DOC/XLS | Recursive up to `depth=10` (DOC/DOCX/XLS/XLSX/PPT/PPTX/ODF/RTF/PDF/OFD/UOF/CEBX) + reentrant `archive_parser_callback` |
| Encrypted Documents & Decryption | Generic fail | Generic fail | Password & callback decryption (DOC/XLS/PPT/OOXML/XLSB/PDF/UOF 3.0 SM4) + `DOCTOTEXT_STATUS_ENCRYPTED` |
| Standalone Images & Raster Decoders | Unsupported | Unsupported | PNG, JPG, WebP, BMP, headerless DIB, TIFF, GIF, JP2/J2K, FITS, Alias PIX, PNM |
| Built-in Offline OCR CLI (`doctotext-enh`) | None | None | PP-OCRv6 CLI with lazy init, noise filter, default 360° orientation recovery, card & table layout, multi-page TIFF/GIF |
| Thread Safety & MIME Runtime | External `libmimetic.so` | External `libmimetic.so` | Static vendored lock-free `mimetic 0.9.8` + TLS reentrant callbacks |
| Format Sniffing & Encoding C API | Internal only | Internal only | Public `doctotext_parser_type_by_file_content()` & `doctotext_detect_encoding()` |
| Side-by-Side Viewer & Cross-Platform CI | None | Basic CI | Web inspector vs Apache Tika (`examples/viewer/`) + Linux `x86_64`/`x86`/`arm64` & Windows `x64`/`x86` CI |

---

## Format Support Matrix

### Structured Documents & E-Documents

| Format Family | Extensions | Parser Engine | In-Place Images | Notes / Special Capabilities |
| :--- | :--- | :--- | :---: | :--- |
| Microsoft Office (Binary) | `doc`, `xls`, `xlsb`, `ppt`, `pps` | Native OLE2 / BIFF | Yes | Textboxes, Word EQ fields, SmartArt, legacy BIFF4/5, tolerant `ExOleObjStg`, decryption |
| Office Open XML (OOXML) | `docx`, `xlsx`, `pptx`, `ppsx` | Native XML / Unzip | Yes | Alternate `_rels/.rels`, annotations, charts/diagrams, nested objects (`depth=10`), AES/Agile decryption |
| Office XML / Flat OPC | `xml` (WordML / SpreadsheetML / Flat OPC) | Native `OfficeXMLParser` | Yes | Word/Excel 2003 XML ML & Flat OPC Base64 parts |
| OpenDocument (ODF) | `odt`, `ods`, `odp`, `odg`, `fodt`, `fods`, `fodp` | Native XML / ZIP / Flat | Yes | Embedded `EmbeddedOdf` OLE streams, master footers, annotations |
| National & Fixed-Layout Docs | `ofd`, `uof`, `uot`, `uos`, `uop` (+ templates), `cebx`, `xps`, `oxps` | Native `OFD` / `UOF` / `CEBX` / `XPS` | Yes | UOF 1.x Base64 decode, Yozo UOF 3.0 SM3/SM4 decryption, CEBX encryption detection |
| Apple iWork | `pages`, `numbers`, `key` | XML & `.iwa` (Snappy/Protobuf) | - | Supports both iWork '09 XML and modern 13/18+ `.iwa` |
| Portable Document Format | `pdf` | Native `PDFParser` | Yes | Chained filters, Predictor 10–15, Indexed 4-bit, CMYK+SMask, `/Annots`, forms, `JPXDecode`, inline `BI`/`ID`/`EI` |
| Web & Rich Text | `html`, `htm`, `rtf` | HTML / RTF Parser | Embedded RTF OLE & `.mso` | Headless HTML fragments, `ansicpg65001` RTF, hyperlinks, `source_path_hint` for `.files/oledata.mso` |
| Email & Web Archives | `eml` (RFC 822), `mhtml`, `mht` | Static Thread-Safe `mimetic` | Embedded Attachments & Images | Headers, multipart MIME decoding, nested companion resources |

### Standalone Images (Callback-Driven in Core / Built-in PP-OCRv6 in `doctotext-enh`)

| Category | Supported Formats | Detection Method | Handling |
| :--- | :--- | :--- | :--- |
| Raster Images | `png`, `jpg`, `jpeg`, `jfif`, `webp`, `bmp`, `dib`, `tif`, `tiff`, `gif`, `jp2`, `j2k`, `jpx`, `jpc`, `fit`, `fits`, `pix`, `pnm`, `ppm`, `pgm`, `pbm` | Magic-byte sniffing (`png`, `jpg`/`jfif`, `webp`, `bmp`, headerless `dib`, `tif`/`tiff`, `gif`, `jp2`/`j2k`, `fits`) & extension/header checks (`pix`, `pnm`) | Dispatched as raw bytes as `DOCTOTEXT_PARSER_IMAGE` to the user callback (or built-in PP-OCRv6 in `doctotext-enh`) |

> **Image & Embedded Controls (Independent Switches)**
> - **Standalone Images (`DOCTOTEXT_PARSER_IMAGE`)**: Always invoke `image_parser_callback` once registered (if no callback is set, standalone images return `DOCTOTEXT_STATUS_ERROR`).
> - **Images Inside Documents (`parse_document_images`, default `false`/`0` in Core API, `true` in `doctotext-enh`)**: Enable with `doctotext_extractor_params_set_parse_document_images(params, 1)`, `setParseDocumentImages(true)`, or `--parse-doc-images` (`doctotext-enh` enables it by default unless `--no-ocr` / `--no-parse-doc-images` is passed).
> - **Embedded Files/Objects (`parse_embedded_files`, default `true`/`1`)**: Controlled independently via `doctotext_extractor_params_set_parse_embedded_files()`, `setParseEmbeddedFiles()`, or `--no-parse-embedded`.

### Plain Text, Markup & Source Code (Explicit `--txt` / `DOCTOTEXT_PARSER_TXT`)

Automatic encoding detection (`UTF-8`, `GBK`/`GB18030`, `UTF-16LE` via `libcharsetdetect`):
`txt`, `text`, `md`, `markdown`, `log`, `csv`, `css`, `xml`, `xsd`, `xsl`, `json`, `yaml`, `yml`, `toml`, `ini`, `conf`, `cfg`, `c`, `cpp`, `h`, `hpp`, `py`, `java`, `go`, `rs`, `js`, `ts`, `sh`, `bat`, `cmd`, `ps1`, `sql`, `php`, `rb`, `swift`, `kt`, `scala`, `lua`, `r`, `pl`, `asm`, `cmake`, `cs`, etc.

---

## Two-Tier Archive Handling

DocToText supports archives in two clearly separated ways without coupling heavy decompressor libraries (`libarchive` / `unrar`) into the core document parser:

```text
[Top-Level Input File] ──► DOCTOTEXT_PARSER_ARCHIVE? ──► Upper-layer unpacker (e.g. libarchive)
                                                            └─► feeds child buffers into doctotext_process_file_from_buffer_ex()

[Embedded Archive Inside DOC/DOCX/PPTX/RTF/PDF/OFD/UOF]
    └─► doctotext_extractor_params_set_archive_parser_callback()
            └─► Upper-layer unpacks child bytes ──► may re-enter DocToText safely (TLS isolation, depth <= 10)
```

| Category | Supported Formats | Sniffing Method | Handling |
| :--- | :--- | :--- | :--- |
| Compressed & Package Archives | `zip`, `tar`, `gz`, `tgz`, `7z`, `rar`, `bz2`, `tbz2`, `bz`, `tbz`, `xz`, `txz`, `lz`, `tlz`, `lzma`, `tzma`, `z`, `iso`, `jar`, `war`, `ear`, `a`, `ar` | Magic-byte sniffing (`PK`, `ustar`, `1F8B`, `BZh`, `7z`, `Rar!`, `XZ`, `LZIP`, `CD001`, `!<arch>`, etc.) & extension mapping | Top-level inputs identify as `DOCTOTEXT_PARSER_ARCHIVE`; embedded archives inside documents dispatch to `archive_parser_callback` when registered |

---

## API Usage & Code Samples

> Recommendation: Prefer the **pure C API** ([src/doctotext_c_api.h](src/doctotext_c_api.h)) across compiler boundaries (e.g. MinGW DLLs consumed from MSVC) and FFI bindings.
> Compile any C example from the repository root:
> `gcc example.c -I./build -L./build -ldoctotext -Wl,-rpath,./build -o example && ./example`

### 1. Basic File & In-Memory Buffer Extraction (C API)

```c
#include <stdio.h>
#include "doctotext_c_api.h"

void extract_file_and_buffer(const char* path, const char* buf, size_t size)
{
    DocToTextExtractorParams* params = doctotext_create_extractor_params();
    DocToTextException* error = NULL;

    // File extraction (auto-detects format by content & extension)
    DocToTextExtractedData* data = doctotext_process_file(path, params, &error);
    if (data) {
        printf("%s\n", doctotext_extracted_data_get_text(data));
        doctotext_free_extracted_data(data);
    }

    // In-memory buffer extraction (thread-safe across worker pools)
    DocToTextExtractedData* mem_data = doctotext_process_file_from_buffer(buf, size, params, &error);
    if (mem_data) {
        printf("%s\n", doctotext_extracted_data_get_text(mem_data));
        doctotext_free_extracted_data(mem_data);
    }

    if (error) doctotext_free_exception(error);
    doctotext_free_extractor_params(params);
}
```

### 2. Image OCR Callback & Embedded Archive Callback (C API)

DocToText copies returned `const char*` strings immediately upon callback return, so a `thread_local` / caller-managed buffer is safe across multithreaded workers:

```c
#include <stdio.h>
#include "doctotext_c_api.h"

const char* my_image_cb(const char* image_name, const char* buf, size_t size, void* user_data)
{
    printf("[Image] %s (%zu bytes)\n", image_name, size);
    return "[OCR TEXT]"; // Forward bytes to ONNX Runtime / PaddleOCR / Tesseract
}

const char* my_archive_cb(const char* archive_name, const char* buf, size_t size, void* user_data)
{
    printf("[Embedded Archive] %s (%zu bytes)\n", archive_name, size);
    // Unpack with libarchive in memory and optionally re-enter doctotext_process_file_from_buffer_ex()
    return "[EXTRACTED ARCHIVE TEXT]";
}

int main(void)
{
    DocToTextExtractorParams* params = doctotext_create_extractor_params();
    doctotext_extractor_params_set_image_parser_callback(params, my_image_cb, NULL);
    doctotext_extractor_params_set_archive_parser_callback(params, my_archive_cb, NULL);
    doctotext_extractor_params_set_parse_document_images(params, 1);
    doctotext_extractor_params_set_parse_embedded_files(params, 1);

    // Hint original disk path when parsing HTML/MHTML from buffer so relative .files/oledata.mso resolves
    doctotext_extractor_params_set_source_path_hint(params, "/path/to/report.htm");

    DocToTextExtractedData* data = doctotext_process_file("embedded_presentation.pptx", params, NULL);
    if (data) {
        printf("%s\n", doctotext_extracted_data_get_text(data));
        doctotext_free_extracted_data(data);
    }
    doctotext_free_extractor_params(params);
    return 0;
}
```

### 3. Password Callback & Encryption Status Detection (C API)

```c
#include <stdio.h>
#include "doctotext_c_api.h"

const char* my_password_cb(const char* file_hint, int attempt_index, void* user_data)
{
    static const char* kCandidates[] = {"secret123", "123456", NULL};
    if (attempt_index < 0 || attempt_index >= 2) return NULL; // Returning NULL stops retries
    return kCandidates[attempt_index];
}

void parse_encrypted(const char* path)
{
    DocToTextExtractorParams* params = doctotext_create_extractor_params();
    doctotext_extractor_params_set_password_callback(params, my_password_cb, NULL);

    doctotext_status status = DOCTOTEXT_STATUS_OK;
    DocToTextException* error = NULL;
    DocToTextExtractedData* data = doctotext_process_file_ex(path, params, &status, &error);

    if (status == DOCTOTEXT_STATUS_ENCRYPTED) {
        fprintf(stderr, "Encrypted document could not be unlocked: %s\n", path);
    } else if (status == DOCTOTEXT_STATUS_OK && data) {
        printf("%s\n", doctotext_extracted_data_get_text(data));
    }
    if (data) doctotext_free_extracted_data(data);
    if (error) doctotext_free_exception(error);
    doctotext_free_extractor_params(params);
}
```

### 4. Metadata Extraction (C API)

```c
#include <stdio.h>
#include "doctotext_c_api.h"

int main(void)
{
    DocToTextExtractorParams* params = doctotext_create_extractor_params();
    DocToTextMetadata* meta = doctotext_extract_metadata("report.pdf", params, NULL);
    if (meta) {
        printf("Author: %s | Pages: %zu | Words: %zu\n",
               doctotext_metadata_author(meta),
               doctotext_metadata_pages_count(meta),
               doctotext_metadata_words_count(meta));
        doctotext_free_metadata(meta);
    }
    doctotext_free_extractor_params(params);
    return 0;
}
```

### 5. Format Sniffing & Encoding Detection (C API)

```c
#include <stdio.h>
#include <string.h>
#include "doctotext_c_api.h"

int main(void)
{
    doctotext_parser_type parser_type = DOCTOTEXT_PARSER_AUTO;
    if (doctotext_parser_type_by_file_content("unknown_file.dat", &parser_type)) {
        printf("Detected parser ID: %d\n", parser_type);
    }

    const char* sample = "UTF-8/GBK encoding test sample.";
    printf("Buffer encoding: %s\n", doctotext_detect_encoding(sample, strlen(sample)));

    const char* file_enc = doctotext_detect_file_encoding("legacy_script.css");
    printf("File encoding: %s\n", file_enc ? file_enc : "Unknown");
    return 0;
}
```

### 6. C++ & Python (`ctypes`) Snippets

```cpp
// Linux x86_64 uses -D_GLIBCXX_USE_CXX11_ABI=0:
// g++ -D_GLIBCXX_USE_CXX11_ABI=0 example.cpp -I./build -L./build -ldoctotext -Wl,-rpath,./build -o example
#include <iostream>
#include "plain_text_extractor.h"

int main()
{
    doctotext::PlainTextExtractor extractor;
    std::string text;
    if (extractor.processFile("document.docx", text)) {
        std::cout << text << std::endl;
    }
    return 0;
}
```

```python
import ctypes

lib = ctypes.CDLL("./build/libdoctotext.so")  # or doctotext.dll on Windows
lib.doctotext_create_extractor_params.restype = ctypes.c_void_p
lib.doctotext_free_extractor_params.argtypes = [ctypes.c_void_p]
lib.doctotext_process_file.argtypes = [ctypes.c_char_p, ctypes.c_void_p, ctypes.c_void_p]
lib.doctotext_process_file.restype = ctypes.c_void_p
lib.doctotext_extracted_data_get_text.argtypes = [ctypes.c_void_p]
lib.doctotext_extracted_data_get_text.restype = ctypes.c_char_p
lib.doctotext_free_extracted_data.argtypes = [ctypes.c_void_p]

def extract_text(path: str) -> str:
    params = lib.doctotext_create_extractor_params()
    data = lib.doctotext_process_file(path.encode("utf-8"), params, None)
    text = ""
    if data:
        text = lib.doctotext_extracted_data_get_text(data).decode("utf-8", errors="ignore")
        lib.doctotext_free_extracted_data(data)
    lib.doctotext_free_extractor_params(params)
    return text
```

---

## Command-Line Interface (CLI)

**Core lightweight CLI (`doctotext` — zero OCR dependencies):**
```bash
./build/doctotext sample.docx
./build/doctotext --compact-whitespace paper.pdf
./build/doctotext --ofd notice.ofd             # Also supports --uof, --xps, --cebx, --officexml
./build/doctotext --txt app.css                # Plain text / code with charset detection
./build/doctotext --meta paper.pdf             # Extract document metadata
```

**Enhanced offline OCR CLI (`doctotext-enh` — built-in PP-OCRv6, full options in [enh/README.md](enh/README.md)):**
```bash
./doctotext-enh scanned_image.pdf
./doctotext-enh --ocr-tag embedded_image.docx
./doctotext-enh --ocr-card id_or_receipt.png   # Dedicated card / seal / key-value layout mode
./doctotext-enh --no-ocr report.pdf            # Disable OCR completely (pure-text docs also lazy-skip)
./doctotext-enh --no-ocr-auto-rotate scan.png  # 360-deg orientation recovery is enabled by default
./doctotext-enh --ocr-profile=medium --ocr-models=/path/to/ppocr_v6 scan.pdf
```

---

## Prebuilt Binary Runtime Requirements

- **Linux (`x86_64` / `arm64` / `x86`)**: Built in **Ubuntu 20.04** containers and gated on `GLIBC <= 2.31`, `GLIBCXX <= 3.4.28`, `CXXABI <= 1.3.12` (compatible with **Ubuntu 20.04+**, Debian 11+, RHEL/AlmaLinux/Rocky 9+). Non-base shared dependencies are bundled via `$ORIGIN` / `$ORIGIN/lib`.
- **Windows**: Core `doctotext` supports 64-bit (`win64`) and 32-bit (`win32`); `doctotext-enh` (`x64`) requires **64-bit Windows 10 / 11 / Server 2016+** with **Microsoft Visual C++ 2015–2022 (x64) Redistributable** (required by ONNX Runtime 1.20.0; Windows 7 and 32-bit Windows are unsupported for `doctotext-enh`).

---

## Building from Source

### Linux (`x86_64` / `arm64`)

```bash
# Ubuntu / Debian (x86_64)
sudo apt-get update && sudo apt-get install -y build-essential pkg-config libxml2-dev zlib1g-dev doxygen
make -j$(nproc)

# ARM64 / aarch64 (builds static 3rdparty deps without linking system mimetic/htmlcxx/wv2)
sudo apt-get update && sudo apt-get install -y build-essential autoconf automake libtool pkg-config cmake \
  doxygen git curl unzip flex bison libxml2-dev zlib1g-dev libgsf-1-dev libglib2.0-dev
JOBS=$(nproc) ./scripts/build_3rdparty_arm64.sh
ARCH=aarch64-linux make -j$(nproc)
```
Build outputs (`doctotext`, `libdoctotext.so`, C/C++ headers) are written to `build/`.

### Enhanced Offline OCR CLI (`doctotext-enh`)

After building `libdoctotext` (`RUN_TESTS=0 make -j$(nproc)`), fetch prebuilt ONNX Runtime 1.20.0 + minimal static OpenCV 4.10.0 (with bundled OpenJPEG) and build with CMake (packaging scripts & full guide in [enh/README.md](enh/README.md)):

```bash
python3 scripts/fetch_enh_deps.py --platform linux-x86_64   # or linux-arm64 / windows-x64
cmake -S enh -B enh/build_test -DCMAKE_BUILD_TYPE=Release -DBUILD_ENH_TESTS=ON
cmake --build enh/build_test -j$(nproc)
(cd enh/build_test && ctest --output-on-failure)
```

### Windows (MSYS2 + MinGW-w64) & macOS

```bash
# MSYS2 MinGW-w64 shell:
pacman -Syu && pacman -S base-devel git mingw-w64-x86_64-toolchain doxygen unzip
ARCH=win64 make -j4   # or ARCH=win32 make -j4

# macOS:
brew install doxygen libffi zlib xz gcc
make -j$(sysctl -n hw.ncpu)
```

---

## Verification & Testing

- **Core Regression Suites**:
  ```bash
  make test
  ```
- **Enhanced Unit & CLI Integration Suite (12 CTest targets)**:
  ```bash
  ctest --test-dir enh/build_test --output-on-failure
  ```
- **OCR / Image Runner**:
  ```bash
  make test_img
  LD_LIBRARY_PATH=./build ./tests/test_img_runner tests_img/embedded_image2.pdf
  ```
- **Side-by-Side Document Inspector (`examples/viewer/`)**:
  ```bash
  ./examples/run_viewer.sh
  # Optional: ./examples/run_viewer.sh --port 9000 --dir ./tests --tika-jar /path/to/tika-app.jar
  ```
  Web workbench comparing DocToText / PP-OCRv6 against Apache Tika alongside original PDF/Office rendering (see [examples/README.md](examples/README.md)).

---

## License & Credits

- Originally developed by [SILVERCODERS](http://silvercoders.com/) (2006–2013).
- Modernized by lithiumFlower (2020–2022).
- Enhanced and maintained by [lilucpp](https://github.com/lilucpp) (2025–present).

Licensed under the GNU General Public License version 2 (GPL-2.0). See [COPYING.GPL](COPYING.GPL).
