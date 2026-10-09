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

enum class FingerprintSignal { StatusVersion, StatusProtocol, SecureChat, PayloadChannel, ServerBrand, RegisteredChannel, CommandTree, CommandSuggestion };

struct CommandEvidence;

struct FingerprintSource {
    std::uint64_t session = 0;
    PacketContext context{-1, ProtocolState::Handshake, PacketDirection::ServerToClient};
    std::int32_t packet_id = 0;
    std::optional<std::uint64_t> play_sequence;
    std::int64_t timestamp_unix_us = 0;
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
};

struct FingerprintLimits {
    std::size_t evidence = 128;
    std::size_t payload_bytes = 1024 * 1024;
    std::size_t packet_bytes = 128 * 1024;
    std::size_t value_bytes = 512;
    std::size_t registered_channels = 128;
    std::size_t json_depth = 32;
};

struct FingerprintStats {
    std::size_t evidence = 0;
    std::size_t payload_bytes = 0;
    std::uint64_t relevant_packets = 0;
    std::uint64_t malformed_packets = 0;
    std::uint64_t skipped_packets = 0;
    std::uint64_t evicted_evidence = 0;
    std::uint64_t rejected_signals = 0;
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
    FingerprintSnapshot snapshot(std::uint64_t session = 0) const;
    std::optional<FingerprintEvidence> find(std::uint64_t id) const;

private:
    void append(FingerprintSignal signal, std::string value, std::span<const std::byte> payload, const FingerprintSource& source, std::shared_ptr<const CommandEvidence> command_tree = {});
    void record_status(std::span<const std::byte> payload, const FingerprintSource& source);
    void record_custom_payload(std::span<const std::byte> payload, const FingerprintSource& source);
    void record_commands(std::span<const std::byte> payload, const FingerprintSource& source);
    FingerprintLimits limits;
    FingerprintStats counters;
    std::deque<FingerprintEvidence> evidence;
    std::size_t retained_bytes = 0;
    std::uint64_t next_id = 1;
};

}
