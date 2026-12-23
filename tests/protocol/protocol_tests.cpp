#include "protocol/protocol.h"

#include "tests/check.h"
using namespace protocol;

int main() {
    Question q{"type:image \xC3\xA9", "D:\\Folder", 12, Order::Largest, 40, 7, true, false}, b;
    Writer w;
    write(w, q);
    auto f = w.finish();
    uint32_t n;
    memcpy(&n, f.data(), 4);
    CHECK(n == f.size() - 4);
    Reader r(f.data() + 4, n);
    CHECK(read(r, b) && b.query == q.query && b.under == q.under && b.drives == 12 && b.order == q.order &&
          b.limit == 40 && b.skip == 7 && b.hidden && !b.skipNoise);
    Answer a, c;
    a.total = 9;
    a.partial = true;
    a.hits = {{"C:\\a.txt", 5'000'000'000ull, 1, 2, Folder, 3}, {"D:\\b", 0, 3, 4, 0, 1}};
    Writer v;
    write(v, a);
    auto g = v.finish();
    Reader s(g.data() + 4, g.size() - 4);
    CHECK(read(s, c) && c.total == 9 && c.partial && c.hits.size() == 2 && c.hits[0].size == 5'000'000'000ull && c.hits[1].path == "D:\\b");
    // Cut short or damaged frames are refused and never read past their end.
    int accepted = 0;
    for (size_t cut = 4; cut < g.size(); cut++) {
        std::vector<char> part(g.begin() + 4, g.begin() + cut);
        Reader x(part.data(), part.size());
        accepted += read(x, c);
    }
    CHECK(accepted == 0);
    unsigned seed = 5;
    for (int i = 0; i < 100000; i++) {
        std::vector<char> m(g.begin() + 4, g.end());
        for (int k = 0; k < 3; k++) {
            seed = seed * 1103515245 + 12345;
            m[(seed >> 8) % m.size()] = (char)(seed >> 20);
        }
        Reader x(m.data(), m.size());
        read(x, c);
    }
    CHECK(true);
    return report();
}
