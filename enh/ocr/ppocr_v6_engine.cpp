#include "ppocr_v6_engine.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <climits>
#include <cmath>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <numeric>
#include <sstream>
#include <stdexcept>
#include <unordered_set>
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_GIF
#define STBI_NO_STDIO
#include "stb_image.h"

#include "image_filter.h"

namespace doctotext_enh {
namespace ocr {

namespace {

bool IsJpegHeader(const uint8_t* buf, size_t size) {
    return buf && size >= 3 && buf[0] == 0xFF && buf[1] == 0xD8 && buf[2] == 0xFF;
}

bool IsTiffHeader(const uint8_t* buf, size_t size) {
    if (!buf || size < 4) return false;
    return (buf[0] == 'I' && buf[1] == 'I' && buf[2] == 0x2A && buf[3] == 0x00) ||
           (buf[0] == 'M' && buf[1] == 'M' && buf[2] == 0x00 && buf[3] == 0x2A);
}

bool IsGifHeader(const uint8_t* buf, size_t size) {
    if (!buf || size < 6) return false;
    return buf[0] == 'G' && buf[1] == 'I' && buf[2] == 'F' &&
           buf[3] == '8' && (buf[4] == '7' || buf[4] == '9') && buf[5] == 'a';
}

bool IsFitsHeader(const uint8_t* buf, size_t size) {
    return buf && size >= 9 && std::memcmp(buf, "SIMPLE  =", 9) == 0;
}

cv::Mat DecodeFitsFromMemory(const uint8_t* buf, size_t size) {
    FitsHeaderInfo info;
    if (!ImageFilter::TryParseFitsHeader(buf, size, &info)) {
        return cv::Mat();
    }
    const uint64_t plane_pixels = static_cast<uint64_t>(info.width) * static_cast<uint64_t>(info.height);
    if (plane_pixels > 64ULL * 1024ULL * 1024ULL) {
        return cv::Mat();
    }
    const size_t elem_bytes = static_cast<size_t>(std::abs(info.bitpix) / 8);
    const uint64_t needed_bytes = plane_pixels * static_cast<uint64_t>(info.channels) * static_cast<uint64_t>(elem_bytes);
    if (info.data_offset > size || needed_bytes > size - info.data_offset) {
        return cv::Mat();
    }

    const auto read_u16_be = [](const uint8_t* p) -> uint16_t {
        return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8U) | static_cast<uint16_t>(p[1]));
    };
    const auto read_u32_be = [](const uint8_t* p) -> uint32_t {
        return (static_cast<uint32_t>(p[0]) << 24U) | (static_cast<uint32_t>(p[1]) << 16U) |
               (static_cast<uint32_t>(p[2]) << 8U) | static_cast<uint32_t>(p[3]);
    };
    const auto read_u64_be = [&](const uint8_t* p) -> uint64_t {
        return (static_cast<uint64_t>(read_u32_be(p)) << 32U) | static_cast<uint64_t>(read_u32_be(p + 4));
    };

    const uint8_t* data = buf + info.data_offset;
    std::vector<cv::Mat> bgr_planes(static_cast<size_t>(info.channels));
    if (info.bitpix == 8 && info.bscale == 1.0 && info.bzero == 0.0) {
        for (int c = 0; c < info.channels; ++c) {
            cv::Mat plane(info.height, info.width, CV_8U);
            if (!plane.isContinuous()) return cv::Mat();
            const uint8_t* src = data + static_cast<size_t>(c) * plane_pixels;
            std::memcpy(plane.data, src, static_cast<size_t>(plane_pixels));
            const int dst_idx = (info.channels == 3) ? (2 - c) : 0;
            bgr_planes[static_cast<size_t>(dst_idx)] = std::move(plane);
        }
    } else {
        for (int c = 0; c < info.channels; ++c) {
            cv::Mat fplane(info.height, info.width, CV_64F);
            if (!fplane.isContinuous()) return cv::Mat();
            const uint8_t* src = data + static_cast<size_t>(c) * plane_pixels * elem_bytes;
            double* dst = reinterpret_cast<double*>(fplane.data);
            for (uint64_t i = 0; i < plane_pixels; ++i) {
                const uint8_t* p = src + i * elem_bytes;
                double raw_v = 0.0;
                if (info.bitpix == 8) {
                    raw_v = static_cast<double>(p[0]);
                } else if (info.bitpix == 16) {
                    raw_v = static_cast<double>(static_cast<int16_t>(read_u16_be(p)));
                } else if (info.bitpix == 32) {
                    raw_v = static_cast<double>(static_cast<int32_t>(read_u32_be(p)));
                } else if (info.bitpix == -32) {
                    const uint32_t bits = read_u32_be(p);
                    float fv = 0.0f;
                    std::memcpy(&fv, &bits, sizeof(fv));
                    raw_v = std::isfinite(fv) ? static_cast<double>(fv) : 0.0;
                } else {
                    const uint64_t bits = read_u64_be(p);
                    double dv = 0.0;
                    std::memcpy(&dv, &bits, sizeof(dv));
                    raw_v = std::isfinite(dv) ? dv : 0.0;
                }
                const double scaled = raw_v * info.bscale + info.bzero;
                dst[i] = std::isfinite(scaled) ? scaled : 0.0;
            }
            cv::Mat norm_u8;
            cv::normalize(fplane, norm_u8, 0.0, 255.0, cv::NORM_MINMAX, CV_8U);
            const int dst_idx = (info.channels == 3) ? (2 - c) : 0;
            bgr_planes[static_cast<size_t>(dst_idx)] = std::move(norm_u8);
        }
    }

