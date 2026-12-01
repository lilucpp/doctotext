#include "ppocr_v6_engine.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <climits>
#include <cmath>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <numeric>
#include <sstream>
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
    for (int f = 0; f < frames && keyframes.size() < kMaxGifKeyframes; f += stride) {
        cv::Mat rgba(h, w, CV_8UC4, const_cast<stbi_uc*>(pixels.get() + static_cast<size_t>(f) * frame_bytes));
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
        cv::Mat rgba(h, w, CV_8UC4, const_cast<stbi_uc*>(pixels.get() + static_cast<size_t>(frames - 1) * frame_bytes));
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
        const auto& anchor = rows.back().front();
        const float overlap = std::min(anchor.bottom, entry.bottom) - std::max(anchor.top, entry.top);
        const float min_h = std::max(1.0f, std::min(anchor.bottom - anchor.top, entry.bottom - entry.top));
        if (overlap >= 0.45f * min_h) {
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
        heights.push_back(std::max(1.0f, e.bottom - e.top));
    }
    std::nth_element(heights.begin(), heights.begin() + heights.size() / 2, heights.end());
    return heights[heights.size() / 2];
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
        std::nth_element(widths.begin(), widths.begin() + widths.size() / 2, widths.end());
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
    return {};
}

void SortRegionReadingOrder(std::vector<BoxEntry>& region,
                            std::vector<BoxEntry>& ordered,
                            std::vector<size_t>& row_ids,
                            size_t& next_row_id,
                            int depth) {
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
    auto x_cols = TryCleanXSplit(region, median_h, reg_w);
    if (!x_cols.empty()) {
        for (auto& col : x_cols) {
            SortRegionReadingOrder(col, ordered, row_ids, next_row_id, depth + 1);
        }
        return;
    }

    // 2. If a few spanning headers/footers/page-numbers cross a dominant vertical gutter,
    //    peel Y-strips around them using a 1D crossing-count sweep and re-try X-split on
    //    consecutive non-crossing Y-blocks (accepted only if at least one block X-splits cleanly).
    if (region.size() >= 7) {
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
                        SortRegionReadingOrder(blk, ordered, row_ids, next_row_id, depth + 1);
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

std::vector<size_t> SortBoxesReadingOrder(std::vector<OcrBox>& boxes) {
    if (boxes.empty()) return {};

    std::vector<BoxEntry> entries;
    entries.reserve(boxes.size());
    for (size_t i = 0; i < boxes.size(); ++i) {
        if (boxes[i].points.size() < 4) continue;
        float min_x = boxes[i].points[0].x;
        float max_x = boxes[i].points[0].x;
        float min_y = boxes[i].points[0].y;
        float max_y = boxes[i].points[0].y;
        for (const auto& pt : boxes[i].points) {
            min_x = std::min(min_x, pt.x);
            max_x = std::max(max_x, pt.x);
            min_y = std::min(min_y, pt.y);
            max_y = std::max(max_y, pt.y);
        }
        entries.push_back({i, min_x, max_x, min_y, max_y});
    }

    std::vector<BoxEntry> ordered;
    ordered.reserve(entries.size());
    std::vector<size_t> row_ids;
    row_ids.reserve(entries.size());
    size_t next_row_id = 0;
    SortRegionReadingOrder(entries, ordered, row_ids, next_row_id, 0);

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

double EstimateSkewDeg(const std::vector<OcrBox>& boxes) {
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
        if (w >= h * 2.0 && w >= 35.0) {
            angles.push_back(std::atan2(dy, dx) * kRadToDeg);
        }
    }
    if (angles.size() < 2) return 0.0;
    std::nth_element(angles.begin(), angles.begin() + angles.size() / 2, angles.end());
    return angles[angles.size() / 2];
}

std::vector<cv::Rect> DetectWiredTableCells(const cv::Mat& bgr) {
    std::vector<cv::Rect> cells;
    if (bgr.empty() || bgr.cols < 120 || bgr.rows < 80) return cells;

    cv::Mat gray;
    if (bgr.channels() == 3) cv::cvtColor(bgr, gray, cv::COLOR_BGR2GRAY);
    else if (bgr.channels() == 4) cv::cvtColor(bgr, gray, cv::COLOR_BGRA2GRAY);
    else gray = bgr;

    cv::Mat dark;
    cv::adaptiveThreshold(gray, dark, 255, cv::ADAPTIVE_THRESH_MEAN_C, cv::THRESH_BINARY_INV, 15, 10);

    const int h_len = std::max(30, bgr.cols / 16);
    const int v_len = std::max(25, bgr.rows / 12);
    cv::Mat horiz, vert;
    cv::morphologyEx(dark, horiz, cv::MORPH_OPEN, cv::getStructuringElement(cv::MORPH_RECT, cv::Size(h_len, 1)));
    cv::morphologyEx(dark, vert, cv::MORPH_OPEN, cv::getStructuringElement(cv::MORPH_RECT, cv::Size(1, v_len)));

    if (cv::countNonZero(horiz) < bgr.cols || cv::countNonZero(vert) < bgr.rows) {
        return cells;
    }

    cv::Mat grid = horiz | vert;
    cv::dilate(grid, grid, cv::getStructuringElement(cv::MORPH_RECT, cv::Size(3, 3)));
    cv::Mat inv_grid = 255 - grid;

    std::vector<std::vector<cv::Point>> contours;
    std::vector<cv::Vec4i> hierarchy;
    cv::findContours(inv_grid, contours, hierarchy, cv::RETR_CCOMP, cv::CHAIN_APPROX_SIMPLE);

    for (size_t i = 0; i < contours.size(); ++i) {
        const cv::Rect r = cv::boundingRect(contours[i]);
        if (r.width < 20 || r.height < 18) continue;
        if (r.width > bgr.cols * 0.92 && r.height > bgr.rows * 0.92) continue;
        const double area = cv::contourArea(contours[i]);
        if (area < 0.85 * static_cast<double>(r.width) * static_cast<double>(r.height)) continue;
        cells.push_back(r);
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
        const cv::Point2i cpt(static_cast<int>(std::round(cx)), static_cast<int>(std::round(cy)));

        int best_ci = -1;
        int best_area = INT_MAX;
        for (size_t ci = 0; ci < boxes.size(); ++ci) {
            if (boxes[ci].rect.contains(cpt)) {
                const int area = boxes[ci].rect.area();
                if (area < best_area) {
                    best_area = area;
                    best_ci = static_cast<int>(ci);
                }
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
        if (std::abs(a->rect.y - b->rect.y) > 12) return a->rect.y < b->rect.y;
        return a->rect.x < b->rect.x;
    });

    std::vector<std::vector<CellBox*>> table_rows;
    for (CellBox* c : active) {
        if (table_rows.empty() || std::abs(c->rect.y - table_rows.back().front()->rect.y) > 15) {
            table_rows.push_back({c});
        } else {
            table_rows.back().push_back(c);
        }
    }

    auto line_y = [&](size_t li) -> float {
        return lines[li].box.points.empty() ? 0.0f : lines[li].box.points[0].y;
    };
    auto line_x = [&](size_t li) -> float {
        return lines[li].box.points.empty() ? 0.0f : lines[li].box.points[0].x;
    };

    struct OutputBlock {
        float y = 0.0f;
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
            std::sort(idxs.begin(), idxs.end(), [&](size_t i1, size_t i2) {
                const float y1 = line_y(i1), y2 = line_y(i2);
                if (std::abs(y1 - y2) > 8.0f) return y1 < y2;
                return line_x(i1) < line_x(i2);
            });
            std::string cell_txt;
            for (size_t idx : idxs) {
                if (!cell_txt.empty()) cell_txt += " ";
                cell_txt += lines[idx].text;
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

    // Group any non-table lines (e.g. titles/captions outside table borders) into visual rows
    if (!orphan_indices.empty()) {
        std::sort(orphan_indices.begin(), orphan_indices.end(), [&](size_t i1, size_t i2) {
            const float y1 = line_y(i1), y2 = line_y(i2);
            if (std::abs(y1 - y2) > 10.0f) return y1 < y2;
            return line_x(i1) < line_x(i2);
        });
        std::vector<std::vector<size_t>> orphan_rows;
        for (size_t idx : orphan_indices) {
            if (orphan_rows.empty() || std::abs(line_y(idx) - line_y(orphan_rows.back().front())) > 12.0f) {
                orphan_rows.push_back({idx});
            } else {
                orphan_rows.back().push_back(idx);
            }
        }
        for (auto& orow : orphan_rows) {
            std::sort(orow.begin(), orow.end(), [&](size_t i1, size_t i2) {
                return line_x(i1) < line_x(i2);
            });
            OutputBlock blk;
            blk.y = line_y(orow.front());
            for (size_t idx : orow) {
                if (!blk.text.empty()) blk.text += " ";
                blk.text += lines[idx].text;
            }
            if (!blk.text.empty()) {
                blocks.push_back(std::move(blk));
            }
        }
        std::stable_sort(blocks.begin(), blocks.end(), [](const OutputBlock& a, const OutputBlock& b) {
            return a.y < b.y;
        });
    }

    std::string out;
    for (const auto& blk : blocks) {
        if (!out.empty()) out += "\n";
        out += blk.text;
    }
    return out;
}

} // namespace

void PPOCRv6Engine::ApplyExtraOptions(const OcrBackendConfig& config) {
    auto_rotate_ = false;
    if (config.limit_side_len > 0) {
        spec_.limit_side_len = config.limit_side_len;
        spec_.embedded_limit_side_len = config.limit_side_len;
    }
    for (const auto& kv : config.extra_opts) {
        try {
            if (kv.first == "det_db_thresh") spec_.det_db_thresh = std::stof(kv.second);
            else if (kv.first == "det_box_thresh") spec_.det_box_thresh = std::stof(kv.second);
            else if (kv.first == "unclip_ratio") spec_.unclip_ratio = std::stof(kv.second);
            else if (kv.first == "limit_side_len") spec_.limit_side_len = std::stoi(kv.second);
            else if (kv.first == "embedded_limit_side_len") spec_.embedded_limit_side_len = std::stoi(kv.second);
            else if (kv.first == "max_side_limit") spec_.max_side_limit = std::stoi(kv.second);
            else if (kv.first == "rec_img_h") spec_.rec_img_h = std::stoi(kv.second);
            else if (kv.first == "cls_thresh") spec_.cls_thresh = std::stof(kv.second);
            else if (kv.first == "det_limit_type") spec_.det_limit_type = kv.second;
            else if (kv.first == "auto_rotate") {
                std::string low = kv.second;
                std::transform(low.begin(), low.end(), low.begin(),
                               [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                auto_rotate_ = (low == "1" || low == "true" || low == "yes" || low == "on");
            }
        } catch (...) {
            // Ignore malformed option value; keep validated spec default.
        }
    }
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
        if (!spec_.cls_model_path.empty()) {
            cls_helper_ = std::make_unique<OnnxRuntimeHelper>(spec_.cls_model_path, session_cfg);
        } else {
            cls_helper_.reset();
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
    std::vector<float> data(size_t{3} * h * w);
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
            const float* pred_row = pred + (bbox.y + y) * det_w + bbox.x;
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
            if (std::abs(a.x - b.x) > 1e-3f) return a.x < b.x;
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
    const int target_w = std::max(
        spec_.rec_min_w,
        static_cast<int>(static_cast<float>(crop.cols) * (static_cast<float>(target_h) / static_cast<float>(crop.rows))));
    auto rec_in = RecPreprocess(crop, target_h, target_w, spec_.rec_max_w, spec_.rec_color_order);
    const int cur_w = static_cast<int>(rec_in.size()) / (3 * target_h);

    std::vector<Ort::Value> rec_inputs;
    rec_inputs.push_back(rec_helper_->CreateTensor(rec_in, {1, 3, target_h, cur_w}));

    auto r_out = rec_helper_->Run(
        rec_helper_->GetInputNames(), rec_inputs, rec_helper_->GetOutputNames(), release_arena);
    const auto shape = OnnxRuntimeHelper::GetTensorShape(r_out[0]);
    if (shape.size() < 3) return false;

    const int T = static_cast<int>(shape[1]);
    const int C = static_cast<int>(shape[2]);
    const float* logits = r_out[0].GetTensorData<float>();

    float conf = 0.0f;
    std::string text = CtcDecode(logits, T, C, dict_, &conf);
    if (out_text) *out_text = std::move(text);
    if (out_conf) *out_conf = conf;
    return true;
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

        // Upscale tiny low-resolution images (e.g. 120x40 BMP) before Det+Rec to preserve tight glyph spacing.
        if (std::max(norm_bgr.cols, norm_bgr.rows) < 256) {
            cv::Mat upscaled;
            cv::resize(norm_bgr, upscaled, cv::Size(), 2.0, 2.0, cv::INTER_CUBIC);
            norm_bgr = std::move(upscaled);
        }

        const int limit_side = is_embedded ? spec_.embedded_limit_side_len : spec_.limit_side_len;
        std::vector<OcrBox> boxes;
        auto run_det = [&]() {
            double det_step_ms = 0.0;
            boxes = DetectTextBoxes(norm_bgr, limit_side, &det_step_ms);
            result.det_ms += det_step_ms;
            boxes.erase(std::remove_if(boxes.begin(), boxes.end(),
                                       [](const OcrBox& b) { return b.points.size() < 4; }),
                        boxes.end());
        };
        run_det();

        if (boxes.empty()) {
            result.success = true;
            result.total_ms = result.det_ms;
            return result;
        }

        auto top_sample_indices = [&](size_t max_k) {
            std::vector<size_t> by_len(boxes.size());
            std::iota(by_len.begin(), by_len.end(), 0);
            std::sort(by_len.begin(), by_len.end(), [&](size_t a, size_t b) {
                const float wa = std::hypot(boxes[a].points[1].x - boxes[a].points[0].x,
                                            boxes[a].points[1].y - boxes[a].points[0].y);
                const float ha = std::hypot(boxes[a].points[2].x - boxes[a].points[0].x,
                                            boxes[a].points[2].y - boxes[a].points[0].y);
                const float wb = std::hypot(boxes[b].points[1].x - boxes[b].points[0].x,
                                            boxes[b].points[1].y - boxes[b].points[0].y);
                const float hb = std::hypot(boxes[b].points[2].x - boxes[b].points[0].x,
                                            boxes[b].points[2].y - boxes[b].points[0].y);
                return std::max(wa, ha) > std::max(wb, hb);
            });
            if (by_len.size() > max_k) by_len.resize(max_k);
            return by_len;
        };

        const auto tr0 = std::chrono::high_resolution_clock::now();

        // Optional 360-deg enhanced rotation detection: vertical box check for 90/270 deg.
        if (auto_rotate_ && !boxes.empty()) {
            size_t vert_boxes = 0;
            for (const auto& b : boxes) {
                float min_x = b.points[0].x, max_x = b.points[0].x;
                float min_y = b.points[0].y, max_y = b.points[0].y;
                for (const auto& p : b.points) {
                    min_x = std::min(min_x, p.x); max_x = std::max(max_x, p.x);
                    min_y = std::min(min_y, p.y); max_y = std::max(max_y, p.y);
                }
                if ((max_y - min_y) > (max_x - min_x) * 1.5f) {
                    ++vert_boxes;
                }
            }
            if (vert_boxes * 2 > boxes.size()) {
                const auto samples = top_sample_indices(3);
                double sum0 = 0.0, sum180 = 0.0;
                size_t cnt0 = 0, cnt180 = 0;
                for (size_t idx : samples) {
                    std::string t;
                    float c = 0.0f;
                    if (RecognizeSingleBox(norm_bgr, boxes[idx], false, false, &t, &c) && !t.empty()) {
                        sum0 += c; ++cnt0;
                    }
                    if (RecognizeSingleBox(norm_bgr, boxes[idx], true, false, &t, &c) && !t.empty()) {
                        sum180 += c; ++cnt180;
                    }
                }
                const float c0 = cnt0 ? static_cast<float>(sum0 / cnt0) : 0.0f;
                const float c180 = cnt180 ? static_cast<float>(sum180 / cnt180) : 0.0f;
                const int fix_cw = (c180 > c0) ? 270 : 90;
                norm_bgr = Rotate90Step(norm_bgr, fix_cw);
                run_det();
            }
        }

        // Default Scheme A deskew: align tilted scans/photos (|theta| in [2, 65) deg) horizontally before Rec.
        if (boxes.size() >= 2) {
            const double skew = EstimateSkewDeg(boxes);
            if (std::abs(skew) >= 2.0 && std::abs(skew) < 65.0) {
                norm_bgr = RotateArbitraryWhite(norm_bgr, skew);
                run_det();
            }
        }

        std::vector<size_t> box_row_ids = SortBoxesReadingOrder(boxes);

        if (boxes.empty()) {
            result.success = true;
            result.total_ms = result.det_ms;
            return result;
        }

        if (config_.enable_filter && boxes.size() == 1) {
            const auto& pts = boxes[0].points;
            const float w = std::hypot(pts[1].x - pts[0].x, pts[1].y - pts[0].y);
            const float h = std::hypot(pts[2].x - pts[0].x, pts[2].y - pts[0].y);
            if (w * h < 200.0f || std::max(w, h) < 16.0f) {
                result.success = true;
                result.filtered = true;
                result.total_ms = result.det_ms;
                return result;
            }
        }

        struct CachedDecode {
            bool valid = false;
            std::string text;
            float conf = 0.0f;
        };
        std::vector<CachedDecode> cached(boxes.size());

        // Optional 360-deg enhanced rotation detection: Top-3 longest boxes 180-deg check (reused on 0-deg upright).
        if (auto_rotate_ && !boxes.empty()) {
            const auto samples = top_sample_indices(3);
            double sum0 = 0.0;
            size_t cnt0 = 0;
            for (size_t idx : samples) {
                std::string t;
                float c = 0.0f;
                if (RecognizeSingleBox(norm_bgr, boxes[idx], false, false, &t, &c)) {
                    cached[idx] = {true, t, c};
                    if (!t.empty()) { sum0 += c; ++cnt0; }
                }
            }
            const float avg0 = cnt0 ? static_cast<float>(sum0 / cnt0) : 0.0f;
            if (avg0 < 0.75f) {
                double sum180 = 0.0;
                size_t cnt180 = 0;
                for (size_t idx : samples) {
                    std::string t;
                    float c = 0.0f;
                    if (RecognizeSingleBox(norm_bgr, boxes[idx], true, false, &t, &c) && !t.empty()) {
                        sum180 += c; ++cnt180;
                    }
                }
                const float avg180 = cnt180 ? static_cast<float>(sum180 / cnt180) : 0.0f;
                if (avg180 > avg0 + 0.05f) {
                    norm_bgr = Rotate90Step(norm_bgr, 180);
                    run_det();
                    box_row_ids = SortBoxesReadingOrder(boxes);
                    cached.assign(boxes.size(), CachedDecode{});
                }
            }
        }

        const bool has_multiple_rows = !box_row_ids.empty() && box_row_ids.back() > box_row_ids.front();
        const auto box_h = [](const OcrBox& b) -> float {
            if (b.points.empty()) return 12.0f;
            float min_y = b.points[0].y, max_y = b.points[0].y;
            for (const auto& p : b.points) {
                min_y = std::min(min_y, p.y);
                max_y = std::max(max_y, p.y);
            }
            return std::max(1.0f, max_y - min_y);
        };
        const auto box_x_bounds = [](const OcrBox& b) -> std::pair<float, float> {
            if (b.points.empty()) return {0.0f, 0.0f};
            float min_x = b.points[0].x, max_x = b.points[0].x;
            for (const auto& p : b.points) {
                min_x = std::min(min_x, p.x);
                max_x = std::max(max_x, p.x);
            }
            return {min_x, max_x};
        };

        size_t last_emitted_row = SIZE_MAX;
        size_t last_emitted_idx = SIZE_MAX;
        for (size_t bi = 0; bi < boxes.size(); ++bi) {
            std::string text;
            float conf = 0.0f;
            if (bi < cached.size() && cached[bi].valid) {
                text = std::move(cached[bi].text);
                conf = cached[bi].conf;
            } else {
                const bool is_last_box = (bi + 1 == boxes.size());
                if (!RecognizeSingleBox(norm_bgr, boxes[bi], false, is_last_box, &text, &conf)) {
                    continue;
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
            if (!result.full_text.empty()) {
                if (cur_row == last_emitted_row) {
                    const char* sep = " ";
                    if (has_multiple_rows && last_emitted_idx < boxes.size()) {
                        const float prev_right = box_x_bounds(boxes[last_emitted_idx]).second;
                        const float cur_left = box_x_bounds(boxes[bi]).first;
                        const float min_h = std::min(box_h(boxes[last_emitted_idx]), box_h(boxes[bi]));
                        if (cur_left - prev_right > 1.8f * min_h) {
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

        // Reconstruct structured rows when clear wired table grid lines are detected.
        if (!result.lines.empty()) {
            const auto table_cells = DetectWiredTableCells(norm_bgr);
            if (!table_cells.empty()) {
                const std::string grid_text = FormatWiredTableOutput(table_cells, result.lines);
                if (!grid_text.empty()) {
                    result.full_text = grid_text;
                }
            }
        }

        const auto tr1 = std::chrono::high_resolution_clock::now();
        result.rec_ms = std::chrono::duration<double, std::milli>(tr1 - tr0).count();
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

    const FilterOptions filter_opts =
        input.is_embedded ? FilterOptions::EmbeddedDefaults() : FilterOptions::StandaloneDefaults();
    const ImageFilter filter(filter_opts);
    if (config_.enable_filter &&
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
            merged.success = true;
            for (const auto& page : pages) {
                AppendRecognizedResult(RecognizeMat(page, input.is_embedded), merged);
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
        merged.success = true;
        std::unordered_set<std::string> seen_rows;
        std::unordered_set<std::string> seen_lines;
        bool any_non_filtered = false;
        for (const auto& frame : gif_frames) {
            const OcrResult frame_res = RecognizeMat(frame, input.is_embedded);
            if (!frame_res.filtered) {
                any_non_filtered = true;
            }
            AppendRecognizedResultDedup(frame_res, seen_rows, seen_lines, merged);
        }
        if (config_.enable_filter && !any_non_filtered && merged.full_text.empty()) {
            merged.filtered = true;
        }
        return merged;
    }

    const cv::Mat raw_img = cv::imdecode(buf_view, cv::IMREAD_UNCHANGED);
    if (raw_img.empty()) {
        result.error_message = "Failed to decode image buffer";
        return result;
    }
    return RecognizeMat(raw_img, input.is_embedded);
}

} // namespace ocr
} // namespace doctotext_enh
