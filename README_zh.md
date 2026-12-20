# DocToText-enh（DocToText 增强版）

[English](README.md) | [简体中文](README_zh.md)

[![Release](https://img.shields.io/github/v/release/lilucpp/doctotext?include_prereleases)](https://github.com/lilucpp/doctotext/releases)
[![Core Build](https://github.com/lilucpp/doctotext/actions/workflows/build.yml/badge.svg)](https://github.com/lilucpp/doctotext/actions/workflows/build.yml)
[![Enh OCR Build](https://github.com/lilucpp/doctotext/actions/workflows/build-enh.yml/badge.svg)](https://github.com/lilucpp/doctotext/actions/workflows/build-enh.yml)
[![License: GPL v2](https://img.shields.io/badge/License-GPL_v2-blue.svg)](COPYING.GPL)

**DocToText-Enhanced（简称 `DocToText-enh`）** 是一款纯 C/C++ 实现、零 JVM 与 Python 运行时依赖的高性能文档解析库与命令行工具。支持从微软 Office、OpenDocument（ODF）、国标/行业电子公文（`OFD`、`UOF`、`CEBX`）、`XPS`、`PDF`、`iWork`、邮件网页（`EML` / `MHTML` / `HTML`）、多编码源码纯文本及光栅图像中提取正文、批注、表单、超链接、嵌套对象与元数据。

项目提供两种使用形态：
- **极轻量核心库（`libdoctotext` / `doctotext`）**：不内置重量级视觉/推理依赖；原生解析各类结构化文档，并通过回调将独立图片、文档插图或内嵌压缩包透传给调用方按阅读序拼装。
- **开箱即用离线 OCR 工具（`doctotext-enh`）**：内置 **PP-OCRv6**（`ONNX Runtime` + 极简静态 `OpenCV` + `OpenJPEG` + `stb_image`，含约 6.1 MB `tiny` 模型，详见 [enh/README.md](enh/README.md)），支持懒加载、三级噪点过滤、默认开启的 360° 方向纠偏与版面/表格重排。

> 各版本历史变更与发版说明请参见 [ChangeLog](ChangeLog) 与 [GitHub Releases](https://github.com/lilucpp/doctotext/releases)。

**快速导航**：[快速开始](#快速开始) · [架构与核心特性](#架构与核心设计) · [上游对比](#与上游版本对比) · [格式支持矩阵](#格式支持矩阵) · [两层压缩包协同](#两层压缩包处理边界) · [接口示例](#接口使用指南与代码示例) · [CLI 用法](#命令行工具使用-cli) · [源码编译与测试](#从源码编译)

---

## 快速开始

```bash
# 1. 编译核心库与轻量 CLI（Linux）
RUN_TESTS=0 make -j$(nproc)

# 2. 原生正文提取（核心 CLI）
./build/doctotext sample.docx
./build/doctotext --compact-whitespace report.pdf

# 3. 文档正文 + 嵌套对象 + 离线 PP-OCRv6 OCR 一步抽取（doctotext-enh）
./doctotext-enh scanned_or_mixed.pdf
./doctotext-enh --ocr-tag embedded_presentation.pptx

# 4. 通过纯 C 接口链接调用
gcc example.c -I./build -L./build -ldoctotext -Wl,-rpath,./build -o example && ./example
```

---

## 架构与核心设计

- **核心库回调解耦 + 增强 CLI 离线 OCR**：
  - 核心库（`libdoctotext`）通过 `doctotext_extractor_params_set_image_parser_callback()` 透传图像原始字节，并通过可重入回调 `doctotext_extractor_params_set_archive_parser_callback()` 委托解析文档内嵌压缩包；针对双层 PDF 自动识别已有文字层并跳过背景底图重复 OCR。
  - 独立工具 **`doctotext-enh`**（[enh/README.md](enh/README.md)）内置 **PP-OCRv6**，支持 `LazyOcrContext` 懒加载（纯文本文档零推理开销）、三级小图标/条带/纯色过滤、EXIF 与默认开启的 360° 方向恢复（`--[no-]ocr-auto-rotate`）、卡证票据模式（`--ocr-card`）、有框/无框表格与 XY-Cut 多栏重排，并支持通过 `--ocr-profile`（`tiny`/`medium`/`high`）、`--ocr-models` 或 `DOCTOTEXT_OCR_MODELS` 热切换模型。
- **原生多格式与线程安全**：
  - 整合二进制 OLE2/BIFF、OOXML、ODF、Office XML、`OFD`、`UOF`、`CEBX`、`XPS`、`iWork`、`PDF`、`RTF`、`HTML`/`MHTML` 与 `EML` 原生解析器；源码级静态内置无锁线程安全 `mimetic 0.9.8`（彻底去除外部 `libmimetic.so` 依赖）、`gmssl_lite`（SM3/SM4）、`snappy` 与 `libcharsetdetect`。
- **完整加密解密与状态体系**：
  - 支持直接传入密码或通过 `doctotext_extractor_params_set_password_callback()` 提供多候选密码回调，覆盖加密 `DOC`、`XLS`、`PPT`、`OOXML`、`XLSB`、`PDF` 与永中 `UOF 3.0`（SM3/SM4），同时暴露精确的 `DOCTOTEXT_STATUS_ENCRYPTED` 状态码。
- **稳定 C ABI 与便携式目录部署**：
  - 优先推荐使用标准 C 接口（[src/doctotext_c_api.h](src/doctotext_c_api.h)，Win32 下为 `__cdecl`），规避跨编译器 C++ ABI 差异；Linux 使用 `$ORIGIN` RPATH、Windows 使用同级目录 DLL 加载，无需系统安装或 `LD_LIBRARY_PATH`。

---

## 与上游版本对比

DocToText 最初由 SILVERCODERS 开源（2006–2013），后由 lithiumFlower 现代化维护（2020–2022）。本分支（lilucpp 维护）面向企业检索索引、DLP 内容审计与 RAG 数据管道持续增强：

| 功能特性 | 原版 (0.2.x) | lithiumFlower 分支 | 本项目 (DocToText-enh) |
| :--- | :---: | :---: | :--- |
| 办公与电子公文格式 | 基础 Office / ODF / RTF | + PDF / EML / iWork 09 | + `OFD`、`UOF`（1.x–3.x）、`CEBX`、`XPS`/`OXPS`、Office XML/Flat OPC、`MHTML`/`.mso`、iWork 13/18+ |
| PDF 版面、批注与图像流 | 无 | 基础文本 | 2D XY-Cut 多栏排序、公式基线聚类、`/EmbeddedFiles`、`/Annots`、表单、串联流、JPEG 2000（`JPXDecode`）、内联 `BI`/`ID`/`EI` |
| 双层 PDF 去重与扫描兜底 | 无 | 无 | 自动跳过已有文字层的扫描底图；纯扫描页自动派发至回调 |
| 递归内嵌提取与归档回调 | 仅基础 DOC/XLS | 仅基础 DOC/XLS | 支持最高 10 层（`kMaxEmbedDepth=10`）递归抽取 + TLS 隔离可重入 `archive_parser_callback` |
| 加密文档解密与状态码 | 仅报错 | 仅报错 | 支持密码与回调按需解密（DOC/XLS/PPT/OOXML/XLSB/PDF/UOF 3.0 SM4）+ `DOCTOTEXT_STATUS_ENCRYPTED` |
| 独立图像解码支持 | 不支持 | 不支持 | PNG、JPG、WebP、BMP、无头 DIB、TIFF、GIF、JP2/J2K、FITS、Alias PIX、PNM |
| 内置离线 OCR CLI（`doctotext-enh`） | 无 | 无 | 自包含 PP-OCRv6 CLI，支持懒加载、噪点过滤、默认 360° 纠偏、卡证与表格排版、多页 TIFF/GIF |
| 并发安全与 MIME 运行时 | 外部 `libmimetic.so` | 外部 `libmimetic.so` | 源码静态内置无锁线程安全 `mimetic 0.9.8` 与 TLS 隔离 |
| 格式魔数嗅探与编码探测 | 仅内部使用 | 仅内部使用 | 导出 `doctotext_parser_type_by_file_content()` 与 `doctotext_detect_encoding()` C API |
| 对比预览工作台与多平台 CI | 无 | 基础构建 | 内置对比 Apache Tika 的本地 Web 工作台 + Linux `x86_64`/`x86`/`arm64` 与 Windows `x64`/`x86` CI |

---

## 格式支持矩阵

### 结构化与版式办公文档

| 格式家族 | 文件扩展名 | 底层解析器 | 原位图像抽取 | 说明与特色能力 |
| :--- | :--- | :--- | :---: | :--- |
| Microsoft Office 二进制 | `doc`, `xls`, `xlsb`, `ppt`, `pps` | 原生 OLE2 / BIFF | 支持 | 文本框、Word 公式域、SmartArt、旧版 BIFF4/5、`ExOleObjStg` zlib 容错与解密 |
| Office Open XML (OOXML) | `docx`, `xlsx`, `pptx`, `ppsx` | 原生 XML / Unzip | 支持 | 非标准 `_rels/.rels`、批注、图表文本、多层嵌套（`depth=10`）、AES/Agile 解密 |
| Office XML / Flat OPC | `xml`（WordML / SpreadsheetML / Flat OPC） | 原生 `OfficeXMLParser` | 支持 | 2003 XML ML 与 Flat OPC Base64 内嵌部件 |
| OpenDocument (ODF) | `odt`, `ods`, `odp`, `odg`, `fodt`, `fods`, `fodp` | 原生 XML / ZIP / Flat | 支持 | `EmbeddedOdf` OLE 内嵌包、母版页脚与批注 |
| 国标与固定版式文档 | `ofd`, `uof`, `uot`, `uos`, `uop`（含模板）, `cebx`, `xps`, `oxps` | 原生 `OFD` / `UOF` / `CEBX` / `XPS` | 支持 | UOF 1.x Base64 解码、永中 UOF 3.0 SM3/SM4 解密、CEBX 加密识别 |
| Apple iWork | `pages`, `numbers`, `key` | XML 与 `.iwa` (Snappy/Protobuf) | - | 同时支持 iWork '09 XML 与 13/18+ 新版 `.iwa` |
| 便携式文档格式 (PDF) | `pdf` | 原生 `PDFParser` | 支持 | 串联过滤器、Predictor 10–15、Indexed 4-bit、CMYK+SMask、`/Annots`、表单、`JPXDecode`、内联 `BI`/`ID`/`EI` |
| 网页与富文本 | `html`, `htm`, `rtf` | HTML / RTF Parser | 支持内嵌 OLE 与 `.mso` | 裸 HTML 片段、`ansicpg65001` UTF-8 RTF、超链接、`source_path_hint` 伴生解析 |
| 电子邮件与网页归档 | `eml` (RFC 822), `mhtml`, `mht` | 静态线程安全 `mimetic` | 支持内嵌附件与图片 | 邮件头、Multipart MIME 多段正文与附件提取 |

### 独立图像格式（核心库走用户回调 / `doctotext-enh` 内置 PP-OCRv6）

| 类别 | 支持格式 | 识别机制 | 处理方式 |
| :--- | :--- | :--- | :--- |
| 光栅图像 | `png`, `jpg`, `jpeg`, `jfif`, `webp`, `bmp`, `dib`, `tif`, `tiff`, `gif`, `jp2`, `j2k`, `jpx`, `jpc`, `fit`, `fits`, `pix`, `pnm`, `ppm`, `pgm`, `pbm` | 魔数嗅探（`png`/`jpg`/`jfif`/`webp`/`bmp`/无头 `dib`/`tif`/`gif`/`jp2`/`j2k`/`fits`）与扩展名/头探测（`pix`/`pnm`） | 识别为 `DOCTOTEXT_PARSER_IMAGE` 并将原始字节流交由回调处理（或由 `doctotext-enh` 自动 OCR） |

> **图像与嵌套对象独立开关控制**
> - **独立图片文件（`DOCTOTEXT_PARSER_IMAGE`）**：只要注册了 `image_parser_callback` 即自动触发识别；若未注册回调，直接传入图片会返回 `DOCTOTEXT_STATUS_ERROR`。
> - **文档内部图片（`parse_document_images`）**：核心库默认关闭（`false`/`0`），可通过 `doctotext_extractor_params_set_parse_document_images(params, 1)`、`setParseDocumentImages(true)` 或 `--parse-doc-images` 开启；`doctotext-enh` 默认开启（可通过 `--no-ocr` 或 `--no-parse-doc-images` 关闭）。
> - **嵌入文件/对象（`parse_embedded_files`，默认 `true`/`1`）**：通过 `doctotext_extractor_params_set_parse_embedded_files()`、`setParseEmbeddedFiles()` 或 `--no-parse-embedded` 单独控制。

### 纯文本、标记语言与源码（显式 `--txt` / `DOCTOTEXT_PARSER_TXT`）

支持编码自适应探测（`UTF-8`、`GBK`/`GB18030`、`UTF-16LE`）：
`txt`、`text`、`md`、`markdown`、`log`、`csv`、`css`、`xml`、`xsd`、`xsl`、`json`、`yaml`、`yml`、`toml`、`ini`、`conf`、`cfg`、`c`、`cpp`、`h`、`hpp`、`py`、`java`、`go`、`rs`、`js`、`ts`、`sh`、`bat`、`cmd`、`ps1`、`sql`、`php`、`rb`、`swift`、`kt`、`scala`、`lua`、`r`、`pl`、`asm`、`cmake`、`cs` 等。

---

## 两层压缩包处理边界

DocToText 刻意不在单文档解析库中直接耦合 `libarchive` / `unrar` 等重型解包库，而是通过职责隔离的两层协作模式安全处理归档文件：

```text
[顶层输入压缩包] ──► 识别为 DOCTOTEXT_PARSER_ARCHIVE ──► 交由上层解包器（如 libarchive）流式拆包
                                                            └─► 子文件内存块派发至 doctotext_process_file_from_buffer_ex()

[文档内嵌压缩包（DOC/DOCX/PPTX/RTF/PDF/OFD/UOF 内部）]
    └─► doctotext_extractor_params_set_archive_parser_callback()
            └─► 上层内存解压 ──► 可安全重入调用 DocToText（TLS 隔离，depth <= 10）
```

| 类别 | 支持格式 | 识别机制 | 支持状态 |
| :--- | :--- | :--- | :--- |
| 压缩与打包格式 | `zip`, `tar`, `gz`, `tgz`, `7z`, `rar`, `bz2`, `tbz2`, `bz`, `tbz`, `xz`, `txz`, `lz`, `tlz`, `lzma`, `tzma`, `z`, `iso`, `jar`, `war`, `ear`, `a`, `ar` | 二进制魔数特征匹配（`PK`、`ustar`、`1F8B`、`BZh`、`7z`、`Rar!`、`XZ`、`LZIP`、`CD001`、`!<arch>` 等）与后缀识别 | 顶层输入返回 `DOCTOTEXT_PARSER_ARCHIVE`；文档内部嵌套压缩包通过注册 `archive_parser_callback` 联动解析 |

---

## 接口使用指南与代码示例

> 开发建议：跨编译器（尤其是 MinGW DLL 提供给 MSVC 调用）与多语言 FFI 绑定场景优先使用 **纯 C 接口**（[src/doctotext_c_api.h](src/doctotext_c_api.h)）。
> 在仓库根目录编译 C 示例：
> `gcc example.c -I./build -L./build -ldoctotext -Wl,-rpath,./build -o example && ./example`

### 1. 文件与内存 Buffer 提取（C 接口）

```c
#include <stdio.h>
#include "doctotext_c_api.h"

void extract_file_and_buffer(const char* path, const char* buf, size_t size)
{
    DocToTextExtractorParams* params = doctotext_create_extractor_params();
    DocToTextException* error = NULL;

    // 文件提取（按内容魔数与后缀自动识别）
    DocToTextExtractedData* data = doctotext_process_file(path, params, &error);
    if (data) {
        printf("%s\n", doctotext_extracted_data_get_text(data));
        doctotext_free_extracted_data(data);
    }

    // 内存 Buffer 提取（可安全运行于多线程/多进程 Worker）
    DocToTextExtractedData* mem_data = doctotext_process_file_from_buffer(buf, size, params, &error);
    if (mem_data) {
        printf("%s\n", doctotext_extracted_data_get_text(mem_data));
        doctotext_free_extracted_data(mem_data);
    }

    if (error) doctotext_free_exception(error);
    doctotext_free_extractor_params(params);
}
```

### 2. 图片 OCR 回调、内嵌压缩包回调与伴生路径提示（C 接口）

DocToText 会在回调返回后立即深拷贝返回的 `const char*`，因此配合 `thread_local` 或调用方管理的缓冲区即可在多线程环境下安全使用：

```c
#include <stdio.h>
#include "doctotext_c_api.h"

const char* my_image_cb(const char* image_name, const char* buf, size_t size, void* user_data)
{
    printf("[图片回调] %s (%zu bytes)\n", image_name, size);
    return "[OCR 识别结果]"; // 对接 ONNX Runtime / PaddleOCR / Tesseract
}

const char* my_archive_cb(const char* archive_name, const char* buf, size_t size, void* user_data)
{
    printf("[内嵌压缩包回调] %s (%zu bytes)\n", archive_name, size);
    // 可由上层使用 libarchive 内存解包后，再次重入调用 doctotext_process_file_from_buffer_ex()
    return "[归档提取正文]";
}

int main(void)
{
    DocToTextExtractorParams* params = doctotext_create_extractor_params();
    doctotext_extractor_params_set_image_parser_callback(params, my_image_cb, NULL);
    doctotext_extractor_params_set_archive_parser_callback(params, my_archive_cb, NULL);
    doctotext_extractor_params_set_parse_document_images(params, 1);
    doctotext_extractor_params_set_parse_embedded_files(params, 1);

    // 内存解析 HTML/MHTML 时传入源文件路径提示，以便关联解析 *.files/oledata.mso 伴生资源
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

### 3. 密码回调解密与加密状态探测（C 接口）

```c
#include <stdio.h>
#include "doctotext_c_api.h"

const char* my_password_cb(const char* file_hint, int attempt_index, void* user_data)
{
    static const char* kCandidates[] = {"secret123", "123456", NULL};
    if (attempt_index < 0 || attempt_index >= 2) return NULL; // 返回 NULL 结束重试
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
        fprintf(stderr, "文档受密码保护且未能解锁: %s\n", path);
    } else if (status == DOCTOTEXT_STATUS_OK && data) {
        printf("%s\n", doctotext_extracted_data_get_text(data));
    }
    if (data) doctotext_free_extracted_data(data);
    if (error) doctotext_free_exception(error);
    doctotext_free_extractor_params(params);
}
```

### 4. 元数据提取（C 接口）

```c
#include <stdio.h>
#include "doctotext_c_api.h"

int main(void)
{
    DocToTextExtractorParams* params = doctotext_create_extractor_params();
    DocToTextMetadata* meta = doctotext_extract_metadata("report.pdf", params, NULL);
    if (meta) {
        printf("作者: %s | 页数: %zu | 字数: %zu\n",
               doctotext_metadata_author(meta),
               doctotext_metadata_pages_count(meta),
               doctotext_metadata_words_count(meta));
        doctotext_free_metadata(meta);
    }
    doctotext_free_extractor_params(params);
    return 0;
}
```

### 5. 格式嗅探与字符编码检测（C 接口）

```c
#include <stdio.h>
#include <string.h>
#include "doctotext_c_api.h"

int main(void)
{
    doctotext_parser_type parser_type = DOCTOTEXT_PARSER_AUTO;
    if (doctotext_parser_type_by_file_content("unknown_file.dat", &parser_type)) {
        printf("识别到的解析器 ID: %d\n", parser_type);
    }

    const char* sample = "UTF-8/GBK 编码测试文本";
    printf("内存编码: %s\n", doctotext_detect_encoding(sample, strlen(sample)));

    const char* file_enc = doctotext_detect_file_encoding("legacy_script.css");
    printf("文件编码: %s\n", file_enc ? file_enc : "Unknown");
    return 0;
}
```

### 6. C++ 与 Python（`ctypes`）示例

```cpp
// Linux x86_64 编译注意 -D_GLIBCXX_USE_CXX11_ABI=0:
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

lib = ctypes.CDLL("./build/libdoctotext.so")  # Windows 下为 doctotext.dll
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

## 命令行工具使用 (CLI)

**核心轻量 CLI（`doctotext`，零 OCR 依赖）：**
```bash
./build/doctotext sample.docx
./build/doctotext --compact-whitespace paper.pdf
./build/doctotext --ofd notice.ofd             # 同时支持 --uof, --xps, --cebx, --officexml
./build/doctotext --txt app.css                # 源码/文本自动编码识别
./build/doctotext --meta paper.pdf             # 提取文档元数据
```

**增强版离线 OCR CLI（`doctotext-enh`，内置 PP-OCRv6，完整参数见 [enh/README.md](enh/README.md)）：**
```bash
./doctotext-enh scanned_image.pdf
./doctotext-enh --ocr-tag embedded_image.docx
./doctotext-enh --ocr-card id_or_receipt.png   # 卡证/票据/签章专项布局识别
./doctotext-enh --no-ocr report.pdf            # 完全跳过 OCR（纯文本文档也会自动懒跳过）
./doctotext-enh --no-ocr-auto-rotate scan.png  # 默认已启用 360° 全向纠偏，此参数可关闭
./doctotext-enh --ocr-profile=medium --ocr-models=/path/to/ppocr_v6 scan.pdf
```

---

## 预编译发行包运行环境要求

- **Linux（`x86_64` / `arm64` / `x86`）**：在 **Ubuntu 20.04** 容器环境构建并通过 `GLIBC <= 2.31`、`GLIBCXX <= 3.4.28`、`CXXABI <= 1.3.12` ABI 门禁（兼容 **Ubuntu 20.04+**、Debian 11+、RHEL/AlmaLinux/Rocky 9+）；非基础共享库通过 `$ORIGIN` / `$ORIGIN/lib` 随包分发。
- **Windows**：基础版 `doctotext` 支持 64 位（`win64`）与 32 位（`win32`）；增强版 `doctotext-enh`（`x64`）要求 **64 位 Windows 10 / 11 / Server 2016+** 并安装 **Microsoft Visual C++ 2015–2022 (x64) Redistributable**（ONNX Runtime 1.20.0 依赖；不支持 Windows 7 与 32 位 Windows）。

---

## 从源码编译

### Linux（`x86_64` / `arm64`）

```bash
# Ubuntu / Debian (x86_64)
sudo apt-get update && sudo apt-get install -y build-essential pkg-config libxml2-dev zlib1g-dev doxygen
make -j$(nproc)

# ARM64 / aarch64（静态构建三方库，不依赖系统 libmimetic/htmlcxx/wv2）
sudo apt-get update && sudo apt-get install -y build-essential autoconf automake libtool pkg-config cmake \
  doxygen git curl unzip flex bison libxml2-dev zlib1g-dev libgsf-1-dev libglib2.0-dev
JOBS=$(nproc) ./scripts/build_3rdparty_arm64.sh
ARCH=aarch64-linux make -j$(nproc)
```
编译产物（`doctotext`、`libdoctotext.so` 与头文件）输出至 `build/`。

### 增强版离线 OCR CLI（`doctotext-enh`）

先编译上述核心库（`RUN_TESTS=0 make -j$(nproc)`），再拉取预编译极简静态 OpenCV 4.10.0（含 OpenJPEG）与 ONNX Runtime 1.20.0 并使用 CMake 构建（打包与详细说明见 [enh/README.md](enh/README.md)）：

```bash
python3 scripts/fetch_enh_deps.py --platform linux-x86_64   # 或 linux-arm64 / windows-x64
cmake -S enh -B enh/build_test -DCMAKE_BUILD_TYPE=Release -DBUILD_ENH_TESTS=ON
cmake --build enh/build_test -j$(nproc)
(cd enh/build_test && ctest --output-on-failure)
```

### Windows (MSYS2 + MinGW-w64) 与 macOS

```bash
# MSYS2 MinGW-w64 终端:
pacman -Syu && pacman -S base-devel git mingw-w64-x86_64-toolchain doxygen unzip
ARCH=win64 make -j4   # 或 ARCH=win32 make -j4

# macOS:
brew install doxygen libffi zlib xz gcc
make -j$(sysctl -n hw.ncpu)
```

---

## 验证与测试

- **核心回归测试集**：
  ```bash
  make test
  ```
- **增强版单元与集成测试（CTest 12 项）**：
  ```bash
  ctest --test-dir enh/build_test --output-on-failure
  ```
- **图像与内嵌 OCR 测试**：
  ```bash
  make test_img
  LD_LIBRARY_PATH=./build ./tests/test_img_runner tests_img/embedded_image2.pdf
  ```
- **左右分栏文档对比工作台（`examples/viewer/`）**：
  ```bash
  ./examples/run_viewer.sh
  # 可选: ./examples/run_viewer.sh --port 9000 --dir ./tests --tika-jar /path/to/tika-app.jar
  ```
  零外部依赖本地 Web 对比页面，支持在原版渲染旁实时对比 DocToText / PP-OCRv6 与 Apache Tika 输出（详见 [examples/README.md](examples/README.md)）。

---

## 许可证与致谢

- 最初由 [SILVERCODERS](http://silvercoders.com/) 开发 (2006–2013)。
- 由 lithiumFlower 现代化维护 (2020–2022)。
- 由 [lilucpp](https://github.com/lilucpp) 增强与维护 (2025–至今)。

本项目采用 GNU General Public License version 2 (GPL-2.0) 许可证。详见 [COPYING.GPL](COPYING.GPL)。
