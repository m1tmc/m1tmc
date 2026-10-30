// SPDX-License-Identifier: MPL-2.0

#include "agent/AgentKey.hpp"

#include <openssl/crypto.h>

#include <limits>

namespace m1tmc {

using std::byte;
using std::int64_t;
using std::nullopt;
using std::numeric_limits;
using std::optional;
using std::size_t;
using std::span;
using std::to_integer;
using std::uint64_t;

namespace {

constexpr std::array<byte, 4> AGENT_MESSAGE_MAGIC{byte{'M'}, byte{'1'}, byte{'K'}, byte{'2'}};
constexpr size_t PROCESS_IDENTIFIER_OFFSET = AGENT_MESSAGE_MAGIC.size();
constexpr size_t FINGERPRINT_OFFSET = PROCESS_IDENTIFIER_OFFSET + sizeof(uint64_t);
constexpr size_t SHARED_SECRET_OFFSET = FINGERPRINT_OFFSET + AgentKeyFingerprint{}.size();

}

void AgentKey::clear_secret() {
    OPENSSL_cleanse(shared_secret.data(), shared_secret.size());
}

optional<AgentKey> decode_agent_key(span<const byte> message) {
    if (message.size() != AGENT_REGISTRATION_BYTE_COUNT) {
        return nullopt;
    }
    for (size_t index = 0; index < AGENT_MESSAGE_MAGIC.size(); ++index) {
        if (message[index] != AGENT_MESSAGE_MAGIC[index]) {
            return nullopt;
        }
    }
    uint64_t process_identifier = 0;
    for (size_t index = PROCESS_IDENTIFIER_OFFSET; index < FINGERPRINT_OFFSET; ++index) {
        process_identifier = (process_identifier << 8) | to_integer<uint64_t>(message[index]);
    }
    if (process_identifier == 0 || process_identifier > static_cast<uint64_t>(numeric_limits<int64_t>::max())) {
        return nullopt;
    }
    optional<AgentKey> key(AgentKey{process_identifier, {}, {}});
    for (size_t index = 0; index < key->fingerprint.size(); ++index) {
        key->fingerprint[index] = message[FINGERPRINT_OFFSET + index];
    }
    for (size_t index = 0; index < key->shared_secret.size(); ++index) {
        key->shared_secret[index] = message[SHARED_SECRET_OFFSET + index];
    }
    return key;
}

optional<AgentKeyFingerprint> fingerprint_agent_secret(span<const byte> encrypted_secret) {
    if (encrypted_secret.empty()) {
        return nullopt;
    }
    const auto fingerprint = sha256_digest(encrypted_secret);
    if (!fingerprint) {
        return nullopt;
    }
    return *fingerprint;
}

}
