#pragma once

// Copyright 2026 Jeff Koftinoff <jeff.koftinoff@statusbar.com>
// SPDX-License-Identifier: MIT

/// The PTP version 2 wire types that every profile shares: the message types,
/// the common header, and the port identity, timestamp and clock quality that
/// messages are made of. gPTP (IEEE 802.1AS) and the IEEE 1588 profiles over
/// UDP differ in what the header's fields hold, not in its layout.

#include "statusbar/buffer/buffer.hpp"
#include "statusbar/ieee/ieee.hpp"
#include "statusbar/tsn/tsn_clock_identity.hpp"

#include <bit>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>
#include <type_traits>

namespace statusbar::tsn {

using ieee::doublet_t;
using ieee::octet_t;
using ieee::octlet_t;
using ieee::quadlet_t;
using ieee::sextlet_t;

//
// Message types - IEEE 1588-2008 Table 19
//

inline constexpr uint8_t PTP_MESSAGE_SYNC = 0;
inline constexpr uint8_t PTP_MESSAGE_DELAY_REQ = 1;
inline constexpr uint8_t PTP_MESSAGE_PDELAY_REQ = 2;
inline constexpr uint8_t PTP_MESSAGE_PDELAY_RESP = 3;
inline constexpr uint8_t PTP_MESSAGE_FOLLOW_UP = 8;
inline constexpr uint8_t PTP_MESSAGE_DELAY_RESP = 9;
inline constexpr uint8_t PTP_MESSAGE_PDELAY_RESP_FOLLOW_UP = 10;
inline constexpr uint8_t PTP_MESSAGE_ANNOUNCE = 11;
inline constexpr uint8_t PTP_MESSAGE_SIGNALING = 12;
inline constexpr uint8_t PTP_MESSAGE_MANAGEMENT = 13;

/// The name of a message type as the standard writes it, or "Unknown".
[[nodiscard]] auto ptp_message_type_name(uint8_t msg_type) noexcept -> std::string_view;

inline constexpr uint8_t PTP_VERSION = 2;               ///< versionPTP
inline constexpr uint16_t PTP_FLAG_TWO_STEP = 0x0200;   ///< twoStepFlag - IEEE 1588-2008 Table 20
inline constexpr uint16_t PTP_FLAG_TIMESCALE = 0x0008;  ///< ptpTimescale - IEEE 1588-2008 Table 20

//
// PtpPortIdentity (10 bytes) - IEEE 1588-2008 Clause 5.3.5
//

/// A port of a clock: what sends a message.
struct PtpPortIdentity
{
    static constexpr size_t LENGTH = 10;
    ClockIdentity clock_identity;
    doublet_t port_number;

    constexpr PtpPortIdentity() noexcept
        : clock_identity{}
        , port_number{0}
    {}

    constexpr PtpPortIdentity(ClockIdentity const& clock_id, uint16_t port) noexcept
        : clock_identity{clock_id}
        , port_number{port}
    {}

    [[nodiscard]] static constexpr auto size() noexcept -> size_t { return LENGTH; }

    auto operator<=>(PtpPortIdentity const& rhs) const noexcept -> std::strong_ordering = default;
};

static_assert(sizeof(PtpPortIdentity) == 10, "PtpPortIdentity must be exactly 10 bytes");

//
// PtpTimestamp (10 bytes) - IEEE 1588-2008 Clause 5.3.3
//

/// A time since the PTP epoch as messages carry it.
struct PtpTimestamp
{
    static constexpr size_t LENGTH = 10;
    /// One past the latest time to_ns() gives: 2^62. The difference of two times below it fits 64 bits.
    static constexpr int64_t TIME_LIMIT_NS = int64_t{1} << 62U;

    // 48-bit seconds + 32-bit nanoseconds, both network byte order
    // (ieee ordered types: byte-backed, alignment 1, no padding).
    sextlet_t seconds_field;
    quadlet_t nanoseconds_field;

    constexpr PtpTimestamp() noexcept
        : seconds_field{0}
        , nanoseconds_field{0}
    {}

