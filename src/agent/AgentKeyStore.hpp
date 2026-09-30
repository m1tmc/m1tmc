#pragma once

#include "crypto/MinecraftSharedSecret.hpp"

#include <mutex>
#include <optional>
#include <utility>

namespace m1tmc {

class AgentKeyStore {
public:
    void store(MinecraftSharedSecret shared_secret) {
        std::lock_guard lock(store_mutex);
        this->shared_secret = std::move(shared_secret);
    }

    std::optional<MinecraftSharedSecret> take() {
        std::lock_guard lock(store_mutex);

        if (!shared_secret) {
            return std::nullopt;
        }

        MinecraftSharedSecret result = std::move(*shared_secret);
        shared_secret.reset();
        return result;
    }

private:
    std::mutex store_mutex;
    std::optional<MinecraftSharedSecret> shared_secret;
};

}
