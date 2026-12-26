// Copyright 2026 Jeff Koftinoff <jeff.koftinoff@statusbar.com>
// SPDX-License-Identifier: MIT

#include "statusbar/net/net_tap_bridge.hpp"

#if defined(__linux__)

namespace statusbar::net {

void TapBridge::close() noexcept
{
    if (fd_ >= 0) {
        ::close(fd_);
        fd_ = -1;
    }
    ifindex_ = 0;
    drain_budget_ = 8;
}

namespace {

/// A TAP device as open_tap() left it.
struct OpenedTap
{
    int fd{-1};               ///< The TUN/TAP descriptor, non-blocking
    unsigned int ifindex{0};  ///< The interface index of the TAP device
};

/// The request that makes a TUN/TAP descriptor a TAP device (Ethernet
/// frames) with no packet information header, under the given name. A name
/// too long for the request is cut to fit.
[[nodiscard]] auto tap_request(std::string_view const device_name) noexcept -> ifreq
{
    struct ifreq ifr{};
    ifr.ifr_flags = IFF_TAP | IFF_NO_PI;
    auto const name_len = device_name.size() < IFNAMSIZ ? device_name.size() : IFNAMSIZ - 1;
    for (size_t i = 0; i < name_len; ++i) {
        ifr.ifr_name[i] = device_name[i];
    }
    ifr.ifr_name[name_len] = '\0';
    return ifr;
}

/// Put a descriptor in non-blocking mode.
/// @return False, with errno set, when either fcntl() fails
[[nodiscard]] auto set_non_blocking(int const fd) noexcept -> bool
{
    int const flags = ::fcntl(fd, F_GETFL, 0);
    return (flags >= 0) && (::fcntl(fd, F_SETFL, flags | O_NONBLOCK) >= 0);
}

/// Make an open TUN/TAP descriptor the named TAP device, non-blocking.
/// @return The interface index of the device; 0, with errno set, when a
///         step fails
[[nodiscard]] auto tap_interface_index(int const tun_fd, std::string_view const device_name) noexcept -> unsigned int
{
    struct ifreq ifr = tap_request(device_name);
    if (::ioctl(tun_fd, TUNSETIFF, &ifr) < 0) {
        return 0;
    }
    if (!set_non_blocking(tun_fd)) {
        return 0;
    }
    return ::if_nametoindex(ifr.ifr_name);
}

/// Open the TUN/TAP device as the named TAP device. A descriptor that
/// cannot be configured is closed again.
[[nodiscard]] auto open_tap(std::string_view const device_name) -> StatusValue<OpenedTap>
{
    int const tun_fd = ::open("/dev/net/tun", O_RDWR);
    if (tun_fd < 0) {
        return failure(std::error_code(errno, std::system_category()));
    }
    unsigned int const idx = tap_interface_index(tun_fd, device_name);
    if (idx == 0) {
        ::close(tun_fd);
        return failure(std::error_code(errno, std::system_category()));
    }
    return OpenedTap{.fd = tun_fd, .ifindex = idx};
}

}  // namespace

auto TapBridge::open(TapBridgeConfig const& config) -> Status
{
    close();
    auto const opened = open_tap(config.device_name);
    if (!opened) {
        return forward_failure(opened);
    }
    adopt(opened->fd, opened->ifindex, config.drain_budget > 0 ? config.drain_budget : 8);
    return success();
}

void TapBridge::adopt(int const fd, unsigned int const ifindex, size_t const drain_budget) noexcept
{
    fd_ = fd;
    ifindex_ = ifindex;
    drain_budget_ = drain_budget;
}

auto TapBridge::forward_to_tap(std::span<uint8_t const> frame) -> Status
{
    auto const n = ::write(fd_, frame.data(), frame.size());

    if (n < 0) {
        if ((errno == EAGAIN) || (errno == EWOULDBLOCK) || (errno == EINTR)) {
            // Kernel TAP buffer temporarily full — not fatal
            return success();
        }
        return failure(std::error_code(errno, std::system_category()));
    }

    return success();
}

void TapBridge::swap(TapBridge& other) noexcept
{
    int const tmp_fd = fd_;
    fd_ = other.fd_;
    other.fd_ = tmp_fd;

    unsigned int const tmp_idx = ifindex_;
    ifindex_ = other.ifindex_;
    other.ifindex_ = tmp_idx;

    size_t const tmp_budget = drain_budget_;
    drain_budget_ = other.drain_budget_;
    other.drain_budget_ = tmp_budget;
}

}  // namespace statusbar::net

#endif  // __linux__
