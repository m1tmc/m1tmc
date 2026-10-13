#include "agent/AgentKey.hpp"


namespace m1tmc {

using std::byte;
using std::nullopt;
using std::optional;
using std::span;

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
