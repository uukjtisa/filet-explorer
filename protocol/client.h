// Asks the index service. Never waits longer than the given time, so a missing
// or stuck service can't freeze Explorer. Call it off the UI thread anyway.
#pragma once
#include <windows.h>

#include "protocol/protocol.h"

namespace protocol {

class Client {
public:
    explicit Client(DWORD timeout = 1500) : m_timeout(timeout) {}
    ~Client() { close(); }
    Client(const Client&) = delete;
    Client& operator=(const Client&) = delete;

    bool status(std::vector<Drive>& out) {
        Writer w = start(Op::Status);
        if (!ask(w)) return false;
        Reader r = answer();
        auto n = r.get<uint8_t>();
        out.clear();
        for (int i = 0; i < n && r.ok(); i++) {
            Drive d;
            d.letter = r.get<char>();
            d.state = r.get<State>();
            d.percent = r.get<uint8_t>();
            d.files = r.get<uint32_t>();
            out.push_back(d);
        }
        return r.done();
    }
    bool search(const Question& q, Answer& out) {
        Writer w = start(Op::Search);
        write(w, q);
        if (!ask(w)) return false;
        Reader r = answer();
        return read(r, out);
    }
    bool remember(const Listing& l) {
        Writer w = start(Op::Remember);
        write(w, l);
        if (w.size() > kMaxQuestion) return false;
        return ask(w);
    }
    // By kind, in the order of core::Kind.
    bool counts(uint32_t (&out)[9], uint32_t network = 0, uint32_t kinds = ~0u) {
        Writer w = start(Op::Counts);
        if (network) w.put(network), w.put(kinds);
        if (!ask(w)) return false;
        Reader r = answer();
        for (auto& n : out) n = r.get<uint32_t>();
        return r.done();
    }

    // Whether there is to be an index. Without one, what was saved is deleted.
    bool keep(bool on) {
        auto w = start(Op::Keep);
        w.put((uint8_t)on);
        return ask(w);
    }
    bool set(const char* name, int value) {
        auto w = start(Op::Set);
        w.text(name);
        w.put((int32_t)value);
        return ask(w);
    }

private:
    static Writer start(Op op) {
        Writer w;
        w.put(kVersion);
        w.put(op);
        return w;
    }
    Reader answer() const { return {m_buffer.data() + 1, m_buffer.size() - 1}; }

    bool ask(Writer& w) {
        // A pipe left over from a service that restarted fails once.
        for (int attempt = 0; attempt < 2; attempt++) {
            bool fresh = m_pipe == INVALID_HANDLE_VALUE;
            if (fresh && !connect()) return false;
            if (exchange(w.finish())) return !m_buffer.empty() && m_buffer[0] == (char)Reply::Ok;
            close();
            if (fresh) return false;
        }
        return false;
    }
    bool connect() {
        // Identification only: the service may see who asks, not act as them.
        m_pipe = CreateFileW(kPipe, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                             FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr);
        if (m_pipe == INVALID_HANDLE_VALUE && GetLastError() == ERROR_PIPE_BUSY && WaitNamedPipeW(kPipe, 200))
            m_pipe = CreateFileW(kPipe, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                                 FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr);
        return m_pipe != INVALID_HANDLE_VALUE;
    }
    bool exchange(const std::vector<char>& out) {
        if (!move((void*)out.data(), (DWORD)out.size(), true)) return false;
        uint32_t n = 0;
        if (!move(&n, 4, false) || !n || n > kMaxAnswer) return false;
        m_buffer.resize(n);
        return move(m_buffer.data(), n, false);
    }
    bool move(void* data, DWORD n, bool writing) {
        auto* p = (char*)data;
        while (n) {
            OVERLAPPED o{};
            o.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
            DWORD done = 0;
            BOOL ok = writing ? WriteFile(m_pipe, p, n, nullptr, &o) : ReadFile(m_pipe, p, n, nullptr, &o);
            if (ok || GetLastError() == ERROR_IO_PENDING) {
                if (WaitForSingleObject(o.hEvent, m_timeout) != WAIT_OBJECT_0) CancelIoEx(m_pipe, &o);
                ok = GetOverlappedResult(m_pipe, &o, &done, TRUE);
            }
            CloseHandle(o.hEvent);
            if (!ok || !done) return false;
            p += done;
            n -= done;
        }
        return true;
    }
    void close() {
        if (m_pipe != INVALID_HANDLE_VALUE) CloseHandle(m_pipe);
        m_pipe = INVALID_HANDLE_VALUE;
    }

    HANDLE m_pipe = INVALID_HANDLE_VALUE;
    DWORD m_timeout;
    std::vector<char> m_buffer;
};

}  // namespace protocol
