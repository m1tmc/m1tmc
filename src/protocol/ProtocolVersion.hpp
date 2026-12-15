// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "protocol/PacketContext.hpp"

#include <nlohmann/json_fwd.hpp>

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace m1tmc {

constexpr std::int32_t MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8 = 772;

struct LoginPacketIdentifiers {
    std::int32_t start;
    std::int32_t encryption_response;
    std::int32_t encryption_request;
    std::int32_t success;
    std::optional<std::int32_t> acknowledged;
    std::optional<std::int32_t> set_compression;
};

enum class LoginUuidMode { Missing, Optional, Required };

struct LoginPacketLayout {
    LoginUuidMode uuid;
    bool signature;
    bool short_byte_arrays;
    bool authentication_flag;
    bool signed_encryption_response;
    bool success_uuid_binary;
    bool success_properties;
    bool strict_error_handling;
    bool success_session_id = false;
};

enum class ChunkSectionLayout {
    Continuous,
    MaskedFixedBiomes,
    Masked,
    MaskedBitSet,
    FlattenedEmbeddedLight,
    Flattened2DBiomes,
    Flattened3DBiomes,
    LegacyEmbeddedLight,
    LegacyArrays17,
    LegacyArrays18
};

struct ChunkPacketLayout {
    bool packed_length;
    bool nbt_heightmaps;
    std::int32_t registry_data;
    std::uint16_t maximum_state;
    std::uint16_t void_air;
    std::uint16_t cave_air;
    std::optional<std::int32_t> known_pack_offer;
    std::optional<std::int32_t> known_pack_reply;
    bool fluid_count = false;
    bool registry_codec = false;
    bool login_registry = false;
    bool inline_dimension = false;
    bool named_nbt = false;
    bool light_trust_edges = false;
    bool section_trust_edges = false;
    bool unload_z_first = true;
    ChunkSectionLayout sections = ChunkSectionLayout::Continuous;
    bool fixed_dimension_height = false;
    std::span<const std::uint16_t> fixed_biome_ids = {};
    bool numeric_dimension = false;
    bool spanning = false;
    bool block_entity_array = true;
    bool byte_light_masks = false;

    bool legacy_numeric_states() const {
        return sections == ChunkSectionLayout::LegacyEmbeddedLight ||
            sections == ChunkSectionLayout::LegacyArrays17 ||
            sections == ChunkSectionLayout::LegacyArrays18;
    }
};

struct EntityDimensionObservationLayout {
    std::int32_t scale_attribute;
};

struct EntityMetadataObservationLayout {
    std::optional<std::int32_t> legacy_item_index = {};
    std::span<const std::string_view> poses = {};
    bool standard_flags = false;
    bool infinite_effect_duration = false;
    bool effect_keep_fading = false;
    std::optional<std::int32_t> configuration_registry_data = {};
};

struct GeometryDatasetVersion {
    std::int32_t protocol = 0;
    std::string release;

    bool matches(std::int32_t protocol_version, std::string_view minecraft_release = {}) const;
};

struct ProtocolDefinition {
    std::int32_t version;
    std::string_view releases;
    std::span<const std::string_view> serverbound_play_names;
    std::span<const std::string_view> clientbound_play_names;
    std::string_view play_schema_json;
    std::optional<std::int32_t> configuration_custom_payload;
    std::optional<std::int32_t> finish_configuration;
    LoginPacketIdentifiers login;
    LoginPacketLayout login_layout;
    std::int32_t schema_version;
    std::string_view brand_channel;
    std::string_view registration_channel;
    bool short_custom_payload;
    std::optional<ChunkPacketLayout> chunks = {};
    std::span<const std::string_view> minecraft_releases = {};
    bool observed_viewpoints = false;
    std::optional<EntityDimensionObservationLayout> entity_dimensions = {};
    EntityMetadataObservationLayout entity_metadata = {};
};

std::span<const ProtocolDefinition> supported_protocols();
std::int32_t default_protocol_version();
const ProtocolDefinition* get_protocol_definition(std::int32_t protocol_version);

bool supports_observed_world(std::int32_t protocol_version);
bool supports_observed_viewpoints(std::int32_t protocol_version);

const LoginPacketIdentifiers* get_login_packet_identifiers(const PacketContext& context);
std::optional<std::int32_t> get_configuration_custom_payload_identifier(const PacketContext& context);
std::optional<std::int32_t> get_finish_configuration_identifier(const PacketContext& context);

bool is_supported_interception_protocol(std::int32_t protocol_version);
bool supports_play_context(const PacketContext& context);
std::span<const std::string_view> get_play_packet_names(const PacketContext& context);
bool is_play_packet(std::int32_t identifier, std::string_view name, const PacketContext& context);
bool is_play_state_transition_packet(std::int32_t identifier, const PacketContext& context);
const nlohmann::json* get_play_packet_schema(std::int32_t protocol_version);

}
