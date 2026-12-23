// Small pictures of files, made off the UI thread. Only what is on screen is
// asked for, and the latest request goes first.
#pragma once
#include <windows.h>

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace view {

struct Picture {
    int width = 0, height = 0;
    uint32_t seconds = 0;  // How long a video is.
    std::vector<uint32_t> pixels;  // Premultiplied BGRA. Empty when there is none.
    bool late = false;  // None only because time ran out, so not to be remembered.
};

class Thumbs {
public:
    explicit Thumbs(std::function<void()> made);
    ~Thumbs();
    // Null while it's being made. `ahead` is for what isn't on screen yet: it
    // waits for all that is.
    std::shared_ptr<const Picture> get(const std::wstring& path, uint32_t when, int size, bool video = false, bool ahead = false);
    // The icon Explorer shows for it, which is that of the app that opens it.
    // Null while it's being made, without pixels when there is none.
    std::shared_ptr<const Picture> icon(const std::wstring& path, uint32_t when, int size);
    // How long one has been waited for, in ms, or -1 when it is known.
    int waited(const std::wstring& path, uint32_t when, int size);
    // One of another size, if there is one already.
    std::shared_ptr<const Picture> other(const std::wstring& path, uint32_t when);

private:
    struct State;
    std::shared_ptr<const Picture> ask(const std::wstring& key, const std::wstring& path, int size, int what, bool ahead);
    std::shared_ptr<State> m_state;  // Outlives this for a decoder that hangs.
};

}  // namespace view
