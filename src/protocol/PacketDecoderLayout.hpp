// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "protocol/PacketContext.hpp"

#include <nlohmann/json_fwd.hpp>

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

namespace m1tmc::packet_decoder_layout {

using nlohmann::json;

enum class EarlyPacket { None, Handshake, Ping, Request, Response, Compression };

struct DecoderLayout {
    const json* definition;
    const json& types;
    const json& common_types;
    bool custom_payload;
    EarlyPacket early;
};

struct DecoderType {
    const std::string* name;
    const json* parameters;
};

DecoderLayout find_packet_decoder_layout(std::int32_t identifier, const PacketContext& context);
const json* play_schema(std::int32_t protocol_version);
void complete_play_layout(json& schema);
DecoderType decoder_type(const json& definition);
std::size_t fixed_field_width(std::string_view kind);
bool has_scalar_encoding(std::string_view kind);
void substitute_parameters(json& definition, const json& parameters);
const json* decoder_alias(const std::string& name, const json& direction_types, const json& common_types);
const json* custom_payload_length_parameters(const json& definition, const json& direction_types, const json& common_types);
json entity_delta_branch(std::optional<std::size_t> steps);

}
