// Keeps what is on phones and other network drives in the index, by reading them
// folder by folder. One Explorer process does the reading; every window and app
// sees how far it is, and can stop it, through the registry.
#pragma once
#include <cstdint>
#include <deque>
#include <functional>
#include <string>
#include <vector>

namespace crawl {

enum State : uint32_t { Unread, Reading, Read, Away, NoIndex };

struct Drive {
    wchar_t letter = 0;
    State state = Unread;
    uint32_t folders = 0, files = 0;  // So far, or in the last full read.
    uint32_t took = 0, had = 0;       // Seconds the last full read needed, and its folders.
    uint64_t done = 0;                // When it ended, in Unix seconds.
    uint64_t held = 0;                // When the person stopped it.
    bool never = false, want = false;
    bool part = false;                // Something is left to read.
    bool offline = false;             // No drive now, as when the tool is closed. What was read stays.
    std::wstring name;                // What it was called.
};
std::vector<Drive> drives();  // The Filet drives, also those known from before that are offline.
bool offline(wchar_t letter);
// Whether this is a drive of Filet's. Other network drives are never read.
bool ours(wchar_t letter);

// Filet Desktop Network Tool, which makes drives of the phones on the network.
// Without it there is nothing to read.
struct Tool {
    bool there = false, running = false;
    std::wstring path, version;
};
Tool tool();
// Forgets how far each was, after the index was deleted.
void forget();
bool paused();
void pause(bool on);
void readNow(wchar_t letter);  // 0 for all but those never read.
void stop(wchar_t letter);
void never(wchar_t letter, bool on);
// Reads whenever it's time, until `wanted` says no.
void start(std::function<bool()> wanted);

// Whether it's this drive's turn at `now`.
bool due(const Drive& d, bool paused, bool keep, uint32_t every, uint64_t now);

// One pass over a drive, which can be left at any moment and gone on with.
struct Pass {
    std::deque<std::wstring> next;  // Folders still to read.
    uint32_t folders = 0, files = 0;
    int refused = 0;
};
enum class Step { More, Done, Away, NoIndex };
struct Item {
    std::wstring name;
    bool dir = false, link = false;
};
// Reads one folder. `list` returns a Windows error or 0; `keep` hands on what it
// listed last, false when nobody takes it.
Step step(Pass& p, const std::function<uint32_t(const std::wstring&, std::vector<Item>&)>& list, const std::function<bool(const std::wstring&)>& keep);

}  // namespace crawl
