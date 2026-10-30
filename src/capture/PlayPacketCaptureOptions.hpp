// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "events/PlayPacketEvent.hpp"

#include <cstdint>
#include <expected>
#include <optional>
#include <set>
#include <string>
#include <string_view>

namespace m1tmc {

enum class CapturePayloadMode { Full, Metadata };

struct PlayPacketCaptureOptions {
    CapturePayloadMode payload_mode = CapturePayloadMode::Full;
    std::optional<PacketDirection> direction;
    std::set<std::int32_t> packet_ids;
    std::uint64_t maximum_bytes = 64 * 1024 * 1024;
};

bool matches_capture_filter(const PlayPacketEvent& event, const PlayPacketCaptureOptions& options);
std::expected<void, std::string> apply_capture_option(PlayPacketCaptureOptions& options, std::string_view option, std::string_view value);

}
