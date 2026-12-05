#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>

namespace q512 {

/* True when this build was linked with miniupnpc. */
bool UPnPAvailable() noexcept;

/*
 * Opt-in UPnP IGD port mapping for the P2P port (off by default). While
 * enabled, a background thread maps TCP <port> -> this host:<port> with a
 * one-hour lease and renews it every 20 minutes; disabling (or stopping)
 * removes the mapping. Without miniupnpc every call is a logged no-op.
 */
class UPnPManager
{
public:
    explicit UPnPManager(std::uint16_t port);
    ~UPnPManager();

    UPnPManager(const UPnPManager&) = delete;
    UPnPManager& operator=(const UPnPManager&) = delete;

    void SetEnabled(bool enabled);
    bool Enabled() const;
    /* "off", "unavailable (built without UPnP)", "mapped 1.2.3.4:51212",
       "searching", or "failed: ..." */
    std::string Status() const;

private:
    void Loop();
    void SetStatus(const std::string& status);

    std::uint16_t port_;
    mutable std::mutex mutex_;
    std::condition_variable cv_;
    bool enabled_{false};
    bool stop_{false};
    std::string status_{"off"};
    std::thread thread_;
};

} // namespace q512
