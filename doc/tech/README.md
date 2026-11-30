# DocToText 增强版技术梳理与推广 TODO

> 本文档用于沉淀 DocToText（`lilucpp/doctotext`，当前版本 `v5.1.6`）相比原版 SILVERCODERS `0.2.x` 与 `lithiumFlower` 分支的核心技术演进、实测性能数据及后续技术分享 / 社区推广计划。

---

## 一、核心增强技术点梳理（可直接用于技术文章大纲）

### 1. PDF 2D 空间阅读序重建与复杂版面解析
* **问题背景**：传统轻量 PDF 抽取器（包括早期 DocToText 与部分纯文本流解析器）仅按内容流顺序拼接文本，遇到双栏排版、学术公式上下标、侧边栏或页眉页脚时极易出现跨栏串行与乱序。
* **工程方案**：
  * 引入基于 CTM（Current Transformation Matrix）变换矩阵的 2D 几何排序与分栏分割算法；
  * 实现公式基线聚类（baseline clustering），保留数学表达式与多栏论文的自然阅读顺序；
  * 实现页脚重复去重与 `--compact-whitespace` / `doctotext_formatting_style_set_compact_whitespace()` 空白规范化；
  * 完整支持 `/EmbeddedFiles`（含 B-Tree `/Kids`）、`FileAttachment`、`/Annots` 批注、Form XObject 作用域字体、`/Differences` 字形映射及 AcroForm / XFA 表单提取。

### 2. 解耦的 IoC 图片解析回调与双层 PDF 智能去重
* **设计哲学**：`DocToText` 坚持**不内置**任何重型 OCR/视觉模型（避免绑定特定推理框架与模型体积膨胀），通过 `doctotext_extractor_params_set_image_parser_callback()`（C API）与 `PlainTextExtractor::setImageParserCallback()`（C++ API）将原始图像字节流透传给上层调用方（可自由对接 PaddleOCR、ONNX Runtime、Tesseract 或多模态大模型）。
* **关键能力**：
  * 支持 PDF 内嵌图像流解码与派发（JPEG、Flate、PNG、BMP、JBIG2 via `jbig2dec`、CCITT G3/G4 via `poppler_ccitt`）；
  * 支持独立图片格式（PNG/JPG/WebP/BMP/TIFF/GIF/PNM）识别与回调；
  * **双层（可搜索）PDF 去重**：自动检测已有文字层的扫描背景底图，跳过冗余 OCR 调用；
  * **纯扫描 PDF 兜底**：无文本流时自动将 Image XObject 派发给回调，并通过 `parse_document_images`（默认关闭）与独立图片解析精确解耦（`v5.1.6`）。

### 3. 跨编译器稳定的纯 C ABI（C API First）
* **工程痛点**：Windows 下若使用 MinGW-w64 GCC 编译 DLL，而宿主程序使用 MSVC、Python、Go 或 Rust 调用 C++ 接口，极易因 STL 内存布局、Name Mangling 与异常处理 ABI 不兼容而崩溃。
* **解决方案**：
  * 以 `doctotext_c_api.h` 为首要稳定契约（Win32 显式声明 `__cdecl`）；
  * 配合结构化状态枚举 `doctotext_status`（`DOCTOTEXT_STATUS_OK` / `DOCTOTEXT_STATUS_ERROR` / `DOCTOTEXT_STATUS_ENCRYPTED`）与 `doctotext_process_file_ex()` / `doctotext_process_file_from_buffer_ex()`，支持跨语言零三方依赖 FFI（如 Python 标准库 `ctypes`）。

### 4. 跨格式统一递归内嵌对象提取与安全防护
* **覆盖范围**：统一递归解析 DOC、DOCX、XLS、XLSX、PPT、PPTX、ODF、RTF（`\objdata`）及 PDF 内嵌附件/OLE 对象（含 Excel `MSODRAWINGGROUP` EMF BLIPs 中的内嵌 PDF、PPT `RT_ExOleObjStg`）。
* **安全边界**：内置最大递归深度限制（depth=4）、对象数量上限与 Zip-Bomb 防护；明确界定“单文档/内存缓冲解析”边界，压缩包（`DOCTOTEXT_PARSER_ARCHIVE`）仅做纳秒级魔数嗅探而不捆绑 `libarchive`，将容器拆包与进程崩溃隔离留给上层调度 Worker。

### 5. Office 边缘格式、iWork 13/18 与字符编码/解密加固
* **Office 深度补全**：支持 MS-OFFCRYPTO VelvetSweatshop OOXML 解密、空密码 PDF 自动解密（`poppler_decrypt`）、ECMA-376 非标准 `_rels/.rels` 主文档定位、OOXML SmartArt、Excel `TXO` 文本框与 legacy BIFF4/BIFF5、DOC `EQ` 域与音标提取、PPT 非占位符母版/版式文本、ODP 母版页脚及线程安全 `libxml2` 初始化。
* **iWork / RTF / HTML**：新增现代 Apple iWork 13/18 `.iwa`（Snappy + Protobuf）解析；增强 RTF `ansicpg65001` UTF-8 解码与未闭合花括号容错；支持首部锚定裸 HTML 片段（`<p>` / `<div>` / BOM / 注释）识别。
* **编码探测与魔数嗅探 API**：导出基于 `libcharsetdetect` 的 `doctotext_detect_encoding()` / `doctotext_detect_file_encoding()` 与格式嗅探接口，并修正 `ARCHIVE` / `IMAGE` 解析失败后的无效重探（`v5.1.6`）。

### 6. 零依赖本地对比调试工作台（QA Workbench）
* 在 `examples/viewer/` 下提供不依赖 `npm` / `pip` 的左右分栏对比工作台（左栏源文档预览，右栏 DocToText / PP-OCRv6 / Apache Tika 并排及 Unified Diff 对比），便于日常回归排查与画质/排版验收。

