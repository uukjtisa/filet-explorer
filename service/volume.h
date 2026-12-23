// One NTFS drive: reads its whole file table once, then follows its change
// journal. Needs administrator rights. Only ever reads.
#pragma once
#include <windows.h>
#include <winioctl.h>

#include <atomic>
#include <functional>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "core/store.h"
#include "service/record.h"

namespace ntfs {

struct Journal {
    uint64_t id = 0;
    int64_t first = 0, next = 0;
};

enum class Follow { Current, Changed, Lost, Failed };

// What a file is now. Without a record, it is gone.
struct Change {
    uint32_t slot = 0;
    std::optional<Record> record;
};

class Volume {
public:
    Volume() = default;
    ~Volume();
    Volume(const Volume&) = delete;
    Volume& operator=(const Volume&) = delete;

    bool open(wchar_t letter);
    DWORD error() const { return m_error; }
    bool journal(Journal& out);

    // How far a running scan is, from 0 to 100. Any thread may ask.
    int progress() const { return m_progress; }

    // Fills the store from nothing. `resume` is where follow() goes on from.
    bool scan(core::Store& store, Journal& resume, const std::function<bool()>& enough = {});  // Ends early once `enough`.

    // Brings the store up to date. `Lost` means the journal no longer reaches
    // back that far, so only a new scan is right: nothing may be deleted for
    // merely not being seen.
    Follow follow(core::Store& store, Journal& at);

    // The same in two steps, so that the store only has to be locked for the
    // second. One call reads one stretch of the journal; `at` moves past it.
    Follow changes(Journal& at, std::vector<Change>& out);
    static void apply(core::Store& store, const std::vector<Change>& changes);

private:
    bool extents(std::vector<std::pair<int64_t, int64_t>>& out);
    enum class Read { Ok, Gone, Failed };
    Read readRecord(uint32_t slot, Record& out);

    HANDLE m_volume = INVALID_HANDLE_VALUE;
    wchar_t m_letter = 0;
    NTFS_VOLUME_DATA_BUFFER m_info{};
    std::vector<uint8_t> m_record, m_journal;
    DWORD m_error = 0;
    std::atomic<int> m_progress{0};
};

}  // namespace ntfs
