# DocToText-Enhanced (DocToText-enh)

[English](README.md) | [简体中文](README_zh.md)

[![Release](https://img.shields.io/github/v/release/lilucpp/doctotext?include_prereleases)](https://github.com/lilucpp/doctotext/releases)
[![Build and Release](https://github.com/lilucpp/doctotext/actions/workflows/build.yml/badge.svg)](https://github.com/lilucpp/doctotext/actions/workflows/build.yml)
[![License: GPL v2](https://img.shields.io/badge/License-GPL_v2-blue.svg)](COPYING.GPL)

DocToText-Enhanced (DocToText-enh) is an actively maintained evolution of SILVERCODERS DocToText. Written in pure C/C++ with no JVM or Python runtime dependency, it extracts plain text, annotations, and metadata from Microsoft Office (DOC, DOCX, XLS, XLSB, XLSX, PPT, PPTX), OpenDocument (ODT, ODS, ODP), PDF, RTF, HTML, EML, iWork, source code, and images. It includes both the ultra-lightweight core library (`libdoctotext` / `doctotext`) with callback-based OCR and the standalone **`doctotext-enh` CLI** ([`enh/`](enh/README.md)) with built-in offline **PP-OCRv6** (ONNX Runtime + minimal static OpenCV).

Compared with the original SILVERCODERS (0.2.x) and lithiumFlower releases, DocToText-enh adds OFD/UOF/XPS/CEBX/OfficeXML/MHTML parsing, password decryption callbacks, PDF 2D reading-order and multi-column sorting, PDF attachments/annotations/forms/JPX (JPEG 2000) extraction, callback-based OCR & reentrant archive callbacks for embedded objects and archives (depth up to 10), the out-of-the-box **`doctotext-enh`** offline OCR CLI (with lazy model loading, noise filtering, EXIF and default-on 360° rotation recovery, table/XY-Cut layout reconstruction, multi-page TIFF, animated GIF, FITS/PIX/DIB support), static thread-safe MIME parsing (vendored `mimetic`), public format-sniffing and encoding-detection C APIs, and a local comparison viewer against Apache Tika.

---

## What's New in v5.1.8 (Since v5.1.7)

- **New Document & E-Document Formats**:
  - **OFD / UOF / CEBX**: Native parsers for `.ofd`, `.uof` (1.x/2.x/3.x with UOF 1.x Base64 image/attachment decoding and Yozo UOF 3.0 SM3/SM4 decryption via vendored `gmssl_lite`), and Founder Apabi **CEBX** (`.cebx` fixed-layout text, embedded image OCR, and encryption detection).
  - **XPS / Office XML / MHTML**: Added MS-XPS & OpenXPS (`.xps`/`.oxps`) layout recovery + OCR, Office 2003 XML ML & Flat OPC (`officexml_parser`), plus `.mhtml`/`.mht` and Microsoft Office companion folder (`.mso` / `.htm`) parsing.
- **Decryption & Password Callbacks**:
  - Added password callback API (`setPasswordCallback()` / `doctotext_extractor_params_set_password_callback()`) and decryption for password-protected DOC, XLS, PPT, OOXML, XLSB, and PDF documents alongside `DOCTOTEXT_STATUS_ENCRYPTED` reporting.
- **PDF & Image OCR Upgrades (`doctotext` & `doctotext-enh`)**:
  - **ISO 32000-1 PDF image pipeline**: Added chained stream filters (`/A85`/`/Fl`/`/DCT`/`/RL`/`/JPX`), PNG Predictor 10–15, Indexed 4-bit, CMYK+SMask, Inline `BI`/`ID`/`EI` images, stamp `/AP` appearance streams, and real JPEG 2000 (`JPXDecode` / `.jp2`/`.j2k`/`.jpx`/`.jpc`) via bundled OpenJPEG in minimal static OpenCV builds.
  - **Raster decoders & default 360° OCR auto-rotate**: Added zero-dependency `.dib` (headerless DIB), `.fit`/`.fits` (FITS), and `.pix` (Alias PIX) decoders; `PPOCRv6Engine` now enables 90°/270°/180° orientation recovery and per-box 180° retry by default (with cached Top-3 probing and empty-box-aware confidence averaging; disable with `--no-ocr-auto-rotate` / `auto_rotate=0`).
- **Embedded Extraction, Archive Callback & Thread Safety**:
  - Added reentrant `archive_parser_callback` (`doctotext_extractor_params_set_archive_parser_callback()`) with TLS isolation, raised recursion bound `kMaxEmbedDepth` from `4` to `10`, supported case-insensitive OLE streams, OLE1 `Ole10Native`/`PBrush`, OLE2 `EmbeddedOdf`, and tolerant PPT `ExOleObjStg` zlib fallback.
  - Vendored lock-free thread-safe `mimetic 0.9.8` statically into `3rdparty/mimetic_src` (removing the external `libmimetic.so` dependency).
  - Expanded archive sniffing (`DOCTOTEXT_PARSER_ARCHIVE`) to recognize `.jar`, `.war`, `.ear`, `.a`, `.ar`, `.iso`, `.lz`, and `.lzma`.
- **Cross-Platform CI Hardening**:
  - Added `.gitattributes` enforcing binary/`-text` preservation across `tests/` and `tests_img/` so ASCII-encoded PDFs (such as `/A85` inline images) and binary archive fixtures do not get CRLF-mangled under Windows `core.autocrlf=true`.

---

## Architecture Highlights

- Core Library + Standalone Offline OCR CLI:
  - Core `libdoctotext` / `doctotext` does not bundle an OCR engine—it keeps zero heavy dependencies and forwards raw image bytes (standalone images or embedded graphics) to your custom callback (`doctotext_extractor_params_set_image_parser_callback()`) and stitches recognized text back in reading order.
  - Standalone **`doctotext-enh`** (`enh/main_enh.cpp`, see [enh/README.md](enh/README.md)) embeds **PP-OCRv6** (`ONNX Runtime` + minimal static `OpenCV` + `stb_image`, ~6.1 MB `tiny` models) for zero-setup offline OCR with lazy initialization (`LazyOcrContext` — zero inference overhead on pure-text documents), 3-level icon/blank filtering, EXIF & 360° rotation recovery (`--[no-]ocr-auto-rotate`, enabled by default), table/XY-Cut multi-column layout reconstruction, and hot-swappable `tiny` / `medium` / `high` model profiles (`--ocr-profile`, `--ocr-models`, `DOCTOTEXT_OCR_MODELS`).
- Unified Native Extraction: Combines native parsers for legacy binary Office, OpenXML, ODF, PDF, and iWork with automatic encoding detection (UTF-8, GBK/GB18030, UTF-16LE) via libcharsetdetect.
- C ABI First: The pure C interface (doctotext_c_api.h, __cdecl on Win32) is recommended over C++ across compiler boundaries (such as MinGW DLLs used from MSVC) and for FFI bindings in Python, Go, Rust, and C#.
- Portable Packaging: On Linux, binaries and shared libraries use $ORIGIN runpaths to locate bundled libraries in the same directory; on Windows, DLLs load from the adjacent directory—no root installation or LD_LIBRARY_PATH required.

---

## Comparison with Upstream

Originally created by SILVERCODERS (2006–2013) and updated by lithiumFlower (2020–2022), this maintained branch (lilucpp) focuses on reliable document ingestion and text indexing:

| Capability / Feature | Original (SILVERCODERS 0.2.x) | lithiumFlower Fork | This Branch (DocToText-enh) |
| :--- | :---: | :---: | :--- |
| PDF Embedded Image & Scan Callbacks | Unsupported | Unsupported | Extracts and dispatches via callback (JPEG, Flate, PNG, BMP, JBIG2, CCITT G3/G4) |
| PDF 2D Reading Order & Multi-Column | None | None | Geometry-based reading order, formula baseline grouping, column splitting, footer dedup |
| PDF Attachments, Annotations & Forms | None | None | Extracts PDF attachments, annotations, form objects, and text fields |
| Recursive Embedded Documents | Basic DOC/XLS only | Basic DOC/XLS only | Recursive DOC/DOCX/XLS/XLSX/PPT/PPTX/ODF/RTF/PDF with depth and size bounds |
| Legacy Office & Modern iWork | Partial | Partial | Legacy Excel, textboxes, Word equation fields, SmartArt, alternate rels, iWork 13/18+ |
| Dual-Layer Searchable PDF Dedup | None | None | Automatically skips redundant OCR on background scan layers |
| Pure Scanned PDF Fallback | Empty output | Empty output | Automatically dispatches page images to the user OCR callback |
| Encrypted File Detection & Status | Generic failure | Generic failure | Decrypts default-key OOXML and empty-password PDFs; exposes encrypted status code |
| Standalone Image Dispatch | Unsupported | Unsupported | Identifies PNG, JPG, WebP, BMP, TIFF, GIF and dispatches to user callback |
| Built-in Offline OCR CLI (`doctotext-enh`) | None | None | Self-contained PP-OCRv6 CLI with lazy init, noise filter, EXIF/rotation recovery, table/XY-Cut layout, multi-page TIFF/GIF |
| Magic-Byte Sniffing & HTML Fragments | Extension / full HTML only | Extension biased | Fast header sniffing, archive type identification, headless HTML fragments |
| Charset Auto-Detection C API | Internal only | Internal only | Exported public C API via libcharsetdetect |
| Cross-Compiler C ABI Stability | ABI issues across compilers | Unstable FFI | Pure C ABI (__cdecl) and self-contained shared library |
| Portable Deployment | System install required | Manual paths | Self-contained directory layout |
| Side-by-Side Comparison Viewer | None | None | Zero-dependency web viewer comparing output with Apache Tika |
| Multi-Platform CI/CD | None | Basic | Automated GitHub Actions build, test, and release workflows |

---

## Format Support Matrix

### Compound & Structured Documents

| Format Family | Extensions | Parser Engine | In-Place Embedded Images | Metadata & Notes |
| :--- | :--- | :--- | :---: | :---: |
| Microsoft Office (Legacy) | doc, xls, xlsb, ppt | Native OLE2 / BIFF | Yes | Yes |
| Office Open XML & Office XML | docx, xlsx, pptx, xml (2003 ML / Flat OPC) | Native XML / Unzip / OfficeXML | Yes | Yes |
| OpenDocument (ODF) | odt, ods, odp, odg, fodt, fods, fodp | Native XML / ZIP / Flat | Yes | Yes |
| Electronic & Fixed-Layout Docs | ofd, uof, cebx, xps, oxps | Native OFD / UOF / CEBX / XPS Parsers | Yes (OFD/UOF/XPS/CEBX) | UOF 3.0 SM4 decryption, CEBX encryption detection |
| Apple iWork | pages, numbers, key | Native XML & .iwa (Snappy/Protobuf) | - | Text only (09 & 13/18+) |
| Portable Document Format | pdf (Typeset text & Scans) | Native PDFParser | Yes (2D In-Place, JP2/JPX & Scan Fallback) | Yes |
| Web & Rich Text | html, htm, rtf | HTML / RTF Parser | Embedded RTF OLE & `.mso` | Headless HTML fragments, Hyperlinks |
| Email & MHTML | eml (RFC 822), mhtml, mht | Static Thread-Safe Mimetic | Embedded Attachments/Images | Headers & Parts |

### Standalone Images (Callback-Based — User-Implemented Parsing)

| Category | Supported Formats | Detection Method | Handling |
| :--- | :--- | :--- | :--- |
| Raster Images | png, jpg, jpeg, webp, bmp, dib, tiff, tif, jfif, gif, jp2, j2k, jpx, jpc, fit, fits, pix, pnm | Magic byte sniffing (png/jpg/jfif/webp/bmp/dib/tiff/gif/jp2/j2k/fits) & extension/header sniffing (pix/pnm) | Dispatched as raw bytes to user callback (DOCTOTEXT_PARSER_IMAGE) |

> How Image Parsing & Controls Work
>
> - **Core `libdoctotext` / `doctotext`**: Does not bundle an OCR engine. Image handling, embedded files, and document images are controlled independently (`parse_document_images` defaults to `false`/`0` in the C/C++ API and core CLI).
> - Standalone Image Files (`DOCTOTEXT_PARSER_IMAGE`): Register an image callback via `doctotext_extractor_params_set_image_parser_callback()` (C API) or `PlainTextExtractor::setImageParserCallback()` (C++ API) and implement image parsing/OCR yourself. If no callback is registered, processing a standalone image returns an error (`DOCTOTEXT_STATUS_ERROR`).
> - Images Inside Documents (`parse_document_images`, default `false`/`0`): To also dispatch images embedded inside documents (`DOC`, `DOCX`, `XLS`, `XLSX`, `PPT`, `PPTX`, `ODF`, `PDF`, or nested objects) to your callback, explicitly enable `doctotext_extractor_params_set_parse_document_images(params, 1)` (C API), `setParseDocumentImages(true)` (C++ API), or `--parse-doc-images` (core CLI).
> - Embedded Files/Objects (`parse_embedded_files`, default `true`/`1`): Controlled separately via `doctotext_extractor_params_set_parse_embedded_files()` / `setParseEmbeddedFiles()` / `--no-parse-embedded`.
> - **Enhanced CLI (`doctotext-enh`)**: Enables both `parse_embedded_files` and `parse_document_images` plus the built-in PP-OCRv6 engine by default (use `--no-ocr` to skip OCR cleanly or `--ocr-tag` to tag recognized image blocks as `[图片文字: ...]`).

### Plain Text, Source Code & Data (Explicit --txt / DOCTOTEXT_PARSER_TXT)

Provides automatic multi-encoding detection (UTF-8, GBK, GB18030, UTF-16LE):
* Stylesheets & Markup: css, xml, xsd, xsl, csv
* Configuration: json, yaml, yml, toml, ini, conf, cfg
* Code & Scripts: c, cpp, h, hpp, py, java, go, rs, js, ts, sh, bat, cmd, ps1, sql, php, rb, swift, kt, scala, lua, r, pl, asm, cmake, cs, d, etc.
* Text & Documentation: txt, text, md, markdown, log

### Archive Formats (Format Sniffing Only — Extraction Delegated to Upper Layer)

| Category | Supported Extensions | Sniffing Method | Status |
| :--- | :--- | :--- | :--- |
| Compressed Archives | zip, tar, gz, tgz, 7z, rar, bz2, tbz2, xz, txz, z, lz, lzma, iso, jar, war, ear, a, ar | Binary magic bytes (PK, ustar, 1F8B, BZh, 7z, Rar!, XZ, CD001, `!<arch>`, etc.) | Format sniffing supported (`DOCTOTEXT_PARSER_ARCHIVE`); embedded archives inside documents can be handled via `doctotext_extractor_params_set_archive_parser_callback()` |

> Architectural Rationale: Why DocToText Does Not Unpack Archives
>
> DocToText intentionally scopes itself to single-document and standalone-image extraction rather than bundling archive traversal (libarchive / 7z / unrar):
> 1. Fault & Crash Isolation: Malformed containers, corrupted compression streams, or zip bombs can trigger OOM or native crashes; keeping extraction outside DocToText prevents container-level bugs from crashing single-document parsers or the host application.
> 2. Per-Item Timeout & Memory Governance: A single archive may wrap thousands of mixed files (plain text alongside heavy scanned PDFs) whose traversal time cannot share a flat single-document timeout.
> 3. Recommended Upper-Layer Pattern:
>    - Dedicated Unpacker Process (libarchive): Recursively streams nested containers (.zip/.7z/.tar/.rar/.gz/.bz2/.xz/.lzma) purely in memory without writing temp files, skips disabled extensions before decompression, and enforces heartbeat/backpressure control.
>    - Isolated Parser Worker Pool (DocToText Buffer C API): Dispatches each extracted file buffer via doctotext_process_file_from_buffer_ex() (with optional doctotext_extractor_params_set_image_parser_callback() OCR) into isolated parser workers. A crash or timeout on one entry only recycles that worker while the unpacker continues streaming the rest.

---

## API Usage & Code Samples

> Recommendation: Use the C API (doctotext_c_api.h) for production systems and cross-compiler environments (e.g., MinGW-built DLL called from MSVC applications).
> Build & Run C examples (from repo root): gcc example.c -I./build -L./build -ldoctotext -Wl,-rpath,./build -o example && ./example

### 1. Basic File Extraction (C API - Recommended)

```c
#include <stdio.h>
#include "doctotext_c_api.h"

int main()
{
    DocToTextExtractorParams* params = doctotext_create_extractor_params();
    DocToTextException* error = NULL;

    // Process file (auto-detects format)
    DocToTextExtractedData* data = doctotext_process_file("sample.docx", params, &error);

    if (data) {
        const char* text = doctotext_extracted_data_get_text(data);
        printf("Extracted Text:\n%s\n", text);
        doctotext_free_extracted_data(data);
    } else if (error) {
        size_t count = doctotext_exception_error_messages_count(error);
        for (size_t i = 0; i < count; ++i) {
            fprintf(stderr, "Error: %s\n", doctotext_exception_get_error_message(error, i));
        }
        doctotext_free_exception(error);
    }

    doctotext_free_extractor_params(params);
    return 0;
}
```

### 2. In-Memory Buffer Extraction (C API)

```c
#include <stdio.h>
#include <stdlib.h>
#include "doctotext_c_api.h"

void extract_from_memory(const char* buffer, size_t size)
{
    DocToTextExtractorParams* params = doctotext_create_extractor_params();
    DocToTextException* error = NULL;

    DocToTextExtractedData* data = doctotext_process_file_from_buffer(buffer, size, params, &error);
    if (data) {
        printf("%s\n", doctotext_extracted_data_get_text(data));
        doctotext_free_extracted_data(data);
    }
    if (error) doctotext_free_exception(error);
    doctotext_free_extractor_params(params);
}
```

### 3. User-Implemented Image Parser Callback (C API)

Register a callback with doctotext_extractor_params_set_image_parser_callback() (or PlainTextExtractor::setImageParserCallback() in C++) to decode/OCR image bytes yourself. Standalone image files use the callback automatically once set; for images inside documents (PDF/DOCX/PPTX/XLSX/ODF), also enable doctotext_extractor_params_set_parse_document_images(params, 1) (disabled by default). DocToText copies the returned const char* immediately after the callback returns (so a thread_local or caller-managed buffer is safe across multithreaded calls):

```c
#include <stdio.h>
#include <string.h>
#include "doctotext_c_api.h"

// Invoked for standalone images or (when parse_document_images is enabled) graphics in PDF/DOCX/PPTX/XLSX/ODF.
// Implement your own image parsing / OCR logic here and return UTF-8 text (or "" / NULL).
const char* my_image_parser_callback(const char* image_name, const char* buffer, size_t size, void* user_data)
{
    printf("[Image Dispatched] %s (%zu bytes)\n", image_name, size);
    // Forward buffer to your own Tesseract, ONNX Runtime, PaddleOCR, or Vision API pipeline:
    return "[OCR TEXT: Simulated recognition]";
}

int main()
{
    DocToTextExtractorParams* params = doctotext_create_extractor_params();
    doctotext_extractor_params_set_image_parser_callback(params, my_image_parser_callback, NULL);
    doctotext_extractor_params_set_parse_document_images(params, 1);

    DocToTextExtractedData* data = doctotext_process_file("embedded_presentation.pptx", params, NULL);
    if (data) {
        printf("%s\n", doctotext_extracted_data_get_text(data));
        doctotext_free_extracted_data(data);
    }
    doctotext_free_extractor_params(params);
    return 0;
}
```

### 4. Metadata Extraction (C API)

```c
#include <stdio.h>
#include "doctotext_c_api.h"

int main()
{
    DocToTextExtractorParams* params = doctotext_create_extractor_params();
    DocToTextMetadata* meta = doctotext_extract_metadata("report.pdf", params, NULL);

    if (meta) {
        printf("Author: %s\n", doctotext_metadata_author(meta));
        printf("Page Count: %zu\n", doctotext_metadata_pages_count(meta));
        printf("Word Count: %zu\n", doctotext_metadata_words_count(meta));
        doctotext_free_metadata(meta);
    }
    doctotext_free_extractor_params(params);
    return 0;
}
```

### 5. File Format Sniffing & Character Encoding Detection (C API)

```c
#include <stdio.h>
#include <string.h>
#include "doctotext_c_api.h"

int main()
{
    // A. File type detection via short-circuit binary header sniffing
    doctotext_parser_type parser_type = DOCTOTEXT_PARSER_AUTO;
    if (doctotext_parser_type_by_file_content("unknown_document.dat", &parser_type)) {
        printf("Detected document format type ID: %d\n", parser_type);
    }

    // B. Standalone character encoding detection
    // Recommended sample buffer size: 4 KB to 16 KB (fast ~0.04ms with >99% confidence)
    const char* sample_text = "中文编码测试文本，自动检测编码。";
    const char* enc = doctotext_detect_encoding(sample_text, strlen(sample_text));
    printf("Detected memory buffer encoding: %s\n", enc);

    // C. File character encoding detection (automatically samples the initial 16 KB)
    const char* file_enc = doctotext_detect_file_encoding("legacy_script.css");
    printf("Detected file encoding: %s\n", file_enc ? file_enc : "Unknown");

    return 0;
}
```

### 6. C++ API (Alternative)

```cpp
// On x86_64 Linux, libdoctotext.so is built with -D_GLIBCXX_USE_CXX11_ABI=0:
// g++ -D_GLIBCXX_USE_CXX11_ABI=0 example.cpp -I./build -L./build -ldoctotext -Wl,-rpath,./build -o example && ./example
#include <iostream>
#include <string>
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

### 7. Python Integration for RAG / LLM Pipelines (via ctypes)

DocToText can be called directly from Python using the standard library ctypes module with zero third-party dependencies and native C++ speed:

```python
import ctypes

# Load native shared library (libdoctotext.so on Linux, doctotext.dll on Windows)
lib = ctypes.CDLL("./build/libdoctotext.so")

lib.doctotext_create_extractor_params.restype = ctypes.c_void_p
lib.doctotext_free_extractor_params.argtypes = [ctypes.c_void_p]
lib.doctotext_process_file.argtypes = [ctypes.c_char_p, ctypes.c_void_p, ctypes.c_void_p]
lib.doctotext_process_file.restype = ctypes.c_void_p
lib.doctotext_extracted_data_get_text.argtypes = [ctypes.c_void_p]
lib.doctotext_extracted_data_get_text.restype = ctypes.c_char_p
lib.doctotext_free_extracted_data.argtypes = [ctypes.c_void_p]

def extract_document_text(file_path: str) -> str:
    params = lib.doctotext_create_extractor_params()
    data = lib.doctotext_process_file(file_path.encode("utf-8"), params, None)
    text = ""
    if data:
        text = lib.doctotext_extracted_data_get_text(data).decode("utf-8", errors="ignore")
        lib.doctotext_free_extracted_data(data)
    lib.doctotext_free_extractor_params(params)
    return text

# Extract text with native speed for LLM embedding, chunking, or search indexing:
text = extract_document_text("example.docx")  # Also supports .pdf, .xlsx, .pptx, .doc, etc.
print(text)
```

### 8. Status & Encryption Detection (C API)

```c
#include <stdio.h>
#include "doctotext_c_api.h"

void parse_with_status(const char* path)
{
    DocToTextExtractorParams* params = doctotext_create_extractor_params();
    doctotext_status status = DOCTOTEXT_STATUS_OK;
    DocToTextException* error = NULL;

    DocToTextExtractedData* data = doctotext_process_file_ex(path, params, &status, &error);
    if (status == DOCTOTEXT_STATUS_ENCRYPTED) {
        fprintf(stderr, "Document is password-protected: %s\n", path);
    } else if (status == DOCTOTEXT_STATUS_OK && data) {
        printf("%s\n", doctotext_extracted_data_get_text(data));
    }
    if (data) doctotext_free_extracted_data(data);
    if (error) doctotext_free_exception(error);
    doctotext_free_extractor_params(params);
}
```

### 9. Command-Line Interface (CLI)

**Core lightweight CLI (`doctotext` — no bundled OCR runtime):**
```bash
# Extract text to standard output
./build/doctotext sample.docx

# Normalize excess PDF / layout whitespace
./build/doctotext --compact-whitespace paper.pdf

# Parse code, CSS, or plain text with automatic encoding detection
./build/doctotext --txt app.css

# Extract document metadata
./build/doctotext --meta paper.pdf

# Unix stream processing pipeline
./build/doctotext report.doc | grep -i "confidential" | head -n 10
```

**Enhanced offline OCR CLI (`doctotext-enh` — built-in PP-OCRv6, see [enh/README.md](enh/README.md)):**
```bash
# Extract text + embedded documents + scanned PDF / embedded image OCR out of the box
./doctotext-enh scanned_image.pdf
./doctotext-enh --ocr-tag embedded_image.docx

# Pure-text fast path (disable OCR completely; pure-text docs also lazy-skip OCR automatically)
./doctotext-enh --no-ocr report.pdf

# 360-deg rotation recovery is enabled by default (disable via --no-ocr-auto-rotate); switch model profile (tiny | medium | high)
./doctotext-enh rotated_scan.png
./doctotext-enh --no-ocr-auto-rotate normal_scan.png
./doctotext-enh --ocr-profile=medium --ocr-models=/path/to/ppocr_v6 scan.pdf
```

---

## Prebuilt Binary Runtime Requirements

- **Linux (`x86_64` / `arm64` / `x86`)**: Built inside **Ubuntu 20.04** containers and gated on ABI ceilings (`GLIBC <= 2.31`, `GLIBCXX <= 3.4.28`, `CXXABI <= 1.3.12`), requiring target systems with `GLIBC >= 2.31`, `GLIBCXX >= 3.4.28`, and `CXXABI >= 1.3.12` (compatible with **Ubuntu 20.04+**, Debian 11+, RHEL/AlmaLinux/Rocky 9+). Non-base shared libraries are bundled via `$ORIGIN/lib` for `doctotext-enh`.
- **Windows**: Core `doctotext` binaries support 64-bit (`win64`) and 32-bit (`win32`) Windows; `doctotext-enh` (`x64`) requires **64-bit Windows 10 / 11 / Server 2016+** (API floor: Windows 8 / Server 2012) with **Microsoft Visual C++ 2015–2022 (x64) Redistributable** (required by ONNX Runtime 1.20.0; Windows 7 and 32-bit Windows are not supported for `doctotext-enh`).

---

## Building from Source

### Linux (Ubuntu / Debian)

Install build prerequisites:
```bash
# x86_64
sudo apt-get update && sudo apt-get install -y build-essential pkg-config libxml2-dev zlib1g-dev doxygen

# ARM64 / aarch64
sudo apt-get update && sudo apt-get install -y build-essential autoconf automake libtool pkg-config cmake doxygen \
  libxml2-dev zlib1g-dev libmimetic-dev libhtmlcxx-dev libgsf-1-dev libglib2.0-dev
```

Build:
```bash
make -j$(nproc)
```
Outputs (doctotext, libdoctotext.so, headers) are placed in build/.

### Enhanced Offline OCR CLI (`doctotext-enh`)

After building `libdoctotext` above (`RUN_TESTS=0 make -j4`), fetch the prebuilt ONNX Runtime 1.20.0 + minimal static OpenCV 4.10.0 dependencies and build `doctotext-enh` with CMake (full details, CTest suite, and Linux/Windows packaging scripts in [enh/README.md](enh/README.md)):

```bash
python3 scripts/fetch_enh_deps.py --platform linux-x86_64   # or linux-arm64 / windows-x64
cmake -S enh -B enh/build_test -DCMAKE_BUILD_TYPE=Release -DBUILD_ENH_TESTS=ON
cmake --build enh/build_test -j4
(cd enh/build_test && ctest --output-on-failure)
```

### Windows (MSYS2 + MinGW-w64)

From an MSYS2 MinGW-w64 shell:
```bash
pacman -Syu && pacman -S base-devel git mingw-w64-x86_64-toolchain doxygen unzip

# 64-bit Windows:
ARCH=win64 make -j4

# 32-bit Windows:
ARCH=win32 make -j4
```

### macOS

```bash
brew install doxygen libffi zlib xz gcc
make -j$(sysctl -n hw.ncpu)
```

---

## Verification & Testing

- Regression Unit Tests:
  ```bash
  make test
  ```
  Executes regression suites across binary OLE, OOXML, ODF, and multi-encoding plain text files.

- OCR & Image Extraction Tests:
  ```bash
  make test_img
  # Or test a single document directly:
  LD_LIBRARY_PATH=./build ./tests/test_img_runner tests_img/embedded_image2.pdf
  ```
  Parses documents with embedded images, standalone picture files (PNG, JPEG, WebP, BMP, TIFF, GIF), and scanned PDFs under tests_img/, printing in-place OCR extraction results.

- Side-by-Side Document Inspector (examples/viewer):
  ```bash
  ./examples/run_viewer.sh
  # Optional: ./examples/run_viewer.sh --port 9000 --dir ./tests --tika-jar /path/to/tika-app.jar
  ```
  Launches a zero-dependency web workbench with left-pane source preview (PDF plugin / pdftoppm page raster / LibreOffice Office-to-PDF) and right-pane DocToText / PP-OCRv6 / Apache Tika comparison. See [examples/README.md](examples/README.md) for deployment dependencies.

---

## License & Credits

- Originally developed by [SILVERCODERS](http://silvercoders.com/) (2006–2013).
- Modernized and maintained by lithiumFlower (2020–2022).
- Enhanced and maintained by [lilucpp](https://github.com/lilucpp) (2025–present).

Licensed under the GNU General Public License version 2 (GPL-2.0). See [COPYING.GPL](COPYING.GPL).
