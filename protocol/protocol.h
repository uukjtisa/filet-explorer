// How the Explorer mod and the index service talk: one question and one answer
// at a time over a local pipe. Header only, so that both sides, which are built
// with different compilers, use the very same code.
//
// A frame is a 4-byte length and then that many bytes. Every read is checked
// against the end of the frame, since neither side trusts the other.
#pragma once
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

namespace protocol {

constexpr wchar_t kPipe[] = L"\\\\.\\pipe\\Filet-Explorer";
constexpr uint32_t kVersion = 3;
constexpr uint32_t kMaxQuestion = 4 << 20;
constexpr uint32_t kMaxAnswer = 4 << 20;
constexpr uint32_t kMaxHits = 1000;

enum class Op : uint8_t { Status = 1, Search = 2, Counts = 3, Remember = 4, Set = 5, Keep = 6 };
enum class Reply : uint8_t { Ok = 0, BadQuestion = 1, OtherVersion = 2 };
enum class State : uint8_t { Building = 0, Ready = 1, Unavailable = 2, Off = 3 };
enum class Order : uint8_t { Relevance = 0, NewestCreated = 1, NewestModified = 2, Name = 3, Largest = 4 };
enum HitFlag : uint8_t { Folder = 1, HiddenFile = 2, Remembered = 4 };

class Writer {
public:
    Writer() { m_data.resize(4); }
    template <class T>
    void put(T v) {
        static_assert(std::is_trivially_copyable_v<T>);
        size_t at = m_data.size();
        m_data.resize(at + sizeof v);
        memcpy(&m_data[at], &v, sizeof v);
    }
    void text(std::string_view s) {
        put((uint32_t)s.size());
        m_data.insert(m_data.end(), s.begin(), s.end());
    }
    size_t size() const { return m_data.size(); }
    const std::vector<char>& finish() {
        auto n = (uint32_t)(m_data.size() - 4);
        memcpy(m_data.data(), &n, 4);
        return m_data;
    }

private:
    std::vector<char> m_data;
};

class Reader {
public:
    Reader(const char* p, size_t n) : m_at(p), m_left(n) {}
    template <class T>
    T get() {
        T v{};
        if (m_left < sizeof v) {
            fail();
            return v;
        }
        memcpy(&v, m_at, sizeof v);
        m_at += sizeof v;
        m_left -= sizeof v;
        return v;
    }
    std::string text() {
        auto n = get<uint32_t>();
        if (n > m_left) {
            fail();
            return {};
        }
        std::string s(m_at, n);
        m_at += n;
        m_left -= n;
        return s;
    }
    bool ok() const { return m_ok; }
    bool done() const { return m_ok && !m_left; }

private:
    void fail() {
        m_ok = false;
        m_left = 0;
    }
    const char* m_at;
    size_t m_left;
    bool m_ok = true;
};

struct Drive {
    char letter = 0;
    State state = State::Building;
    uint8_t percent = 0;
    uint32_t files = 0;
};

struct Question {
    std::string query;       // UTF-8, as typed.
    std::string under;       // "D:\\Folder" to search below it, or empty.
    uint32_t drives = 0;     // Bit 0 is A:. None set means every drive.
    Order order = Order::Relevance;
    uint32_t limit = 200;
    uint32_t skip = 0;  // To go on from an earlier answer.
    bool hidden = false;
    bool skipNoise = false;
    bool phones = false;  // Also what is remembered of network drives.
};

// What a folder on a network drive held when it was last looked at.
struct Entry {
    std::string name;
    uint64_t size = 0;
    uint32_t modified = 0;
    uint8_t flags = 0;
};
struct Listing {
    std::string folder;
    std::vector<Entry> entries;
};

struct Hit {
    std::string path;  // UTF-8, with the drive letter.
    uint64_t size = 0;
    uint32_t modified = 0, created = 0;
    uint8_t flags = 0;
    uint8_t rank = 0;
};

struct Answer {
    std::vector<Hit> hits;
    uint32_t total = 0;
    bool partial = false;  // A drive in reach isn't ready, so more may exist.
};

inline void write(Writer& w, const Question& q) {
    w.text(q.query);
    w.text(q.under);
    w.put(q.drives);
    w.put(q.order);
    w.put(q.limit);
    w.put(q.skip);
    w.put((uint8_t)((q.hidden ? 1 : 0) | (q.skipNoise ? 2 : 0) | (q.phones ? 4 : 0)));
}
inline bool read(Reader& r, Question& q) {
    q.query = r.text();
    q.under = r.text();
    q.drives = r.get<uint32_t>();
    q.order = r.get<Order>();
    q.limit = r.get<uint32_t>();
    q.skip = r.get<uint32_t>();
    auto f = r.get<uint8_t>();
    q.hidden = f & 1;
    q.skipNoise = f & 2;
    q.phones = f & 4;
    return r.done() && (uint8_t)q.order <= 4;
}
inline void write(Writer& w, const Listing& l) {
    w.text(l.folder);
    w.put((uint32_t)l.entries.size());
    for (auto& e : l.entries) {
        w.text(e.name);
        w.put(e.size);
        w.put(e.modified);
        w.put(e.flags);
    }
}
inline bool read(Reader& r, Listing& l) {
    l.folder = r.text();
    auto n = r.get<uint32_t>();
    l.entries.clear();
    for (uint32_t i = 0; i < n && r.ok(); i++) {
        Entry e;
        e.name = r.text();
        e.size = r.get<uint64_t>();
        e.modified = r.get<uint32_t>();
        e.flags = r.get<uint8_t>();
        l.entries.push_back(std::move(e));
    }
    return r.done();
}
inline void write(Writer& w, const Answer& a) {
    w.put(a.total);
    w.put((uint8_t)a.partial);
    w.put((uint32_t)a.hits.size());
    for (auto& h : a.hits) {
        w.text(h.path);
        w.put(h.size);
        w.put(h.modified);
        w.put(h.created);
        w.put(h.flags);
        w.put(h.rank);
    }
}
inline bool read(Reader& r, Answer& a) {
    a.total = r.get<uint32_t>();
    a.partial = r.get<uint8_t>();
    auto n = r.get<uint32_t>();
    if (n > kMaxHits) return false;
    a.hits.clear();
    for (uint32_t i = 0; i < n && r.ok(); i++) {
        Hit h;
        h.path = r.text();
        h.size = r.get<uint64_t>();
        h.modified = r.get<uint32_t>();
        h.created = r.get<uint32_t>();
        h.flags = r.get<uint8_t>();
        h.rank = r.get<uint8_t>();
        a.hits.push_back(std::move(h));
    }
    return r.done();
}

}  // namespace protocol
