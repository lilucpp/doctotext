# DocToText-Enhanced (`doctotext-enh`)

`doctotext-enh` 是基于核心库 `libdoctotext` 构建的增强型独立命令行工具，默认启用内嵌文档/文件提取与内置 **PP-OCRv6**（ONNX Runtime + 轻量静态 OpenCV）离线 OCR 能力，同时完整保留原版 `doctotext` 核心库和轻量化 CLI 的无重依赖特性。

---

## 1. 目录结构

```text
enh/
├── CMakeLists.txt                # doctotext-enh / doctotext_enh_core / test_enh_unit 构建定义
├── main_enh.cpp                  # CLI 入口（兼容原版全部文档参数 + 新增 OCR 参数）
├── ocr/
│   ├── ocr_types.h               # 引擎无关的数据结构（OcrImageInput / OcrBackendConfig / OcrResult）
│   ├── i_ocr_engine.h            # OCR 后端抽象接口（IOcrEngine）
│   ├── ocr_engine_factory.h/.cpp # 引擎工厂（通过 --ocr-engine 路由具体实现）
│   ├── image_filter.h/.cpp       # 3 级前级过滤（魔数探测、微小图标/低方差/纯色图/极窄长图拦截）
│   ├── model_locator.h/.cpp      # 可执行文件相对路径 / 环境变量 / model.ini 模型定位器
│   └── ppocr_v6_engine.h/.cpp    # PP-OCRv6 Det/Cls/Rec、XY-Cut 多栏阅读序、多页 TIFF、多帧 GIF
├── tests/
│   └── test_enh_unit.cpp         # 单元测试与 C API 端到端集成测试
└── third_party/
    ├── onnxruntimehelper/        # ONNX Runtime C++ 封装（含 CPU arena shrinkage 支持）
    └── stb/stb_image.h           # 用于解码单帧及多帧动画 GIF（STBI_ONLY_GIF）
```

### 核心特性
- **默认直出拼入正文**：同时启用文档内嵌对象解析与图片 OCR，并将识别文本直接融入正文输出（可选 `--ocr-tag` 加 `[图片文字: ...]` 标签，`--no-ocr` 彻底关闭 OCR）。
- **多格式图片支持**：`JPG / JPEG / JFIF / PNG / BMP / 无头 DIB / WebP / TIFF`（支持多页 TIFF）、`GIF`（支持单帧与多帧动画关键帧抽取 + 跨帧行文本去重）、`JP2 / J2K / JPX / JPC`（JPEG 2000）、`FITS (.fit/.fits)`、`Alias PIX (.pix)` 及 `PNM / PPM / PGM / PBM`。
- **版面阅读顺序优化**：
  - 支持双栏/三栏文档 XY-Cut 阅读顺序重排（支持剥离跨栏标题/横幅/居中页码后自动分栏），避免左右栏文字混拼在同一行；
  - 多行表格场景下，同排宽间距单元格自动以 `\t` 分隔，单行宽松句式保持空格拼接；
  - 默认内置三档图片过滤，避免文档内装饰小图标、分割线或空白占位图产生无效推理与噪声。

### 预编译发行包运行环境要求
- **Linux (`x86_64` / `arm64`)**：在 **Ubuntu 20.04** 容器环境编译并通过 ABI 上限门禁（要求宿主运行库 `GLIBC >= 2.31`、`GLIBCXX >= 3.4.28`、`CXXABI >= 1.3.12`），兼容 **Ubuntu 20.04+**、Debian 11+、RHEL/AlmaLinux/Rocky 9+ 等主流发行版；包内通过 `$ORIGIN/lib` 自带非基础共享库，无需安装 Python 或系统 OpenCV/ONNX Runtime。
- **Windows (`x64`)**：要求 64 位 **Windows 10 / 11 / Server 2016+**（理论 API 最低下限为 Windows 8 / Server 2012），系统需具备 **Microsoft Visual C++ 2015–2022 (x64) Redistributable**（ONNX Runtime 1.20.0 依赖）。暂不支持 Windows 7 与 32 位系统。

