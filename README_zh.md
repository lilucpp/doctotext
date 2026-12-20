# DocToText-enh（DocToText 增强版）

[English](README.md) | [简体中文](README_zh.md)

[![Release](https://img.shields.io/github/v/release/lilucpp/doctotext?include_prereleases)](https://github.com/lilucpp/doctotext/releases)
[![Build and Release](https://github.com/lilucpp/doctotext/actions/workflows/build.yml/badge.svg)](https://github.com/lilucpp/doctotext/actions/workflows/build.yml)
[![License: GPL v2](https://img.shields.io/badge/License-GPL_v2-blue.svg)](COPYING.GPL)

DocToText-Enhanced（简称 DocToText-enh / DocToText 增强版）是基于 SILVERCODERS DocToText 的持续维护与增强版本。纯 C/C++ 实现，不依赖 JVM 或 Python 运行时，支持从 DOC/DOCX/XLS/XLSB/XLSX/PPT/PPTX、PDF、ODF、iWork、RTF/HTML/EML、常见图片及多编码文本中提取正文、批注与元数据。项目同时提供极轻量零重依赖的**核心库（`libdoctotext` / `doctotext`）**以及开箱即用内置离线 **PP-OCRv6** 的独立增强命令行工具 **`doctotext-enh`**（[详见 `enh/README.md`](enh/README.md)）。

相比原版（SILVERCODERS 0.2.x / lithiumFlower）的主要增强：新增 OFD、UOF、XPS/OXPS、CEBX、Office XML、MHTML 解析与密码解密回调；改进 PDF 多栏阅读顺序、公式排版与 JPEG 2000（JPXDecode）及内嵌附件/批注/表单提取；核心库提供解耦的图片 OCR 回调及可重入内嵌压缩包回调（嵌套深度上限提升至 10，并自动跳过双层 PDF 背景底图）；新增开箱即用的 **`doctotext-enh`** 离线 OCR CLI（内置 PP-OCRv6 `tiny` 模型，支持懒加载、三级噪点/小图标过滤、默认开启的 EXIF 与 360° 旋转纠偏、XY-Cut 多栏/表格版面重构、多页 TIFF、动图 GIF 及 FITS/PIX/DIB 解码）；静态化线程安全 MIME 解析（内置 `mimetic`）；提供文件格式嗅探与字符编码识别 C 接口，并配套本地文档对比预览工作台。

---

## v5.1.8 更新与优化说明（对比 v5.1.7）

- **新增电子公文与复合文档格式支持**：
  - **OFD / UOF / CEBX**：原生支持国标版式公文 **OFD**（`.ofd`）、**UOF**（`.uof` 1.x/2.x/3.x，含 1.x Base64 内嵌附件/图片解码及基于内置 `gmssl_lite` SM3/SM4 的永中 UOF 3.0 密文解密）与方正 **CEBX**（`.cebx` 版式文本抽取、图片 OCR 与加密状态识别）。
  - **XPS / Office XML / MHTML**：新增 **MS-XPS / OpenXPS**（`.xps`/`.oxps` 版面还原与 OCR）、**Office XML / Flat OPC**（Word/Excel 2003 XML ML）解析，以及 `.mhtml`/`.mht` 与 Office `.mso`/`.htm` 伴生资源解析。
- **文档解密与密码回调体系**：
  - 新增密码回调接口（`setPasswordCallback()` / `doctotext_extractor_params_set_password_callback()`），全面支持加密 DOC、XLS、PPT、OOXML、XLSB 与 PDF 的按需解密与精确 `DOCTOTEXT_STATUS_ENCRYPTED` 状态探测。
- **PDF 图像解码与 `doctotext-enh` OCR 全面升级**：
  - **PDF ISO 32000-1 图像管线**：支持串联过滤器（`/A85`/`/Fl`/`/DCT`/`/RL`/`/JPX`）、PNG Predictor 10–15、Indexed 4-bit、CMYK+SMask、内联图像（`BI`/`ID`/`EI`）、图章外观 `/AP` 抽取，以及基于极简静态 OpenCV + OpenJPEG 的真实 **JPEG 2000（`JPXDecode`/`.jp2`/`.j2k`/`.jpx`/`.jpc`）** 解码。
  - **新增光栅图解码与默认 360° 纠偏**：新增零依赖无头 **DIB（`.dib`）**、**FITS（`.fit`/`.fits`）** 与 **Alias PIX（`.pix`）** 解码器；`PPOCRv6Engine` **默认开启 360° 方向恢复与 180° 倒置纠偏**（含 Top-3 结果缓存复用、空解码框敏感置信度均值及单框 180° 重试，可用 `--no-ocr-auto-rotate` / `auto_rotate=0` 关闭）。
- **递归嵌套提取、归档回调与并发安全**：
  - 新增可重入压缩包解析回调 `doctotext_extractor_params_set_archive_parser_callback()` 与线程局部状态（TLS）隔离；递归深度上限 `kMaxEmbedDepth` 提升至 `10`，补全大小写无关 OLE 流查找、OLE1 `Ole10Native`/PBrush、OLE2 `EmbeddedOdf` 及 PPT `ExOleObjStg` zlib 容错。
  - 将 `mimetic 0.9.8` 源码静态内置为无锁线程安全版本（`3rdparty/mimetic_src`），彻底移除外部 `libmimetic.so` 动态库运行时依赖。
  - 压缩包魔数/类型探测（`DOCTOTEXT_PARSER_ARCHIVE`）扩展支持 `.jar`、`.war`、`.ear`、`.a`、`.ar`、`.iso`、`.lz`、`.lzma`。
- **跨平台构建与 Windows CI 加固**：
  - 新增 `.gitattributes` 锁定二进制样本与测试文件行尾，修复 Windows `core.autocrlf=true` 下纯 ASCII `/A85` PDF 测试用例被插入 `\r` 导致流长度截断的问题；Linux/Windows CI 统一纳入静态 OpenJPEG 验证。

---

## 架构与核心设计

- 核心库回调解耦 + 增强 CLI 开箱即用离线 OCR：
  - 核心库（`libdoctotext` / `doctotext`）不内置 OCR 引擎，通过图片解析回调将独立图片或文档内嵌图片的原始字节透传给调用方（可对接 PaddleOCR、ONNX Runtime、Tesseract 或视觉模型），识别结果按原位拼回正文；针对 PDF 支持双层文字去重与扫描件兜底。
  - 独立增强命令行工具 **`doctotext-enh`**（`enh/main_enh.cpp`，详见 [enh/README.md](enh/README.md)）内置 **PP-OCRv6**（ONNX Runtime + 轻量静态 OpenCV + `stb_image`，随包内置约 6.1 MB `tiny` 模型），支持 `LazyOcrContext` 懒加载（纯文本文档零推理开销）、三级小图标/纯色图预过滤、EXIF 矫正与默认开启的 360° 旋转恢复（`--[no-]ocr-auto-rotate`）、表格与 XY-Cut 多栏阅读序重构，并可通过 `model.ini`、`--ocr-profile`（`tiny`/`medium`/`high`）、`--ocr-models` 或 `DOCTOTEXT_OCR_MODELS` 热切换模型。
- 统一多格式解析管道：整合老版二进制 Office、OpenXML、ODF、PDF、iWork 等原生解析器，并结合字符编码自动探测层，统一输出 UTF-8 文本与元数据（支持 UTF-8、GBK/GB18030、UTF-16LE 等）。
- C 接口优先：推荐使用 doctotext_c_api.h 提供的标准 C 接口（Windows 32 位为 __cdecl），规避不同编译器之间的 C++ ABI 与标准库布局差异，便于 MSVC、Python、Go、Rust、C# 等直接调用。
- 便携式目录分发：Linux 下可执行文件与共享库已配置 $ORIGIN 运行路径，直接按同级目录加载依赖库；Windows 按同级目录加载 DLL，无需 root 安装或配置 LD_LIBRARY_PATH。

---

## 与上游版本对比

DocToText 最初由 SILVERCODERS 开源（2006–2013），后由 lithiumFlower 进行了基础现代化（2020–2022）。本分支（lilucpp 维护）面向检索增强（RAG）、语料清洗与文档索引场景做了如下增强：

| 功能特性 | 原版 (SILVERCODERS 0.2.x) | lithiumFlower 分支 | 本项目 (DocToText-enh) |
| :--- | :---: | :---: | :--- |
| PDF 内嵌图片与扫描件回调 | 不支持 | 不支持 | 支持提取并派发至回调（JPEG、Flate、PNG、BMP、JBIG2、CCITT G3/G4） |
| PDF 阅读顺序与多栏/公式排版 | 无 | 无 | 支持基于变换矩阵的 2D 排序、公式基线聚类、多栏切分与页脚去重 |
| PDF 附件、批注与表单 | 无 | 无 | 支持提取 PDF 内嵌附件、批注、表单对象与文本内容 |
| 跨格式递归内嵌对象提取 | 仅基础 DOC/XLS | 仅基础 DOC/XLS | 支持 DOC/DOCX/XLS/XLSX/PPT/PPTX/ODF/RTF/PDF 递归解析（含深度与防膨胀限制） |
| 老版 Office 与新版 iWork 支持 | 部分支持 | 部分支持 | 补全老版 Excel、文本框、Word 公式域、SmartArt 及新版 iWork（13/18+） |
| 双层可搜索 PDF 去重 | 无 | 无 | 支持自动识别已有文字层的背景底图并跳过重复 OCR |
| 纯扫描 PDF 兜底识别 | 返回空白 | 返回空白 | 自动扫描页面图像并派发至用户回调 |
| 加密文档检测与状态码 | 仅报错 | 仅报错 | 支持默认密钥 Office 与空密码 PDF 自动解密，并返回明确加密状态码 |
| 独立图片格式识别 | 不支持 | 不支持 | 支持识别 PNG、JPG、WebP、BMP、TIFF、GIF 并交由用户回调解析 |
| 内置离线 OCR CLI（`doctotext-enh`） | 无 | 无 | 自包含 PP-OCRv6 CLI，支持懒加载、噪点过滤、EXIF/360° 纠偏、表格与 XY-Cut 多栏重排、多页 TIFF/GIF |
| 文件格式探测与 HTML 片段 | 仅后缀或完整网页 | 偏好后缀判断 | 支持文件头特征快速识别、压缩包类型识别及无头 HTML 片段解析 |
| 字符编码探测 C 接口 | 仅内部使用 | 仅内部使用 | 对外导出字符编码探测 C 接口 |
| 跨编译器 C ABI 稳定性 | 易出现 ABI 兼容问题 | 仅基础封装 | 提供稳定的纯 C 接口与独立动态库 |
| 便携式打包部署 | 需安装到系统目录 | 需配置环境路径 | 同级目录解压即可使用 |
| 文档对比预览工作台 | 无 | 无 | 内置零依赖 Web 对比页面，支持并排对比 Apache Tika 输出 |
| 多平台自动化构建 | 无 | 基础构建 | 提供 GitHub Actions 多平台自动编译、测试与发版 |

---

## 格式支持矩阵

### 复合与结构化办公文档

| 格式家族 | 文件扩展名 | 底层解析引擎 | 内嵌图片就地抽取 | 批注与元数据 |
| :--- | :--- | :--- | :---: | :---: |
| Microsoft Office 经典二进制 | doc, xls, xlsb, ppt | 原生 OLE2 / BIFF | 支持 | 支持 |
| Office Open XML 与 Office XML | docx, xlsx, pptx, xml (2003 ML / Flat OPC) | 原生 XML / Unzip / OfficeXML | 支持 | 支持 |
| OpenDocument (ODF) | odt, ods, odp, odg, fodt, fods, fodp | 原生 XML / ZIP / Flat | 支持 | 支持 |
| 版式公文与电子文档 | ofd, uof, cebx, xps, oxps | 原生 OFD / UOF / CEBX / XPS 解析器 | 支持（OFD/UOF/XPS/CEBX） | 支持 UOF 3.0 SM4 解密、CEBX 加密探测 |
| Apple iWork | pages, numbers, key | 原生 XML 与 .iwa (Snappy/Protobuf) | - | 仅文本（支持 09 与 13/18+） |
| 便携式文档格式 (PDF) | pdf (排版文字与扫描件) | 原生 PDFParser | 支持（几何原位注入、JP2/JPX 与扫描兜底） | 支持 |
| 网页与富文本 | html, htm, rtf | HTML / RTF Parser | 支持内嵌 RTF OLE 与 `.mso` | 支持裸 HTML 片段与超链接 |
| 电子邮件与网页归档 | eml (RFC 822), mhtml, mht | 静态线程安全 Mimetic | 支持内嵌附件与图片 | 邮件头与多段正文 |

### 独立图像格式（支持设置图片解析回调，由调用方自行实现解析）

| 类别 | 支持格式 | 识别机制 | 处理方式 |
| :--- | :--- | :--- | :--- |
| 光栅图像 | png, jpg, jpeg, webp, bmp, dib, tiff, tif, jfif, gif, jp2, j2k, jpx, jpc, fit, fits, pix, pnm | 文件头魔数嗅探（png/jpg/jfif/webp/bmp/dib/tiff/gif/jp2/j2k/fits）与扩展名/头探测（pix/pnm） | 识别为 DOCTOTEXT_PARSER_IMAGE 并将原始字节流透传给用户回调 |

> 说明：图片解析与开关控制如何工作？
>
> - **核心库 `libdoctotext` / `doctotext`**：不内置 OCR 引擎；独立图片、文档内图片与嵌入文件三者互相独立控制（`parse_document_images` 默认关闭）。
> - 独立图片文件（`DOCTOTEXT_PARSER_IMAGE`）：通过 `doctotext_extractor_params_set_image_parser_callback()`（C 接口）或 `PlainTextExtractor::setImageParserCallback()`（C++ 接口）设置图片回调并自行实现解析/OCR 逻辑即可；未设置回调时返回错误（`DOCTOTEXT_STATUS_ERROR`）。
> - 文档内图片（`parse_document_images`，默认 `false`/`0`）：解析 DOC/DOCX/XLS/XLSX/PPT/PPTX/ODF/PDF（含嵌套对象）时，如需把文档里的插图/扫描页也送入回调，需显式开启 `doctotext_extractor_params_set_parse_document_images(params, 1)`（C 接口）、`setParseDocumentImages(true)`（C++ 接口）或 `--parse-doc-images`（核心 CLI）。
> - 嵌入文件/对象（`parse_embedded_files`，默认 `true`/`1`）：通过 `doctotext_extractor_params_set_parse_embedded_files()` / `setParseEmbeddedFiles()` / `--no-parse-embedded` 单独控制。
> - **增强版 CLI（`doctotext-enh`）**：默认同时开启嵌入文档与内嵌图片解析并挂载内置 PP-OCRv6 离线识别（可用 `--no-ocr` 彻底关闭 OCR，或用 `--ocr-tag` 以 `[图片文字: ...]` 标记识别来源）。

### 纯文本、编程源码与数据（显式 --txt / DOCTOTEXT_PARSER_TXT）

支持编码自适应探测（UTF-8, GBK, GB18030, UTF-16LE）：
* 样式表与标记语言：css, xml, xsd, xsl, csv
* 配置文件：json, yaml, yml, toml, ini, conf, cfg
* 编程语言与运维脚本：c, cpp, h, hpp, py, java, go, rs, js, ts, sh, bat, cmd, ps1, sql, php, rb, swift, kt, scala, lua, r, pl, asm, cmake, cs, d 等
* 文档与日志：txt, text, md, markdown, log

### 压缩与归档文件格式（仅支持类型嗅探，正文解压由上层框架负责）

| 类别 | 支持扩展名 | 识别机制 | 支持状态 |
| :--- | :--- | :--- | :--- |
| 压缩与打包格式 | zip, tar, gz, tgz, 7z, rar, bz2, tbz2, xz, txz, z, lz, lzma, iso, jar, war, ear, a, ar | 文件头特征快速匹配（PK, ustar, 1F8B, BZh, 7z, Rar!, XZ, CD001, `!<arch>` 等） | 已支持类型识别（`DOCTOTEXT_PARSER_ARCHIVE`）；文档内嵌压缩包可通过 `doctotext_extractor_params_set_archive_parser_callback()` 交由上层递归解析 |

> 架构设计说明：为何 DocToText 不处理压缩包解压？
>
> DocToText 刻意保持纯正单文档与独立图像抽取库的轻量定位，不内置多格式归档递归解压（也不耦合 libarchive / unrar / 7z 等解压库）：
> 1. 崩溃与内存防爆隔离：畸形压缩流、深层嵌套包或压缩炸弹极易触发 OOM 或底层崩溃；若混在单文档解析库中执行递归解压，单个坏包会直接连累宿主进程与解析链路。
> 2. 超时与并发调度粒度不匹配：单个大归档可能包含上千份轻文档与重扫描 PDF，无法与单文件共用固定超时预算（如 60s 熔断），必须在容器级按流式进度与背压独立调度。
> 3. 推荐的上层解析架构：
>    - 独立解包进程（基于 libarchive）：专门负责多格式、多层嵌套压缩包的内存流式解包（不落盘临时文件），解码前先按白名单过滤不需要的后缀，流式向下游输出单个子文件字节流。
>    - 独立解析进程池（调用 DocToText 内存 C API）：上层调度器将收到的子文件内存块通过 doctotext_process_file_from_buffer_ex()（配合 doctotext_extractor_params_set_image_parser_callback() 图片 OCR 回调）派发给解析池。任意单个文件崩溃或超时仅隔离重启该解析进程，同压缩包内的后续文件继续正常解析。

---

## 接口使用指南与代码示例

> 开发建议：在跨编译器（尤其是 Windows 下 MinGW 编译的库在 MSVC 中使用）、跨语言调用及生产级封装时，优先推荐使用 C 接口（doctotext_c_api.h）。
> C 示例编译与运行（在仓库根目录）：gcc example.c -I./build -L./build -ldoctotext -Wl,-rpath,./build -o example && ./example

### 1. 基础文件正文提取（C 接口 - 推荐）

```c
#include <stdio.h>
#include "doctotext_c_api.h"

int main()
{
    DocToTextExtractorParams* params = doctotext_create_extractor_params();
    DocToTextException* error = NULL;

    // 解析文档（自动识别格式）
    DocToTextExtractedData* data = doctotext_process_file("sample.docx", params, &error);

    if (data) {
        const char* text = doctotext_extracted_data_get_text(data);
        printf("提取正文:\n%s\n", text);
        doctotext_free_extracted_data(data);
    } else if (error) {
        size_t count = doctotext_exception_error_messages_count(error);
        for (size_t i = 0; i < count; ++i) {
            fprintf(stderr, "错误: %s\n", doctotext_exception_get_error_message(error, i));
        }
        doctotext_free_exception(error);
    }

    doctotext_free_extractor_params(params);
    return 0;
}
```

### 2. 内存 Buffer 文本提取（C 接口）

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

### 3. 设置图片解析回调并自行实现识别（C 接口）

通过 doctotext_extractor_params_set_image_parser_callback()（C++ 接口为 PlainTextExtractor::setImageParserCallback()）注册回调后，独立图片文件会直接触发该回调；若还需要解析文档（PDF/Word/PPT/Excel/ODF）内的插图，需同时调用 doctotext_extractor_params_set_parse_document_images(params, 1) 开启（默认关闭）。DocToText 会在回调返回后立即拷贝返回的 const char* 字符串（因此多线程场景下使用 thread_local 或调用方托管缓冲区返回即可安全复用）：

```c
#include <stdio.h>
#include <string.h>
#include "doctotext_c_api.h"

// 当解析到独立图像或（开启 parse_document_images 时）PDF/Word/PPT/Excel/ODF 中的内嵌插图时触发
// 请在此回调中自行实现图片解析 / OCR 逻辑，并返回 UTF-8 文本（或返回 "" / NULL）
const char* my_image_parser_callback(const char* image_name, const char* buffer, size_t size, void* user_data)
{
    printf("[触发图片提取] %s (%zu 字节)\n", image_name, size);
    // 可自行将 buffer 派发给本地 Tesseract、PaddleOCR、ONNX 推理引擎或视觉模型 API：
    return "[OCR 识别文字: 示例]";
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

### 4. 文档元数据提取（C 接口）

```c
#include <stdio.h>
#include "doctotext_c_api.h"

int main()
{
    DocToTextExtractorParams* params = doctotext_create_extractor_params();
    DocToTextMetadata* meta = doctotext_extract_metadata("report.pdf", params, NULL);

    if (meta) {
        printf("作者: %s\n", doctotext_metadata_author(meta));
        printf("页数: %zu\n", doctotext_metadata_pages_count(meta));
        printf("总字数: %zu\n", doctotext_metadata_words_count(meta));
        doctotext_free_metadata(meta);
    }
    doctotext_free_extractor_params(params);
    return 0;
}
```

### 5. 文件类型判断与字符编码探测（C 接口）

```c
#include <stdio.h>
#include <string.h>
#include "doctotext_c_api.h"

int main()
{
    // A. 基于二进制头部短路嗅探判断文件格式类型
    doctotext_parser_type parser_type = DOCTOTEXT_PARSER_AUTO;
    if (doctotext_parser_type_by_file_content("unknown_document.dat", &parser_type)) {
        printf("检测到格式类型编号: %d\n", parser_type);
    }

    // B. 独立字符串编码判断（推荐采样长度：4KB ~ 16KB，耗时约 0.04ms，置信度 >99%）
    const char* sample_text = "中文编码测试文本，自动检测编码。";
    const char* enc = doctotext_detect_encoding(sample_text, strlen(sample_text));
    printf("内存字符串编码检测结果: %s\n", enc);

    // C. 文本文件编码判断（内部自动短路截取前 16KB 采样进行高效统计推断）
    const char* file_enc = doctotext_detect_file_encoding("legacy_script.css");
    printf("文件编码检测结果: %s\n", file_enc ? file_enc : "未知");

    return 0;
}
```

### 6. C++ API（备选用例）

```cpp
// x86_64 Linux 下 libdoctotext.so 默认使用 -D_GLIBCXX_USE_CXX11_ABI=0 编译：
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

### 7. 面向 RAG 与大模型数据管道的 Python 极简集成（基于 ctypes）

在构建大模型（LLM）数据管道、语料清洗或 RAG（检索增强生成）知识库时，DocToText 可直接通过 Python 标准库 ctypes 加载，零第三方依赖，解析速度显著快于纯 Python 解析器（如 pypdf、python-docx）：

```python
import ctypes

# 加载原生动态链接库 (Linux 下为 libdoctotext.so，Windows 下为 doctotext.dll)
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

# 以 C/C++ 原生极致速度抽取文档正文，可无缝衔接 Embedding、分块（Chunking）与知识库入库：
text = extract_document_text("example.docx")  # 同样支持 .pdf, .xlsx, .pptx, .doc 等
print(text)
```

### 8. 加密检测与解析状态返回（C 接口）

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
        fprintf(stderr, "文档受密码加密保护: %s\n", path);
    } else if (status == DOCTOTEXT_STATUS_OK && data) {
        printf("%s\n", doctotext_extracted_data_get_text(data));
    }
    if (data) doctotext_free_extracted_data(data);
    if (error) doctotext_free_exception(error);
    doctotext_free_extractor_params(params);
}
```

### 9. 命令行工具使用 (CLI)

**核心轻量 CLI（`doctotext`，无内置 OCR 运行时）：**
```bash
# 提取文档正文至标准输出
./build/doctotext sample.docx

# 压缩 PDF / 排版产生的多余空白与空行
./build/doctotext --compact-whitespace paper.pdf

# 指定按纯文本/多编码检测提取源码或 CSS
./build/doctotext --txt app.css

# 提取文档元数据
./build/doctotext --meta paper.pdf

# Unix 管道组合处理
./build/doctotext report.doc | grep -i "confidential" | head -n 10
```

**增强版离线 OCR CLI（`doctotext-enh`，内置 PP-OCRv6，详见 [enh/README.md](enh/README.md)）：**
```bash
# 文档 + 内嵌附件 + 扫描 PDF / 图片 OCR 一步抽取
./doctotext-enh scanned_image.pdf
./doctotext-enh --ocr-tag embedded_image.docx

# 极速跳过 OCR（纯文本文档也会按需懒跳过，无模型加载开销）
./doctotext-enh --no-ocr report.pdf

# 默认已开启 360° 旋转纠偏（可通过 --no-ocr-auto-rotate 关闭）；热切换模型规格（tiny | medium | high）
./doctotext-enh rotated_scan.png
./doctotext-enh --no-ocr-auto-rotate normal_scan.png
./doctotext-enh --ocr-profile=medium --ocr-models=/path/to/ppocr_v6 scan.pdf
```

---

## 预编译发行包运行环境要求

- **Linux（`x86_64` / `arm64` / `x86`）**：基于 **Ubuntu 20.04** 容器环境构建并通过 ABI 上限门禁（`GLIBC <= 2.31`、`GLIBCXX <= 3.4.28`、`CXXABI <= 1.3.12`），要求目标系统具备 `GLIBC >= 2.31`、`GLIBCXX >= 3.4.28`、`CXXABI >= 1.3.12`（兼容 **Ubuntu 20.04+**、Debian 11+、RHEL/AlmaLinux/Rocky 9+ 等主流发行版）。`doctotext-enh` 已通过 `$ORIGIN/lib` 自带非基础共享库。
- **Windows**：基础版 `doctotext` 提供 64 位（`win64`）与 32 位（`win32`）构建；增强版 `doctotext-enh`（`x64`）要求 **64 位 Windows 10 / 11 / Server 2016+**（理论 API 最低下限为 Windows 8 / Server 2012），且需系统已安装 **Microsoft Visual C++ 2015–2022 (x64) Redistributable**（ONNX Runtime 1.20.0 依赖；暂不支持 Windows 7 与 32 位系统）。

---

## 从源码编译

### Linux (Ubuntu / Debian)

安装依赖：
```bash
# x86_64
sudo apt-get update && sudo apt-get install -y build-essential pkg-config libxml2-dev zlib1g-dev doxygen

# ARM64 / aarch64
sudo apt-get update && sudo apt-get install -y build-essential autoconf automake libtool pkg-config cmake doxygen \
  libxml2-dev zlib1g-dev libmimetic-dev libhtmlcxx-dev libgsf-1-dev libglib2.0-dev
```

编译：
```bash
make -j$(nproc)
```
编译产物（doctotext 可执行程序、libdoctotext.so 共享库及头文件）自动输出至 build/ 目录。

### 增强版离线 OCR CLI（`doctotext-enh`）

先编译上方核心库（`RUN_TESTS=0 make -j4`），再拉取预编译极简静态 OpenCV 4.10.0 与 ONNX Runtime 1.20.0 后用 CMake 编译测试（完整打包与环境说明见 [enh/README.md](enh/README.md)）：

```bash
python3 scripts/fetch_enh_deps.py --platform linux-x86_64   # 或 linux-arm64 / windows-x64
cmake -S enh -B enh/build_test -DCMAKE_BUILD_TYPE=Release -DBUILD_ENH_TESTS=ON
cmake --build enh/build_test -j4
(cd enh/build_test && ctest --output-on-failure)
```

### Windows (MSYS2 + MinGW-w64)

在 MSYS2 MinGW-w64 终端中运行：
```bash
pacman -Syu && pacman -S base-devel git mingw-w64-x86_64-toolchain doxygen unzip

# 64 位构建:
ARCH=win64 make -j4

# 32 位构建:
ARCH=win32 make -j4
```

### macOS

```bash
brew install doxygen libffi zlib xz gcc
make -j$(sysctl -n hw.ncpu)
```

---

## 验证与测试

- 全量回归测试：
  ```bash
  make test
  ```
  执行覆盖二进制 OLE、OOXML、ODF 及多编码纯文本文件的自动化回归测试集。

- 图像与内嵌 OCR 测试：
  ```bash
  make test_img
  # 或直接指定单个文档测试：
  LD_LIBRARY_PATH=./build ./tests/test_img_runner tests_img/embedded_image2.pdf
  ```
  处理 tests_img/ 目录下的独立图片（PNG, JPEG, WebP, BMP, TIFF, GIF）、内嵌图片复合文档及扫描件，输出实测 OCR 识别结果。

- 左右分栏文档对比工作台（examples/viewer）：
  ```bash
  ./examples/run_viewer.sh
  # 可选参数: ./examples/run_viewer.sh --port 9000 --dir ./tests --tika-jar /path/to/tika-app.jar
  ```
  启动零外部依赖的本地 Web 对比页面，左侧支持 PDF 插件 / pdftoppm 栅格 / LibreOffice 文档预览，右侧对比 DocToText、PP-OCRv6 与 Apache Tika 解析输出。跨机部署与三方依赖说明见 [examples/README.md](examples/README.md)。

---

## 许可证与致谢

- 最初由 [SILVERCODERS](http://silvercoders.com/) 开发 (2006–2013)。
- 由 lithiumFlower 维护并现代化 (2020–2022)。
- 由 [lilucpp](https://github.com/lilucpp) 维护 (2025–至今)。

本项目采用 GNU General Public License version 2 (GPL-2.0) 许可证。详见 [COPYING.GPL](COPYING.GPL)。
