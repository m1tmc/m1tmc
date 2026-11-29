// SPDX-License-Identifier: MPL-2.0

#include "TestSupport.hpp"
#include "agent/AgentKey.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <limits>
#include <span>
#include <vector>

namespace {

using m1tmc::AGENT_REGISTRATION_BYTE_COUNT;
using m1tmc::AgentKeyFingerprint;
using m1tmc::decode_agent_key;
using m1tmc::MinecraftSharedSecret;
using m1tmc::test::require;
using std::array;
using std::byte;
using std::size_t;
using std::span;
using std::vector;

constexpr array<byte, 60> REGISTRATION{
    byte{'M'},
    byte{'1'},
    byte{'K'},
    byte{'2'},
    byte{1},
    byte{2},
    byte{3},
    byte{4},
    byte{5},
    byte{6},
    byte{7},
    byte{8},
    byte{0xba},
    byte{0x78},
    byte{0x16},
    byte{0xbf},
    byte{0x8f},
    byte{0x01},
    byte{0xcf},
    byte{0xea},
    byte{0x41},
    byte{0x41},
    byte{0x40},
    byte{0xde},
    byte{0x5d},
    byte{0xae},
    byte{0x22},
    byte{0x23},
    byte{0xb0},
    byte{0x03},
    byte{0x61},
    byte{0xa3},
    byte{0x96},
    byte{0x17},
    byte{0x7a},
    byte{0x9c},
    byte{0xb4},
    byte{0x10},
    byte{0xff},
    byte{0x61},
    byte{0xf2},
    byte{0x00},
    byte{0x15},
    byte{0xad},
    byte{0},
    byte{1},
    byte{2},
    byte{3},
    byte{4},
    byte{5},
    byte{6},
    byte{7},
    byte{8},
    byte{9},
    byte{10},
    byte{11},
    byte{12},
    byte{13},
    byte{14},
    byte{15}
};

void test_registration_vector() {
    require(AGENT_REGISTRATION_BYTE_COUNT == REGISTRATION.size(), "M1K2 must retain its 60-byte Java wire format.");

    const AgentKeyFingerprint fingerprint{
        byte{0xba},
        byte{0x78},
        byte{0x16},
        byte{0xbf},
        byte{0x8f},
        byte{0x01},
        byte{0xcf},
        byte{0xea},
        byte{0x41},
        byte{0x41},
        byte{0x40},
        byte{0xde},
        byte{0x5d},
        byte{0xae},
        byte{0x22},
        byte{0x23},
        byte{0xb0},
        byte{0x03},
        byte{0x61},
        byte{0xa3},
        byte{0x96},
        byte{0x17},
        byte{0x7a},
        byte{0x9c},
        byte{0xb4},
        byte{0x10},
        byte{0xff},
        byte{0x61},
        byte{0xf2},
        byte{0x00},
        byte{0x15},
        byte{0xad}
    };
    const MinecraftSharedSecret secret{
        byte{0},
        byte{1},
        byte{2},
        byte{3},
        byte{4},
        byte{5},
        byte{6},
        byte{7},
        byte{8},
        byte{9},
        byte{10},
        byte{11},
        byte{12},
        byte{13},
        byte{14},
        byte{15}
    };
    auto key = decode_agent_key(REGISTRATION);

    require(key && key->process_identifier == 0x0102030405060708, "Registration must preserve the big-endian JVM PID.");
    require(key->fingerprint == fingerprint && key->shared_secret == secret, "Registration must preserve the ciphertext fingerprint and AES key byte for byte.");

    key->clear_secret();

    require(key->shared_secret == MinecraftSharedSecret{}, "Clearing a key must zero every secret byte.");
    require(key->process_identifier == 0x0102030405060708 && key->fingerprint == fingerprint, "Clearing a secret must preserve registration metadata.");

    key->clear_secret();

    require(key->shared_secret == MinecraftSharedSecret{}, "Repeated secret cleanup must be harmless.");
}

void test_invalid_registration_lengths_and_magic() {
    for (size_t size = 0; size < REGISTRATION.size(); ++size) {
        require(!decode_agent_key(span(REGISTRATION).first(size)), "Incomplete registrations must not produce keys.");
    }

    vector<byte> oversized(REGISTRATION.begin(), REGISTRATION.end());
    oversized.push_back(byte{0});

    require(!decode_agent_key(oversized), "A standalone registration must have exactly the specified wire size.");

    for (size_t index = 0; index < 4; ++index) {
        auto invalid = REGISTRATION;
        invalid[index] = byte{0};

        require(!decode_agent_key(invalid), "Every magic byte must match M1K2.");
    }
}

void test_pid_boundaries() {
    auto message = REGISTRATION;
    std::fill(message.begin() + 4, message.begin() + 12, byte{0});

    require(!decode_agent_key(message), "Zero is not a JVM PID.");

    message[11] = byte{1};
    const auto minimum = decode_agent_key(message);

    require(minimum && minimum->process_identifier == 1, "The minimum positive PID must be accepted.");

    std::fill(message.begin() + 4, message.begin() + 12, byte{0xff});
    message[4] = byte{0x7f};
    const auto maximum = decode_agent_key(message);

    require(maximum && maximum->process_identifier == 0x7fffffffffffffff, "The maximum signed Java long PID must be accepted.");

    message[4] = byte{0x80};

    require(!decode_agent_key(message), "A negative Java long PID must be rejected.");

    message[4] = byte{0xff};

    require(!decode_agent_key(message), "Unsigned overflow must not become a valid JVM PID.");
}

void test_client_confirmed_targets() {
    std::array<byte, m1tmc::AGENT_TARGET_INPUT_BYTE_COUNT> message{byte{'M'}, byte{'1'}, byte{'I'}, byte{'3'}};
    const std::string release = "1.7.10";
    std::copy(release.begin(), release.end(), reinterpret_cast<char*>(message.data() + 140));
    auto ray = std::span<const byte>(message).first(m1tmc::AGENT_INPUT_BYTE_COUNT);

    require(!m1tmc::decode_agent_input(ray), "M1I3 must never accept a ray-only payload length.");

    message[3] = byte{'2'};
    const auto original = m1tmc::decode_agent_input(ray);

    require(
        original &&
        !original->target &&
        original->release == release,
        "Existing M1I2 ray-only input must retain its original format without a target trailer."
    );
    require(!m1tmc::decode_agent_input(message), "M1I2 must reject an unexpected target trailer.");

    message[3] = byte{'4'};

    require(!m1tmc::decode_agent_input(ray) && !m1tmc::decode_agent_input(message), "Unknown input versions must fail closed for either payload length.");

    message[3] = byte{'3'};
    const auto fixed = [&](size_t offset, std::uint64_t value, size_t bytes) {
        for (size_t index = 0; index < bytes; ++index) {
            message[offset + index] = static_cast<byte>(value >> ((bytes - index - 1) * 8));
        }
    };
    fixed(196, 37, 8);
    fixed(204, static_cast<std::uint32_t>(-1), 4);
    fixed(208, 42, 4);
    fixed(212, 1, 4);
    fixed(216, static_cast<std::uint32_t>(-302), 4);
    fixed(220, 70, 4);
    fixed(224, 80, 4);
    fixed(228, std::bit_cast<std::uint64_t>(-301.75), 8);
    const auto block = m1tmc::decode_agent_input(message);

    require(
        block &&
        block->target &&
        block->target->world_sequence == 37 &&
        block->target->dimension == -1 &&
        block->target->player_id == 42 &&
        block->target->block == std::array<std::int32_t,
        3>{-302, 70, 80} && block->target->point[0] == -301.75, "The authenticated input extension must preserve historical coordinates and exact world ownership."
    );

    fixed(212, 2, 4);
    fixed(216, 43, 4);
    fixed(220, 0, 4);
    fixed(224, 0, 4);
    fixed(252, 91, 8);
    const auto entity = m1tmc::decode_agent_input(message);

    require(
        entity &&
        entity->target->entity_id == 43 &&
        entity->target->entity_lifetime == 91,
        "Client entity IDs must retain their separately acknowledged native lifetime."
    );

    fixed(220, 1, 4);

    require(!m1tmc::decode_agent_input(message), "Entity targets must reject nonzero reserved block coordinates.");

    fixed(220, 0, 4);
    fixed(204, 2, 4);

    require(!m1tmc::decode_agent_input(message), "Legacy targets must reject dimensions outside the verified vanilla range.");

    fixed(204, 0, 4);
    fixed(212, 1, 4);

    require(!m1tmc::decode_agent_input(message), "Block targets must reject an entity lifetime trailer.");

    fixed(212, 2, 4);
    auto truncated = std::span<const byte>(message).first(message.size() - 1);

    require(!m1tmc::decode_agent_input(truncated), "Truncated extended input must fail without publishing a partial target.");

    fixed(228, std::bit_cast<std::uint64_t>(std::numeric_limits<double>::quiet_NaN()), 8);

    require(!m1tmc::decode_agent_input(message), "Non-finite client hit vectors must be rejected.");

    fixed(228, 0, 8);
    fixed(212, 3, 4);

    require(!m1tmc::decode_agent_input(message), "Unknown target variants must remain unsupported.");
}

void test_input_status() {
    std::array<byte, m1tmc::AGENT_INPUT_STATUS_BYTE_COUNT> message{byte{'M'}, byte{'1'}, byte{'S'}, byte{'1'}};
    message[75] = byte{1};
    message[83] = byte{127};
    const std::string release = "1.8.9";
    std::copy(release.begin(), release.end(), reinterpret_cast<char*>(message.data() + 92));
    const auto decoded = m1tmc::decode_agent_input_status(message);

    require(
        decoded &&
        decoded->sequence == 1 &&
        decoded->flags == 127 &&
        decoded->failure == 0 &&
        decoded->release == release,
        "Diagnostic capability reports must have a separate bounded format without changing M1I2/M1I3."
    );
    require(!m1tmc::decode_agent_input(message), "Diagnostics must never decode as selectable input.");

    for (size_t size = 0; size < message.size(); ++size) {
        require(!m1tmc::decode_agent_input_status(std::span(message).first(size)), "Partial diagnostic reports must fail closed.");
    }

    message[83] = byte{128};

    require(!m1tmc::decode_agent_input_status(message), "Unknown capability bits must not imply readiness.");

    message[83] = byte{127};
    message[91] = byte{4};

    require(!m1tmc::decode_agent_input_status(message), "Unknown diagnostic failures must be rejected.");

    message[91] = byte{0};
    message[75] = byte{0};

    require(!m1tmc::decode_agent_input_status(message), "Diagnostic reports need a positive monotonic sequence.");
}

}

int main() {
    test_input_status();
    test_registration_vector();
    test_invalid_registration_lengths_and_magic();
    test_pid_boundaries();
    test_client_confirmed_targets();
}
