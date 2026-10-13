#pragma once

#include "protocol/PacketContext.hpp"

#include <nlohmann/json_fwd.hpp>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

namespace m1tmc {

constexpr std::int32_t MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8 = 772;

struct ProtocolDefinition {
    std::int32_t version;
    std::string_view releases;
    std::span<const std::string_view> serverbound_play_names;
    std::span<const std::string_view> clientbound_play_names;
    std::string_view play_schema_json;
    std::int32_t configuration_custom_payload;
    std::int32_t finish_configuration;
};

std::span<const ProtocolDefinition> supported_protocols();
const ProtocolDefinition* get_protocol_definition(std::int32_t protocol_version);
bool is_supported_interception_protocol(std::int32_t protocol_version);
bool supports_play_context(const PacketContext& context);
std::span<const std::string_view> get_play_packet_names(const PacketContext& context);
std::optional<std::int32_t> get_play_packet_identifier(std::string_view name, const PacketContext& context);
bool is_play_packet(std::int32_t identifier, std::string_view name, const PacketContext& context);
const nlohmann::json* get_play_packet_schema(std::int32_t protocol_version);
std::optional<std::int32_t> get_configuration_custom_payload_identifier(const PacketContext& context);
std::optional<std::int32_t> get_finish_configuration_identifier(const PacketContext& context);

}
