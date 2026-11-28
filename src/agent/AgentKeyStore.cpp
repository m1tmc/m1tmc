// SPDX-License-Identifier: MPL-2.0

#include "agent/AgentKeyStore.hpp"

#include <openssl/crypto.h>

#include <limits>
#include <stdexcept>
#include <utility>

namespace m1tmc {

using std::int64_t;
using std::invalid_argument;
using std::lock_guard;
using std::move;
using std::nullopt;
using std::numeric_limits;
using std::optional;
using std::size_t;
using std::uint64_t;
using std::chrono::milliseconds;

AgentKeyStore::AgentKeyStore(milliseconds lifetime, size_t capacity, Now now) : lifetime(lifetime), capacity(capacity), now(move(now)) {
    if (lifetime <= milliseconds::zero() || capacity == 0 || !this->now) {
        throw invalid_argument("Agent key store requires a positive lifetime, capacity and a clock");
    }
}

AgentKeyStore::~AgentKeyStore() {
    clear();
}

bool AgentKeyStore::store(AgentKey key) {
    lock_guard lock(store_mutex);
    const auto time = now();
    expire(time);

    if (key.process_identifier == 0 || key.process_identifier > static_cast<uint64_t>(numeric_limits<int64_t>::max())) {
        key.clear_secret();
        return false;
    }

    const auto existing = entries.find(key.fingerprint);

    if (existing != entries.end()) {
        const auto& registered = existing->second.key;
        const bool identical = registered.process_identifier == key.process_identifier && registered.shared_secret == key.shared_secret;

        key.clear_secret();

        return identical;
    }

    if (entries.size() >= capacity) {
        key.clear_secret();
        return false;
    }

    const auto entry = entries.try_emplace(key.fingerprint).first;
    entry->second.key = key;
    entry->second.expires_at = time + lifetime;
    key.clear_secret();

    return true;
}

optional<AgentKey> AgentKeyStore::take(const AgentKeyFingerprint& fingerprint, const std::string& session) {
    lock_guard lock(store_mutex);
    expire(now());

    const auto entry = entries.find(fingerprint);

    if (entry == entries.end()) {
        return nullopt;
    }

    optional<AgentKey> key(entry->second.key);

    if (!session.empty() && selection_owners.size() < capacity) {
        if (const auto token = sha256_digest(key->shared_secret)) {
            selection_owners.insert_or_assign(fingerprint, SelectionOwner{*token, session});
        }
    }

    entry->second.key.clear_secret();
    entries.erase(entry);

    return key;
}

optional<std::string> AgentKeyStore::selection_session(const AgentKeyFingerprint& fingerprint, const Sha256Digest& token) {
    lock_guard lock(store_mutex);
    const auto found = selection_owners.find(fingerprint);

    if (found == selection_owners.end() || CRYPTO_memcmp(found->second.token.data(), token.data(), token.size()) != 0) {
        return nullopt;
    }

    return found->second.session;
}

void AgentKeyStore::forget_session(const std::string& session) {
    lock_guard lock(store_mutex);

    for (auto owner = selection_owners.begin(); owner != selection_owners.end();) {
        if (owner->second.session == session) {
            OPENSSL_cleanse(owner->second.token.data(), owner->second.token.size());
            owner = selection_owners.erase(owner);
        } else {
            ++owner;
        }
    }
}

optional<AgentKeyStore::Clock::time_point> AgentKeyStore::purge_expired() {
    lock_guard lock(store_mutex);
    expire(now());

    optional<Clock::time_point> next_expiry;

    for (const auto& [fingerprint, entry] : entries) {
        if (!next_expiry || entry.expires_at < *next_expiry) {
            next_expiry = entry.expires_at;
        }
    }

    return next_expiry;
}

void AgentKeyStore::clear() {
    lock_guard lock(store_mutex);

    for (auto& [fingerprint, entry] : entries) {
        entry.key.clear_secret();
    }
    entries.clear();

    for (auto& [fingerprint, owner] : selection_owners) {
        OPENSSL_cleanse(owner.token.data(), owner.token.size());
    }
    selection_owners.clear();
}

void AgentKeyStore::expire(Clock::time_point time) {
    for (auto entry = entries.begin(); entry != entries.end();) {
        if (entry->second.expires_at <= time) {
            entry->second.key.clear_secret();
            entry = entries.erase(entry);
        } else {
            ++entry;
        }
    }
}

}
