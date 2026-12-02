#include "model_locator.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#elif defined(__APPLE__)
#include <mach-o/dyld.h>
#else
#include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace doctotext_enh {
namespace ocr {

namespace {

std::string Trim(const std::string& s) {
    const size_t first = s.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) {
        return "";
    }
    const size_t last = s.find_last_not_of(" \t\r\n");
    return s.substr(first, last - first + 1);
}

std::string ToLower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

bool ParseBool(const std::string& val, bool fallback) {
    const std::string low = ToLower(Trim(val));
    if (low == "1" || low == "true" || low == "yes" || low == "on") return true;
    if (low == "0" || low == "false" || low == "no" || low == "off") return false;
    return fallback;
}

bool ExistsRegular(const fs::path& p) {
    std::error_code ec;
    return fs::is_regular_file(p, ec);
}

bool ExistsDir(const fs::path& p) {
    std::error_code ec;
    return fs::is_directory(p, ec);
}

std::string ResolveRelative(const fs::path& base, const std::string& raw_rel) {
    if (raw_rel.empty()) return "";
    fs::path p = fs::u8path(raw_rel);
    if (p.is_relative()) {
        p = base / p;
    }
    return p.lexically_normal().u8string();
}

std::string FindModelByRole(const fs::path& base_dir, const std::string& role, const std::string& profile) {
    // Prefer exact PP-OCRv6_<profile>_<role>_onnx/inference.onnx, then generic patterns.
    const std::vector<std::string> exact_candidates = {
        "PP-OCRv6_" + profile + "_" + role + "_onnx/inference.onnx",
        "PP-OCRv6_" + role + "_onnx/inference.onnx",
        role + "/inference.onnx",
        role + ".onnx",
        "inference_" + role + ".onnx"
    };
    for (const auto& rel : exact_candidates) {
        fs::path p = base_dir / fs::u8path(rel);
        if (ExistsRegular(p)) {
            return p.lexically_normal().u8string();
        }
    }

    // Fallback: scan immediate subdirectories containing _<role> or <role>
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(base_dir, ec)) {
        if (!entry.is_directory(ec)) continue;
        const std::string dir_name = ToLower(entry.path().filename().u8string());
        if (dir_name.find("_" + role) != std::string::npos || dir_name == role) {
            fs::path inf = entry.path() / "inference.onnx";
            if (ExistsRegular(inf)) {
                return inf.lexically_normal().u8string();
            }
        }
    }
    return "";
}

std::string FindDictFile(const fs::path& base_dir, const fs::path& rec_dir) {
    std::vector<fs::path> candidates;
    if (!rec_dir.empty()) {
        candidates.push_back(rec_dir / "chars.txt");
        candidates.push_back(rec_dir / "dict.txt");
        candidates.push_back(rec_dir / "ppocr_keys_v1.txt");
    }
    candidates.push_back(base_dir / "chars.txt");
    candidates.push_back(base_dir / "dict.txt");
    candidates.push_back(base_dir / "ppocr_keys_v1.txt");

    for (const auto& p : candidates) {
        if (ExistsRegular(p)) {
            return p.lexically_normal().u8string();
        }
    }
    return "";
}

bool HasRequiredPPOCRFiles(const fs::path& dir, const std::string& profile) {
    if (!ExistsDir(dir)) return false;
    if (ExistsRegular(dir / "model.ini")) return true;
    const std::string det = FindModelByRole(dir, "det", profile);
    const std::string rec = FindModelByRole(dir, "rec", profile);
    return !det.empty() && !rec.empty();
}

