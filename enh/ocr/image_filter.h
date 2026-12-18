#ifndef DOCTOTEXT_ENH_OCR_IMAGE_FILTER_H
#define DOCTOTEXT_ENH_OCR_IMAGE_FILTER_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <opencv2/core.hpp>

namespace doctotext_enh {
namespace ocr {

enum class FilterDecision : std::uint8_t {
    kPass = 0,
    kTooSmallIconOrThumbnail = 1,
    kExtremeAspectRatioStrip = 2,
    kFileTooLarge = 3,
    kSolidColorOrBlank = 4,
    kUnreadable = 5,
    kIconOrThumbnailPath = 6,
    kTooManyPixels = 7
};

struct ImageDimension {
    int width = 0;
    int height = 0;
    bool valid = false;
};

struct FitsHeaderInfo {
    int bitpix = 0;
    int naxis = 0;
    int width = 0;
    int height = 0;
    int channels = 1;
    double bscale = 1.0;
    double bzero = 0.0;
    size_t data_offset = 0;
};

struct FilterOptions {
    int min_side = 32;
    float max_aspect_ratio = 20.0f;
    uint64_t max_file_size = 32ULL * 1024ULL * 1024ULL;
    uint64_t max_image_pixels = 36ULL * 1024ULL * 1024ULL;
    double min_std_dev = 8.0;
    size_t min_effective_chars = 1;
    bool filter_cache_thumbnails = true;

    static FilterOptions EmbeddedDefaults() {
        return FilterOptions{};
    }

    static FilterOptions StandaloneDefaults() {
        FilterOptions opts;
        opts.min_side = 0;
        opts.max_aspect_ratio = 0.0f;
        opts.max_file_size = 64ULL * 1024ULL * 1024ULL;
        opts.max_image_pixels = 64ULL * 1024ULL * 1024ULL;
        opts.min_std_dev = 3.0;
        opts.min_effective_chars = 1;
        opts.filter_cache_thumbnails = false;
        return opts;
    }
};

/**
 * @brief Multi-tier image pre-filter for skipping decorative icons, strips, and blank canvases.
 */
class ImageFilter {
public:
    explicit ImageFilter(const FilterOptions& options = FilterOptions::EmbeddedDefaults());

    const FilterOptions& options() const { return options_; }

    /**
     * @brief Tier 1 fast precheck directly on encoded image bytes without decoding.
     */
    FilterDecision PrecheckBuffer(const std::string& image_name, const uint8_t* buf, size_t bytes) const;

    /**
     * @brief Tier 2 check on decoded BGR image (dimensions + pixel standard deviation).
     */
    FilterDecision CheckDecodedImage(const cv::Mat& bgr_image) const;

    /**
     * @brief Validates width/height against minimum side, pixel ceiling, and aspect ratio bounds.
     */
    FilterDecision CheckDimensions(int width, int height) const;

    /**
     * @brief Normalizes gray/16-bit/BGRA (alpha composited on white) image to 8-bit 3-channel BGR.
     */
    static cv::Mat NormalizeToBgr(const cv::Mat& src);

    /**
     * @brief Probes width and height from PNG, JPEG, BMP, DIB, GIF, or WebP header bytes.
     */
    static ImageDimension ProbeBufferDimensions(const uint8_t* buf, size_t bytes);

    /**
     * @brief Validates a headerless DIB (BITMAPINFOHEADER / V2 / V3 / V4 / V5) and returns geometry & pixel offset.
     */
    static bool TryParseHeaderlessDib(const uint8_t* buf, size_t size, int* out_width = nullptr,
                                      int* out_height = nullptr, uint64_t* out_data_offset = nullptr);

    /**
     * @brief Validates a FITS ASCII header ("SIMPLE  =" + 2880-byte card blocks) and returns image geometry.
     */
    static bool TryParseFitsHeader(const uint8_t* buf, size_t size, FitsHeaderInfo* out_info = nullptr);

    /**
     * @brief Validates an Alias PIX 10-byte big-endian header and returns geometry & bits-per-pixel.
     */
    static bool TryParseAliasPixHeader(const uint8_t* buf, size_t size, int* out_width = nullptr,
                                       int* out_height = nullptr, int* out_bpp = nullptr);

    /**
     * @brief Returns true when the filename ends with ".pix" (case-insensitive).
     */
    static bool IsPixExtension(const std::string& image_name);

    /**
     * @brief Checks if the internal archive path matches thumbnail/emoji/avatar patterns.
     */
    static bool IsCacheOrThumbnailPath(const std::string& image_name);

    /**
     * @brief Counts informative non-whitespace, non-punctuation UTF-8 characters.
     */
    static size_t CountEffectiveChars(const std::string& text);

private:
    FilterOptions options_;
};

} // namespace ocr
} // namespace doctotext_enh

#endif // DOCTOTEXT_ENH_OCR_IMAGE_FILTER_H
