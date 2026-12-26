// Copyright 2026 Jeff Koftinoff <jeff.koftinoff@statusbar.com>
// SPDX-License-Identifier: MIT

#include "statusbar/net/net_traffic_classifier.hpp"

#include <optional>

namespace statusbar::net {

namespace {

/// Layer-2 header fields extracted from a raw frame. `vlan_offset` is
/// the number of extra bytes the VLAN tag adds to every downstream
/// offset computation (0 when untagged, 4 when tagged).
struct FrameHeader
{
    uint16_t outer_ethertype;
    uint16_t ethertype;
    bool is_vlan_tagged;
    uint16_t vlan_vid;
    uint8_t vlan_pcp;
    size_t vlan_offset;
};

auto read_be16(std::span<uint8_t const> frame, size_t offset) noexcept -> uint16_t
{
    return static_cast<uint16_t>((static_cast<uint16_t>(frame[offset]) << 8) | static_cast<uint16_t>(frame[offset + 1]));
}

/// Returns nullopt if the frame is too short to carry an Ethernet II
/// header (and optionally an 802.1Q tag).
auto parse_frame_header(std::span<uint8_t const> frame) noexcept -> std::optional<FrameHeader>
{
    // Need at least 14 bytes to read the ethertype.
    if (frame.size() < 14) {
        return std::nullopt;
    }

    FrameHeader hdr{};
    hdr.outer_ethertype = read_be16(frame, 12);
    hdr.is_vlan_tagged = (hdr.outer_ethertype == 0x8100U);
    hdr.ethertype = hdr.outer_ethertype;

    if (!hdr.is_vlan_tagged) {
        return hdr;
    }

    // VLAN header occupies bytes 14-17:
    //   bytes 14-15: TCI (PCP[15:13] | DEI[12] | VID[11:0])
    //   bytes 16-17: real ethertype
    if (frame.size() < 18) {
        return std::nullopt;
    }
    uint16_t const tci = read_be16(frame, 14);
    hdr.vlan_vid = tci & 0x0FFFU;
    hdr.vlan_pcp = static_cast<uint8_t>((tci >> 13) & 0x07U);
    hdr.ethertype = read_be16(frame, 16);
    hdr.vlan_offset = 4;  // VLAN tag is 4 bytes (TCI + real ethertype)
    return hdr;
}

constexpr auto vlan_pcp_mismatches(ClassifierRule const& rule, bool tagged, uint8_t pcp) noexcept -> bool
{
    return (rule.vlan_pcp != 0xFF) && tagged && (pcp != rule.vlan_pcp);
}

/// VLAN matching: whether the frame's tag is what the rule's vlan_match
/// asks for.
constexpr auto vlan_matches(ClassifierRule const& rule, FrameHeader const& hdr) noexcept -> bool
{
    if (rule.vlan_match == VlanMatch::untagged_only) {
        return !hdr.is_vlan_tagged;
    }
    if (rule.vlan_match == VlanMatch::tagged_any) {
        return hdr.is_vlan_tagged;
    }
    if (rule.vlan_match == VlanMatch::tagged_exact) {
        return hdr.is_vlan_tagged && (hdr.vlan_vid == rule.vlan_id);
    }
    return true;
}

/// IP protocol check (0 = any): whether the frame is IPv4 or IPv6 and
/// carries the rule's protocol.
auto ip_protocol_matches(ClassifierRule const& rule, FrameHeader const& hdr, std::span<uint8_t const> frame) noexcept -> bool
{
    if (rule.ip_protocol == 0) {
        return true;
    }
    bool const is_ipv4 = (hdr.ethertype == 0x0800U);
    bool const is_ipv6 = (hdr.ethertype == 0x86DDU);
    if ((!is_ipv4) && (!is_ipv6)) {
        return false;
    }
    // IPv4: protocol field at IP header offset +9
    // IPv6: next header field at IP header offset +6
    size_t const ip_proto_offset = 14U + hdr.vlan_offset + (is_ipv6 ? 6U : 9U);
    return (frame.size() > ip_proto_offset) && (frame[ip_proto_offset] == rule.ip_protocol);
}

/// The length of the IP header that starts at `ip_start`.
///
/// IPv4: 20-60 bytes (read IHL from low nibble of byte 0).
/// IPv6 base header: 40 bytes (extension headers ignored — UDP
/// traffic in TSN/AVB contexts does not chain extension headers).
///
/// Returns nullopt for an IPv4 header the frame is too short to hold, or
/// one with a malformed IHL.
auto ip_header_length(FrameHeader const& hdr, std::span<uint8_t const> frame, size_t ip_start) noexcept -> std::optional<size_t>
{
    if (hdr.ethertype == 0x86DDU) {
        return 40U;
    }
    if (frame.size() <= ip_start) {
        return std::nullopt;
    }
    // IHL is the low nibble of byte 0 and counts 32-bit words.
    size_t const ip_hdr_len = static_cast<size_t>(frame[ip_start] & 0x0FU) * 4U;
    // RFC 791: IHL minimum is 5 (20 bytes). Anything smaller
    // is malformed; the rule is skipped rather than reading into
    // the payload as if it were the UDP header.
    if (ip_hdr_len < 20U) {
        return std::nullopt;
    }
    return ip_hdr_len;
}

/// Whether the UDP header that starts at `udp_start` carries the
/// destination port.
auto udp_destination_port_is(std::span<uint8_t const> frame, size_t udp_start, uint16_t port) noexcept -> bool
{
    // UDP dest port is at offset 2 within the UDP header
    size_t const udp_port_offset = udp_start + 2U;
    return (frame.size() >= (udp_port_offset + 2U)) && (read_be16(frame, udp_port_offset) == port);
}

/// UDP destination port check (0 = any). A rule with a port matches only
/// when it also names UDP as its IP protocol.
auto udp_port_matches(ClassifierRule const& rule, FrameHeader const& hdr, std::span<uint8_t const> frame) noexcept -> bool
{
    if (rule.udp_port == 0) {
        return true;
    }
    if (rule.ip_protocol != 17U) {
        return false;
    }
    size_t const ip_start = 14U + hdr.vlan_offset;
    auto const ip_hdr_len = ip_header_length(hdr, frame, ip_start);
    if (!ip_hdr_len) {
        return false;
    }
    return udp_destination_port_is(frame, ip_start + *ip_hdr_len, rule.udp_port);
}

/// Whether every check of a rule passes for a frame: ethertype, VLAN, VLAN
/// PCP, IP protocol and UDP destination port, in that order.
auto rule_matches(ClassifierRule const& rule, FrameHeader const& hdr, std::span<uint8_t const> frame) noexcept -> bool
{
    // Ethertype check (0 = any)
    if ((rule.ethertype != 0) && (rule.ethertype != hdr.ethertype)) {
        return false;
    }
    if (!vlan_matches(rule, hdr)) {
        return false;
    }
    // VLAN PCP check (0xFF = any)
    if (vlan_pcp_mismatches(rule, hdr.is_vlan_tagged, hdr.vlan_pcp)) {
        return false;
    }
    return ip_protocol_matches(rule, hdr, frame) && udp_port_matches(rule, hdr, frame);
}

}  // namespace

auto TrafficClassifier::classify(std::span<uint8_t const> frame) const noexcept -> FrameAction
{
    auto const parsed = parse_frame_header(frame);
    if (!parsed) {
        return default_action_;
    }

    // Evaluate rules in order — first match wins
    for (auto const& rule : rules_) {
        if (rule_matches(rule, *parsed, frame)) {
            return rule.action;
        }
    }

    // No rule matched
    return default_action_;
}

}  // namespace statusbar::net
