// Reads one record of the NTFS file table. Pure parsing, no disk access.
#pragma once
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace ntfs {

constexpr uint64_t kSlotMask = 0x0000FFFFFFFFFFFFull;
constexpr uint32_t slotOf(uint64_t reference) { return (uint32_t)(reference & kSlotMask); }

struct Name {
    uint32_t parent;
    std::string text;  // UTF-8.
};

struct Record {
    uint16_t seq = 0;
    bool dir = false;
    uint32_t base = 0;  // Non-zero when this record only continues another one.
    uint8_t flags = 0;  // core::Flag Hidden and System.
    uint32_t created = 0, modified = 0;
    bool hasTimes = false;
    std::optional<uint64_t> size;
    std::vector<Name> names;       // Without the short 8.3 names.
    std::vector<uint32_t> others;  // Other records holding parts of this file.
    bool othersElsewhere = false;  // That list is itself outside this record.
};

// `raw` is a record as it lies on the disk, whose sector ends still hold the
// check values NTFS puts there. Returns nothing for a free or damaged record.
std::optional<Record> parseRecord(uint8_t* data, size_t size, size_t sector, bool raw);

}  // namespace ntfs
