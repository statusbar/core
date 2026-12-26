// Copyright 2026 Jeff Koftinoff <jeff.koftinoff@statusbar.com>
// SPDX-License-Identifier: MIT

#include "statusbar/http/http_static.hpp"

#include "statusbar/toml/toml.hpp"

#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <cstdio>
#include <ctime>

#include <sys/mman.h>
#include <sys/stat.h>

namespace statusbar::http {

namespace {

[[nodiscard]] auto imf_fixdate(time_t when) -> std::string
{
    // "Sun, 06 Nov 1994 08:49:37 GMT" — RFC 9110 §5.6.7.
    struct tm parts{};
    (void)gmtime_r(&when, &parts);
    char out[40];
    size_t const n = strftime(out, sizeof out, "%a, %d %b %Y %H:%M:%S GMT", &parts);
    return std::string{out, n};
}

[[nodiscard]] auto make_etag(uint64_t size, time_t mtime) -> std::string
{
    char out[48];
    int const n = snprintf(out, sizeof out, "\"%llx-%llx\"", (unsigned long long)size, (unsigned long long)mtime);
    return std::string{out, size_t(n)};
}

[[nodiscard]] auto manifest_error(char const* what, std::string_view detail) -> std::unexpected<std::error_code>
{
    // The load-time failure path may allocate and print — it IS startup.
    // NOLINTNEXTLINE(modernize-use-std-print): the diagnostic format is trivial
    fprintf(stderr, "http manifest: %s: %.*s\n", what, int(detail.size()), detail.data());
    return failure(std::errc::invalid_argument);
}

/// The directory of a manifest, with its trailing '/': what a route's
/// relative `file` resolves against. Empty for a bare file name.
[[nodiscard]] auto base_dir_of(std::string const& manifest_path) -> std::string
{
    auto const dir_end = manifest_path.find_last_of('/');
    return dir_end == std::string::npos ? std::string{} : manifest_path.substr(0, dir_end + 1);
}

/// A string key of a route's table; empty when absent or not a string.
[[nodiscard]] auto string_of(toml::Table const& table, char const* key) -> std::string_view
{
    auto const* value = table.get(key);
    return value != nullptr ? value->as_string().value_or(std::string_view{}) : std::string_view{};
}

/// A boolean key of a route's table; false when absent or not a boolean.
[[nodiscard]] auto flag_of(toml::Table const& table, char const* key) -> bool
{
    auto const* value = table.get(key);
    return (value != nullptr) && value->as_boolean().value_or(false);
}

/// A route with the uri, file, type and cache keys of a `[[route]]` table.
[[nodiscard]] auto route_of(toml::Table const& table) -> StaticRoute
{
    StaticRoute route;
    route.uri = string_of(table, "uri");
    route.file = string_of(table, "file");
    route.content_type = string_of(table, "type");
    route.cache_control = string_of(table, "cache");
    return route;
}

/// Read a `[[route]]` entry, which has to be a table with a uri, a file
/// and a type.
[[nodiscard]] auto read_route(toml::Value const& entry, std::string const& manifest_path) -> StatusValue<StaticRoute>
{
    if (!entry.is_table()) {
        return manifest_error("route entry is not a table in", manifest_path);
    }
    StaticRoute route = route_of(*entry.as_table());
    if (route.uri.empty() || (route.uri.front() != '/') || route.file.empty() || route.content_type.empty()) {
        return manifest_error("route needs uri (starting with '/'), file, and type", route.uri);
    }
    return route;
}

/// Give a route the size, ETag and Last-Modified of its file.
void describe(StaticRoute& route, struct stat const& st)
{
    route.size = uint64_t(st.st_size);
    route.etag = make_etag(route.size, st.st_mtime);
    route.last_modified = imf_fixdate(st.st_mtime);
}

/// Open a route's file, which has to be a regular file, and describe it
/// to the route.
[[nodiscard]] auto open_and_describe(std::string const& path, StaticRoute& route) -> StatusValue<FileDescriptor>
{
    FileDescriptor fd{::open(path.c_str(), O_RDONLY | O_CLOEXEC)};
    if (!fd.valid()) {
        return manifest_error("cannot open", path);
    }
    struct stat st{};
    if ((::fstat(fd.get(), &st) < 0) || (!S_ISREG(st.st_mode))) {
        return manifest_error("not a regular file", path);
    }
    describe(route, st);
    return fd;
}

}  // namespace

StaticManifest::StaticManifest(StaticManifest&& other) noexcept
    : routes_{std::move(other.routes_)}
    , kept_fds_{std::move(other.kept_fds_)}
    , maps_{std::move(other.maps_)}
{
    other.maps_.clear();
}

auto StaticManifest::operator=(StaticManifest&& other) noexcept -> StaticManifest&
{
    if (this != &other) {
        release();
        routes_ = std::move(other.routes_);
        kept_fds_ = std::move(other.kept_fds_);
        maps_ = std::move(other.maps_);
        other.maps_.clear();
    }
    return *this;
}

StaticManifest::~StaticManifest()
{
    release();
}

void StaticManifest::release() noexcept
{
    for (auto const map : maps_) {
        if (!map.empty()) {
            // NOLINTNEXTLINE(cppcoreguidelines-pro-type-const-cast): munmap wants the mutable pointer it returned
            ::munmap(const_cast<uint8_t*>(map.data()), map.size());
        }
    }
    maps_.clear();
}

auto StaticManifest::load(std::string const& manifest_path) -> StatusValue<StaticManifest>
{
    auto parsed = toml::parse_file(manifest_path);
    if (!parsed) {
        return manifest_error("cannot parse", manifest_path);
    }
    StaticManifest manifest;
    if (auto const added = manifest.add_routes_of(*parsed, manifest_path); !added) {
        return std::unexpected{added.error()};
    }
    return manifest;
}

/// Add every `[[route]]` entry of a parsed manifest, then put the routes
/// in order.
auto StaticManifest::add_routes_of(toml::Table const& root, std::string const& manifest_path) -> Status
{
    auto const* routes_value = root.get("route");
    if ((routes_value == nullptr) || (!routes_value->is_array())) {
        return manifest_error("no [[route]] entries in", manifest_path);
    }
    std::string const base_dir = base_dir_of(manifest_path);
    auto const& entries = *routes_value->as_array();
    for (size_t index = 0; index < entries.size(); ++index) {
        auto route = read_route(entries[index], manifest_path);
        if (!route) {
            return std::unexpected{route.error()};
        }
        std::string const path = route->file.front() == '/' ? route->file : base_dir + route->file;
        bool const stream = flag_of(*entries[index].as_table(), "stream");
        if (auto const added = add_file(std::move(*route), path, stream); !added) {
            return added;
        }
    }
    return sort_routes();
}

/// Open a route's file and add the route.
auto StaticManifest::add_file(StaticRoute route, std::string const& path, bool stream) -> Status
{
    auto fd = open_and_describe(path, route);
    if (!fd) {
        return std::unexpected{fd.error()};
    }
    add_route(std::move(route), std::move(*fd), stream);
    return success();
}

/// Add a route whose file is open: mapped where it can be, read from its
/// descriptor otherwise.
void StaticManifest::add_route(StaticRoute route, FileDescriptor fd, bool stream)
{
    bool mapped = false;
    if ((!stream) && (route.size > 0)) {
        mapped = map_file(route, fd.get());
    }
    if ((!mapped) && (route.size > 0)) {
        route.fd = fd.get();
        kept_fds_.push_back(std::move(fd));
    }
    // Zero-length files serve an empty body from neither source.
    routes_.push_back(std::move(route));
}

/// Map a route's file for reading and give the route the mapping.
/// @return false when the file could not be mapped
auto StaticManifest::map_file(StaticRoute& route, int fd) -> bool
{
    void* const map = ::mmap(nullptr, size_t(route.size), PROT_READ, MAP_PRIVATE, fd, 0);
    if (map == MAP_FAILED) {
        return false;
    }
    route.data = std::span<uint8_t const>{static_cast<uint8_t const*>(map), size_t(route.size)};
    maps_.push_back(route.data);
    return true;
}

/// Sort the routes by uri for find(); two routes with one uri are an error.
auto StaticManifest::sort_routes() -> Status
{
    std::sort(routes_.begin(), routes_.end(), [](StaticRoute const& a, StaticRoute const& b) { return a.uri < b.uri; });
    for (size_t i = 1; i < routes_.size(); ++i) {
        if (routes_[i].uri == routes_[i - 1].uri) {
            return manifest_error("duplicate uri", routes_[i].uri);
        }
    }
    return success();
}

auto StaticManifest::find(std::string_view path) const noexcept -> StaticRoute const*
{
    auto const it = std::lower_bound(
        routes_.begin(), routes_.end(), path, [](StaticRoute const& r, std::string_view p) { return std::string_view{r.uri} < p; });
    if ((it == routes_.end()) || (std::string_view{it->uri} != path)) {
        return nullptr;
    }
    return &*it;
}

}  // namespace statusbar::http
