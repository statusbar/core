// Copyright 2026 Jeff Koftinoff <jeff.koftinoff@statusbar.com>
// SPDX-License-Identifier: MIT

#include "statusbar/tsn/tsn_ptp_header.hpp"

#include <string_view>

namespace statusbar::tsn {

auto ptp_message_type_name(uint8_t msg_type) noexcept -> std::string_view
{
    switch (msg_type) {
        case PTP_MESSAGE_SYNC:
            return "Sync";
        case PTP_MESSAGE_DELAY_REQ:
            return "Delay_Req";
        case PTP_MESSAGE_PDELAY_REQ:
            return "Pdelay_Req";
        case PTP_MESSAGE_PDELAY_RESP:
            return "Pdelay_Resp";
        case PTP_MESSAGE_FOLLOW_UP:
            return "Follow_Up";
        case PTP_MESSAGE_DELAY_RESP:
            return "Delay_Resp";
        case PTP_MESSAGE_PDELAY_RESP_FOLLOW_UP:
            return "Pdelay_Resp_Follow_Up";
        case PTP_MESSAGE_ANNOUNCE:
            return "Announce";
        case PTP_MESSAGE_SIGNALING:
            return "Signaling";
        case PTP_MESSAGE_MANAGEMENT:
            return "Management";
        default:
            return "Unknown";
    }
}

}  // namespace statusbar::tsn