    constexpr PtpTimestamp(uint64_t secs, uint32_t nsecs) noexcept
        : seconds_field{secs}
        , nanoseconds_field{nsecs}
    {}

    [[nodiscard]] static constexpr auto size() noexcept -> size_t { return LENGTH; }

    [[nodiscard]] constexpr auto seconds() const noexcept -> uint64_t { return seconds_field.get(); }

    constexpr void set_seconds(uint64_t secs) noexcept { seconds_field = secs; }

    [[nodiscard]] constexpr auto nanos() const noexcept -> uint32_t { return nanoseconds_field.get(); }

    constexpr void set_nanos(uint32_t nsecs) noexcept { nanoseconds_field = nsecs; }

    /// The time in nanoseconds; none when it is no time: a second or more of
    /// nanoseconds, or seconds that are not below the whole seconds in TIME_LIMIT_NS.
    [[nodiscard]] constexpr auto to_ns() const noexcept -> std::optional<int64_t>
    {
        constexpr uint64_t NS_PER_SECOND = 1'000'000'000U;
        if ((nanos() >= NS_PER_SECOND) || (seconds() >= (static_cast<uint64_t>(TIME_LIMIT_NS) / NS_PER_SECOND))) {
            return std::nullopt;
        }
        return static_cast<int64_t>((seconds() * NS_PER_SECOND) + nanos());
    }

    auto operator<=>(PtpTimestamp const& rhs) const noexcept -> std::strong_ordering = default;
};

static_assert(sizeof(PtpTimestamp) == 10, "PtpTimestamp must be exactly 10 bytes");

//
// PtpClockQuality (4 bytes) - IEEE 1588-2008 Clause 5.3.7
//

/// What a master announces of its clock, for the choice of the best one.
struct PtpClockQuality
{
    static constexpr size_t LENGTH = 4;
    octet_t clock_class;
    octet_t clock_accuracy;
    doublet_t offset_scaled_log_variance;

    constexpr PtpClockQuality() noexcept
        : clock_class{0}
        , clock_accuracy{0}
        , offset_scaled_log_variance{0}
    {}

    constexpr PtpClockQuality(uint8_t cls, uint8_t accuracy, uint16_t variance) noexcept
        : clock_class{cls}
        , clock_accuracy{accuracy}
        , offset_scaled_log_variance{variance}
    {}

    [[nodiscard]] static constexpr auto size() noexcept -> size_t { return LENGTH; }

    auto operator<=>(PtpClockQuality const& rhs) const noexcept -> std::strong_ordering = default;
};

static_assert(sizeof(PtpClockQuality) == 4, "PtpClockQuality must be exactly 4 bytes");

//
// PtpMessageHeader (34 bytes) - IEEE 1588-2019 Clause 13.3
//

/// The header that every message begins with. It is only the layout: whether
/// the fields hold what a profile requires is for the profile to check.
struct PtpMessageHeader
{
    static constexpr size_t LENGTH = 34;

    // Byte 0: major_sdo_id (4 bits) | message_type (4 bits)
    octet_t sdo_id_message_type;
    // Byte 1: minor_version_ptp (4 bits) | version_ptp (4 bits)
    octet_t version;
    // Bytes 2-3: message length
    doublet_t message_length;
    // Byte 4: domain number
    octet_t domain_number;
    // Byte 5: minor_sdo_id
    octet_t minor_sdo_id;
    // Bytes 6-7: flags
    doublet_t flags;
    // Bytes 8-15: correction field (64-bit; signed per IEEE 1588, accessed via correction_field())
    octlet_t correction_field_raw;
    // Bytes 16-19: message type specific
    quadlet_t message_type_specific;
    // Bytes 20-29: source port identity (10 bytes)
    PtpPortIdentity source_port_identity;
    // Bytes 30-31: sequence ID
    doublet_t sequence_id;
    // Byte 32: control field
    octet_t control_field;
    // Byte 33: log message interval
    octet_t log_message_interval;

    constexpr PtpMessageHeader() noexcept = default;

