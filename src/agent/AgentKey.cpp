#include "agent/AgentKey.hpp"

#include <openssl/evp.h>

namespace m1tmc {

using std::byte;
using std::nullopt;
using std::optional;
using std::span;

optional<AgentKeyFingerprint> fingerprint_agent_secret(span<const byte> encrypted_secret) {
    if (encrypted_secret.empty()) {
        return nullopt;
    }
    AgentKeyFingerprint fingerprint{};
    unsigned int size = 0;
    if (EVP_Digest(encrypted_secret.data(), encrypted_secret.size(), reinterpret_cast<unsigned char*>(fingerprint.data()), &size, EVP_sha256(), nullptr) != 1 || size != fingerprint.size()) {
        return nullopt;
    }
    return fingerprint;
}

}
