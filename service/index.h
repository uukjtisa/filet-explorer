// Every NTFS drive's index, each kept current by a thread of its own, so that
// a slow drive never holds up a fast one.
#pragma once
#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <thread>
#include <vector>

#include "core/search.h"
#include "protocol/protocol.h"
#include "service/remembered.h"
#include "service/volume.h"

namespace service {

class Index {
public:
    // Saved indexes are kept in `folder`. No letters means every fixed NTFS drive.
    explicit Index(std::wstring folder, std::wstring letters = {});
    ~Index();

    std::vector<protocol::Drive> status() const;
    protocol::Answer search(const protocol::Question& q, const std::atomic<bool>& cancel) const;
    void counts(uint32_t (&out)[9]) const;
    Remembered& remembered() { return m_remembered; }
    // Off, nothing is kept in memory or on disk, also after a restart, until it
    // is on again.
    bool keep(bool on);

private:
    struct Disk {
        wchar_t letter = 0;
        mutable std::shared_mutex lock;
        core::Store store;
        ntfs::Volume volume;
        ntfs::Journal at;
        std::atomic<protocol::State> state{protocol::State::Building};
        std::thread thread;
        mutable std::mutex countLock;
        mutable core::Counts counts;
        mutable uint64_t countedAt = 0;
    };
    void run(Disk& d);
    void follow(Disk& d);  // Until it is stopped or off.
    bool build(Disk& d);
    bool rest(DWORD milliseconds);  // False once stopping.
    std::wstring file(const Disk& d) const;

    std::wstring m_folder;
    Remembered m_remembered;
    std::vector<std::unique_ptr<Disk>> m_disks;
    HANDLE m_stop;
    std::atomic<bool> m_off{false};
};

}  // namespace service
