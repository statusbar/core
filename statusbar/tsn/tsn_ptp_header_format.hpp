#pragma once

// Copyright 2026 Jeff Koftinoff <jeff.koftinoff@statusbar.com>
// SPDX-License-Identifier: MIT

/// format_to() overloads for the types of tsn_ptp_header.hpp. Split from it
/// so consumers that only need the structs do not pay the compile-time cost
/// of <format>.

#include "statusbar/tsn/tsn_clock_identity_format.hpp"
#include "statusbar/tsn/tsn_ptp_header.hpp"

#include <format>

namespace statusbar::tsn {

template <typename OutputIt>
auto format_to(OutputIt out, PtpPortIdentity const& spi) -> OutputIt
{
    out = format_to(out, spi.clock_identity);
    return std::format_to(out, " port {}", spi.port_number.get());
}

/// Format a Timestamp to an output iterator
template <typename OutputIt>
auto format_to(OutputIt out, PtpTimestamp const& ts) -> OutputIt
{
    return std::format_to(out, "{}.{:09}", ts.seconds(), ts.nanos());
}

/// Format a ClockQuality to an output iterator
template <typename OutputIt>
auto format_to(OutputIt out, PtpClockQuality const& cq) -> OutputIt
{
    return std::format_to(
        out,
        "class={} accuracy={:#04x} variance={:#06x}",
        cq.clock_class.get(),
        cq.clock_accuracy.get(),
        cq.offset_scaled_log_variance.get());
}

}  // namespace statusbar::tsn
