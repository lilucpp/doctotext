# DocToText-enh 独立 CLI 工具（v5.1.7）发布：C/C++ 文档抽取 + 内置 PP-OCRv6 离线识别，解压即用无需 JVM / Python

之前在掘金分享了 **DocToText-enh（无 JVM 纯 C/C++ 文档与图片提取库）** 后，不少开发者关心一个更落地的用法：

> **“如果我不想自己写 C/C++ 回调去接 OCR，有没有一个命令行工具直接拿来就能同时抽正文、附件、扫描 PDF 和图片文字？”**

现在可以直接使用项目内置的增强版命令行工具 **`doctotext-enh`**（源码入口：`enh/main_enh.cpp`）。它在保留原版 `libdoctotext` 纯 C ABI 高速解析核心的基础上，内置了 **PP-OCRv6（ONNX Runtime + 轻量静态 OpenCV + stb_image）** 离线 OCR 引擎：**无需 JVM、无需 Python 环境、无需部署外部 OCR 服务**，下载发布包解压即可运行。

---

## 核心能力亮点

1. **文档文本 + 内嵌附件 + 图片 OCR 一步到位**
   - 统一支持 `DOC / XLS / XLSB / PPT / DOCX / XLSX / PPTX / ODF / iWork / RTF / PDF / EML / HTML` 及常见独立图片（`PNG / JPG / WebP / BMP / TIFF / GIF`）；
   - 默认递归解析内嵌文档，并将嵌入图片及纯扫描 PDF 的识别文本直接融入正文对应位置（加上 `--ocr-tag` 可用 `[图片文字: ...]` 显式标记来源）。

2. **惰性初始化（纯文本文档 0 推理开销）**
   - `main_enh.cpp` 内部通过 `LazyOcrContext` 实现按需加载：只有当真正遇到需要 OCR 的图片或纯扫描页面时，才会初始化 ONNX Runtime 会话与 PP-OCRv6 模型；处理常规纯文本 PDF/Office 时完全不触碰 OCR 模块，保持原生高速解析。

3. **工程化滤噪与版面阅读序处理**
   - **三级图片预过滤**：自动过滤文档中无意义的装饰小图标、分割线、纯色/低方差占位图（可用 `--ocr-no-filter` 关闭）；
   - **复杂扫描件与多帧图片兼容**：支持 PDF 内 **CCITT G3/G4**、**JBIG2** 扫描流、多页 TIFF，以及动图 GIF 关键帧抽取与跨帧文本去重；
   - **版面排序优化**：支持 EXIF 方向矫正、微倾斜补偿、双栏/多栏 XY-Cut 阅读序重排、表格对齐重构，以及可选 `--ocr-auto-rotate`（360° 旋转/倒置纠偏）。

4. **轻量打包，模型可热切换**
   - 压缩包内置约 **6.1 MB** 的 `PP-OCRv6 tiny` 模型（Windows x64 包约 **18 MB**，Linux x86_64 约 **31 MB**）；
   - 通过 `model.ini` 与 `--ocr-profile` / `--ocr-models` / `DOCTOTEXT_OCR_MODELS` 可无缝切换到 `small` / `medium` 等高精度模型，无需改代码重编译。

---

## 快速上手

从 [GitHub Releases (`v5.1.7`)](https://github.com/lilucpp/doctotext/releases/tag/v5.1.7) 下载对应平台包（支持 **Linux x86_64 / ARM64**：基于 Ubuntu 20.04 构建，要求 `GLIBC >= 2.31`、`GLIBCXX >= 3.4.28`、`CXXABI >= 1.3.12`，兼容 Ubuntu 20.04+；**Windows x64**：支持 64 位 Windows 10 / 11 / Server 2016+，需 VC++ 2015–2022 x64 运行库），解压即可运行：

```bash
# 1. 文档 + 扫描 PDF + 内嵌图片 OCR 一步抽取
./doctotext-enh scanned_image.pdf
./doctotext-enh --ocr-tag embedded_image.docx

# 2. 纯文本极速通道（完全跳过 OCR）
./doctotext-enh --no-ocr report.pdf

# 3. 旋转扫描图纠偏 / 切换高精度模型
./doctotext-enh --ocr-auto-rotate rotated_scan.png
./doctotext-enh --ocr-profile=medium --ocr-models=/path/to/ppocr_v6 scan.pdf
```

---

## 测试样本共建 & 持续优化反馈

受限于手头测试语料有限（目前工具内虽然带了实验性的 `--ocr-card` 参数，但针对身份证、驾驶证、火车票、登机牌等复杂卡证场景覆盖还远远不够完善），如果你在实际使用中：

- 希望强化特定**卡证 / 票据**的字段识别与排版显示；
- 或者遇到**识别不准、漏字、跨栏错乱、解析效果不理想的图片或文档**；

都非常欢迎在 GitHub Issue 中附上**脱敏后的示例图片/测试文件**反馈给我，作者会根据真实样本持续修正与优化识别及排版策略！
