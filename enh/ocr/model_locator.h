#ifndef DOCTOTEXT_ENH_OCR_MODEL_LOCATOR_H
#define DOCTOTEXT_ENH_OCR_MODEL_LOCATOR_H

#include <string>

namespace doctotext_enh {
namespace ocr {

struct PPOCRProfileSpec {
    std::string profile_name = "tiny";
    std::string det_model_path;
    std::string rec_model_path;
    std::string cls_model_path;
    std::string dict_path;

    bool dict_has_blank_at_0 = true;
    bool append_space_to_dict = false;
    std::string det_color_order = "RGB";
    std::string rec_color_order = "BGR";
    std::string det_limit_type = "max";

    int limit_side_len = 960;
    int embedded_limit_side_len = 640;
    int max_side_limit = 2048;

    float det_db_thresh = 0.3f;
    float det_box_thresh = 0.6f;
    float unclip_ratio = 1.5f;

    int rec_img_h = 48;
    int rec_min_w = 320;
    int rec_max_w = 3200;
    float cls_thresh = 0.9f;
};

/**
 * @brief Utilities to locate PP-OCRv6 model directories and parse optional model.ini profiles.
 */
class ModelLocator {
public:
    /**
     * @brief Returns directory containing the current running executable (UTF-8).
     */
    static std::string GetExecutableDir();

    /**
     * @brief Returns default PPOCRProfileSpec preset for "tiny", "medium", or "high".
     */
    static PPOCRProfileSpec PresetForProfile(const std::string& profile);

    /**
     * @brief Resolves a valid PP-OCRv6 model directory for the requested profile.
     * Checks explicit_dir, DOCTOTEXT_OCR_MODELS, executable-relative, and CWD paths.
     */
    static std::string ResolveModelDir(const std::string& explicit_dir, const std::string& profile);

    /**
     * @brief Resolves model file paths and applies optional model.ini overrides inside model_dir.
     */
    static bool ResolvePPOCRFiles(const std::string& model_dir,
                                  const std::string& profile,
                                  PPOCRProfileSpec& out_spec,
                                  std::string* out_err = nullptr);
};

} // namespace ocr
} // namespace doctotext_enh

#endif // DOCTOTEXT_ENH_OCR_MODEL_LOCATOR_H
