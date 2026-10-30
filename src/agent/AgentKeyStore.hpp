// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "agent/AgentKey.hpp"

#include <chrono>
#include <cstddef>
#include <functional>
#include <map>
#include <mutex>
#include <optional>

namespace m1tmc {

class AgentKeyStore {
public:
    using Clock = std::chrono::steady_clock;
    using Now = std::function<Clock::time_point()>;

    explicit AgentKeyStore(std::chrono::milliseconds lifetime = std::chrono::seconds(10), std::size_t capacity = 64, Now now = Clock::now);
    ~AgentKeyStore();
    bool store(AgentKey key);
    std::optional<AgentKey> take(const AgentKeyFingerprint& fingerprint);
    std::optional<Clock::time_point> purge_expired();
    void clear();

private:
    struct Entry {
        AgentKey key;
        Clock::time_point expires_at;
    };

    void expire(Clock::time_point time);

    std::mutex store_mutex;
    std::map<AgentKeyFingerprint, Entry> entries;
    std::chrono::milliseconds lifetime;
    std::size_t capacity;
    Now now;
};

}
