# Introducing `doctotext-enh`: A Self-Contained C++17 CLI for Document Extraction + Offline PP-OCRv6 (No JVM, No Python)

After our earlier post on replacing Apache Tika with pure C/C++ (`DocToText`), a common follow-up question was:

> *"Can I get a single ready-to-run CLI binary that extracts structured text, embedded attachments, and scanned/image text out of the box—without writing C callbacks or setting up Python/JVM?"*

That is **`doctotext-enh`** (`enh/main_enh.cpp`), now available in **v5.1.7** as self-contained archives for **Linux (x86_64 / ARM64)** and **Windows (x64)**.

---

## Highlights

- **Unified Document + Scan/Image Extraction**: Supports `DOC, XLS, XLSB, PPT, DOCX, XLSX, PPTX, ODF, iWork, RTF, PDF, EML, HTML` plus standalone images (`PNG, JPG, WebP, BMP, TIFF, GIF`), with recursive embedded file parsing and inline image OCR enabled by default (`--ocr-tag` marks image text explicitly).
- **Lazy OCR Initialization (`LazyOcrContext`)**: ONNX Runtime sessions and PP-OCRv6 models are loaded *only* when a real image needs OCR. Pure-text documents pay zero OCR startup cost.
- **Built-in Noise Filtering & Layout Handling**:
  - Automatically skips decorative icons, blank spacers, and divider strips before inference (`--ocr-no-filter` to disable);
  - Decodes **CCITT G3/G4** and **JBIG2** scanned PDFs, multi-page TIFFs, and animated GIF keyframes (with cross-frame line deduplication);
  - Handles EXIF orientation, micro-skew compensation, XY-Cut multi-column reading order, table alignment, and optional 360° rotation recovery (`--ocr-auto-rotate`).
- **Portable & Swappable Models**: Bundles a ~6.1 MB `PP-OCRv6 tiny` model inside an ~18–31 MB archive (self-contained `$ORIGIN/lib` on Linux, flat DLLs on Windows). Swap in `small` / `medium` models via `--ocr-profile`, `--ocr-models`, or `DOCTOTEXT_OCR_MODELS` without recompiling.

---

## Quick Start

Download the prebuilt archive from [GitHub Releases (`v5.1.7`)](https://github.com/lilucpp/doctotext/releases/tag/v5.1.7) (**Linux x86_64 / ARM64**: built on Ubuntu 20.04 with `GLIBC >= 2.31`, `GLIBCXX >= 3.4.28`, `CXXABI >= 1.3.12`, supporting Ubuntu 20.04+; **Windows x64**: 64-bit Windows 10 / 11 / Server 2016+ with VC++ 2015–2022 x64 Redistributable) and run directly:

```bash
# Extract text + OCR scanned PDFs / embedded Office images
./doctotext-enh scanned_image.pdf
./doctotext-enh --ocr-tag embedded_image.docx

# Pure-text fast path (disable OCR completely)
./doctotext-enh --no-ocr report.pdf

# 360-deg rotation recovery / custom model profile
./doctotext-enh --ocr-auto-rotate rotated_scan.png
./doctotext-enh --ocr-profile=medium --ocr-models=/path/to/ppocr_v6 scan.pdf
```

---

## Community Samples Welcome!

Because our current test image corpus is still limited (for instance, experimental card/ticket formatting such as IDs, boarding passes, and train tickets still has plenty of room to improve), if you run into **any documents or images with poor OCR/layout results**, or want better support for **cards/tickets/receipts**, please feel free to open a GitHub Issue with sanitized sample files—I'll be happy to investigate and tune the parser for real-world cases!
