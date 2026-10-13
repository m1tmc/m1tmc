#pragma once

#include "crypto/Crypto.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace m1tmc {

using AgentKeyFingerprint = Sha256Digest;

struct AgentKey {
    std::uint64_t process_identifier;
    AgentKeyFingerprint fingerprint;
    MinecraftSharedSecret shared_secret;
};

std::optional<AgentKeyFingerprint> fingerprint_agent_secret(std::span<const std::byte> encrypted_secret);

}
