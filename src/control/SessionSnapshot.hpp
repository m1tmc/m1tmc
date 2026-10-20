#pragma once

#include "protocol/PacketContext.hpp"

#include <cstdint>
#include <optional>
#include <string>

namespace m1tmc {

struct SessionSnapshot {
    std::uint64_t number;
    ProtocolState state;
    std::optional<std::int32_t> protocol;
    bool encrypted;
    bool ready;
    std::optional<std::int32_t> compression_threshold = {};
    std::uint64_t client_bytes = 0;
    std::uint64_t server_bytes = 0;
    bool inspecting = true;
    std::uint64_t protocol_generation = 0;
    std::string identity = {};
    bool can_run_packet_handler() const {
        return protocol && inspecting && !identity.empty()
            && (state == ProtocolState::Configuration || (state == ProtocolState::Play && ready && encrypted));
    }
};

}
