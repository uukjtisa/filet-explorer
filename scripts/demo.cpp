// What the page shows in preview_demo: drives and files that nobody owns. Icons are
// this PC's own. The files are looked for below D:\Demo.
#include <ctime>
#include <filesystem>

#include "core/query.h"
#include "explorer/view/data.h"

namespace view {
namespace {
constexpr uint64_t GB = 1ull << 30;

std::vector<Row> files(int kind) {
    std::vector<Row> all;
    std::error_code bad;
    uint32_t ago = 60;
    for (auto& e : std::filesystem::recursive_directory_iterator(L"D:\\Demo", bad)) {
        Row r;
        r.path = e.path().wstring();
        r.name = e.path().filename().wstring();
        r.folder = e.path().parent_path().wstring();
        if (e.is_directory() || r.folder == L"D:\\Demo\\t") continue;
        r.kind = (int)core::kindOf(narrow(r.name), false);
        if (kind && r.kind != kind) continue;
        r.size = e.file_size();
        r.when = (uint32_t)time(nullptr) - ago;
        ago += 60 + ago / 3;
        all.push_back(r);
    }
    return all;
}
}  // namespace

Places Data::places() const {
    static Places from, made;
    std::lock_guard g(m_lock);
    if (!m_places || from == m_places) return made;
    from = m_places;
    auto list = std::make_shared<std::vector<Place>>();
    const struct { const wchar_t *name, *path; bool network; uint64_t total, free; } demo[] = {
        {L"Local Disk (C:)", L"C:\\", false, 476 * GB, 181 * GB}, {L"Data (D:)", L"D:\\", false, 931 * GB, 402 * GB},
        {L"Phone (X:)", L"X:\\", true, 238 * GB, 96 * GB},        {L"Tablet (Y:)", L"Y:\\", true, 119 * GB, 71 * GB}};
    for (auto& d : demo) {
        Place p;
        p.name = d.name, p.path = d.path, p.network = d.network, p.sized = true, p.total = d.total, p.free = d.free;
        for (auto& real : *from)
            if (real.path == d.path || (!p.icon && d.network && real.network)) p.icon = real.icon;
        list->push_back(p);
    }
    return made = list;
}

std::shared_ptr<const Home> Data::home() const {
    static std::shared_ptr<const Home> made;
    if (made) return made;
    auto h = std::make_shared<Home>();
    h->fresh = files((int)core::Kind::Image);
    if (h->fresh.size() > 8) h->fresh.resize(8);
    for (auto& r : files(0))
        if (r.kind != (int)core::Kind::Image && h->opened.size() < 8) h->opened.push_back(r);
    const uint32_t counts[] = {0, 12480, 316, 1904, 2235, 87, 143, 0, 0};
    std::copy(std::begin(counts), std::end(counts), h->counts);
    h->counted = true, h->binned = 12, h->binSize = 184ull << 20;
    return made = h;
}

std::shared_ptr<const Found> Data::found() const {
    static std::shared_ptr<const Found> from, made;
    std::lock_guard g(m_lock);
    if (m_found && m_found->query.rfind(L"bin:", 0) == 0) return m_found;
    if (!m_found || from == m_found) return m_found ? made : nullptr;
    from = m_found;
    auto f = std::make_shared<Found>(*m_found);
    f->rows = files(f->query.find(L"type:") == f->query.npos && f->key.find(L"type:") == f->key.npos ? 0 : (int)core::Kind::Image);
    f->total = (uint32_t)f->rows.size();
    f->groups.clear();
    f->partial = false, f->answered = true, f->busy = false, f->checked = true;
    return made = f;
}

Status Data::status() const {
    std::lock_guard g(m_lock);
    Status s = m_status;
    s.known = s.running = s.ready = true;
    s.percent = 100, s.files = 412'806;
    s.network.clear();
    s.paused = s.off = false;
    return s;
}
}  // namespace view
