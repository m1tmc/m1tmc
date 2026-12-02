// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "protocol/PacketContext.hpp"
#include "ui/localization/Localization.hpp"

#include <cstddef>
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
    std::string client_address = {};
    std::uint64_t observation_sequence = 0;
    std::uint64_t world_sequence = 0;
    std::uint64_t c2s_delay_ms = 0;
    std::uint64_t s2c_delay_ms = 0;
    std::size_t delayed_write_bytes = 0;
    std::size_t delayed_writes = 0;
    bool wire_encrypted = false;

    std::string phase_label() const {
        const char* phase = "Unknown";

        switch (state) {
            case ProtocolState::Handshake:
                phase = "Handshake";
                break;
            case ProtocolState::Status:
                phase = "Status";
                break;
            case ProtocolState::Login:
                phase = "Login";
                break;
            case ProtocolState::Configuration:
                phase = "Configuration";
                break;
            case ProtocolState::Play:
                phase = "Play";
                break;
        }

        if (protocol) {
            return community_messages().text("tui.session.phase_protocol", {{"phase", phase}, {"protocol", std::to_string(*protocol)}});
        }

        return community_messages().text("tui.session.negotiating", {{"phase", phase}});
    }

    std::string connection_label() const {
        if (client_address.empty()) {
            return community_messages().text("tui.session.connection", {{"phase", phase_label()}});
        }

        return community_messages().text("tui.session.client", {{"address", client_address}, {"phase", phase_label()}});
    }

    bool can_observe_entities() const {
        return protocol && state == ProtocolState::Play && inspecting && !identity.empty();
    }

    bool can_process_spatial_event(std::uint64_t observed_generation) const {
        return can_observe_entities() && protocol_generation == observed_generation;
    }

    bool can_run_packet_handler() const {
        if (!protocol || !inspecting || identity.empty()) {
            return false;
        }

        return state == ProtocolState::Handshake ||
            state == ProtocolState::Status ||
            state == ProtocolState::Login ||
            state == ProtocolState::Configuration ||
            (state == ProtocolState::Play && ready && encrypted);
    }

    bool can_process_packet_handler(ProtocolState observed_state, std::uint64_t observed_generation) const {
        if (!protocol || !inspecting || identity.empty()) {
            return false;
        }

        if (state == observed_state && protocol_generation == observed_generation) {
            return can_run_packet_handler();
        }

        const bool handshake_successor = observed_state == ProtocolState::Handshake && (state == ProtocolState::Status || state == ProtocolState::Login);
        const bool login_successor = observed_state == ProtocolState::Login && (state == ProtocolState::Configuration || state == ProtocolState::Play);

        return (handshake_successor || login_successor) &&
            protocol_generation > 0 &&
            observed_generation == protocol_generation - 1;
    }
};

}
