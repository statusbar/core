// Copyright 2026 Jeff Koftinoff <jeff.koftinoff@statusbar.com>
// SPDX-License-Identifier: MIT

#include "statusbar/colbin/colbin_reader.hpp"

#include <fcntl.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <cstring>
#include <string_view>
#include <utility>
#include <vector>

#include <sys/mman.h>
#include <sys/stat.h>

namespace statusbar::colbin {

namespace {

constexpr uint32_t OFFSET_MAGIC = 0;
constexpr uint32_t OFFSET_VERSION = 8;
constexpr uint32_t OFFSET_ENDIAN = 12;
constexpr uint32_t OFFSET_HEADER_TOTAL = 16;
constexpr uint32_t OFFSET_ROW_SIZE = 20;
constexpr uint32_t OFFSET_COMMITTED_ROWS = 24;
constexpr uint32_t OFFSET_SCHEMA_LEN = 32;

auto io_failure() noexcept -> std::error_code
{
    return {errno, std::generic_category()};
}

/// A 32-bit field of the header, as the file stores it.
[[nodiscard]] auto read_u32(uint8_t const* base, uint32_t offset) noexcept -> uint32_t
{
    uint32_t value = 0;
    std::memcpy(&value, base + offset, sizeof(value));
    return value;
}

/// The size of an open file, which has to hold at least the header's
/// preamble.
[[nodiscard]] auto mappable_size(int fd) noexcept -> StatusValue<uint64_t>
{
    struct stat st{};
    if (::fstat(fd, &st) < 0) {
        return std::unexpected{io_failure()};
    }
    uint64_t const file_size = static_cast<uint64_t>(st.st_size);
    if (file_size < HEADER_PREAMBLE_BYTES) {
        return std::unexpected{make_error_code(ColbinError::truncated_header)};
    }
    return file_size;
}

/// Map the whole of an open file for reading.
[[nodiscard]] auto map_whole_file(int fd) noexcept -> StatusValue<std::span<uint8_t const>>
{
    auto const file_size = mappable_size(fd);
    if (!file_size) {
        return std::unexpected{file_size.error()};
    }
    void* const mapped = ::mmap(nullptr, *file_size, PROT_READ, MAP_SHARED, fd, 0);
    if (mapped == MAP_FAILED) {
        return std::unexpected{io_failure()};
    }
    return std::span<uint8_t const>{static_cast<uint8_t const*>(mapped), *file_size};
}

/// Check the magic, the format version and the byte order of a mapped
/// file.
[[nodiscard]] auto check_identity(uint8_t const* base) noexcept -> Status
{
    if (std::memcmp(base + OFFSET_MAGIC, MAGIC.data(), MAGIC.size()) != 0) {
        return std::unexpected{make_error_code(ColbinError::bad_magic)};
    }
    if (read_u32(base, OFFSET_VERSION) != FORMAT_VERSION) {
        return std::unexpected{make_error_code(ColbinError::unsupported_version)};
    }
    if (read_u32(base, OFFSET_ENDIAN) != ENDIAN_MARKER) {
        return std::unexpected{make_error_code(ColbinError::endian_mismatch)};
    }
    return success();
}

/// The sizes a file's header declares.
struct HeaderSizes
{
    uint32_t header_total{0};
    uint32_t row_size{0};
    uint32_t schema_len{0};
};

/// Read the sizes a header declares and hold them against the file's own
/// size.
[[nodiscard]] auto read_header_sizes(uint8_t const* base, uint64_t file_size) noexcept -> StatusValue<HeaderSizes>
{
    HeaderSizes const sizes{
        .header_total = read_u32(base, OFFSET_HEADER_TOTAL),
        .row_size = read_u32(base, OFFSET_ROW_SIZE),
        .schema_len = read_u32(base, OFFSET_SCHEMA_LEN),
    };
    // Compute the minimum header size in uint64 so a hostile schema_len near
    // UINT32_MAX cannot wrap `HEADER_PREAMBLE_BYTES + schema_len` to 0 and
    // bypass the bound. The widened value is also bounded against file_size.
    uint64_t const header_required = static_cast<uint64_t>(HEADER_PREAMBLE_BYTES) + sizes.schema_len;
    if ((header_required > file_size) || (sizes.header_total < header_required) || (sizes.header_total > file_size)) {
        return std::unexpected{make_error_code(ColbinError::truncated_header)};
    }
    if (sizes.row_size == 0) {
        return std::unexpected{make_error_code(ColbinError::invalid_schema)};
    }
    return sizes;
}

/// Parse a schema's text and resolve its columns; the row size they come
/// to has to be the one the header declares.
[[nodiscard]] auto resolve_columns(std::string_view schema_text, uint32_t row_size) -> StatusValue<std::vector<ResolvedColumn>>
{
    auto cols = parse_schema(schema_text);
    if (!cols) {
        return std::unexpected{cols.error()};
    }
    auto resolved = resolve_schema(*cols);
    if (resolved.row_size != row_size) {
        return std::unexpected{make_error_code(ColbinError::schema_row_size_mismatch)};
    }
    return std::move(resolved.columns);
}

}  // namespace

auto Reader::open(std::filesystem::path const& path) -> StatusValue<Reader>
{
    // The reader owns the descriptor and the mapping as soon as it has
    // them, so every early return below closes and unmaps what was taken.
    Reader r;
    r.fd_ = ::open(path.c_str(), O_RDONLY);
    if (r.fd_ < 0) {
        return std::unexpected{io_failure()};
    }
    if (auto const mapped = r.map_file(); !mapped) {
        return std::unexpected{mapped.error()};
    }
    if (auto const loaded = r.load_layout(); !loaded) {
        return std::unexpected{loaded.error()};
    }
    return r;
}

/// Map the whole file, which is open, for reading.
auto Reader::map_file() -> Status
{
    auto const mapping = map_whole_file(fd_);
    if (!mapping) {
        return std::unexpected{mapping.error()};
    }
    base_ = mapping->data();
    mapped_size_ = mapping->size();
    return success();
}

/// Check the header of the mapped file and take its sizes, then its
/// schema.
auto Reader::load_layout() -> Status
{
    if (auto const identity = check_identity(base_); !identity) {
        return identity;
    }
    auto const sizes = read_header_sizes(base_, mapped_size_);
    if (!sizes) {
        return std::unexpected{sizes.error()};
    }
    header_total_ = sizes->header_total;
    row_size_ = sizes->row_size;
    return load_schema(sizes->schema_len);
}

/// Take the schema that follows the header's preamble, and with it the
/// number of rows the mapping can hold.
auto Reader::load_schema(uint32_t schema_len) -> Status
{
    // Reinterpreting memory-mapped file bytes as char — mmap returns void*, the cast to char* is well-defined for byte access.
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
    std::string_view const schema_text{reinterpret_cast<char const*>(base_ + HEADER_PREAMBLE_BYTES), schema_len};
    auto columns = resolve_columns(schema_text, row_size_);
    if (!columns) {
        return std::unexpected{columns.error()};
    }
    schema_ = std::move(*columns);
    // Physical capacity of the mmap: the file-stored `committed_rows` field
    // is clamped to this in row_count() so multiplications by row_size_
    // cannot exceed the mapped region.
    max_rows_ = row_size_ > 0 ? (mapped_size_ - header_total_) / row_size_ : 0;
    return success();
}

Reader::Reader(Reader&& other) noexcept
    : fd_(other.fd_)
    , base_(other.base_)
    , mapped_size_(other.mapped_size_)
    , header_total_(other.header_total_)
    , row_size_(other.row_size_)
    , max_rows_(other.max_rows_)
    , schema_(std::move(other.schema_))
{
    other.fd_ = -1;
    other.base_ = nullptr;
    other.mapped_size_ = 0;
    other.max_rows_ = 0;
}

auto Reader::operator=(Reader&& other) noexcept -> Reader&
{
    if (this != &other) {
        destroy();
        fd_ = other.fd_;
        base_ = other.base_;
        mapped_size_ = other.mapped_size_;
        header_total_ = other.header_total_;
        row_size_ = other.row_size_;
        max_rows_ = other.max_rows_;
        schema_ = std::move(other.schema_);
        other.fd_ = -1;
        other.base_ = nullptr;
        other.mapped_size_ = 0;
        other.max_rows_ = 0;
    }
    return *this;
}

Reader::~Reader() noexcept
{
    destroy();
}

void Reader::destroy() noexcept
{
    if (base_ != nullptr) {
        ::munmap(const_cast<uint8_t*>(base_), mapped_size_);
        base_ = nullptr;
    }
    if (fd_ >= 0) {
        ::close(fd_);
        fd_ = -1;
    }
    mapped_size_ = 0;
}

auto Reader::row_count() const noexcept -> uint64_t
{
    if (base_ == nullptr) {
        return 0;
    }
    // Aligned 8-byte loads are atomic on x86_64 / aarch64; pair the
    // memcpy with an acquire fence so we match the writer's release
    // store of committed_rows.
    uint64_t v = 0;
    std::memcpy(&v, base_ + OFFSET_COMMITTED_ROWS, sizeof(v));
    std::atomic_thread_fence(std::memory_order_acquire);
    // The field is file-controlled and could be set to anything by a hostile
    // writer (or a buggy one that crashed mid-grow). Clamp to the physical
    // capacity of the mmap so row(i) and all_rows() cannot walk past the
    // mapped region.
    return v <= max_rows_ ? v : max_rows_;
}

auto Reader::row(uint64_t index) const noexcept -> std::span<uint8_t const>
{
    if (index >= row_count()) {
        return {};
    }
    return {base_ + header_total_ + (index * row_size_), row_size_};
}

auto Reader::all_rows() const noexcept -> std::span<uint8_t const>
{
    return {base_ + header_total_, row_count() * row_size_};
}

}  // namespace statusbar::colbin