    cv::Mat assembled;
    if (info.channels == 1) {
        cv::cvtColor(bgr_planes[0], assembled, cv::COLOR_GRAY2BGR);
    } else {
        cv::merge(bgr_planes, assembled);
    }
    cv::Mat flipped;
    cv::flip(assembled, flipped, 0);
    return flipped;
}

cv::Mat DecodeAliasPixFromMemory(const uint8_t* buf, size_t size) {
    int width = 0;
    int height = 0;
    int bpp = 0;
    if (!ImageFilter::TryParseAliasPixHeader(buf, size, &width, &height, &bpp)) {
        return cv::Mat();
    }
    const uint64_t total_pixels = static_cast<uint64_t>(width) * static_cast<uint64_t>(height);
    const size_t px_bytes = (bpp == 24) ? 3U : 1U;
    cv::Mat img(height, width, (bpp == 24) ? CV_8UC3 : CV_8UC1);
    if (!img.isContinuous()) {
        return cv::Mat();
    }
    uint8_t* dst = img.data;
    uint64_t written = 0;
    size_t pos = 10;

    while (pos < size && written < total_pixels) {
        const uint8_t run = buf[pos++];
        if (run == 0 || px_bytes > size - pos || run > total_pixels - written) {
            return cv::Mat();
        }
        if (px_bytes == 3) {
            const uint8_t b = buf[pos];
            const uint8_t g = buf[pos + 1];
            const uint8_t r = buf[pos + 2];
            for (uint8_t k = 0; k < run; ++k) {
                const size_t idx = static_cast<size_t>(written + k) * 3U;
                dst[idx + 0] = b;
                dst[idx + 1] = g;
                dst[idx + 2] = r;
            }
        } else {
            std::memset(dst + written, buf[pos], run);
        }
        pos += px_bytes;
        written += run;
    }

    if (written != total_pixels) {
        return cv::Mat();
    }
    if (bpp == 8) {
        cv::Mat bgr;
        cv::cvtColor(img, bgr, cv::COLOR_GRAY2BGR);
        return bgr;
    }
    return img;
}

bool TryWrapHeaderlessDibAsBmp(const uint8_t* buf, size_t size, std::vector<uint8_t>& out_bmp) {
    if (!buf || size < 40 || size > static_cast<size_t>(INT_MAX) - 14) {
        return false;
    }
    uint64_t off_bits_u64 = 0;
    if (!ImageFilter::TryParseHeaderlessDib(buf, size, nullptr, nullptr, &off_bits_u64)) {
        return false;
    }
    const uint32_t bi_size = static_cast<uint32_t>(buf[0]) | (static_cast<uint32_t>(buf[1]) << 8U) |
                             (static_cast<uint32_t>(buf[2]) << 16U) | (static_cast<uint32_t>(buf[3]) << 24U);
    const uint64_t total_size_u64 = 14ULL + size;
    if (size < static_cast<size_t>(bi_size) || off_bits_u64 > total_size_u64 ||
        total_size_u64 > static_cast<uint64_t>(UINT32_MAX)) {
        return false;
    }

    out_bmp.resize(static_cast<size_t>(total_size_u64));
    out_bmp[0] = 'B';
    out_bmp[1] = 'M';
    const auto write_u32 = [](uint8_t* p, uint32_t v) {
        p[0] = static_cast<uint8_t>(v & 0xFFU);
        p[1] = static_cast<uint8_t>((v >> 8U) & 0xFFU);
        p[2] = static_cast<uint8_t>((v >> 16U) & 0xFFU);
        p[3] = static_cast<uint8_t>((v >> 24U) & 0xFFU);
    };
    write_u32(out_bmp.data() + 2, static_cast<uint32_t>(total_size_u64));
    write_u32(out_bmp.data() + 6, 0U);
    write_u32(out_bmp.data() + 10, static_cast<uint32_t>(off_bits_u64));
    std::memcpy(out_bmp.data() + 14, buf, size);
    return true;
}

std::vector<cv::Mat> DecodeGifKeyframesWithStb(const uint8_t* buf, size_t size) {
    std::vector<cv::Mat> keyframes;
    if (!buf || size == 0 || size > static_cast<size_t>(INT_MAX)) {
        return keyframes;
    }

    int* raw_delays = nullptr;
    int w = 0;
    int h = 0;
    int frames = 0;
    int comp = 0;
    std::unique_ptr<stbi_uc, decltype(&stbi_image_free)> pixels(
        stbi_load_gif_from_memory(buf, static_cast<int>(size), &raw_delays, &w, &h, &frames, &comp, 4),
        &stbi_image_free);
    std::unique_ptr<int, decltype(&stbi_image_free)> delays(raw_delays, &stbi_image_free);

    if (!pixels || w <= 0 || h <= 0 || frames <= 0) {
        int sw = 0;
        int sh = 0;
        int scomp = 0;
        std::unique_ptr<stbi_uc, decltype(&stbi_image_free)> single(
            stbi_load_from_memory(buf, static_cast<int>(size), &sw, &sh, &scomp, 4),
            &stbi_image_free);
        if (single && sw > 0 && sh > 0) {
            cv::Mat rgba(sh, sw, CV_8UC4, single.get());
            cv::Mat bgra;
            cv::cvtColor(rgba, bgra, cv::COLOR_RGBA2BGRA);
            keyframes.push_back(std::move(bgra));
        }
        return keyframes;
    }

    if (frames == 1) {
        cv::Mat rgba(h, w, CV_8UC4, pixels.get());
        cv::Mat bgra;
        cv::cvtColor(rgba, bgra, cv::COLOR_RGBA2BGRA);
        keyframes.push_back(std::move(bgra));
        return keyframes;
    }

    constexpr size_t kMaxGifKeyframes = 12;
    constexpr double kKeyframeDiffThreshold = 2.0;
    constexpr int kStrongDiffMinDelta = 10;
    constexpr int kStrongDiffMinCells = 20;
    const size_t frame_bytes = static_cast<size_t>(w) * static_cast<size_t>(h) * 4;
    const int stride = (frames > 48) ? std::max(1, frames / 24) : 1;

    auto make_thumb = [](const cv::Mat& bgra) -> cv::Mat {
        cv::Mat bgr = ImageFilter::NormalizeToBgr(bgra);
        cv::Mat gray;
        cv::cvtColor(bgr, gray, cv::COLOR_BGR2GRAY);
        cv::Mat thumb;
        cv::resize(gray, thumb, cv::Size(64, 64), 0, 0, cv::INTER_AREA);
        return thumb;
    };

    auto is_significant_change = [&](const cv::Mat& a, const cv::Mat& b) -> bool {
        cv::Mat diff;
        cv::absdiff(a, b, diff);
        if (cv::mean(diff)[0] >= kKeyframeDiffThreshold) {
            return true;
        }
        return cv::countNonZero(diff >= kStrongDiffMinDelta) >= kStrongDiffMinCells;
    };

    cv::Mat prev_thumb;
    int last_sampled_idx = -1;
    stbi_uc* const raw_pixels = pixels.get();
    for (int f = 0; f < frames && keyframes.size() < kMaxGifKeyframes; f += stride) {
        cv::Mat rgba(h, w, CV_8UC4, raw_pixels + static_cast<size_t>(f) * frame_bytes);
        cv::Mat bgra;
        cv::cvtColor(rgba, bgra, cv::COLOR_RGBA2BGRA);
        cv::Mat thumb = make_thumb(bgra);
        last_sampled_idx = f;
        if (prev_thumb.empty() || is_significant_change(thumb, prev_thumb)) {
            prev_thumb = thumb;
            keyframes.push_back(std::move(bgra));
        }
    }
    if (stride > 1 && last_sampled_idx < frames - 1 && keyframes.size() < kMaxGifKeyframes) {
        cv::Mat rgba(h, w, CV_8UC4, raw_pixels + static_cast<size_t>(frames - 1) * frame_bytes);
        cv::Mat bgra;
        cv::cvtColor(rgba, bgra, cv::COLOR_RGBA2BGRA);
        cv::Mat thumb = make_thumb(bgra);
        if (is_significant_change(thumb, prev_thumb)) {
            keyframes.push_back(std::move(bgra));
        }
    }
    return keyframes;
}

struct BoxEntry {
    size_t idx = 0;
    float left = 0.0f;
    float right = 0.0f;
    float top = 0.0f;
    float bottom = 0.0f;
    float line_h = 0.0f;
};

std::vector<std::vector<BoxEntry>> ClusterEntriesIntoRows(std::vector<BoxEntry> entries) {
    std::vector<std::vector<BoxEntry>> rows;
    if (entries.empty()) return rows;
    std::sort(entries.begin(), entries.end(), [](const BoxEntry& a, const BoxEntry& b) {
        if (a.top != b.top) return a.top < b.top;
        return a.left < b.left;
    });
    for (const auto& entry : entries) {
        if (rows.empty()) {
            rows.push_back({entry});
            continue;
        }
        constexpr float kMinRowVerticalOverlapRatio = 0.45f;
        constexpr float kMaxRowHorizontalOverlapRatio = 0.30f;
        const auto& anchor = rows.back().front();
        const float overlap = std::min(anchor.bottom, entry.bottom) - std::max(anchor.top, entry.top);
        const float min_h = std::max(1.0f, std::min(anchor.bottom - anchor.top, entry.bottom - entry.top));
        const float x_overlap = std::min(anchor.right, entry.right) - std::max(anchor.left, entry.left);
        const float min_w = std::max(1.0f, std::min(anchor.right - anchor.left, entry.right - entry.left));
        if (x_overlap <= kMaxRowHorizontalOverlapRatio * min_w && overlap >= kMinRowVerticalOverlapRatio * min_h) {
            rows.back().push_back(entry);
        } else {
            rows.push_back({entry});
        }
    }
    return rows;
}

float ComputeMedianHeight(const std::vector<BoxEntry>& entries) {
    if (entries.empty()) return 12.0f;
    std::vector<float> heights;
    heights.reserve(entries.size());
    for (const auto& e : entries) {
        const float h = (e.line_h > 0.0f) ? e.line_h : (e.bottom - e.top);
        heights.push_back(std::max(1.0f, h));
    }
    const auto mid = static_cast<std::ptrdiff_t>(heights.size() / 2);
    std::nth_element(heights.begin(), heights.begin() + mid, heights.end());
    return heights[heights.size() / 2];
}

struct BoxAabb {
    float left = 0.0f;
    float right = 0.0f;
    float top = 0.0f;
    float bottom = 0.0f;
    float width() const { return std::max(0.0f, right - left); }
    float height() const { return std::max(1.0f, bottom - top); }
};

BoxAabb ComputeBoxAabb(const OcrBox& b) {
    BoxAabb aabb;
    if (b.points.empty()) return aabb;
    aabb.left = b.points[0].x;
    aabb.right = aabb.left;
    aabb.top = b.points[0].y;
    aabb.bottom = aabb.top;
    for (const auto& pt : b.points) {
        aabb.left = std::min(aabb.left, pt.x);
        aabb.right = std::max(aabb.right, pt.x);
        aabb.top = std::min(aabb.top, pt.y);
        aabb.bottom = std::max(aabb.bottom, pt.y);
    }
    return aabb;
}

std::vector<size_t> TopLongestBoxIndices(const std::vector<OcrBox>& boxes, size_t max_k) {
    std::vector<size_t> by_len(boxes.size());
    std::iota(by_len.begin(), by_len.end(), 0);
    std::sort(by_len.begin(), by_len.end(), [&](size_t a, size_t b) {
        const BoxAabb ba = ComputeBoxAabb(boxes[a]);
        const BoxAabb bb = ComputeBoxAabb(boxes[b]);
        return std::max(ba.width(), ba.height()) > std::max(bb.width(), bb.height());
    });
    if (by_len.size() > max_k) {
        by_len.resize(max_k);
    }
    return by_len;
}

bool ValidateColumnSplit(const std::vector<std::vector<BoxEntry>>& cols, float median_h, float reg_w) {
    if (cols.size() < 2 || cols.size() > 3) return false;
    bool has_wide_prose_col = false;
    size_t total_boxes = 0;
    for (const auto& col : cols) {
        total_boxes += col.size();
        const auto col_rows = ClusterEntriesIntoRows(col);
        if (col_rows.size() < 3) return false;
        const float avg_boxes_per_row = static_cast<float>(col.size()) / static_cast<float>(col_rows.size());
        if (avg_boxes_per_row >= 2.2f) return false;

        float col_min_x = col[0].left;
        float col_max_x = col[0].right;
        std::vector<float> widths;
        widths.reserve(col.size());
        for (const auto& e : col) {
            col_min_x = std::min(col_min_x, e.left);
            col_max_x = std::max(col_max_x, e.right);
            widths.push_back(e.right - e.left);
        }
        const auto w_mid = static_cast<std::ptrdiff_t>(widths.size() / 2);
        std::nth_element(widths.begin(), widths.begin() + w_mid, widths.end());
        const float med_w = widths[widths.size() / 2];
        if ((col_max_x - col_min_x) >= 0.28f * reg_w || med_w >= 4.5f * median_h) {
            has_wide_prose_col = true;
        }
    }
    return has_wide_prose_col && total_boxes >= 6;
}

std::vector<std::vector<BoxEntry>> TryCleanXSplit(std::vector<BoxEntry> entries, float median_h, float reg_w) {
    if (entries.size() < 6) return {};
    std::sort(entries.begin(), entries.end(), [](const BoxEntry& a, const BoxEntry& b) {
        if (a.left != b.left) return a.left < b.left;
        return a.top < b.top;
    });
    const float gutter_thresh = std::max(1.2f * median_h, 0.02f * reg_w);
    std::vector<std::vector<BoxEntry>> cols;
    cols.push_back({entries[0]});
    float cur_max_right = entries[0].right;
    for (size_t i = 1; i < entries.size(); ++i) {
        if (entries[i].left - cur_max_right >= gutter_thresh) {
            cols.push_back({entries[i]});
        } else {
            cols.back().push_back(entries[i]);
        }
        cur_max_right = std::max(cur_max_right, entries[i].right);
    }
    if (ValidateColumnSplit(cols, median_h, reg_w)) {
        return cols;
    }
    // If 1-2 stray margin/background fragments create extra splits alongside >=2 major columns,
    // fold tiny fragments (<3 rows, <=2 boxes) into their adjacent major column and re-validate.
    if (cols.size() >= 3 && cols.size() <= 4) {
        std::vector<std::vector<BoxEntry>> merged;
        for (size_t ci = 0; ci < cols.size(); ++ci) {
            const bool is_tiny = (cols[ci].size() <= 2 && ClusterEntriesIntoRows(cols[ci]).size() < 3);
            if (is_tiny && !merged.empty()) {
                merged.back().insert(merged.back().end(), cols[ci].begin(), cols[ci].end());
            } else if (is_tiny && merged.empty() && ci + 1 < cols.size()) {
                cols[ci + 1].insert(cols[ci + 1].end(), cols[ci].begin(), cols[ci].end());
            } else {
                merged.push_back(std::move(cols[ci]));
            }
        }
        if (merged.size() >= 2 && ValidateColumnSplit(merged, median_h, reg_w)) {
            return merged;
        }
    }
    return {};
}

void SortRegionReadingOrder(std::vector<BoxEntry>& region,
                            std::vector<BoxEntry>& ordered,
                            std::vector<size_t>& row_ids,
                            size_t& next_row_id,
                            int depth,
                            bool skip_column_split) {
    if (region.empty()) return;
    if (region.size() == 1 || depth >= 12) {
        auto rows = ClusterEntriesIntoRows(std::move(region));
        for (auto& row : rows) {
            std::sort(row.begin(), row.end(), [](const BoxEntry& a, const BoxEntry& b) {
                return a.left < b.left;
            });
            const size_t rid = next_row_id++;
            for (const auto& item : row) {
                ordered.push_back(item);
                row_ids.push_back(rid);
            }
        }
        return;
    }

    auto provisional_rows = ClusterEntriesIntoRows(region);
    if (provisional_rows.size() <= 1) {
        auto& row = provisional_rows[0];
        std::sort(row.begin(), row.end(), [](const BoxEntry& a, const BoxEntry& b) {
            return a.left < b.left;
        });
        const size_t rid = next_row_id++;
        for (const auto& item : row) {
            ordered.push_back(item);
            row_ids.push_back(rid);
        }
        return;
    }

    float reg_left = region[0].left;
    float reg_right = region[0].right;
    for (const auto& e : region) {
        reg_left = std::min(reg_left, e.left);
        reg_right = std::max(reg_right, e.right);
    }
    const float reg_w = std::max(1.0f, reg_right - reg_left);
    const float median_h = ComputeMedianHeight(region);

    // 1. Clean vertical column gutter split (e.g., 2-column / 3-column prose layout).
    if (!skip_column_split) {
        auto x_cols = TryCleanXSplit(region, median_h, reg_w);
        if (!x_cols.empty()) {
            for (auto& col : x_cols) {
                SortRegionReadingOrder(col, ordered, row_ids, next_row_id, depth + 1, skip_column_split);
            }
            return;
        }
    }

    // 2. If a few spanning headers/footers/page-numbers cross a dominant vertical gutter,
    //    peel Y-strips around them using a 1D crossing-count sweep and re-try X-split on
    //    consecutive non-crossing Y-blocks (accepted only if at least one block X-splits cleanly).
    if (!skip_column_split && region.size() >= 7) {
        std::vector<float> x_coords;
        x_coords.reserve(region.size() * 2);
        const float min_cand_x = reg_left + 0.15f * reg_w;
        const float max_cand_x = reg_right - 0.15f * reg_w;
        for (const auto& e : region) {
            if (e.left >= min_cand_x && e.left <= max_cand_x) x_coords.push_back(e.left);
            if (e.right >= min_cand_x && e.right <= max_cand_x) x_coords.push_back(e.right);
        }
        std::sort(x_coords.begin(), x_coords.end());
        x_coords.erase(std::unique(x_coords.begin(), x_coords.end()), x_coords.end());

        const size_t max_allowed_cross = std::max<size_t>(2, region.size() / 4);
        const float gutter_thresh = std::max(1.0f * median_h, 0.015f * reg_w);
        size_t best_cross = SIZE_MAX;
        float best_gap = -1.0f;
        float best_gx = 0.0f;

        for (size_t i = 0; i + 1 < x_coords.size(); ++i) {
            if (x_coords[i + 1] - x_coords[i] < 1.0f) continue;
            const float gx = 0.5f * (x_coords[i] + x_coords[i + 1]);
            size_t cross_cnt = 0;
            float max_l_right = reg_left;
            float min_r_left = reg_right;
            size_t left_cnt = 0;
            size_t right_cnt = 0;
            for (const auto& e : region) {
                if (e.left < gx && e.right > gx) {
                    ++cross_cnt;
                } else if (e.right <= gx) {
                    max_l_right = std::max(max_l_right, e.right);
                    ++left_cnt;
                } else {
                    min_r_left = std::min(min_r_left, e.left);
                    ++right_cnt;
                }
            }
            if (cross_cnt == 0 || cross_cnt > max_allowed_cross || left_cnt < 3 || right_cnt < 3) {
                continue;
            }
            const float gap = min_r_left - max_l_right;
            if (gap < gutter_thresh) {
                continue;
            }
            if (cross_cnt < best_cross || (cross_cnt == best_cross && gap > best_gap)) {
                best_cross = cross_cnt;
                best_gap = gap;
                best_gx = gx;
            }
        }

        if (best_cross != SIZE_MAX) {
            std::vector<BoxEntry> top_sorted = region;
            std::sort(top_sorted.begin(), top_sorted.end(), [](const BoxEntry& a, const BoxEntry& b) {
                if (a.top != b.top) return a.top < b.top;
                return a.left < b.left;
            });
            std::vector<std::vector<BoxEntry>> y_strips;
            std::vector<bool> strip_crosses;
            float cur_max_b = top_sorted[0].bottom;
            y_strips.push_back({top_sorted[0]});
            strip_crosses.push_back(top_sorted[0].left < best_gx && top_sorted[0].right > best_gx);
            for (size_t i = 1; i < top_sorted.size(); ++i) {
                const bool cross = (top_sorted[i].left < best_gx && top_sorted[i].right > best_gx);
                if (top_sorted[i].top > cur_max_b) {
                    y_strips.push_back({top_sorted[i]});
                    strip_crosses.push_back(cross);
                } else {
                    y_strips.back().push_back(top_sorted[i]);
                    if (cross) strip_crosses.back() = true;
                }
                cur_max_b = std::max(cur_max_b, top_sorted[i].bottom);
            }
            if (y_strips.size() >= 4) {
                std::vector<std::vector<BoxEntry>> y_blocks;
                for (size_t s = 0; s < y_strips.size(); ++s) {
                    if (y_blocks.empty() || strip_crosses[s] || strip_crosses[s - 1]) {
                        y_blocks.push_back(std::move(y_strips[s]));
                    } else {
                        y_blocks.back().insert(y_blocks.back().end(),
                                               std::make_move_iterator(y_strips[s].begin()),
                                               std::make_move_iterator(y_strips[s].end()));
                    }
                }
                bool any_block_x_splits = false;
                for (const auto& blk : y_blocks) {
                    if (blk.size() < 6) continue;
                    float bl = blk[0].left, br = blk[0].right;
                    for (const auto& e : blk) {
                        bl = std::min(bl, e.left);
                        br = std::max(br, e.right);
                    }
                    if (!TryCleanXSplit(blk, ComputeMedianHeight(blk), std::max(1.0f, br - bl)).empty()) {
                        any_block_x_splits = true;
                        break;
                    }
                }
                if (y_blocks.size() >= 2 && any_block_x_splits) {
                    for (auto& blk : y_blocks) {
                        SortRegionReadingOrder(blk, ordered, row_ids, next_row_id, depth + 1, skip_column_split);
                    }
                    return;
                }
            }
        }
    }

    // 3. Fallback: cluster into visual rows top-to-bottom, left-to-right within each row.
    for (auto& row : provisional_rows) {
        std::sort(row.begin(), row.end(), [](const BoxEntry& a, const BoxEntry& b) {
            return a.left < b.left;
        });
        const size_t rid = next_row_id++;
        for (const auto& item : row) {
            ordered.push_back(item);
            row_ids.push_back(rid);
        }
    }
}

double EstimateSkewDeg(const std::vector<OcrBox>& boxes,
                       double min_width_px = 35.0,
                       double min_aspect = 2.0,
                       size_t* out_sample_count = nullptr,
                       double* out_iqr_deg = nullptr) {
    constexpr double kRadToDeg = 180.0 / 3.14159265358979323846;
    std::vector<double> angles;
    angles.reserve(boxes.size());
    for (const auto& b : boxes) {
        if (b.points.size() < 4) continue;
        const double dx = static_cast<double>(b.points[1].x - b.points[0].x);
        const double dy = static_cast<double>(b.points[1].y - b.points[0].y);
        const double w = std::hypot(dx, dy);
        const double h = std::hypot(static_cast<double>(b.points[2].x - b.points[0].x),
                                    static_cast<double>(b.points[2].y - b.points[0].y));
        if (w >= h * min_aspect && w >= min_width_px) {
            angles.push_back(std::atan2(dy, dx) * kRadToDeg);
        }
    }
    if (out_sample_count) *out_sample_count = angles.size();
    if (angles.size() < 2) {
        if (out_iqr_deg) *out_iqr_deg = 0.0;
        return 0.0;
    }
    std::sort(angles.begin(), angles.end());
    if (out_iqr_deg) {
        *out_iqr_deg = angles[(angles.size() * 3) / 4] - angles[angles.size() / 4];
    }
    return angles[angles.size() / 2];
}

std::vector<size_t> SortBoxesReadingOrder(std::vector<OcrBox>& boxes, bool skip_column_split = false) {
    if (boxes.empty()) return {};

    std::vector<BoxEntry> entries;
    entries.reserve(boxes.size());
    double sum_cx = 0.0;
    for (size_t i = 0; i < boxes.size(); ++i) {
        if (boxes[i].points.size() < 4) continue;
        const BoxAabb aabb = ComputeBoxAabb(boxes[i]);
        // DetectTextBoxes stores points in Z-order: [0]=TL, [1]=TR, [2]=BL, [3]=BR.
        const float h_left = std::hypot(boxes[i].points[2].x - boxes[i].points[0].x,
                                        boxes[i].points[2].y - boxes[i].points[0].y);
        const float h_right = std::hypot(boxes[i].points[3].x - boxes[i].points[1].x,
                                         boxes[i].points[3].y - boxes[i].points[1].y);
        const float oriented_h = std::max(1.0f, 0.5f * (h_left + h_right));
        const float true_h = std::min(aabb.bottom - aabb.top, oriented_h);
        entries.push_back({i, aabb.left, aabb.right, aabb.top, aabb.bottom, true_h});
        sum_cx += 0.5 * static_cast<double>(aabb.left + aabb.right);
    }

    // Coordinate-only micro-skew row alignment compensation using longer boxes (>=90px, width>=3*height)
    // so short 0-deg quantized boxes do not mask a uniform 0.5..2.0 deg card/scan tilt.
    constexpr double kMicroSkewMinWidthPx = 90.0;
    constexpr double kMicroSkewMinAspect = 3.0;
    constexpr size_t kMinMicroSkewSamples = 5;
    constexpr double kMinMicroSkewDeg = 0.5;
    constexpr double kMaxMicroSkewDeg = 2.0;
    constexpr double kMaxMicroSkewIqrDeg = 0.8;
    constexpr double kDegToRad = 3.14159265358979323846 / 180.0;
    size_t skew_cnt = 0;
    double skew_iqr = 0.0;
    const double skew_deg = EstimateSkewDeg(boxes, kMicroSkewMinWidthPx, kMicroSkewMinAspect, &skew_cnt, &skew_iqr);
    if (!entries.empty() && skew_cnt >= kMinMicroSkewSamples &&
        std::abs(skew_deg) >= kMinMicroSkewDeg && std::abs(skew_deg) < kMaxMicroSkewDeg &&
        skew_iqr <= kMaxMicroSkewIqrDeg) {
        const float mean_cx = static_cast<float>(sum_cx / static_cast<double>(entries.size()));
        const float slope = static_cast<float>(std::tan(skew_deg * kDegToRad));
        for (auto& e : entries) {
            const float cx = 0.5f * (e.left + e.right);
            const float dy = -slope * (cx - mean_cx);
            e.top += dy;
            e.bottom += dy;
        }
    }

    std::vector<BoxEntry> ordered;
    ordered.reserve(entries.size());
    std::vector<size_t> row_ids;
    row_ids.reserve(entries.size());
    size_t next_row_id = 0;
    SortRegionReadingOrder(entries, ordered, row_ids, next_row_id, 0, skip_column_split);

    std::vector<OcrBox> sorted_boxes;
    sorted_boxes.reserve(ordered.size());
    for (const auto& item : ordered) {
        sorted_boxes.push_back(std::move(boxes[item.idx]));
    }
    boxes = std::move(sorted_boxes);
    return row_ids;
}

std::string ToUpperAscii(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    return s;
}

cv::Mat ConvertColorOrder(const cv::Mat& bgr, const std::string& order) {
    if (ToUpperAscii(order) == "RGB") {
        cv::Mat rgb;
        cv::cvtColor(bgr, rgb, cv::COLOR_BGR2RGB);
        return rgb;
    }
    return bgr;
}

void AppendRecognizedResult(const OcrResult& page_res, OcrResult& merged) {
    if (!page_res.success) return;
    merged.det_ms += page_res.det_ms;
    merged.rec_ms += page_res.rec_ms;
    merged.total_ms += page_res.total_ms;
    for (const auto& line : page_res.lines) {
        merged.lines.push_back(line);
    }
    if (!page_res.full_text.empty()) {
        if (!merged.full_text.empty()) merged.full_text += "\n";
        merged.full_text += page_res.full_text;
    }
}

std::string TrimAsciiSpaces(const std::string& s) {
    size_t start = 0;
    while (start < s.size() && (s[start] == ' ' || s[start] == '\t' || s[start] == '\r')) {
        ++start;
    }
    size_t end = s.size();
    while (end > start && (s[end - 1] == ' ' || s[end - 1] == '\t' || s[end - 1] == '\r')) {
        --end;
    }
    return s.substr(start, end - start);
}

void AppendRecognizedResultDedup(const OcrResult& frame_res,
                                 std::unordered_set<std::string>& seen_rows,
                                 std::unordered_set<std::string>& seen_lines,
                                 OcrResult& merged) {
    merged.det_ms += frame_res.det_ms;
    merged.rec_ms += frame_res.rec_ms;
    merged.total_ms += frame_res.total_ms;
    if (!frame_res.success || frame_res.filtered) return;

    for (const auto& line : frame_res.lines) {
        const std::string key = TrimAsciiSpaces(line.text);
        if (!key.empty() && seen_lines.insert(key).second) {
            merged.lines.push_back(line);
        }
    }

    std::istringstream iss(frame_res.full_text);
    std::string row;
    while (std::getline(iss, row)) {
        const std::string key = TrimAsciiSpaces(row);
        if (key.empty()) continue;
        if (seen_rows.insert(key).second) {
            if (!merged.full_text.empty()) merged.full_text += "\n";
            merged.full_text += row;
        }
    }
}

cv::Mat RotateArbitraryWhite(const cv::Mat& src, double ccw_deg) {
    if (src.empty() || std::abs(ccw_deg) < 1e-3) return src.clone();
    const cv::Point2f center(static_cast<float>(src.cols) * 0.5f, static_cast<float>(src.rows) * 0.5f);
    cv::Mat M = cv::getRotationMatrix2D(center, ccw_deg, 1.0);
    const cv::Rect2f bbox = cv::RotatedRect(cv::Point2f(), src.size(), static_cast<float>(ccw_deg)).boundingRect2f();
    M.at<double>(0, 2) += bbox.width * 0.5 - src.cols * 0.5;
    M.at<double>(1, 2) += bbox.height * 0.5 - src.rows * 0.5;
    cv::Mat dst;
    cv::warpAffine(src, dst, M, bbox.size(), cv::INTER_CUBIC, cv::BORDER_CONSTANT, cv::Scalar(255, 255, 255));
    return dst;
}

cv::Mat Rotate90Step(const cv::Mat& src, int cw_deg) {
    if (src.empty()) return src.clone();
    const int d = ((cw_deg % 360) + 360) % 360;
    cv::Mat out;
    if (d == 0) return src.clone();
    if (d == 90) cv::rotate(src, out, cv::ROTATE_90_CLOCKWISE);
    else if (d == 180) cv::rotate(src, out, cv::ROTATE_180);
    else if (d == 270) cv::rotate(src, out, cv::ROTATE_90_COUNTERCLOCKWISE);
    return out;
}

std::vector<cv::Rect> DetectWiredTableCells(const cv::Mat& bgr) {
    std::vector<cv::Rect> cells;
    if (bgr.empty() || bgr.cols < 120 || bgr.rows < 80) return cells;

    cv::Mat gray;
    if (bgr.channels() == 3 || bgr.channels() == 4) {
        const int code = (bgr.channels() == 3) ? cv::COLOR_BGR2GRAY : cv::COLOR_BGRA2GRAY;
        cv::cvtColor(bgr, gray, code);
    } else {
        gray = bgr;
    }

    // Combine adaptive local threshold with local-maxima contrast mask so thin light-gray borders
    // adjacent to dark text do not vanish.
    cv::Mat dark_adapt;
    cv::adaptiveThreshold(gray, dark_adapt, 255, cv::ADAPTIVE_THRESH_MEAN_C, cv::THRESH_BINARY_INV, 15, 5);
    cv::Mat bg_dil;
    cv::dilate(gray, bg_dil, cv::getStructuringElement(cv::MORPH_RECT, cv::Size(9, 9)));
    cv::Mat dark_contrast;
    cv::absdiff(bg_dil, gray, dark_contrast);
    cv::threshold(dark_contrast, dark_contrast, 10, 255, cv::THRESH_BINARY);
    cv::Mat dark = dark_adapt | dark_contrast;

    // Slight directional dilation tolerates 1-3 deg tilt and anti-aliased thin lines before 1D opening.
    cv::Mat h_dark;
    cv::Mat v_dark;
    cv::dilate(dark, h_dark, cv::getStructuringElement(cv::MORPH_RECT, cv::Size(1, 3)));
    cv::dilate(dark, v_dark, cv::getStructuringElement(cv::MORPH_RECT, cv::Size(3, 1)));

    const int h_len = std::max(28, bgr.cols / 16);
    const int v_len = std::max(22, bgr.rows / 12);
    cv::Mat horiz;
    cv::Mat vert;
    cv::morphologyEx(h_dark, horiz, cv::MORPH_OPEN, cv::getStructuringElement(cv::MORPH_RECT, cv::Size(h_len, 1)));
    cv::morphologyEx(v_dark, vert, cv::MORPH_OPEN, cv::getStructuringElement(cv::MORPH_RECT, cv::Size(1, v_len)));

    if (cv::countNonZero(horiz) < bgr.cols || cv::countNonZero(vert) < bgr.rows) {
        return cells;
    }

    cv::dilate(horiz, horiz, cv::getStructuringElement(cv::MORPH_RECT, cv::Size(7, 1)));
    cv::dilate(vert, vert, cv::getStructuringElement(cv::MORPH_RECT, cv::Size(1, 7)));

    cv::Mat grid = horiz | vert;
    std::vector<cv::Point> nz_pts;
    cv::findNonZero(grid, nz_pts);
    if (!nz_pts.empty()) {
        const cv::Rect gb = cv::boundingRect(nz_pts);
        const int edge_tol_x = std::max(8, bgr.cols / 40);
        const int edge_tol_y = std::max(16, bgr.rows / 25);
        if (gb.x <= edge_tol_x && gb.x + gb.width >= bgr.cols - edge_tol_x &&
            gb.y <= edge_tol_y && gb.y + gb.height >= bgr.rows - edge_tol_y) {
            cv::rectangle(grid, cv::Rect(0, 0, bgr.cols, bgr.rows), cv::Scalar(255), 2);
        }
    }

    cv::Mat inv_grid = 255 - grid;
    std::vector<std::vector<cv::Point>> contours;
    std::vector<cv::Vec4i> hierarchy;
    cv::findContours(inv_grid, contours, hierarchy, cv::RETR_CCOMP, cv::CHAIN_APPROX_SIMPLE);

    std::vector<cv::Rect> candidates;
    for (size_t i = 0; i < contours.size(); ++i) {
        const cv::Rect r = cv::boundingRect(contours[i]);
        if (r.width < 16 || r.height < 10) continue;
        if (r.width > bgr.cols * 0.92 && r.height > bgr.rows * 0.92) continue;
        const double area = cv::contourArea(contours[i]);
        if (area < 0.78 * static_cast<double>(r.width) * static_cast<double>(r.height)) continue;
        candidates.push_back(r);
    }

    // Drop outer container frames enclosing >= 2 smaller leaf cells, and huge non-cell canvas panels
    // (e.g. a screenshot photo box) when normal smaller table cells coexist.
    constexpr double kHugePanelMinHeightRatio = 0.55;
    constexpr double kHugePanelMinWidthRatio = 0.50;
    constexpr double kSmallCellAreaDivisor = 8.0;
    constexpr int kMinSmallCellsForHugePanelDrop = 4;
    cells.reserve(candidates.size());
    for (size_t i = 0; i < candidates.size(); ++i) {
        int children = 0;
        int much_smaller_cells = 0;
        const double parent_area = static_cast<double>(candidates[i].area());
        const bool is_huge_panel =
            (candidates[i].height > bgr.rows * kHugePanelMinHeightRatio) ||
            (candidates[i].width > bgr.cols * kHugePanelMinWidthRatio);
        for (size_t j = 0; j < candidates.size(); ++j) {
            if (i == j) continue;
            const double child_area = static_cast<double>(candidates[j].area());
            if (child_area < 0.7 * parent_area &&
                static_cast<double>((candidates[i] & candidates[j]).area()) >= 0.9 * child_area) {
                ++children;
            }
            if (is_huge_panel && child_area * kSmallCellAreaDivisor < parent_area) {
                ++much_smaller_cells;
            }
            if (children >= 2 || (is_huge_panel && much_smaller_cells >= kMinSmallCellsForHugePanelDrop)) {
                break;
            }
        }
        if (children < 2 && !(is_huge_panel && much_smaller_cells >= kMinSmallCellsForHugePanelDrop)) {
            cells.push_back(candidates[i]);
        }
    }
    return cells;
}

std::string FormatWiredTableOutput(const std::vector<cv::Rect>& raw_cells, const std::vector<OcrLine>& lines) {
    if (raw_cells.size() < 4 || lines.empty()) return "";

    struct CellBox {
        cv::Rect rect;
        std::vector<size_t> line_indices;
    };
    std::vector<CellBox> boxes(raw_cells.size());
    for (size_t i = 0; i < raw_cells.size(); ++i) {
        boxes[i].rect = raw_cells[i];
    }

    std::vector<size_t> orphan_indices;
    size_t inside_cnt = 0;
    for (size_t li = 0; li < lines.size(); ++li) {
        const auto& pts = lines[li].box.points;
        if (pts.size() < 4) continue;
        float cx = 0.0f, cy = 0.0f;
        for (const auto& p : pts) {
            cx += p.x;
            cy += p.y;
        }
        cx /= static_cast<float>(pts.size());
        cy /= static_cast<float>(pts.size());
        constexpr float kMinCellLineCoverageRatio = 0.55f;
        const cv::Point2i cpt(static_cast<int>(std::round(cx)), static_cast<int>(std::round(cy)));
        const BoxAabb lb = ComputeBoxAabb(lines[li].box);
        const float line_area = std::max(1.0f, lb.width()) * std::max(1.0f, lb.height());

        int best_ci = -1;
        int best_area = INT_MAX;
        for (size_t ci = 0; ci < boxes.size(); ++ci) {
            const cv::Rect& cell_rect = boxes[ci].rect;
            if (!cell_rect.contains(cpt)) continue;
            const float ix0 = std::max(lb.left, static_cast<float>(cell_rect.x));
            const float iy0 = std::max(lb.top, static_cast<float>(cell_rect.y));
            const float ix1 = std::min(lb.right, static_cast<float>(cell_rect.x + cell_rect.width));
            const float iy1 = std::min(lb.bottom, static_cast<float>(cell_rect.y + cell_rect.height));
            const float inter_area = std::max(0.0f, ix1 - ix0) * std::max(0.0f, iy1 - iy0);
            if (inter_area < kMinCellLineCoverageRatio * line_area) continue;
            const int area = cell_rect.area();
            if (area < best_area) {
                best_area = area;
                best_ci = static_cast<int>(ci);
            }
        }
        if (best_ci >= 0) {
            boxes[static_cast<size_t>(best_ci)].line_indices.push_back(li);
            ++inside_cnt;
        } else {
            orphan_indices.push_back(li);
        }
    }

    size_t non_empty_cells = 0;
    for (const auto& b : boxes) {
        if (!b.line_indices.empty()) ++non_empty_cells;
    }
    if (non_empty_cells < 4 || inside_cnt < 4) {
        return "";
    }

    std::vector<CellBox*> active;
    active.reserve(non_empty_cells);
    for (auto& b : boxes) {
        if (!b.line_indices.empty()) active.push_back(&b);
    }
    std::sort(active.begin(), active.end(), [](const CellBox* a, const CellBox* b) {
        if (a->rect.y != b->rect.y) return a->rect.y < b->rect.y;
        return a->rect.x < b->rect.x;
    });

    std::vector<std::vector<CellBox*>> table_rows;
    for (CellBox* c : active) {
        if (table_rows.empty()) {
            table_rows.push_back({c});
            continue;
        }
        const cv::Rect& anchor = table_rows.back().front()->rect;
        const int overlap =
            std::min(anchor.y + anchor.height, c->rect.y + c->rect.height) - std::max(anchor.y, c->rect.y);
        const int min_h = std::max(1, std::min(anchor.height, c->rect.height));
        if (static_cast<float>(overlap) >= 0.45f * static_cast<float>(min_h)) {
            table_rows.back().push_back(c);
        } else {
            table_rows.push_back({c});
        }
    }

    auto line_y = [&](size_t li) -> float {
        return lines[li].box.points.empty() ? 0.0f : lines[li].box.points[0].y;
    };
    auto line_x = [&](size_t li) -> float {
        return lines[li].box.points.empty() ? 0.0f : lines[li].box.points[0].x;
    };
    auto cluster_lines_into_rows = [&](std::vector<size_t>& indices, float y_thresh) {
        std::sort(indices.begin(), indices.end(), [&](size_t i1, size_t i2) {
            const float y1 = line_y(i1), y2 = line_y(i2);
            if (y1 != y2) return y1 < y2;
            return line_x(i1) < line_x(i2);
        });
        std::vector<std::vector<size_t>> rows;
        for (size_t idx : indices) {
            if (rows.empty() || std::abs(line_y(idx) - line_y(rows.back().front())) > y_thresh) {
                rows.push_back({idx});
            } else {
                rows.back().push_back(idx);
            }
        }
        for (auto& row : rows) {
            std::sort(row.begin(), row.end(), [&](size_t i1, size_t i2) {
                return line_x(i1) < line_x(i2);
            });
        }
        return rows;
    };

    struct OutputBlock {
        float y = 0.0f;
        float sub_y = 0.0f;
        std::string text;
    };
    std::vector<OutputBlock> blocks;
    blocks.reserve(table_rows.size() + orphan_indices.size());

    for (auto& r : table_rows) {
        std::sort(r.begin(), r.end(), [](const CellBox* a, const CellBox* b) {
            return a->rect.x < b->rect.x;
        });
        OutputBlock blk;
        blk.y = static_cast<float>(r.front()->rect.y);
        for (CellBox* cell : r) {
            auto idxs = cell->line_indices;
            const auto cell_rows = cluster_lines_into_rows(idxs, 8.0f);
            std::string cell_txt;
            for (const auto& crow : cell_rows) {
                for (size_t idx : crow) {
                    if (!cell_txt.empty()) cell_txt += " ";
                    cell_txt += lines[idx].text;
                }
            }
            if (!cell_txt.empty()) {
                if (!blk.text.empty()) blk.text += "\t";
                blk.text += cell_txt;
            }
        }
        if (!blk.text.empty()) {
            blocks.push_back(std::move(blk));
        }
    }

    // Group any non-table lines (e.g. titles/captions/side panels outside table borders) into visual rows
    if (!orphan_indices.empty()) {
        int table_min_x = INT_MAX;
        int table_max_x = INT_MIN;
        int table_min_y = INT_MAX;
        int table_max_y = INT_MIN;
        for (const CellBox* c : active) {
            table_min_x = std::min(table_min_x, c->rect.x);
            table_max_x = std::max(table_max_x, c->rect.x + c->rect.width);
            table_min_y = std::min(table_min_y, c->rect.y);
            table_max_y = std::max(table_max_y, c->rect.y + c->rect.height);
        }

        const auto orphan_rows = cluster_lines_into_rows(orphan_indices, 12.0f);
        for (const auto& orow : orphan_rows) {
            const BoxAabb first_ab = ComputeBoxAabb(lines[orow.front()].box);
            float orow_min_x = first_ab.left;
            float orow_max_x = first_ab.right;
            for (size_t k = 1; k < orow.size(); ++k) {
                const BoxAabb ab = ComputeBoxAabb(lines[orow[k]].box);
                orow_min_x = std::min(orow_min_x, ab.left);
                orow_max_x = std::max(orow_max_x, ab.right);
            }
            OutputBlock blk;
            const float ry = line_y(orow.front());
            const bool overlaps_table_y =
                (ry >= static_cast<float>(table_min_y) - 20.0f && ry <= static_cast<float>(table_max_y) + 20.0f);
            if (overlaps_table_y && orow_max_x <= static_cast<float>(table_min_x) - 20.0f) {
                blk.y = static_cast<float>(table_min_y) - 1.0f;
                blk.sub_y = ry;
            } else if (overlaps_table_y && orow_min_x >= static_cast<float>(table_max_x) + 20.0f) {
                blk.y = static_cast<float>(table_max_y) + 1.0f;
                blk.sub_y = ry;
            } else {
                blk.y = ry;
            }
            for (size_t idx : orow) {
                if (!blk.text.empty()) blk.text += " ";
                blk.text += lines[idx].text;
            }
            if (!blk.text.empty()) {
                blocks.push_back(std::move(blk));
            }
        }
        std::stable_sort(blocks.begin(), blocks.end(), [](const OutputBlock& a, const OutputBlock& b) {
            if (a.y != b.y) return a.y < b.y;
            return a.sub_y < b.sub_y;
        });
    }

    std::string out;
    for (const auto& blk : blocks) {
        if (!out.empty()) out += "\n";
        out += blk.text;
    }
    return out;
}

size_t CountUtf8Codepoints(const std::string& text) {
    size_t n = 0;
    for (unsigned char c : text) {
        if ((c & 0xC0U) != 0x80U) {
            ++n;
        }
    }
    return n;
}

// Re-emit borderless multi-column tabular layouts with proportional leading spaces when rows
// align to a common table margin and wrapped/right-aligned lines sit far to the right.
std::string FormatTabularAlignedText(const std::vector<OcrLine>& lines,
                                     const std::vector<size_t>& line_row_ids) {
    if (lines.empty() || lines.size() != line_row_ids.size()) {
        return "";
    }

    struct VisualRow {
        std::vector<size_t> idxs;
        float first_left = 0.0f;
        size_t col_tabs = 0;
    };

    std::vector<VisualRow> rows;
    std::vector<float> lefts;
    std::vector<float> char_widths;
    size_t tab_rows = 0;
    size_t multi_col_rows = 0;

    for (size_t i = 0; i < lines.size(); ++i) {
        const BoxAabb aabb = ComputeBoxAabb(lines[i].box);
        if (rows.empty() || line_row_ids[i] != line_row_ids[rows.back().idxs.back()]) {
            rows.push_back({{i}, aabb.left, 0});
            lefts.push_back(aabb.left);
        } else {
            auto& row = rows.back();
            const BoxAabb prev_aabb = ComputeBoxAabb(lines[row.idxs.back()].box);
            const float min_h = std::min(prev_aabb.height(), aabb.height());
            if (aabb.left - prev_aabb.right > 1.8f * min_h) {
                ++row.col_tabs;
                if (row.col_tabs == 1) ++tab_rows;
                if (row.col_tabs == 2) ++multi_col_rows;
            }
            row.idxs.push_back(i);
        }

        const size_t codepoints = CountUtf8Codepoints(lines[i].text);
        if (codepoints >= 3 && aabb.width() > 0.0f) {
            char_widths.push_back(aabb.width() / static_cast<float>(codepoints));
        }
    }

    // Require >= 2 rows with >= 3 columns (col_tabs >= 2) so genuine multi-column tables keep
    // alignment spaces while 2-column tickets/cards (e.g. train tickets) avoid spurious padding.
    if (rows.size() < 6 || tab_rows < 4 || tab_rows * 2 < rows.size() || multi_col_rows < 2 || char_widths.empty()) {
        return "";
    }

    std::sort(lefts.begin(), lefts.end());
    const float base_left = lefts[lefts.size() / 6];
    const auto cw_mid = static_cast<std::ptrdiff_t>(char_widths.size() / 2);
    std::nth_element(char_widths.begin(), char_widths.begin() + cw_mid, char_widths.end());
    const float char_w = std::max(4.0f, char_widths[char_widths.size() / 2]);

    std::string out;
    for (const auto& row : rows) {
        if (!out.empty()) out += "\n";
        if (row.first_left - base_left >= 2.0f * char_w) {
            const int spaces = std::min(120, static_cast<int>(std::round((row.first_left - base_left) / char_w)));
            out.append(static_cast<size_t>(spaces), ' ');
        }
        for (size_t k = 0; k < row.idxs.size(); ++k) {
            const size_t li = row.idxs[k];
            if (k > 0) {
                const BoxAabb prev_aabb = ComputeBoxAabb(lines[row.idxs[k - 1]].box);
                const BoxAabb cur_aabb = ComputeBoxAabb(lines[li].box);
                const float min_h = std::min(prev_aabb.height(), cur_aabb.height());
                out += (cur_aabb.left - prev_aabb.right > 1.8f * min_h) ? "\t" : " ";
            }
            out += lines[li].text;
        }
    }
    return out;
}

bool ParseBoolOpt(const std::string& val) {
    std::string low = val;
    std::transform(low.begin(), low.end(), low.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return low == "1" || low == "true" || low == "yes" || low == "on";
}

bool HasNonAsciiUtf8(const std::string& s) {
    for (unsigned char ch : s) {
        if (ch >= 0x80) return true;
    }
    return false;
}

bool HasAsciiLower(const std::string& s) {
    for (unsigned char ch : s) {
        if (ch >= 'a' && ch <= 'z') return true;
    }
    return false;
}

bool HasAsciiUpper(const std::string& s) {
    for (unsigned char ch : s) {
        if (ch >= 'A' && ch <= 'Z') return true;
    }
    return false;
}

bool HasAsciiDigit(const std::string& s) {
    for (unsigned char ch : s) {
        if (std::isdigit(ch) != 0) return true;
    }
    return false;
}

std::vector<cv::Rect> DetectRedStampBoxes(const cv::Mat& bgr) {
    std::vector<cv::Rect> boxes;
    if (bgr.empty() || bgr.channels() < 3 || bgr.cols < 120 || bgr.rows < 120) {
        return boxes;
    }
    cv::Mat red_mask(bgr.rows, bgr.cols, CV_8UC1, cv::Scalar(0));
    for (int y = 0; y < bgr.rows; ++y) {
        const cv::Vec3b* src = bgr.ptr<cv::Vec3b>(y);
        uchar* dst = red_mask.ptr<uchar>(y);
        for (int x = 0; x < bgr.cols; ++x) {
            const int r = src[x][2];
            const int max_bg = std::max(src[x][0], src[x][1]);
            // Saturated crimson stamp ink (excludes warm wood desks and pale pink watermarks).
            if (r >= 110 && static_cast<float>(r) > 1.45f * static_cast<float>(max_bg)) {
                dst[x] = 255;
            }
        }
    }
    const int min_len = std::max(24, std::min(bgr.cols, bgr.rows) / 14);
    cv::Mat horiz, vert;
    cv::morphologyEx(red_mask, horiz, cv::MORPH_OPEN, cv::getStructuringElement(cv::MORPH_RECT, cv::Size(min_len, 1)));
    cv::morphologyEx(red_mask, vert, cv::MORPH_OPEN, cv::getStructuringElement(cv::MORPH_RECT, cv::Size(1, min_len)));
    if (cv::countNonZero(horiz) < min_len * 2 || cv::countNonZero(vert) < min_len * 2) {
        return boxes;
    }
    cv::Mat grid = horiz | vert;
    cv::dilate(grid, grid, cv::getStructuringElement(cv::MORPH_RECT, cv::Size(7, 7)));
    std::vector<std::vector<cv::Point>> contours;
    cv::findContours(grid, contours, cv::RETR_EXTERNAL, cv::CHAIN_APPROX_SIMPLE);
    for (const auto& cnt : contours) {
        const cv::Rect r = cv::boundingRect(cnt);
        if (r.width >= 50 && r.height >= 50 &&
            r.width < static_cast<int>(bgr.cols * 0.45) &&
            r.height < static_cast<int>(bgr.rows * 0.45)) {
            boxes.push_back(r);
        }
    }
    return boxes;
}

bool SplitSubLabelPrefix(const std::string& raw, std::string& out_sub, std::string& out_tail) {
    const std::string s = TrimAsciiSpaces(raw);
    if (s.empty() || HasAsciiDigit(s)) return false;

    size_t split_pos = 0;
    while (split_pos < s.size() && static_cast<unsigned char>(s[split_pos]) < 0x80) {
        ++split_pos;
    }
    if (split_pos == 0) return false;
    const std::string prefix = TrimAsciiSpaces(s.substr(0, split_pos));
    if (prefix.empty()) return false;
    const bool looks_like_sub = HasAsciiLower(prefix) || prefix == "M&F";
    if (!looks_like_sub) return false;

    out_sub = prefix;
    out_tail = TrimAsciiSpaces(s.substr(split_pos));
    return true;
}

bool IsBilingualHeaderCell(const std::string& s) {
    if (s.size() > 44 || !HasNonAsciiUtf8(s) || !HasAsciiUpper(s) || HasAsciiLower(s)) {
        return false;
    }
    int consec_digits = 0;
    for (unsigned char ch : s) {
        if (std::isdigit(ch) != 0) {
            if (++consec_digits >= 4) return false;
        } else {
            consec_digits = 0;
        }
    }
    return true;
}

struct CardCell {
    float left = 0.0f;
    float right = 0.0f;
    float top = 0.0f;
    float bottom = 0.0f;
    std::string text;
};

struct CardRow {
    std::vector<CardCell> cells;
    float top = 0.0f;
    float bottom = 0.0f;
    bool is_special_block = false;
};

struct CardSealNote {
    float y = 0.0f;
    std::string text;
};

std::vector<CardSealNote> IsolateRedSealBlocks(const cv::Mat& norm_bgr,
                                               const std::vector<OcrLine>& lines,
                                               const std::vector<size_t>& line_row_ids,
                                               std::vector<bool>& consumed) {
    std::vector<CardSealNote> seal_notes;
    const auto red_boxes = DetectRedStampBoxes(norm_bgr);
    for (const auto& rb : red_boxes) {
        std::vector<size_t> inside;
        for (size_t li = 0; li < lines.size(); ++li) {
            if (consumed[li]) continue;
            const BoxAabb ab = ComputeBoxAabb(lines[li].box);
            const cv::Point2i cpt(static_cast<int>(std::round(0.5f * (ab.left + ab.right))),
                                  static_cast<int>(std::round(0.5f * (ab.top + ab.bottom))));
            if (rb.contains(cpt)) {
                inside.push_back(li);
            }
        }
        if (inside.size() < 2) continue;

        std::vector<size_t> row_set;
        for (size_t li : inside) {
            if (std::find(row_set.begin(), row_set.end(), line_row_ids[li]) == row_set.end()) {
                row_set.push_back(line_row_ids[li]);
            }
        }
        if (row_set.size() < 2) continue;

        bool has_outside_neighbor = false;
        for (size_t li = 0; li < lines.size(); ++li) {
            if (consumed[li] || std::find(inside.begin(), inside.end(), li) != inside.end()) continue;
            const BoxAabb ab = ComputeBoxAabb(lines[li].box);
            if (ab.bottom >= static_cast<float>(rb.y) - 20.0f &&
                ab.top <= static_cast<float>(rb.y + rb.height) + 20.0f) {
                has_outside_neighbor = true;
                break;
            }
        }
        if (!has_outside_neighbor) continue;

        bool has_cjk = false;
        bool has_upper_ascii = false;
        for (size_t li : inside) {
            if (HasNonAsciiUtf8(lines[li].text)) has_cjk = true;
            if (HasAsciiUpper(lines[li].text)) has_upper_ascii = true;
        }
        // Only treat pure-CJK enclosed blocks (e.g. driving license authority seal) as stamps;
        // skip ASCII field frames (e.g. boarding pass "GATE / G11") or noisy Latin emblem fragments.
        if (!has_cjk || has_upper_ascii) continue;

        std::string seal_txt = "[签章] ";
        float min_y = ComputeBoxAabb(lines[inside.front()].box).top;
        for (size_t li : inside) {
            consumed[li] = true;
            seal_txt += lines[li].text;
            min_y = std::min(min_y, ComputeBoxAabb(lines[li].box).top);
        }
        seal_notes.push_back({min_y - 1.0f, std::move(seal_txt)});
    }
    return seal_notes;
}

std::string ExtractPortraitNote(const std::vector<OcrLine>& lines,
                                float img_w,
                                float med_h,
                                std::vector<bool>& consumed) {
    std::vector<size_t> portrait_indices;
    for (size_t li = 0; li < lines.size(); ++li) {
        if (consumed[li]) continue;
        if (lines[li].text.find("照片") == std::string::npos &&
            lines[li].text.find("免冠") == std::string::npos) {
            continue;
        }
        const BoxAabb anchor = ComputeBoxAabb(lines[li].box);
        if (anchor.left < 0.58f * img_w || anchor.width() > 0.28f * img_w) continue;
        for (size_t lj = 0; lj < lines.size(); ++lj) {
            if (consumed[lj]) continue;
            const BoxAabb ab = ComputeBoxAabb(lines[lj].box);
            if (ab.left >= anchor.left - 45.0f && ab.right <= anchor.right + 45.0f &&
                ab.width() <= 0.28f * img_w && !HasAsciiDigit(lines[lj].text) &&
                HasNonAsciiUtf8(lines[lj].text) && CountUtf8Codepoints(lines[lj].text) <= 6 &&
                std::abs(ab.top - anchor.top) <= 3.0f * med_h) {
                portrait_indices.push_back(lj);
            }
        }
        break;
    }
    if (portrait_indices.empty()) return "";

    std::sort(portrait_indices.begin(), portrait_indices.end());
    portrait_indices.erase(std::unique(portrait_indices.begin(), portrait_indices.end()), portrait_indices.end());
    std::string portrait_note = "[照片区]";
    for (size_t idx : portrait_indices) {
        consumed[idx] = true;
        portrait_note += " " + lines[idx].text;
    }
    return portrait_note;
}

void AttachSubLabelToLabel(std::string& lbl_txt, const std::string& sub_txt) {
    // If OCR fused CJK label and trailing ASCII/digits (e.g. "有效起始日期2009-02-10"),
    // insert "(Valid From)" right after the CJK label prefix before trailing digits/spaces.
    size_t pos = 0;
    while (pos < lbl_txt.size() && static_cast<unsigned char>(lbl_txt[pos]) >= 0x80) {
        ++pos;
    }
    const bool has_trailing_digits =
        (pos > 0 && pos < lbl_txt.size() &&
         std::any_of(lbl_txt.begin() + static_cast<std::ptrdiff_t>(pos), lbl_txt.end(),
                     [](unsigned char ch) { return std::isdigit(ch) != 0; }));
    if (has_trailing_digits) {
        const std::string tail = TrimAsciiSpaces(lbl_txt.substr(pos));
        lbl_txt.replace(pos, lbl_txt.size() - pos, "(" + sub_txt + ") " + tail);
    } else {
        lbl_txt += "(" + sub_txt + ")";
    }
}

void FoldBilingualSubLabels(std::vector<CardRow>& rows, float img_w, float med_h) {
    for (size_t r = 0; r + 1 < rows.size(); ++r) {
        if (rows[r].is_special_block || rows[r + 1].is_special_block) continue;
        if (rows[r + 1].top - rows[r].bottom > 0.90f * med_h) continue;

        auto& upper = rows[r].cells;
        auto& lower = rows[r + 1].cells;
        std::vector<bool> drop_lower(lower.size(), false);
        bool any_folded = false;

        for (size_t ci = 0; ci < lower.size(); ++ci) {
            std::string sub_prefix, sub_tail;
            if (!SplitSubLabelPrefix(lower[ci].text, sub_prefix, sub_tail)) continue;
            const float sw = std::max(1.0f, lower[ci].right - lower[ci].left);

            int best_ui = -1;
            float best_ov = 0.0f;
            for (size_t ui = 0; ui < upper.size(); ++ui) {
                const std::string& utxt = upper[ui].text;
                const bool already_has_sub =
                    IsBilingualHeaderCell(utxt) || HasAsciiLower(utxt) ||
                    utxt.find('(') != std::string::npos || utxt.find("（") != std::string::npos;
                if (!HasNonAsciiUtf8(utxt) || already_has_sub) continue;

                const float lw = std::max(1.0f, upper[ui].right - upper[ui].left);
                const float ov = std::min(upper[ui].right, lower[ci].right) - std::max(upper[ui].left, lower[ci].left);
                if (ov >= 0.35f * std::min(sw, lw) && ov > best_ov) {
                    best_ov = ov;
                    best_ui = static_cast<int>(ui);
                }
            }
            if (best_ui < 0) continue;

            auto& target_cell = upper[static_cast<size_t>(best_ui)];
            AttachSubLabelToLabel(target_cell.text, sub_prefix);
            drop_lower[ci] = true;
            any_folded = true;
            if (!sub_tail.empty()) {
                target_cell.text += " " + sub_tail;
                target_cell.right = std::max(target_cell.right, lower[ci].right);
            } else if (ci + 1 < lower.size() && !drop_lower[ci + 1]) {
                std::string dummy_sub, dummy_tail;
                if (!SplitSubLabelPrefix(lower[ci + 1].text, dummy_sub, dummy_tail)) {
                    const float next_gap = lower[ci + 1].left - lower[ci].right;
                    const float limit_right = (static_cast<size_t>(best_ui) + 1 < upper.size())
                        ? upper[static_cast<size_t>(best_ui) + 1].left
                        : img_w;
                    if (next_gap <= 3.0f * med_h && lower[ci + 1].left < limit_right) {
                        target_cell.text += " " + lower[ci + 1].text;
                        target_cell.right = std::max(target_cell.right, lower[ci + 1].right);
                        drop_lower[ci + 1] = true;
                    }
                }
            }
        }
        if (any_folded) {
            std::vector<CardCell> kept;
            for (size_t ci = 0; ci < lower.size(); ++ci) {
                if (!drop_lower[ci]) kept.push_back(std::move(lower[ci]));
            }
            lower = std::move(kept);
        }
    }
    rows.erase(std::remove_if(rows.begin(), rows.end(), [](const CardRow& r) { return r.cells.empty(); }), rows.end());
}

void InsertSealNotesByY(std::vector<CardRow>& rows, const std::vector<CardSealNote>& seal_notes, float med_h) {
    // Linear scan preserves order even if un-deskewed raw BoxAabb::top values on slight tilt are non-monotonic.
    for (const auto& sn : seal_notes) {
        CardRow seal_row;
        seal_row.top = sn.y;
        seal_row.bottom = sn.y + med_h;
        seal_row.is_special_block = true;
        seal_row.cells.push_back({0.0f, 0.0f, sn.y, sn.y + med_h, sn.text});
        auto it = std::find_if(rows.begin(), rows.end(),
                               [&](const CardRow& r) { return r.top >= seal_row.top; });
        rows.insert(it, std::move(seal_row));
    }
}

void MergeCardRowTokens(std::vector<CardRow>& rows) {
    const bool card_has_multiple_rows = (rows.size() > 1);
    for (auto& row : rows) {
        if (row.is_special_block || row.cells.size() <= 1) continue;
        std::vector<CardCell> merged_cells;
        merged_cells.push_back(std::move(row.cells[0]));
        for (size_t ci = 1; ci < row.cells.size(); ++ci) {
            auto& prev = merged_cells.back();
            const float min_h = std::min(std::max(1.0f, prev.bottom - prev.top),
                                         std::max(1.0f, row.cells[ci].bottom - row.cells[ci].top));
            const bool starts_new_cjk_header =
                HasNonAsciiUtf8(row.cells[ci].text) &&
                static_cast<unsigned char>(row.cells[ci].text[0]) >= 0x80 &&
                IsBilingualHeaderCell(prev.text) &&
                (row.cells[ci].left - prev.right > 0.8f * min_h);
            const bool separate_bilingual_headers =
                IsBilingualHeaderCell(prev.text) && IsBilingualHeaderCell(row.cells[ci].text) &&
                (row.cells[ci].left - prev.right > 0.8f * min_h);
            if (!separate_bilingual_headers && !starts_new_cjk_header &&
                (!card_has_multiple_rows || row.cells[ci].left - prev.right <= 1.8f * min_h)) {
                prev.right = std::max(prev.right, row.cells[ci].right);
                prev.top = std::min(prev.top, row.cells[ci].top);
                prev.bottom = std::max(prev.bottom, row.cells[ci].bottom);
                prev.text += " " + row.cells[ci].text;
            } else {
                merged_cells.push_back(std::move(row.cells[ci]));
            }
        }
        row.cells = std::move(merged_cells);
    }
}

void JoinWrappedCjkContinuations(std::vector<CardRow>& rows, float img_w, float med_h) {
    for (size_t r = 0; r + 1 < rows.size();) {
        auto& cur = rows[r];
        auto& nxt = rows[r + 1];
        if (!cur.is_special_block && !nxt.is_special_block &&
            cur.cells.size() == 1 && nxt.cells.size() == 1 &&
            cur.cells[0].left <= 0.25f * img_w &&
            nxt.top - cur.bottom <= 1.2f * med_h &&
            nxt.cells[0].left >= cur.cells[0].left + 0.4f * med_h &&
            nxt.cells[0].left <= 0.45f * img_w &&
            HasNonAsciiUtf8(cur.cells[0].text) && HasNonAsciiUtf8(nxt.cells[0].text) &&
            !IsBilingualHeaderCell(cur.cells[0].text) && !IsBilingualHeaderCell(nxt.cells[0].text) &&
            nxt.cells[0].text.find("：") == std::string::npos &&
            nxt.cells[0].text.find(':') == std::string::npos) {
            cur.cells[0].text += nxt.cells[0].text;
            cur.cells[0].right = std::max(cur.cells[0].right, nxt.cells[0].right);
            cur.bottom = std::max(cur.bottom, nxt.bottom);
            rows.erase(rows.begin() + static_cast<std::ptrdiff_t>(r + 1));
        } else {
            ++r;
        }
    }
}

bool IsBilingualHeaderRow(const CardRow& r) {
    if (r.is_special_block || r.cells.size() < 2) return false;
    size_t hdr_cnt = 0;
    for (const auto& c : r.cells) {
        if (IsBilingualHeaderCell(c.text)) ++hdr_cnt;
    }
    return hdr_cnt >= 2;
}

bool TryFormatStackedHeaderPair(const std::vector<CardRow>& rows,
                                size_t r,
                                float med_h,
                                std::string& out_line,
                                size_t& out_next_r) {
    if (!IsBilingualHeaderRow(rows[r]) || r + 1 >= rows.size() ||
        rows[r + 1].is_special_block || IsBilingualHeaderRow(rows[r + 1]) ||
        rows[r + 1].top - rows[r].bottom > 2.2f * med_h) {
        return false;
    }

    const auto& hdrs = rows[r].cells;
    std::vector<std::string> vals(hdrs.size());
    size_t next_r = r + 1;
    size_t total_assigned = 0;
    for (size_t probe_r = r + 1; probe_r < std::min(rows.size(), r + 3); ++probe_r) {
        if (rows[probe_r].is_special_block || IsBilingualHeaderRow(rows[probe_r])) break;
        if (rows[probe_r].top - rows[r].bottom > 2.8f * med_h) break;
        bool all_fit = true;
        std::vector<size_t> assigned_idx(rows[probe_r].cells.size(), SIZE_MAX);
        for (size_t vi = 0; vi < rows[probe_r].cells.size(); ++vi) {
            const auto& vc = rows[probe_r].cells[vi];
            if (IsBilingualHeaderCell(vc.text)) {
                all_fit = false;
                break;
            }
            const float vcx = 0.5f * (vc.left + vc.right);
            int best_hi = -1;
            float best_score = 1e9f;
            for (size_t hi = 0; hi < hdrs.size(); ++hi) {
                const auto& hc = hdrs[hi];
                const float hcx = 0.5f * (hc.left + hc.right);
                const float ov = std::min(hc.right, vc.right) - std::max(hc.left, vc.left);
                const float dist = (ov >= 0.0f) ? -ov : std::abs(vcx - hcx);
                if ((vc.left <= hc.right + 2.2f * med_h && vc.right >= hc.left - 2.2f * med_h) &&
                    dist < best_score) {
                    best_score = dist;
                    best_hi = static_cast<int>(hi);
                }
            }
            if (best_hi < 0) {
                all_fit = false;
                break;
            }
            assigned_idx[vi] = static_cast<size_t>(best_hi);
        }
        if (!all_fit) break;
        for (size_t vi = 0; vi < rows[probe_r].cells.size(); ++vi) {
            const size_t hi = assigned_idx[vi];
            if (!vals[hi].empty()) vals[hi] += " ";
            vals[hi] += rows[probe_r].cells[vi].text;
            ++total_assigned;
        }
        next_r = probe_r + 1;
    }
    if (total_assigned == 0) return false;

    out_line.clear();
    for (size_t hi = 0; hi < hdrs.size(); ++hi) {
        if (hi > 0) out_line += " | ";
        out_line += hdrs[hi].text;
        if (!vals[hi].empty()) {
            out_line += ": " + vals[hi];
        }
    }
    out_next_r = next_r;
    return true;
}

// Formats ID cards, driving licenses, boarding passes, and tickets in --ocr-card mode:
// isolates red stamp borders & right portrait placeholders, joins wrapped CJK continuations,
// folds bilingual sub-labels, and pairs stacked header-above-value slots.
std::string FormatCardDisplayText(const cv::Mat& norm_bgr,
                                  const std::vector<OcrLine>& lines,
                                  const std::vector<size_t>& line_row_ids) {
    if (lines.empty() || lines.size() != line_row_ids.size()) {
        return "";
    }

    const float img_w = static_cast<float>(std::max(1, norm_bgr.cols));
    std::vector<float> heights;
    heights.reserve(lines.size());
    for (const auto& l : lines) {
        heights.push_back(ComputeBoxAabb(l.box).height());
    }
    std::nth_element(heights.begin(), heights.begin() + static_cast<std::ptrdiff_t>(heights.size() / 2), heights.end());
    const float med_h = std::max(8.0f, heights[heights.size() / 2]);

    std::vector<bool> consumed(lines.size(), false);
    const auto seal_notes = IsolateRedSealBlocks(norm_bgr, lines, line_row_ids, consumed);
    const std::string portrait_note = ExtractPortraitNote(lines, img_w, med_h, consumed);

    std::vector<CardRow> rows;
    size_t cur_rid = SIZE_MAX;
    for (size_t i = 0; i < lines.size(); ++i) {
        if (consumed[i]) continue;
        const BoxAabb ab = ComputeBoxAabb(lines[i].box);
        if (rows.empty() || line_row_ids[i] != cur_rid) {
            CardRow row;
            row.top = ab.top;
            row.bottom = ab.bottom;
            row.cells.push_back({ab.left, ab.right, ab.top, ab.bottom, lines[i].text});
            rows.push_back(std::move(row));
            cur_rid = line_row_ids[i];
        } else {
            auto& row = rows.back();
            row.top = std::min(row.top, ab.top);
            row.bottom = std::max(row.bottom, ab.bottom);
            row.cells.push_back({ab.left, ab.right, ab.top, ab.bottom, lines[i].text});
        }
    }

    FoldBilingualSubLabels(rows, img_w, med_h);
    InsertSealNotesByY(rows, seal_notes, med_h);
    MergeCardRowTokens(rows);
    JoinWrappedCjkContinuations(rows, img_w, med_h);

    std::string out;
    for (size_t r = 0; r < rows.size();) {
        std::string paired_line;
        size_t next_r = r + 1;
        if (TryFormatStackedHeaderPair(rows, r, med_h, paired_line, next_r)) {
            if (!out.empty()) out += "\n";
            out += paired_line;
            r = next_r;
            continue;
        }
        if (!out.empty()) out += "\n";
        for (size_t ci = 0; ci < rows[r].cells.size(); ++ci) {
            if (ci > 0) out += "\t";
            out += rows[r].cells[ci].text;
        }
        ++r;
    }

    if (!portrait_note.empty()) {
        if (!out.empty()) out += "\n";
        out += portrait_note;
    }
    return out;
}

} // namespace

void PPOCRv6Engine::ApplyExtraOptions(const OcrBackendConfig& config) {
    auto_rotate_ = true;
    card_mode_ = false;
    explicit_limit_side_ = (config.limit_side_len > 0);
    if (config.limit_side_len > 0) {
        spec_.limit_side_len = config.limit_side_len;
        spec_.embedded_limit_side_len = config.limit_side_len;
    }
    auto parse_pos_int = [&](int& target, const std::string& val_str) {
        const int parsed = std::stoi(val_str);
        if (parsed <= 0) {
            throw std::out_of_range("must be > 0");
        }
        target = parsed;
    };
    for (const auto& kv : config.extra_opts) {
        try {
            if (kv.first == "det_db_thresh") spec_.det_db_thresh = std::stof(kv.second);
            else if (kv.first == "det_box_thresh") spec_.det_box_thresh = std::stof(kv.second);
            else if (kv.first == "unclip_ratio") spec_.unclip_ratio = std::stof(kv.second);
            else if (kv.first == "limit_side_len") {
                parse_pos_int(spec_.limit_side_len, kv.second);
                explicit_limit_side_ = true;
            } else if (kv.first == "embedded_limit_side_len") {
                parse_pos_int(spec_.embedded_limit_side_len, kv.second);
                explicit_limit_side_ = true;
            } else if (kv.first == "max_side_limit") parse_pos_int(spec_.max_side_limit, kv.second);
            else if (kv.first == "rec_img_h") parse_pos_int(spec_.rec_img_h, kv.second);
            else if (kv.first == "cls_thresh") spec_.cls_thresh = std::stof(kv.second);
            else if (kv.first == "det_limit_type") spec_.det_limit_type = kv.second;
            else if (kv.first == "auto_rotate") auto_rotate_ = ParseBoolOpt(kv.second);
            else if (kv.first == "card") card_mode_ = ParseBoolOpt(kv.second);
        } catch (const std::exception& ex) {
            std::cerr << "[doctotext-enh] Warning: ignoring malformed --ocr-opt \""
                      << kv.first << "\"=\"" << kv.second << "\" (" << ex.what() << "); keeping default.\n";
        }
    }
    spec_.rec_img_h = std::max(1, spec_.rec_img_h);
    spec_.rec_min_w = std::max(1, spec_.rec_min_w);
    spec_.rec_max_w = std::max(spec_.rec_min_w, spec_.rec_max_w);
    spec_.limit_side_len = std::max(32, spec_.limit_side_len);
    spec_.embedded_limit_side_len = std::max(32, spec_.embedded_limit_side_len);
}

bool PPOCRv6Engine::LoadDictionary(const std::string& dict_path, std::string* err) {
    dict_.clear();
    if (!spec_.dict_has_blank_at_0) {
        dict_.emplace_back("");
    }

    std::ifstream ifs(std::filesystem::u8path(dict_path));
    if (!ifs.is_open()) {
        if (err) *err = "Failed to open PP-OCR dictionary: " + dict_path;
        return false;
    }

    std::string line;
    while (std::getline(ifs, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        dict_.push_back(line);
    }

    if (spec_.append_space_to_dict) {
        dict_.emplace_back(" ");
    }
    if (dict_.empty()) {
        if (err) *err = "PP-OCR dictionary is empty: " + dict_path;
        return false;
    }
    return true;
}

bool PPOCRv6Engine::Initialize(const OcrBackendConfig& config, std::string* err) {
    std::lock_guard<std::mutex> lock(mutex_);
    config_ = config;
    initialized_ = false;

    const std::string model_dir = ModelLocator::ResolveModelDir(config.model_dir, config.profile);
    if (!ModelLocator::ResolvePPOCRFiles(model_dir, config.profile, spec_, err)) {
        return false;
    }
    ApplyExtraOptions(config);

    if (!LoadDictionary(spec_.dict_path, err)) {
        return false;
    }

    try {
        OnnxRuntimeHelper::SessionConfig session_cfg;
        session_cfg.providers = {OnnxRuntimeHelper::ExecutionProvider::CPU};
        session_cfg.intra_op_num_threads = std::max(1, config.threads);
        session_cfg.inter_op_num_threads = 1;
        session_cfg.graph_optimization_level = 99;

        det_helper_ = std::make_unique<OnnxRuntimeHelper>(spec_.det_model_path, session_cfg);
        rec_helper_ = std::make_unique<OnnxRuntimeHelper>(spec_.rec_model_path, session_cfg);
        cls_helper_.reset();
        if (!spec_.cls_model_path.empty()) {
            cls_helper_ = std::make_unique<OnnxRuntimeHelper>(spec_.cls_model_path, session_cfg);
        }

        // Auto-append trailing space when Rec model output class count includes PaddleOCR's use_space_char slot.
        const auto rec_out_shape = rec_helper_->GetOutputShape(0);
        if (rec_out_shape.size() >= 3 && rec_out_shape.back() > 0) {
            const size_t num_classes = static_cast<size_t>(rec_out_shape.back());
            if (dict_.size() + 1 == num_classes && (dict_.empty() || dict_.back() != " ")) {
                dict_.emplace_back(" ");
            }
        }
    } catch (const std::exception& ex) {
        det_helper_.reset();
        rec_helper_.reset();
        cls_helper_.reset();
        if (err) *err = ex.what();
        return false;
    }

    initialized_ = true;
    return true;
}

void PPOCRv6Engine::Unload() {
    std::lock_guard<std::mutex> lock(mutex_);
    det_helper_.reset();
    rec_helper_.reset();
    cls_helper_.reset();
    dict_.clear();
    initialized_ = false;
}

cv::Size PPOCRv6Engine::DetResize(cv::Mat& img, int limit_side_len, int max_side_limit,
                                  int align, const std::string& limit_type) {
    if (img.empty()) {
        return cv::Size();
    }
    if (align <= 0) {
        align = 1;
    }
    const int h = img.rows;
    const int w = img.cols;
    const cv::Size orig(w, h);
    float ratio = 1.0f;

    if (limit_type == "min") {
        const int min_side = std::min(h, w);
        if (limit_side_len > 0 && min_side < limit_side_len) {
            ratio = static_cast<float>(limit_side_len) / static_cast<float>(min_side);
        }
    } else {
        const int max_side = std::max(h, w);
        if (limit_side_len > 0 && max_side > limit_side_len) {
            ratio = static_cast<float>(limit_side_len) / static_cast<float>(max_side);
        }
    }

    if (max_side_limit > 0) {
        const int max_side = std::max(h, w);
        if (static_cast<float>(max_side) * ratio > static_cast<float>(max_side_limit)) {
            ratio = static_cast<float>(max_side_limit) / static_cast<float>(max_side);
        }
    }

    int new_w = static_cast<int>(std::round(static_cast<float>(w) * ratio));
    int new_h = static_cast<int>(std::round(static_cast<float>(h) * ratio));
    new_w = std::max(static_cast<int>(std::round(static_cast<double>(new_w) / align)) * align, align);
    new_h = std::max(static_cast<int>(std::round(static_cast<double>(new_h) / align)) * align, align);

    if (max_side_limit >= align) {
        if (new_w > max_side_limit) new_w = std::max((max_side_limit / align) * align, align);
        if (new_h > max_side_limit) new_h = std::max((max_side_limit / align) * align, align);
    }

    if (new_w != w || new_h != h) {
        const int interp = (new_w < w || new_h < h) ? cv::INTER_AREA : cv::INTER_CUBIC;
        cv::resize(img, img, cv::Size(new_w, new_h), 0, 0, interp);
    }
    return orig;
}

std::vector<float> PPOCRv6Engine::DetPreprocess(const cv::Mat& img_bgr, const std::string& color_order) {
    cv::Mat converted = ConvertColorOrder(img_bgr, color_order);
    cv::Mat float_img;
    converted.convertTo(float_img, CV_32F, 1.0 / 255.0);

    constexpr float mean[3] = {0.485f, 0.456f, 0.406f};
    constexpr float stddev[3] = {0.229f, 0.224f, 0.225f};
    std::vector<cv::Mat> channels(3);
    cv::split(float_img, channels);
    for (int c = 0; c < 3; ++c) {
        channels[c] = (channels[c] - mean[c]) / stddev[c];
    }

    const size_t h = static_cast<size_t>(channels[0].rows);
    const size_t w = static_cast<size_t>(channels[0].cols);
    std::vector<float> data(static_cast<size_t>(3) * h * w);
    for (size_t c = 0; c < 3; ++c) {
        for (size_t y = 0; y < h; ++y) {
            const float* row = channels[c].ptr<float>(static_cast<int>(y));
            std::copy(row, row + w, data.data() + c * h * w + y * w);
        }
    }
    return data;
}

cv::Mat PPOCRv6Engine::GetRotateCrop(const cv::Mat& img, const std::vector<OcrPoint>& pts) {
    if (pts.size() < 4) return cv::Mat();

    const cv::Point2f p0(pts[0].x, pts[0].y);
    const cv::Point2f p1(pts[1].x, pts[1].y);
    const cv::Point2f p2(pts[2].x, pts[2].y);
    const cv::Point2f p3(pts[3].x, pts[3].y);

    const float dst_w = std::max(static_cast<float>(cv::norm(p1 - p0)),
                                 static_cast<float>(cv::norm(p3 - p2)));
    const float dst_h = std::max(static_cast<float>(cv::norm(p2 - p0)),
                                 static_cast<float>(cv::norm(p3 - p1)));

    const int iw = std::max(static_cast<int>(dst_w), 1);
    const int ih = std::max(static_cast<int>(dst_h), 1);

    constexpr int kPad = 3;
    std::vector<cv::Point2f> src = {p0, p1, p2, p3};
    std::vector<cv::Point2f> dst = {
        {static_cast<float>(kPad), static_cast<float>(kPad)},
        {static_cast<float>(iw - 1 + kPad), static_cast<float>(kPad)},
        {static_cast<float>(kPad), static_cast<float>(ih - 1 + kPad)},
        {static_cast<float>(iw - 1 + kPad), static_cast<float>(ih - 1 + kPad)}
    };

    const cv::Mat M = cv::getPerspectiveTransform(src, dst);
    cv::Mat crop;
    cv::warpPerspective(img, crop, M, cv::Size(iw + 2 * kPad, ih + 2 * kPad),
                        cv::INTER_LINEAR, cv::BORDER_REPLICATE);
    return crop;
}

std::vector<float> PPOCRv6Engine::RecPreprocess(const cv::Mat& crop_bgr, int target_h, int target_w,
                                                int max_img_w, const std::string& color_order) {
    if (crop_bgr.empty() || target_h <= 0 || max_img_w <= 0) {
        return {};
    }
    const int h = crop_bgr.rows;
    const int w = crop_bgr.cols;
    const float wh_ratio = static_cast<float>(w) / static_cast<float>(h);
    const float max_wh_ratio = std::max(static_cast<float>(target_w) / static_cast<float>(target_h), wh_ratio);
    int img_w = std::min(static_cast<int>(static_cast<float>(target_h) * max_wh_ratio), max_img_w);
    img_w = std::max(img_w, 1);

    const int resized_w = std::min(static_cast<int>(std::ceil(static_cast<float>(target_h) * wh_ratio)), img_w);
    cv::Mat converted = ConvertColorOrder(crop_bgr, color_order);
    cv::Mat resized;
    const int interp = (h < 16) ? cv::INTER_CUBIC : cv::INTER_LINEAR;
    cv::resize(converted, resized, cv::Size(std::max(1, resized_w), target_h), 0, 0, interp);

    const size_t th = static_cast<size_t>(target_h);
    const size_t iw = static_cast<size_t>(img_w);
    std::vector<float> data(size_t{3} * th * iw, 0.0f);

    for (size_t c = 0; c < 3; ++c) {
        for (int y = 0; y < target_h; ++y) {
            const cv::Vec3b* row = resized.ptr<cv::Vec3b>(y);
            float* dst_row = data.data() + c * th * iw + static_cast<size_t>(y) * iw;
            for (int x = 0; x < resized.cols; ++x) {
                dst_row[x] = (static_cast<float>(row[x][static_cast<int>(c)]) / 255.0f - 0.5f) / 0.5f;
            }
        }
    }
    return data;
}

std::string PPOCRv6Engine::CtcDecode(const float* logits, int T, int C,
                                     const std::vector<std::string>& char_dict,
                                     float* out_conf) {
    if (!logits || T <= 0 || C <= 0) {
        if (out_conf) *out_conf = 0.0f;
        return "";
    }
    std::string result;
    int prev = -1;
    float conf_sum = 0.0f;
    int conf_cnt = 0;

    for (int t = 0; t < T; ++t) {
        const size_t row_off = static_cast<size_t>(t) * static_cast<size_t>(C);
        int max_c = 0;
        float max_v = logits[row_off];
        for (int c = 1; c < C; ++c) {
            const float v = logits[row_off + static_cast<size_t>(c)];
            if (v > max_v) {
                max_v = v;
                max_c = c;
            }
        }
        if (max_c == 0) {
            prev = -1;
            continue;
        }
        if (max_c == prev) continue;
        if (max_c >= static_cast<int>(char_dict.size())) continue;

        result += char_dict[static_cast<size_t>(max_c)];
        conf_sum += max_v;
        ++conf_cnt;
        prev = max_c;
    }

    if (out_conf) {
        *out_conf = (conf_cnt > 0) ? (conf_sum / static_cast<float>(conf_cnt)) : 0.0f;
    }
    return result;
}

bool PPOCRv6Engine::ShouldRotate180(const cv::Mat& crop_bgr) {
    if (!cls_helper_ || crop_bgr.empty()) return false;

    int cls_h = 48;
    int cls_w = 192;
    const auto in_shape = cls_helper_->GetInputShape(0);
    if (in_shape.size() >= 4 && in_shape[2] > 0 && in_shape[3] > 0) {
        cls_h = static_cast<int>(in_shape[2]);
        cls_w = static_cast<int>(in_shape[3]);
    }

    std::vector<float> cls_in;
    if (cls_h == 80 && cls_w == 160) {
        // PP-LCNet_textline_ori expects RGB ImageNet mean/std on fixed 160x80
        cv::Mat rgb, resized;
        cv::cvtColor(crop_bgr, rgb, cv::COLOR_BGR2RGB);
        cv::resize(rgb, resized, cv::Size(cls_w, cls_h), 0, 0, cv::INTER_LINEAR);
        constexpr std::array<float, 3> kMean{0.485f, 0.456f, 0.406f};
        constexpr std::array<float, 3> kStd{0.229f, 0.224f, 0.225f};
        const size_t plane = static_cast<size_t>(cls_h) * static_cast<size_t>(cls_w);
        cls_in.resize(size_t{3} * plane);
        for (int y = 0; y < cls_h; ++y) {
            const cv::Vec3b* row = resized.ptr<cv::Vec3b>(y);
            for (int x = 0; x < cls_w; ++x) {
                const size_t idx = static_cast<size_t>(y) * static_cast<size_t>(cls_w) + static_cast<size_t>(x);
                for (size_t c = 0; c < 3; ++c) {
                    const float v = static_cast<float>(row[x][static_cast<int>(c)]) / 255.0f;
                    cls_in[c * plane + idx] = (v - kMean[c]) / kStd[c];
                }
            }
        }
    } else {
        cls_in = RecPreprocess(crop_bgr, cls_h, cls_w, cls_w, spec_.rec_color_order);
    }

    std::vector<Ort::Value> inputs;
    inputs.push_back(cls_helper_->CreateTensor(cls_in, {1, 3, cls_h, cls_w}));

    auto outputs = cls_helper_->Run(cls_helper_->GetInputNames(), inputs, cls_helper_->GetOutputNames(), true);
    if (outputs.empty()) return false;

    const auto shape = OnnxRuntimeHelper::GetTensorShape(outputs[0]);
    const auto elem_count = outputs[0].GetTensorTypeAndShapeInfo().GetElementCount();
    if (shape.empty() || elem_count < 2) return false;

    const float* probs = outputs[0].GetTensorData<float>();
    return probs[1] > probs[0] && probs[1] >= spec_.cls_thresh;
}

std::vector<OcrBox> PPOCRv6Engine::DetectTextBoxes(const cv::Mat& norm_bgr, int limit_side_len, double* out_det_ms) {
    const auto t0 = std::chrono::high_resolution_clock::now();

    cv::Mat det_img = norm_bgr.clone();
    const cv::Size orig_size = DetResize(det_img, limit_side_len, spec_.max_side_limit, 32, spec_.det_limit_type);
    const int det_h = det_img.rows;
    const int det_w = det_img.cols;

    std::vector<float> det_in = DetPreprocess(det_img, spec_.det_color_order);
    std::vector<Ort::Value> inputs;
    inputs.push_back(det_helper_->CreateTensor(det_in, {1, 3, det_h, det_w}));

    auto det_out = det_helper_->Run(det_helper_->GetInputNames(), inputs, det_helper_->GetOutputNames(), true);
    if (det_out.empty()) {
        return {};
    }
    const size_t det_elems = det_out[0].GetTensorTypeAndShapeInfo().GetElementCount();
    if (det_elems < static_cast<size_t>(det_h) * static_cast<size_t>(det_w)) {
        return {};
    }
    const float* pred = det_out[0].GetTensorData<float>();

    const auto t1 = std::chrono::high_resolution_clock::now();
    if (out_det_ms) {
        *out_det_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    }

    cv::Mat bin_map(det_h, det_w, CV_8U);
    for (int i = 0; i < det_h * det_w; ++i) {
        bin_map.data[i] = (pred[i] > spec_.det_db_thresh) ? 255 : 0;
    }

    std::vector<std::vector<cv::Point>> contours;
    cv::findContours(bin_map, contours, cv::RETR_LIST, cv::CHAIN_APPROX_SIMPLE);

    const float scale_w = static_cast<float>(orig_size.width) / static_cast<float>(det_w);
    const float scale_h = static_cast<float>(orig_size.height) / static_cast<float>(det_h);

    std::vector<OcrBox> boxes;
    for (const auto& cnt : contours) {
        if (cnt.size() < 4) continue;
        const cv::RotatedRect min_rect = cv::minAreaRect(cnt);
        if (std::min(min_rect.size.width, min_rect.size.height) < 3.0f) continue;

        cv::Rect bbox = cv::boundingRect(cnt) & cv::Rect(0, 0, det_w, det_h);
        if (bbox.area() <= 0) continue;

        cv::Mat crop_mask = cv::Mat::zeros(bbox.size(), CV_8U);
        std::vector<cv::Point> shifted = cnt;
        for (auto& p : shifted) p -= bbox.tl();
        cv::drawContours(crop_mask, std::vector<std::vector<cv::Point>>{shifted}, 0, cv::Scalar(255), cv::FILLED);

        float sum = 0.0f;
        int count = 0;
        for (int y = 0; y < bbox.height; ++y) {
            const uchar* mask_row = crop_mask.ptr<uchar>(y);
            const float* pred_row = pred + static_cast<std::ptrdiff_t>(bbox.y + y) * static_cast<std::ptrdiff_t>(det_w) + bbox.x;
            for (int x = 0; x < bbox.width; ++x) {
                if (mask_row[x] == 255) {
                    sum += pred_row[x];
                    ++count;
                }
            }
        }
        const float score = (count > 0) ? (sum / static_cast<float>(count)) : 0.0f;
        if (score < spec_.det_box_thresh) continue;

        const double peri = cv::arcLength(cnt, true);
        std::vector<cv::Point> approx;
        cv::approxPolyDP(cnt, approx, 0.002 * peri, true);
        if (approx.size() < 4) continue;

        const double area = cv::contourArea(approx);
        const double perimeter = cv::arcLength(approx, true);
        const double distance = (perimeter > 1e-4) ? (area * spec_.unclip_ratio / perimeter) : 0.0;
        const int ksize = std::max(1, static_cast<int>(std::ceil(distance)));

        const int pad = ksize + 2;
        const cv::Rect roi = cv::boundingRect(approx);
        const int rx = std::max(0, roi.x - pad);
        const int ry = std::max(0, roi.y - pad);
        const int rw = std::min(det_w - rx, roi.width + (roi.x - rx) + pad);
        const int rh = std::min(det_h - ry, roi.height + (roi.y - ry) + pad);
        const cv::Rect exp_roi(rx, ry, rw, rh);
        if (exp_roi.area() <= 0) continue;

        cv::Mat poly_mask = cv::Mat::zeros(exp_roi.size(), CV_8U);
        std::vector<cv::Point> local_approx = approx;
        for (auto& p : local_approx) p -= exp_roi.tl();
        cv::drawContours(poly_mask, std::vector<std::vector<cv::Point>>{local_approx}, 0, cv::Scalar(255), cv::FILLED);

        const cv::Mat kernel = cv::getStructuringElement(cv::MORPH_ELLIPSE, cv::Size(ksize, ksize));
        cv::dilate(poly_mask, poly_mask, kernel);

        std::vector<std::vector<cv::Point>> dilated;
        cv::findContours(poly_mask, dilated, cv::RETR_EXTERNAL, cv::CHAIN_APPROX_SIMPLE);
        if (dilated.empty()) continue;

        const auto& unclipped = *std::max_element(dilated.begin(), dilated.end(),
            [](const auto& a, const auto& b) { return cv::contourArea(a) < cv::contourArea(b); });

        const cv::RotatedRect rrect = cv::minAreaRect(unclipped);
        std::vector<cv::Point2f> pts(4);
        rrect.points(pts.data());
        for (auto& p : pts) {
            p += cv::Point2f(static_cast<float>(exp_roi.x), static_cast<float>(exp_roi.y));
        }

        // Order corners as (TL, TR, BL, BR) using X-first grouping so tilted lines (> ~2 deg) do not invert.
        std::sort(pts.begin(), pts.end(), [](const cv::Point2f& a, const cv::Point2f& b) {
            if (a.x != b.x) return a.x < b.x;
            return a.y < b.y;
        });
        cv::Point2f tl = pts[0];
        cv::Point2f bl = pts[1];
        if (bl.y < tl.y) std::swap(tl, bl);
        cv::Point2f tr = pts[2];
        cv::Point2f br = pts[3];
        if (br.y < tr.y) std::swap(tr, br);

        OcrBox obox;
        obox.score = score;
        for (const auto& p : {tl, tr, bl, br}) {
            obox.points.push_back({p.x * scale_w, p.y * scale_h});
        }
        boxes.push_back(std::move(obox));
    }
    return boxes;
}

bool PPOCRv6Engine::RecognizeSingleBox(const cv::Mat& norm_bgr,
                                       const OcrBox& box,
                                       bool rotate_180_extra,
                                       bool release_arena,
                                       std::string* out_text,
                                       float* out_conf) {
    cv::Mat crop = GetRotateCrop(norm_bgr, box.points);
    if (crop.empty()) return false;

    if (static_cast<float>(crop.rows) > static_cast<float>(crop.cols) * 1.5f) {
        cv::rotate(crop, crop, cv::ROTATE_90_CLOCKWISE);
    }
    if (ShouldRotate180(crop)) {
        cv::rotate(crop, crop, cv::ROTATE_180);
    }
    if (rotate_180_extra) {
        cv::rotate(crop, crop, cv::ROTATE_180);
    }

    const int target_h = spec_.rec_img_h;
    if (target_h <= 0) return false;
    const int target_w = std::max(
        spec_.rec_min_w,
        static_cast<int>(static_cast<float>(crop.cols) * (static_cast<float>(target_h) / static_cast<float>(crop.rows))));
    auto rec_in = RecPreprocess(crop, target_h, target_w, spec_.rec_max_w, spec_.rec_color_order);
    const int cur_w = static_cast<int>(rec_in.size()) / (3 * target_h);
    if (cur_w <= 0) return false;

    std::vector<Ort::Value> rec_inputs;
    rec_inputs.push_back(rec_helper_->CreateTensor(rec_in, {1, 3, target_h, cur_w}));

    auto r_out = rec_helper_->Run(
        rec_helper_->GetInputNames(), rec_inputs, rec_helper_->GetOutputNames(), release_arena);
    if (r_out.empty()) return false;
    const auto shape = OnnxRuntimeHelper::GetTensorShape(r_out[0]);
    if (shape.size() < 3 || shape[1] <= 0 || shape[2] <= 0) return false;

    const int T = static_cast<int>(shape[1]);
    const int C = static_cast<int>(shape[2]);
    if (r_out[0].GetTensorTypeAndShapeInfo().GetElementCount() < static_cast<size_t>(T) * static_cast<size_t>(C)) {
        return false;
    }
    const float* logits = r_out[0].GetTensorData<float>();

    float conf = 0.0f;
    std::string text = CtcDecode(logits, T, C, dict_, &conf);
    if (out_text) *out_text = std::move(text);
    if (out_conf) *out_conf = conf;
    return true;
}

bool PPOCRv6Engine::ApplyOrientationAndDeskew(cv::Mat& norm_bgr,
                                              int limit_side,
                                              std::vector<OcrBox>& boxes,
                                              double& total_det_ms,
                                              double& rec_probe_ms) {
    bool transformed = false;
    auto run_det = [&]() {
        double det_step_ms = 0.0;
        boxes = DetectTextBoxes(norm_bgr, limit_side, &det_step_ms);
        total_det_ms += det_step_ms;
        boxes.erase(std::remove_if(boxes.begin(), boxes.end(),
                                   [](const OcrBox& b) { return b.points.size() < 4; }),
                    boxes.end());
    };

    if (auto_rotate_ && !boxes.empty()) {
        size_t vert_boxes = 0;
        for (const auto& b : boxes) {
            const BoxAabb aabb = ComputeBoxAabb(b);
            if (aabb.height() > aabb.width() * 1.5f) {
                ++vert_boxes;
            }
        }
        if (vert_boxes * 2 > boxes.size()) {
            const auto samples = TopLongestBoxIndices(boxes, 3);
            double sum0 = 0.0;
            double sum180 = 0.0;
            size_t probed0 = 0;
            size_t probed180 = 0;
            const auto tp0 = std::chrono::high_resolution_clock::now();
            for (size_t idx : samples) {
                std::string t;
                float c = 0.0f;
                if (RecognizeSingleBox(norm_bgr, boxes[idx], false, false, &t, &c)) {
                    ++probed0;
                    if (!t.empty()) sum0 += c;
                }
                if (RecognizeSingleBox(norm_bgr, boxes[idx], true, false, &t, &c)) {
                    ++probed180;
                    if (!t.empty()) sum180 += c;
                }
            }
            rec_probe_ms += std::chrono::duration<double, std::milli>(
                std::chrono::high_resolution_clock::now() - tp0).count();
            const float c0 = probed0 ? static_cast<float>(sum0 / static_cast<double>(probed0)) : 0.0f;
            const float c180 = probed180 ? static_cast<float>(sum180 / static_cast<double>(probed180)) : 0.0f;
            norm_bgr = Rotate90Step(norm_bgr, (c180 > c0) ? 270 : 90);
            run_det();
            transformed = true;
        }
    }

    if (boxes.size() >= 2) {
        const double skew = EstimateSkewDeg(boxes);
        if (std::abs(skew) >= 2.0 && std::abs(skew) < 65.0) {
            norm_bgr = RotateArbitraryWhite(norm_bgr, skew);
            run_det();
            transformed = true;
        }
    }
    return transformed;
}

bool PPOCRv6Engine::ProbeAndFixUpsideDown180(cv::Mat& norm_bgr,
                                              int limit_side,
                                              std::vector<OcrBox>& boxes,
                                              std::vector<size_t>& box_row_ids,
                                              std::vector<PreDecodedBox>& cached,
                                              double& total_det_ms,
                                              double& rec_probe_ms) {
    if (!auto_rotate_ || boxes.empty()) {
        return false;
    }

    const auto samples = TopLongestBoxIndices(boxes, 3);
    double sum0 = 0.0;
    size_t cnt0 = 0;
    size_t probed0 = 0;
    const auto tp0 = std::chrono::high_resolution_clock::now();
    for (size_t idx : samples) {
        std::string t;
        float c = 0.0f;
        if (RecognizeSingleBox(norm_bgr, boxes[idx], false, false, &t, &c)) {
            cached[idx] = {true, t, c};
            ++probed0;
            if (!t.empty()) {
                sum0 += c;
                ++cnt0;
            }
        }
    }
    const float avg0 = probed0 ? static_cast<float>(sum0 / static_cast<double>(probed0)) : 0.0f;
    bool flipped = false;
    if (cnt0 == 0 || avg0 < 0.75f) {
        double sum180 = 0.0;
        size_t probed180 = 0;
        for (size_t idx : samples) {
            std::string t;
            float c = 0.0f;
            if (RecognizeSingleBox(norm_bgr, boxes[idx], true, false, &t, &c)) {
                ++probed180;
                if (!t.empty()) {
                    sum180 += c;
                }
            }
        }
        const float avg180 = probed180 ? static_cast<float>(sum180 / static_cast<double>(probed180)) : 0.0f;
        if (avg180 > avg0 + 0.05f) {
            flipped = true;
        }
    }
    rec_probe_ms += std::chrono::duration<double, std::milli>(
        std::chrono::high_resolution_clock::now() - tp0).count();

    if (flipped) {
        norm_bgr = Rotate90Step(norm_bgr, 180);
        double det_step_ms = 0.0;
        boxes = DetectTextBoxes(norm_bgr, limit_side, &det_step_ms);
        total_det_ms += det_step_ms;
        boxes.erase(std::remove_if(boxes.begin(), boxes.end(),
                                   [](const OcrBox& b) { return b.points.size() < 4; }),
                    boxes.end());
        box_row_ids = SortBoxesReadingOrder(boxes, card_mode_);
        cached.assign(boxes.size(), PreDecodedBox{});
        return true;
    }
    return false;
}

OcrResult PPOCRv6Engine::RecognizeMat(const cv::Mat& bgr_image, bool is_embedded) {
    std::lock_guard<std::mutex> lock(mutex_);
    OcrResult result;
    if (!initialized_ || bgr_image.empty()) {
        result.error_message = "PP-OCRv6 engine not initialized or image empty";
        return result;
    }

    const FilterOptions filter_opts = is_embedded ? FilterOptions::EmbeddedDefaults() : FilterOptions::StandaloneDefaults();
    const ImageFilter filter(filter_opts);

    try {
        cv::Mat norm_bgr = ImageFilter::NormalizeToBgr(bgr_image);
        if (norm_bgr.empty()) {
            result.error_message = "Failed to normalize image to BGR";
            return result;
        }
        if (config_.enable_filter && filter.CheckDecodedImage(norm_bgr) != FilterDecision::kPass) {
            result.success = true;
            result.filtered = true;
            return result;
        }

        // Upscale tiny low-resolution images (e.g. 120x40 BMP) or compact narrow-row wired tables (<800px,
        // median cell height <28px) before Det+Rec to preserve tight glyph spacing and small grid cells.
        std::vector<cv::Rect> pre_table_cells;
        bool has_pre_table_cells = false;
        const int max_dim = std::max(norm_bgr.cols, norm_bgr.rows);
        if (max_dim < 256) {
            cv::Mat upscaled;
            cv::resize(norm_bgr, upscaled, cv::Size(), 2.0, 2.0, cv::INTER_CUBIC);
            norm_bgr = std::move(upscaled);
        } else if (max_dim < 800) {
            pre_table_cells = DetectWiredTableCells(norm_bgr);
            has_pre_table_cells = true;
            if (pre_table_cells.size() >= 6) {
                std::vector<int> cell_heights;
                cell_heights.reserve(pre_table_cells.size());
                for (const auto& r : pre_table_cells) {
                    cell_heights.push_back(r.height);
                }
                const auto ch_mid = static_cast<std::ptrdiff_t>(cell_heights.size() / 2);
                std::nth_element(cell_heights.begin(), cell_heights.begin() + ch_mid, cell_heights.end());
                if (cell_heights[cell_heights.size() / 2] < 28) {
                    cv::Mat upscaled;
                    cv::resize(norm_bgr, upscaled, cv::Size(), 2.0, 2.0, cv::INTER_CUBIC);
                    norm_bgr = std::move(upscaled);
                    pre_table_cells.clear();
                    has_pre_table_cells = false;
                }
            }
        }

        const int base_limit_side = is_embedded ? spec_.embedded_limit_side_len : spec_.limit_side_len;
        const int limit_side = (card_mode_ && !explicit_limit_side_ && max_dim >= 1500)
            ? std::max(base_limit_side, 1600)
            : base_limit_side;
        std::vector<OcrBox> boxes = DetectTextBoxes(norm_bgr, limit_side, &result.det_ms);
        boxes.erase(std::remove_if(boxes.begin(), boxes.end(),
                                   [](const OcrBox& b) { return b.points.size() < 4; }),
                    boxes.end());

        double rec_probe_ms = 0.0;
        const bool transformed_orient =
            ApplyOrientationAndDeskew(norm_bgr, limit_side, boxes, result.det_ms, rec_probe_ms);

        std::vector<size_t> box_row_ids = SortBoxesReadingOrder(boxes, card_mode_);

        if (boxes.empty()) {
            result.success = true;
            result.rec_ms = rec_probe_ms;
            result.total_ms = result.det_ms + result.rec_ms;
            return result;
        }

        if (config_.enable_filter && boxes.size() == 1) {
            const auto& pts = boxes[0].points;
            const float w = std::hypot(pts[1].x - pts[0].x, pts[1].y - pts[0].y);
            const float h = std::hypot(pts[2].x - pts[0].x, pts[2].y - pts[0].y);
            if (w * h < 200.0f || std::max(w, h) < 16.0f) {
                result.success = true;
                result.filtered = true;
                result.rec_ms = rec_probe_ms;
                result.total_ms = result.det_ms + result.rec_ms;
                return result;
            }
        }

        std::vector<PreDecodedBox> cached(boxes.size());
        const bool transformed_flip =
            ProbeAndFixUpsideDown180(norm_bgr, limit_side, boxes, box_row_ids, cached, result.det_ms, rec_probe_ms);
        if (transformed_orient || transformed_flip) {
            pre_table_cells.clear();
            has_pre_table_cells = false;
        }

        size_t last_uncached_bi = SIZE_MAX;
        for (size_t i = boxes.size(); i > 0; --i) {
            if (!cached[i - 1].valid) {
                last_uncached_bi = i - 1;
                break;
            }
        }

        const bool has_multiple_rows = !box_row_ids.empty() && box_row_ids.back() > box_row_ids.front();
        const auto tr0 = std::chrono::high_resolution_clock::now();
        size_t last_emitted_row = SIZE_MAX;
        size_t last_emitted_idx = SIZE_MAX;
        std::vector<size_t> emitted_row_ids;
        emitted_row_ids.reserve(boxes.size());
        for (size_t bi = 0; bi < boxes.size(); ++bi) {
            std::string text;
            float conf = 0.0f;
            const bool is_last_uncached = (bi == last_uncached_bi);
            if (bi < cached.size() && cached[bi].valid) {
                text = std::move(cached[bi].text);
                conf = cached[bi].conf;
            } else if (!RecognizeSingleBox(norm_bgr, boxes[bi], false, is_last_uncached, &text, &conf)) {
                continue;
            }

            constexpr float kAutoRotateBoxRetryThresh = 0.72f;
            constexpr float kVerticalBoxRetryThresh = 0.65f;
            constexpr float kMinRetryConfMargin = 0.08f;
            const BoxAabb cur_aabb = ComputeBoxAabb(boxes[bi]);
            const bool is_vertical_box = cur_aabb.height() > cur_aabb.width() * 1.5f;
            const float retry_thresh =
                auto_rotate_ ? kAutoRotateBoxRetryThresh : (is_vertical_box ? kVerticalBoxRetryThresh : -1.0f);
            if (!cls_helper_ && conf < retry_thresh) {
                const bool release_retry_arena = (last_uncached_bi == SIZE_MAX || bi >= last_uncached_bi);
                std::string alt_text;
                float alt_conf = 0.0f;
                if (RecognizeSingleBox(norm_bgr, boxes[bi], true, release_retry_arena, &alt_text, &alt_conf) &&
                    !alt_text.empty() && alt_conf > conf + kMinRetryConfMargin) {
                    text = std::move(alt_text);
                    conf = alt_conf;
                }
            }
            if (text.empty()) continue;
            if (config_.enable_filter && conf < 0.35f && ImageFilter::CountEffectiveChars(text) <= 2) {
                continue;
            }

            OcrLine line;
            line.text = text;
            line.confidence = conf;
            line.box = boxes[bi];
            result.lines.push_back(std::move(line));

            const size_t cur_row = (bi < box_row_ids.size()) ? box_row_ids[bi] : bi;
            emitted_row_ids.push_back(cur_row);
            if (!result.full_text.empty()) {
                if (cur_row == last_emitted_row) {
                    const char* sep = " ";
                    if (has_multiple_rows && last_emitted_idx < boxes.size()) {
                        const BoxAabb prev_box = ComputeBoxAabb(boxes[last_emitted_idx]);
                        const BoxAabb cur_box = ComputeBoxAabb(boxes[bi]);
                        const float min_h = std::min(prev_box.height(), cur_box.height());
                        if (cur_box.left - prev_box.right > 1.8f * min_h) {
                            sep = "\t";
                        }
                    }
                    result.full_text += sep;
                } else {
                    result.full_text += "\n";
                }
            }
            result.full_text += text;
            last_emitted_row = cur_row;
            last_emitted_idx = bi;
        }

        // Reconstruct structured rows when clear wired table grid lines are detected,
        // or apply leading alignment spaces for borderless multi-column tables.
        if (!result.lines.empty()) {
            const std::vector<cv::Rect>& table_cells =
                has_pre_table_cells ? pre_table_cells : DetectWiredTableCells(norm_bgr);
            const std::string grid_text =
                table_cells.empty() ? std::string() : FormatWiredTableOutput(table_cells, result.lines);
            if (!grid_text.empty()) {
                result.full_text = grid_text;
            } else if (card_mode_) {
                const std::string card_text = FormatCardDisplayText(norm_bgr, result.lines, emitted_row_ids);
                if (!card_text.empty()) {
                    result.full_text = card_text;
                }
            } else {
                const std::string aligned_text = FormatTabularAlignedText(result.lines, emitted_row_ids);
                if (!aligned_text.empty()) {
                    result.full_text = aligned_text;
                }
            }
        }

        const auto tr1 = std::chrono::high_resolution_clock::now();
        result.rec_ms = rec_probe_ms + std::chrono::duration<double, std::milli>(tr1 - tr0).count();
        result.total_ms = result.det_ms + result.rec_ms;

        if (config_.enable_filter &&
            ImageFilter::CountEffectiveChars(result.full_text) < filter.options().min_effective_chars) {
            result.full_text.clear();
            result.lines.clear();
            result.filtered = true;
        }
        result.success = true;
        return result;
    } catch (const std::exception& ex) {
        result.success = false;
        result.error_message = ex.what();
        return result;
    }
}

OcrResult PPOCRv6Engine::Recognize(const OcrImageInput& input) {
    OcrResult result;
    if (!input.encoded_bytes || input.encoded_size == 0 || input.encoded_size > static_cast<size_t>(INT_MAX)) {
        result.error_message = "Invalid encoded image buffer";
        return result;
    }

    bool enable_filter = true;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!initialized_) {
            result.error_message = "PP-OCRv6 engine not initialized";
            return result;
        }
        enable_filter = config_.enable_filter;
    }