---

## 二、千份混合文档实测基准（汇总统计）

* **测试环境**：AMD Ryzen 7 PRO 4750U（16 线程）、Ubuntu Linux、OpenJDK 21.0、Python 3.12（页缓存预热）。
* **测试样本**：分层抽取 1,000 份混合格式文档（共 `64.79 MB`，涵盖 `.docx` 300、`.doc` 150、`.pdf` 150、`.pptx` 100、`.ppt` 80、`.xlsx` 80、`.xls` 80、`.rtf` 30、`.txt` 15、`.odt` 5、`.ods` 5、`.odp` 5）。

| 引擎 / 对比维度 | 样本规模 | 总耗时 | 吞吐速率 | 成功数 / 备注 |
| :--- | :---: | :---: | :---: | :--- |
| **DocToText C API（单线程进程内）** | 1,000 份 / 64.79 MB | **2.057 s** | **486.3 files/s** / **31.50 MB/s** | `1000/1000`；真实峰值 `VmHWM` **25.3 MB**（稳态 `VmRSS` `21.4–24.5 MB`） |
| **DocToText C API（8 进程并发）** | 1,000 份 / 64.79 MB | **0.501 s** | **1,995.8 files/s** / **129.31 MB/s** | `1000/1000`；提取文本 `5.10 MB` |
| **DocToText vs `python-docx`** | 300 份 DOCX / 12.09 MB | **0.248 s** vs 3.019 s | **48.67 MB/s** vs 4.00 MB/s | DocToText 快约 **12.2x** |
| **DocToText vs `pypdf` / `pdftotext`** | 150 份 PDF / 21.71 MB | **1.171 s** vs 6.048 s / 3.007 s | **18.54 MB/s** vs 3.59 / 7.22 MB/s | 比 `pypdf` 快 **5.2x**（提取正文 670.1 KB vs 629.1 KB） |
| **Apache Tika 1.28.5（单 JVM 批量）** | 10% 抽样 100 份 / 8.04 MB | 34.942 s | 2.9 files/s / 0.23 MB/s | 4 批 × 25 文件预热 JVM；吞吐差距超 **130x**（单线程） |

---

## 三、后续推广与技术分享 TODO

### 近期工程打磨（提升首印象与可用性）
- [ ] **GitHub Topics 修正**：检查仓库右侧 Topics 中的拼写错误 `knowlegege-base` → 改为 `knowledge-base`。
- [ ] **GitHub Pages 自动发布**：新增 `.github/workflows/pages.yml`，在 CI 中执行 `doxygen` 生成 `doc/html/` 并连同新官网 `doc/index.html` 发布至 `https://lilucpp.github.io/doctotext/`，将该网址填入 GitHub About → Website，并在 Google Search Console 提交索引。
- [ ] **Linux `$ORIGIN` RPATH 与 CMap 资源完善**：检查 `src/Makefile` 链接参数以补齐真实 `$ORIGIN` 运行路径（使 `build/doctotext` 脱离 `doctotext.sh` 也可直接运行），并评估默认打包常用预定义 CMap（如 `GBK-EUC-H`）以提升未内嵌字体的中文 PDF 解析成功率。
- [x] **千份连续解析内存稳定性验证**：已通过 `/proc/self/status` 真实核验，1,000 份混合文档连续解析全程 `VmHWM` 仅 **25.3 MB**（较 Python 进程基线 `16.5 MB` 仅增加 `+8.8 MB`，结束时 `VmRSS = 24.3 MB`），无内存泄漏或异常峰值。（此前脚本中 `ru_maxrss = 896.4 MB` 系 Linux 容器下子进程继承父进程历史高水位指标导致的测量伪影）。
- [ ] **补充视觉截图/GIF**：使用 `examples/viewer` 截取 DocToText + PP-OCRv6 与 Apache Tika 并排对比截图，嵌入 `README.md` 与 `README_zh.md` 首屏。

### 技术文章输出计划（获取外链与首批自然流量）
- [ ] **主推对比长文（中文 + 英文同步）**：
  * 拟题：《为什么我深度改造了 20 年前的 DocToText：用纯 C/C++ 无 JVM 替代 Apache Tika 做 RAG 文档预处理（附 1,000 份文档实测）》
  * 分发渠道：知乎、掘金、V2EX（分享创造）；英文版发 Dev.to / Hashnode、Reddit（`r/cpp`, `r/LocalLLaMA`, `r/RAG`）、Hacker News（`Show HN`）。
- [ ] **硬核专题文章 1（PDF & OCR 架构）**：
  * 拟题：《不内置 OCR 引擎的文本提取库：PDF 2D CTM 阅读序还原、双层 PDF 去重与回调式 IoC 架构实践》
- [ ] **硬核专题文章 2（C ABI 工程实践）**：
  * 拟题：《MinGW 编译的 C++ 库如何稳定给 MSVC / Python / Go 调用？C ABI 实战避坑》

### 生态成熟后提交清单
- [ ] **Python PyPI 打包**：基于稳定 C ABI 与 CI 预编译产物封装轻量 wheel（如 `pydoctotext` / `doctotext-py`），打通 `pip install` 入口以触达 RAG / LLM 开发者。
- [ ] **C/C++ 包管理器**：提交至 `vcpkg` / `Conan Center` / 自建 `Homebrew Tap`。
- [ ] **Awesome Lists 申报**：待上述文档站点、截图、CI 测试与包分发成熟后，按规范向 `awesome-cpp`、`awesome-c`、`awesome-rag` 等高星列表提 PR。
