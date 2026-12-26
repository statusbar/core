// Copyright 2026 Jeff Koftinoff <jeff.koftinoff@statusbar.com>
// SPDX-License-Identifier: MIT

#include "statusbar/net/net_address.hpp"

#include "statusbar/net/net_posix_util.hpp"

#include <netdb.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstring>
#include <string>
#include <string_view>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/un.h>

namespace statusbar::net {

namespace {

/// Where sun_path begins in a sockaddr_un. Everything about an AF_UNIX
/// address is this offset plus a length the kernel reports; sun_path
/// itself is not a C string and need not be NUL-terminated.
constexpr size_t sun_path_offset = offsetof(sockaddr_un, sun_path);

/// Bytes of sun_path an address of this length carries, clamped to the
/// field so a length the kernel never wrote cannot widen the view.
auto sun_path_extent(sockaddr_un const& sun, socklen_t length) noexcept -> size_t
{
    auto const total = static_cast<size_t>(length);
    if (total <= sun_path_offset) {
        return 0;
    }
    return std::min(total - sun_path_offset, sizeof(sun.sun_path));
}

/// Whether a path can be an AF_UNIX address.
///
/// Absolute only. A relative path is resolved against the current
/// directory at every syscall, so the owner's later unlink() can remove
/// a different file than the one it bound. '/' is also what tells a
/// path apart from an abstract name at a glance in a log.
///
/// `<` on the size, not `<=`: the terminator has to fit too. sun_path is
/// 108 bytes on Linux and 104 on macOS, so the limit is a platform fact
/// and the test asserts against sizeof, not against 107.
auto is_bindable_path(std::string_view const path) noexcept -> bool
{
    return (!path.empty()) && (path.front() == '/') && (path.size() < sizeof(sockaddr_un::sun_path)) &&
        (path.find('\0') == std::string_view::npos);
}

/// Write the AF_UNIX address of a path: the family, the path and its
/// terminator. The path must be one is_bindable_path() accepts.
auto write_local_path(sockaddr_un& sun, std::string_view const path) noexcept -> void
{
    sun.sun_family = AF_UNIX;
    span_copy(make_span(sun.sun_path).first(path.size()), make_const_span(path));
    sun.sun_path[path.size()] = '\0';
}

/// Null-terminate a name in a buffer (getaddrinfo needs C strings). The
/// name must be shorter than the buffer.
/// \return The C string, or a null pointer for an empty name, which is how
///         getaddrinfo() is told that a name is not given.
template <size_t Size>
auto c_string_or_null(std::array<char, Size>& buffer, std::string_view const name) noexcept -> char const*
{
    span_copy(make_span(buffer).first(name.size()), make_const_span(name));
    buffer[name.size()] = '\0';
    return name.empty() ? nullptr : buffer.data();
}

/// The getaddrinfo() hints for a numeric host and service of either
/// family, in the passive (any-address) form when no host is given.
auto numeric_hints(int const socket_type, bool const passive) noexcept -> addrinfo
{
    struct addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = socket_type;
    hints.ai_flags = AI_NUMERICHOST | AI_NUMERICSERV;
    if (passive) {
        hints.ai_flags |= AI_PASSIVE;
    }
    return hints;
}

}  // namespace

auto SocketAddress::ipv6(std::span<uint8_t const, 16> addr, uint16_t port, uint32_t scope_id) noexcept -> SocketAddress
{
    SocketAddress result;
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
    auto* sin6 = reinterpret_cast<sockaddr_in6*>(&result.storage_);
    sin6->sin6_family = AF_INET6;
    sin6->sin6_port = htons(port);
    sin6->sin6_scope_id = scope_id;
    span_copy(make_span(sin6->sin6_addr), addr);
    result.length_ = sizeof(sockaddr_in6);
    return result;
}

auto SocketAddress::local(std::string_view path) noexcept -> StatusValue<SocketAddress>
{
    if (!is_bindable_path(path)) {
        return failure(NetError::invalid_address);
    }
    SocketAddress result;
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
    write_local_path(*reinterpret_cast<sockaddr_un*>(&result.storage_), path);
    // Count the NUL in the length. The kernel accepts either, but a length
    // that includes it is what getsockname() hands back for the same
    // address, so a round trip compares equal.
    result.length_ = static_cast<socklen_t>(sun_path_offset + path.size() + 1);
    return success(result);
}

auto SocketAddress::path() const noexcept -> std::string_view
{
    if (storage_.ss_family != AF_UNIX) {
        return {};
    }
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
    auto const& sun = *reinterpret_cast<sockaddr_un const*>(&storage_);
    size_t const extent = sun_path_extent(sun, length_);
    if (extent == 0) {
        return {};
    }
    // strnlen, not strlen: a path that fills sun_path exactly has no
    // terminator to find. An abstract name starts with the NUL and so
    // reads as empty here, which is what the header promises.
    return {sun.sun_path, ::strnlen(sun.sun_path, extent)};
}

auto SocketAddress::from_string(std::string_view host, std::string_view port, int socket_type) -> StatusValue<SocketAddress>
{
    std::array<char, 256> host_buf{};
    std::array<char, 64> port_buf{};

    if ((host.size() >= host_buf.size()) || (port.size() >= port_buf.size())) {
        return failure(NetError::invalid_address);
    }

    char const* host_ptr = c_string_or_null(host_buf, host);
    char const* port_ptr = c_string_or_null(port_buf, port);
    return lookup_numeric(host_ptr, port_ptr, socket_type);
}

auto SocketAddress::lookup_numeric(char const* host, char const* port, int socket_type) -> StatusValue<SocketAddress>
{
    auto const hints = numeric_hints(socket_type, host == nullptr);
    struct addrinfo* result = nullptr;
    if (::getaddrinfo(host, port, &hints, &result) != 0) {
        return failure(NetError::getaddrinfo_failed);
    }

    SocketAddress addr;
    if (result != nullptr) {
        // Verify the libc-returned length fits in our sockaddr_storage
        // before the byte copy. AI_NUMERICHOST makes a hostile ai_addrlen
        // practically unreachable today, but a runtime check costs nothing
        // and removes the implicit trust on a value that is technically
        // outside our control.
        if (result->ai_addrlen > sizeof(addr.storage_)) {
            ::freeaddrinfo(result);
            return failure(NetError::getaddrinfo_failed);
        }
        // Copy ai_addrlen bytes from the returned sockaddr_* into our
        // sockaddr_storage. The result->ai_addr type is only known at
        // runtime via result->ai_family, so we copy raw bytes. POSIX
        // guarantees sockaddr_storage is alignment-compatible with every
        // sockaddr_* variant getaddrinfo can return, so viewing the
        // result through a sockaddr_storage lens is safe.
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
        auto const* src_storage = reinterpret_cast<sockaddr_storage const*>(result->ai_addr);
        span_copy(make_span(addr.storage_).first(result->ai_addrlen), make_const_span(*src_storage).first(result->ai_addrlen));
        addr.length_ = result->ai_addrlen;
        ::freeaddrinfo(result);
    }

    return success(addr);
}

namespace {

/// Render an AF_UNIX address that path() found no path in: a Linux abstract
/// or autobind name as "@name" (as ss(8) prints it), or "<unnamed>" for a
/// socket that never bound. An unnamed peer gets a word rather than an
/// empty string, so a log line about it does not look truncated — and so
/// it cannot be mistaken for a nameless failure.
auto local_nameless_to_string(sockaddr_un const& sun, socklen_t length) -> std::string
{
    // extent 0 is family-only, what Linux's accept() reports for a peer
    // that never bound; extent 1 is a lone NUL, bound to nothing a name is
    // made of; and Darwin reports that unbound peer as a sun_path of zeros
    // at full length. Nothing but NULs is no name on any of them.
    size_t const extent = sun_path_extent(sun, length);
    if (std::string_view{sun.sun_path, extent}.find_first_not_of('\0') == std::string_view::npos) {
        return "<unnamed>";
    }
    // An abstract name is a byte string, not a C string: it may hold NULs
    // and has no terminator, so the whole extent past the leading NUL is
    // the name.
    std::string result{"@"};
    result += std::string_view{sun.sun_path, extent}.substr(1);
    return result;
}

}  // namespace

auto SocketAddress::to_string() const -> std::string
{
    if (!valid()) {
        return "<invalid>";
    }

    if (storage_.ss_family == AF_UNIX) {
        if (auto const socket_path = path(); !socket_path.empty()) {
            return std::string{socket_path};
        }
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
        return local_nameless_to_string(*reinterpret_cast<sockaddr_un const*>(&storage_), length_);
    }

    std::array<char, 128> host_buf{};
    std::array<char, 32> port_buf{};

    int const err = ::getnameinfo(
        sockaddr(), length_, host_buf.data(), host_buf.size(), port_buf.data(), port_buf.size(), NI_NUMERICHOST | NI_NUMERICSERV);

    if (err != 0) {
        return "<error>";
    }

    std::string result;
    if (storage_.ss_family == AF_INET6) {
        result = "[";
        result += host_buf.data();
        result += "]:";
    } else {
        result = host_buf.data();
        result += ":";
    }
    result += port_buf.data();
    return result;
}

namespace {

/// Set SO_REUSEADDR on a socket of an IP family.
///
/// SO_REUSEADDR and DSCP are IP notions. On an AF_UNIX socket the first
/// is accepted and does nothing and the second fails outright, so the
/// only thing asking for them can achieve is to fail the open.
auto set_reuse_addr_on_ip(int const fd, SocketAddress const& addr) noexcept -> Status
{
    if (addr.family() == AF_UNIX) {
        return success();
    }
    return set_reuse_addr(fd);
}

/// Keep an IPv6 socket to IPv6 traffic when that is asked for.
auto set_ipv6_only(int const fd, SocketAddress const& addr, bool const ipv6_only) noexcept -> Status
{
    if (ipv6_only && (addr.family() == AF_INET6)) {
        int const on = 1;
        if (::setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &on, sizeof(on)) < 0) {
            return failure(NetError::socket_option_failed);
        }
    }
    return success();
}

/// Bind a socket to an address.
auto bind_to(int const fd, SocketAddress const& addr) noexcept -> Status
{
    if (::bind(fd, addr.sockaddr(), addr.length()) < 0) {
        return failure(NetError::bind_failed);
    }
    return success();
}

/// Set DSCP if specified (IP families only)
auto set_dscp_on_ip(int const fd, SocketAddress const& addr, int const dscp) noexcept -> Status
{
    if ((dscp >= 0) && (addr.family() != AF_UNIX)) {
        return set_dscp(fd, addr.family(), static_cast<uint8_t>(dscp));
    }
    return success();
}

/// Bind a UDP socket: the address may be reused, an IPv6 socket is kept
/// to IPv6 when asked, and then the socket is bound.
auto bind_udp(int const fd, SocketAddress const& addr, bool const ipv6_only) noexcept -> Status
{
    if (auto status = set_reuse_addr_on_ip(fd, addr); !status) {
        return status;
    }
    if (auto status = set_ipv6_only(fd, addr, ipv6_only); !status) {
        return status;
    }
    return bind_to(fd, addr);
}

/// Bind a TCP socket: the address may be reused, and then the socket is
/// bound.
auto bind_tcp(int const fd, SocketAddress const& addr) noexcept -> Status
{
    if (auto status = set_reuse_addr_on_ip(fd, addr); !status) {
        return status;
    }
    return bind_to(fd, addr);
}

}  // namespace

