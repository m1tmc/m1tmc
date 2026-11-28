// SPDX-License-Identifier: MPL-2.0

#include "agent/AgentKey.hpp"

#include <openssl/crypto.h>

#include <algorithm>
#include <bit>
#include <cmath>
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

constexpr size_t INPUT_FINGERPRINT_OFFSET = AGENT_MESSAGE_MAGIC.size();
constexpr size_t INPUT_TOKEN_OFFSET = INPUT_FINGERPRINT_OFFSET + AgentKeyFingerprint{}.size();
constexpr size_t INPUT_FIELDS_OFFSET = INPUT_TOKEN_OFFSET + Sha256Digest{}.size();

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

optional<AgentInput> decode_agent_input(span<const byte> message) {
    const bool extended = message.size() == AGENT_TARGET_INPUT_BYTE_COUNT;

    if ((!extended && message.size() != AGENT_INPUT_BYTE_COUNT) ||
        message[0] != byte{'M'} ||
        message[1] != byte{'1'} ||
        message[2] != byte{'I'} ||
        message[3] != (extended ? byte{'3'} : byte{'2'})) {
        return nullopt;
    }

    AgentInput input;
    std::copy_n(message.begin() + INPUT_FINGERPRINT_OFFSET, input.fingerprint.size(), input.fingerprint.begin());
    std::copy_n(message.begin() + INPUT_TOKEN_OFFSET, input.token.size(), input.token.begin());

    size_t offset = INPUT_FIELDS_OFFSET;
    const auto read_integer = [&]() {
        uint64_t value = 0;

        for (size_t index = 0; index < sizeof(value); ++index) {
            value = (value << 8) | to_integer<uint64_t>(message[offset++]);
        }

        return value;
    };

    input.request = read_integer();
    input.sequence = read_integer();
    input.timestamp_ms = read_integer();

    for (auto* vector : {&input.origin, &input.direction}) {
        for (auto& component : *vector) {
            component = std::bit_cast<double>(read_integer());

            if (!std::isfinite(component)) {
                return nullopt;
            }
        }
    }

    bool terminated = false;

    for (; offset < AGENT_INPUT_BYTE_COUNT - 3 * sizeof(uint64_t); ++offset) {
        const auto value = to_integer<unsigned char>(message[offset]);

        if (value == 0) {
            terminated = true;
        } else if (terminated || value < 32 || value > 126) {
            return nullopt;
        } else {
            input.release += static_cast<char>(value);
        }
    }

    if (input.release.empty() || !terminated) {
        return nullopt;
    }

    input.control_revision = read_integer();
    input.active_request = read_integer();
    input.dropped_observations = read_integer();

    if (extended) {
        const auto read_signed_integer = [&]() {
            std::uint32_t value = 0;

            for (size_t index = 0; index < sizeof(value); ++index) {
                value = (value << 8) | to_integer<std::uint32_t>(message[offset++]);
            }

            return std::bit_cast<std::int32_t>(value);
        };

        ClientTarget target;
        target.world_sequence = read_integer();
        target.dimension = read_signed_integer();
        target.player_id = read_signed_integer();
        const auto kind = read_signed_integer();

        if (kind < 0 ||
            kind > 2 ||
            target.dimension < -1 ||
            target.dimension > 1) {
            return nullopt;
        }

        target.kind = static_cast<ClientTargetKind>(kind);

        for (auto& coordinate : target.block) {
            coordinate = read_signed_integer();
        }

        for (auto& coordinate : target.point) {
            coordinate = std::bit_cast<double>(read_integer());

            if (!std::isfinite(coordinate) || std::abs(coordinate) > 30000000) {
                return nullopt;
            }
        }

        target.entity_lifetime = read_integer();

        if (target.kind == ClientTargetKind::Entity) {
            if (target.block[1] != 0 || target.block[2] != 0) {
                return nullopt;
            }

            target.entity_id = target.block[0];
            target.block = {};
        } else if (target.entity_lifetime != 0) {
            return nullopt;
        }

        input.target = target;
    }

    return input;
}

optional<AgentInputStatus> decode_agent_input_status(span<const byte> message) {
    if (message.size() != AGENT_INPUT_STATUS_BYTE_COUNT ||
        message[0] != byte{'M'} ||
        message[1] != byte{'1'} ||
        message[2] != byte{'S'} ||
        message[3] != byte{'1'}) {
        return nullopt;
    }

    AgentInputStatus status;
    std::copy_n(message.begin() + INPUT_FINGERPRINT_OFFSET, status.fingerprint.size(), status.fingerprint.begin());
    std::copy_n(message.begin() + INPUT_TOKEN_OFFSET, status.token.size(), status.token.begin());

    size_t offset = INPUT_FIELDS_OFFSET;

    for (auto* field : {&status.sequence, &status.flags, &status.failure}) {
        for (size_t index = 0; index < sizeof(*field); ++index) {
            *field = (*field << 8) | to_integer<uint64_t>(message[offset++]);
        }
    }

    if (status.sequence == 0 ||
        status.sequence > numeric_limits<int64_t>::max() ||
        status.flags > 127 ||
        status.failure > 3) {
        return nullopt;
    }

    bool terminated = false;

    for (; offset < message.size(); ++offset) {
        const auto value = to_integer<unsigned char>(message[offset]);

        if (value == 0) {
            terminated = true;
        } else {
            const bool valid_character = (value >= 'a' && value <= 'z') ||
                (value >= 'A' && value <= 'Z') ||
                (value >= '0' && value <= '9') ||
                value == '.' ||
                value == '_' ||
                value == '+' ||
                value == '-';

            if (terminated || !valid_character) {
                return nullopt;
            }

            status.release += static_cast<char>(value);
        }
    }

    if (!terminated) {
        return nullopt;
    }

    return status;
}

}
