// What the folders of phones and other network drives held when somebody last
// looked. Nothing here ever reads such a drive: the page sends what it listed.
#pragma once
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "core/search.h"
#include "protocol/protocol.h"

namespace service {

class Remembered {
public:
    explicit Remembered(std::wstring file);
    ~Remembered();
    // Replaces what was known of one folder. False for a path that isn't one.
    bool put(protocol::Listing listing);
    // Adds the matches to `out` and returns how many there are.
    uint32_t search(const core::Query& q, std::string_view under, uint32_t limit,
                    std::vector<std::pair<uint64_t, protocol::Hit>>& out, uint32_t drives = 0,
                    core::Order order = core::Order::Relevance, bool skipNoise = false) const;
    // Adds how many there are of each kind on these drives, bit 0 being A:.
    void counts(uint32_t drives, uint32_t (&add)[9]) const;
    void save();
    // Off, it forgets everything and takes nothing in.
    void keep(bool on);

private:
    struct Folder {
        protocol::Listing listing;
        uint64_t used = 0;
    };
    void load();
    void trim();
    std::wstring m_file;
    mutable std::mutex m_lock;
    std::map<std::string, Folder> m_folders;  // By folded path ending in a backslash.
    struct Kinds {
        uint32_t of[9] = {};
    };
    mutable std::map<char, Kinds> m_kinds;
    mutable uint64_t m_countedAt = 0;
    mutable bool m_uncounted = true;
    size_t m_entries = 0;
    uint64_t m_clock = 0;
    bool m_dirty = false, m_off = false;
    unsigned long long m_saved = 0;
};

}  // namespace service