auto create_udp_socket(SocketAddress const& addr, bool do_bind, int dscp, bool ipv6_only) -> StatusValue<FileDescriptor>
{
    int const fd = ::socket(addr.family(), SOCK_DGRAM, 0);
    if (fd < 0) {
        return failure(NetError::socket_creation_failed);
    }

    FileDescriptor result{fd};
    if (do_bind) {
        if (auto status = bind_udp(fd, addr, ipv6_only); !status) {
            return forward_failure(status);
        }
    }
    if (auto status = set_dscp_on_ip(fd, addr, dscp); !status) {
        return forward_failure(status);
    }

    return success(std::move(result));
}

auto create_tcp_socket(SocketAddress const& addr, bool do_bind, int dscp) -> StatusValue<FileDescriptor>
{
    int const fd = ::socket(addr.family(), SOCK_STREAM, 0);
    if (fd < 0) {
        return failure(NetError::socket_creation_failed);
    }

    FileDescriptor result{fd};
    if (do_bind) {
        if (auto status = bind_tcp(fd, addr); !status) {
            return forward_failure(status);
        }
    }
    if (auto status = set_dscp_on_ip(fd, addr, dscp); !status) {
        return forward_failure(status);
    }

    return success(std::move(result));
}

auto create_tcp_listener(SocketAddress const& addr, int backlog, int dscp) -> StatusValue<FileDescriptor>
{
    auto socket_result = create_tcp_socket(addr, true, dscp);
    if (!socket_result) {
        return socket_result;
    }

    if (::listen(socket_result->get(), backlog) < 0) {
        return failure(NetError::listen_failed);
    }

    return socket_result;
}

}  // namespace statusbar::net
