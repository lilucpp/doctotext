#include "image_filter.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <climits>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <locale>
#include <sstream>
#include <opencv2/imgproc.hpp>

namespace doctotext_enh {
namespace ocr {

ImageFilter::ImageFilter(const FilterOptions& options) : options_(options) {}

FilterDecision ImageFilter::CheckDimensions(int width, int height) const {
    if (width <= 0 || height <= 0) {
        return FilterDecision::kUnreadable;
    }
    if (options_.min_side > 0 && width < options_.min_side && height < options_.min_side) {
        return FilterDecision::kTooSmallIconOrThumbnail;
    }
    const uint64_t pixels = static_cast<uint64_t>(width) * static_cast<uint64_t>(height);
    if (options_.max_image_pixels > 0 && pixels > options_.max_image_pixels) {
        return FilterDecision::kTooManyPixels;
    }
    if (options_.max_aspect_ratio > 0.0f) {
        const float aspect = static_cast<float>(width) / static_cast<float>(height);
        if (aspect > options_.max_aspect_ratio || aspect < (1.0f / options_.max_aspect_ratio)) {
            return FilterDecision::kExtremeAspectRatioStrip;
        }
    }
    return FilterDecision::kPass;
}

FilterDecision ImageFilter::PrecheckBuffer(const std::string& image_name, const uint8_t* buf, size_t bytes) const {
    if (options_.filter_cache_thumbnails && IsCacheOrThumbnailPath(image_name)) {
        return FilterDecision::kIconOrThumbnailPath;
    }
    if (!buf || bytes == 0) {
        return FilterDecision::kUnreadable;
    }
    if (options_.max_file_size > 0 && bytes > options_.max_file_size) {
        return FilterDecision::kFileTooLarge;
    }
    const ImageDimension dim = ProbeBufferDimensions(buf, bytes);
    if (dim.valid) {
        return CheckDimensions(dim.width, dim.height);
    }
    if (IsPixExtension(image_name)) {
        int pw = 0;
        int ph = 0;
        if (TryParseAliasPixHeader(buf, bytes, &pw, &ph)) {
            return CheckDimensions(pw, ph);
        }
    }
    return FilterDecision::kPass;
}

bool ImageFilter::IsPixExtension(const std::string& image_name) {
    if (image_name.size() < 4) return false;
    std::string tail = image_name.substr(image_name.size() - 4);
    std::transform(tail.begin(), tail.end(), tail.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return tail == ".pix";
}

bool ImageFilter::IsCacheOrThumbnailPath(const std::string& image_name) {
    std::string lower = image_name;
    std::transform(lower.begin(), lower.end(), lower.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    std::replace(lower.begin(), lower.end(), '\\', '/');

    static const char* kPathKeywords[] = {
        "/weappicon/", "/thumb/", "/thumbs/", "/emoji/", "/emojis/",
        "/emoticon/", "/emoticons/", "/avatar/", "/avatars/"
    };
    for (const char* kw : kPathKeywords) {
        if (lower.find(kw) != std::string::npos) {
            return true;
        }
    }
    return lower.find("_thumb.") != std::string::npos ||
           lower.find("_thumbnail.") != std::string::npos;
}

size_t ImageFilter::CountEffectiveChars(const std::string& text) {
    size_t count = 0;
    for (size_t i = 0; i < text.size();) {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        size_t seq_len = 1;
        if (c >= 0xF0) {
            seq_len = 4;
        } else if (c >= 0xE0) {
            seq_len = 3;
        } else if (c >= 0xC0) {
            seq_len = 2;
        }

        if (seq_len == 1) {
            if (!std::isspace(c) && !std::ispunct(c) && c != '`' && c != '~' && c != '^') {
                ++count;
            }
        } else if (seq_len == 3 && i + 2 < text.size()) {
            const unsigned char c1 = static_cast<unsigned char>(text[i + 1]);
            const unsigned char c2 = static_cast<unsigned char>(text[i + 2]);
            const bool is_cjk_punct =
                (c == 0xEF && c1 == 0xBC && c2 >= 0x81 && c2 <= 0x9F) ||
                (c == 0xE3 && c1 == 0x80 && c2 >= 0x81 && c2 <= 0x8F);
            if (!is_cjk_punct) {
                ++count;
            }
        } else {
            ++count;
        }
        i += seq_len;
    }
    return count;
}

cv::Mat ImageFilter::NormalizeToBgr(const cv::Mat& src) {
    if (src.empty()) {
        return cv::Mat();
    }
    cv::Mat img8;
    if (src.depth() == CV_16U) {
        src.convertTo(img8, CV_8U, 255.0 / 65535.0);
    } else if (src.depth() != CV_8U) {
        src.convertTo(img8, CV_8U);
    } else {
        img8 = src;
    }

    if (img8.channels() == 3) {
        return img8;
    }
    if (img8.channels() == 1) {
        cv::Mat bgr;
        cv::cvtColor(img8, bgr, cv::COLOR_GRAY2BGR);
        return bgr;
    }
    if (img8.channels() == 4) {
        // Composite BGRA onto solid white so dark text on transparent backgrounds stays readable.
        cv::Mat bgr(img8.size(), CV_8UC3);
        for (int y = 0; y < img8.rows; ++y) {
            const cv::Vec4b* sp = img8.ptr<cv::Vec4b>(y);
            cv::Vec3b* dp = bgr.ptr<cv::Vec3b>(y);
            for (int x = 0; x < img8.cols; ++x) {
                const uint8_t a = sp[x][3];
                if (a == 255) {
                    dp[x] = cv::Vec3b(sp[x][0], sp[x][1], sp[x][2]);
                } else if (a == 0) {
                    dp[x] = cv::Vec3b(255, 255, 255);
                } else {
                    const int inv = 255 - a;
                    dp[x][0] = static_cast<uint8_t>((sp[x][0] * a + 255 * inv + 127) / 255);
                    dp[x][1] = static_cast<uint8_t>((sp[x][1] * a + 255 * inv + 127) / 255);
                    dp[x][2] = static_cast<uint8_t>((sp[x][2] * a + 255 * inv + 127) / 255);
                }
            }
        }
        return bgr;
    }
    return cv::Mat();
}

FilterDecision ImageFilter::CheckDecodedImage(const cv::Mat& bgr_image) const {
    if (bgr_image.empty()) {
        return FilterDecision::kUnreadable;
    }
    const FilterDecision dim_decision = CheckDimensions(bgr_image.cols, bgr_image.rows);
    if (dim_decision != FilterDecision::kPass) {
        return dim_decision;
    }

    cv::Scalar mean;
    cv::Scalar stddev;
    cv::meanStdDev(bgr_image, mean, stddev);
    if (bgr_image.channels() == 1) {
        if (stddev[0] < options_.min_std_dev) {
            return FilterDecision::kSolidColorOrBlank;
        }
    } else if (stddev[0] < options_.min_std_dev &&
               stddev[1] < options_.min_std_dev &&
               stddev[2] < options_.min_std_dev) {
        return FilterDecision::kSolidColorOrBlank;
    }
    return FilterDecision::kPass;
}

bool ImageFilter::TryParseHeaderlessDib(const uint8_t* buf, size_t size, int* out_width, int* out_height,
                                          uint64_t* out_data_offset) {
    if (!buf || size < 40) return false;
    if (buf[0] == 'B' && buf[1] == 'M') return false;

    const auto read_u16 = [](const uint8_t* p) -> uint16_t {
        return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8U);
    };
    const auto read_u32 = [](const uint8_t* p) -> uint32_t {
        return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8U) |
               (static_cast<uint32_t>(p[2]) << 16U) | (static_cast<uint32_t>(p[3]) << 24U);
    };
    const uint32_t bi_size = read_u32(buf);
    if (bi_size != 40 && bi_size != 52 && bi_size != 56 && bi_size != 108 && bi_size != 124) {
        return false;
    }
    const int32_t width = static_cast<int32_t>(read_u32(buf + 4));
    const int32_t raw_h = static_cast<int32_t>(read_u32(buf + 8));
    if (width <= 0 || width > 65536 || raw_h == 0 || raw_h == INT32_MIN || std::abs(raw_h) > 65536) {
        return false;
    }
    const uint16_t planes = read_u16(buf + 12);
    const uint16_t bpp = read_u16(buf + 14);
    const uint32_t comp = read_u32(buf + 16);
    const uint32_t clr_used = read_u32(buf + 32);
    if (planes != 1 || (bpp != 1 && bpp != 4 && bpp != 8 && bpp != 16 && bpp != 24 && bpp != 32)) {
        return false;
    }
    if (comp != 0 && comp != 1 && comp != 2 && comp != 3 && comp != 6) {
        return false;
    }
    if ((bpp <= 8 && clr_used > (1U << bpp)) || (bpp > 8 && clr_used > 256U)) {
        return false;
    }

    uint64_t mask_bytes = 0;
    if (bi_size == 40 && (bpp == 16 || bpp == 32)) {
        if (comp == 3) mask_bytes = 12;
        else if (comp == 6) mask_bytes = 16;
    }
    const uint64_t palette_entries = (bpp <= 8) ? (clr_used > 0 ? clr_used : (1ULL << bpp)) : clr_used;
    const uint64_t off_bits_u64 = 14ULL + bi_size + mask_bytes + palette_entries * 4ULL;

    if (out_width) *out_width = static_cast<int>(width);
    if (out_height) *out_height = std::abs(raw_h);
    if (out_data_offset) *out_data_offset = off_bits_u64;
    return true;
}

bool ImageFilter::TryParseFitsHeader(const uint8_t* buf, size_t size, FitsHeaderInfo* out_info) {
    if (!buf || size < 2880) return false;
    if (std::memcmp(buf, "SIMPLE  =", 9) != 0) return false;

    auto trim_ascii = [](const std::string& s) -> std::string {
        const size_t a = s.find_first_not_of(" \t\r\n");
        if (a == std::string::npos) return "";
        const size_t b = s.find_last_not_of(" \t\r\n");
        return s.substr(a, b - a + 1);
    };
    auto parse_int = [](const std::string& s, int& out) -> bool {
        if (s.empty()) return false;
        int v = 0;
        const char* begin = s.data();
        const char* end = begin + s.size();
        const auto res = std::from_chars(begin, end, v);
        if (res.ec != std::errc() || res.ptr != end) return false;
        out = v;
        return true;
    };
    auto parse_double = [](const std::string& s, double& out) -> bool {
        if (s.empty()) return false;
        std::istringstream iss(s);
        iss.imbue(std::locale::classic());
        double v = 0.0;
        if (!(iss >> v)) return false;
        char extra = '\0';
        if (iss >> extra) return false;
        out = std::isfinite(v) ? v : 0.0;
        return std::isfinite(v);
    };

    FitsHeaderInfo info;
    bool simple_true = false;
    bool found_end = false;
    constexpr size_t kBlock = 2880;
    const size_t max_blocks = (std::min<size_t>)(size / kBlock, 256);

    for (size_t blk = 0; blk < max_blocks && !found_end; ++blk) {
        const size_t base = blk * kBlock;
        for (size_t card_idx = 0; card_idx < 36; ++card_idx) {
            std::string card(reinterpret_cast<const char*>(buf + base + card_idx * 80), 80);
            const std::string key = trim_ascii(card.substr(0, 8));
            if (key == "END") {
                info.data_offset = (blk + 1) * kBlock;
                found_end = true;
                break;
            }
            if (card.size() < 10 || card[8] != '=' || card[9] != ' ') continue;
            std::string val = card.substr(10);
            if (!val.empty()) {
                const size_t q0 = val.find('\'');
                const size_t slash = val.find('/');
                if (slash != std::string::npos && (q0 == std::string::npos || slash < q0)) {
                    val.resize(slash);
                }
            }
            val = trim_ascii(val);
            if (key == "SIMPLE") simple_true = (!val.empty() && val[0] == 'T');
            else if (key == "BITPIX") {
                if (!parse_int(val, info.bitpix)) return false;
            } else if (key == "NAXIS") {
                if (!parse_int(val, info.naxis)) return false;
            } else if (key == "NAXIS1") {
                if (!parse_int(val, info.width)) return false;
            } else if (key == "NAXIS2") {
                if (!parse_int(val, info.height)) return false;
            } else if (key == "NAXIS3") {
                if (!parse_int(val, info.channels)) return false;
            } else if (key == "BSCALE") {
                if (!parse_double(val, info.bscale)) return false;
            } else if (key == "BZERO") {
                if (!parse_double(val, info.bzero)) return false;
            }
        }
    }

    if (!found_end || !simple_true) return false;
    if (info.naxis < 2 || info.naxis > 3 || info.width <= 0 || info.height <= 0 ||
        info.width > 32768 || info.height > 32768) {
        return false;
    }
    if (info.naxis == 2) info.channels = 1;
    if (info.channels != 1 && info.channels != 3) return false;
    if (info.bitpix != 8 && info.bitpix != 16 && info.bitpix != 32 && info.bitpix != -32 && info.bitpix != -64) {
        return false;
    }
    if (out_info) *out_info = info;
    return true;
}

bool ImageFilter::TryParseAliasPixHeader(const uint8_t* buf, size_t size, int* out_width, int* out_height,
                                          int* out_bpp) {
    if (!buf || size < 10) return false;
    const auto read_u16_be = [](const uint8_t* p) -> uint16_t {
        return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8U) | static_cast<uint16_t>(p[1]));
    };
    const int width = static_cast<int>(read_u16_be(buf + 0));
    const int height = static_cast<int>(read_u16_be(buf + 2));
    const int bpp = static_cast<int>(read_u16_be(buf + 8));
    if (width <= 0 || height <= 0 || (bpp != 24 && bpp != 8)) return false;
    const uint64_t total_pixels = static_cast<uint64_t>(width) * static_cast<uint64_t>(height);
    if (total_pixels > 64ULL * 1024ULL * 1024ULL) return false;
    if (out_width) *out_width = width;
    if (out_height) *out_height = height;
    if (out_bpp) *out_bpp = bpp;
    return true;
}

