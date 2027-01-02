// Copyright 2026 Jeff Koftinoff <jeff.koftinoff@statusbar.com>
// SPDX-License-Identifier: MIT

#include "statusbar/buffer/buffer.hpp"
#include "statusbar/test/test.hpp"
#include "statusbar/tsn/tsn_ptp_header_format.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <iterator>
#include <optional>
#include <string>

using namespace statusbar;
using namespace statusbar::tsn;

namespace {

constexpr ClockIdentity CLOCK{0x00, 0x1B, 0x21, 0xFF, 0xFE, 0xAA, 0xBB, 0xCC};

// A gPTP Follow_Up's header as it is on the wire
constexpr std::array<uint8_t, PtpMessageHeader::LENGTH> WIRE{
    0x18, 0x02, 0x00, 0x4C, 0x07, 0x09, 0x00, 0x08,  // type, version, length, domain, minorSdoId, flags
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFE, 0x80, 0x00,  // correctionField: -1.5 ns
    0x01, 0x02, 0x03, 0x04,                          // messageTypeSpecific
    0x00, 0x1B, 0x21, 0xFF, 0xFE, 0xAA, 0xBB, 0xCC,  // clockIdentity
    0x00, 0x05,                                      // portNumber
    0x12, 0x34, 0x02, 0xFD};                         // sequenceId, controlField, logMessageInterval

}  // namespace

TEST(tsn_ptp_header, every_field_is_read_from_its_place)
{
    PtpMessageHeader header;
    span_load(header, WIRE);
    EXPECT_EQ(header.major_sdo_id(), 1);
    EXPECT_EQ(header.message_type(), PTP_MESSAGE_FOLLOW_UP);
    EXPECT_TRUE(header.is_follow_up() && (!header.is_sync()));
    EXPECT_EQ(header.version_ptp(), PTP_VERSION);
    EXPECT_EQ(header.message_length.get(), 0x4C);
    EXPECT_EQ(header.domain_number.get(), 7);
    EXPECT_EQ(header.minor_sdo_id.get(), 9);
    EXPECT_EQ(header.flags.get(), PTP_FLAG_TIMESCALE);
    EXPECT_TRUE(header.correction_field() == -98304);
    EXPECT_TRUE(header.message_type_specific.get() == 0x01020304U);
    EXPECT_TRUE((header.source_port_identity == PtpPortIdentity{CLOCK, 5}));
    EXPECT_EQ(header.sequence_id.get(), 0x1234);
    EXPECT_EQ(header.control_field.get(), 2);
    EXPECT_EQ(static_cast<int8_t>(header.log_message_interval.get()), -3);
}

TEST(tsn_ptp_header, a_header_is_written_as_it_was_read)
{
    PtpMessageHeader header;
    span_load(header, WIRE);
    std::array<uint8_t, PtpMessageHeader::LENGTH> out{};
    span_store(out, header);
    EXPECT_TRUE(out == WIRE);
}

TEST(tsn_ptp_header, init_says_nothing_of_a_profile)
{
    PtpMessageHeader header;
    span_load(header, WIRE);
    header.init(PTP_MESSAGE_ANNOUNCE, 64, 9);
    EXPECT_EQ(header.major_sdo_id(), 0);
    EXPECT_EQ(header.message_type(), PTP_MESSAGE_ANNOUNCE);
    EXPECT_EQ(header.version.get(), PTP_VERSION);
    EXPECT_EQ(header.message_length.get(), 64);
    EXPECT_EQ(header.flags.get(), 0);
    EXPECT_TRUE(header.correction_field() == 0);
    EXPECT_TRUE(header.source_port_identity == PtpPortIdentity{});
    EXPECT_EQ(header.sequence_id.get(), 9);
    EXPECT_EQ(header.control_field.get(), 5);
}

TEST(tsn_ptp_header, a_message_type_has_its_control_field)
{
    EXPECT_EQ(PtpMessageHeader::control_field_of(PTP_MESSAGE_SYNC), 0);
    EXPECT_EQ(PtpMessageHeader::control_field_of(PTP_MESSAGE_DELAY_REQ), 1);
    EXPECT_EQ(PtpMessageHeader::control_field_of(PTP_MESSAGE_FOLLOW_UP), 2);
    EXPECT_EQ(PtpMessageHeader::control_field_of(PTP_MESSAGE_DELAY_RESP), 3);
    EXPECT_EQ(PtpMessageHeader::control_field_of(PTP_MESSAGE_MANAGEMENT), 4);
    EXPECT_EQ(PtpMessageHeader::control_field_of(PTP_MESSAGE_PDELAY_REQ), 5);
}

