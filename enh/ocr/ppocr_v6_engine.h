#ifndef DOCTOTEXT_ENH_OCR_PPOCR_V6_ENGINE_H
#define DOCTOTEXT_ENH_OCR_PPOCR_V6_ENGINE_H

#include <memory>
#include <mutex>
#include <string>
#include <vector>
#include <opencv2/core.hpp>

#include "OnnxRuntimeHelper.h"
#include "i_ocr_engine.h"
#include "model_locator.h"

namespace doctotext_enh {
namespace ocr {

/**
 * @brief PP-OCRv6 inference engine powered by OnnxRuntimeHelper and minimal OpenCV.
 * Supports tiny/medium/high model profiles, optional angle classification, and multi-page TIFFs.
 */
class PPOCRv6Engine : public IOcrEngine {
public:
    PPOCRv6Engine() = default;
    ~PPOCRv6Engine() override = default;

    std::string Name() const override { return "ppocr-v6"; }
    bool Initialize(const OcrBackendConfig& config, std::string* err = nullptr) override;
    OcrResult Recognize(const OcrImageInput& input) override;
    void Unload() override;

    /**
     * @brief Recognizes an already-decoded BGR image matrix (used by tests & multi-page TIFF).
     */
    OcrResult RecognizeMat(const cv::Mat& bgr_image, bool is_embedded);

    const PPOCRProfileSpec& profile_spec() const { return spec_; }

    static cv::Size DetResize(cv::Mat& img, int limit_side_len, int max_side_limit,
                              int align = 32, const std::string& limit_type = "max");
    static std::vector<float> DetPreprocess(const cv::Mat& img_bgr, const std::string& color_order = "RGB");
    static cv::Mat GetRotateCrop(const cv::Mat& img, const std::vector<OcrPoint>& pts);
    static std::vector<float> RecPreprocess(const cv::Mat& crop_bgr, int target_h, int target_w,
                                            int max_img_w, const std::string& color_order = "BGR");
    static std::string CtcDecode(const float* logits, int T, int C,
                                 const std::vector<std::string>& char_dict,
                                 float* out_conf = nullptr);

private:
    OcrBackendConfig config_;
    PPOCRProfileSpec spec_;
    std::unique_ptr<OnnxRuntimeHelper> det_helper_;
    std::unique_ptr<OnnxRuntimeHelper> rec_helper_;
    std::unique_ptr<OnnxRuntimeHelper> cls_helper_;
    std::vector<std::string> dict_;
    std::mutex mutex_;
    bool initialized_ = false;
    bool auto_rotate_ = false;
    bool card_mode_ = false;
    bool explicit_limit_side_ = false;

    bool LoadDictionary(const std::string& dict_path, std::string* err);
    void ApplyExtraOptions(const OcrBackendConfig& config);
    std::vector<OcrBox> DetectTextBoxes(const cv::Mat& norm_bgr, int limit_side_len, double* out_det_ms);
    bool ShouldRotate180(const cv::Mat& crop_bgr);
    bool RecognizeSingleBox(const cv::Mat& norm_bgr,
                            const OcrBox& box,
                            bool rotate_180_extra,
                            bool release_arena,
                            std::string* out_text,
                            float* out_conf);

    struct PreDecodedBox {
        bool valid = false;
        std::string text;
        float conf = 0.0f;
    };

    bool ApplyOrientationAndDeskew(cv::Mat& norm_bgr,
                                   int limit_side,
                                   std::vector<OcrBox>& boxes,
                                   double& total_det_ms,
                                   double& rec_probe_ms);
    bool ProbeAndFixUpsideDown180(cv::Mat& norm_bgr,
                                   int limit_side,
                                   std::vector<OcrBox>& boxes,
                                   std::vector<size_t>& box_row_ids,
                                   std::vector<PreDecodedBox>& cached,
                                   double& total_det_ms,
                                   double& rec_probe_ms);
};

} // namespace ocr
} // namespace doctotext_enh

#endif // DOCTOTEXT_ENH_OCR_PPOCR_V6_ENGINE_H
