#pragma once
#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

#include "core/match.h"
#include "core/query.h"
#include "core/store.h"

namespace core {

enum class Order : uint8_t { Relevance, NewestCreated, NewestModified, Name, Largest };

// By letters, whatever their case.
bool nameBefore(std::string_view a, std::string_view b);

struct Options {
    Order order = Order::Relevance;
    uint32_t limit = 500;
    uint32_t under = 0;          // Only files below this folder's slot; 0 for the whole drive.
    uint32_t now = 0;            // Unix seconds, for ranking by age.
    bool hidden = false;         // Also files that are hidden or inside a hidden folder.
    bool skipNoise = false;      // Leaves out Windows, AppData, caches and build folders.
    const std::atomic<bool>* cancel = nullptr;
};

struct Hit {
    uint32_t slot = 0;
    int32_t link = -1;  // Index into Store::links(), or -1 for the file's first name.
    Rank rank = Rank::None;
    uint64_t score = 0;  // Smaller is better.
};

struct Results {
    std::vector<Hit> hits;
    uint32_t total = 0;  // Everything that matched, also past the limit.
    bool cancelled = false;
};

// A file that isn't in a Store: one on a phone, or found by a live walk.
struct Candidate {
    std::string_view name;
    bool dir = false;
    uint64_t size = 0;
    uint32_t modified = 0, created = 0;
};
// The same gate the index uses. Rank::None means it doesn't belong.
Rank test(const Query& query, const Candidate& file, bool typos = false);

Results search(const Store& store, const Query& query, const Options& options);

struct Counts {
    uint32_t of[9] = {};
};
Counts countKinds(const Store& store);

}  // namespace core
