#ifndef DOCTOTEXT_ENH_OCR_ENGINE_FACTORY_H
#define DOCTOTEXT_ENH_OCR_ENGINE_FACTORY_H

#include <memory>
#include <string>

#include "i_ocr_engine.h"

namespace doctotext_enh {
namespace ocr {

class OcrEngineFactory {
public:
    /**
     * @brief Creates an uninitialized IOcrEngine instance for the requested engine name.
     */
    static std::unique_ptr<IOcrEngine> CreateEngine(const std::string& engine_name);

    /**
     * @brief Creates and initializes an IOcrEngine instance according to config.
     */
    static std::unique_ptr<IOcrEngine> CreateAndInitialize(const OcrBackendConfig& config,
                                                           std::string* err = nullptr);
};

} // namespace ocr
} // namespace doctotext_enh

#endif // DOCTOTEXT_ENH_OCR_ENGINE_FACTORY_H