void ApplyModelIni(const fs::path& base_dir, const fs::path& ini_path, PPOCRProfileSpec& spec) {
    std::ifstream ifs(ini_path);
    if (!ifs.is_open()) return;

    std::string line;
    while (std::getline(ifs, line)) {
        const std::string cleaned = Trim(line);
        if (cleaned.empty() || cleaned[0] == '#' || cleaned[0] == ';' || cleaned[0] == '[') {
            continue;
        }
        const size_t eq = cleaned.find('=');
        if (eq == std::string::npos) continue;

        const std::string key = ToLower(Trim(cleaned.substr(0, eq)));
        const std::string val = Trim(cleaned.substr(eq + 1));

        auto parse_pos_int = [&](int& target, const std::string& s) {
            const int parsed = std::stoi(s);
            if (parsed <= 0) {
                throw std::out_of_range("must be > 0");
            }
            target = parsed;
        };

        try {
            if (key == "det_model") spec.det_model_path = ResolveRelative(base_dir, val);
            else if (key == "rec_model") spec.rec_model_path = ResolveRelative(base_dir, val);
            else if (key == "cls_model") spec.cls_model_path = ResolveRelative(base_dir, val);
            else if (key == "dict") spec.dict_path = ResolveRelative(base_dir, val);
            else if (key == "dict_has_blank_at_0") spec.dict_has_blank_at_0 = ParseBool(val, spec.dict_has_blank_at_0);
            else if (key == "append_space_to_dict") spec.append_space_to_dict = ParseBool(val, spec.append_space_to_dict);
            else if (key == "color_order" || key == "det_color_order") spec.det_color_order = val;
            else if (key == "rec_color_order") spec.rec_color_order = val;
            else if (key == "det_limit_type") spec.det_limit_type = ToLower(val);
            else if (key == "limit_side_len") parse_pos_int(spec.limit_side_len, val);
            else if (key == "embedded_limit_side_len") parse_pos_int(spec.embedded_limit_side_len, val);
            else if (key == "max_side_limit") parse_pos_int(spec.max_side_limit, val);
            else if (key == "det_db_thresh") spec.det_db_thresh = std::stof(val);
            else if (key == "det_box_thresh") spec.det_box_thresh = std::stof(val);
            else if (key == "unclip_ratio") spec.unclip_ratio = std::stof(val);
            else if (key == "rec_img_h") parse_pos_int(spec.rec_img_h, val);
            else if (key == "rec_min_w") parse_pos_int(spec.rec_min_w, val);
            else if (key == "rec_max_w") parse_pos_int(spec.rec_max_w, val);
            else if (key == "cls_thresh") spec.cls_thresh = std::stof(val);
        } catch (const std::exception& ex) {
            std::cerr << "[doctotext-enh] Warning: ignoring malformed model.ini option \""
                      << key << "\"=\"" << val << "\" (" << ex.what() << "); keeping default.\n";
        }
    }
    spec.rec_img_h = std::max(1, spec.rec_img_h);
    spec.rec_min_w = std::max(1, spec.rec_min_w);
    spec.rec_max_w = std::max(spec.rec_min_w, spec.rec_max_w);
    spec.limit_side_len = std::max(32, spec.limit_side_len);
    spec.embedded_limit_side_len = std::max(32, spec.embedded_limit_side_len);
}

} // namespace

std::string ModelLocator::GetExecutableDir() {
#ifdef _WIN32
    std::vector<wchar_t> buf(32768, L'\0');
    const DWORD len = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
    if (len == 0 || len >= buf.size()) {
        return "";
    }
    fs::path p(std::wstring(buf.data(), len));
    return p.parent_path().u8string();
#elif defined(__APPLE__)
    uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    if (size == 0) return "";
    std::string buf(size, '\0');
    if (_NSGetExecutablePath(&buf[0], &size) != 0) {
        return "";
    }
    std::error_code ec;
    fs::path p = fs::canonical(fs::u8path(buf.c_str()), ec);
    return ec ? "" : p.parent_path().u8string();
#else
    std::error_code ec;
    fs::path p = fs::read_symlink("/proc/self/exe", ec);
    return ec ? "" : p.parent_path().u8string();
#endif
}

PPOCRProfileSpec ModelLocator::PresetForProfile(const std::string& profile) {
    PPOCRProfileSpec spec;
    const std::string low = ToLower(Trim(profile));
    spec.profile_name = low.empty() ? "tiny" : low;

    if (spec.profile_name == "medium") {
        spec.limit_side_len = 960;
        spec.embedded_limit_side_len = 768;
        spec.max_side_limit = 2560;
    } else if (spec.profile_name == "high" || spec.profile_name == "server") {
        spec.limit_side_len = 1280;
        spec.embedded_limit_side_len = 960;
        spec.max_side_limit = 3200;
    } else {
        spec.limit_side_len = 960;
        spec.embedded_limit_side_len = 640;
        spec.max_side_limit = 2048;
    }
    return spec;
}

