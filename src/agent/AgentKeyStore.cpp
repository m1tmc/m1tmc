#include "agent/AgentKeyStore.hpp"

#include <limits>
#include <stdexcept>
#include <utility>

namespace m1tmc {

using std::chrono::milliseconds;
using std::int64_t;
using std::invalid_argument;
using std::lock_guard;
using std::move;
using std::nullopt;
using std::numeric_limits;
using std::optional;
using std::size_t;
using std::uint64_t;

AgentKeyStore::AgentKeyStore(milliseconds lifetime, size_t capacity, Now now) : lifetime(lifetime), capacity(capacity), now(move(now)) {
    if (lifetime <= milliseconds::zero() || capacity == 0 || !this->now) {
        throw invalid_argument("Agent key store requires a positive lifetime, capacity and a clock");
    }
}

void AgentKeyStore::expire(Clock::time_point time) {
    for (auto entry = entries.begin(); entry != entries.end();) {
        if (entry->second.expires_at <= time) {
            entry = entries.erase(entry);
        } else {
            ++entry;
        }
    }
}

bool AgentKeyStore::store(AgentKey key) {
    lock_guard lock(store_mutex);
    const auto time = now();
    expire(time);
    if (key.process_identifier == 0 || key.process_identifier > static_cast<uint64_t>(numeric_limits<int64_t>::max())) {
        return false;
    }
    if (entries.size() >= capacity || entries.contains(key.fingerprint)) {
        return false;
    }
    const auto fingerprint = key.fingerprint;
    entries.emplace(fingerprint, Entry{move(key), time + lifetime});
    return true;
}

optional<AgentKey> AgentKeyStore::take(const AgentKeyFingerprint& fingerprint) {
    lock_guard lock(store_mutex);
    expire(now());
    const auto entry = entries.find(fingerprint);
    if (entry == entries.end()) {
        return nullopt;
    }
    AgentKey key = move(entry->second.key);
    entries.erase(entry);
    return key;
}

}
