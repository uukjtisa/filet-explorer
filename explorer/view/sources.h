// The slow ways to find files, used where the index can't answer: phones, and
// this PC while the index is missing. Each runs on a thread of its own and holds
// only the shared Walk, so one that hangs on a dead phone harms nothing.
#pragma once
#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "explorer/view/data.h"

namespace view {

struct Walk {
    struct Part {
        std::wstring root;  // "X:\\"
        uint32_t folders = 0;
        bool done = false, failed = false, native = false;
    };
    std::atomic<bool> cancel{false};
    std::mutex lock;
    std::vector<Part> parts;  // Fixed before any thread starts.
    std::vector<Row> rows;
    bool changed = false;
};

// Reads folder by folder, nearest first. `remember` sends each listing to the
// index service, so that the next search needn't ask the phone.
void walk(std::shared_ptr<Walk> w, size_t part, std::string query, bool remember);
// Windows' own search.
void native(std::shared_ptr<Walk> w, size_t part, std::wstring query, std::wstring folder);
// Remembers one folder that was just opened.
void rememberFolder(std::wstring folder);

Row rowOf(std::wstring path, bool dir, uint64_t size, uint32_t when);
uint32_t unixTime(FILETIME f);

}  // namespace view
