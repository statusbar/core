// Copyright 2026 Jeff Koftinoff <jeff.koftinoff@statusbar.com>
// SPDX-License-Identifier: MIT

#include "statusbar/tsn/tsn_stream_id.hpp"

#include "statusbar/tsn/tsn_stream_id_format.hpp"

#include <iterator>
#include <optional>
#include <string>
#include <string_view>

namespace statusbar::tsn {

auto to_string(StreamId const& stream_id) -> std::string
{
    std::string result;
    result.reserve(22);  // "xx:xx:xx:xx:xx:xx:xxxx"
    format_to(std::back_inserter(result), stream_id);
    return result;
}

namespace {

/// The two texts a stream ID is written as: the EUI-48, then the unique ID.
struct StreamIdParts
{
    std::string_view eui48;
    std::string_view unique_id;
};

/// True for a character that may stand between the EUI-48 and the unique ID
/// when the EUI-48 is written with its own separators.
constexpr auto is_part_separator(char const c) noexcept -> bool
{
    return (c == ':') || (c == '-') || (c == '.') || (c == '/');
}

/// True when the text starts with a 17 character EUI-48
/// ("aa:bb:cc:dd:ee:ff"): either a separator follows it, or the text is the
/// full 22 characters or more.
constexpr auto has_separated_eui48(std::string_view const str) noexcept -> bool
{
    return ((str.size() > 17) && is_part_separator(str[17])) || (str.size() >= 22);
}

/// Find the separator between the EUI-48 and the unique ID of a trimmed
/// stream ID and return the text on each side of it. The EUI-48 is 17
/// characters (with separators) or 12 characters (without); nullopt for any
/// other form.
auto split_stream_id(std::string_view const str) noexcept -> std::optional<StreamIdParts>
{
    if (has_separated_eui48(str)) {
        return StreamIdParts{str.substr(0, 17), str.substr(18)};
    }
    // Might be "aabbccddeeff:1234" format
    if ((str.size() > 12) && (str.size() <= 17)) {
        if (str.find_first_of(":-./ ") == 12) {
            return StreamIdParts{str.substr(0, 12), str.substr(13)};
        }
    }
    return std::nullopt;
}

/// Parse a unique ID: one to four hex digits. nullopt for anything else.
auto parse_unique_id(std::string_view const text) noexcept -> std::optional<uint16_t>
{
    if (text.empty() || (text.size() > 4)) {
        return std::nullopt;
    }
    uint16_t unique_id = 0;
    for (char const c : text) {
        auto const digit = ieee::parse_hex_digit(c);
        if (digit == 255) {
            return std::nullopt;
        }
        unique_id = static_cast<uint16_t>((unique_id << 4) | digit);
    }
    return unique_id;
}

}  // namespace

auto from_string(std::string_view str, StreamId* /*tag*/) noexcept -> std::optional<StreamId>
{
    auto const parts = split_stream_id(ieee::trim_whitespace(str));
    if (!parts) {
        return std::nullopt;
    }
    auto const eui48 = ieee::eui48_from_string(parts->eui48);
    auto const unique_id = parse_unique_id(parts->unique_id);
    if ((!eui48) || (!unique_id)) {
        return std::nullopt;
    }
    return StreamId{*eui48, *unique_id};
}

auto stream_id_from_string(std::string_view str) noexcept -> std::optional<StreamId>
{
    return from_string(str, static_cast<StreamId*>(nullptr));
}

}  // namespace statusbar::tsn
