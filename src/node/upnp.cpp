#include "node/upnp.hpp"

#include <chrono>
#include <cstring>
#include <iostream>

#if Q512_HAVE_MINIUPNPC
#include <miniupnpc/miniupnpc.h>
#include <miniupnpc/upnpcommands.h>
#include <miniupnpc/upnperrors.h>
#endif

namespace q512 {

bool UPnPAvailable() noexcept
{
#if Q512_HAVE_MINIUPNPC
    return true;
#else
    return false;
#endif
}

UPnPManager::UPnPManager(std::uint16_t port)
    : port_(port)
{
    thread_ = std::thread([this] { Loop(); });
}

UPnPManager::~UPnPManager()
{
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stop_ = true;
    }
    cv_.notify_all();
    if (thread_.joinable()) thread_.join();
}

void UPnPManager::SetEnabled(bool enabled)
{
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (enabled_ == enabled) return;
        enabled_ = enabled;
        if (!UPnPAvailable()) {
            status_ = enabled ? "unavailable (built without UPnP)" : "off";
        }
        else {
            status_ = enabled ? "searching" : "off";
        }
    }
    if (enabled && !UPnPAvailable()) {
        std::cout << "UPnP: requested, but this build has no UPnP support; "
                     "forward TCP " << port_ << " on your router by hand\n";
    }
    cv_.notify_all();
}

bool UPnPManager::Enabled() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return enabled_;
}

std::string UPnPManager::Status() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return status_;
}

void UPnPManager::SetStatus(const std::string& status)
{
    std::lock_guard<std::mutex> lock(mutex_);
    status_ = status;
}

void UPnPManager::Loop()
{
#if !Q512_HAVE_MINIUPNPC
    std::unique_lock<std::mutex> lock(mutex_);
    cv_.wait(lock, [&] { return stop_; });
#else
    const std::string port = std::to_string(port_);
    bool mapped = false;
    UPNPUrls urls{};
    IGDdatas data{};
    bool have_urls = false;
    char lan[64] = {0};

    const auto unmap = [&]() {
        if (mapped && have_urls) {
            const int r = UPNP_DeletePortMapping(
                urls.controlURL, data.first.servicetype, port.c_str(), "TCP", nullptr);
            std::cout << "UPnP: removed mapping for TCP " << port
                      << (r == UPNPCOMMAND_SUCCESS ? "" : std::string(" (router said: ") + strupnperror(r) + ")")
                      << '\n';
        }
        mapped = false;
        if (have_urls) {
            FreeUPNPUrls(&urls);
            have_urls = false;
        }
    };

    while (true) {
        bool want = false;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            if (stop_) break;
            want = enabled_;
        }

        if (!want) {
            if (mapped || have_urls) {
                unmap();
            }
            SetStatus("off");
            std::unique_lock<std::mutex> lock(mutex_);
            cv_.wait(lock, [&] { return stop_ || enabled_; });
            continue;
        }

        SetStatus("searching");
        if (!have_urls) {
            int error = 0;
            UPNPDev* devices = upnpDiscover(2000, nullptr, nullptr, UPNP_LOCAL_PORT_ANY, 0, 2, &error);
            char wan[64] = {0};
            const int igd = devices
                ? UPNP_GetValidIGD(devices, &urls, &data, lan, sizeof lan, wan, sizeof wan)
                : 0;
            if (devices) freeUPNPDevlist(devices);
            if (igd == 1) {
                have_urls = true;
            }
            else {
                if (igd != 0) FreeUPNPUrls(&urls);
                const std::string why =
                    igd == 0 ? "no UPnP router found on this network (or UPnP is off in the router)"
                    : igd == 2 ? "router's internet address is private (double NAT / carrier NAT); "
                                 "a mapping would not make this node reachable"
                    : "router does not offer a usable UPnP internet gateway";
                SetStatus("failed: " + why);
                std::cout << "UPnP: " << why << "; retrying in 10 minutes\n";
            }
        }

        if (have_urls) {
            int r = UPNP_AddPortMapping(
                urls.controlURL, data.first.servicetype,
                port.c_str(), port.c_str(), lan, "Q512 node", "TCP", nullptr, "3600");
            if (r == 725) {
                /* OnlyPermanentLeasesSupported: some routers refuse leases. */
                r = UPNP_AddPortMapping(
                    urls.controlURL, data.first.servicetype,
                    port.c_str(), port.c_str(), lan, "Q512 node", "TCP", nullptr, "0");
            }
            if (r == UPNPCOMMAND_SUCCESS) {
                char external[64] = {0};
                UPNP_GetExternalIPAddress(urls.controlURL, data.first.servicetype, external);
                if (!mapped) {
                    std::cout << "UPnP: mapped TCP " << port << " on the router to " << lan << ':' << port
                              << " (public " << (external[0] ? external : "?") << ':' << port << ")\n";
                }
                mapped = true;
                SetStatus(std::string("mapped ") + (external[0] ? external : "?") + ":" + port);
            }
            else {
                std::cout << "UPnP: router refused the mapping for TCP " << port << ": "
                          << strupnperror(r) << "; retrying in 10 minutes\n";
                SetStatus(std::string("failed: router refused (") + strupnperror(r) + ")");
                mapped = false;
                FreeUPNPUrls(&urls);
                have_urls = false;
            }
        }

        std::unique_lock<std::mutex> lock(mutex_);
        cv_.wait_for(lock, mapped ? std::chrono::minutes(20) : std::chrono::minutes(10),
                     [&] { return stop_ || !enabled_; });
    }
    unmap();
#endif
}

} // namespace q512
