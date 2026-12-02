#ifndef DOCTOTEXT_ENH_OCR_TYPES_H
#define DOCTOTEXT_ENH_OCR_TYPES_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace doctotext_enh {
namespace ocr {

struct OcrPoint {
    float x = 0.0f;
    float y = 0.0f;
};

struct OcrBox {
    std::vector<OcrPoint> points; // 4 corners in Z-order: TL, TR, BL, BR
    float score = 0.0f;
};

struct OcrLine {
    std::string text;
    float confidence = 0.0f;
    OcrBox box;
};

struct OcrResult {
    bool success = false;
    bool filtered = false;
    std::vector<OcrLine> lines;
    std::string full_text;
    std::string error_message;
    double det_ms = 0.0;
    double rec_ms = 0.0;
    double total_ms = 0.0;
};

/**
 * @brief Encoded image input passed to an OCR engine without exposing CV matrix types.
 */
struct OcrImageInput {
    const uint8_t* encoded_bytes = nullptr;
    size_t encoded_size = 0;
    std::string image_name;
    bool is_embedded = false;
};

/**
 * @brief Engine-agnostic configuration used to initialize any IOcrEngine implementation.
 */
struct OcrBackendConfig {
    std::string engine_name = "ppocr-v6";
    std::string profile = "tiny"; // tiny | medium | high
    std::string model_dir;        // Explicit directory; empty triggers auto-discovery
    int threads = 2;
    int limit_side_len = 0;       // <= 0 uses profile/scene defaults
    bool enable_filter = true;
    std::unordered_map<std::string, std::string> extra_opts;
};

} // namespace ocr
} // namespace doctotext_enh

#endif // DOCTOTEXT_ENH_OCR_TYPES_H