---

## 2. 编译、测试与打包

### 2.1 编译核心库与运行 `doctotext-enh` 测试

```bash
# 1. 先编译核心 libdoctotext（关闭旧测试或按需 RUN_TESTS=1）
RUN_TESTS=0 make -j4

# 2. 自动拉取预编译极简静态 OpenCV 与 ONNX Runtime（linux-x86_64）
python3 scripts/fetch_enh_deps.py --platform linux-x86_64

# 3. 编译 enh 与测试集，并运行 CTest（共 12 项单测与 CLI 集成测试）
cmake -S enh -B enh/build_test -DCMAKE_BUILD_TYPE=Debug -DBUILD_ENH_TESTS=ON
cmake --build enh/build_test -j4
(cd enh/build_test && ctest --output-on-failure)
```

### 2.2 一键生成自包含分发包

- **Linux (`linux-x86_64` / `linux-arm64`)**：
  ```bash
  ./scripts/package_enh_linux.sh
  # 输出: dist/doctotext-enh-linux-x86_64.tar.gz（解压即可独立运行，内置 $ORIGIN/lib RPATH 与 tiny 模型）
  ```
- **Windows 64 位（在 MinGW-w64 / MSYS2 环境下）**：
  ```bash
  ./scripts/package_enh_win64.sh
  # 输出: dist/doctotext-enh-windows-x64.zip
  ```

---

## 3. CLI 用法与常用参数

```bash
./doctotext-enh [选项] <文件路径>
```

主要 OCR 相关参数（完整文档解析参数与原版 `doctotext --help` 一致）：

| 参数 | 默认值 | 说明 |
| :--- | :--- | :--- |
| `--no-ocr` | 关闭 | 完全禁用内置 OCR（退化为纯文本+容器解析） |
| `--ocr-engine=[NAME]` | `ppocr-v6` | 指定 OCR 引擎后端名称 |
| `--ocr-profile=[tiny\|medium\|high]` | `tiny` | 选择模型档位（对应 `models/ppocr_v6/<profile>`） |
| `--ocr-models=[DIR]` | 自动探测 | 显式指定模型目录（也可通过 `DOCTOTEXT_OCR_MODELS` 指定） |
| `--ocr-threads=[N]` | `2` | ONNX Runtime CPU `intra_op_num_threads` |
| `--ocr-limit-side=[N]` | 按档位默认 | 覆盖检测阶段最大边缩放限制 |
| `--ocr-no-filter` | 开启过滤 | 关闭装饰小图标 / 纯色图 / 长宽比过滤 |
| `--ocr-auto-rotate` / `--no-ocr-auto-rotate` | 开启 | 开关全 360° 增强旋转检测（竖框 90°/270° 先验 + Top-3 置信度门控 180° 纠偏，默认开启） |
| `--ocr-card` | 关闭 | 开启卡证/票据专项模式（高清大图>=1500px自适应放大检测、禁用双栏劈分阅读序、`[签章]`/`[照片区]` 隔离、双语副标折叠及上下键值配对显示） |
| `--ocr-tag` | 关闭 | 用 `[图片文字: ...]` 标记包裹识别出的图片内容 |
| `--ocr-opt=[KEY=VALUE]` | — | 透传后端微调参数（如 `det_db_thresh=0.25`、`unclip_ratio=1.6`、`auto_rotate=0`、`card=1`） |

---

## 4. 集成 `PP-OCRv6 small / medium / high` 模型步骤

仓库默认在 `models/ppocr_v6/tiny/` 仅内置了约 **6.1 MB** 的 `tiny` 模型。无需修改 C++ 代码或重新编译，按以下目录规范即可随时接入并切换 `small`、`medium` 等更高精度模型。

### 4.1 放置模型文件

在可执行文件同级的 `models/ppocr_v6/`（或仓库根目录 `models/ppocr_v6/`）下新建对应档位子目录，例如 `small/` 或 `medium/`：

