// Everything the page shows, gathered off the UI thread. A drive or service
// that doesn't answer only leaves its own part empty.
#pragma once
#include <windows.h>

#include <atomic>
#include <condition_variable>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "explorer/view/crawl.h"
#include "protocol/protocol.h"

namespace view {

struct Place {
    std::wstring name, path, system;
    HBITMAP icon = nullptr;  // 32-bit with alpha, owned by the list it's in.
    bool network = false, sized = false, asking = false, away = false;
    uint64_t total = 0, free = 0;
};
using Places = std::shared_ptr<const std::vector<Place>>;

struct Row {
    std::wstring path, name, folder;
    uint64_t size = 0;
    uint32_t when = 0;  // Unix seconds.
    bool dir = false;
    int kind = 0;  // core::Kind
    bool remembered = false;  // From a phone, and not seen there just now.
};

struct Home {
    std::vector<Row> fresh, opened;
    uint32_t counts[9] = {};
    bool counted = false;
    uint64_t binned = 0, binSize = 0;  // What is in the Recycle Bin.
};

struct Status {
    bool known = false;  // Asked at least once.
    bool running = false, ready = false;
    int percent = 0;
    uint64_t files = 0;
    std::vector<crawl::Drive> network;  // How far their reading is.
    bool paused = false, off = false;  // Off: the person deleted the index.
    crawl::Tool tool;
    uint64_t networkAt = 0;  // The tick when that was looked at.
};

struct Found {
    std::wstring query, key;
    std::vector<Row> rows;
    uint32_t total = 0;
    uint64_t bytes = 0;  // Of all of them, for the Recycle Bin.
    bool partial = false, answered = false, checked = false, busy = false, helped = false;
    // With phones in reach the rows are grouped, in this order.
    struct Group {
        std::wstring label, note;
        int rows = 0;
        bool bad = false;
    };
    std::vector<Group> groups;
};

struct Ask {
    std::wstring query, under;
    uint32_t drives = 0;
    bool recent = false;  // Recently opened, which the index doesn't know about.
    bool phones = false;  // Everywhere: also ask the phones, live.
    // For a page of its own: any number of rows, in the order asked for.
    bool own = false;
    protocol::Order order = protocol::Order::NewestModified;
    uint32_t want = 0;
    std::wstring key;  // Tells one list from another.
    int kind = 0;      // In the Recycle Bin: a core::Kind, 8 for folders, 9 for the rest, 0 for all.
};

std::wstring wide(std::string_view s);
std::string narrow(std::wstring_view s);

// Calls back on its own threads; the window posts itself a message from there.
class Data {
public:
    // `watched` says whether anybody is looking; the lists rest otherwise.
    Data(std::function<void()> changed, std::function<bool()> watched);
    ~Data();
    void refresh();
    // These files aren't there any more. They leave the lists at once, though the
    // index hears of it a moment later.
    void gone(const std::vector<std::wstring>& paths);
    // Asks for the shown results again.
    void again();
    // What may be shown: "srt,vtt", "folders", or anything when empty.
    void only(const std::wstring& what);
    void search(const Ask& ask);

#ifdef FEX_DEMO  // Pictures for the public show made-up files: scripts/demo.cpp.
    Places places() const;
    std::shared_ptr<const std::vector<Row>> soon() const { return nullptr; }
    std::shared_ptr<const Home> home() const;
    std::shared_ptr<const Found> found() const;
    Status status() const;
#else
    Places places() const { return read(m_places); }
    // The newest photos and videos, whose pictures are made before they are asked for.
    std::shared_ptr<const std::vector<Row>> soon() const { return read(m_soon); }
    std::shared_ptr<const Home> home() const { return read(m_home); }
    std::shared_ptr<const Found> found() const { return read(m_found); }
    Status status() const { std::lock_guard g(m_lock); return m_status; }
#endif

private:
    struct Shared;
    // What the last page showed, for the next one to start with.
    struct Last {
        std::mutex lock;
        std::shared_ptr<Shared> shared;
        Places places;
        std::shared_ptr<const Home> home;
        Status status;
    };
    static Last& last();
    template <class T>
    T read(const T& v) const { std::lock_guard g(m_lock); return v; }
    void loadPlaces();
    void loadHome();
    void loadSizes();
    void searching();
    void binned(const Ask& ask);
    bool stale() const { std::lock_guard g(m_lock); return m_asked || m_stop; }
    void publish(const Found& f);

    mutable std::mutex m_lock;
    std::condition_variable m_wake;
    std::function<void()> m_changed;
    std::function<bool()> m_watched;
    std::vector<Row> m_opened;
    uint64_t m_openedAt = 0;
    crawl::Tool m_tool;  // Only the home thread uses these two.
    uint64_t m_toolAt = 0;
    Places m_places;
    std::shared_ptr<const Home> m_home;
    std::shared_ptr<const Found> m_found;
    Status m_status;
    Ask m_ask;
    std::map<std::wstring, uint64_t> m_gone;  // Just deleted or moved away, and since when.
    void leaveOut(std::vector<Row>& rows) const;
    void leaveOut(Found& f) const;
    std::wstring m_only;
    std::shared_ptr<const std::vector<Row>> m_soon;
    void loadSoon();
    bool m_afresh = false;  // Read the open list again from its start.
    bool m_asked = false, m_stop = false, m_again = true;
    std::thread m_homeThread, m_searchThread;
    std::shared_ptr<Shared> m_borrowed;  // Keeps the icons of the first list alive.
    std::shared_ptr<Shared> m_shared;  // Outlives this for a drive that hangs.
};

}  // namespace view