TEST(tsn_ptp_header, a_timestamp_has_48_bits_of_seconds)
{
    constexpr std::array<uint8_t, PtpTimestamp::LENGTH> BYTES{0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x3B, 0x9A, 0xC9, 0xFF};
    PtpTimestamp time;
    span_load(time, BYTES);
    EXPECT_TRUE(time.seconds() == 0x010203040506U);
    EXPECT_TRUE(time.nanos() == 999'999'999U);
}

TEST(tsn_ptp_header, only_a_time_is_given_in_nanoseconds)
{
    constexpr uint64_t LIMIT_SECONDS = static_cast<uint64_t>(PtpTimestamp::TIME_LIMIT_NS) / 1'000'000'000U;
    EXPECT_TRUE(PtpTimestamp{}.to_ns() == int64_t{0});
    EXPECT_TRUE((PtpTimestamp{1'798'761'600U, 999'999'999U}.to_ns() == int64_t{1'798'761'600'999'999'999}));
    EXPECT_TRUE((PtpTimestamp{1, 1'000'000'000U}.to_ns() == std::nullopt));
    EXPECT_TRUE((PtpTimestamp{LIMIT_SECONDS - 1, 999'999'999U}.to_ns().value_or(-1) < PtpTimestamp::TIME_LIMIT_NS));
    EXPECT_TRUE((PtpTimestamp{LIMIT_SECONDS - 1, 999'999'999U}.to_ns().value_or(-1) > 0));
    EXPECT_TRUE((PtpTimestamp{LIMIT_SECONDS, 0}.to_ns() == std::nullopt));
    EXPECT_TRUE((PtpTimestamp{0xFFFF'FFFF'FFFFU, 0}.to_ns() == std::nullopt));
}

TEST(tsn_ptp_header, a_message_type_has_the_standards_name)
{
    EXPECT_TRUE(ptp_message_type_name(PTP_MESSAGE_SYNC) == "Sync");
    EXPECT_TRUE(ptp_message_type_name(PTP_MESSAGE_DELAY_REQ) == "Delay_Req");
    EXPECT_TRUE(ptp_message_type_name(PTP_MESSAGE_PDELAY_REQ) == "Pdelay_Req");
    EXPECT_TRUE(ptp_message_type_name(PTP_MESSAGE_PDELAY_RESP) == "Pdelay_Resp");
    EXPECT_TRUE(ptp_message_type_name(PTP_MESSAGE_FOLLOW_UP) == "Follow_Up");
    EXPECT_TRUE(ptp_message_type_name(PTP_MESSAGE_DELAY_RESP) == "Delay_Resp");
    EXPECT_TRUE(ptp_message_type_name(PTP_MESSAGE_PDELAY_RESP_FOLLOW_UP) == "Pdelay_Resp_Follow_Up");
    EXPECT_TRUE(ptp_message_type_name(PTP_MESSAGE_ANNOUNCE) == "Announce");
    EXPECT_TRUE(ptp_message_type_name(PTP_MESSAGE_SIGNALING) == "Signaling");
    EXPECT_TRUE(ptp_message_type_name(PTP_MESSAGE_MANAGEMENT) == "Management");
    EXPECT_TRUE(ptp_message_type_name(4) == "Unknown");
    EXPECT_TRUE(PtpMessageHeader::is_valid_message_type(PTP_MESSAGE_MANAGEMENT));
    EXPECT_FALSE(PtpMessageHeader::is_valid_message_type(4));
    EXPECT_FALSE(PtpMessageHeader::is_valid_message_type(14));
}

TEST(tsn_ptp_header, its_parts_are_formatted)
{
    std::string text;
    format_to(std::back_inserter(text), PtpPortIdentity{CLOCK, 5});
    EXPECT_TRUE(text == "00:1b:21:ff:fe:aa:bb:cc port 5");
    text.clear();
    format_to(std::back_inserter(text), PtpTimestamp{12, 34});
    EXPECT_TRUE(text == "12.000000034");
    text.clear();
    format_to(std::back_inserter(text), PtpClockQuality{6, 0x21, 0x4E5D});
    EXPECT_TRUE(text == "class=6 accuracy=0x21 variance=0x4e5d");
}

// PtpPortIdentity tests

TEST(tsn_ptp_port_identity, default_constructor)
{
    PtpPortIdentity spi;
    EXPECT_EQ(spi.clock_identity.to_uint64(), 0U);
    EXPECT_EQ(spi.port_number.get(), 0U);
}

TEST(tsn_ptp_port_identity, value_constructor)
{
    ClockIdentity clock_id(0x1234567890ABCDEFULL);
    PtpPortIdentity spi(clock_id, 1);

    EXPECT_EQ(spi.clock_identity.to_uint64(), 0x1234567890ABCDEFULL);
    EXPECT_EQ(spi.port_number.get(), 1U);
}

TEST(tsn_ptp_port_identity, serialization)
{
    ClockIdentity clock_id(0x1234567890ABCDEFULL);
    PtpPortIdentity spi(clock_id, 42);

    std::array<uint8_t, 10> buf{};
    auto stored = store_unchecked(buf, spi);
    EXPECT_EQ(stored, 10U);

    PtpPortIdentity loaded;
    auto loaded_size = load_unchecked(buf, &loaded);
    EXPECT_EQ(loaded_size, 10U);

    EXPECT_TRUE(loaded == spi);
}

// PtpTimestamp tests

TEST(tsn_ptp_timestamp, default_constructor)
{
    PtpTimestamp ts;
    EXPECT_EQ(ts.seconds(), 0U);
    EXPECT_EQ(ts.nanos(), 0U);
}

TEST(tsn_ptp_timestamp, value_constructor)
{
    PtpTimestamp ts(12345678901234ULL, 500000000);
    EXPECT_EQ(ts.seconds(), 12345678901234ULL);
    EXPECT_EQ(ts.nanos(), 500000000U);
}

TEST(tsn_ptp_timestamp, setters)
{
    PtpTimestamp ts;
    ts.set_seconds(999888777666ULL);
    ts.set_nanos(123456789);

    EXPECT_EQ(ts.seconds(), 999888777666ULL);
    EXPECT_EQ(ts.nanos(), 123456789U);
}

TEST(tsn_ptp_timestamp, serialization)
{
    PtpTimestamp ts(12345678901234ULL, 500000000);

    std::array<uint8_t, 10> buf{};
    auto stored = store_unchecked(buf, ts);
    EXPECT_EQ(stored, 10U);

    PtpTimestamp loaded;
    auto loaded_size = load_unchecked(buf, &loaded);
    EXPECT_EQ(loaded_size, 10U);

    EXPECT_EQ(loaded.seconds(), ts.seconds());
    EXPECT_EQ(loaded.nanos(), ts.nanos());
}

// PtpClockQuality tests

TEST(tsn_ptp_clock_quality, default_constructor)
{
    PtpClockQuality cq;
    EXPECT_EQ(cq.clock_class.get(), 0);
    EXPECT_EQ(cq.clock_accuracy.get(), 0);
    EXPECT_EQ(cq.offset_scaled_log_variance.get(), 0);
}

TEST(tsn_ptp_clock_quality, value_constructor)
{
    PtpClockQuality cq(248, 0x21, 0x4100);
    EXPECT_EQ(cq.clock_class.get(), 248);
    EXPECT_EQ(cq.clock_accuracy.get(), 0x21);
    EXPECT_EQ(cq.offset_scaled_log_variance.get(), 0x4100);
}

TEST(tsn_ptp_clock_quality, serialization)
{
    PtpClockQuality cq(248, 0x21, 0x4100);

    std::array<uint8_t, 4> buf{};
    auto stored = store_unchecked(buf, cq);
    EXPECT_EQ(stored, 4U);

    PtpClockQuality loaded;
    auto loaded_size = load_unchecked(buf, &loaded);
    EXPECT_EQ(loaded_size, 4U);

    EXPECT_TRUE(loaded == cq);
}

TEST_MAIN(statusbar_tsn, tsn_ptp_header_test)
