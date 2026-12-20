#include <array>
#include <cassert>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

#include <opencv2/core.hpp>
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>

#include "doctotext_c_api.h"
#include "ocr/i_ocr_engine.h"
#include "ocr/image_filter.h"
#include "ocr/model_locator.h"
#include "ocr/ocr_engine_factory.h"
#include "ocr/ppocr_v6_engine.h"

namespace fs = std::filesystem;
using namespace doctotext_enh::ocr;

namespace {

int g_failures = 0;

#define EXPECT_TRUE(cond)                                                                         \
    do {                                                                                          \
        if (!(cond)) {                                                                            \
            std::cerr << "[FAIL] " << __FILE__ << ":" << __LINE__ << " EXPECT_TRUE(" #cond ")\n"; \
            ++g_failures;                                                                         \
        }                                                                                         \
    } while (0)

#define EXPECT_EQ(a, b)                                                                            \
    do {                                                                                           \
        const auto& _va = (a);                                                                     \
        const auto& _vb = (b);                                                                     \
        if (!(_va == _vb)) {                                                                       \
            std::cerr << "[FAIL] " << __FILE__ << ":" << __LINE__ << " EXPECT_EQ(" #a ", " #b ")\n"; \
            ++g_failures;                                                                          \
        }                                                                                          \
    } while (0)

std::vector<uint8_t> ReadFileBytes(const std::string& path) {
    std::ifstream ifs(fs::u8path(path), std::ios::binary);
    if (!ifs.is_open()) return {};
    return std::vector<uint8_t>((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
}

std::string TestAsset(const std::string& rel) {
    return (fs::path(DOCTOTEXT_TEST_ROOT) / fs::u8path(rel)).lexically_normal().u8string();
}

void TestImageFilterHeaders() {
    // 1. PNG IHDR 1280x720
    std::vector<uint8_t> png(24, 0);
    png[0] = 0x89; png[1] = 'P'; png[2] = 'N'; png[3] = 'G';
    png[4] = 0x0D; png[5] = 0x0A; png[6] = 0x1A; png[7] = 0x0A;
    png[16] = 0x00; png[17] = 0x00; png[18] = 0x05; png[19] = 0x00; // 1280
    png[20] = 0x00; png[21] = 0x00; png[22] = 0x02; png[23] = 0xD0; // 720
    auto dim = ImageFilter::ProbeBufferDimensions(png.data(), png.size());
    EXPECT_TRUE(dim.valid);
    EXPECT_EQ(dim.width, 1280);
    EXPECT_EQ(dim.height, 720);

    // 2. BMP 320x240
    std::vector<uint8_t> bmp(26, 0);
    bmp[0] = 'B'; bmp[1] = 'M';
    bmp[18] = 0x40; bmp[19] = 0x01; // 320 LE
    bmp[22] = 0xF0; bmp[23] = 0x00; // 240 LE
    dim = ImageFilter::ProbeBufferDimensions(bmp.data(), bmp.size());
    EXPECT_TRUE(dim.valid);
    EXPECT_EQ(dim.width, 320);
    EXPECT_EQ(dim.height, 240);

    // 2b. Headerless DIB (BITMAPINFOHEADER 40B, 320x240, 32bpp)
    std::vector<uint8_t> dib(40, 0);
    dib[0] = 40; // biSize
    dib[4] = 0x40; dib[5] = 0x01; // width = 320
    dib[8] = 0xF0; dib[9] = 0x00; // height = 240
    dib[12] = 1; // planes
    dib[14] = 32; // bpp
    dim = ImageFilter::ProbeBufferDimensions(dib.data(), dib.size());
    EXPECT_TRUE(dim.valid);
    EXPECT_EQ(dim.width, 320);
    EXPECT_EQ(dim.height, 240);

    // 2c. FITS 640x480
    {
        std::vector<uint8_t> fits(2880, ' ');
        auto set_card = [&](size_t idx, const std::string& text) {
            std::memcpy(fits.data() + idx * 80, text.data(), std::min<size_t>(80, text.size()));
        };
        set_card(0, "SIMPLE  =                    T");
        set_card(1, "BITPIX  =                    8");
        set_card(2, "NAXIS   =                    2");
        set_card(3, "NAXIS1  =                  640");
        set_card(4, "NAXIS2  =                  480");
        set_card(5, "END");
        dim = ImageFilter::ProbeBufferDimensions(fits.data(), fits.size());
        EXPECT_TRUE(dim.valid);
        EXPECT_EQ(dim.width, 640);
        EXPECT_EQ(dim.height, 480);
    }

    // 3. GIF89a 64x48
    std::vector<uint8_t> gif = {'G', 'I', 'F', '8', '9', 'a', 64, 0, 48, 0};
    dim = ImageFilter::ProbeBufferDimensions(gif.data(), gif.size());
    EXPECT_TRUE(dim.valid);
    EXPECT_EQ(dim.width, 64);
    EXPECT_EQ(dim.height, 48);

    // 4. JPEG SOF0 800x600
    std::vector<uint8_t> jpg = {
        0xFF, 0xD8,
        0xFF, 0xC0, 0x00, 0x11, 0x08,
        0x02, 0x58, // height = 600
        0x03, 0x20, // width = 800
        0x03, 0x01, 0x11, 0x00
    };
    dim = ImageFilter::ProbeBufferDimensions(jpg.data(), jpg.size());
    EXPECT_TRUE(dim.valid);
    EXPECT_EQ(dim.width, 800);
    EXPECT_EQ(dim.height, 600);

    // 5. Truncated buffer & high-bit MSB overflow dimensions (no UB)
    std::vector<uint8_t> bad = {0x89, 'P', 'N'};
    dim = ImageFilter::ProbeBufferDimensions(bad.data(), bad.size());
    EXPECT_TRUE(!dim.valid);

    std::vector<uint8_t> msb_png = png;
    msb_png[16] = 0x80; // >= 0x80 MSB would shift signed int if unguarded
    dim = ImageFilter::ProbeBufferDimensions(msb_png.data(), msb_png.size());
    EXPECT_TRUE(!dim.valid);

    std::vector<uint8_t> neg_bmp = bmp;
    neg_bmp[22] = 0x00; neg_bmp[23] = 0x00; neg_bmp[24] = 0x00; neg_bmp[25] = 0x80; // INT32_MIN height
    dim = ImageFilter::ProbeBufferDimensions(neg_bmp.data(), neg_bmp.size());
    EXPECT_TRUE(!dim.valid);
}

void TestImageFilterPolicies() {
    ImageFilter embedded(FilterOptions::EmbeddedDefaults());
    ImageFilter standalone(FilterOptions::StandaloneDefaults());

    // Small icon rejected for embedded, allowed for standalone
    EXPECT_EQ(embedded.CheckDimensions(16, 16), FilterDecision::kTooSmallIconOrThumbnail);
    EXPECT_EQ(standalone.CheckDimensions(24, 24), FilterDecision::kPass);

    // Extreme strip rejected for embedded
    EXPECT_EQ(embedded.CheckDimensions(800, 10), FilterDecision::kExtremeAspectRatioStrip);
    // Pixel bomb (>36MP) rejected
    EXPECT_EQ(embedded.CheckDimensions(10000, 5000), FilterDecision::kTooManyPixels);

    // Path rules
    EXPECT_TRUE(ImageFilter::IsCacheOrThumbnailPath("cache/emoji/smile.png"));
    EXPECT_TRUE(ImageFilter::IsCacheOrThumbnailPath("assets/logo_thumb.jpg"));
    EXPECT_TRUE(!ImageFilter::IsCacheOrThumbnailPath("word/media/image1.png"));

    // BGRA transparent compositing onto white
    cv::Mat bgra(4, 4, CV_8UC4, cv::Scalar(10, 20, 30, 0));
    bgra.at<cv::Vec4b>(0, 0) = cv::Vec4b(10, 20, 30, 255);
    cv::Mat norm = ImageFilter::NormalizeToBgr(bgra);
    EXPECT_EQ(norm.channels(), 3);
    EXPECT_EQ(norm.at<cv::Vec3b>(1, 1), cv::Vec3b(255, 255, 255));
    EXPECT_EQ(norm.at<cv::Vec3b>(0, 0), cv::Vec3b(10, 20, 30));

    // Solid color rejection vs textured image acceptance
    cv::Mat solid(100, 100, CV_8UC3, cv::Scalar(240, 240, 240));
    EXPECT_EQ(embedded.CheckDecodedImage(solid), FilterDecision::kSolidColorOrBlank);

    cv::Mat textured(100, 100, CV_8UC3, cv::Scalar(255, 255, 255));
    cv::rectangle(textured, cv::Rect(20, 20, 60, 60), cv::Scalar(0, 0, 0), -1);
    EXPECT_EQ(embedded.CheckDecodedImage(textured), FilterDecision::kPass);

    // UTF-8 effective char counter
    EXPECT_EQ(ImageFilter::CountEffectiveChars("  ... --- !!! "), size_t{0});
    EXPECT_EQ(ImageFilter::CountEffectiveChars("，。！？"), size_t{0});
    EXPECT_EQ(ImageFilter::CountEffectiveChars("测试 ABC 123!"), size_t{8});
}

void TestModelLocatorAndIni() {
    const auto tiny_preset = ModelLocator::PresetForProfile("tiny");
    const auto med_preset = ModelLocator::PresetForProfile("medium");
    const auto high_preset = ModelLocator::PresetForProfile("high");
    EXPECT_EQ(tiny_preset.embedded_limit_side_len, 640);
    EXPECT_EQ(med_preset.embedded_limit_side_len, 768);
    EXPECT_EQ(high_preset.limit_side_len, 1280);

    // Resolve repository tiny model
    const std::string repo_models = TestAsset("models/ppocr_v6");
    const std::string resolved = ModelLocator::ResolveModelDir(repo_models, "tiny");
    EXPECT_TRUE(!resolved.empty());

    PPOCRProfileSpec spec;
    std::string err;
    EXPECT_TRUE(ModelLocator::ResolvePPOCRFiles(resolved, "tiny", spec, &err));
    EXPECT_TRUE(fs::exists(fs::u8path(spec.det_model_path)));
    EXPECT_TRUE(fs::exists(fs::u8path(spec.rec_model_path)));
    EXPECT_TRUE(fs::exists(fs::u8path(spec.dict_path)));

    // Custom model.ini override test in temp directory
    const fs::path tmp_dir = fs::temp_directory_path() / "doctotext_enh_model_ini_test";
    std::error_code ec;
    fs::remove_all(tmp_dir, ec);
    fs::create_directories(tmp_dir, ec);
    {
        std::ofstream(tmp_dir / "custom_det.onnx") << "dummy";
        std::ofstream(tmp_dir / "custom_rec.onnx") << "dummy";
        std::ofstream(tmp_dir / "custom_cls.onnx") << "dummy";
        std::ofstream(tmp_dir / "custom_dict.txt") << "a\nb\n";
        std::ofstream ini(tmp_dir / "model.ini");
        ini << "det_model=custom_det.onnx\n"
            << "rec_model=custom_rec.onnx\n"
            << "cls_model=custom_cls.onnx\n"
            << "dict=custom_dict.txt\n"
            << "dict_has_blank_at_0=false\n"
            << "append_space_to_dict=true\n"
            << "limit_side_len=1280\n"
            << "det_db_thresh=0.25\n"
            << "unclip_ratio=1.8\n";
    }
    PPOCRProfileSpec custom_spec;
    EXPECT_TRUE(ModelLocator::ResolvePPOCRFiles(tmp_dir.u8string(), "high", custom_spec, &err));
    EXPECT_TRUE(!custom_spec.dict_has_blank_at_0);
    EXPECT_TRUE(custom_spec.append_space_to_dict);
    EXPECT_EQ(custom_spec.limit_side_len, 1280);
    EXPECT_TRUE(custom_spec.det_db_thresh > 0.24f && custom_spec.det_db_thresh < 0.26f);
    EXPECT_TRUE(custom_spec.unclip_ratio > 1.79f && custom_spec.unclip_ratio < 1.81f);
    EXPECT_TRUE(!custom_spec.cls_model_path.empty());
    fs::remove_all(tmp_dir, ec);

    // Missing dir should fail gracefully
    PPOCRProfileSpec missing_spec;
    std::string miss_err;
    EXPECT_TRUE(!ModelLocator::ResolvePPOCRFiles("/nonexistent_doctotext_dir", "tiny", missing_spec, &miss_err));
    EXPECT_TRUE(!miss_err.empty());
}

void TestCtcDecodeAndFactory() {
    // CTC decode: blank=0, deduplicate repeats
    std::vector<std::string> dict = {"blank", "A", "B", "C"};
    // T=5, C=4 -> classes: 1('A'), 1('A'), 0(blank), 2('B'), 3('C')
    std::vector<float> logits = {
        0.1f, 0.9f, 0.0f, 0.0f,
        0.1f, 0.8f, 0.0f, 0.0f,
        0.9f, 0.1f, 0.0f, 0.0f,
        0.0f, 0.1f, 0.95f, 0.0f,
        0.0f, 0.0f, 0.1f, 0.85f
    };
    float conf = 0.0f;
    const std::string decoded = PPOCRv6Engine::CtcDecode(logits.data(), 5, 4, dict, &conf);
    EXPECT_EQ(decoded, std::string("ABC"));
    EXPECT_TRUE(conf > 0.85f);

    // Unsupported engine name
    OcrBackendConfig bad_cfg;
    bad_cfg.engine_name = "nonexistent-engine";
    std::string err;
    auto bad_eng = OcrEngineFactory::CreateAndInitialize(bad_cfg, &err);
    EXPECT_TRUE(!bad_eng);
    EXPECT_TRUE(!err.empty());
}

void TestRealPPOCRv6AndCApiIntegration() {
    OcrBackendConfig cfg;
    cfg.engine_name = "ppocr-v6";
    cfg.profile = "tiny";
    cfg.model_dir = TestAsset("models/ppocr_v6");
    cfg.threads = 2;

    std::string err;
    auto engine = OcrEngineFactory::CreateAndInitialize(cfg, &err);
    EXPECT_TRUE(engine != nullptr);
    if (!engine) {
        std::cerr << "Engine init error: " << err << "\n";
        return;
    }

    // 1. Standalone images across formats (including GIF via stb_image)
    const std::vector<std::pair<std::string, std::string>> img_cases = {
        {"tests_img/standalone.png", "The quick brown fox"},
        {"tests_img/standalone.jpg", "Apache Tika"},
        {"tests_img/standalone.bmp", "BMP Sample"},
        {"tests_img/standalone.webp", "WEBP Sample"},
        {"tests_img/standalone.tiff", "TIFF Sample"},
        {"tests_img/standalone.gif", "GIF"}
    };
    for (const auto& kv : img_cases) {
        const auto bytes = ReadFileBytes(TestAsset(kv.first));
        EXPECT_TRUE(!bytes.empty());
        OcrImageInput input{bytes.data(), bytes.size(), kv.first, false};
        const OcrResult res = engine->Recognize(input);
        EXPECT_TRUE(res.success);
        EXPECT_TRUE(!res.full_text.empty());
        EXPECT_TRUE(res.full_text.find(kv.second) != std::string::npos);
    }

    // 1a. Headerless DIB (strip 14-byte BITMAPFILEHEADER from standalone.bmp) + doctotext DIB probing
    {
        const auto bmp_bytes = ReadFileBytes(TestAsset("tests_img/standalone.bmp"));
        EXPECT_TRUE(bmp_bytes.size() > 54 && bmp_bytes[0] == 'B' && bmp_bytes[1] == 'M');
        std::vector<uint8_t> dib_bytes(bmp_bytes.begin() + 14, bmp_bytes.end());
        doctotext_parser_type ext_type = DOCTOTEXT_PARSER_AUTO;
        EXPECT_EQ(doctotext_parser_type_by_file_extension("sample.dib", &ext_type), 1);
        EXPECT_EQ(ext_type, DOCTOTEXT_PARSER_IMAGE);
        doctotext_parser_type buf_type = DOCTOTEXT_PARSER_AUTO;
        EXPECT_EQ(doctotext_parser_type_by_file_content_from_buffer(
                      reinterpret_cast<const char*>(dib_bytes.data()), dib_bytes.size(), &buf_type),
                  1);
        EXPECT_EQ(buf_type, DOCTOTEXT_PARSER_IMAGE);
        const OcrResult dib_res = engine->Recognize({dib_bytes.data(), dib_bytes.size(), "sample_new.dib", false});
        EXPECT_TRUE(dib_res.success);
        EXPECT_TRUE(dib_res.full_text.find("BMP Sample") != std::string::npos);
    }

    // 1a2. Synthetic FITS (BITPIX=8, NAXIS=3, flipped bottom-up) & Alias PIX (24bpp RLE)
    {
        doctotext_parser_type fit_ext = DOCTOTEXT_PARSER_AUTO;
        EXPECT_EQ(doctotext_parser_type_by_file_extension("image.fit", &fit_ext), 1);
        EXPECT_EQ(fit_ext, DOCTOTEXT_PARSER_IMAGE);
        doctotext_parser_type fits_ext = DOCTOTEXT_PARSER_AUTO;
        EXPECT_EQ(doctotext_parser_type_by_file_extension("image.fits", &fits_ext), 1);
        EXPECT_EQ(fits_ext, DOCTOTEXT_PARSER_IMAGE);
        doctotext_parser_type pix_ext = DOCTOTEXT_PARSER_AUTO;
        EXPECT_EQ(doctotext_parser_type_by_file_extension("image.pix", &pix_ext), 1);
        EXPECT_EQ(pix_ext, DOCTOTEXT_PARSER_IMAGE);

        cv::Mat canvas(160, 480, CV_8UC3, cv::Scalar(255, 255, 255));
        cv::putText(canvas, "FITS PIX TEST 2026", cv::Point(30, 100), cv::FONT_HERSHEY_SIMPLEX, 1.1,
                    cv::Scalar(0, 0, 0), 2, cv::LINE_AA);

        // Encode bottom-up planar RGB FITS
        cv::Mat flipped;
        cv::flip(canvas, flipped, 0);
        const size_t plane_sz = static_cast<size_t>(flipped.rows) * static_cast<size_t>(flipped.cols);
        std::vector<uint8_t> fits_bytes(2880 + plane_sz * 3, ' ');
        auto set_card = [&](size_t idx, const std::string& text) {
            std::memcpy(fits_bytes.data() + idx * 80, text.data(), std::min<size_t>(80, text.size()));
        };
        set_card(0, "SIMPLE  =                    T");
        set_card(1, "BITPIX  =                    8");
        set_card(2, "NAXIS   =                    3");
        set_card(3, "NAXIS1  =                  480");
        set_card(4, "NAXIS2  =                  160");
        set_card(5, "NAXIS3  =                    3");
        set_card(6, "END");
        std::vector<cv::Mat> ch;
        cv::split(flipped, ch); // B, G, R
        std::memcpy(fits_bytes.data() + 2880 + 0 * plane_sz, ch[2].data, plane_sz);
        std::memcpy(fits_bytes.data() + 2880 + 1 * plane_sz, ch[1].data, plane_sz);
        std::memcpy(fits_bytes.data() + 2880 + 2 * plane_sz, ch[0].data, plane_sz);

        doctotext_parser_type fit_buf_type = DOCTOTEXT_PARSER_AUTO;
        EXPECT_EQ(doctotext_parser_type_by_file_content_from_buffer(
                      reinterpret_cast<const char*>(fits_bytes.data()), fits_bytes.size(), &fit_buf_type),
                  1);
        EXPECT_EQ(fit_buf_type, DOCTOTEXT_PARSER_IMAGE);

        const OcrResult fits_res = engine->Recognize({fits_bytes.data(), fits_bytes.size(), "sample.fit", false});
        EXPECT_TRUE(fits_res.success);
        EXPECT_TRUE(fits_res.full_text.find("FITS") != std::string::npos);

        // Encode Alias PIX (24bpp RLE, BGR)
        std::vector<uint8_t> pix_bytes;
        auto push_u16_be = [&](uint16_t v) {
            pix_bytes.push_back(static_cast<uint8_t>((v >> 8U) & 0xFFU));
            pix_bytes.push_back(static_cast<uint8_t>(v & 0xFFU));
        };
        push_u16_be(static_cast<uint16_t>(canvas.cols));
        push_u16_be(static_cast<uint16_t>(canvas.rows));
        push_u16_be(0);
        push_u16_be(0);
        push_u16_be(24);
        const cv::Vec3b* px = canvas.ptr<cv::Vec3b>(0);
        const size_t total = static_cast<size_t>(canvas.rows) * static_cast<size_t>(canvas.cols);
        size_t i = 0;
        while (i < total) {
            uint8_t run = 1;
            while (run < 255 && i + run < total && px[i + run] == px[i]) {
                ++run;
            }
            pix_bytes.push_back(run);
            pix_bytes.push_back(px[i][0]);
            pix_bytes.push_back(px[i][1]);
            pix_bytes.push_back(px[i][2]);
            i += run;
        }
        const OcrResult pix_res = engine->Recognize({pix_bytes.data(), pix_bytes.size(), "sample.pix", false});
        EXPECT_TRUE(pix_res.success);
        EXPECT_TRUE(pix_res.full_text.find("PIX") != std::string::npos);
    }

    // 1b. Multi-page TIFF (cv::imdecodemulti + AppendRecognizedResult)
    {
        const auto mtiff_bytes = ReadFileBytes(TestAsset("tests_img/multipage.tif"));
        EXPECT_TRUE(!mtiff_bytes.empty());
        const OcrResult mtiff_res = engine->Recognize({mtiff_bytes.data(), mtiff_bytes.size(), "multipage.tif", false});
        EXPECT_TRUE(mtiff_res.success);
        EXPECT_TRUE(mtiff_res.full_text.find("Page 1") != std::string::npos);
#if CV_VERSION_MAJOR > 4 || (CV_VERSION_MAJOR == 4 && CV_VERSION_MINOR >= 9)
        const size_t p1 = mtiff_res.full_text.find("Page 1");
        const size_t p2 = mtiff_res.full_text.find("Page 2");
        EXPECT_TRUE(p2 != std::string::npos);
        EXPECT_TRUE(p1 != std::string::npos && p1 < p2);
#endif
    }

    // 2. Solid white image encoded as PNG should be filtered out in embedded mode
    cv::Mat white(120, 120, CV_8UC3, cv::Scalar(255, 255, 255));
    std::vector<uint8_t> white_png;
    cv::imencode(".png", white, white_png);
    OcrImageInput white_input{white_png.data(), white_png.size(), "word/media/blank.png", true};
    const OcrResult white_res = engine->Recognize(white_input);
    EXPECT_TRUE(white_res.success);
    EXPECT_TRUE(white_res.filtered);
    EXPECT_TRUE(white_res.full_text.empty());

    // 3. C API end-to-end: scanned PDF with OCR vs without OCR
    struct Ctx {
        IOcrEngine* eng;
    } ctx{engine.get()};

    auto cb = [](const char* name, const char* buf, size_t size, void* ud) -> const char* {
        auto* c = static_cast<Ctx*>(ud);
        static thread_local std::string tls;
        OcrImageInput in{reinterpret_cast<const uint8_t*>(buf), size, name ? name : "", true};
        const OcrResult r = c->eng->Recognize(in);
        tls = r.success ? r.full_text : "";
        return tls.empty() ? nullptr : tls.c_str();
    };

    {
        auto* params = doctotext_create_extractor_params();
        doctotext_extractor_params_set_image_parser_callback(params, cb, &ctx);
        doctotext_extractor_params_set_parse_document_images(params, 1);
        doctotext_extractor_params_set_parse_embedded_files(params, 1);

        DocToTextException* exc = nullptr;
        auto* data = doctotext_process_file(TestAsset("tests_img/scanned_image.pdf").c_str(), params, &exc);
        EXPECT_TRUE(data != nullptr);
        if (data) {
            const char* txt = doctotext_extracted_data_get_text(data);
            EXPECT_TRUE(txt != nullptr && ImageFilter::CountEffectiveChars(txt) > 0);
            doctotext_free_extracted_data(data);
        }
        if (exc) doctotext_free_exception(exc);
        doctotext_free_extractor_params(params);
    }

    // 3b. PDF ISO 32000-1 image edge cases (chained filters, short names, Predictor 15, Indexed 4-bit, CMYK+SMask, Inline BI/ID/EI, Stamp /AP, JPX)
    {
        struct PdfOcrCase {
            const char* rel_path;
            const char* expected_1;
            const char* expected_2;
        };
        const PdfOcrCase cases[] = {
            {"tests/testPDF_edge_flate_dct.pdf", "FLATE DCT", nullptr},
            {"tests/testPDF_edge_a85_fl_dct_short.pdf", "A85 FL DCT", nullptr},
            {"tests/testPDF_edge_rle_gray.pdf", "RLE GRAY", nullptr},
            {"tests/testPDF_edge_predictor15_rgb.pdf", "PREDICTOR 15", nullptr},
            {"tests/testPDF_edge_indexed_4bit.pdf", "INDEXED 4BIT", nullptr},
            {"tests/testPDF_edge_cmyk_smask.pdf", "CMYK SMASK", nullptr},
            {"tests/testPDF_edge_inline_a85_dct.pdf", "INLINE BI ID", nullptr},
            {"tests/testPDF_edge_inline_raw_and_flate.pdf", "RAW EI COLLIDE", "FLATE INLINE"},
            {"tests/testPDF_edge_annot_and_header_scan.pdf", "HEADER SCAN KEEP", "STAMP AP SEAL"},
            {"tests/testPDF_edge_flate_jpx.pdf", "FLATE JPX", nullptr},
            {"tests/testPDF_edge_jpx_direct.pdf", "JPX J2K DIRECT", nullptr},
        };
        for (const auto& tc : cases) {
            auto* params = doctotext_create_extractor_params();
            doctotext_extractor_params_set_image_parser_callback(params, cb, &ctx);
            doctotext_extractor_params_set_parse_document_images(params, 1);
            doctotext_extractor_params_set_parse_embedded_files(params, 1);

            DocToTextException* exc = nullptr;
            auto* data = doctotext_process_file(TestAsset(tc.rel_path).c_str(), params, &exc);
            EXPECT_TRUE(data != nullptr);
            if (data) {
                const char* raw_txt = doctotext_extracted_data_get_text(data);
                const std::string txt = raw_txt ? raw_txt : "";
                if (txt.find(tc.expected_1) == std::string::npos) {
                    std::cerr << "[FAIL] " << tc.rel_path << " missing '" << tc.expected_1 << "' got: " << txt << "\n";
                }
                EXPECT_TRUE(txt.find(tc.expected_1) != std::string::npos);
                if (tc.expected_2) {
                    if (txt.find(tc.expected_2) == std::string::npos) {
                        std::cerr << "[FAIL] " << tc.rel_path << " missing '" << tc.expected_2 << "' got: " << txt << "\n";
                    }
                    EXPECT_TRUE(txt.find(tc.expected_2) != std::string::npos);
                }
                doctotext_free_extracted_data(data);
            }
            if (exc) doctotext_free_exception(exc);
            doctotext_free_extractor_params(params);
        }

        // Verify standalone .jp2/.j2k/.jpx/.jpc extension & magic detection + JP2/J2K dimension probing
        for (const char* jext : {"image.jp2", "image.j2k", "image.jpx", "image.jpc"}) {
            doctotext_parser_type jt = DOCTOTEXT_PARSER_AUTO;
            EXPECT_EQ(doctotext_parser_type_by_file_extension(jext, &jt), 1);
            EXPECT_EQ(jt, DOCTOTEXT_PARSER_IMAGE);
        }
        const uint8_t j2k_hdr[24] = {
            0xFF, 0x4F, 0xFF, 0x51, 0x00, 0x2F, 0x00, 0x00,
            0x00, 0x00, 0x02, 0x08, // Xsiz = 520
            0x00, 0x00, 0x00, 0xA0, // Ysiz = 160
            0x00, 0x00, 0x00, 0x00, // XOsiz = 0
            0x00, 0x00, 0x00, 0x00  // YOsiz = 0
        };
        const auto j2k_dim = ImageFilter::ProbeBufferDimensions(j2k_hdr, sizeof(j2k_hdr));
        EXPECT_TRUE(j2k_dim.valid);
        EXPECT_EQ(j2k_dim.width, 520);
        EXPECT_EQ(j2k_dim.height, 160);
        doctotext_parser_type j2k_buf_t = DOCTOTEXT_PARSER_AUTO;
        EXPECT_EQ(doctotext_parser_type_by_file_content_from_buffer(
                      reinterpret_cast<const char*>(j2k_hdr), sizeof(j2k_hdr), &j2k_buf_t),
                  1);
        EXPECT_EQ(j2k_buf_t, DOCTOTEXT_PARSER_IMAGE);

        // Verify chained [/FlateDecode /JPXDecode] delivers raw .jp2 payload via C API callback
        struct JpxCtx {
            int hits = 0;
            std::string name;
            std::vector<uint8_t> bytes;
        } jpx_ctx;
        auto jpx_cb = [](const char* name, const char* buf, size_t size, void* ud) -> const char* {
            auto* jc = static_cast<JpxCtx*>(ud);
            ++jc->hits;
            jc->name = name ? name : "";
            if (buf && size > 0) {
                jc->bytes.assign(reinterpret_cast<const uint8_t*>(buf), reinterpret_cast<const uint8_t*>(buf) + size);
            }
            return "[JP2_OK]";
        };
        auto* params = doctotext_create_extractor_params();
        doctotext_extractor_params_set_image_parser_callback(params, jpx_cb, &jpx_ctx);
        doctotext_extractor_params_set_parse_document_images(params, 1);
        auto* data = doctotext_process_file(TestAsset("tests/testPDF_edge_flate_jpx.pdf").c_str(), params, nullptr);
        EXPECT_TRUE(data != nullptr);
        EXPECT_EQ(jpx_ctx.hits, 1);
        EXPECT_TRUE(jpx_ctx.name.size() >= 4 && jpx_ctx.name.substr(jpx_ctx.name.size() - 4) == ".jp2");
        const uint8_t jp2_sig[12] = {0x00, 0x00, 0x00, 0x0C, 0x6A, 0x50, 0x20, 0x20, 0x0D, 0x0A, 0x87, 0x0A};
        EXPECT_TRUE(jpx_ctx.bytes.size() >= sizeof(jp2_sig) &&
                    std::memcmp(jpx_ctx.bytes.data(), jp2_sig, sizeof(jp2_sig)) == 0);
        const auto jp2_dim = ImageFilter::ProbeBufferDimensions(jpx_ctx.bytes.data(), jpx_ctx.bytes.size());
        EXPECT_TRUE(jp2_dim.valid);
        EXPECT_EQ(jp2_dim.width, 520);
        EXPECT_EQ(jp2_dim.height, 160);
        doctotext_parser_type jp2_buf_t = DOCTOTEXT_PARSER_AUTO;
        EXPECT_EQ(doctotext_parser_type_by_file_content_from_buffer(
                      reinterpret_cast<const char*>(jpx_ctx.bytes.data()), jpx_ctx.bytes.size(), &jp2_buf_t),
                  1);
        EXPECT_EQ(jp2_buf_t, DOCTOTEXT_PARSER_IMAGE);
        if (data) {
            const char* txt = doctotext_extracted_data_get_text(data);
            EXPECT_TRUE(txt != nullptr && std::string(txt).find("[JP2_OK]") != std::string::npos);
            doctotext_free_extracted_data(data);
        }
        doctotext_free_extractor_params(params);

        // Verify genuine dual-layer OCR PDF skips background image OCR while keeping body text
        {
            auto* dparams = doctotext_create_extractor_params();
            doctotext_extractor_params_set_image_parser_callback(dparams, cb, &ctx);
            doctotext_extractor_params_set_parse_document_images(dparams, 1);
            auto* ddata = doctotext_process_file(TestAsset("tests/testPDF_edge_dual_layer_skip.pdf").c_str(), dparams, nullptr);
            EXPECT_TRUE(ddata != nullptr);
            if (ddata) {
                const char* raw_txt = doctotext_extracted_data_get_text(ddata);
                const std::string dtxt = raw_txt ? raw_txt : "";
                EXPECT_TRUE(dtxt.find("DUALLAYERBODYLINE0ABCDEFGH") != std::string::npos);
                EXPECT_TRUE(dtxt.find("HEADER SCAN KEEP") == std::string::npos);
                doctotext_free_extracted_data(ddata);
            }
            doctotext_free_extractor_params(dparams);
        }
    }

    // 3c. Scanned XPS (.xps/.oxps) end-to-end ImageBrush OCR via C API
    {
        doctotext_parser_type xps_ext = DOCTOTEXT_PARSER_AUTO;
        EXPECT_EQ(doctotext_parser_type_by_file_extension("scan.xps", &xps_ext), 1);
        EXPECT_EQ(xps_ext, DOCTOTEXT_PARSER_XPS);
        EXPECT_EQ(doctotext_parser_type_by_file_extension("scan.oxps", &xps_ext), 1);
        EXPECT_EQ(xps_ext, DOCTOTEXT_PARSER_XPS);

        cv::Mat canvas(160, 560, CV_8UC3, cv::Scalar(255, 255, 255));
        cv::putText(canvas, "XPS SCAN OCR 2026", cv::Point(24, 98),
                    cv::FONT_HERSHEY_SIMPLEX, 1.35, cv::Scalar(0, 0, 0), 3, cv::LINE_AA);
        std::vector<uint8_t> png_bytes;
        EXPECT_TRUE(cv::imencode(".png", canvas, png_bytes));

        auto build_stored_zip = [](const std::vector<std::pair<std::string, std::string>>& entries) {
            auto put16 = [](std::string& s, uint16_t v) {
                s.push_back(static_cast<char>(v & 0xFF));
                s.push_back(static_cast<char>((v >> 8) & 0xFF));
            };
            auto put32 = [](std::string& s, uint32_t v) {
                s.push_back(static_cast<char>(v & 0xFF));
                s.push_back(static_cast<char>((v >> 8) & 0xFF));
                s.push_back(static_cast<char>((v >> 16) & 0xFF));
                s.push_back(static_cast<char>((v >> 24) & 0xFF));
            };
            auto crc32_simple = [](const unsigned char* data, size_t len) -> uint32_t {
                uint32_t crc = 0xFFFFFFFFu;
                for (size_t i = 0; i < len; ++i) {
                    crc ^= data[i];
                    for (int b = 0; b < 8; ++b) {
                        crc = (crc & 1u) ? ((crc >> 1) ^ 0xEDB88320u) : (crc >> 1);
                    }
                }
                return crc ^ 0xFFFFFFFFu;
            };
            std::string out, cd;
            for (const auto& kv : entries) {
                const uint32_t off = static_cast<uint32_t>(out.size());
                const uint32_t sz = static_cast<uint32_t>(kv.second.size());
                const uint32_t crc = crc32_simple(reinterpret_cast<const unsigned char*>(kv.second.data()), kv.second.size());
                put32(out, 0x04034B50u); put16(out, 20); put16(out, 0); put16(out, 0);
                put16(out, 0); put16(out, 0); put32(out, crc); put32(out, sz); put32(out, sz);
                put16(out, static_cast<uint16_t>(kv.first.size())); put16(out, 0);
                out += kv.first; out += kv.second;

                put32(cd, 0x02014B50u); put16(cd, 20); put16(cd, 20); put16(cd, 0); put16(cd, 0);
                put16(cd, 0); put16(cd, 0); put32(cd, crc); put32(cd, sz); put32(cd, sz);
                put16(cd, static_cast<uint16_t>(kv.first.size())); put16(cd, 0); put16(cd, 0);
                put16(cd, 0); put16(cd, 0); put32(cd, 0); put32(cd, off);
                cd += kv.first;
            }
            const uint32_t cd_off = static_cast<uint32_t>(out.size());
            out += cd;
            put32(out, 0x06054B50u); put16(out, 0); put16(out, 0);
            put16(out, static_cast<uint16_t>(entries.size()));
            put16(out, static_cast<uint16_t>(entries.size()));
            put32(out, static_cast<uint32_t>(cd.size())); put32(out, cd_off); put16(out, 0);
            return out;
        };

        std::vector<std::pair<std::string, std::string>> xps_entries;
        xps_entries.emplace_back("[Content_Types].xml",
            "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
            "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">"
            "<Default Extension=\"fdseq\" ContentType=\"application/vnd.ms-package.xps-fixeddocumentsequence+xml\"/>"
            "<Default Extension=\"fdoc\" ContentType=\"application/vnd.ms-package.xps-fixeddocument+xml\"/>"
            "<Default Extension=\"fpage\" ContentType=\"application/vnd.ms-package.xps-fixedpage+xml\"/>"
            "<Default Extension=\"png\" ContentType=\"image/png\"/></Types>");
        xps_entries.emplace_back("FixedDocSeq.fdseq",
            "<FixedDocumentSequence xmlns=\"http://schemas.microsoft.com/xps/2005/06\">"
            "<DocumentReference Source=\"/Documents/1/FixedDoc.fdoc\"/></FixedDocumentSequence>");
        xps_entries.emplace_back("Documents/1/FixedDoc.fdoc",
            "<FixedDocument xmlns=\"http://schemas.microsoft.com/xps/2005/06\">"
            "<PageContent Source=\"Pages/1.fpage\"/></FixedDocument>");
        xps_entries.emplace_back("Documents/1/Pages/1.fpage",
            "<FixedPage xmlns=\"http://schemas.microsoft.com/xps/2005/06\" Width=\"560\" Height=\"160\">"
            "<Path Data=\"M 0,0 L 560,0 L 560,160 L 0,160 Z\"><Path.Fill>"
            "<ImageBrush ImageSource=\"/Resources/scan.png\"/></Path.Fill></Path></FixedPage>");
        xps_entries.emplace_back("Resources/scan.png",
            std::string(reinterpret_cast<const char*>(png_bytes.data()), png_bytes.size()));
        const std::string xps_zip = build_stored_zip(xps_entries);

        auto* xparams = doctotext_create_extractor_params();
        doctotext_extractor_params_set_image_parser_callback(xparams, cb, &ctx);
        doctotext_extractor_params_set_parse_document_images(xparams, 1);
        auto* xdata = doctotext_process_file_from_buffer(xps_zip.data(), xps_zip.size(), xparams, nullptr);
        EXPECT_TRUE(xdata != nullptr);
        if (xdata) {
            const char* raw_txt = doctotext_extracted_data_get_text(xdata);
            const std::string xtxt = raw_txt ? raw_txt : "";
            EXPECT_TRUE(xtxt.find("XPS SCAN OCR") != std::string::npos);
            doctotext_free_extracted_data(xdata);
        }
        doctotext_free_extractor_params(xparams);
    }

    // 3d. Scanned CEBX (.cebx @XDA) end-to-end page Image OCR via C API
    {
        doctotext_parser_type cebx_ext = DOCTOTEXT_PARSER_AUTO;
        EXPECT_EQ(doctotext_parser_type_by_file_extension("sample.cebx", &cebx_ext), 1);
        EXPECT_EQ(cebx_ext, DOCTOTEXT_PARSER_CEBX);

        cv::Mat canvas(160, 560, CV_8UC3, cv::Scalar(255, 255, 255));
        cv::putText(canvas, "CEBX SCAN OCR 2026", cv::Point(24, 98),
                    cv::FONT_HERSHEY_SIMPLEX, 1.25, cv::Scalar(0, 0, 0), 3, cv::LINE_AA);
        std::vector<uint8_t> png_bytes;
        EXPECT_TRUE(cv::imencode(".png", canvas, png_bytes));

        auto put32 = [](std::string& s, uint32_t v) {
            s.push_back(static_cast<char>(v & 0xFF));
            s.push_back(static_cast<char>((v >> 8) & 0xFF));
            s.push_back(static_cast<char>((v >> 16) & 0xFF));
            s.push_back(static_cast<char>((v >> 24) & 0xFF));
        };
        std::vector<std::pair<std::string, std::string>> cebx_entries;
        cebx_entries.emplace_back("/__main.xml",
            "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
            "<__main Version=\"1.2\" PhysicalModel=\"XDA\"><DocBody>"
            "<DocRoot>/Doc_1/Document.xml</DocRoot></DocBody></__main>");
        cebx_entries.emplace_back("/Doc_1/Document.xml",
            "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
            "<Document><Pages><PageSet Count=\"1\"><Page ID=\"2\" BaseLoc=\"Page_1/Content.xml\"/></PageSet></Pages></Document>");
        cebx_entries.emplace_back("/Doc_1/Page_1/Content.xml",
            "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
            "<Page><PageRes>PageRes_1.xml</PageRes><Content><Layer>"
            "<PageBlock ID=\"5\"><PageObject ID=\"4\" BaseRef=\"7\"/></PageBlock>"
            "</Layer></Content></Page>");
        cebx_entries.emplace_back("/Doc_1/Page_1/PageRes_1.xml",
            "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
            "<Res BaseLoc=\"Res\"><Texts><Text ID=\"7\"><TextCode x=\"10\" y=\"20\">CEBX TEXT</TextCode></Text></Texts>"
            "<Images><Image ID=\"10\"><Data><ImageFile>scan.png</ImageFile></Data></Image></Images></Res>");
        cebx_entries.emplace_back("/Doc_1/Page_1/Res/scan.png",
            std::string(reinterpret_cast<const char*>(png_bytes.data()), png_bytes.size()));

        std::string nt_raw;
        put32(nt_raw, static_cast<uint32_t>(cebx_entries.size()));
        for (size_t i = 0; i < cebx_entries.size(); ++i) {
            put32(nt_raw, static_cast<uint32_t>(i + 1u));
            nt_raw.append(12, '\0');
            nt_raw += cebx_entries[i].first;
            nt_raw.push_back('\0');
        }
        std::string bs_data = "C.BS";
        std::string il_raw;
        for (size_t i = 0; i < cebx_entries.size(); ++i) {
            il_raw.push_back(0x01); // New
            put32(il_raw, static_cast<uint32_t>(bs_data.size()));
            put32(il_raw, static_cast<uint32_t>(i + 1u));
            il_raw.append(12, '\0');
            bs_data.push_back(0);
            put32(bs_data, static_cast<uint32_t>(cebx_entries[i].second.size()));
            bs_data.push_back(static_cast<char>(0xFF)); // Uncompressed
            bs_data += cebx_entries[i].second;
        }
        il_raw.push_back(0x0F);
        put32(il_raw, 0u);
        il_raw.append(16, '\0');

        std::string cebx_xda;
        cebx_xda += "@XDA";
        cebx_xda.append(10, '\0');
        cebx_xda.push_back(1);
        cebx_xda.push_back(0);
        put32(cebx_xda, 1u);
        cebx_xda.push_back(0);
        cebx_xda.push_back(4);
        put32(cebx_xda, 26u);
        const uint32_t elen = static_cast<uint32_t>(37u + nt_raw.size() + il_raw.size());
        cebx_xda += "C.En";
        put32(cebx_xda, elen);
        put32(cebx_xda, 26u + elen);
        put32(cebx_xda, 0u);
        cebx_xda.push_back(0x00); // Uncompressed NT + IL
        cebx_xda.append(16, '\0');
        put32(cebx_xda, static_cast<uint32_t>(nt_raw.size()));
        cebx_xda += nt_raw;
        cebx_xda += il_raw;
        cebx_xda += bs_data;

        auto* cparams = doctotext_create_extractor_params();
        doctotext_extractor_params_set_image_parser_callback(cparams, cb, &ctx);
        doctotext_extractor_params_set_parse_document_images(cparams, 1);
        auto* cdata = doctotext_process_file_from_buffer(cebx_xda.data(), cebx_xda.size(), cparams, nullptr);
        EXPECT_TRUE(cdata != nullptr);
        if (cdata) {
            const char* raw_txt = doctotext_extracted_data_get_text(cdata);
            const std::string ctxt = raw_txt ? raw_txt : "";
            EXPECT_TRUE(ctxt.find("CEBX TEXT") != std::string::npos);
            EXPECT_TRUE(ctxt.find("CEBX SCAN OCR") != std::string::npos);
            doctotext_free_extracted_data(cdata);
        }
        doctotext_free_extractor_params(cparams);
    }

    // 4. Embedded DOCX: with doc images enabled vs disabled
    std::string docx_with_img;
    std::string docx_no_img;
    for (int parse_img : {1, 0}) {
        auto* params = doctotext_create_extractor_params();
        doctotext_extractor_params_set_image_parser_callback(params, cb, &ctx);
        doctotext_extractor_params_set_parse_document_images(params, parse_img);
        auto* data = doctotext_process_file(TestAsset("tests_img/embedded_image.docx").c_str(), params, nullptr);
        EXPECT_TRUE(data != nullptr);
        if (data) {
            const char* txt = doctotext_extracted_data_get_text(data);
            if (parse_img) docx_with_img = txt ? txt : "";
            else docx_no_img = txt ? txt : "";
            doctotext_free_extracted_data(data);
        }
        doctotext_free_extractor_params(params);
    }
    EXPECT_TRUE(docx_with_img.size() > docx_no_img.size());

    // 5. Synthetic 3-frame animated GIF: keyframe extraction + cross-frame dedup
    auto encode_lzw_frame_pixels = [](const cv::Mat& gray) -> std::vector<uint8_t> {
        std::vector<uint8_t> bits_bytes;
        uint32_t acc = 0;
        int acc_bits = 0;
        auto push_code = [&](uint32_t code) {
            acc |= (code << acc_bits);
            acc_bits += 3;
            while (acc_bits >= 8) {
                bits_bytes.push_back(static_cast<uint8_t>(acc & 0xFF));
                acc >>= 8;
                acc_bits -= 8;
            }
        };
        const size_t total = static_cast<size_t>(gray.rows) * static_cast<size_t>(gray.cols);
        push_code(4); // Clear
        size_t pair_cnt = 0;
        for (size_t idx = 0; idx < total; ++idx) {
            const uint8_t px = gray.data[idx] < 128 ? 1 : 0;
            push_code(px);
            ++pair_cnt;
            if (pair_cnt == 2 && idx + 1 < total) {
                push_code(4); // Keep code width fixed at 3 bits
                pair_cnt = 0;
            }
        }
        push_code(5); // EOI
        if (acc_bits > 0) {
            bits_bytes.push_back(static_cast<uint8_t>(acc & 0xFF));
        }
        return bits_bytes;
    };

    auto make_animated_gif = [&](const std::vector<cv::Mat>& grays) -> std::vector<uint8_t> {
        std::vector<uint8_t> out;
        if (grays.empty()) return out;
        const uint16_t w = static_cast<uint16_t>(grays[0].cols);
        const uint16_t h = static_cast<uint16_t>(grays[0].rows);
        auto push_u16 = [&](uint16_t v) {
            out.push_back(static_cast<uint8_t>(v & 0xFF));
            out.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
        };
        // Header GIF89a + LSD (GCT flag=1, color res=1, size=1 -> 4 entries)
        const char* hdr = "GIF89a";
        out.insert(out.end(), hdr, hdr + 6);
        push_u16(w);
        push_u16(h);
        out.push_back(0x91);
        out.push_back(0x00);
        out.push_back(0x00);
        // 4-color GCT: 0=white, 1=black, 2=white, 3=white
        const uint8_t gct[12] = {255, 255, 255, 0, 0, 0, 255, 255, 255, 255, 255, 255};
        out.insert(out.end(), gct, gct + 12);
        // Netscape loop extension
        const uint8_t netscape[] = {0x21, 0xFF, 0x0B, 'N', 'E', 'T', 'S', 'C', 'A', 'P', 'E', '2', '.', '0',
                                    0x03, 0x01, 0x00, 0x00, 0x00};
        out.insert(out.end(), netscape, netscape + sizeof(netscape));

        for (const auto& g : grays) {
            const uint8_t gce[] = {0x21, 0xF9, 0x04, 0x04, 0x14, 0x00, 0x00, 0x00};
            out.insert(out.end(), gce, gce + sizeof(gce));
            out.push_back(0x2C);
            push_u16(0);
            push_u16(0);
            push_u16(w);
            push_u16(h);
            out.push_back(0x00);
            out.push_back(0x02); // LZW min code size = 2
            const auto lzw = encode_lzw_frame_pixels(g);
            for (size_t off = 0; off < lzw.size(); off += 255) {
                const uint8_t chunk = static_cast<uint8_t>(std::min<size_t>(255, lzw.size() - off));
                out.push_back(chunk);
                out.insert(out.end(), lzw.begin() + static_cast<ptrdiff_t>(off),
                           lzw.begin() + static_cast<ptrdiff_t>(off + chunk));
            }
            out.push_back(0x00);
        }
        out.push_back(0x3B);
        return out;
    };

    {
        cv::Mat f0(180, 420, CV_8UC1, cv::Scalar(255));
        cv::putText(f0, "HELLO 2025", cv::Point(30, 65), cv::FONT_HERSHEY_SIMPLEX, 1.3, cv::Scalar(0), 3, cv::LINE_AA);
        cv::Mat f1 = f0.clone(); // duplicate frame should be skipped/deduped
        cv::Mat f2 = f0.clone();
        cv::putText(f2, "FRAME TWO", cv::Point(30, 140), cv::FONT_HERSHEY_SIMPLEX, 1.3, cv::Scalar(0), 3, cv::LINE_AA);

        const auto gif_bytes = make_animated_gif({f0, f1, f2});
        OcrImageInput gif_in{gif_bytes.data(), gif_bytes.size(), "animated_test.gif", false};
        const OcrResult gif_res = engine->Recognize(gif_in);
        EXPECT_TRUE(gif_res.success);
        const size_t first_hello = gif_res.full_text.find("HELLO 2025");
        EXPECT_TRUE(first_hello != std::string::npos);
        if (first_hello != std::string::npos) {
            EXPECT_TRUE(gif_res.full_text.find("HELLO 2025", first_hello + 1) == std::string::npos);
        }
        EXPECT_TRUE(gif_res.full_text.find("FRAME TWO") != std::string::npos);
    }

    // 6. Two-column reading order (XY-Cut) + multi-row table tab separation
    {
        cv::Mat two_col(360, 820, CV_8UC3, cv::Scalar(255, 255, 255));
        cv::putText(two_col, "MAIN DOCUMENT HEADER", cv::Point(180, 48), cv::FONT_HERSHEY_SIMPLEX, 1.0, cv::Scalar(0, 0, 0), 2, cv::LINE_AA);
        cv::putText(two_col, "Left column alpha", cv::Point(30, 120), cv::FONT_HERSHEY_SIMPLEX, 0.8, cv::Scalar(0, 0, 0), 2, cv::LINE_AA);
        cv::putText(two_col, "Left column beta", cv::Point(30, 180), cv::FONT_HERSHEY_SIMPLEX, 0.8, cv::Scalar(0, 0, 0), 2, cv::LINE_AA);
        cv::putText(two_col, "Left column gamma", cv::Point(30, 240), cv::FONT_HERSHEY_SIMPLEX, 0.8, cv::Scalar(0, 0, 0), 2, cv::LINE_AA);
        cv::putText(two_col, "Right column first", cv::Point(470, 120), cv::FONT_HERSHEY_SIMPLEX, 0.8, cv::Scalar(0, 0, 0), 2, cv::LINE_AA);
        cv::putText(two_col, "Right column second", cv::Point(470, 180), cv::FONT_HERSHEY_SIMPLEX, 0.8, cv::Scalar(0, 0, 0), 2, cv::LINE_AA);
        cv::putText(two_col, "Right column third", cv::Point(470, 240), cv::FONT_HERSHEY_SIMPLEX, 0.8, cv::Scalar(0, 0, 0), 2, cv::LINE_AA);

        std::vector<uint8_t> two_col_png;
        cv::imencode(".png", two_col, two_col_png);
        OcrImageInput col_in{two_col_png.data(), two_col_png.size(), "two_col.png", false};
        const OcrResult col_res = engine->Recognize(col_in);
        EXPECT_TRUE(col_res.success);
        const size_t p_hdr = col_res.full_text.find("MAIN DOCUMENT");
        const size_t p_l3 = col_res.full_text.find("Left column gamma");
        const size_t p_r1 = col_res.full_text.find("Right column first");
        EXPECT_TRUE(p_hdr != std::string::npos);
        EXPECT_TRUE(p_l3 != std::string::npos);
        EXPECT_TRUE(p_r1 != std::string::npos);
        EXPECT_TRUE(p_hdr < p_l3 && p_l3 < p_r1);

        cv::Mat tbl(260, 760, CV_8UC3, cv::Scalar(255, 255, 255));
        cv::putText(tbl, "Name", cv::Point(30, 60), cv::FONT_HERSHEY_SIMPLEX, 0.8, cv::Scalar(0, 0, 0), 2, cv::LINE_AA);
        cv::putText(tbl, "Role", cv::Point(250, 60), cv::FONT_HERSHEY_SIMPLEX, 0.8, cv::Scalar(0, 0, 0), 2, cv::LINE_AA);
        cv::putText(tbl, "City", cv::Point(470, 60), cv::FONT_HERSHEY_SIMPLEX, 0.8, cv::Scalar(0, 0, 0), 2, cv::LINE_AA);
        cv::putText(tbl, "Zone", cv::Point(640, 60), cv::FONT_HERSHEY_SIMPLEX, 0.8, cv::Scalar(0, 0, 0), 2, cv::LINE_AA);
        cv::putText(tbl, "Alice", cv::Point(30, 130), cv::FONT_HERSHEY_SIMPLEX, 0.8, cv::Scalar(0, 0, 0), 2, cv::LINE_AA);
        cv::putText(tbl, "Lead", cv::Point(250, 130), cv::FONT_HERSHEY_SIMPLEX, 0.8, cv::Scalar(0, 0, 0), 2, cv::LINE_AA);
        cv::putText(tbl, "Paris", cv::Point(470, 130), cv::FONT_HERSHEY_SIMPLEX, 0.8, cv::Scalar(0, 0, 0), 2, cv::LINE_AA);
        cv::putText(tbl, "EU", cv::Point(640, 130), cv::FONT_HERSHEY_SIMPLEX, 0.8, cv::Scalar(0, 0, 0), 2, cv::LINE_AA);
        cv::putText(tbl, "Bob", cv::Point(30, 200), cv::FONT_HERSHEY_SIMPLEX, 0.8, cv::Scalar(0, 0, 0), 2, cv::LINE_AA);
        cv::putText(tbl, "Dev", cv::Point(250, 200), cv::FONT_HERSHEY_SIMPLEX, 0.8, cv::Scalar(0, 0, 0), 2, cv::LINE_AA);
        cv::putText(tbl, "Tokyo", cv::Point(470, 200), cv::FONT_HERSHEY_SIMPLEX, 0.8, cv::Scalar(0, 0, 0), 2, cv::LINE_AA);
        cv::putText(tbl, "AP", cv::Point(640, 200), cv::FONT_HERSHEY_SIMPLEX, 0.8, cv::Scalar(0, 0, 0), 2, cv::LINE_AA);

        std::vector<uint8_t> tbl_png;
        cv::imencode(".png", tbl, tbl_png);
        OcrImageInput tbl_in{tbl_png.data(), tbl_png.size(), "table.png", false};
        const OcrResult tbl_res = engine->Recognize(tbl_in);
        EXPECT_TRUE(tbl_res.success);
        EXPECT_TRUE(tbl_res.full_text.find('\t') != std::string::npos);
        const size_t p_alice = tbl_res.full_text.find("Alice");
        const size_t p_paris = tbl_res.full_text.find("Paris");
        const size_t p_bob = tbl_res.full_text.find("Bob");
        EXPECT_TRUE(p_alice != std::string::npos && p_paris != std::string::npos && p_bob != std::string::npos);
        EXPECT_TRUE(p_alice < p_paris && p_paris < p_bob);
    }

    // 7. Skewed document deskew (Scheme A default), wired-table cell grouping, and auto_rotate 360-deg mode
    {
        const auto rot_bytes = ReadFileBytes(TestAsset("tests_img/rotated_mixed.png"));
        EXPECT_TRUE(!rot_bytes.empty());
        const OcrResult rot_res = engine->Recognize({rot_bytes.data(), rot_bytes.size(), "rotated_mixed.png", false});
        EXPECT_TRUE(rot_res.success);
        const size_t p_top = rot_res.full_text.find("Its had resolving");
        const size_t p_bot = rot_res.full_text.find("Effect if in up");
        EXPECT_TRUE(p_top != std::string::npos);
        EXPECT_TRUE(p_bot != std::string::npos);
        EXPECT_TRUE(p_top < p_bot);

        const auto grid_bytes = ReadFileBytes(TestAsset("tests_img/table_multicolumn.png"));
        EXPECT_TRUE(!grid_bytes.empty());
        const OcrResult grid_res = engine->Recognize({grid_bytes.data(), grid_bytes.size(), "table_multicolumn.png", false});
        EXPECT_TRUE(grid_res.success);
        EXPECT_TRUE(grid_res.full_text.find("Disability Category\tParticipants\tBallots Completed") != std::string::npos);
        const size_t p_lv = grid_res.full_text.find("Low Vision\t5\t2\t3");
        EXPECT_TRUE(p_lv != std::string::npos);
        if (p_lv != std::string::npos) {
            const size_t nl = grid_res.full_text.find('\n', p_lv);
            const std::string lv_row = grid_res.full_text.substr(p_lv, nl == std::string::npos ? nl : (nl - p_lv));
            EXPECT_TRUE(lv_row.find("(97.7%, n=3)") != std::string::npos);
            EXPECT_TRUE(lv_row.find("(1934 sec, n=2)") != std::string::npos);
        }

        // 7b. Compact light-gray wired table, 2-deg tilted wired table, and borderless tabular indentation
        {
            // Compact light-gray (#CCCCCC) spreadsheet without outer edge borders (row_h = 21px)
            cv::Mat compact(210, 420, CV_8UC3, cv::Scalar(255, 255, 255));
            const int xs[] = {130, 270};
            for (int x : xs) cv::line(compact, cv::Point(x, 0), cv::Point(x, 209), cv::Scalar(204, 204, 204), 1);
            for (int r = 1; r < 10; ++r) {
                cv::line(compact, cv::Point(0, r * 21), cv::Point(419, r * 21), cv::Scalar(204, 204, 204), 1);
            }
            const std::vector<std::array<std::string, 3>> c_rows = {
                {"CODE", "VALUE", "UNIT"},
                {"ALT", "25.6", "U/L"},
                {"TBIL", "11.2", "umol"},
                {"DBIL", "3.3", "umol"},
                {"ALB", "35.1", "g/L"},
                {"GGT", "14.3", "U/L"},
                {"AST", "16.3", "U/L"},
                {"LDH", "167", "IU/L"},
                {"ADA", "12.6", "U/L"},
                {"TP", "58.9", "g/L"},
            };
            for (size_t r = 0; r < c_rows.size(); ++r) {
                const int y = static_cast<int>(r) * 21 + 15;
                cv::putText(compact, c_rows[r][0], cv::Point(16, y), cv::FONT_HERSHEY_SIMPLEX, 0.45, cv::Scalar(0, 0, 0), 1, cv::LINE_AA);
                cv::putText(compact, c_rows[r][1], cv::Point(150, y), cv::FONT_HERSHEY_SIMPLEX, 0.45, cv::Scalar(0, 0, 0), 1, cv::LINE_AA);
                cv::putText(compact, c_rows[r][2], cv::Point(290, y), cv::FONT_HERSHEY_SIMPLEX, 0.45, cv::Scalar(0, 0, 0), 1, cv::LINE_AA);
            }
            std::vector<uint8_t> compact_png;
            cv::imencode(".png", compact, compact_png);
            const OcrResult cres = engine->Recognize({compact_png.data(), compact_png.size(), "compact_tbl.png", false});
            EXPECT_TRUE(cres.success);
            EXPECT_TRUE(cres.full_text.find("ALT\t25.6\tU/L") != std::string::npos);
            EXPECT_TRUE(cres.full_text.find("LDH\t167\tIU/L") != std::string::npos);

            // Slightly tilted (2 deg) wired table below prose text
            cv::Mat tilted_base(460, 620, CV_8UC3, cv::Scalar(255, 255, 255));
            cv::putText(tilted_base, "Summary table report", cv::Point(80, 45), cv::FONT_HERSHEY_SIMPLEX, 0.85, cv::Scalar(0, 0, 0), 2, cv::LINE_AA);
            cv::rectangle(tilted_base, cv::Rect(80, 80, 460, 300), cv::Scalar(30, 30, 30), 2);
            cv::line(tilted_base, cv::Point(240, 80), cv::Point(240, 380), cv::Scalar(30, 30, 30), 2);
            cv::line(tilted_base, cv::Point(390, 80), cv::Point(390, 380), cv::Scalar(30, 30, 30), 2);
            for (int r = 1; r < 5; ++r) {
                cv::line(tilted_base, cv::Point(80, 80 + r * 60), cv::Point(540, 80 + r * 60), cv::Scalar(30, 30, 30), 2);
            }
            const std::vector<std::array<std::string, 3>> t_rows = {
                {"Group", "Count", "Ratio"},
                {"Alpha", "12", "25%"},
                {"Beta", "18", "35%"},
                {"Gamma", "10", "20%"},
                {"Total", "40", "100%"},
            };
            for (size_t r = 0; r < t_rows.size(); ++r) {
                const int y = 80 + static_cast<int>(r) * 60 + 38;
                cv::putText(tilted_base, t_rows[r][0], cv::Point(100, y), cv::FONT_HERSHEY_SIMPLEX, 0.75, cv::Scalar(0, 0, 0), 2, cv::LINE_AA);
                cv::putText(tilted_base, t_rows[r][1], cv::Point(270, y), cv::FONT_HERSHEY_SIMPLEX, 0.75, cv::Scalar(0, 0, 0), 2, cv::LINE_AA);
                cv::putText(tilted_base, t_rows[r][2], cv::Point(420, y), cv::FONT_HERSHEY_SIMPLEX, 0.75, cv::Scalar(0, 0, 0), 2, cv::LINE_AA);
            }
            const cv::Mat rot_m = cv::getRotationMatrix2D(cv::Point2f(310.0f, 230.0f), 1.8, 1.0);
            cv::Mat tilted_img;
            cv::warpAffine(tilted_base, tilted_img, rot_m, tilted_base.size(), cv::INTER_CUBIC, cv::BORDER_CONSTANT, cv::Scalar(255, 255, 255));
            std::vector<uint8_t> tilted_png;
            cv::imencode(".png", tilted_img, tilted_png);
            const OcrResult tres = engine->Recognize({tilted_png.data(), tilted_png.size(), "tilted_tbl.png", false});
            EXPECT_TRUE(tres.success);
            EXPECT_TRUE(tres.full_text.find("Alpha\t12\t25%") != std::string::npos);
            EXPECT_TRUE(tres.full_text.find("Total\t40\t100%") != std::string::npos);

            // Borderless table with compact multi-column layout and right-aligned wrapped remark
            cv::Mat borderless(340, 680, CV_8UC3, cv::Scalar(255, 255, 255));
            cv::putText(borderless, "ID", cv::Point(25, 45), cv::FONT_HERSHEY_SIMPLEX, 0.65, cv::Scalar(0, 0, 0), 2, cv::LINE_AA);
            cv::putText(borderless, "City", cv::Point(110, 45), cv::FONT_HERSHEY_SIMPLEX, 0.65, cv::Scalar(0, 0, 0), 2, cv::LINE_AA);
            cv::putText(borderless, "Age", cv::Point(225, 45), cv::FONT_HERSHEY_SIMPLEX, 0.65, cv::Scalar(0, 0, 0), 2, cv::LINE_AA);
            cv::putText(borderless, "Flag", cv::Point(295, 45), cv::FONT_HERSHEY_SIMPLEX, 0.65, cv::Scalar(0, 0, 0), 2, cv::LINE_AA);
            cv::putText(borderless, "Remarks", cv::Point(380, 45), cv::FONT_HERSHEY_SIMPLEX, 0.65, cv::Scalar(0, 0, 0), 2, cv::LINE_AA);
            cv::line(borderless, cv::Point(20, 56), cv::Point(650, 56), cv::Scalar(0, 0, 0), 2);
            const char* ids[] = {"C-01", "C-02", "C-03", "C-04", "C-05"};
            const char* cities[] = {"Boston", "Denver", "Austin", "Seattle", "Miami"};
            const char* ages[] = {"12", "18", "24", "31", "45"};
            const char* flags[] = {"Yes", "No", "Yes", "Yes", "No"};
            const char* notes[] = {"Primary case", "Followup one", "No fever", "Stable case", "Cleared"};
            for (int r = 0; r < 5; ++r) {
                const int y = 90 + r * 50;
                cv::putText(borderless, ids[r], cv::Point(25, y), cv::FONT_HERSHEY_SIMPLEX, 0.6, cv::Scalar(0, 0, 0), 2, cv::LINE_AA);
                cv::putText(borderless, cities[r], cv::Point(110, y), cv::FONT_HERSHEY_SIMPLEX, 0.6, cv::Scalar(0, 0, 0), 2, cv::LINE_AA);
                cv::putText(borderless, ages[r], cv::Point(225, y), cv::FONT_HERSHEY_SIMPLEX, 0.6, cv::Scalar(0, 0, 0), 2, cv::LINE_AA);
                cv::putText(borderless, flags[r], cv::Point(295, y), cv::FONT_HERSHEY_SIMPLEX, 0.6, cv::Scalar(0, 0, 0), 2, cv::LINE_AA);
                cv::putText(borderless, notes[r], cv::Point(380, y), cv::FONT_HERSHEY_SIMPLEX, 0.6, cv::Scalar(0, 0, 0), 2, cv::LINE_AA);
            }
            cv::putText(borderless, "Continued", cv::Point(380, 118), cv::FONT_HERSHEY_SIMPLEX, 0.6, cv::Scalar(0, 0, 0), 2, cv::LINE_AA);
            std::vector<uint8_t> borderless_png;
            cv::imencode(".png", borderless, borderless_png);
            const OcrResult bres = engine->Recognize({borderless_png.data(), borderless_png.size(), "borderless.png", false});
            EXPECT_TRUE(bres.success);
            EXPECT_TRUE(bres.full_text.find("\n    ") != std::string::npos);
            EXPECT_TRUE(bres.full_text.find("Continued") != std::string::npos);
        }

        // Enhanced 360-deg auto_rotate mode (enabled by default; also test explicit auto_rotate="0" opt-out)
        {
            const cv::Mat cdoc = cv::imread(TestAsset("tests_img/chinese_doc.jpeg"));
            EXPECT_TRUE(!cdoc.empty());
            for (int deg : {cv::ROTATE_180, cv::ROTATE_90_CLOCKWISE, cv::ROTATE_90_COUNTERCLOCKWISE}) {
                cv::Mat rimg;
                cv::rotate(cdoc, rimg, deg);
                std::vector<uint8_t> rbuf;
                cv::imencode(".png", rimg, rbuf);
                const OcrResult rres = engine->Recognize({rbuf.data(), rbuf.size(), "rot.png", false});
                EXPECT_TRUE(rres.success);
                EXPECT_TRUE(rres.full_text.find("新鲜甘草") != std::string::npos);
            }
            // Per-box low-confidence 180-deg retry for mixed-orientation boxes
            cv::Mat mixed_180(280, 520, CV_8UC3, cv::Scalar(255, 255, 255));
            cv::putText(mixed_180, "TOP HEADER", cv::Point(40, 55), cv::FONT_HERSHEY_SIMPLEX, 0.9,
                        cv::Scalar(0, 0, 0), 2, cv::LINE_AA);
            cv::Mat mid_box(64, 340, CV_8UC3, cv::Scalar(255, 255, 255));
            cv::putText(mid_box, "UPSIDE LINE", cv::Point(30, 44), cv::FONT_HERSHEY_SIMPLEX, 0.9,
                        cv::Scalar(0, 0, 0), 2, cv::LINE_AA);
            cv::rotate(mid_box, mid_box, cv::ROTATE_180);
            mid_box.copyTo(mixed_180(cv::Rect(40, 95, mid_box.cols, mid_box.rows)));
            cv::putText(mixed_180, "BOTTOM FOOTER", cv::Point(40, 225), cv::FONT_HERSHEY_SIMPLEX, 0.9,
                        cv::Scalar(0, 0, 0), 2, cv::LINE_AA);
            std::vector<uint8_t> mixed_png;
            cv::imencode(".png", mixed_180, mixed_png);
            const OcrResult mres = engine->Recognize({mixed_png.data(), mixed_png.size(), "mixed180.png", false});
            EXPECT_TRUE(mres.success);
            EXPECT_TRUE(mres.full_text.find("TOP HEADER") != std::string::npos);
            EXPECT_TRUE(mres.full_text.find("UPSIDE LINE") != std::string::npos);
            EXPECT_TRUE(mres.full_text.find("BOTTOM FOOTER") != std::string::npos);

            OcrBackendConfig no_rot_cfg = cfg;
            no_rot_cfg.extra_opts["auto_rotate"] = "0";
            std::string no_rot_err;
            auto no_rot_eng = OcrEngineFactory::CreateAndInitialize(no_rot_cfg, &no_rot_err);
            EXPECT_TRUE(no_rot_eng != nullptr);
            if (no_rot_eng) {
                cv::Mat r180;
                cv::rotate(cdoc, r180, cv::ROTATE_180);
                std::vector<uint8_t> rbuf180;
                cv::imencode(".png", r180, rbuf180);
                const OcrResult nres = no_rot_eng->Recognize({rbuf180.data(), rbuf180.size(), "rot180_off.png", false});
                EXPECT_TRUE(nres.success);
                EXPECT_TRUE(nres.full_text.find("新鲜甘草") == std::string::npos);
            }
        }

        // 7c. JPEG EXIF orientation (Orientation=3 / 180 deg) decoded upright by default
        {
            cv::Mat exif_src(140, 420, CV_8UC3, cv::Scalar(255, 255, 255));
            cv::putText(exif_src, "EXIF ORIENT OK", cv::Point(35, 85), cv::FONT_HERSHEY_SIMPLEX, 1.0,
                        cv::Scalar(0, 0, 0), 2, cv::LINE_AA);
            cv::Mat exif_180;
            cv::rotate(exif_src, exif_180, cv::ROTATE_180);
            std::vector<uint8_t> jpg_raw;
            cv::imencode(".jpg", exif_180, jpg_raw);
            if (jpg_raw.size() >= 2 && jpg_raw[0] == 0xFF && jpg_raw[1] == 0xD8) {
                // Minimal TIFF big-endian APP1 header with 1 IFD0 entry: Orientation (0x0112) = 3 (180 deg)
                const std::vector<uint8_t> app1_exif = {
                    0xFF, 0xE1, 0x00, 0x22, 'E', 'x', 'i', 'f', 0x00, 0x00,
                    'M',  'M',  0x00, 0x2A, 0x00, 0x00, 0x00, 0x08,
                    0x00, 0x01, 0x01, 0x12, 0x00, 0x03, 0x00, 0x00, 0x00, 0x01,
                    0x00, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
                };
                std::vector<uint8_t> jpg_exif;
                jpg_exif.reserve(jpg_raw.size() + app1_exif.size());
                jpg_exif.push_back(0xFF);
                jpg_exif.push_back(0xD8);
                jpg_exif.insert(jpg_exif.end(), app1_exif.begin(), app1_exif.end());
                jpg_exif.insert(jpg_exif.end(), jpg_raw.begin() + 2, jpg_raw.end());
                const OcrResult eres = engine->Recognize({jpg_exif.data(), jpg_exif.size(), "exif_rot3.jpg", false});
                EXPECT_TRUE(eres.success);
                EXPECT_TRUE(eres.full_text.find("EXIF") != std::string::npos);
                EXPECT_TRUE(eres.full_text.find("ORIENT") != std::string::npos);
            }
        }

        // 7d. Side panel next to wired table keeps panel intact and drops huge outer frame
        {
            cv::Mat side_tbl(420, 860, CV_8UC3, cv::Scalar(255, 255, 255));
            cv::rectangle(side_tbl, cv::Rect(30, 30, 380, 350), cv::Scalar(40, 40, 40), 2);
            cv::putText(side_tbl, "Side Alpha", cv::Point(55, 110), cv::FONT_HERSHEY_SIMPLEX, 0.75, cv::Scalar(0, 0, 0), 2, cv::LINE_AA);
            cv::putText(side_tbl, "Side Beta", cv::Point(55, 175), cv::FONT_HERSHEY_SIMPLEX, 0.75, cv::Scalar(0, 0, 0), 2, cv::LINE_AA);
            cv::putText(side_tbl, "Side Gamma", cv::Point(55, 240), cv::FONT_HERSHEY_SIMPLEX, 0.75, cv::Scalar(0, 0, 0), 2, cv::LINE_AA);

            const int tx = 450, ty = 60, cw = 120, rh = 80;
            for (int r = 0; r <= 3; ++r) {
                cv::line(side_tbl, cv::Point(tx, ty + r * rh), cv::Point(tx + 3 * cw, ty + r * rh), cv::Scalar(0, 0, 0), 2);
            }
            for (int c = 0; c <= 3; ++c) {
                cv::line(side_tbl, cv::Point(tx + c * cw, ty), cv::Point(tx + c * cw, ty + 3 * rh), cv::Scalar(0, 0, 0), 2);
            }
            const char* grid_vals[3][3] = {
                {"ColA", "ColB", "ColC"},
                {"10", "20", "30"},
                {"40", "50", "60"}
            };
            for (int r = 0; r < 3; ++r) {
                for (int c = 0; c < 3; ++c) {
                    cv::putText(side_tbl, grid_vals[r][c], cv::Point(tx + c * cw + 15, ty + r * rh + 48),
                                cv::FONT_HERSHEY_SIMPLEX, 0.65, cv::Scalar(0, 0, 0), 2, cv::LINE_AA);
                }
            }
            std::vector<uint8_t> side_png;
            cv::imencode(".png", side_tbl, side_png);
            const OcrResult sres = engine->Recognize({side_png.data(), side_png.size(), "side_tbl.png", false});
            EXPECT_TRUE(sres.success);
            const size_t pos_a = sres.full_text.find("Side Alpha");
            const size_t pos_b = sres.full_text.find("Side Beta");
            const size_t pos_g = sres.full_text.find("Side Gamma");
            const size_t pos_t = sres.full_text.find("ColA\tColB\tColC");
            EXPECT_TRUE(pos_a != std::string::npos && pos_b != std::string::npos &&
                        pos_g != std::string::npos && pos_t != std::string::npos);
            EXPECT_TRUE(pos_a < pos_b && pos_b < pos_g && pos_g < pos_t);
            EXPECT_TRUE(sres.full_text.find("10\t20\t30") != std::string::npos);
        }

        // 7e. Two-column layout with small margin outlier + noise boxes preserves clean column order
        {
            cv::Mat two_col(380, 860, CV_8UC3, cv::Scalar(255, 255, 255));
            const char* llines[] = {
                "Left paragraph one", "Left paragraph two", "Left paragraph three", "Left paragraph four"
            };
            const char* rlines[] = {
                "Right paragraph one", "Right paragraph two", "Right paragraph three", "Right paragraph four"
            };
            for (int i = 0; i < 4; ++i) {
                const int base_y = 55 + i * 70;
                cv::putText(two_col, llines[i], cv::Point(30, base_y), cv::FONT_HERSHEY_SIMPLEX, 0.65,
                            cv::Scalar(0, 0, 0), 2, cv::LINE_AA);
                cv::putText(two_col, rlines[i], cv::Point(410, base_y), cv::FONT_HERSHEY_SIMPLEX, 0.65,
                            cv::Scalar(0, 0, 0), 2, cv::LINE_AA);
                // Small decorative boxes between lines + outer margin marker on the far right
                cv::rectangle(two_col, cv::Rect(120, base_y + 12, 32, 14), cv::Scalar(160, 160, 160), 1);
            }
            cv::putText(two_col, "99", cv::Point(780, 125), cv::FONT_HERSHEY_SIMPLEX, 0.65,
                        cv::Scalar(0, 0, 0), 2, cv::LINE_AA);
            std::vector<uint8_t> two_png;
            cv::imencode(".png", two_col, two_png);
            const OcrResult tcres = engine->Recognize({two_png.data(), two_png.size(), "two_col_margin.png", false});
            EXPECT_TRUE(tcres.success);
            const size_t last_left = tcres.full_text.find("Left paragraph four");
            const size_t first_right = tcres.full_text.find("Right paragraph one");
            EXPECT_TRUE(last_left != std::string::npos && first_right != std::string::npos);
            EXPECT_TRUE(last_left < first_right);
        }

        // 7f. Micro-skew (~-1 deg) tilted card aligns horizontal rows without pixel warping
        {
            cv::Mat tilted_card(420, 860, CV_8UC3, cv::Scalar(255, 255, 255));
            cv::putText(tilted_card, "FLIGHT", cv::Point(45, 95), cv::FONT_HERSHEY_SIMPLEX, 0.7, cv::Scalar(0, 0, 0), 2, cv::LINE_AA);
            cv::putText(tilted_card, "DATE", cv::Point(245, 95), cv::FONT_HERSHEY_SIMPLEX, 0.7, cv::Scalar(0, 0, 0), 2, cv::LINE_AA);
            cv::putText(tilted_card, "CLASS", cv::Point(445, 95), cv::FONT_HERSHEY_SIMPLEX, 0.7, cv::Scalar(0, 0, 0), 2, cv::LINE_AA);
            cv::putText(tilted_card, "SEAT", cv::Point(645, 95), cv::FONT_HERSHEY_SIMPLEX, 0.7, cv::Scalar(0, 0, 0), 2, cv::LINE_AA);
            cv::putText(tilted_card, "MU2379", cv::Point(45, 145), cv::FONT_HERSHEY_SIMPLEX, 0.75, cv::Scalar(0, 0, 0), 2, cv::LINE_AA);
            cv::putText(tilted_card, "03DEC", cv::Point(245, 145), cv::FONT_HERSHEY_SIMPLEX, 0.75, cv::Scalar(0, 0, 0), 2, cv::LINE_AA);
            cv::putText(tilted_card, "W", cv::Point(445, 145), cv::FONT_HERSHEY_SIMPLEX, 0.75, cv::Scalar(0, 0, 0), 2, cv::LINE_AA);
            cv::putText(tilted_card, "12F", cv::Point(645, 145), cv::FONT_HERSHEY_SIMPLEX, 0.75, cv::Scalar(0, 0, 0), 2, cv::LINE_AA);
            cv::putText(tilted_card, "PASSENGER NAME ALPHA BETA", cv::Point(45, 225), cv::FONT_HERSHEY_SIMPLEX, 0.75, cv::Scalar(0, 0, 0), 2, cv::LINE_AA);
            cv::putText(tilted_card, "ORIGIN CAPITAL CITY", cv::Point(45, 285), cv::FONT_HERSHEY_SIMPLEX, 0.75, cv::Scalar(0, 0, 0), 2, cv::LINE_AA);
            cv::putText(tilted_card, "DESTINATION HARBOR CITY", cv::Point(45, 345), cv::FONT_HERSHEY_SIMPLEX, 0.75, cv::Scalar(0, 0, 0), 2, cv::LINE_AA);

            cv::Mat rot_card;
            const cv::Point2f rot_center(static_cast<float>(tilted_card.cols) * 0.5f,
                                         static_cast<float>(tilted_card.rows) * 0.5f);
            cv::Mat M = cv::getRotationMatrix2D(rot_center, 1.0, 1.0);
            cv::warpAffine(tilted_card, rot_card, M, tilted_card.size(), cv::INTER_CUBIC, cv::BORDER_CONSTANT, cv::Scalar(255, 255, 255));
            std::vector<uint8_t> card_png;
            cv::imencode(".png", rot_card, card_png);
            const OcrResult mres = engine->Recognize({card_png.data(), card_png.size(), "micro_skew_card.png", false});
            EXPECT_TRUE(mres.success);
            const size_t pos_flight = mres.full_text.find("FLIGHT");
            const size_t pos_seat = mres.full_text.find("SEAT");
            const size_t pos_val = mres.full_text.find("MU2379");
            EXPECT_TRUE(pos_flight != std::string::npos && pos_seat != std::string::npos && pos_val != std::string::npos);
            EXPECT_TRUE(pos_flight < pos_seat && pos_seat < pos_val);
            const size_t nl_after_flight = mres.full_text.find('\n', pos_flight);
            EXPECT_TRUE(nl_after_flight != std::string::npos && pos_seat < nl_after_flight);
        }

        // 7g. Sparse 2-column ticket does not emit spurious leading indentation spaces
        {
            cv::Mat ticket(380, 680, CV_8UC3, cv::Scalar(255, 255, 255));
            cv::putText(ticket, "SITE", cv::Point(10, 35), cv::FONT_HERSHEY_SIMPLEX, 0.65, cv::Scalar(0, 0, 0), 2, cv::LINE_AA);
            const char* left_vals[] = {"CODE100", "2026-01-01", "NORTH", "PRICE 50", "USER ONE", "SERIAL 9001", "FOOTER NOTE"};
            const char* right_vals[] = {"GATE A", "SEAT 05", "SOUTH", "", "CHECK 12", "EXPRESS", ""};
            for (int r = 0; r < 7; ++r) {
                const int y = 80 + r * 42;
                cv::putText(ticket, left_vals[r], cv::Point(75, y), cv::FONT_HERSHEY_SIMPLEX, 0.65, cv::Scalar(0, 0, 0), 2, cv::LINE_AA);
                if (right_vals[r][0] != '\0') {
                    cv::putText(ticket, right_vals[r], cv::Point(380, y), cv::FONT_HERSHEY_SIMPLEX, 0.65, cv::Scalar(0, 0, 0), 2, cv::LINE_AA);
                }
            }
            // Place "CLASS B" in the empty right slot of row 3 (y=206) without overlapping "SOUTH"
            cv::putText(ticket, "CLASS B", cv::Point(390, 206), cv::FONT_HERSHEY_SIMPLEX, 0.65, cv::Scalar(0, 0, 0), 2, cv::LINE_AA);
            std::vector<uint8_t> tkt_png;
            cv::imencode(".png", ticket, tkt_png);
            const OcrResult tres = engine->Recognize({tkt_png.data(), tkt_png.size(), "sparse_ticket.png", false});
            EXPECT_TRUE(tres.success);
            EXPECT_TRUE(tres.full_text.find("CLASS B") != std::string::npos);
            EXPECT_TRUE(tres.full_text.find("\n    CLASS B") == std::string::npos);
        }

        // 7h. Dedicated --ocr-card mode preserves horizontal key-value order and formats CJK cards cleanly
        {
            OcrBackendConfig card_cfg = cfg;
            card_cfg.extra_opts["card"] = "1";
            std::string card_err;
            auto card_eng = OcrEngineFactory::CreateAndInitialize(card_cfg, &card_err);
            EXPECT_TRUE(card_eng != nullptr);
            if (card_eng) {
                cv::Mat card_kv(440, 860, CV_8UC3, cv::Scalar(255, 255, 255));
                cv::putText(card_kv, "PASSENGER CARD", cv::Point(250, 65), cv::FONT_HERSHEY_SIMPLEX, 0.9,
                            cv::Scalar(0, 0, 0), 2, cv::LINE_AA);
                const int ys[] = {145, 215, 285, 355};
                const char* lk[] = {"NAME", "ADDR", "CLASS", "FROM"};
                const char* rk[] = {"ALEX", "WEST", "TYPE C1", "2026-01"};
                for (int r = 0; r < 4; ++r) {
                    cv::putText(card_kv, lk[r], cv::Point(50, ys[r]), cv::FONT_HERSHEY_SIMPLEX, 0.85, cv::Scalar(0, 0, 0), 2, cv::LINE_AA);
                    cv::putText(card_kv, rk[r], cv::Point(510, ys[r]), cv::FONT_HERSHEY_SIMPLEX, 0.85, cv::Scalar(0, 0, 0), 2, cv::LINE_AA);
                }
                std::vector<uint8_t> card_png;
                cv::imencode(".png", card_kv, card_png);
                const OcrResult cres = card_eng->Recognize({card_png.data(), card_png.size(), "card_kv.png", false});
                EXPECT_TRUE(cres.success);
                const size_t pos_title = cres.full_text.find("PASSENGER");
                const size_t pos_class = cres.full_text.find("CLASS");
                const size_t pos_c1 = cres.full_text.find("TYPE C1");
                const size_t pos_from = cres.full_text.find("FROM");
                EXPECT_TRUE(pos_title != std::string::npos && pos_class != std::string::npos &&
                            pos_c1 != std::string::npos && pos_from != std::string::npos);
                EXPECT_TRUE(pos_title < pos_class && pos_class < pos_c1 && pos_c1 < pos_from);

                // Composite CJK snippet from chinese_doc.jpeg inside a red seal box next to field values
                const cv::Mat cdoc = cv::imread(TestAsset("tests_img/chinese_doc.jpeg"));
                EXPECT_TRUE(!cdoc.empty());
                if (!cdoc.empty() && cdoc.cols >= 110 && cdoc.rows >= 50) {
                    cv::Mat cjk_card(420, 760, CV_8UC3, cv::Scalar(255, 255, 255));
                    cv::Mat label_roi = cdoc(cv::Rect(2, 2, 100, 22));
                    cv::Mat label_big;
                    cv::resize(label_roi, label_big, cv::Size(200, 44), 0, 0, cv::INTER_CUBIC);
                    // Put CJK inside crimson red seal box on left next to right-side fields
                    cv::rectangle(cjk_card, cv::Rect(30, 80, 230, 150), cv::Scalar(20, 20, 220), 4);
                    label_big.copyTo(cjk_card(cv::Rect(45, 95, label_big.cols, label_big.rows)));
                    label_big.copyTo(cjk_card(cv::Rect(45, 165, label_big.cols, label_big.rows)));
                    cv::putText(cjk_card, "DATE 2026-01-01", cv::Point(330, 125), cv::FONT_HERSHEY_SIMPLEX, 0.75,
                                cv::Scalar(0, 0, 0), 2, cv::LINE_AA);
                    cv::putText(cjk_card, "VALID 6Y", cv::Point(330, 195), cv::FONT_HERSHEY_SIMPLEX, 0.75,
                                cv::Scalar(0, 0, 0), 2, cv::LINE_AA);
                    std::vector<uint8_t> cjk_png;
                    cv::imencode(".png", cjk_card, cjk_png);
                    const OcrResult rseal = card_eng->Recognize({cjk_png.data(), cjk_png.size(), "card_seal.png", false});
                    EXPECT_TRUE(rseal.success);
                    EXPECT_TRUE(rseal.full_text.find("[签章]") != std::string::npos);
                    EXPECT_TRUE(rseal.full_text.find("DATE 2026-01-01") != std::string::npos);
                    EXPECT_TRUE(rseal.full_text.find("VALID 6Y") != std::string::npos);

                    // Bilingual sub-label folding + guard against double-folding already-parenthesized labels
                    cv::Mat fold_card(320, 820, CV_8UC3, cv::Scalar(255, 255, 255));
                    label_big.copyTo(fold_card(cv::Rect(40, 50, label_big.cols, label_big.rows)));
                    cv::putText(fold_card, "Valid From", cv::Point(45, 122), cv::FONT_HERSHEY_SIMPLEX, 0.75,
                                cv::Scalar(0, 0, 0), 2, cv::LINE_AA);
                    label_big.copyTo(fold_card(cv::Rect(410, 50, label_big.cols, label_big.rows)));
                    cv::putText(fold_card, "(Issue)", cv::Point(618, 82), cv::FONT_HERSHEY_SIMPLEX, 0.75,
                                cv::Scalar(0, 0, 0), 2, cv::LINE_AA);
                    cv::putText(fold_card, "issue", cv::Point(425, 122), cv::FONT_HERSHEY_SIMPLEX, 0.75,
                                cv::Scalar(0, 0, 0), 2, cv::LINE_AA);
                    cv::putText(fold_card, "ID 123456", cv::Point(45, 225), cv::FONT_HERSHEY_SIMPLEX, 0.85,
                                cv::Scalar(0, 0, 0), 2, cv::LINE_AA);
                    std::vector<uint8_t> fold_png;
                    cv::imencode(".png", fold_card, fold_png);
                    const OcrResult rfold = card_eng->Recognize({fold_png.data(), fold_png.size(), "card_fold.png", false});
                    EXPECT_TRUE(rfold.success);
                    EXPECT_TRUE(rfold.full_text.find("(Valid From)") != std::string::npos);
                    EXPECT_TRUE(rfold.full_text.find("(Issue)(") == std::string::npos);

                    // Stacked bilingual header-above-value grid pairing
                    cv::Mat pair_card(280, 860, CV_8UC3, cv::Scalar(255, 255, 255));
                    cv::Mat hdr_cjk;
                    cv::resize(label_roi, hdr_cjk, cv::Size(140, 26), 0, 0, cv::INTER_CUBIC);
                    hdr_cjk.copyTo(pair_card(cv::Rect(40, 62, hdr_cjk.cols, hdr_cjk.rows)));
                    cv::putText(pair_card, "FLIGHT", cv::Point(186, 85), cv::FONT_HERSHEY_SIMPLEX, 0.85,
                                cv::Scalar(0, 0, 0), 2, cv::LINE_AA);
                    hdr_cjk.copyTo(pair_card(cv::Rect(450, 62, hdr_cjk.cols, hdr_cjk.rows)));
                    cv::putText(pair_card, "DATE", cv::Point(596, 85), cv::FONT_HERSHEY_SIMPLEX, 0.85,
                                cv::Scalar(0, 0, 0), 2, cv::LINE_AA);
                    cv::putText(pair_card, "MU2379", cv::Point(55, 130), cv::FONT_HERSHEY_SIMPLEX, 0.85,
                                cv::Scalar(0, 0, 0), 2, cv::LINE_AA);
                    cv::putText(pair_card, "03DEC", cv::Point(465, 130), cv::FONT_HERSHEY_SIMPLEX, 0.85,
                                cv::Scalar(0, 0, 0), 2, cv::LINE_AA);
                    std::vector<uint8_t> pair_png;
                    cv::imencode(".png", pair_card, pair_png);
                    const OcrResult rpair = card_eng->Recognize({pair_png.data(), pair_png.size(), "card_pair.png", false});
                    EXPECT_TRUE(rpair.success);
                    EXPECT_TRUE(rpair.full_text.find("FLIGHT: MU2379") != std::string::npos);
                    EXPECT_TRUE(rpair.full_text.find("DATE: 03DEC") != std::string::npos);
                    EXPECT_TRUE(rpair.full_text.find(" | ") != std::string::npos);
                }
            }
        }
    }

    // 8. Unload rejects multi-frame GIF cleanly & re-initialize clamps invalid rec_img_h
    const auto gif_bytes = make_animated_gif({
        cv::Mat(80, 180, CV_8UC1, cv::Scalar(255)),
        cv::Mat(80, 180, CV_8UC1, cv::Scalar(128))
    });
    engine->Unload();
    {
        const OcrResult uninit_gif = engine->Recognize({gif_bytes.data(), gif_bytes.size(), "uninit.gif", false});
        EXPECT_TRUE(!uninit_gif.success);
        EXPECT_TRUE(!uninit_gif.error_message.empty());
    }
    OcrBackendConfig clamped_cfg = cfg;
    clamped_cfg.extra_opts["rec_img_h"] = "0";
    EXPECT_TRUE(engine->Initialize(clamped_cfg, &err));
    {
        const auto png_bytes = ReadFileBytes(TestAsset("tests_img/standalone.png"));
        const OcrResult r = engine->Recognize({png_bytes.data(), png_bytes.size(), "standalone.png", false});
        EXPECT_TRUE(r.success);
    }
    doctotext_set_unzip_command(nullptr);
}

} // namespace

int main() {
    TestImageFilterHeaders();
    TestImageFilterPolicies();
    TestModelLocatorAndIni();
    TestCtcDecodeAndFactory();
    TestRealPPOCRv6AndCApiIntegration();

    if (g_failures == 0) {
        std::cout << "[PASS] All doctotext-enh unit and integration tests passed.\n";
        return 0;
    }
    std::cerr << "[FAIL] " << g_failures << " assertion(s) failed.\n";
    return 1;
}