    const FilterOptions filter_opts =
        input.is_embedded ? FilterOptions::EmbeddedDefaults() : FilterOptions::StandaloneDefaults();
    const ImageFilter filter(filter_opts);
    if (enable_filter &&
        filter.PrecheckBuffer(input.image_name, input.encoded_bytes, input.encoded_size) != FilterDecision::kPass) {
        result.success = true;
        result.filtered = true;
        return result;
    }

    cv::Mat buf_view(1, static_cast<int>(input.encoded_size), CV_8UC1,
                     const_cast<uint8_t*>(input.encoded_bytes));

#if CV_VERSION_MAJOR > 4 || (CV_VERSION_MAJOR == 4 && CV_VERSION_MINOR >= 9)
    if (IsTiffHeader(input.encoded_bytes, input.encoded_size)) {
        std::vector<cv::Mat> pages;
        if (cv::imdecodemulti(buf_view, cv::IMREAD_UNCHANGED, pages) && !pages.empty()) {
            OcrResult merged;
            bool any_success = false;
            bool any_non_filtered = false;
            std::string first_error;
            for (const auto& page : pages) {
                const OcrResult page_res = RecognizeMat(page, input.is_embedded);
                if (page_res.success) {
                    any_success = true;
                    if (!page_res.filtered) any_non_filtered = true;
                } else if (first_error.empty() && !page_res.error_message.empty()) {
                    first_error = page_res.error_message;
                }
                AppendRecognizedResult(page_res, merged);
            }
            merged.success = any_success;
            if (!any_success) {
                merged.error_message = first_error.empty() ? "Failed to recognize TIFF pages" : first_error;
            } else if (enable_filter && !any_non_filtered && merged.full_text.empty()) {
                merged.filtered = true;
            }
            return merged;
        }
    }
#else
    (void)&IsTiffHeader;
    (void)&AppendRecognizedResult;
#endif