    // Packed bit-field accessors (byte 0 and byte 1)

    /// Get major SDO ID (upper 4 bits of byte 0)
    [[nodiscard]] constexpr auto major_sdo_id() const noexcept -> uint8_t { return sdo_id_message_type.get_bits<uint8_t>(0xF0, 4); }

    /// Set major SDO ID
    constexpr void set_major_sdo_id(uint8_t sdo_id) noexcept { sdo_id_message_type.set_bits(0xF0, 4, sdo_id); }

    /// Get message type (lower 4 bits of byte 0)
    [[nodiscard]] constexpr auto message_type() const noexcept -> uint8_t { return sdo_id_message_type.get_bits<uint8_t>(0x0F, 0); }

    /// Set message type
    constexpr void set_message_type(uint8_t msg_type) noexcept { sdo_id_message_type.set_bits(0x0F, 0, msg_type); }

    /// Get minor version PTP (upper 4 bits of byte 1)
    [[nodiscard]] constexpr auto minor_version_ptp() const noexcept -> uint8_t { return version.get_bits<uint8_t>(0xF0, 4); }

    /// Set minor version PTP
    constexpr void set_minor_version_ptp(uint8_t minor_ver) noexcept { version.set_bits(0xF0, 4, minor_ver); }

    /// Get version PTP (lower 4 bits of byte 1)
    [[nodiscard]] constexpr auto version_ptp() const noexcept -> uint8_t { return version.get_bits<uint8_t>(0x0F, 0); }

    /// Set version PTP
    constexpr void set_version_ptp(uint8_t ver) noexcept { version.set_bits(0x0F, 0, ver); }

    /// Get correction field. Per IEEE 1588 the correctionField is a signed 64-bit
    /// integer in 16.16 fixed-point nanoseconds; the wire value is stored in
    /// correction_field_raw (unsigned) and bit_cast to int64_t here.
    [[nodiscard]] constexpr auto correction_field() const noexcept -> int64_t
    {
        return std::bit_cast<int64_t>(static_cast<uint64_t>(correction_field_raw));
    }

    /// Set correction field (signed per IEEE 1588).
    constexpr void set_correction_field(int64_t cf) noexcept { correction_field_raw = std::bit_cast<uint64_t>(cf); }

    /// The controlField of a message type - IEEE 1588-2008 Table 23
    [[nodiscard]] static constexpr auto control_field_of(uint8_t const msg_type) noexcept -> uint8_t
    {
        switch (msg_type) {
            case PTP_MESSAGE_SYNC:
                return 0;
            case PTP_MESSAGE_DELAY_REQ:
                return 1;
            case PTP_MESSAGE_FOLLOW_UP:
                return 2;
            case PTP_MESSAGE_DELAY_RESP:
                return 3;
            case PTP_MESSAGE_MANAGEMENT:
                return 4;
            default:
                return 5;
        }
    }

    /// Initialize the header of a version 2 message, all else zero. A profile
    /// that needs a majorSdoId or flags sets them after this.
    constexpr void init(uint8_t const msg_type, uint16_t const msg_len, uint16_t const seq_id = 0) noexcept
    {
        *this = PtpMessageHeader{};
        set_message_type(msg_type);
        set_version_ptp(PTP_VERSION);
        message_length = msg_len;
        sequence_id = seq_id;
        control_field = control_field_of(msg_type);
    }

    /// Check if this is a Sync message
    [[nodiscard]] constexpr auto is_sync() const noexcept -> bool { return message_type() == PTP_MESSAGE_SYNC; }

    /// Check if this is a Follow_Up message
    [[nodiscard]] constexpr auto is_follow_up() const noexcept -> bool { return message_type() == PTP_MESSAGE_FOLLOW_UP; }

    /// Check if this is a Pdelay_Req message
    [[nodiscard]] constexpr auto is_pdelay_req() const noexcept -> bool { return message_type() == PTP_MESSAGE_PDELAY_REQ; }

