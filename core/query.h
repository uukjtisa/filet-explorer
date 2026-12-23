// The search box's language: words, wildcards, and field:value filters.
// Anything that doesn't parse is searched for as plain words, never an error.
#pragma once
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace core {

enum class Kind : uint8_t { Other, Image, Video, Audio, Document, Archive, App, Code, Folder };

Kind kindOf(std::string_view name, bool dir);
std::string_view extensionOf(std::string_view name);

struct Query {
    std::vector<std::string> words;  // Folded.
    std::vector<std::string> globs;  // Folded.
    std::vector<std::string> exts;   // Folded; any one of them.
    std::vector<Kind> kinds;         // Any one of them.
    std::vector<std::string> only;   // Files must be one of these, whatever else is asked.
    bool onlyFolders = false;
    std::optional<uint64_t> minSize, maxSize;
    std::optional<uint32_t> modifiedAfter, modifiedBefore, createdAfter;

    bool empty() const {
        return words.empty() && globs.empty() && exts.empty() && kinds.empty() && !minSize && !maxSize &&
               !modifiedAfter && !modifiedBefore && !createdAfter;
    }
};

// `now` is Unix seconds.
Query parse(std::string_view text, uint32_t now);

}  // namespace core
