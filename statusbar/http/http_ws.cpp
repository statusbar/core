// Copyright 2026 Jeff Koftinoff <jeff.koftinoff@statusbar.com>
// SPDX-License-Identifier: MIT

#include "statusbar/http/http_ws.hpp"

namespace statusbar::http {

namespace {

/// Whether an opcode is one RFC 6455 defines.
[[nodiscard]] auto is_defined_opcode(WsOpcode opcode) noexcept -> bool
{
    switch (opcode) {
        case WsOpcode::continuation:
        case WsOpcode::text:
        case WsOpcode::binary:
        case WsOpcode::close:
        case WsOpcode::ping:
        case WsOpcode::pong:
            return true;
        default:
            return false;
    }
}

/// Read the first two bytes of a frame header: FIN, the opcode and the
/// mask flag. A protocol error for RSV bits without a negotiated
/// extension, or for an opcode nobody defined.
[[nodiscard]] auto read_flags_and_opcode(uint8_t b0, uint8_t b1, WsFrameHeader& out) noexcept -> WsParse
{
    auto const opcode = WsOpcode(b0 & 0x0FU);
    if (((b0 & 0x70U) != 0) || (!is_defined_opcode(opcode))) {
        return WsParse::protocol_error;
    }
    out.fin = (b0 & 0x80U) != 0;
    out.opcode = opcode;
    out.masked = (b1 & 0x80U) != 0;
    return WsParse::ok;
}

/// A frame's payload length, and the offset in the header just past the
/// bytes that gave it.
struct PayloadLength
{
    uint64_t len{0};
    size_t at{2};
};

/// Read the payload length: the 7 bits of the second byte, or the 16 or
/// 64 bits that follow it.
[[nodiscard]] auto read_payload_length(std::span<uint8_t const> bytes, PayloadLength& length) noexcept -> WsParse
{
    length.len = bytes[1] & 0x7FU;
    if (length.len == 126) {
        if (bytes.size() < (length.at + 2)) {
            return WsParse::need_more;
        }
        length.len = (uint64_t(bytes[length.at]) << 8) | uint64_t(bytes[length.at + 1]);
        length.at += 2;
    } else if (length.len == 127) {
        if (bytes.size() < (length.at + 8)) {
            return WsParse::need_more;
        }
        length.len = 0;
        for (int i = 0; i < 8; ++i) {
            length.len = (length.len << 8) | uint64_t(bytes[length.at + size_t(i)]);
        }
        if ((length.len >> 63) != 0) {
            return WsParse::protocol_error;  // top bit must be zero
        }
        length.at += 8;
    }
    return WsParse::ok;
}

/// Read the masking key of a masked frame, then give the header its
/// payload length and its own length.
[[nodiscard]] auto read_mask_and_finish(std::span<uint8_t const> bytes, PayloadLength length, WsFrameHeader& out) noexcept
    -> WsParse
{
    if (out.masked) {
        if (bytes.size() < (length.at + 4)) {
            return WsParse::need_more;
        }
        out.mask = {bytes[length.at], bytes[length.at + 1], bytes[length.at + 2], bytes[length.at + 3]};
        length.at += 4;
    }
    out.payload_len = length.len;
    out.header_len = length.at;
    return WsParse::ok;
}

}  // namespace

auto ws_parse_frame_header(std::span<uint8_t const> bytes, WsFrameHeader& out) noexcept -> WsParse
{
    if (bytes.size() < 2) {
        return WsParse::need_more;
    }
    if (auto const read = read_flags_and_opcode(bytes[0], bytes[1], out); read != WsParse::ok) {
        return read;
    }
    PayloadLength length{};
    if (auto const read = read_payload_length(bytes, length); read != WsParse::ok) {
        return read;
    }
    if (ws_is_control(out.opcode) && ((!out.fin) || (length.len > 125))) {
        return WsParse::protocol_error;  // control frames: short, unfragmented
    }
    return read_mask_and_finish(bytes, length, out);
}

void ws_unmask(std::span<uint8_t> payload, std::array<uint8_t, 4> const& mask, uint64_t offset) noexcept
{
    for (size_t i = 0; i < payload.size(); ++i) {
        payload[i] ^= mask[(offset + i) % 4];
    }
}

auto ws_write_frame_header(std::span<uint8_t> out, WsOpcode opcode, bool fin, uint64_t payload_len) noexcept -> size_t
{
    size_t const need = payload_len <= 125 ? 2 : payload_len <= 0xFFFF ? 4 : 10;
    if (out.size() < need) {
        return 0;
    }
    out[0] = uint8_t((fin ? 0x80U : 0x00U) | uint8_t(opcode));
    if (payload_len <= 125) {
        out[1] = uint8_t(payload_len);
    } else if (payload_len <= 0xFFFF) {
        out[1] = 126;
        out[2] = uint8_t(payload_len >> 8);
        out[3] = uint8_t(payload_len);
    } else {
        out[1] = 127;
        for (int i = 0; i < 8; ++i) {
            out[2 + size_t(i)] = uint8_t(payload_len >> (56 - (8 * i)));
        }
    }
    return need;
}

}  // namespace statusbar::http
