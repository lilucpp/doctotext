#ifndef DOCTOTEXT_ENH_OCR_I_OCR_ENGINE_H
#define DOCTOTEXT_ENH_OCR_I_OCR_ENGINE_H

#include <string>

#include "ocr_types.h"

namespace doctotext_enh {
namespace ocr {

/**
 * @brief Abstract interface for pluggable OCR backends.
 * Keeps callers decoupled from OpenCV, ONNX Runtime, or third-party OCR SDK types.
 */
class IOcrEngine {
public:
    virtual ~IOcrEngine() = default;

    /**
     * @brief Returns canonical backend name (e.g. "ppocr-v6").
     */
    virtual std::string Name() const = 0;

    /**
     * @brief Initializes engine resources and validates model configuration.
     */
    virtual bool Initialize(const OcrBackendConfig& config, std::string* err = nullptr) = 0;

    /**
     * @brief Performs OCR on an encoded image buffer.
     */
    virtual OcrResult Recognize(const OcrImageInput& input) = 0;

    /**
     * @brief Optional hook to release resident model memory when no longer needed.
     */
    virtual void Unload() {}
};

} // namespace ocr
} // namespace doctotext_enh

#endif // DOCTOTEXT_ENH_OCR_I_OCR_ENGINE_H
