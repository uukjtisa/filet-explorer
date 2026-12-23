#include "core/search.h"

#include <algorithm>
#include <memory>
#include <system_error>
#include <thread>

namespace core {
namespace {

// What sits above a file, worked out once per folder and remembered.
class Folders {
public:
    enum : uint8_t { Known = 1, Hid = 2, Noisy = 4, Below = 8, Lost = 16 };
    Folders(const Store& s, uint32_t under) : m_store(s), m_under(under), m_state(new std::atomic<uint8_t>[s.slots()]()) {}

    uint8_t of(uint32_t dir) {
        uint32_t chain[256];
        int n = 0;
        uint8_t state = Known;
        for (uint32_t s = dir;; s = m_store.parent(s)) {
            if (s == Store::Root) {
                if (!m_under || m_under == Store::Root) state |= Below;
                break;
            }
            if (!m_store.has(s) || n == 256) {
                state |= Lost;
                break;
            }
            uint8_t known = m_state[s].load(std::memory_order_relaxed);
            if (known) {
                state = known;
                break;
            }
            chain[n++] = s;
        }
        while (n) {
            uint32_t s = chain[--n];
            auto name = m_store.name(s);
            if (m_store.flags(s) & Hidden || name.front() == '.' || name.front() == '$') state |= Hid;
            if (noisy(s, name)) state |= Noisy;
            if (s == m_under) state |= Below;
            m_state[s].store(state, std::memory_order_relaxed);
        }
        return state;
    }

private:
    bool noisy(uint32_t s, std::string_view name) const {
        static constexpr std::string_view anywhere[] = {
            "appdata", "node_modules", "__pycache__", "build", "obj", "cmakefiles", "intermediates", "cache", "caches",
            "temp", "tmp", "site-packages", "venv",
            "toolchains", "gradle-home", "registry", "target", "dist", "worktrees",
            "scoop", "msys64", "steamapps", "roblox_data", "games", "rust"};
        static constexpr std::string_view top[] = {"windows", "program files", "program files (x86)", "programdata",
                                                   "recovery", "system volume information"};
        auto same = [&](std::string_view w) { return name.size() == w.size() && findNoCase(name, w) == 0; };
        if (std::any_of(std::begin(anywhere), std::end(anywhere), same)) return true;
        return m_store.parent(s) == Store::Root && std::any_of(std::begin(top), std::end(top), same);
    }

    const Store& m_store;
    uint32_t m_under;
    std::unique_ptr<std::atomic<uint8_t>[]> m_state;
};

struct Matcher {
    const Query& q;
    bool typos;