static uint32_t ReadU32Be(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24U) | (static_cast<uint32_t>(p[1]) << 16U) |
           (static_cast<uint32_t>(p[2]) << 8U) | static_cast<uint32_t>(p[3]);
}

ImageDimension ImageFilter::ProbeBufferDimensions(const uint8_t* buf, size_t bytes) {
    ImageDimension dim;
    if (!buf || bytes < 10) {
        return dim;
    }

    // PNG: 89 50 4E 47 0D 0A 1A 0A -> IHDR width/height at offsets 16..23
    if (bytes >= 24 && buf[0] == 0x89 && buf[1] == 'P' && buf[2] == 'N' && buf[3] == 'G') {
        const uint32_t w_u = (static_cast<uint32_t>(buf[16]) << 24U) |
                             (static_cast<uint32_t>(buf[17]) << 16U) |
                             (static_cast<uint32_t>(buf[18]) << 8U) |
                             static_cast<uint32_t>(buf[19]);
        const uint32_t h_u = (static_cast<uint32_t>(buf[20]) << 24U) |
                             (static_cast<uint32_t>(buf[21]) << 16U) |
                             (static_cast<uint32_t>(buf[22]) << 8U) |
                             static_cast<uint32_t>(buf[23]);
        dim.width = (w_u <= static_cast<uint32_t>(INT32_MAX)) ? static_cast<int>(w_u) : 0;
        dim.height = (h_u <= static_cast<uint32_t>(INT32_MAX)) ? static_cast<int>(h_u) : 0;
        dim.valid = (dim.width > 0 && dim.height > 0);
        return dim;
    }

    // BMP: 'BM'
    if (bytes >= 26 && buf[0] == 'B' && buf[1] == 'M') {
        const uint32_t w_u = static_cast<uint32_t>(buf[18]) |
                             (static_cast<uint32_t>(buf[19]) << 8U) |
                             (static_cast<uint32_t>(buf[20]) << 16U) |
                             (static_cast<uint32_t>(buf[21]) << 24U);
        const uint32_t h_raw_u = static_cast<uint32_t>(buf[22]) |
                                 (static_cast<uint32_t>(buf[23]) << 8U) |
                                 (static_cast<uint32_t>(buf[24]) << 16U) |
                                 (static_cast<uint32_t>(buf[25]) << 24U);
        dim.width = (w_u <= static_cast<uint32_t>(INT32_MAX)) ? static_cast<int>(w_u) : 0;
        const int32_t raw_h = static_cast<int32_t>(h_raw_u);
        dim.height = (raw_h == INT32_MIN) ? 0 : std::abs(raw_h);
        dim.valid = (dim.width > 0 && dim.height > 0);
        return dim;
    }

    // Headerless DIB (BITMAPINFOHEADER / V2 / V3 / V4 / V5)
    if (TryParseHeaderlessDib(buf, bytes, &dim.width, &dim.height)) {
        dim.valid = (dim.width > 0 && dim.height > 0);
        return dim;
    }

    // FITS ("SIMPLE  =")
    FitsHeaderInfo fits_info;
    if (TryParseFitsHeader(buf, bytes, &fits_info)) {
        dim.width = fits_info.width;
        dim.height = fits_info.height;
        dim.valid = (dim.width > 0 && dim.height > 0);
        return dim;
    }

    // JPEG 2000 JP2 container: locate "jp2h" -> "ihdr" box (height@+0..3, width@+4..7 BE)
    if (bytes >= 32 && buf[0] == 0x00 && buf[1] == 0x00 && buf[2] == 0x00 && buf[3] == 0x0C &&
        buf[4] == 'j' && buf[5] == 'P' && buf[6] == ' ' && buf[7] == ' ' &&
        buf[8] == 0x0D && buf[9] == 0x0A && buf[10] == 0x87 && buf[11] == 0x0A) {
        size_t pos = 0;
        const size_t limit = (std::min<size_t>)(bytes, 4096);
        for (int box_idx = 0; box_idx < 32 && pos + 8 <= limit; ++box_idx) {
            const uint32_t lbox = ReadU32Be(buf + pos);
            const uint8_t* tbox = buf + pos + 4;
            if (lbox < 8) break;
            if (tbox[0] == 'j' && tbox[1] == 'p' && tbox[2] == '2' && tbox[3] == 'h') {
                size_t sub = pos + 8;
                const size_t jp2h_end = (lbox <= limit - pos) ? (pos + lbox) : limit;
                while (sub + 8 <= jp2h_end) {
                    const uint32_t slen = ReadU32Be(buf + sub);
                    const uint8_t* stype = buf + sub + 4;
                    if (slen < 8) break;
                    if (stype[0] == 'i' && stype[1] == 'h' && stype[2] == 'd' && stype[3] == 'r') {
                        if (sub + 16 <= jp2h_end) {
                            const uint32_t h_u = ReadU32Be(buf + sub + 8);
                            const uint32_t w_u = ReadU32Be(buf + sub + 12);
                            dim.width = (w_u <= static_cast<uint32_t>(INT32_MAX)) ? static_cast<int>(w_u) : 0;
                            dim.height = (h_u <= static_cast<uint32_t>(INT32_MAX)) ? static_cast<int>(h_u) : 0;
                            dim.valid = (dim.width > 0 && dim.height > 0);
                        }
                        return dim;
                    }
                    if (slen > jp2h_end - sub) break;
                    sub += slen;
                }
                break;
            }
            if (lbox > limit - pos) break;
            pos += lbox;
        }
    }

    // JPEG 2000 raw J2K codestream: SOC (FF 4F) + SIZ (FF 51)
    if (bytes >= 24 && buf[0] == 0xFF && buf[1] == 0x4F && buf[2] == 0xFF && buf[3] == 0x51) {
        const uint32_t xsiz = ReadU32Be(buf + 8);
        const uint32_t ysiz = ReadU32Be(buf + 12);
        const uint32_t xosiz = ReadU32Be(buf + 16);
        const uint32_t yosiz = ReadU32Be(buf + 20);
        if (xsiz > xosiz && ysiz > yosiz) {
            const uint32_t w_u = xsiz - xosiz;
            const uint32_t h_u = ysiz - yosiz;
            dim.width = (w_u <= static_cast<uint32_t>(INT32_MAX)) ? static_cast<int>(w_u) : 0;
            dim.height = (h_u <= static_cast<uint32_t>(INT32_MAX)) ? static_cast<int>(h_u) : 0;
            dim.valid = (dim.width > 0 && dim.height > 0);
            return dim;
        }
    }

    // GIF: GIF87a / GIF89a
    if (bytes >= 10 && buf[0] == 'G' && buf[1] == 'I' && buf[2] == 'F') {
        dim.width = buf[6] | (buf[7] << 8);
        dim.height = buf[8] | (buf[9] << 8);
        dim.valid = (dim.width > 0 && dim.height > 0);
        return dim;
    }

    // WebP: RIFF .... WEBP
    if (bytes >= 30 && buf[0] == 'R' && buf[1] == 'I' && buf[2] == 'F' && buf[3] == 'F' &&
        buf[8] == 'W' && buf[9] == 'E' && buf[10] == 'B' && buf[11] == 'P') {
        if (buf[12] == 'V' && buf[13] == 'P' && buf[14] == '8' && buf[15] == ' ') {
            dim.width = (buf[26] | (buf[27] << 8)) & 0x3FFF;
            dim.height = (buf[28] | (buf[29] << 8)) & 0x3FFF;
            dim.valid = (dim.width > 0 && dim.height > 0);
            return dim;
        }
        if (buf[12] == 'V' && buf[13] == 'P' && buf[14] == '8' && buf[15] == 'L' && bytes >= 25) {
            const uint32_t b0 = buf[21], b1 = buf[22], b2 = buf[23], b3 = buf[24];
            dim.width = static_cast<int>(1U + (((b1 & 0x3FU) << 8U) | b0));
            dim.height = static_cast<int>(1U + (((b3 & 0x0FU) << 10U) | (b2 << 2U) | ((b1 & 0xC0U) >> 6U)));
            dim.valid = (dim.width > 0 && dim.height > 0);
            return dim;
        }
        if (buf[12] == 'V' && buf[13] == 'P' && buf[14] == '8' && buf[15] == 'X' && bytes >= 30) {
            dim.width = 1 + (buf[24] | (buf[25] << 8) | (buf[26] << 16));
            dim.height = 1 + (buf[27] | (buf[28] << 8) | (buf[29] << 16));
            dim.valid = (dim.width > 0 && dim.height > 0);
            return dim;
        }
    }

    // JPEG: scan SOF markers
    if (bytes >= 4 && buf[0] == 0xFF && buf[1] == 0xD8) {
        size_t offset = 2;
        while (offset + 4 <= bytes) {
            if (buf[offset] != 0xFF) {
                ++offset;
                continue;
            }
            const uint8_t marker = buf[offset + 1];
            if (marker == 0xFF || marker == 0x00) {
                ++offset;
                continue;
            }
            if (marker == 0xD9 || marker == 0xDA) {
                break;
            }
            const uint16_t seg_len = static_cast<uint16_t>((buf[offset + 2] << 8) | buf[offset + 3]);
            if ((marker >= 0xC0 && marker <= 0xC3) || (marker >= 0xC5 && marker <= 0xC7) ||
                (marker >= 0xC9 && marker <= 0xCB) || (marker >= 0xCD && marker <= 0xCF)) {
                if (offset + 9 <= bytes) {
                    dim.height = (buf[offset + 5] << 8) | buf[offset + 6];
                    dim.width = (buf[offset + 7] << 8) | buf[offset + 8];
                    dim.valid = (dim.width > 0 && dim.height > 0);
                    return dim;
                }
                break;
            }
            if (seg_len < 2) {
                break;
            }
            offset += 2 + seg_len;
        }
    }

    return dim;
}

} // namespace ocr
} // namespace doctotext_enh
