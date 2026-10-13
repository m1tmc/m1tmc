#include "protocol/ProtocolVersion.hpp"
#include "protocol/versions/v772/PacketDefinitions.hpp"
#include "v772/PlayPacketSchemaData.hpp"

#include <nlohmann/json.hpp>
#include <array>
#include <map>

namespace m1tmc {

using nlohmann::json;
using std::array;
using std::int32_t;
using std::map;
using std::nullopt;
using std::optional;
using std::size_t;
using std::span;
using std::string_view;

namespace {

constexpr array DEFINITIONS{
    ProtocolDefinition{MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, "1.21.7 to 1.21.8", v772::SERVERBOUND_PLAY_PACKET_NAMES,
        v772::CLIENTBOUND_PLAY_PACKET_NAMES, v772::PLAY_PACKET_SCHEMA, v772::CLIENTBOUND_CONFIGURATION_CUSTOM_PAYLOAD_PACKET_IDENTIFIER,
        v772::FINISH_CONFIGURATION_PACKET_IDENTIFIER, v772::LOGIN_PACKET_IDENTIFIERS}
};

map<int32_t, json> load_schemas() {
    map<int32_t, json> schemas;
    for (const auto& definition : DEFINITIONS) {
        schemas.emplace(definition.version, json::parse(definition.play_schema_json));
    }
    return schemas;
}

bool valid_direction(PacketDirection direction) {
    return direction == PacketDirection::ClientToServer || direction == PacketDirection::ServerToClient;
}

}

span<const ProtocolDefinition> supported_protocols() {
    return DEFINITIONS;
}

const ProtocolDefinition* get_protocol_definition(int32_t protocol_version) {
    for (const auto& definition : DEFINITIONS) {
        if (definition.version == protocol_version) {
            return &definition;
        }
    }
    return nullptr;
}

const LoginPacketIdentifiers* get_login_packet_identifiers(const PacketContext& context) {
    const auto definition = get_protocol_definition(context.protocol_version);
    const bool valid_direction = context.direction == PacketDirection::ClientToServer || context.direction == PacketDirection::ServerToClient;
    if (!definition || context.state != ProtocolState::Login || !valid_direction) {
        return nullptr;
    }
    return &definition->login;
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
    return identifier >= 0 && static_cast<size_t>(identifier) < names.size() && names[identifier] == name;
}

const json* get_play_packet_schema(int32_t protocol_version) {
    if (!get_protocol_definition(protocol_version)) {
        return nullptr;
    }
    static const auto schemas = load_schemas();
    return &schemas.at(protocol_version);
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

}