    if (IsGifHeader(input.encoded_bytes, input.encoded_size)) {
        const std::vector<cv::Mat> gif_frames = DecodeGifKeyframesWithStb(input.encoded_bytes, input.encoded_size);
        if (gif_frames.empty()) {
            result.error_message = "Failed to decode GIF image buffer";
            return result;
        }
        if (gif_frames.size() == 1) {
            return RecognizeMat(gif_frames[0], input.is_embedded);
        }

        OcrResult merged;
        std::unordered_set<std::string> seen_rows;
        std::unordered_set<std::string> seen_lines;
        bool any_success = false;
        bool any_non_filtered = false;
        std::string first_error;
        for (const auto& frame : gif_frames) {
            const OcrResult frame_res = RecognizeMat(frame, input.is_embedded);
            if (frame_res.success) {
                any_success = true;
                if (!frame_res.filtered) {
                    any_non_filtered = true;
                }
            } else if (first_error.empty() && !frame_res.error_message.empty()) {
                first_error = frame_res.error_message;
            }
            AppendRecognizedResultDedup(frame_res, seen_rows, seen_lines, merged);
        }
        merged.success = any_success;
        if (!any_success) {
            merged.error_message = first_error.empty() ? "Failed to recognize GIF frames" : first_error;
        } else if (enable_filter && !any_non_filtered && merged.full_text.empty()) {
            merged.filtered = true;
        }
        return merged;
    }

