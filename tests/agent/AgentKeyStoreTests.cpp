// SPDX-License-Identifier: MPL-2.0

#include "TestSupport.hpp"
#include "agent/AgentKeyStore.hpp"

#include <array>
#include <atomic>
#include <barrier>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

using m1tmc::AgentKey;
using m1tmc::AgentKeyStore;
using m1tmc::fingerprint_agent_secret;
using m1tmc::test::require;
using std::array;
using std::atomic;
using std::barrier;
using std::byte;
using std::string;
using std::thread;
using std::uint64_t;
using std::vector;
using std::chrono::milliseconds;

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

    require(
        store.store(second) &&
        store.store(reconnect) &&
        store.store(first),
        "Keys must coexist regardless of registration order or PID reuse."
    );

    const auto missing = make_key(300, byte{4}, byte{44});

    require(!store.take(missing.fingerprint), "An unmatched login must not consume another key.");

    const auto found_first = store.take(first.fingerprint);
    const auto found_second = store.take(second.fingerprint);
    const auto found_reconnect = store.take(reconnect.fingerprint);

    require(
        found_first &&
        found_first->process_identifier == 100 &&
        found_first->shared_secret == first.shared_secret,
        "First connection must obtain only its own secret."
    );
    require(
        found_second &&
        found_second->process_identifier == 200 &&
        found_second->shared_secret == second.shared_secret,
        "Second connection must obtain only its own secret."
    );
    require(found_reconnect && found_reconnect->shared_secret == reconnect.shared_secret, "Same-PID reconnects must remain distinct.");
    require(
        !store.take(first.fingerprint) &&
        !store.take(second.fingerprint) &&
        !store.take(reconnect.fingerprint),
        "Each registration must be consumable once."
    );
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

void test_identical_retries_and_conflicting_pids() {
    AgentKeyStore::Clock::time_point now{};
    AgentKeyStore store(milliseconds(100), 1, [&] { return now; });
    const auto original = make_key(100, byte{1}, byte{11});

    require(store.store(original), "The original registration must succeed.");

    now += milliseconds(50);

    require(store.store(original), "An identical retry must succeed even when all key slots are occupied.");

    auto other_process = original;
    other_process.process_identifier = 200;

    require(!store.store(other_process), "A fingerprint already owned by another PID must not be replaced.");

    auto other_secret = original;
    other_secret.shared_secret.fill(byte{22});

    require(!store.store(other_secret), "A retry with different secret bytes must be rejected.");
    require(store.purge_expired() == AgentKeyStore::Clock::time_point{} + milliseconds(100), "Retries must preserve the original expiration deadline.");

    now += milliseconds(50);

    require(!store.purge_expired() && !store.take(original.fingerprint), "An identical retry must not keep an abandoned key alive past its original deadline.");
    require(store.store(other_process), "Expiry must permit a new registration for the same fingerprint.");

    const auto taken = store.take(original.fingerprint);

    require(
        taken &&
        taken->process_identifier == 200 &&
        taken->shared_secret == original.shared_secret,
        "The new registration must retain its own PID and secret."
    );
    require(!store.take(original.fingerprint), "Accepted retries must still produce only one consumable key.");
}

void test_idle_purge_and_explicit_clear() {
    AgentKeyStore::Clock::time_point now{};
    AgentKeyStore store(milliseconds(100), 2, [&] { return now; });
    const auto first = make_key(100, byte{1}, byte{11});
    const auto second = make_key(200, byte{2}, byte{22});

    require(!store.purge_expired(), "An empty store must not require an expiry timer.");
    require(store.store(first), "The first timed key must be accepted.");

    now += milliseconds(25);

    require(store.store(second), "Keys with different expiration times must coexist.");
    require(store.purge_expired() == AgentKeyStore::Clock::time_point{} + milliseconds(100), "The next deadline must refer to the earliest retained key.");

    now += milliseconds(75);

    require(store.purge_expired() == AgentKeyStore::Clock::time_point{} + milliseconds(125), "Idle pruning must remove expired keys and return the next live deadline.");
    require(!store.take(first.fingerprint), "Purged keys must no longer be consumable.");

    now += milliseconds(25);

    require(!store.purge_expired(), "Pruning the last expired key must stop expiry scheduling.");
    require(store.store(first) && store.store(second), "Idle pruning must release all occupied slots.");

    store.clear();
    store.clear();

    require(
        !store.purge_expired() &&
        !store.take(first.fingerprint) &&
        !store.take(second.fingerprint),
        "Shutdown cleanup must discard all retained keys and tolerate repeated calls."
    );
    require(store.store(first), "A cleared store must remain usable for a later receiver.");

    const auto key = store.take(first.fingerprint);

    require(
        key &&
        key->shared_secret == first.shared_secret &&
        !store.purge_expired(),
        "Taking the last key must remove its expiry deadline without damaging the returned secret."
    );
}