```text
models/ppocr_v6/
├── tiny/                                  # 默认内置 (~6.1 MB)
├── small/                                 # 约 30.5 MB（推荐精度升级档）
│   ├── model.ini
│   ├── PP-OCRv6_small_det_onnx/inference.onnx
│   └── PP-OCRv6_small_rec_onnx/
│       ├── inference.onnx
│       └── chars.txt
└── medium/                                # 约 134 MB（高精度高耗时）
    ├── model.ini
    ├── PP-OCRv6_medium_det_onnx/inference.onnx
    └── PP-OCRv6_medium_rec_onnx/
        ├── inference.onnx
        └── chars.txt
```

> `ModelLocator::FindModelByRole()` 同时兼容简写文件名（如直接放置 `det.onnx`、`rec.onnx`、`chars.txt` 或 `det/inference.onnx` + `rec/inference.onnx`）。

### 4.2 编写 `model.ini`

在 `small/`（或 `medium/`）目录内创建 `model.ini`（字段定义见 `enh/ocr/model_locator.cpp`）：

```ini
# PP-OCRv6 Small / Medium Profile 配置示例
det_model=PP-OCRv6_small_det_onnx/inference.onnx
rec_model=PP-OCRv6_small_rec_onnx/inference.onnx
dict=PP-OCRv6_small_rec_onnx/chars.txt

# 可选：方向分类模型（若有 48x192 ONNX 分类模型）
# cls_model=PP-OCRv6_cls_onnx/inference.onnx

# 字典首行是否已含 CTC blank 占位、末尾是否额外追加空格符
# （PPOCRv6Engine::Initialize 亦会根据 Rec 输出类别数自动检测缺省空格槽位）
dict_has_blank_at_0=true
append_space_to_dict=true

color_order=BGR
det_limit_type=max
limit_side_len=960
embedded_limit_side_len=640
max_side_limit=2048
det_db_thresh=0.3
det_box_thresh=0.6
unclip_ratio=1.5
rec_img_h=48
rec_min_w=320
rec_max_w=3200
cls_thresh=0.9
```

> 若希望针对 `medium` 处理更小的文档衬线字，可将 `embedded_limit_side_len` 调整为 `768`、`max_side_limit` 设为 `2560`。

### 4.3 运行与打包切换

- **运行时通过 profile 切换**（要求已放入 `models/ppocr_v6/<profile>/`）：
  ```bash
  ./doctotext-enh --ocr-profile=small input.pdf
  ./doctotext-enh --ocr-profile=medium input.pdf
  ```
- **外挂任意路径模型目录**：
  ```bash
  ./doctotext-enh --ocr-models=/opt/models/ppocr_v6/medium input.pdf
  # 或使用环境变量
  DOCTOTEXT_OCR_MODELS=/opt/models/ppocr_v6 ./doctotext-enh --ocr-profile=small input.pdf
  ```
- **打入离线压缩包**：
  打包脚本 `scripts/package_enh_linux.sh` 与 `scripts/package_enh_win64.sh` 都会整目录复制 `models/ppocr_v6/`。将 `small/` 或 `medium/` 放入后再运行打包脚本即可一起打包分发。

---

## 5. 集成其他 OCR 引擎示例说明

`doctotext-enh` 通过 `enh/ocr/i_ocr_engine.h` 中的 `IOcrEngine` 抽象接口与具体 OCR SDK / 推理库完全隔离。新增其他 OCR 引擎（如 Tesseract、RapidOCR、云端 HTTP OCR 等）只需以下 **3 步**：

### 5.1 实现 `IOcrEngine` 接口

在 `enh/ocr/` 下新建实现类，例如 `custom_ocr_engine.h` / `custom_ocr_engine.cpp`：