    // The worst rank among the words, since every word has to be there.
    Rank operator()(std::string_view name, bool ascii) const {
        Rank worst = Rank::Exact;
        for (auto& w : q.words) {
            Rank r = judge(w, name, ascii, typos);
            if (r == Rank::None) return r;
            worst = std::max(worst, r);
        }
        if (!q.globs.empty()) {
            auto folded = fold(name);
            for (auto& g : q.globs)
                if (!glob(g, folded)) return Rank::None;
        }
        return worst;
    }
};

bool passes(const Query& q, const Candidate& f) {
    if (q.onlyFolders && !f.dir) return false;
    if (!q.only.empty() && !f.dir) {
        auto e = extensionOf(f.name);
        if (std::none_of(q.only.begin(), q.only.end(), [&](auto& w) { return e.size() == w.size() && findNoCase(e, w) == 0; })) return false;
    }
    if (!q.exts.empty() || !q.kinds.empty()) {
        bool ok = false;
        if (!q.kinds.empty()) ok = std::find(q.kinds.begin(), q.kinds.end(), kindOf(f.name, f.dir)) != q.kinds.end();
        if (!ok && !f.dir && !q.exts.empty()) {
            auto e = extensionOf(f.name);
            ok = std::any_of(q.exts.begin(), q.exts.end(),
                             [&](auto& w) { return e.size() == w.size() && findNoCase(e, w) == 0; });
        }
        if (!ok) return false;
    }
    if ((q.minSize || q.maxSize) && f.dir) return false;
    if (q.minSize && f.size < *q.minSize) return false;
    if (q.maxSize && f.size > *q.maxSize) return false;
    if (q.modifiedAfter && f.modified < *q.modifiedAfter) return false;
    if (q.modifiedBefore && f.modified > *q.modifiedBefore) return false;
    if (q.createdAfter && f.created < *q.createdAfter) return false;
    return true;
}

Results run(const Store& store, const Query& q, const Options& o, bool typos) {
    Folders folders(store, o.under);
    Matcher match{q, typos};
    const uint32_t slots = store.slots(), links = (uint32_t)store.links().size(), all = slots + links;
    const unsigned workers = std::clamp(std::thread::hardware_concurrency() / 2, 1u, 4u);
    std::vector<Results> parts(workers);
    std::atomic<uint32_t> next{0};
    constexpr uint32_t Step = 16384;
    const uint32_t newest = o.now;

    auto nameOf = [&](const Hit& h) { return h.link < 0 ? store.name(h.slot) : store.nameAt(store.links()[h.link].name); };
    auto better = [&](const Hit& a, const Hit& b) {
        if (o.order == Order::Name) {
            auto x = nameOf(a), y = nameOf(b);
            if (nameBefore(x, y)) return true;
            if (nameBefore(y, x)) return false;
        }
        return a.score != b.score ? a.score < b.score : a.slot < b.slot;
    };
    auto trim = [&](std::vector<Hit>& h) {
        if (h.size() <= o.limit) return;
        std::nth_element(h.begin(), h.begin() + o.limit, h.end(), better);
        h.resize(o.limit);
    };
    auto work = [&](Results& out) {
        for (;;) {
            uint32_t from = next.fetch_add(Step);
            if (from >= all) break;
            if (o.cancel && o.cancel->load(std::memory_order_relaxed)) {
                out.cancelled = true;
                break;
            }
            for (uint32_t i = from, end = std::min(all, from + Step); i < end; i++) {
                uint32_t slot = i, parent;
                int32_t link = -1;
                std::string_view name;
                bool ascii;
                if (i < slots) {
                    if (!store.has(i) || i < 24) continue;  // The first 24 are NTFS's own files.
                    name = store.name(i);
                    parent = store.parent(i);
                    ascii = store.flags(i) & Ascii;
                } else {
                    link = (int32_t)(i - slots);
                    const Link& l = store.links()[link];
                    if (!store.has(l.slot)) continue;
                    slot = l.slot;
                    parent = l.parent;
                    name = store.nameAt(l.name);
                    ascii = std::none_of(name.begin(), name.end(), [](char c) { return (unsigned char)c >= 0x80; });
                }
                Rank r = match(name, ascii);
                if (r == Rank::None || !passes(q, {name, bool(store.flags(slot) & Dir), store.size(slot), store.modified(slot), store.created(slot)})) continue;
                uint8_t above = folders.of(parent);
                if (above & Folders::Lost || !(above & Folders::Below)) continue;
                if (!o.hidden && (above & Folders::Hid || store.flags(slot) & Hidden || name.front() == '.')) continue;
                if (o.skipNoise && (above & Folders::Noisy || (o.order == Order::NewestCreated && store.flags(slot) & Dir))) continue;
                Hit h{slot, link, r, 0};
                if (o.order == Order::Relevance) {
                    // Rank first, then a person's own folders, then what
                    // changed last, by the hour. Thousands of files can share a
                    // name, and the one just worked on is the likely one.
                    uint32_t hours = (newest - std::min(newest, store.modified(slot))) / 3600;
                    h.score = (uint32_t)r << 24 | (above & Folders::Noisy ? 1u << 23 : 0) | std::min(hours, (1u << 23) - 1);
                } else if (o.order == Order::Largest) {
                    h.score = ~store.size(slot);
                } else if (o.order != Order::Name) {
                    h.score = (uint32_t)~(o.order == Order::NewestCreated ? store.created(slot) : store.modified(slot));
                }
                out.total++;
                out.hits.push_back(h);
                if (out.hits.size() >= (size_t)o.limit * 4 + 1024) trim(out.hits);
            }
        }
    };
    // Nothing may leave a thread: that ends the program. Out of memory, a search
    // is a partial one.
    auto safely = [&](auto& part) {
        try {
            work(part);
        } catch (const std::exception&) {
            part.cancelled = true;
        }
    };
    std::vector<std::thread> threads;
    threads.reserve(workers);
    for (unsigned t = 1; t < workers; t++) {
        try {
            threads.emplace_back([&, t] { safely(parts[t]); });
        } catch (const std::system_error&) {
            safely(parts[t]);
        }
    }
    safely(parts[0]);
    for (auto& t : threads) t.join();

    Results out;
    for (auto& p : parts) {
        out.hits.insert(out.hits.end(), p.hits.begin(), p.hits.end());
        out.total += p.total;
        out.cancelled |= p.cancelled;
    }
    trim(out.hits);
    std::sort(out.hits.begin(), out.hits.end(), better);
    return out;
}

}  // namespace

bool nameBefore(std::string_view a, std::string_view b) {
    auto low = [](char c) { return (unsigned char)(c >= 'A' && c <= 'Z' ? c + 32 : c); };
    return std::lexicographical_compare(a.begin(), a.end(), b.begin(), b.end(), [&](char x, char y) { return low(x) < low(y); });
}

Rank test(const Query& q, const Candidate& f, bool typos) {
    if (q.empty() || !passes(q, f)) return Rank::None;
    bool ascii = std::none_of(f.name.begin(), f.name.end(), [](char c) { return (unsigned char)c >= 0x80; });
    return Matcher{q, typos}(f.name, ascii);
}

Results search(const Store& store, const Query& q, const Options& o) {
    if (q.empty() && o.order == Order::Relevance) return {};
    Results r = run(store, q, o, false);
    // Typos are only worth a second look when the plain answer is thin.
    if (r.total < 5 && !q.words.empty() && !r.cancelled) {
        Results loose = run(store, q, o, true);
        if (!loose.cancelled) return loose;
    }
    return r;
}

Counts countKinds(const Store& store) {
    Counts c;
    Folders folders(store, 0);
    for (uint32_t i = 24; i < store.slots(); i++) {
        if (!store.has(i)) continue;
        Kind k = kindOf(store.name(i), store.flags(i) & Dir);
        if (k == Kind::Other || k == Kind::Folder || store.flags(i) & Hidden) continue;
        if (folders.of(store.parent(i)) & (Folders::Hid | Folders::Noisy | Folders::Lost)) continue;
        c.of[(int)k]++;
    }
    return c;
}

}  // namespace core
