// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "capture/CaptureAnalysis.hpp"

#include <filesystem>
#include <ostream>
#include <span>

namespace m1tmc {

struct CapturedPacketSnapshot {
    std::string source;
    std::uint64_t line = 0;
    std::string session;
    std::uint64_t sequence = 0;
    std::uint64_t timestamp = 0;
    PacketContext context;
    CapturePayloadSelection variant = CapturePayloadSelection::Original;
    CapturedPacket packet;
};

std::expected<CapturedPacketSnapshot, std::string> snapshot_capture_packet(
    const CaptureRecord& record, CapturePayloadSelection variant, std::string source, std::uint64_t line);
std::string compare_captured_packets(const CapturedPacketSnapshot& left, const CapturedPacketSnapshot& right);
int run_capture_comparison(std::span<const std::string_view> arguments, std::ostream& output, std::ostream& errors);

}
