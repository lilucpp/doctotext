#include "ocr_engine_factory.h"

#include <algorithm>
#include <cctype>

#include "ppocr_v6_engine.h"

namespace doctotext_enh {
namespace ocr {

namespace {

std::string NormalizeEngineName(std::string name) {
    std::transform(name.begin(), name.end(), name.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return name;
}

} // namespace

std::unique_ptr<IOcrEngine> OcrEngineFactory::CreateEngine(const std::string& engine_name) {
    const std::string norm = NormalizeEngineName(engine_name);
    if (norm.empty() || norm == "ppocr-v6" || norm == "ppocr_v6" || norm == "ppocr") {
        return std::make_unique<PPOCRv6Engine>();
    }
    return nullptr;
}

std::unique_ptr<IOcrEngine> OcrEngineFactory::CreateAndInitialize(const OcrBackendConfig& config,
                                                                  std::string* err) {
    auto engine = CreateEngine(config.engine_name);
    if (!engine) {
        if (err) *err = "Unsupported OCR engine: " + config.engine_name;
        return nullptr;
    }
    if (!engine->Initialize(config, err)) {
        return nullptr;
    }
    return engine;
}

} // namespace ocr
} // namespace doctotext_enh
