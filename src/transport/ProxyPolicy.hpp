// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "protocol/ProtocolVersion.hpp"
#include "transport/ProxyMode.hpp"

#include <chrono>
#include <cstdint>

namespace m1tmc {

struct ProxyTimeouts {
    std::chrono::milliseconds connect = std::chrono::seconds(10);
    std::chrono::milliseconds handshake = std::chrono::seconds(10);
    std::chrono::milliseconds status = std::chrono::seconds(30);
    std::chrono::milliseconds login = std::chrono::minutes(2);
    std::chrono::milliseconds configuration = std::chrono::minutes(5);
    std::chrono::milliseconds inactivity = std::chrono::minutes(2);
    std::chrono::milliseconds write = std::chrono::seconds(30);

    bool valid() const {
        const auto zero = std::chrono::milliseconds::zero();

        return connect > zero &&
               handshake > zero &&
               status > zero &&
               login > zero &&
               configuration > zero &&
               inactivity > zero &&
               write > zero;
    }
};

inline bool supports_protocol_for_mode(ProxyMode proxy_mode, std::int32_t protocol_version) {
    if (proxy_mode == ProxyMode::Relay) {
        return true;
    }

    return is_supported_interception_protocol(protocol_version);
}

constexpr bool is_inspection_failure_fatal(ProxyMode proxy_mode) {
    return proxy_mode != ProxyMode::Relay;
}

}
