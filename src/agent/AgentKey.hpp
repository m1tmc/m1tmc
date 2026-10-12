#pragma once

#include "crypto/MinecraftSharedSecret.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace m1tmc {

inline constexpr std::size_t AGENT_KEY_FINGERPRINT_BYTE_COUNT = 32;

using AgentKeyFingerprint = std::array<std::byte, AGENT_KEY_FINGERPRINT_BYTE_COUNT>;

struct AgentKey {
    std::uint64_t process_identifier;
    AgentKeyFingerprint fingerprint;
    MinecraftSharedSecret shared_secret;
};

std::optional<AgentKeyFingerprint> fingerprint_agent_secret(std::span<const std::byte> encrypted_secret);

}