    if (IsFitsHeader(input.encoded_bytes, input.encoded_size)) {
        const cv::Mat fits_img = DecodeFitsFromMemory(input.encoded_bytes, input.encoded_size);
        if (fits_img.empty()) {
            result.error_message = "Failed to decode FITS image buffer";
            return result;
        }
        return RecognizeMat(fits_img, input.is_embedded);
    }

    if (ImageFilter::IsPixExtension(input.image_name)) {
        const cv::Mat pix_img = DecodeAliasPixFromMemory(input.encoded_bytes, input.encoded_size);
        if (pix_img.empty()) {
            result.error_message = "Failed to decode Alias PIX image buffer";
            return result;
        }
        return RecognizeMat(pix_img, input.is_embedded);
    }

    // Decode JPEG with IMREAD_COLOR so OpenCV honors EXIF orientation tags; preserve IMREAD_UNCHANGED
    // for PNG/WebP/TIFF so alpha-transparent backgrounds still composite cleanly over white.
    std::vector<uint8_t> wrapped_dib;
    cv::Mat decode_buf_view = buf_view;
    if (TryWrapHeaderlessDibAsBmp(input.encoded_bytes, input.encoded_size, wrapped_dib)) {
        decode_buf_view = cv::Mat(1, static_cast<int>(wrapped_dib.size()), CV_8UC1, wrapped_dib.data());
    }
    const int decode_flags = IsJpegHeader(input.encoded_bytes, input.encoded_size)
        ? cv::IMREAD_COLOR
        : cv::IMREAD_UNCHANGED;
    const cv::Mat raw_img = cv::imdecode(decode_buf_view, decode_flags);
    if (raw_img.empty()) {
        result.error_message = "Failed to decode image buffer";
        return result;
    }
    return RecognizeMat(raw_img, input.is_embedded);
}

} // namespace ocr
} // namespace doctotext_enh
