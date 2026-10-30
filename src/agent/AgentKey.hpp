// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "crypto/Crypto.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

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

}
