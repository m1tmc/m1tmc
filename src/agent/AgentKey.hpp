#pragma once

#include "crypto/MinecraftSharedSecret.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace m1tmc {

using AgentKeyFingerprint = std::array<std::byte, 32>;

struct AgentKey {
    std::uint64_t process_identifier;
    AgentKeyFingerprint fingerprint;
    MinecraftSharedSecret shared_secret;
};

std::optional<AgentKeyFingerprint> fingerprint_agent_secret(std::span<const std::byte> encrypted_secret);

}
