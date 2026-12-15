// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "WorldFixtureSupport.hpp"
#include "codec/PacketReader.hpp"
#include "research/WorldTracker.hpp"

namespace m1tmc::test::world_tracker {

using m1tmc::WorldChunkStatus;
using m1tmc::WorldTracker;
using m1tmc::test::require;
using m1tmc::test::world::event;
using m1tmc::test::world::fixed;
using m1tmc::test::world::fixture;
using m1tmc::test::world::integer;
using m1tmc::test::world::payload;
using m1tmc::test::world::registry;
using m1tmc::test::world::text;
using std::byte;
using std::int32_t;
using std::uint64_t;
using std::vector;

inline void seed(WorldTracker& tracker, const nlohmann::json& source, const std::string& session = "world-connection") {
    const int protocol = source.at("protocol");

    if (m1tmc::get_protocol_definition(protocol)->chunks->login_registry || m1tmc::get_protocol_definition(protocol)->chunks->numeric_dimension) {
        tracker.record(event(protocol, "login", 2, payload(source, "login"), session));
        return;
    }

    if (source.contains("biomes")) {
        tracker.record(registry(protocol, payload(source, "biomes"), session));
    }

    tracker.record(registry(protocol, payload(source, "registry"), session));
    tracker.record(event(protocol, "login", 2, payload(source, "login"), session));
}

inline vector<byte> update(int x, int y, int z, int state, bool old_position = false) {
    vector<byte> result;
    const auto horizontal = static_cast<uint64_t>(x) & 0x3ffffff;
    const auto vertical = static_cast<uint64_t>(y) & 4095;
    const auto depth = static_cast<uint64_t>(z) & 0x3ffffff;
    fixed(result, horizontal << 38 | (old_position ? vertical << 26 | depth : depth << 12 | vertical), 8);
    integer(result, state);

    return result;
}

inline vector<byte> column(const vector<byte>& original, int x, int z) {
    vector<byte> result;
    fixed(result, static_cast<uint64_t>(x), 4);
    fixed(result, static_cast<uint64_t>(z), 4);
    result.insert(result.end(), original.begin() + 8, original.end());

    return result;
}

inline void center(WorldTracker& tracker, int protocol, int x, int z) {
    vector<byte> result;
    integer(result, x);
    integer(result, z);

    tracker.record(event(protocol, "update_view_position", 2, result));
}

inline void unload(WorldTracker& tracker, int protocol, int x, int z, uint64_t sequence = 10000) {
    vector<byte> result;
    const auto z_first = m1tmc::get_protocol_definition(protocol)->chunks->unload_z_first;
    fixed(result, static_cast<uint64_t>(z_first ? z : x), 4);
    fixed(result, static_cast<uint64_t>(z_first ? x : z), 4);

    tracker.record(event(protocol, "unload_chunk", sequence, result));
}

inline void finish_meshes(WorldTracker& tracker) {
    for (int attempt = 0; attempt < 64 && tracker.snapshot("world-connection")->pending_meshes; ++attempt) {
        tracker.poll();
    }

    require(tracker.snapshot("world-connection")->pending_meshes == 0, "The bounded mesh work must finish.");
}

inline vector<byte> respawn(const nlohmann::json& source, int dimension, const std::string& name) {
    const auto login = payload(source, "login");
    const int protocol = source.at("protocol");
    const auto login_event = event(protocol, "login", 1, login);
    const auto fields = m1tmc::decode_packet_structure({login_event.original.identifier, login}, login_event.original.context);

    if (m1tmc::get_protocol_definition(protocol)->chunks->registry_codec) {
        require((dimension == 0 && name == "minecraft:overworld") || (dimension == 1 && name == "minecraft:the_nether"), "Historical fixtures provide the verified Overworld and Nether respawn examples.");

        return payload(source, dimension == 0 ? "respawn_overworld" : "respawn_nether");
    }

    const auto field = std::find_if(fields.fields.begin(), fields.fields.end(), [](const auto& value) {
        return value.name == "worldState";
    });

    require(field != fields.fields.end(), "Registered spawn layout must expose worldState.");

    m1tmc::PacketReader reader{std::span(login).subspan(field->offset, field->length)};

    require(reader.read_varint().has_value() && reader.read_string(256).has_value(), "Spawn type and world name must decode.");

    vector<byte> result;
    integer(result, dimension);
    text(result, name);
    result.insert(result.end(), reader.remaining().begin(), reader.remaining().end());
    result.push_back(byte{0});

    return result;
}

void check_world_identity_agreement();
void check_missing_world_identity();
void check_publication_storage();
void check_packet_routing_and_publication();
void check_client_block_actions(int protocol);
void check_block_observations(int protocol);
void check_full_column_decode_validation(int protocol);
void check_framed_column_observations_and_lifecycle(int protocol);
void check_historical_registry_capture();
void check_array_chunk_families();
void check_pre_registry_chunk_families();
void check_legacy_numeric_identities();
void check_masked_chunk_families();
void check_preconfiguration_world_family();
void check_biome_registry_lifecycle();
void check_chunk_boundaries();
void check_large_view_coverage();
void check_mesh_progress();
void check_movement_retention(int protocol);
void check_mesh_updates_and_pressure();
void check_known_pack_dimension_bounds(int protocol);
void check_chunk_and_session_retention_budgets(int protocol);
void check_unavailable_world_coverage();
void check_region_bounds_known_air_and_unload();
void check_sparse_region_volume_and_overflow();
void check_region_cancellation_discards_partial_counts();
void check_complete_search_positions_and_bounds();
void check_live_block_search(int protocol);
void check_builtin_block_catalog();
void check_block_catalog_import_validation();
void check_block_search_updates_filters_and_cancellation();
void check_search_during_world_observation();
void check_chunk_snapshot_storage();
void check_geometry_boundary();

}
