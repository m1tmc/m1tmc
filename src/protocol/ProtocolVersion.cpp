// SPDX-License-Identifier: MPL-2.0

#include "protocol/ProtocolVersion.hpp"
#include "protocol/PacketDecoderLayout.hpp"

#include "ProtocolCatalogData.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <map>
#include <mutex>

namespace m1tmc {

using nlohmann::json;
using std::int32_t;
using std::lock_guard;
using std::map;
using std::mutex;
using std::nullopt;
using std::optional;
using std::size_t;
using std::span;
using std::string_view;

namespace {

using protocol_data::DEFINITIONS;

bool valid_direction(PacketDirection direction) {
    return direction == PacketDirection::ClientToServer || direction == PacketDirection::ServerToClient;
}

}

span<const ProtocolDefinition> supported_protocols() {
    return DEFINITIONS;
}

int32_t default_protocol_version() {
    const auto protocols = supported_protocols();
    const auto latest = std::max_element(protocols.begin(), protocols.end(), [](const auto& first, const auto& second) {
        return first.version < second.version;
    });

    return latest->version;
}

const ProtocolDefinition* get_protocol_definition(int32_t protocol_version) {
    for (const auto& definition : DEFINITIONS) {
        if (definition.version == protocol_version) {
            return &definition;
        }
    }

    return nullptr;
}

bool supports_observed_world(int32_t protocol_version) {
    const auto* definition = get_protocol_definition(protocol_version);

    return definition && definition->chunks.has_value();
}

bool supports_observed_viewpoints(int32_t protocol_version) {
    const auto* definition = get_protocol_definition(protocol_version);

    return definition && definition->observed_viewpoints;
}

bool GeometryDatasetVersion::matches(int32_t protocol_version, string_view minecraft_release) const {
    const auto* definition = get_protocol_definition(protocol);

    return definition &&
        protocol == protocol_version &&
        !release.empty() &&
        std::find(definition->minecraft_releases.begin(), definition->minecraft_releases.end(), release) != definition->minecraft_releases.end() &&
        (minecraft_release.empty() || minecraft_release == release);
}

const LoginPacketIdentifiers* get_login_packet_identifiers(const PacketContext& context) {
    const auto definition = get_protocol_definition(context.protocol_version);

    if (!definition || context.state != ProtocolState::Login || !valid_direction(context.direction)) {
        return nullptr;
    }

    return &definition->login;
}

optional<int32_t> get_configuration_custom_payload_identifier(const PacketContext& context) {
    const auto definition = get_protocol_definition(context.protocol_version);

    if (!definition || context.state != ProtocolState::Configuration || context.direction != PacketDirection::ServerToClient) {
        return nullopt;
    }

    return definition->configuration_custom_payload;
}

optional<int32_t> get_finish_configuration_identifier(const PacketContext& context) {
    const auto definition = get_protocol_definition(context.protocol_version);

    if (!definition || context.state != ProtocolState::Configuration || !valid_direction(context.direction)) {
        return nullopt;
    }

    return definition->finish_configuration;
}

bool is_supported_interception_protocol(int32_t protocol_version) {
    return get_protocol_definition(protocol_version) != nullptr;
}

bool supports_play_context(const PacketContext& context) {
    return context.state == ProtocolState::Play && valid_direction(context.direction) && is_supported_interception_protocol(context.protocol_version);
}

span<const string_view> get_play_packet_names(const PacketContext& context) {
    const auto definition = get_protocol_definition(context.protocol_version);

    if (!definition || context.state != ProtocolState::Play || !valid_direction(context.direction)) {
        return {};
    }

    return context.direction == PacketDirection::ClientToServer ? definition->serverbound_play_names : definition->clientbound_play_names;
}

bool is_play_packet(int32_t identifier, string_view name, const PacketContext& context) {
    const auto names = get_play_packet_names(context);

    return identifier >= 0 &&
        static_cast<size_t>(identifier) < names.size() &&
        !name.empty() &&
        names[identifier] == name;
}

bool is_play_state_transition_packet(int32_t identifier, const PacketContext& context) {
    if (context.direction == PacketDirection::ServerToClient) {
        return is_play_packet(identifier, "start_configuration", context);
    }

    return is_play_packet(identifier, "configuration_acknowledged", context);
}

static const json* load_schema(int32_t protocol_version, bool for_decoder) {
    const auto definition = get_protocol_definition(protocol_version);

    if (!definition) {
        return nullptr;
    }

    static mutex schema_mutex;
    static map<std::pair<int32_t, bool>, json> schemas;
    const lock_guard lock(schema_mutex);

    const std::pair key{definition->schema_version, for_decoder};
    auto found = schemas.find(key);
    if (found == schemas.end()) {
        auto schema = json::parse(definition->play_schema_json);
        if (for_decoder) {
            packet_decoder_layout::complete_play_layout(schema);
        }
        found = schemas.emplace(key, std::move(schema)).first;
    }

    return &found->second;
}

const json* get_play_packet_schema(int32_t protocol_version) {
    return load_schema(protocol_version, false);
}

const json* packet_decoder_layout::play_schema(int32_t protocol_version) {
    return load_schema(protocol_version, true);
}

}
