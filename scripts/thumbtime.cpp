// How long a screenful of thumbnails takes, or of app icons:
//   thumbtime <size> <list of paths, UTF-8> [icons]
#include "explorer/view/thumbs.h"

#include <objbase.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <fstream>

int main(int argc, char** argv) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    int size = atoi(argv[1]);
    const bool icons = argc > 3;
    std::vector<std::pair<std::wstring, uint32_t>> files;
    std::ifstream in(argv[2]);
    for (std::string l; std::getline(in, l);) {
        while (!l.empty() && l.back() == '\r') l.pop_back();
        wchar_t w[1024];
        MultiByteToWideChar(CP_UTF8, 0, l.c_str(), -1, w, 1024);
        WIN32_FILE_ATTRIBUTE_DATA a;
        if (GetFileAttributesExW(w, GetFileExInfoStandard, &a)) files.push_back({w, a.ftLastWriteTime.dwHighDateTime ^ a.ftLastWriteTime.dwLowDateTime});
    }
    view::Thumbs t([] {});
    auto video = [](auto& p) { return p.ends_with(L".mp4") || p.ends_with(L".mkv") || p.ends_with(L".webm") || p.ends_with(L".mov"); };
    LARGE_INTEGER f, a, b;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&a);
    auto ms = [&] { QueryPerformanceCounter(&b); return (b.QuadPart - a.QuadPart) * 1000.0 / f.QuadPart; };
    std::vector<double> at(files.size(), -1);
    size_t done = 0, have = 0;
    while (done < files.size() && ms() < 20000) {
        for (size_t i = 0; i < files.size(); i++) {
            if (at[i] >= 0) continue;
            if (auto p = icons ? t.icon(files[i].first, files[i].second, size) : t.get(files[i].first, files[i].second, size, video(files[i].first))) {
                at[i] = ms(), done++, have += !p->pixels.empty();
                if (icons) printf("%ls: %dx%d at %.0f ms\n", files[i].first.substr(files[i].first.rfind(L'.')).c_str(), p->width, p->height, at[i]);
            }
        }
        Sleep(1);
    }
    std::vector<double> s;
    for (double v : at) if (v >= 0) s.push_back(v);
    std::sort(s.begin(), s.end());
    if (!s.empty()) printf("%zu files, %zu with a picture: first %.0f ms, half %.0f, all %.0f\n", files.size(), have, s[0], s[s.size() / 2], s.back());
    fflush(stdout);
    _exit(0);
}
