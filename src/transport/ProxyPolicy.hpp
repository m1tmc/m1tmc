#pragma once

#include "protocol/ProtocolVersion.hpp"
#include "transport/ProxyMode.hpp"

#include <cstdint>

namespace m1tmc {

constexpr bool requires_minecraft_authentication(ProxyMode proxy_mode) {
    return proxy_mode == ProxyMode::OnlineIntercept;
}

constexpr bool supports_protocol_for_mode(ProxyMode proxy_mode, std::int32_t protocol_version) {
    if (proxy_mode == ProxyMode::Relay) {
        return true;
    }

    return is_supported_interception_protocol(protocol_version);
}

constexpr bool is_inspection_failure_fatal(ProxyMode proxy_mode) {
    return proxy_mode != ProxyMode::Relay;
}

}