```cpp
// enh/ocr/custom_ocr_engine.h
#ifndef DOCTOTEXT_ENH_OCR_CUSTOM_OCR_ENGINE_H
#define DOCTOTEXT_ENH_OCR_CUSTOM_OCR_ENGINE_H

#include "i_ocr_engine.h"

namespace doctotext_enh {
namespace ocr {

class CustomOcrEngine final : public IOcrEngine {
public:
    std::string Name() const override { return "custom-ocr"; }

    bool Initialize(const OcrBackendConfig& config, std::string* err = nullptr) override;
    OcrResult Recognize(const OcrImageInput& input) override;
    void Unload() override;

private:
    OcrBackendConfig config_;
    bool initialized_ = false;
};

} // namespace ocr
} // namespace doctotext_enh

#endif
```

实现文件可复用公共前级过滤模块 `ImageFilter`（避免把所有装饰图标、1x1 追踪像素也送入后端识别）：

```cpp
// enh/ocr/custom_ocr_engine.cpp
#include "custom_ocr_engine.h"
#include "image_filter.h"

namespace doctotext_enh {
namespace ocr {

bool CustomOcrEngine::Initialize(const OcrBackendConfig& config, std::string* err) {
    config_ = config;
    // 在此读取 config.model_dir / config.threads / config.extra_opts
    // 初始化目标 OCR SDK / API 客户端，失败时写 *err 并返回 false
    initialized_ = true;
    return true;
}

OcrResult CustomOcrEngine::Recognize(const OcrImageInput& input) {
    OcrResult result;
    if (!initialized_ || !input.encoded_bytes || input.encoded_size == 0) {
        result.error_message = "Custom OCR engine not initialized or empty input";
        return result;
    }

    // 复用统一前级图过滤（仅看图像编码头与尺寸/大小策略）
    if (config_.enable_filter) {
        const FilterOptions fopt = input.is_embedded
            ? FilterOptions::EmbeddedDefaults()
            : FilterOptions::StandaloneDefaults();
        const ImageFilter filter(fopt);
        if (filter.PrecheckBuffer(input.image_name, input.encoded_bytes, input.encoded_size) != FilterDecision::kPass) {
            result.success = true;
            result.filtered = true;
            return result;
        }
    }

    // TODO: 调用外部 OCR 库解码 input.encoded_bytes 并识别
    // 填充 result.lines、result.full_text、result.total_ms
    result.success = true;
    return result;
}

void CustomOcrEngine::Unload() {
    initialized_ = false;
}

} // namespace ocr
} // namespace doctotext_enh
```

### 5.2 在 `OcrEngineFactory` 注册名称

编辑 `enh/ocr/ocr_engine_factory.cpp`：

```cpp
#include "custom_ocr_engine.h"
...
std::unique_ptr<IOcrEngine> OcrEngineFactory::CreateEngine(const std::string& engine_name) {
    const std::string norm = NormalizeEngineName(engine_name);
    if (norm.empty() || norm == "ppocr-v6" || norm == "ppocr_v6" || norm == "ppocr") {
        return std::make_unique<PPOCRv6Engine>();
    }
    if (norm == "custom-ocr" || norm == "custom") {
        return std::make_unique<CustomOcrEngine>();
    }
    return nullptr;
}
```

### 5.3 注册进 CMake 并调用

在 `enh/CMakeLists.txt` 的 `doctotext_enh_core` 源码列表加入 `ocr/custom_ocr_engine.cpp`（若有外部 SDK 库同时加入 `target_link_libraries(doctotext_enh_core PUBLIC ...)`），编译后即可通过 CLI 切换：

```bash
./doctotext-enh --ocr-engine=custom-ocr --ocr-opt endpoint=http://127.0.0.1:8080 sample.pdf
```

---

## 6. 典型测试图片目录说明（`tests_img/`）

仓库根目录 `tests_img/` 下除基础格式回归文件（`standalone.*`、`embedded_image.*`、`scanned_image.pdf`）外，还收录了来自 Apache Tika、Unstructured 与真实文档集的典型测试样本：