void test_concurrent_registration_and_consumption() {
    constexpr std::size_t WORKER_COUNT = 4;
    constexpr std::size_t KEYS_PER_WORKER = 8;
    constexpr std::size_t KEY_COUNT = WORKER_COUNT * KEYS_PER_WORKER;
    AgentKeyStore store;
    vector<AgentKey> keys;

    for (std::size_t index = 0; index < KEY_COUNT; ++index) {
        keys.push_back(make_key(100, static_cast<byte>(index + 1), static_cast<byte>(index + 33)));
    }

    array<atomic<unsigned>, KEY_COUNT> consumed{};
    atomic<bool> valid{true};
    barrier registered(static_cast<std::ptrdiff_t>(WORKER_COUNT));
    vector<thread> workers;

    for (std::size_t worker = 0; worker < WORKER_COUNT; ++worker) {
        workers.emplace_back([&, worker] {
            for (std::size_t index = worker * KEYS_PER_WORKER; index < (worker + 1) * KEYS_PER_WORKER; ++index) {
                if (!store.store(keys[index])) {
                    valid.store(false);
                }
            }

            registered.arrive_and_wait();

            for (std::size_t index = 0; index < KEY_COUNT; ++index) {
                const auto key = store.take(keys[index].fingerprint);

                if (key) {
                    ++consumed[index];

                    if (key->process_identifier != keys[index].process_identifier || key->shared_secret != keys[index].shared_secret) {
                        valid.store(false);
                    }
                }
            }
        });
    }

    for (auto& worker : workers) {
        worker.join();
    }

    require(valid.load(), "Concurrent same-PID registrations must preserve the key matched by each ciphertext fingerprint.");

    for (const auto& count : consumed) {
        require(count.load() == 1, "Concurrent login lookups must consume each registered key exactly once.");
    }

    require(!store.purge_expired(), "Concurrent consumption must leave no retained keys or expiry deadline.");
}

void test_selection_ownership() {
    AgentKeyStore store;
    auto first = make_key(42, byte{0x21}, byte{0x31});
    auto second = make_key(42, byte{0x22}, byte{0x32});
    const auto token = m1tmc::sha256_digest(first.shared_secret);

    require(
        token &&
        store.store(first) &&
        store.store(second),
        "Independent logins in one JVM must register independently."
    );
    require(!store.selection_session(first.fingerprint, *token), "An unclaimed login must not own a proxy session.");
    require(store.take(first.fingerprint, "first-session").has_value(), "The matching encrypted login must bind input ownership.");
    require(store.selection_session(first.fingerprint, *token) == "first-session", "Input authentication must resolve the exact claimed login.");
    require(!store.selection_session(second.fingerprint, *token), "A shared JVM PID must not mix separate login identities.");

    auto invalid = *token;
    invalid[0] ^= byte{1};

    require(!store.selection_session(first.fingerprint, invalid), "An incorrect selection token must not authenticate.");

    store.forget_session("unrelated-session");

    require(store.selection_session(first.fingerprint, *token).has_value(), "Closing another session must retain the current owner.");

    store.forget_session("first-session");

    require(!store.selection_session(first.fingerprint, *token), "Disconnect must revoke old input credentials immediately.");

    const auto other_token = m1tmc::sha256_digest(second.shared_secret);

    require(store.take(second.fingerprint, "replacement-session").has_value() && other_token, "Reconnect must bind only its own encrypted login.");
    require(store.selection_session(second.fingerprint, *other_token) == "replacement-session", "Replacement sessions must use their new login fingerprint.");

    store.clear();

    require(!store.selection_session(second.fingerprint, *other_token), "Stopping the agent must clear active input ownership.");
}

}

int main() {
    test_selection_ownership();
    test_fingerprint_known_vector();
    test_out_of_order_connections_and_single_use();
    test_duplicates_capacity_and_expiry();
    test_identical_retries_and_conflicting_pids();
    test_idle_purge_and_explicit_clear();
    test_concurrent_registration_and_consumption();
}
