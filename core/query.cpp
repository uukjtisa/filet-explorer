#include "core/query.h"

#include <algorithm>
#include <charconv>
#include <unordered_map>

#include "core/match.h"

namespace core {
namespace {

const std::unordered_map<std::string_view, Kind>& extensions() {
    static const auto map = [] {
        std::unordered_map<std::string_view, Kind> m;
        auto add = [&](Kind k, std::initializer_list<std::string_view> list) {
            for (auto e : list) m.emplace(e, k);
        };
        add(Kind::Image, {"jpg", "jpeg", "png", "gif", "webp", "bmp", "heic", "heif", "avif", "tif", "tiff", "svg",
                          "ico", "psd", "raw", "cr2", "nef", "arw", "dng"});
        add(Kind::Video, {"mp4", "mkv", "mov", "avi", "webm", "wmv", "m4v", "flv", "3gp", "mpg", "mpeg", "m2ts"});
        add(Kind::Audio, {"mp3", "wav", "flac", "m4a", "ogg", "opus", "aac", "wma", "aiff", "mid", "midi", "amr"});
        add(Kind::Document, {"pdf", "doc", "docx", "ppt", "pptx", "xls", "xlsx", "xlsm", "odt", "ods", "odp", "rtf",
                             "txt", "md", "csv", "epub"});
        add(Kind::Archive, {"zip", "rar", "7z", "tar", "gz", "bz2", "xz", "tgz", "zst", "iso", "cab"});
        add(Kind::App, {"exe", "msi", "msix", "appx", "apk", "xapk", "apkm", "apks", "aab", "jar"});
        add(Kind::Code, {"c", "h", "cpp", "hpp", "cc", "cs", "java", "kt", "kts", "py", "js", "mjs", "ts", "tsx",
                         "jsx", "html", "css", "json", "xml", "yml", "yaml", "toml", "rs", "go", "lua", "sh", "ps1",
                         "bat", "cmd", "sql", "ino", "gradle"});
        return m;
    }();
    return map;
}

std::optional<Kind> kindNamed(std::string_view s) {
    static const std::unordered_map<std::string_view, Kind> names{
        {"image", Kind::Image},       {"images", Kind::Image},     {"photo", Kind::Image},
        {"photos", Kind::Image},      {"picture", Kind::Image},    {"pictures", Kind::Image},
        {"video", Kind::Video},       {"videos", Kind::Video},     {"movie", Kind::Video},
        {"movies", Kind::Video},      {"audio", Kind::Audio},      {"music", Kind::Audio},
        {"song", Kind::Audio},        {"songs", Kind::Audio},      {"document", Kind::Document},
        {"documents", Kind::Document}, {"doc", Kind::Document},    {"docs", Kind::Document},
        {"archive", Kind::Archive},   {"archives", Kind::Archive}, {"app", Kind::App},
        {"apps", Kind::App},          {"code", Kind::Code},        {"folder", Kind::Folder},
        {"folders", Kind::Folder}};
    auto it = names.find(s);
    return it == names.end() ? std::nullopt : std::optional(it->second);
}

std::optional<double> number(std::string_view s, std::string_view& rest) {
    double v = 0;
    auto [end, error] = std::from_chars(s.data(), s.data() + s.size(), v);
    if (error != std::errc{} || v < 0) return std::nullopt;
    rest = s.substr(end - s.data());
    return v;
}

std::optional<uint64_t> bytes(std::string_view s) {
    std::string_view unit;
    auto v = number(s, unit);
    if (!v) return std::nullopt;
    double scale;
    if (unit.empty() || unit == "b") scale = 1;
    else if (unit == "k" || unit == "kb") scale = 1024.0;
    else if (unit == "m" || unit == "mb") scale = 1048576.0;
    else if (unit == "g" || unit == "gb") scale = 1073741824.0;
    else return std::nullopt;
    if (*v * scale > 1e18) return std::nullopt;
    return (uint64_t)(*v * scale);
}

std::optional<uint32_t> age(std::string_view s) {
    if (s == "today") return 86400;
    if (s == "week") return 7 * 86400;
    if (s == "month") return 30 * 86400;
    if (s == "year") return 365 * 86400;
    std::string_view unit;
    auto v = number(s, unit);
    if (!v) return std::nullopt;
    double scale;
    if (unit == "h") scale = 3600;
    else if (unit == "d" || unit.empty()) scale = 86400;
    else if (unit == "w") scale = 7 * 86400.0;
    else if (unit == "m") scale = 30 * 86400.0;
    else if (unit == "y") scale = 365 * 86400.0;
    else return std::nullopt;
    if (*v * scale > 4e9) return std::nullopt;
    return (uint32_t)(*v * scale);
}

std::vector<std::string_view> list(std::string_view s) {
    std::vector<std::string_view> out;
    while (!s.empty()) {
        size_t c = s.find(',');
        auto part = s.substr(0, c);
        if (!part.empty()) out.push_back(part);
        if (c == std::string_view::npos) break;
        s.remove_prefix(c + 1);
    }
    return out;
}

bool field(Query& q, std::string_view name, std::string_view value, uint32_t now) {
    if (value.empty()) return false;
    if (name == "ext") {
        for (auto e : list(value)) {
            if (e.front() == '.') e.remove_prefix(1);
            if (!e.empty()) q.exts.emplace_back(e);
        }
        return !q.exts.empty();
    }
    if (name == "only") {
        if (value == "folders") return q.onlyFolders = true;
        for (auto e : list(value)) q.only.emplace_back(e);
        return true;
    }
    if (name == "type") {
        for (auto t : list(value)) {
            if (auto k = kindNamed(t)) q.kinds.push_back(*k);
            else q.exts.emplace_back(t);
        }
        return true;
    }
    char op = value.front();
    if (op == '<' || op == '>') value.remove_prefix(1);
    if (name == "size") {
        auto n = bytes(value);
        if (!n) return false;
        (op == '<' ? q.maxSize : q.minSize) = *n;
        return true;
    }
    if (name == "modified" || name == "new") {
        auto a = age(value);
        if (!a) return false;
        uint32_t when = *a < now ? now - *a : 0;
        if (name == "new") q.createdAfter = when;
        else (op == '>' ? q.modifiedBefore : q.modifiedAfter) = when;
        return true;
    }
    return false;
}

}  // namespace

std::string_view extensionOf(std::string_view name) {
    size_t dot = name.rfind('.');
    return dot == std::string_view::npos || dot == 0 ? std::string_view{} : name.substr(dot + 1);
}

Kind kindOf(std::string_view name, bool dir) {
    if (dir) return Kind::Folder;
    auto e = extensionOf(name);
    if (e.empty() || e.size() > 5) return Kind::Other;
    char low[5];
    for (size_t i = 0; i < e.size(); i++) low[i] = e[i] >= 'A' && e[i] <= 'Z' ? char(e[i] + 32) : e[i];
    auto it = extensions().find({low, e.size()});
    return it == extensions().end() ? Kind::Other : it->second;
}

Query parse(std::string_view text, uint32_t now) {
    std::string s = fold(text);
    std::vector<std::string> tokens;
    std::string cur;
    bool quoted = false;
    for (char c : s) {
        if (c == '"') quoted = !quoted;
        else if (!quoted && (c == ' ' || c == '\t')) {
            // "ext: pdf" is "ext:pdf".
            bool open = cur == "ext:" || cur == "type:" || cur == "size:" || cur == "modified:" || cur == "new:";
            if (!cur.empty() && !open) tokens.push_back(std::exchange(cur, {}));
        } else cur += c;
    }
    if (!cur.empty()) tokens.push_back(cur);

    Query q;
    for (auto& t : tokens) {
        size_t colon = t.find(':');
        if (colon != std::string::npos && colon > 0) {
            std::string_view v = t, name = v.substr(0, colon), value = v.substr(colon + 1);
            if (field(q, name, value, now)) continue;
            bool known = name == "ext" || name == "type" || name == "size" || name == "modified" || name == "new";
            if (known && value.empty()) continue;  // Still being typed.
        }
        if (t.find_first_of("*?") != std::string::npos) q.globs.push_back(t);
        else q.words.push_back(t);
    }
    return q;
}

}  // namespace core
