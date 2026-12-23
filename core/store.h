// One drive's files, held in memory. A file's slot is its number in the NTFS
// file table, so no lookup map is needed: a change names its slot directly.
#pragma once
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace core {

enum Flag : uint8_t { InUse = 1, Dir = 2, Ascii = 4, Hidden = 8, System = 16, Linked = 32 };

struct FileInfo {
    uint32_t parent = 0;
    uint16_t seq = 0;
    uint8_t flags = 0;
    uint64_t size = 0;
    uint32_t modified = 0;  // Unix seconds.
    uint32_t created = 0;
};

// A second name for a file that has several (a hard link).
struct Link {
    uint32_t slot = 0;
    uint32_t parent = 0;
    uint32_t name = 0;
};

class Store {
public:
    void reset(uint32_t slots);
    void put(uint32_t slot, const FileInfo& info, std::string_view name);
    void addLink(uint32_t slot, uint32_t parent, std::string_view name);
    void remove(uint32_t slot);

    uint32_t slots() const { return (uint32_t)m_files.size(); }
    uint32_t count() const { return m_count; }
    bool has(uint32_t s) const { return s < m_files.size() && (m_files[s].flags & InUse); }
    uint8_t flags(uint32_t s) const { return m_files[s].flags; }
    uint16_t seq(uint32_t s) const { return m_files[s].seq; }
    uint32_t parent(uint32_t s) const { return m_files[s].parent; }
    uint32_t modified(uint32_t s) const { return m_files[s].modified; }
    uint32_t created(uint32_t s) const { return m_files[s].created; }
    uint64_t size(uint32_t s) const { return m_files[s].sizeLow | (uint64_t(m_files[s].sizeHigh) << 32); }
    std::string_view name(uint32_t s) const { return at(m_files[s].name); }
    std::string_view nameAt(uint32_t offset) const { return at(offset); }
    const std::vector<Link>& links() const { return m_links; }

    // "\Users\me\file.txt", without the drive letter. Empty when a folder
    // above the file isn't known.
    std::string path(uint32_t slot) const;
    std::string linkPath(const Link& link) const;

    size_t bytes() const;
    void compact();  // Drops the names of removed files and spare capacity.
    bool wantsCompact() const { return m_wasted > 8u << 20 && m_wasted > m_names.size() / 4; }

    bool save(const std::wstring& file, uint64_t journalId, int64_t nextUsn) const;
    bool load(const std::wstring& file, uint64_t& journalId, int64_t& nextUsn);

    static constexpr uint32_t Root = 5;  // NTFS's own number for the top folder.

private:
    struct File {
        uint32_t parent, name, sizeLow, modified, created;
        uint16_t seq;
        uint8_t sizeHigh, flags;
    };
    static_assert(sizeof(File) == 24);

    std::string_view at(uint32_t offset) const;
    uint32_t append(std::string_view name);
    std::string climb(uint32_t parent, std::string_view name) const;

    std::vector<File> m_files;
    std::vector<char> m_names;  // Each name: two length bytes, then UTF-8.
    std::vector<Link> m_links;
    uint32_t m_count = 0;
    size_t m_wasted = 0;
};

}  // namespace core