| 样本文件 | 典型测试场景 |
| :--- | :--- |
| `tests_img/double_column.jpg` | 双栏法规扫描页 + 跨栏标题 + 居中页码（检验 XY-Cut 分栏阅读顺序） |
| `tests_img/table_multicolumn.png` | 多行多列统计表（检验按行输出与 `\t` 单元格分隔） |
| `tests_img/paper_with_table.jpg` | 学术论文表格及密集小字体 |
| `tests_img/chart_embedded_table.jpg` | 科研曲线图与图注 |
| `tests_img/chinese_doc.jpeg` | 中文段落识别 |
| `tests_img/form_da.png` / `tests_img/form_da.webp` | 整页文档排版与 PNG/WebP 一致性 |
| `tests_img/multipage.tif` | 2 页多页 TIFF 合并提取 |
| `tests_img/multiframe_slides.gif` | 3 帧英文幻灯片 GIF（含跨帧重复标题去重） |
| `tests_img/multiframe_subtitles.gif` | 4 帧中英双语字幕切换 GIF |
| `tests_img/multiframe_table_steps.gif` | 3 帧表格步骤状态变化 GIF（含跨帧去重与 `\t` 分列） |
| `tests_img/rotated_mixed.png` | 顺时针倾斜约 10° 的常规扫描页（检验四角点排序与默认 Deskew 摆正） |
| `tests_img/rotated_page_90.pdf` | 旋转页 PDF 文字层样本 |

---

## 7. 图像旋转行为与增强方向模式

### 7.1 内置旋转机制与开关
- **默认模式（方案 A，零额外耗时）**：自动采用 X 优先四角点排序消除倾斜长行倒置 Bug，并根据 `Det` 长框倾角中位数对 $|\theta| \in [2^\circ, 65^\circ)$ 的倾斜拍照/扫描件自动执行轻量 `warpAffine` 摆正重认；`0°` 正常图额外开销 $< 0.01\text{ ms}$。
- **全 360° 增强模式（默认开启，可通过 `--no-ocr-auto-rotate` 或 `--ocr-opt auto_rotate=0` 关闭）**：在倾斜纠偏基础上增加 `Det` 竖框占比先验（识别 `90°/270°` 侧转整页）与 Top-3 最长框早期置信度门控（识别 `180°` 倒置页）。正常 `0°` 图片会复用前 3 框识别结果，额外推理耗时 **`0.0 ms`**；大角度旋转页实测覆盖 `0°~360°` 全角度。
- **同页正倒混排（可选外挂行分类模型）**：如同一张图内既有正向正文又夹杂倒置 180° 行，可在 `model.ini` 中配置 `cls_model=` 挂载轻量行级方向模型（同时支持传统 `48x192` 的 `ch_ppocr_mobile_v2.0_cls` 及 `80x160` 的 `PP-LCNet_x0_25_textline_ori`）。

### 7.2 实测耗时对比（PP-OCRv6 tiny，Linux x86_64 2 线程）

1. **不同角度探测方案全 360° 对比（`form_da.png`, 38 行）**：
   - **无条件整图 OSD（如 `tesseract --psm 0`）**：对无旋转正常图也会额外耗费 `605–1112 ms`，且部分排版页容易失败。
   - **4 分类方向模型（`PP-LCNet_x1_0_doc_ori`, `6.5 MB`）+ 方案 A + 行模型（`textline_ori`, `996 KB`）**：单次 `doc_ori` 仅耗时 `6–10 ms`，标准象限（`0°/90°/180°/270°`）表现稳定；但在 `35°/135°/315°` 等接近 `45°` 象限边界时，离散 4 分类易错判相邻象限。`textline_ori` 单行增耗仅 `~1.3 ms`，适合解决同页 `0°+180°` 正倒混排。
   - **内置增强模式（`--ocr-auto-rotate` 方案 2，0 新增模型体积）**：`0°` 正常图复用抽检结果零冗余开销；对 `0°~315°` 全 10 组测试角度均实现 100% 纠偏通过（识别置信度 `0.970–0.981`），异常大角度页总耗时通常仅比 `0°` 增加 `~150–400 ms`。