    /// Check if this is a Pdelay_Resp message
    [[nodiscard]] constexpr auto is_pdelay_resp() const noexcept -> bool { return message_type() == PTP_MESSAGE_PDELAY_RESP; }

    /// Check if this is a Pdelay_Resp_Follow_Up message
    [[nodiscard]] constexpr auto is_pdelay_resp_follow_up() const noexcept -> bool
    {
        return message_type() == PTP_MESSAGE_PDELAY_RESP_FOLLOW_UP;
    }

    /// Check if this is an Announce message
    [[nodiscard]] constexpr auto is_announce() const noexcept -> bool { return message_type() == PTP_MESSAGE_ANNOUNCE; }

    /// Check if this is a Signaling message
    [[nodiscard]] constexpr auto is_signaling() const noexcept -> bool { return message_type() == PTP_MESSAGE_SIGNALING; }

    /// Check if this is a Management message
    [[nodiscard]] constexpr auto is_management() const noexcept -> bool { return message_type() == PTP_MESSAGE_MANAGEMENT; }

    // Validation

    /// Check if a message type value is valid per IEEE 1588-2019 Table 36.
    /// Event messages: 0-3 (Sync, Delay_Req, Pdelay_Req, Pdelay_Resp)
    /// General messages: 8-13 (Follow_Up, Delay_Resp, Pdelay_Resp_Follow_Up, Announce, Signaling, Management)
    [[nodiscard]] static constexpr auto is_valid_message_type(uint8_t mt) noexcept -> bool
    {
        return (mt <= 3) || ((mt >= 8) && (mt <= 13));
    }

    auto operator<=>(PtpMessageHeader const& rhs) const noexcept -> std::strong_ordering = default;
};

// Compile-time layout verification
static_assert(sizeof(PtpMessageHeader) == 34, "PtpMessageHeader must be exactly 34 bytes");
static_assert(alignof(PtpMessageHeader) <= 8, "PtpMessageHeader alignment must not exceed 8 bytes");
static_assert(offsetof(PtpMessageHeader, sdo_id_message_type) == 0, "sdo_id_message_type must be at offset 0");
static_assert(offsetof(PtpMessageHeader, version) == 1, "version must be at offset 1");
static_assert(offsetof(PtpMessageHeader, message_length) == 2, "message_length must be at offset 2");
static_assert(offsetof(PtpMessageHeader, domain_number) == 4, "domain_number must be at offset 4");
static_assert(offsetof(PtpMessageHeader, minor_sdo_id) == 5, "minor_sdo_id must be at offset 5");
static_assert(offsetof(PtpMessageHeader, flags) == 6, "flags must be at offset 6");
static_assert(offsetof(PtpMessageHeader, correction_field_raw) == 8, "correction_field_raw must be at offset 8");
static_assert(offsetof(PtpMessageHeader, message_type_specific) == 16, "message_type_specific must be at offset 16");
static_assert(offsetof(PtpMessageHeader, source_port_identity) == 20, "source_port_identity must be at offset 20");
static_assert(offsetof(PtpMessageHeader, sequence_id) == 30, "sequence_id must be at offset 30");
static_assert(offsetof(PtpMessageHeader, control_field) == 32, "control_field must be at offset 32");
static_assert(offsetof(PtpMessageHeader, log_message_interval) == 33, "log_message_interval must be at offset 33");

}  // namespace statusbar::tsn

template <>
struct statusbar::traits::is_serializable_wire_fixed_struct<statusbar::tsn::PtpPortIdentity> : std::true_type
{};

template <>
struct statusbar::traits::is_serializable_wire_fixed_struct<statusbar::tsn::PtpTimestamp> : std::true_type
{};

template <>
struct statusbar::traits::is_serializable_wire_fixed_struct<statusbar::tsn::PtpClockQuality> : std::true_type
{};

template <>
struct statusbar::traits::is_serializable_wire_fixed_struct<statusbar::tsn::PtpMessageHeader> : std::true_type
{};

// For ADL to find the template functions
namespace statusbar::tsn {
using protocol::load_unchecked;
using protocol::store_unchecked;
}  // namespace statusbar::tsn
