// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "events/PlayPacketEvent.hpp"

#include <vector>

namespace m1tmc {

inline constexpr std::size_t MAXIMUM_TEST_RUN_RESPONSES = 32;
inline constexpr std::size_t MAXIMUM_TEST_RUN_RESPONSE_PAYLOAD = 4096;
inline constexpr std::size_t MAXIMUM_TEST_RUN_RESPONSE_BYTES = 16 * 1024;

enum class PacketTestRunWindowStatus {
    NotStarted,
    Disabled,
    Open,
    Completed,
    Interrupted
};

enum class PacketTestRunResponseKind {
    Other,
    PlayerCorrection,
    InventoryUpdate,
    Disconnect
};

struct PacketTestRunResponse {
    std::uint64_t sequence;
    std::int64_t timestamp_unix_us;
    std::uint64_t after_write_us;
    PacketContext context;
    MinecraftPacket packet;
    std::size_t payload_size;
    bool payload_truncated;
    bool validation_failed;
    PacketTestRunResponseKind kind;
};

struct PacketTestRunResponses {
    PacketTestRunWindowStatus status = PacketTestRunWindowStatus::NotStarted;
    std::uint64_t elapsed_us = 0;
    std::uint64_t observed_packets = 0;
    std::uint64_t omitted_packets = 0;
    std::uint64_t player_corrections = 0;
    std::uint64_t inventory_updates = 0;
    std::uint64_t disconnect_packets = 0;
    std::size_t retained_bytes = 0;
    bool session_closed = false;
    std::vector<PacketTestRunResponse> packets;
};

std::string_view packet_test_run_window_name(PacketTestRunWindowStatus status);
std::string_view packet_test_run_response_name(PacketTestRunResponseKind kind);
PacketTestRunResponseKind packet_test_run_response_kind(const MinecraftPacket& packet, const PacketContext& context);
void record_test_run_response(PacketTestRunResponses& responses, const PlayPacketEvent& event, std::uint64_t after_write_us);
std::string describe_test_run_responses(const PacketTestRunResponses& responses);
std::string describe_test_run_response(const PacketTestRunResponse& response);

}