std::string ModelLocator::ResolveModelDir(const std::string& explicit_dir, const std::string& profile) {
    const std::string prof = profile.empty() ? "tiny" : ToLower(Trim(profile));
    std::vector<fs::path> candidates;

    auto add_root = [&](const fs::path& root) {
        if (root.empty()) return;
        candidates.push_back(root / prof);
        candidates.push_back(root);
    };

    auto read_env = [](const char* var_name) -> std::string {
        static std::mutex env_mutex;
        std::lock_guard<std::mutex> lock(env_mutex);
#ifdef _WIN32
        const std::string name_str(var_name ? var_name : "");
        const std::wstring wname(name_str.begin(), name_str.end());
        const wchar_t* wval = _wgetenv(wname.c_str()); // NOLINT(concurrency-mt-unsafe)
        return (wval && *wval) ? fs::path(wval).u8string() : std::string();
#else
        const char* val = std::getenv(var_name); // NOLINT(concurrency-mt-unsafe)
        return val ? std::string(val) : std::string();
#endif
    };

    if (!explicit_dir.empty()) {
        add_root(fs::u8path(explicit_dir));
    }
    if (const std::string env_dir = read_env("DOCTOTEXT_OCR_MODELS"); !env_dir.empty()) {
        add_root(fs::u8path(env_dir));
    }
    if (const std::string env_ppocr = read_env("PPOCR_MODELS_DIR"); !env_ppocr.empty()) {
        add_root(fs::u8path(env_ppocr));
    }

    const std::string exe_dir_str = GetExecutableDir();
    if (!exe_dir_str.empty()) {
        const fs::path exe_dir = fs::u8path(exe_dir_str);
        add_root(exe_dir / "models" / "ppocr_v6");
        add_root(exe_dir / ".." / "models" / "ppocr_v6");
        add_root(exe_dir / ".." / ".." / "models" / "ppocr_v6");
        add_root(exe_dir / ".." / "share" / "doctotext-enh" / "models" / "ppocr_v6");
    }

    add_root(fs::path("models") / "ppocr_v6");
    add_root(fs::path("..") / "models" / "ppocr_v6");
    add_root(fs::path("..") / ".." / "models" / "ppocr_v6");

    for (const auto& cand : candidates) {
        if (HasRequiredPPOCRFiles(cand, prof)) {
            return cand.lexically_normal().u8string();
        }
    }
    return "";
}

bool ModelLocator::ResolvePPOCRFiles(const std::string& model_dir,
                                     const std::string& profile,
                                     PPOCRProfileSpec& out_spec,
                                     std::string* out_err) {
    out_spec = PresetForProfile(profile);
    if (model_dir.empty()) {
        if (out_err) *out_err = "PP-OCRv6 model directory not found";
        return false;
    }

    const fs::path base_dir = fs::u8path(model_dir);
    if (!ExistsDir(base_dir)) {
        if (out_err) *out_err = "Model directory does not exist: " + model_dir;
        return false;
    }

    const fs::path ini_path = base_dir / "model.ini";
    if (ExistsRegular(ini_path)) {
        ApplyModelIni(base_dir, ini_path, out_spec);
    }

    if (out_spec.det_model_path.empty()) {
        out_spec.det_model_path = FindModelByRole(base_dir, "det", out_spec.profile_name);
    }
    if (out_spec.rec_model_path.empty()) {
        out_spec.rec_model_path = FindModelByRole(base_dir, "rec", out_spec.profile_name);
    }
    if (out_spec.cls_model_path.empty()) {
        out_spec.cls_model_path = FindModelByRole(base_dir, "cls", out_spec.profile_name);
    }
    if (out_spec.dict_path.empty()) {
        const fs::path rec_dir = out_spec.rec_model_path.empty()
                                     ? fs::path()
                                     : fs::u8path(out_spec.rec_model_path).parent_path();
        out_spec.dict_path = FindDictFile(base_dir, rec_dir);
    }

    if (!ExistsRegular(fs::u8path(out_spec.det_model_path))) {
        if (out_err) *out_err = "Detection ONNX model missing in: " + model_dir;
        return false;
    }
    if (!ExistsRegular(fs::u8path(out_spec.rec_model_path))) {
        if (out_err) *out_err = "Recognition ONNX model missing in: " + model_dir;
        return false;
    }
    if (!ExistsRegular(fs::u8path(out_spec.dict_path))) {
        if (out_err) *out_err = "Character dictionary missing in: " + model_dir;
        return false;
    }
    return true;
}

} // namespace ocr
} // namespace doctotext_enh
