// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "events/PlayPacketEvent.hpp"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace m1tmc {

enum class FingerprintSignal {
    StatusVersion,
    StatusProtocol,
    SecureChat,
    PayloadChannel,
    ServerBrand,
    RegisteredChannel,
    CommandTree,
    CommandSuggestion,
    SystemMessage,
    MenuTitle,
    StatusPlayersOnline,
    StatusPlayersMaximum
};

struct CommandEvidence;

struct FingerprintSource {
    std::uint64_t session = 0;
    PacketContext context{-1, ProtocolState::Handshake, PacketDirection::ServerToClient};
    std::int32_t packet_id = 0;
    std::optional<std::uint64_t> play_sequence;
    std::int64_t timestamp_unix_us = 0;
};

struct FingerprintRequest {
    FingerprintSource source;
    MinecraftPacket sample;
};

struct FingerprintEvidence {
    std::uint64_t id = 0;
    FingerprintSignal signal = FingerprintSignal::PayloadChannel;
    std::string value;
    std::uint64_t observations = 0;
    FingerprintSource first;
    FingerprintSource last;
    MinecraftPacket sample;
    std::shared_ptr<const CommandEvidence> command_tree = {};
    std::optional<FingerprintRequest> request = {};
};

struct FingerprintLimits {
    std::size_t evidence = 128;
    std::size_t payload_bytes = 1024 * 1024;
    std::size_t packet_bytes = 128 * 1024;
    std::size_t value_bytes = 512;
    std::size_t registered_channels = 128;
    std::size_t json_depth = 32;
    std::size_t pending_requests = 64;
};

struct FingerprintStats {
    std::size_t evidence = 0;
    std::size_t payload_bytes = 0;
    std::uint64_t relevant_packets = 0;
    std::uint64_t malformed_packets = 0;
    std::uint64_t skipped_packets = 0;
    std::uint64_t evicted_evidence = 0;
    std::uint64_t rejected_signals = 0;
    std::uint64_t requests_observed = 0;
    std::uint64_t requests_evicted = 0;
    std::uint64_t responses_unmatched = 0;
};

struct FingerprintSnapshot {
    bool enabled = false;
    FingerprintStats stats;
    std::vector<FingerprintEvidence> entries;
};

std::string_view fingerprint_signal_name(FingerprintSignal signal);

class FingerprintCollector {
public:
    explicit FingerprintCollector(FingerprintLimits limits = {});
    void record_frame(std::span<const std::byte> packet_data, FingerprintSource source);
    void record_play(const PlayPacketEvent& event, std::uint64_t session);
    void record(std::span<const std::byte> payload, FingerprintSource source);
    void close_session(std::uint64_t session);
    FingerprintSnapshot snapshot(std::uint64_t session = 0) const;
    std::optional<FingerprintEvidence> find(std::uint64_t id) const;

private:
    void append(FingerprintSignal signal, std::string value, std::span<const std::byte> payload, const FingerprintSource& source,
        std::shared_ptr<const CommandEvidence> command_tree = {}, std::optional<FingerprintRequest> request = {});
    void record_status(std::span<const std::byte> payload, const FingerprintSource& source);
    void record_custom_payload(std::span<const std::byte> payload, const FingerprintSource& source);
    void record_registered_channels(std::span<const std::byte> data, std::span<const std::byte> payload, const FingerprintSource& source);
    void record_commands(std::span<const std::byte> payload, const FingerprintSource& source);
    void record_request(std::span<const std::byte> payload, const FingerprintSource& source);
    void record_gameplay(std::span<const std::byte> payload, const FingerprintSource& source);
    bool make_room(std::size_t bytes, bool gameplay);
    void expire_requests(std::int64_t timestamp_unix_us);
    std::optional<FingerprintRequest> take_request(const CommandEvidence& commands, const FingerprintSource& source);

    struct PendingRequest {
        FingerprintRequest request;
        std::int32_t transaction;
        bool ambiguous = false;
    };

    FingerprintLimits limits;
    FingerprintStats counters;
    std::deque<FingerprintEvidence> evidence;
    std::deque<PendingRequest> requests;
    std::size_t retained_bytes = 0;
    std::uint64_t next_id = 1;
};

}
