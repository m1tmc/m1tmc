#include "TestSupport.hpp"
#include "agent/AgentKey.hpp"

#include <algorithm>
#include <array>
#include <span>
#include <vector>

namespace {

using m1tmc::AGENT_REGISTRATION_BYTE_COUNT;
using m1tmc::AgentKeyFingerprint;
using m1tmc::MinecraftSharedSecret;
using m1tmc::decode_agent_key;
using m1tmc::test::require;
using std::array;
using std::byte;
using std::size_t;
using std::span;
using std::vector;

constexpr array<byte, 60> REGISTRATION{
    byte{'M'}, byte{'1'}, byte{'K'}, byte{'2'},
    byte{1}, byte{2}, byte{3}, byte{4}, byte{5}, byte{6}, byte{7}, byte{8},
    byte{0xba}, byte{0x78}, byte{0x16}, byte{0xbf}, byte{0x8f}, byte{0x01}, byte{0xcf}, byte{0xea},
    byte{0x41}, byte{0x41}, byte{0x40}, byte{0xde}, byte{0x5d}, byte{0xae}, byte{0x22}, byte{0x23},
    byte{0xb0}, byte{0x03}, byte{0x61}, byte{0xa3}, byte{0x96}, byte{0x17}, byte{0x7a}, byte{0x9c},
    byte{0xb4}, byte{0x10}, byte{0xff}, byte{0x61}, byte{0xf2}, byte{0x00}, byte{0x15}, byte{0xad},
    byte{0}, byte{1}, byte{2}, byte{3}, byte{4}, byte{5}, byte{6}, byte{7},
    byte{8}, byte{9}, byte{10}, byte{11}, byte{12}, byte{13}, byte{14}, byte{15}
};

void test_registration_vector() {
    require(AGENT_REGISTRATION_BYTE_COUNT == REGISTRATION.size(), "M1K2 must retain its 60-byte Java wire format.");

    const AgentKeyFingerprint fingerprint{
        byte{0xba}, byte{0x78}, byte{0x16}, byte{0xbf}, byte{0x8f}, byte{0x01}, byte{0xcf}, byte{0xea},
        byte{0x41}, byte{0x41}, byte{0x40}, byte{0xde}, byte{0x5d}, byte{0xae}, byte{0x22}, byte{0x23},
        byte{0xb0}, byte{0x03}, byte{0x61}, byte{0xa3}, byte{0x96}, byte{0x17}, byte{0x7a}, byte{0x9c},
        byte{0xb4}, byte{0x10}, byte{0xff}, byte{0x61}, byte{0xf2}, byte{0x00}, byte{0x15}, byte{0xad}
    };
    const MinecraftSharedSecret
        secret{
        byte{0}, byte{1}, byte{2}, byte{3}, byte{4}, byte{5}, byte{6}, byte{7},
        byte{8}, byte{9}, byte{10}, byte{11}, byte{12}, byte{13}, byte{14}, byte{15}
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

}

int main() {
    test_registration_vector();
    test_invalid_registration_lengths_and_magic();
    test_pid_boundaries();
}
