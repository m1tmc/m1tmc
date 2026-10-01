#include "agent/AgentKeyStore.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using m1tmc::AgentKey;
using m1tmc::AgentKeyStore;
using m1tmc::fingerprint_agent_secret;
using std::byte;
using std::chrono::milliseconds;
using std::runtime_error;
using std::size_t;
using std::string;
using std::uint64_t;
using std::vector;

void require(bool condition, const string& message) {
    if (!condition) {
        throw runtime_error(message);
    }
}

AgentKey make_key(uint64_t pid, byte ciphertext_byte, byte secret_byte) {
    const auto fingerprint = fingerprint_agent_secret(vector<byte>(128, ciphertext_byte));
    require(fingerprint.has_value(), "Test ciphertext must produce a fingerprint.");
    AgentKey key{pid, *fingerprint, {}};
    key.shared_secret.fill(secret_byte);
    return key;
}

void test_fingerprint_known_vector() {
    const auto fingerprint = fingerprint_agent_secret(vector<byte>{byte{'a'}, byte{'b'}, byte{'c'}});
    require(fingerprint.has_value(), "SHA-256 must succeed.");
    const string expected = "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad";
    const char digits[] = "0123456789abcdef";
    string actual;
    for (const auto value : *fingerprint) {
        const auto number = std::to_integer<unsigned int>(value);
        actual += digits[number >> 4];
        actual += digits[number & 15];
    }
    require(actual == expected, "Fingerprint must match the cross-language SHA-256 test vector.");
    require(!fingerprint_agent_secret({}), "An empty encrypted secret must be rejected.");
}

void test_out_of_order_connections_and_single_use() {
    AgentKeyStore store;
    const auto first = make_key(100, byte{1}, byte{11});
    const auto second = make_key(200, byte{2}, byte{22});
    const auto reconnect = make_key(100, byte{3}, byte{33});
    require(store.store(second) && store.store(reconnect) && store.store(first), "Keys must coexist regardless of registration order or PID reuse.");
    const auto missing = make_key(300, byte{4}, byte{44});
    require(!store.take(missing.fingerprint), "An unmatched login must not consume another key.");
    const auto found_first = store.take(first.fingerprint);
    const auto found_second = store.take(second.fingerprint);
    const auto found_reconnect = store.take(reconnect.fingerprint);
    require(found_first && found_first->process_identifier == 100 && found_first->shared_secret == first.shared_secret, "First connection must obtain only its own secret.");
    require(found_second && found_second->process_identifier == 200 && found_second->shared_secret == second.shared_secret, "Second connection must obtain only its own secret.");
    require(found_reconnect && found_reconnect->shared_secret == reconnect.shared_secret, "Same-PID reconnects must remain distinct.");
    require(!store.take(first.fingerprint) && !store.take(second.fingerprint) && !store.take(reconnect.fingerprint), "Each registration must be consumable once.");
}

void test_duplicates_capacity_and_expiry() {
    AgentKeyStore::Clock::time_point now{};
    AgentKeyStore store(milliseconds(100), 2, [&] { return now; });
    const auto first = make_key(1, byte{1}, byte{11});
    const auto second = make_key(2, byte{2}, byte{22});
    const auto third = make_key(3, byte{3}, byte{33});
    require(store.store(first), "Initial registration must succeed.");
    auto duplicate = first;
    duplicate.shared_secret.fill(byte{99});
    now += milliseconds(50);
    require(!store.store(duplicate), "Duplicate fingerprints must not overwrite a registered secret or extend its lifetime.");
    require(store.store(second) && !store.store(third), "A full store must reject excess registrations without evicting active keys.");
    now += milliseconds(50);
    require(!store.take(first.fingerprint), "Secrets must expire at their deadline.");
    require(store.store(third), "Expiry must reclaim capacity.");
    const auto found_second = store.take(second.fingerprint);
    require(found_second && found_second->shared_secret == second.shared_secret, "Unexpired keys must survive pruning and capacity pressure.");
    now += milliseconds(100);
    require(!store.take(third.fingerprint), "Unused secrets must never be consumed after expiry.");
    AgentKeyStore other;
    require(other.store(first) && !other.store(duplicate), "Duplicates must be rejected even when capacity remains.");
    const auto original = other.take(first.fingerprint);
    require(original && original->shared_secret == first.shared_secret, "Rejected duplicate must not alter the stored secret.");
    auto invalid = first;
    invalid.process_identifier = 0;
    require(!other.store(invalid), "Invalid PIDs must not enter the key store.");
}

}

int main() {
    test_fingerprint_known_vector();
    test_out_of_order_connections_and_single_use();
    test_duplicates_capacity_and_expiry();
}
