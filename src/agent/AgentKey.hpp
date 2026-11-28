// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "crypto/Crypto.hpp"
#include "events/ClientTarget.hpp"

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>

namespace m1tmc {

using AgentKeyFingerprint = Sha256Digest;
inline constexpr std::size_t AGENT_REGISTRATION_BYTE_COUNT = 4 + sizeof(std::uint64_t) + AgentKeyFingerprint{}.size() + MinecraftSharedSecret{}.size();

struct AgentKey {
    std::uint64_t process_identifier;
    AgentKeyFingerprint fingerprint;
    MinecraftSharedSecret shared_secret;

    void clear_secret();
};

std::optional<AgentKey> decode_agent_key(std::span<const std::byte> message);
std::optional<AgentKeyFingerprint> fingerprint_agent_secret(std::span<const std::byte> encrypted_secret);

inline constexpr std::size_t AGENT_INPUT_RELEASE_BYTES = 32;
inline constexpr std::size_t AGENT_INPUT_BYTE_COUNT = 4 + AgentKeyFingerprint{}.size() + Sha256Digest{}.size() + 6 * sizeof(std::uint64_t) + 6 * sizeof(double) + AGENT_INPUT_RELEASE_BYTES;
inline constexpr std::size_t AGENT_TARGET_INPUT_BYTE_COUNT = AGENT_INPUT_BYTE_COUNT + 64;

struct AgentInput {
    AgentKeyFingerprint fingerprint{};
    Sha256Digest token{};
    std::uint64_t request = 0;
    std::uint64_t sequence = 0;
    std::uint64_t timestamp_ms = 0;
    std::array<double, 3> origin{};
    std::array<double, 3> direction{};
    std::string release;
    std::uint64_t control_revision = 0;
    std::uint64_t active_request = 0;
    std::uint64_t dropped_observations = 0;
    std::optional<ClientTarget> target;
};

std::optional<AgentInput> decode_agent_input(std::span<const std::byte> message);

inline constexpr std::size_t AGENT_INPUT_STATUS_BYTE_COUNT = 4 + 64 + 3 * sizeof(std::uint64_t) + AGENT_INPUT_RELEASE_BYTES;

enum AgentInputCapability : std::uint64_t {
    AgentInputConfigured = 1,
    AgentInputMouseHook = 2,
    AgentInputDisconnectHook = 4,
    AgentInputTargetHook = 8,
    AgentInputAccess = 16,
    AgentInputContext = 32,
    AgentInputTargetFrame = 64
};

struct AgentInputStatus {
    AgentKeyFingerprint fingerprint{};
    Sha256Digest token{};
    std::uint64_t sequence = 0;
    std::uint64_t flags = 0;
    std::uint64_t failure = 0;
    std::string release;
};

std::optional<AgentInputStatus> decode_agent_input_status(std::span<const std::byte> message);

inline constexpr auto AGENT_INPUT_LEASE = std::chrono::milliseconds(150);

struct AgentInputControl {
    std::uint64_t revision = 0;
    std::uint64_t request = 0;
    std::uint64_t world_sequence = 0;
    std::uint64_t entity_lifetime = 0;
};

}
