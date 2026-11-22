// SPDX-License-Identifier: MPL-2.0

#include "WorldFixtureSupport.hpp"
#include "codec/MinecraftCompression.hpp"
#include "codec/MinecraftFrameDecoder.hpp"
#include "codec/MinecraftFrameEncoder.hpp"
#include "codec/PacketReader.hpp"
#include "events/PlayPacketEventDispatcher.hpp"
#include "protocol/MinecraftPacketDecoder.hpp"
#include "protocol/MinecraftPacketEncoder.hpp"
#include "protocol/StructuredPacketDecoder.hpp"
#include "research/EntityTracker.hpp"
#include "research/WorldGeometry.hpp"
#include "research/WorldTracker.hpp"

#include <chrono>
#include <future>
#include <iostream>
#include <limits>
#include <thread>
#include <zlib.h>

namespace {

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

std::expected<std::vector<m1tmc::WorldDimension>, std::string> historical_dimensions(const vector<byte>& bytes, bool named = false) {
    const auto decoded = m1tmc::decode_world_registry_codec(bytes, named);
    if (!decoded) {
        return std::unexpected(decoded.error());
    }
    return decoded->dimensions;
}

std::expected<std::vector<m1tmc::WorldDimension>, std::string> dimensions_from_fixture(const nlohmann::json& source) {
    if (m1tmc::get_protocol_definition(source.at("protocol"))->chunks->registry_codec) {
        return historical_dimensions(payload(source, "registry"), m1tmc::get_protocol_definition(source.at("protocol"))->chunks->named_nbt);
    }
    return m1tmc::decode_world_dimensions(payload(source, "registry"));
}

void seed(WorldTracker& tracker, const nlohmann::json& source, const std::string& session = "world-connection") {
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

vector<byte> update(int x, int y, int z, int state, bool old_position = false) {
    vector<byte> result;
    const auto horizontal = static_cast<uint64_t>(x) & 0x3ffffff;
    const auto vertical = static_cast<uint64_t>(y) & 4095;
    const auto depth = static_cast<uint64_t>(z) & 0x3ffffff;
    fixed(result, horizontal << 38 | (old_position ? vertical << 26 | depth : depth << 12 | vertical), 8);
    integer(result, state);
    return result;
}

vector<byte> column(const vector<byte>& original, int x, int z) {
    vector<byte> result;
    fixed(result, static_cast<uint64_t>(x), 4);
    fixed(result, static_cast<uint64_t>(z), 4);
    result.insert(result.end(), original.begin() + 8, original.end());
    return result;
}

void center(WorldTracker& tracker, int protocol, int x, int z) {
    vector<byte> result;
    integer(result, x);
    integer(result, z);
    tracker.record(event(protocol, "update_view_position", 2, result));
}

void unload(WorldTracker& tracker, int protocol, int x, int z) {
    vector<byte> result;
    const auto z_first = m1tmc::get_protocol_definition(protocol)->chunks->unload_z_first;
    fixed(result, static_cast<uint64_t>(z_first ? z : x), 4);
    fixed(result, static_cast<uint64_t>(z_first ? x : z), 4);
    tracker.record(event(protocol, "unload_chunk", 10000, result));
}

void finish_meshes(WorldTracker& tracker) {
    for (int attempt = 0; attempt < 64 && tracker.snapshot("world-connection")->pending_meshes; ++attempt) {
        tracker.poll();
    }
    require(tracker.snapshot("world-connection")->pending_meshes == 0, "The bounded mesh work must finish.");
}

vector<byte> respawn(const nlohmann::json& source, int dimension, const std::string& name) {
    const auto login = payload(source, "login");
    const int protocol = source.at("protocol");
    const auto login_event = event(protocol, "login", 1, login);
    const auto fields = m1tmc::decode_packet_structure({login_event.original.identifier, login}, login_event.original.context);
    if (m1tmc::get_protocol_definition(protocol)->chunks->registry_codec) {
        require((dimension == 0 && name == "minecraft:overworld") || (dimension == 1 && name == "minecraft:the_nether"),
            "Historical fixtures provide the verified Overworld and Nether respawn examples.");
        return payload(source, dimension == 0 ? "respawn_overworld" : "respawn_nether");
    }
    const auto field = std::find_if(fields.fields.begin(), fields.fields.end(), [](const auto& value) { return value.name == "worldState"; });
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

void check_world_identity_agreement() {
    for (const auto& definition : m1tmc::supported_protocols()) {
        const auto source = fixture(definition.version);
        const auto& layout = *definition.chunks;
        const auto label = std::to_string(definition.version);
        WorldTracker terrain;
        seed(terrain, source);
        m1tmc::EntityTracker entities;
        const auto login = event(definition.version, "login", 2, payload(source, "login"));
        entities.record(login);
        const auto initial = entities.snapshot();
        const auto name = layout.numeric_dimension ? "Dimension 0" : "minecraft:overworld";
        require(initial.local_player && initial.dimension == name && terrain.snapshot(login.session_id)->world_name == name,
            "Entity and terrain Join Game identity must agree for protocol " + label);

        const auto same_world = layout.numeric_dimension ? payload(source, "respawn_overworld") : respawn(source, 0, "minecraft:overworld");
        const auto same = event(definition.version, "respawn", 4, same_world);
        const auto old_terrain = terrain.snapshot(login.session_id);
        terrain.record(same);
        entities.record(same);
        const auto after = entities.snapshot();
        require(after.local_player && after.local_player->generation != initial.local_player->generation && after.world_sequence == 4 &&
                after.dimension == name && terrain.snapshot(login.session_id)->world == old_terrain->world &&
                terrain.snapshot(login.session_id)->dimension_sequence == 4,
            "Same-World Respawn must replace entity lifetimes while retaining compatible terrain ownership for protocol " + label);

        const auto nether = layout.numeric_dimension ? payload(source, "respawn_nether") : respawn(source, 1, "minecraft:the_nether");
        terrain.record(event(definition.version, "respawn", 5, nether));
        entities.record(event(definition.version, "respawn", 5, nether));
        const auto nether_name = layout.numeric_dimension ? "Dimension -1" : "minecraft:the_nether";
        require(entities.snapshot().dimension == nether_name && terrain.snapshot(login.session_id)->world_name == nether_name &&
                terrain.snapshot(login.session_id)->world > old_terrain->world,
            "Dimension travel must establish matching World identities for protocol " + label);
        terrain.record(event(definition.version, "respawn", 6, same_world));
        entities.record(event(definition.version, "respawn", 6, same_world));
        require(entities.snapshot().dimension == name && terrain.snapshot(login.session_id)->world_name == name &&
                entities.history(initial.local_player->id, initial.local_player->generation).lifetimes.front().state == m1tmc::EntityState::WorldReset,
            "Repeated dimension changes must retain closed entity lifetimes for protocol " + label);
    }
}

void check_missing_world_identity() {
    for (int protocol : {4, 108, 735, 751, 759, 764, 766, 772, 777}) {
        const auto source = fixture(protocol);
        const auto& layout = *m1tmc::get_protocol_definition(protocol)->chunks;
        const auto login = event(protocol, "login", 2, payload(source, "login"));
        auto decoded = m1tmc::decode_packet_structure({login.original.identifier, login.original.payload}, login.original.context,
            {131072, 32, 65536, 2 * 1024 * 1024});
        require(m1tmc::decode_world_name(decoded, login.original.payload, layout).has_value(),
            "A complete fixture must expose its World identity.");
        decoded.status = m1tmc::StructuredDecodeStatus::Partial;
        require(!m1tmc::decode_world_name(decoded, login.original.payload, layout),
            "Partial packet fields must not establish a World identity.");
        decoded.status = m1tmc::StructuredDecodeStatus::Complete;
        if (layout.numeric_dimension) {
            const auto dimension = std::find_if(decoded.fields.begin(), decoded.fields.end(), [](const auto& field) { return field.name == "dimension"; });
            dimension->integer = 2;
            require(!m1tmc::decode_world_name(decoded, login.original.payload, layout),
                "Unknown historical dimensions must remain unknown rather than borrow a vanilla identity.");
        } else {
            require(!m1tmc::decode_world_name(decoded, {}, layout) && !m1tmc::decode_world_name(decoded, login.original.payload, layout, 1),
                "World names must require available payload bytes within the caller's observation limit.");
        }
        decoded.fields.clear();
        require(!m1tmc::decode_world_name(decoded, login.original.payload, layout),
            "Missing dimension data must not invent a World identity.");
    }
}

void check_publication_storage() {
    const auto source = fixture(772);
    WorldTracker tracker({}, [](m1tmc::WorldBlockObservation) {});
    seed(tracker, source);
    tracker.record(event(772, "map_chunk", 3, payload(source, "chunk")));
    const auto initial = tracker.snapshot("world-connection");
    tracker.record(m1tmc::test::world::block_action(772, "block_place", 4, {-48, 64, 80}));
    const auto action = tracker.snapshot("world-connection");
    require(action->revision > initial->revision && action->observation_sequence == 4 && &action->chunks.values() == &initial->chunks.values() &&
            action->bytes == initial->bytes,
        "Client observations must publish current provenance without rebuilding unchanged chunk storage.");
    tracker.record(event(772, "block_change", 5, update(-48, 64, 80, *initial->block(-48, 64, 80) == 0 ? 1 : 0)));
    const auto changed = tracker.snapshot("world-connection");
    require(&changed->chunks.values() != &action->chunks.values() && changed->block(-48, 64, 80) != initial->block(-48, 64, 80),
        "Confirmed block changes must replace immutable publication storage while retaining historical values.");
    finish_meshes(tracker);
    const auto meshed = tracker.snapshot("world-connection");
    require(meshed->mesh_bytes > 0 && &meshed->chunks.values() != &changed->chunks.values(),
        "Mesh completion must publish replacement chunk storage and current aggregate costs.");
    unload(tracker, 772, -3, 5);
    const auto unloaded = tracker.snapshot("world-connection");
    require(unloaded->loaded_chunks == 0 && unloaded->retained_chunks == 0 && unloaded->mesh_bytes == 0 && initial->loaded_chunks == 1,
        "Unload must refresh aggregate counters without modifying retained snapshots.");
    tracker.record_loss();
    tracker.record(event(772, "login", 10001, payload(source, "login")));
    const auto reset = tracker.snapshot("world-connection");
    require(reset->chunks.empty() && reset->bytes == 0 && reset->mesh_bytes == 0 && reset->world != initial->world,
        "Continuity loss must invalidate published chunk storage and aggregate costs together.");
}

void check_packet_routing_and_publication() {
    constexpr int protocol = 772;
    const auto source = fixture(protocol);
    vector<m1tmc::WorldBlockObservation> observations;
    WorldTracker tracker({}, [&](auto observed) {
        const auto snapshot = tracker.snapshot(observed.session);
        require(snapshot && snapshot->observation_sequence == observed.sequence && snapshot->world == observed.world &&
                snapshot->dimension_sequence == observed.dimension_sequence && snapshot->loss_epoch == observed.loss_epoch,
            "Play evidence must reach observers after its World snapshot is published.");
        observations.push_back(std::move(observed));
    });

    const auto configuration = registry(protocol, payload(source, "registry"));
    tracker.record(configuration);
    const auto configured = tracker.snapshot(configuration.session_id);
    require(configured && configured->observation_sequence == configuration.sequence && !configured->dimension.available && observations.empty(),
        "Configuration registry data must publish a snapshot without emitting Play evidence or selecting a dimension.");

    auto unknown = event(protocol, "map_chunk", 2, {});
    unknown.original.identifier = std::numeric_limits<int32_t>::max();
    tracker.record(unknown);
    require(tracker.snapshot(configuration.session_id) == configured && observations.empty(),
        "Unknown Play packet IDs must leave the current snapshot and evidence alone.");

    tracker.record(event(protocol, "map_chunk", 3, payload(source, "chunk")));
    require(observations.size() == 1 && observations.back().packet_name == "map_chunk" && observations.back().changes.empty() &&
            tracker.snapshot(configuration.session_id)->chunks.empty(),
        "A relevant Play packet without an observed dimension must publish its packet evidence without terrain changes.");
}

void check_client_block_actions(int protocol) {
    const auto source = fixture(protocol);
    vector<m1tmc::WorldBlockObservation> observations;
    WorldTracker tracker({}, [&](auto value) { observations.push_back(std::move(value)); });
    auto input = m1tmc::test::world::block_action(protocol, "block_place", 1, {-48, 64, 80});
    tracker.record(input);
    require(!observations.back().action, "An action without an observed dimension must not become a spatial event.");
    seed(tracker, source);
    const auto world = tracker.snapshot("world-connection")->world;
    input.sequence = 3;
    const auto bytes = input.original.payload;
    tracker.record(input);
    const auto interaction = observations.back();
    require(interaction.action && interaction.action->kind == "interact" && interaction.action->position == m1tmc::WorldBlockPosition{-48, 64, 80} &&
            interaction.action->details.at("hand") == 1 && interaction.action->details.at("face") == 1 &&
            interaction.action->details.at("hitLocation") == nlohmann::json::array({0.25, 0.5, 0.75}) &&
            interaction.action->details.at("insideBlock") == false && interaction.action->details.at("worldBorderHit") == true,
        "The registered decoder must provide the actual targeted position, hand, face, hit and flag values.");
    require(interaction.changes.empty() && input.original.payload == bytes && tracker.snapshot("world-connection")->chunks.empty() &&
            m1tmc::current_world_block_observation(*tracker.snapshot("world-connection"), interaction, {}),
        "A client attempt must preserve input bytes and require only an observed world, without inventing terrain or a state change.");
    std::uint64_t sequence = 3;
    for (int status = 0; status <= 6; ++status) {
        tracker.record(m1tmc::test::world::block_action(protocol, "block_dig", ++sequence, {-48, -5, 80}, status));
        require(observations.back().action.has_value() == (status <= 2), "Drop, release-use and hand-swap actions must never be classified as digging.");
        if (status <= 2) {
            const std::string phase[]{"start", "cancel", "finish"};
            require(observations.back().action->phase == phase[status] && observations.back().action->position[1] == -5,
                "Digging phases and negative vertical targets must be preserved exactly.");
        }
    }
    for (const auto size : {std::size_t{0}, std::size_t{5}, bytes.size() - 1, bytes.size() + 1, std::size_t{257}}) {
        input.sequence = ++sequence;
        input.original.payload = bytes;
        input.original.payload.resize(size);
        tracker.record(input);
        require(!observations.back().action && tracker.snapshot("world-connection")->world == world,
            "Malformed action layouts must not execute or destroy otherwise trustworthy world observations.");
    }
    input.original.payload = bytes;
    input.original.payload[9] = std::byte{6};
    input.sequence = ++sequence;
    tracker.record(input);
    require(!observations.back().action, "Invalid target faces must not be normalized into fabricated directions.");
    input.original.payload = bytes;
    input.original.payload[10] = std::byte{0x7f};
    input.original.payload[11] = std::byte{0x80};
    input.original.payload[12] = std::byte{0};
    input.original.payload[13] = std::byte{0};
    input.sequence = ++sequence;
    tracker.record(input);
    require(!observations.back().action, "Nonfinite hit coordinates must not enter typed Workflow values.");
    auto use = input;
    use.original.identifier = m1tmc::test::play_packet_identifier(protocol, m1tmc::PacketDirection::ClientToServer, "use_item");
    const auto count = observations.size();
    tracker.record(use);
    require(observations.size() == count, "Use Item without a block target must remain outside block-interaction observation.");
    tracker.record_loss();
    require(!m1tmc::current_world_block_observation(*tracker.snapshot("world-connection"), interaction, {}),
        "Owned client actions must not survive lost observation continuity.");
}

void check_block_observations(int protocol) {
    const auto source = fixture(protocol);
    vector<m1tmc::WorldBlockObservation> observations;
    WorldTracker tracker({}, [&](auto value) { observations.push_back(std::move(value)); });
    seed(tracker, source);
    tracker.record(event(protocol, "map_chunk", 3, payload(source, "chunk")));
    require(observations.back().changes.empty(), "Initial chunk loading must only establish a block baseline.");
    auto snapshot = tracker.snapshot("world-connection");
    const auto initial = *snapshot->block(-48, 64, 80);
    tracker.record(event(protocol, "block_change", 4, update(-48, 64, 80, initial)));
    require(observations.back().changes.empty(), "An identical observation must never become a change event.");
    for (const int state : {1, 0, 2, 0}) {
        const auto previous = *tracker.snapshot("world-connection")->block(-48, 64, 80);
        const auto sequence = observations.back().sequence + 1;
        tracker.record(event(protocol, "block_change", sequence, update(-48, 64, 80, state)));
        require(observations.back().changes.size() == (previous == state ? 0 : 1), "Placement and removal must emit only actual observed transitions.");
        if (previous != state) {
            const auto& change = observations.back().changes.front();
            require(change.previous == previous && change.current == state && change.position == m1tmc::WorldBlockPosition{-48, 64, 80} &&
                    m1tmc::current_world_block_observation(*tracker.snapshot("world-connection"), observations.back(), change),
                "Owned transitions must retain exact states, signed coordinates and a current chunk lifetime.");
        }
    }
    vector<byte> section;
    fixed(section, (static_cast<uint64_t>(-3) & 0x3fffff) << 42 | uint64_t{5} << 20 | 4, 8);
    if (m1tmc::get_protocol_definition(protocol)->chunks->section_trust_edges) {
        section.push_back(byte{0});
    }
    integer(section, 3);
    for (int state : {1, 2, 0}) {
        auto value = (static_cast<uint64_t>(state) << 12);
        do {
            auto part = static_cast<unsigned char>(value & 127);
            value >>= 7;
            section.push_back(static_cast<byte>(part | (value ? 128 : 0)));
        } while (value);
    }
    tracker.record(event(protocol, "multi_block_change", 20, section));
    const auto batch = observations.back();
    require(batch.changes.size() == 3 && batch.changes[0].previous == 0 && batch.changes[0].current == 1 && batch.changes[1].previous == 1 &&
            batch.changes[1].current == 2 && batch.changes[2].current == 0,
        "Multiple changes to one coordinate must survive snapshot coalescing, even when the final state is unchanged.");
    const auto retained = batch.changes.front();
    unload(tracker, protocol, -3, 5);
    require(observations.back().changes.empty() && !m1tmc::current_world_block_observation(*tracker.snapshot("world-connection"), batch, retained),
        "Unloading is not movement and must invalidate pending block evidence.");
    tracker.record(event(protocol, "map_chunk", 10001, payload(source, "chunk")));
    require(observations.back().changes.empty() && !m1tmc::current_world_block_observation(*tracker.snapshot("world-connection"), batch, retained),
        "Reloading must establish a new chunk lifetime without reporting fabricated changes.");
    tracker.record(event(protocol, "block_change", 10002, update(-48, 64, 80, initial == 1 ? 0 : 1)));
    require(observations.back().changes.size() == 1, "Updates after reload must use the newly decoded baseline.");
    const auto fresh = observations.back();
    tracker.record_loss();
    require(!m1tmc::current_world_block_observation(*tracker.snapshot("world-connection"), fresh, fresh.changes.front()),
        "Loss must immediately invalidate owned evidence before the next packet or GUI refresh.");
    tracker.record(event(protocol, "block_change", 10003, update(-48, 64, 80, 2)));
    require(observations.back().changes.empty(), "Missing continuity must never invent a transition.");
}

void check_full_column_decode_validation(int protocol) {
    const auto source = fixture(protocol);
    const auto raw = payload(source, "chunk");
    require(raw.size() > 65536, "Regression fixtures must include a realistic full packet beyond the generic inspector byte limit.");
    const auto dimensions = dimensions_from_fixture(source);
    require(dimensions && dimensions->size() == 3 && dimensions->front().min_y == -64 && dimensions->front().height == 384 && dimensions->front().transmitted,
        "Server registry NBT must determine actual vertical bounds.");
    const auto& layout = *m1tmc::get_protocol_definition(protocol)->chunks;
    const auto decoded = m1tmc::decode_chunk_packet(raw, dimensions->front(), layout);
    require(decoded.has_value(), decoded ? "" : decoded.error());
    require(decoded->x == -3 && decoded->z == 5 && decoded->blocks.size() == 24 * 4096,
        "Full columns must preserve signed coordinates and every vertical section.");
    if (source.contains("biomes")) {
        const auto biomes = m1tmc::decode_world_biome_count(payload(source, "biomes"));
        require(biomes && *biomes == 64, "Configuration must establish the observed biome registry size.");
        require(m1tmc::decode_chunk_packet(raw, dimensions->front(), layout, 64).has_value() &&
                !m1tmc::decode_chunk_packet(raw, dimensions->front(), layout, 32),
            "Direct and indirect biome IDs must obey the observed registry bound.");
        auto trailing = payload(source, "biomes");
        trailing.push_back(byte{0});
        require(!m1tmc::decode_world_biome_count(trailing), "Trailing biome registry bytes must invalidate its identity map.");
    }
    const auto non_air = std::count_if(decoded->blocks.begin(), decoded->blocks.end(), [&](auto state) { return !m1tmc::world_air(state, layout); });
    require(non_air == source.at("non_air").get<int>(), "Single, indirect, direct and air palettes must match the independently generated fixture.");
    for (const auto& sample : source.at("samples")) {
        const int x = sample[0];
        const int y = sample[1];
        const int z = sample[2];
        require(
            decoded->blocks[(y + 64) * 256 + z * 16 + x] == sample[3].get<int>(), "Block order must be Y/Z/X, including non-spanning packed-word boundaries.");
    }
    for (const auto size : {std::size_t{0}, std::size_t{7}, raw.size() / 2, raw.size() - 1}) {
        require(!m1tmc::decode_chunk_packet(std::span(raw).first(size), dimensions->front(), layout),
            "Truncated section, NBT and light data must be rejected atomically.");
    }
    auto extra = raw;
    extra.push_back(byte{0});
    require(!m1tmc::decode_chunk_packet(extra, dimensions->front(), layout), "Trailing packet data must never become accepted terrain.");
    m1tmc::PacketReader section_reader(raw);
    require(section_reader.read_span(8).has_value(), "Chunk coordinates must be present.");
    if (layout.nbt_heightmaps) {
        const auto heightmaps = m1tmc::decode_nbt_structure(section_reader.remaining(), {16384, 32, 4096, 2 * 1024 * 1024}, layout.named_nbt);
        require(heightmaps.status == m1tmc::StructuredDecodeStatus::Complete && section_reader.read_span(heightmaps.consumed).has_value(),
            "Fixture heightmap prefix must decode.");
    } else {
        const auto count = section_reader.read_varint();
        require(count.has_value(), "Typed heightmap count must decode.");
        for (int index = 0; index < *count; ++index) {
            require(section_reader.read_varint().has_value(), "Heightmap kind must decode.");
            const auto size = section_reader.read_varint();
            require(size && section_reader.read_span(static_cast<std::size_t>(*size) * 8).has_value(), "Heightmap words must decode.");
        }
    }
    require(section_reader.read_varint().has_value(), "Chunk data length must decode.");
    const auto section_offset = raw.size() - section_reader.remaining().size();
    auto bad_palette = raw;
    bad_palette[section_offset + (layout.fluid_count ? 4 : 2)] = byte{3};
    require(!m1tmc::decode_chunk_packet(bad_palette, dimensions->front(), layout), "Invalid block palette widths must fail safely.");
    bad_palette = raw;
    bad_palette[section_offset] = byte{32};
    require(!m1tmc::decode_chunk_packet(bad_palette, dimensions->front(), layout), "Impossible non-air counts must fail safely.");
    vector<byte> duplicate_registry;
    text(duplicate_registry, "minecraft:dimension_type");
    integer(duplicate_registry, 2);
    for (int index = 0; index < 2; ++index) {
        text(duplicate_registry, "minecraft:overworld");
        duplicate_registry.push_back(byte{0});
    }
    require(!m1tmc::decode_world_dimensions(duplicate_registry), "Duplicate dimension keys cannot establish registry identities.");
    auto overflow_registry = payload(source, "registry");
    const vector<byte> min_y_name{byte{3}, byte{0}, byte{5}, byte{'m'}, byte{'i'}, byte{'n'}, byte{'_'}, byte{'y'}};
    const auto min_y = std::search(overflow_registry.begin(), overflow_registry.end(), min_y_name.begin(), min_y_name.end());
    require(min_y != overflow_registry.end(), "Fixture must transmit min_y.");
    min_y[min_y_name.size()] = byte{127};
    min_y[min_y_name.size() + 1] = byte{255};
    min_y[min_y_name.size() + 2] = byte{255};
    min_y[min_y_name.size() + 3] = byte{240};
    const auto overflow_bounds = (layout.registry_codec ? historical_dimensions(overflow_registry, layout.named_nbt) : m1tmc::decode_world_dimensions(overflow_registry));
    require(overflow_bounds && !overflow_bounds->front().available, "Extreme aligned dimension bounds must not overflow into an accepted world.");
    auto excessive_height = dimensions->front();
    excessive_height.height = 528;
    require(!m1tmc::decode_chunk_packet(raw, excessive_height, layout), "Unsupported vertical allocation sizes must fail before creating block arrays.");
    auto wrong_format = layout;
    wrong_format.packed_length = !layout.packed_length;
    require(!m1tmc::decode_chunk_packet(raw, dimensions->front(), wrong_format), "Each protocol must verify its own packed-length encoding.");
    wrong_format = layout;
    wrong_format.fluid_count = !layout.fluid_count;
    require(!m1tmc::decode_chunk_packet(raw, dimensions->front(), wrong_format), "Section fluid counters cannot be borrowed across layout families.");
    if (layout.fluid_count) {
        auto bad_fluid = raw;
        bad_fluid[section_offset + 2] = byte{32};
        require(!m1tmc::decode_chunk_packet(bad_fluid, dimensions->front(), layout), "Impossible section fluid counts must be rejected.");
    }
    if (!layout.nbt_heightmaps) {
        auto bad_heightmap = raw;
        bad_heightmap[10] = byte{0};
        require(!m1tmc::decode_chunk_packet(bad_heightmap, dimensions->front(), layout), "Heightmaps must have the storage length required by dimension bounds.");
    }
    auto truncated_registry = payload(source, "registry");
    truncated_registry.pop_back();
    require(!(layout.registry_codec ? historical_dimensions(truncated_registry, layout.named_nbt) : m1tmc::decode_world_dimensions(truncated_registry)), "Malformed registry NBT must not establish dimension bounds.");
}

void check_framed_column_observations_and_lifecycle(int protocol) {
    const auto source = fixture(protocol);
    const auto raw = payload(source, "chunk");
    const auto dimensions = dimensions_from_fixture(source);
    require(dimensions && !dimensions->empty(), "The observation fixture must establish its transmitted dimension bounds.");
    const auto& layout = *m1tmc::get_protocol_definition(protocol)->chunks;
    const auto decoded = m1tmc::decode_chunk_packet(raw, dimensions->front(), layout);
    require(decoded.has_value(), "The authoritative column must decode before testing asynchronous publication and lifecycle.");
    WorldTracker tracker;
    m1tmc::PlayPacketEventDispatcher dispatcher([&](const auto& observation) { tracker.record(observation); });
    if (!layout.login_registry) {
        require(dispatcher.publish(registry(protocol, payload(source, "registry"))), "Configuration evidence must queue.");
    }
    require(dispatcher.publish(event(protocol, "login", 2, payload(source, "login"))), "Play dimension identity must queue after its registry.");
    auto observed = event(protocol, "map_chunk", 3, raw);
    const auto encoded = m1tmc::encode_minecraft_packet({observed.original.identifier, raw});
    require(encoded.has_value(), "Chunk packet must retain its version-specific envelope.");
    const auto compressed = m1tmc::encode_compressed_packet(*encoded, 256);
    require(compressed.has_value(), "Full terrain fixture must compress using the existing codec.");
    const auto framed = m1tmc::encode_minecraft_frame(*compressed);
    require(framed.has_value(), "Compressed terrain packet must frame normally.");
    m1tmc::MinecraftFrameDecoder frames;
    for (std::size_t offset = 0; offset < framed->size(); offset += 71) {
        require(frames.append(std::span(*framed).subspan(offset, std::min(std::size_t{71}, framed->size() - offset))).has_value(),
            "Fragmented transport bytes must remain valid.");
    }
    const auto frame = frames.next_frame();
    require(frame && *frame, "A complete fragmented packet frame must be available.");
    const auto unpacked = m1tmc::decode_compressed_packet((**frame).packet_data, 256);
    require(unpacked && *unpacked == *encoded, "Forwarded compressed packet bytes must remain unchanged.");
    const auto packet = m1tmc::decode_minecraft_packet(*unpacked);
    require(packet && packet->identifier == observed.original.identifier && packet->payload == raw,
        "Packet identity and owned payload must survive normal transport decoding.");
    observed.original.payload = packet->payload;
    require(dispatcher.publish(observed), "Actual framed chunk observations must reach the existing dispatcher.");
    dispatcher.close();
    require(tracker.snapshot("world-connection")->pending_meshes == 1, "Mesh work must be deferred out of packet-record processing.");
    tracker.poll();
    auto snapshot = tracker.snapshot("world-connection");
    require(snapshot && snapshot->protocol_generation == 5 && snapshot->dimension.available && snapshot->world_name == "minecraft:overworld",
        "Reconstruction must bind the observed connection and world.");
    require(snapshot->chunks.size() == 1 && snapshot->chunks.front()->blocks == decoded->blocks && !snapshot->chunks.front()->mesh->faces.empty(),
        "Published immutable chunks must contain real decoded blocks and bounded visible faces.");
    require(snapshot->chunks.front()->mesh->faces.size() <= 32768, "Dense terrain must respect its face budget.");
    const auto retained = snapshot;
    require(snapshot->chunk(-3, 5)->loaded_sequence == 3, "A decoded column must retain its actual load observation identity.");
    tracker.record(event(protocol, "block_change", 4, update(-44, -44, 88, 0)));
    snapshot = tracker.snapshot("world-connection");
    require(snapshot->block(-44, -44, 88) == 0 && retained->block(-44, -44, 88) != 0, "Block updates must be atomic and preserve old immutable snapshots.");
    require(snapshot->chunk(-3, 5)->loaded_sequence == 3, "Block changes must not change the chunk load identity.");
    require(snapshot->chunk(-3, 5)->mesh->sequence == 3 && snapshot->chunk(-3, 5)->sequence == 4,
        "Retained geometry must identify the older block observation until the queued replacement is built.");
    require(snapshot->chunk(-3, 5)->mesh == retained->chunk(-3, 5)->mesh && snapshot->pending_meshes == 1,
        "A block update must preserve the old immutable mesh until its replacement is ready.");
    vector<byte> section;
    fixed(section, (static_cast<uint64_t>(-3) & 0x3fffff) << 42 | uint64_t{5} << 20 | (static_cast<uint64_t>(-3) & 0xfffff), 8);
    if (layout.section_trust_edges) {
        section.push_back(byte{0});
    }
    integer(section, 1);
    integer(section, (9 << 12) | (4 << 8) | (8 << 4) | 4);
    tracker.record(event(protocol, "multi_block_change", 5, section));
    require(tracker.snapshot("world-connection")->block(-44, -44, 88) == 9, "Section updates must sign-extend section Y and unpack X/Z/Y correctly.");
    tracker.record(event(protocol, "respawn", 6, respawn(source, 0, "minecraft:overworld")));
    require(tracker.snapshot("world-connection")->block(-44, -44, 88) == 9, "Same-world respawns must retain still-observed chunks.");
    vector<byte> unload;
    fixed(unload, layout.unload_z_first ? 5 : static_cast<uint64_t>(-3), 4);
    fixed(unload, layout.unload_z_first ? static_cast<uint64_t>(-3) : 5, 4);
    tracker.record(event(protocol, "unload_chunk", 7, unload));
    snapshot = tracker.snapshot("world-connection");
    require(snapshot->chunk(-3, 5)->status == WorldChunkStatus::Unloaded && !snapshot->block(-44, -44, 88),
        "Unloaded chunks must remain distinct from known air and unobserved chunks.");
    require(!snapshot->chunk(200, 200), "Unobserved space must have no fabricated chunk record.");
    tracker.record(event(protocol, "block_change", 8, update(-44, -44, 88, 1)));
    require(tracker.snapshot("world-connection")->ignored_updates == 1, "Updates to missing chunks must not create fictitious complete sections.");
    tracker.record(event(protocol, "map_chunk", 9, raw));
    require(tracker.snapshot("world-connection")->chunk(-3, 5)->loaded_sequence == 9,
        "Reloading an unloaded coordinate must create a distinct load identity even between GUI snapshots.");
    tracker.record(event(protocol, "map_chunk", 10, raw));
    require(
        tracker.snapshot("world-connection")->chunk(-3, 5)->loaded_sequence == 9, "A full replacement of a still-loaded chunk must retain its load identity.");
    auto broken = raw;
    broken.resize(raw.size() / 2);
    tracker.record(event(protocol, "map_chunk", 11, broken));
    snapshot = tracker.snapshot("world-connection");
    require(snapshot->chunk(-3, 5)->status == WorldChunkStatus::Unavailable && !snapshot->block(-44, -44, 88),
        "Malformed replacement chunks must invalidate the old evidence rather than preserve stale blocks.");
    tracker.record(event(protocol, "respawn", 12, respawn(source, 1, "minecraft:the_nether")));
    snapshot = tracker.snapshot("world-connection");
    require(snapshot->dimension.min_y == 0 && snapshot->dimension.height == 256 && snapshot->chunks.empty(),
        "Dimension transitions must discard old terrain and use the new registry bounds.");
    seed(tracker, source, "new-connection");
    require(tracker.snapshot("new-connection")->chunks.empty(), "A reconnect must not inherit another connection's chunks.");
    tracker.record_loss();
    require(tracker.snapshot("world-connection")->chunks.empty(), "Input loss must invalidate published evidence immediately, before queued work resumes.");
    tracker.record(event(protocol, "map_chunk", 13, raw, "new-connection"));
    require(tracker.snapshot("new-connection")->chunks.empty(), "Lost dimension observations must not be replaced with assumed defaults.");
    tracker.stop();
    require(!tracker.snapshot("world-connection"), "Stopping the owner must prevent stale snapshots from being reused.");
    std::cout << "PASS protocol " << protocol << ": full column, palette packing, framed compression, immutable updates, unloads and lifecycle\n";
}

void check_historical_registry_capture() {
    const auto source = fixture(764, "-registry");
    auto bytes = payload(source, "registry");
    const auto decoded = m1tmc::decode_world_registry_codec(bytes);
    require(decoded && decoded->dimensions.size() == 4 && decoded->biome_count == 64 &&
            decoded->dimensions[0].name == "minecraft:overworld" && decoded->dimensions[0].min_y == -64 && decoded->dimensions[0].height == 384 &&
            decoded->dimensions[3].name == "minecraft:the_nether" && decoded->dimensions[3].height == 256,
        "The published 1.20.2 registry capture must retain numeric IDs, names and actual vertical bounds.");
    bytes.pop_back();
    require(!m1tmc::decode_world_registry_codec(bytes), "Truncated captured registry data must not establish a world.");
    auto reordered = payload(fixture(764), "registry");
    const vector<byte> id_tag{byte{3}, byte{0}, byte{2}, byte{'i'}, byte{'d'}};
    const auto first = std::search(reordered.begin(), reordered.end(), id_tag.begin(), id_tag.end());
    require(first != reordered.end(), "The registry fixture must expose its first numeric identity.");
    const auto second = std::search(first + id_tag.size(), reordered.end(), id_tag.begin(), id_tag.end());
    require(second != reordered.end(), "The registry fixture must expose its second numeric identity.");
    second[id_tag.size() + 3] = byte{0};
    require(!m1tmc::decode_world_registry_codec(reordered), "Duplicate numeric registry IDs must be rejected atomically.");
    first[id_tag.size() + 3] = byte{1};
    const auto sorted = m1tmc::decode_world_registry_codec(reordered);
    require(sorted && sorted->dimensions[0].name == "minecraft:the_nether" && sorted->dimensions[1].name == "minecraft:overworld",
        "Explicit registry IDs must determine identity even when NBT entries arrive in another order.");
    for (int protocol : {765, 767}) {
        const auto sample = fixture(protocol);
        const auto dimensions = dimensions_from_fixture(sample);
        require(dimensions && m1tmc::decode_chunk_packet(payload(sample, "chunk"), dimensions->front(), *m1tmc::get_protocol_definition(protocol)->chunks),
            "The other releases sharing these layouts must retain their own palette bounds.");
    }
}

vector<byte> zlib_fixture(const vector<byte>& raw) {
    uLongf size = compressBound(raw.size());
    vector<byte> result(size);
    require(compress2(reinterpret_cast<Bytef*>(result.data()), &size, reinterpret_cast<const Bytef*>(raw.data()), raw.size(), Z_DEFAULT_COMPRESSION) == Z_OK,
        "Synthetic legacy chunk data must compress into a complete zlib stream.");
    result.resize(size);
    return result;
}

vector<byte> array_boundary_packet(int protocol) {
    const bool old = protocol != 47;
    vector<byte> data((old ? 4096 : 8192) * 16, byte{255});
    if (old) {
        data.insert(data.end(), 2048 * 16, byte{255});
    }
    data.insert(data.end(), 2048 * 16, byte{0x23});
    data.insert(data.end(), 2048 * 16, byte{0xef});
    if (old) {
        data.insert(data.end(), 2048 * 16, byte{255});
    }
    data.insert(data.end(), 256, byte{1});
    vector<byte> result;
    fixed(result, static_cast<uint64_t>(-2097152), 4);
    fixed(result, 2097151, 4);
    result.push_back(byte{1});
    fixed(result, 65535, 2);
    if (old) {
        fixed(result, 65535, 2);
        const auto compressed = zlib_fixture(data);
        fixed(result, compressed.size(), 4);
        result.insert(result.end(), compressed.begin(), compressed.end());
    } else {
        integer(result, data.size());
        result.insert(result.end(), data.begin(), data.end());
    }
    return result;
}

vector<byte> array_block_update(int protocol, int state) {
    if (protocol == 47) {
        return update(-44, 90, 88, state, true);
    }
    vector<byte> result;
    fixed(result, static_cast<uint64_t>(-44), 4);
    result.push_back(byte{90});
    fixed(result, 88, 4);
    integer(result, state >> 4);
    result.push_back(static_cast<byte>(state & 15));
    return result;
}

void check_array_chunk_families() {
    const auto mapping = m1tmc::builtin_block_states();
    const m1tmc::WorldDimension overworld{"", 0, 256, true, true, true};
    const m1tmc::WorldDimension nether{"", 0, 256, true, true, false};
    for (int protocol : {4, 47}) {
        const auto source = fixture(protocol);
        const auto& layout = *m1tmc::get_protocol_definition(protocol)->chunks;
        const bool old = protocol == 4;
        const auto raw = payload(source, "chunk");
        const auto decode = [&](const vector<byte>& bytes, const m1tmc::WorldChunk* previous = nullptr) {
            return m1tmc::decode_chunk_packet(bytes, overworld, layout, layout.fixed_biome_ids.size(), previous, layout.fixed_biome_ids);
        };
        const auto chunk = decode(raw);
        require(chunk.has_value(), "Array chunk must decode: " + (chunk ? std::string{} : chunk.error()));
        auto incompatible = layout;
        incompatible.sections = old ? m1tmc::ChunkSectionLayout::LegacyArrays18 : m1tmc::ChunkSectionLayout::LegacyArrays17;
        require(!m1tmc::decode_chunk_packet(raw, overworld, incompatible), "1.7 and 1.8 single-chunk layouts must not be interchangeable.");
        require(chunk->blocks.size() == 65536 && chunk->blocks[4] == 65535 && chunk->blocks[5] == 0xabc5 && !mapping->find(protocol, 65535),
            "Array chunks must retain 12-bit block IDs and four-bit metadata without truncation or fabricated names.");
        for (const auto& row : source.at("samples")) {
            require(chunk->blocks[row[1].get<int>() * 256 + row[2].get<int>() * 16 + row[0].get<int>()] == row[3].get<int>(),
                "Section planes, metadata nibbles and grouped lighting must preserve exact block ordering.");
        }
        const auto data_offset = source.at("offsets").at("data").get<std::size_t>();
        if (!old) {
            const vector<byte> words{byte{0}, byte{0}, byte{0x11}, byte{0}, byte{0x12}, byte{0}, byte{0x53}, byte{3}, byte{255}, byte{255}, byte{0xc5}, byte{0xab}};
            require(std::equal(words.begin(), words.end(), raw.begin() + data_offset),
                "Independently specified 1.8 state words must encode 1:1 as 11 00, 53:3 as 53 03 and 2748:5 as c5 ab.");
        } else {
            const auto inflated = m1tmc::decompress_zlib_payload(std::span(raw).subspan(data_offset), source.at("inflated_size").get<std::size_t>(), 196864);
            require(inflated && (*inflated)[0] == byte{0} && (*inflated)[1] == byte{1} && (*inflated)[4] == byte{255} &&
                    (*inflated)[8192] == byte{0x10} && (*inflated)[8193] == byte{0x32} && (*inflated)[8194] == byte{0x5f},
                "1.7 block bytes and low-first metadata nibbles must match the specified source values.");
        }
        const auto maximum = decode(array_boundary_packet(protocol));
        require(maximum && maximum->x == -2097152 && maximum->z == 2097151 &&
                std::ranges::all_of(maximum->blocks, [](auto state) { return state == 65535; }),
            "Maximum section/add masks and coordinate bounds must preserve the entire unsigned state range.");
        const auto partial = payload(source, "partial");
        require(!decode(partial), "Partial array packets must not fabricate a baseline.");
        const auto merged = decode(partial, &*chunk);
        require(merged && merged->blocks[16 * 256] == 17 && merged->blocks[4] == 65535 && chunk->blocks[16 * 256] == 0,
            "Partial section updates must retain omitted sections and immutable prior storage.");
        const auto low = decode(payload(source, "partial_low"), &*chunk);
        require(low && low->blocks[4] == 16 && low->blocks[5] == 16, "Replacing a section without add arrays must clear its previous high block bits.");
        for (const auto length : {std::size_t{8}, raw.size() / 2, raw.size() - 1}) {
            require(!decode(vector<byte>(raw.begin(), raw.begin() + length)), "Truncated chunk headers, zlib streams and raw arrays must be rejected.");
        }
        auto malformed = raw;
        malformed.push_back(byte{0});
        require(!decode(malformed), "Single chunks must consume exactly their packet payload.");
        malformed = raw;
        malformed[old ? 13 : 11] = byte{255};
        require(!decode(malformed), "Invalid or oversized declared data lengths must not allocate unbounded buffers.");
        vector<byte> oversized_single(raw.begin(), raw.begin() + (old ? 13 : 11));
        if (old) {
            fixed(oversized_single, 2 * 1024 * 1024 + 1, 4);
        } else {
            integer(oversized_single, 2 * 1024 * 1024 + 1);
        }
        require(!decode(oversized_single), "Oversized array declarations must be rejected before reading or allocating their data.");
        if (old) {
            malformed = raw;
            malformed[12] = byte{2};
            require(!decode(malformed), "Add masks must be a subset of the primary section mask.");
            malformed = raw;
            malformed[data_offset] = byte{0};
            require(!decode(malformed), "Invalid zlib headers must not produce terrain.");
            auto short_data = zlib_fixture(vector<byte>(1, byte{0}));
            vector<byte> wrong(raw.begin(), raw.begin() + 13);
            fixed(wrong, short_data.size(), 4);
            wrong.insert(wrong.end(), short_data.begin(), short_data.end());
            require(!decode(wrong), "A complete zlib stream with the wrong inflated length must be rejected.");
        }
        const auto dark = payload(source, "chunk_nether");
        require(m1tmc::decode_chunk_packet(dark, nether, layout).has_value() && !decode(dark),
            "Single chunk skylight must follow the observed dimension rather than guessed payload lengths.");
        for (const auto key : {"unload", "unload_biomes"}) {
            const auto unloaded = decode(payload(source, key));
            require(unloaded && unloaded->status == WorldChunkStatus::Unloaded && unloaded->blocks.empty(),
                "Both verified empty-column unload forms must remain distinct from known air.");
        }
        const auto bulk_bytes = payload(source, "bulk");
        const auto bulk = m1tmc::decode_bulk_chunk_packet(bulk_bytes, overworld, layout);
        require(!m1tmc::decode_bulk_chunk_packet(bulk_bytes, overworld, incompatible), "Bulk metadata order and compression must remain format-specific.");
        require(bulk && bulk->size() == 3 && (*bulk)[0].x == -3 && (*bulk)[0].z == 5 && (*bulk)[1].x == 7 && (*bulk)[1].z == -9 &&
                (*bulk)[2].x == -1 && (*bulk)[2].z == -1 && (*bulk)[0].blocks[4] == 65535 &&
                (*bulk)[1].blocks[240 * 256] == 574 && (*bulk)[1].blocks[0] == 0 && (*bulk)[2].status == WorldChunkStatus::Decoded &&
                std::ranges::all_of((*bulk)[2].blocks, [](auto state) { return state == 0; }),
            "Bulk metadata must retain different coordinates, section counts and boundaries; empty bulk columns are known air.");
        require(m1tmc::decode_bulk_chunk_packet(payload(source, "bulk_nether"), nether, layout).has_value(),
            "Bulk lighting flags must select the transmitted array composition.");
        auto wrong_bulk = bulk_bytes;
        const auto metadata = source.at("offsets").at("bulk_meta").get<std::size_t>();
        if (old) {
            wrong_bulk[metadata + 12 + 11] = byte{1};
        } else {
            wrong_bulk[metadata + 10 + 9] = byte{1};
        }
        require(!m1tmc::decode_bulk_chunk_packet(wrong_bulk, overworld, layout), "A malformed later entry must not shift subsequent bulk boundaries.");
        auto oversized = bulk_bytes;
        oversized[1] = byte{65};
        require(!m1tmc::decode_bulk_chunk_packet(oversized, overworld, layout), "Bulk packet counts must remain bounded.");
        auto trailing = bulk_bytes;
        trailing.push_back(byte{0});
        require(!m1tmc::decode_bulk_chunk_packet(trailing, overworld, layout) &&
                !m1tmc::decode_bulk_chunk_packet(vector<byte>(bulk_bytes.begin(), bulk_bytes.end() - 1), overworld, layout),
            "Bulk packets must reject trailing bytes and truncated metadata/data.");
        WorldTracker tracker;
        seed(tracker, source);
        tracker.record(event(protocol, "map_chunk_bulk", 3, bulk_bytes));
        const auto original = tracker.snapshot("world-connection");
        require(original->retained_chunks == 3 && original->release.empty() && original->world_name == "Dimension 0",
            "Bulk observations must use numeric dimension ownership without guessing shared-protocol releases.");
        tracker.record(event(protocol, "map_chunk", 4, partial));
        require(tracker.snapshot("world-connection")->block(-48, 16, 80) == 17 && original->block(-48, 16, 80) == 0,
            "Partial array observations must not mutate retained snapshots.");
        tracker.record(event(protocol, "block_change", 5, array_block_update(protocol, 896)));
        require(tracker.snapshot("world-connection")->block(-44, 90, 88) == 896, "Historical single updates must preserve coordinates, IDs and metadata.");
        vector<byte> updates;
        fixed(updates, static_cast<uint64_t>(-3), 4);
        fixed(updates, 5, 4);
        if (old) {
            fixed(updates, 1, 2);
            fixed(updates, 4, 4);
            fixed(updates, 0x485a, 2);
            fixed(updates, 65535, 2);
        } else {
            integer(updates, 1);
            updates.push_back(byte{0x48});
            updates.push_back(byte{90});
            integer(updates, 65535);
        }
        tracker.record(event(protocol, "multi_block_change", 6, updates));
        require(tracker.snapshot("world-connection")->block(-44, 90, 88) == 65535, "Multi-block updates must use each release's coordinate and record encoding.");
        if (old) {
            const auto fields = m1tmc::decode_packet_structure({event(protocol, "multi_block_change", 6, updates).original.identifier, updates},
                {protocol, m1tmc::ProtocolState::Play, m1tmc::PacketDirection::ServerToClient});
            require(fields.status == m1tmc::StructuredDecodeStatus::Complete, "Corrected 1.7 inspection schemas must consume the verified multi-block record: " + fields.message);
        }
        m1tmc::WorldBlockQuery query;
        query.position = {{-47, 0, 80}};
        query.name = "stone";
        query.properties["metadata"] = "1";
        const auto matches = m1tmc::search_world_blocks(tracker.snapshot("world-connection"), mapping, query);
        require(matches.chunks.front()->count == 1, "Array observations must support exact legacy name and metadata searches.");
        query.name.clear();
        query.properties.clear();
        query.state = 65535;
        query.position = {{-44, 0, 80}};
        const auto numeric = m1tmc::search_world_blocks(tracker.snapshot("world-connection"), mapping, query);
        require(numeric.chunks.front()->count == 1, "Unknown extended states must remain searchable by their full unsigned wire value.");
        const auto region = m1tmc::summarize_world_region(tracker.snapshot("world-connection"), {{-47, 0, 80}, {-43, 0, 80}});
        require(region.known == 5 && region.states.at(17) == 1 && region.states.at(18) == 1 && region.states.at(65535) == 1 && region.states.at(0xabc5) == 1,
            "Region counts must preserve high block IDs and distinct metadata values.");
        tracker.record(event(protocol, "map_chunk", 7, raw));
        require(tracker.snapshot("world-connection")->block(-44, 90, 88) == 0, "Full array replacements must clear omitted sections.");
        tracker.record(event(protocol, "respawn", 8, payload(source, "respawn_overworld")));
        require(tracker.snapshot("world-connection")->retained_chunks == 3, "Same-dimension respawns must preserve compatible ownership.");
        tracker.record(event(protocol, "map_chunk", 9, payload(source, "unload")));
        require(tracker.snapshot("world-connection")->server_unloads == 1 && !tracker.snapshot("world-connection")->block(-47, 0, 80),
            "Empty single chunks must unload the coordinate without becoming known air.");
        for (const auto key : {"respawn_nether", "respawn_end"}) {
            tracker.record(event(protocol, "respawn", 10, payload(source, key)));
            require(tracker.snapshot("world-connection")->chunks.empty() && tracker.snapshot("world-connection")->dimension.skylight == false,
                "Historical dimension travel must invalidate old chunks and select the correct skylight environment.");
            tracker.record(event(protocol, "map_chunk_bulk", 11, payload(source, "bulk_nether")));
            require(tracker.snapshot("world-connection")->retained_chunks == 3, "Nether and End bulk terrain must decode without Overworld arrays.");
        }
        const auto before_error = tracker.snapshot("world-connection");
        tracker.record(event(protocol, "map_chunk_bulk", 12, wrong_bulk));
        require(tracker.snapshot("world-connection")->chunks.empty() && tracker.snapshot("world-connection")->rejected == 1 && before_error->retained_chunks == 3,
            "Malformed bulk data must invalidate live evidence atomically without publishing its valid prefix or mutating retained snapshots.");
        seed(tracker, source, "array-reconnect");
        tracker.record(event(protocol, "map_chunk", 3, raw, "array-reconnect"));
        auto generation = event(protocol, "map_chunk_bulk", 4, bulk_bytes, "array-reconnect");
        ++*generation.protocol_generation;
        tracker.record(generation);
        require(tracker.snapshot("array-reconnect")->chunks.empty(), "New protocol generations cannot inherit historical dimension ownership.");
        tracker.record_loss();
        require(tracker.snapshot("world-connection")->chunks.empty() && original->retained_chunks == 3, "Observation loss must invalidate current array terrain.");
        std::cout << "PASS array family " << protocol << ": single/bulk arrays, high IDs, compression and lifecycle\n";
    }
    const auto source = fixture(5);
    WorldTracker protocol5;
    seed(protocol5, source);
    protocol5.record(event(5, "map_chunk_bulk", 3, payload(source, "bulk")));
    require(protocol5.snapshot("world-connection")->retained_chunks == 3 && mapping->states(4) == mapping->states(5),
        "Verified protocol 4/5 array and registry equivalence must share the implementation and mapping storage.");
    require(mapping->states(4)->size() == 2816 && mapping->states(47)->size() == 3168 &&
            !mapping->find(4, 197 << 4) && mapping->find(47, 197 << 4)->name == "minecraft:dark_oak_door",
        "1.7 and 1.8 names must retain their exact release registry bounds.");
    require(!mapping->find(4, 165 << 4) && mapping->find(47, 165 << 4)->name == "minecraft:slime" &&
            !mapping->find(4, 5 << 4) && !mapping->find(4, 175 << 4),
        "1.7-only mapping gaps must not acquire newer names or unverified source aliases.");
}

void check_pre_registry_chunk_families() {
    const auto mapping = m1tmc::builtin_block_states();
    require(mapping != nullptr, "The expanded flattened state catalog must fit its existing bounded loader.");
    for (int protocol : {107, 110, 340, 393, 477, 573}) {
        const auto source = fixture(protocol);
        const auto& layout = *m1tmc::get_protocol_definition(protocol)->chunks;
        const bool legacy = layout.sections == m1tmc::ChunkSectionLayout::LegacyEmbeddedLight;
        const bool embedded = layout.sections == m1tmc::ChunkSectionLayout::FlattenedEmbeddedLight || legacy;
        const m1tmc::WorldDimension overworld{"", 0, 256, true, true, true};
        const m1tmc::WorldDimension nether{"", 0, 256, true, true, false};
        const auto raw = payload(source, "chunk");
        const auto decode = [&](const vector<byte>& bytes, const m1tmc::WorldChunk* previous = nullptr) {
            return m1tmc::decode_chunk_packet(bytes, overworld, layout, layout.fixed_biome_ids.size(), previous, layout.fixed_biome_ids);
        };
        const auto column = decode(raw);
        require(column.has_value(), "Flattened chunk must decode: " + (column ? std::string{} : column.error()));
        require(column->blocks.size() == 65536 && column->blocks[100 * 256] == 0,
            "A complete masked column must identify omitted sections as air.");
        for (const auto& row : source.at("samples")) {
            const auto offset = row[1].get<int>() * 256 + row[2].get<int>() * 16 + row[0].get<int>();
            require(column->blocks[offset] == row[3].get<int>(), "Direct 13/14-bit and indirect 5/7-bit values must survive long-boundary crossings.");
        }
        const auto count = std::ranges::count_if(column->blocks, [&](auto state) { return !m1tmc::world_air(state, layout); });
        require(count == source.at("non_air").get<std::int64_t>(), "Flattened air identities and section ordering must preserve non-air totals.");
        auto wrong = layout;
        wrong.spanning = false;
        require(!m1tmc::decode_chunk_packet(raw, overworld, wrong, layout.fixed_biome_ids.size(), nullptr, layout.fixed_biome_ids),
            "Spanning palettes and heightmaps must reject the later padded-long layout.");
        for (const auto length : {std::size_t{8}, raw.size() / 2, raw.size() - 1}) {
            require(!decode(vector<byte>(raw.begin(), raw.begin() + length)), "Incomplete historical data must not fabricate terrain.");
        }
        auto malformed = raw;
        malformed.push_back(byte{0});
        require(!decode(malformed), "Flattened chunks must reject trailing bytes.");
        malformed = raw;
        malformed[11] = byte{127};
        require(!decode(malformed), "Primary section masks must fit the fixed vertical format.");
        malformed = raw;
        const auto biome = source.at("offsets").at("biomes").get<std::size_t>();
        malformed.at(biome + (legacy ? 0 : 3)) = byte{70};
        require(!decode(malformed), "2D and 3D biome IDs must belong to the verified historical registry.");
        const auto first = source.at("offsets").at("sections").at(0).get<std::size_t>() + (embedded ? 0 : 2);
        malformed = raw;
        malformed.at(first) = byte{0};
        require(!decode(malformed), "Flattened sections cannot use modern single-valued containers.");
        malformed = raw;
        malformed.at(first + (legacy ? 2 : 1)) |= byte{1};
        require(!decode(malformed), "Packed lengths must equal the historical spanning-long count.");
        malformed = raw;
        if (legacy) {
            malformed.at(first) = byte{14};
            require(!decode(malformed), "Legacy direct palettes must use their verified 13-bit representation.");
            malformed = raw;
            malformed.at(first + 1) = byte{1};
            require(!decode(malformed), "Legacy direct palettes must include an empty palette table.");
            wrong = layout;
            wrong.block_entity_array = !wrong.block_entity_array;
            require(!m1tmc::decode_chunk_packet(raw, overworld, wrong, layout.fixed_biome_ids.size(), nullptr, layout.fixed_biome_ids),
                "Block-entity arrays must not be assumed before 1.9.3 or omitted afterward.");
            require(column->blocks[4] == 8191 && !mapping->find(protocol, 8191),
                "Unmapped wire values must remain exact numeric observations without fabricated named identities.");
        } else {
            malformed.at(first + 9) |= byte{63};
            malformed.at(first + 10) = byte{255};
            require(!decode(malformed), "Direct states must stay within the exact release registry.");
        }
        const auto second = source.at("offsets").at("sections").at(1).get<std::size_t>() + (embedded ? 0 : 2);
        malformed = raw;
        malformed.at(second + (legacy ? 43 : 28)) |= byte{31};
        require(!decode(malformed), "Indirect palettes must reject indices outside the transmitted palette.");
        if (!embedded) {
            malformed = raw;
            const auto height_word = source.at("offsets").at("heightmap").get<std::size_t>() + 24;
            malformed.at(height_word + 6) |= byte{1};
            malformed.at(height_word + 7) = byte{255};
            require(!decode(malformed), "Spanning heightmap values must fit the historical world height.");
            malformed = raw;
            const auto section = source.at("offsets").at("sections").at(0).get<std::size_t>();
            malformed.at(section) = byte{0};
            malformed.at(section + 1) = byte{0};
            require(!decode(malformed), "The introduced non-air counts must agree with decoded palettes.");
            const auto light = payload(source, "light");
            require(m1tmc::validate_world_light_packet(light, overworld, layout).has_value(), "1.14/1.15 lights omit the later trust flag.");
            require(!m1tmc::validate_world_light_packet(std::span(light).first(light.size() - 1), overworld, layout), "Incomplete separate light arrays must be rejected.");
            auto overlap = light;
            overlap[4] = byte{1};
            require(!m1tmc::validate_world_light_packet(overlap, overworld, layout), "Empty and populated historical light masks must not overlap.");
        } else {
            const auto dark = payload(source, "chunk_nether");
            require(m1tmc::decode_chunk_packet(dark, nether, layout, layout.fixed_biome_ids.size(), nullptr, layout.fixed_biome_ids).has_value(),
                "1.13 Nether sections contain block light and omit sky light.");
            require(!decode(dark) && !m1tmc::decode_chunk_packet(raw, nether, layout, layout.fixed_biome_ids.size(), nullptr, layout.fixed_biome_ids),
                "Embedded skylight composition must follow the observed dimension and consume exactly the section buffer.");
            auto missing = overworld;
            missing.skylight.reset();
            require(!m1tmc::decode_chunk_packet(raw, missing, layout, layout.fixed_biome_ids.size(), nullptr, layout.fixed_biome_ids),
                "An unknown lighting environment must not be guessed from packet length.");
        }
        const auto partial = payload(source, "partial");
        require(!decode(partial), "Partial flattened sections require a complete observed baseline.");
        const auto merged = decode(partial, &*column);
        const auto partial_state = legacy ? 17 : 9;
        require(merged && merged->blocks[16 * 256] == partial_state && merged->blocks[0] == column->blocks[0] && merged->blocks[40 * 256] == column->blocks[40 * 256],
            "Partial chunks must merge only the included sections.");
        WorldTracker tracker;
        tracker.record(registry(protocol, {}));
        require(!tracker.snapshot("world-connection"), "Numeric-dimension releases must ignore fabricated Configuration registry packets.");
        seed(tracker, source);
        tracker.record(event(protocol, "map_chunk", 3, raw));
        const auto original = tracker.snapshot("world-connection");
        const auto releases = m1tmc::get_protocol_definition(protocol)->minecraft_releases;
        require(original->retained_chunks == 1 && original->world_name == "Dimension 0" && original->dimension.name.empty() &&
                original->dimension.min_y == 0 && original->dimension.height == 256 && original->release == (releases.size() == 1 ? releases.front() : ""),
            "Historical Join Game must preserve numeric identity without inventing registry type keys or world names.");
        if (legacy) {
            auto login = payload(source, "login");
            const auto dimension_width = protocol == 107 ? 1 : 4;
            std::fill(login.begin() + 5, login.begin() + 5 + dimension_width, byte{255});
            WorldTracker initial_nether;
            initial_nether.record(event(protocol, "login", 2, login));
            initial_nether.record(event(protocol, "map_chunk", 3, payload(source, "chunk_nether")));
            const auto observed = initial_nether.snapshot("world-connection");
            require(observed->world_name == "Dimension -1" && observed->dimension.skylight == false && observed->retained_chunks == 1,
                "Initial Nether joins must decode signed byte and i32 dimensions without assuming Overworld skylight.");
        }
        tracker.record(event(protocol, "map_chunk", 4, partial));
        require(tracker.snapshot("world-connection")->block(-48, 16, 80) == partial_state && original->block(-48, 16, 80) != partial_state &&
                tracker.snapshot("world-connection")->chunk(-3, 5)->loaded_sequence == 3,
            "Partial updates must preserve published snapshots and column load ownership.");
        const auto* states = mapping->states(protocol);
        const auto ore = std::find_if(states->begin(), states->end(), [](const auto& state) { return state.name == "minecraft:diamond_ore"; });
        require(ore != states->end(), "Historical ore must have an exact release-specific state identity.");
        const auto ore_id = static_cast<int>(ore - states->begin());
        tracker.record(event(protocol, "block_change", 5, update(-44, 90, 88, ore_id, embedded)));
        require(tracker.snapshot("world-connection")->block(-44, 90, 88) == ore_id, "Single-block positions must honor the 1.14 packing change.");
        m1tmc::WorldBlockQuery query;
        query.position = {{-44, 90, 88}};
        query.name = "diamond_ore";
        if (legacy) {
            query.properties["metadata"] = "0";
        }
        const auto matches = m1tmc::search_world_blocks(tracker.snapshot("world-connection"), mapping, query);
        require(matches.chunks.size() == 1 && matches.chunks.front()->count == 1, "Observed flattened states must be searchable by name.");
        const auto region = m1tmc::summarize_world_region(tracker.snapshot("world-connection"), {{-44, 90, 88}, {-44, 90, 88}});
        require(region.known == 1 && region.states.at(ore_id) == 1, "Historical region statistics must preserve exact numeric state identity.");
        vector<byte> updates;
        fixed(updates, static_cast<uint64_t>(-3), 4);
        fixed(updates, 5, 4);
        integer(updates, 1);
        updates.push_back(byte{0x48});
        updates.push_back(byte{90});
        integer(updates, legacy ? 16 : 1);
        tracker.record(event(protocol, "multi_block_change", 6, updates));
        require(tracker.snapshot("world-connection")->block(-44, 90, 88) == (legacy ? 16 : 1), "Historical multi-block records must use column-relative coordinates.");
        tracker.record(event(protocol, "map_chunk", 7, raw));
        require(tracker.snapshot("world-connection")->block(-44, 90, 88) == 0, "Full chunk replacements must clear omitted sections.");
        tracker.record(event(protocol, "respawn", 8, payload(source, "respawn_overworld")));
        require(tracker.snapshot("world-connection")->retained_chunks == 1, "Same-dimension historical respawns must retain compatible terrain.");
        for (const auto& [key, identity] : {std::pair{"respawn_nether", "Dimension -1"}, {"respawn_end", "Dimension 1"}}) {
            tracker.record(event(protocol, "respawn", 9, payload(source, key)));
            require(tracker.snapshot("world-connection")->chunks.empty() && tracker.snapshot("world-connection")->world_name == identity &&
                    tracker.snapshot("world-connection")->dimension.skylight == false,
                "Numeric dimension travel must invalidate old terrain and establish the correct lighting environment.");
            tracker.record(event(protocol, "map_chunk", 10, payload(source, embedded ? "chunk_nether" : "chunk")));
            require(tracker.snapshot("world-connection")->retained_chunks == 1, "Nether and End chunks must decode without Overworld lighting assumptions.");
        }
        unload(tracker, protocol, -3, 5);
        require(!tracker.snapshot("world-connection")->block(-44, 90, 88), "Historical unloads must remove block evidence.");
        auto unknown = payload(source, "respawn_overworld");
        unknown[3] = byte{2};
        tracker.record(event(protocol, "respawn", 11, unknown));
        require(!tracker.snapshot("world-connection")->dimension.available, "Unrecognized numeric dimensions must remain unavailable.");
        seed(tracker, source, "flattened-reconnect");
        require(tracker.snapshot("flattened-reconnect")->chunks.empty(), "Reconnects must not inherit previous historical columns.");
        tracker.record(event(protocol, "map_chunk", 3, raw, "flattened-reconnect"));
        auto generation = event(protocol, "map_chunk", 4, raw, "flattened-reconnect");
        ++*generation.protocol_generation;
        tracker.record(generation);
        require(tracker.snapshot("flattened-reconnect")->chunks.empty(), "Protocol generations must not inherit historical dimension ownership.");
        auto incomplete = payload(source, "login");
        incomplete.pop_back();
        tracker.record(event(protocol, "login", 5, incomplete, "flattened-reconnect"));
        require(!tracker.snapshot("flattened-reconnect")->dimension.available, "An incomplete Join Game must not install guessed dimension bounds.");
        tracker.record_loss();
        require(tracker.snapshot("world-connection")->chunks.empty() && original->retained_chunks == 1,
            "Observation loss must invalidate current data without mutating retained snapshots.");
        std::cout << "PASS pre-registry family " << protocol << ": spanning palettes, biomes, lighting, dimensions and lifecycle\n";
    }
    for (int protocol : {108, 109, 210, 315, 316, 335, 338, 401, 404, 480, 485, 490, 498, 575, 578}) {
        const auto source = fixture(protocol);
        WorldTracker tracker;
        seed(tracker, source);
        tracker.record(event(protocol, "map_chunk", 3, payload(source, "chunk")));
        require(tracker.snapshot("world-connection")->retained_chunks == 1 && mapping->states(protocol),
            "Every registered flattened release must select a verified layout and exact state table.");
    }
    require(mapping->states(401) == mapping->states(404) && mapping->states(393) != mapping->states(401) &&
            mapping->find(393, 1126)->properties.empty() && mapping->find(401, 1127)->properties.at("unstable") == "false" &&
            mapping->find(401, 8460)->name == "minecraft:dead_tube_coral" && mapping->find(393, 8460)->name != "minecraft:dead_tube_coral",
        "1.13.1 must preserve the added TNT/coral states rather than borrow the incorrect upstream 1.13 alias.");
}

void check_legacy_numeric_identities() {
    const auto mapping = m1tmc::builtin_block_states();
    for (int protocol : {107, 108, 109, 110, 210, 315, 316, 335, 338, 340}) {
        const auto& layout = *m1tmc::get_protocol_definition(protocol)->chunks;
        require(mapping->states(protocol) && mapping->states(protocol)->size() == 4096 && layout.maximum_state == 8191,
            "Legacy named prefixes and the full 13-bit wire range must remain distinct.");
        const auto* granite = mapping->find(protocol, 17);
        const auto* diorite = mapping->find(protocol, 19);
        require(granite && diorite && granite->name == "minecraft:stone" && diorite->name == "minecraft:stone" &&
                granite->properties.at("block_id") == "1" && granite->properties.at("metadata") == "1" &&
                diorite->properties.at("metadata") == "3" && *granite != *diorite && !granite->properties.contains("variant"),
            "Metadata must distinguish raw legacy stone variants without inventing flattened names or unavailable properties.");
        require(mapping->find(protocol, 56 << 4)->name == "minecraft:diamond_ore" && !mapping->find(protocol, 8191) &&
                m1tmc::world_air(0, layout) && m1tmc::world_air(15, layout) && !m1tmc::world_air(16, layout),
            "Legacy ore, unknown raw IDs and air must retain their numeric representation.");
        require(!mapping->find(protocol, (253 << 4) | 3) && !mapping->find(protocol, 17, "1.13"),
            "Unknown registry slots and incompatible release requests must not borrow names.");
    }
    require(!mapping->find(107, 213 << 4) && mapping->find(210, 213 << 4)->name == "minecraft:magma" &&
            !mapping->find(210, 218 << 4) && mapping->find(315, 218 << 4)->name == "minecraft:observer" &&
            !mapping->find(315, 251 << 4) && mapping->find(340, (251 << 4) | 14)->name == "minecraft:concrete",
        "Each legacy registry must preserve the actual release additions.");
    require(mapping->states(107) == mapping->states(108) && mapping->states(107) == mapping->states(110) &&
            mapping->states(315) == mapping->states(316) && mapping->states(335) == mapping->states(338) && mapping->states(338) == mapping->states(340),
        "Verified equivalent legacy release identities must share their mapping storage.");
    const auto source = fixture(340);
    WorldTracker tracker;
    seed(tracker, source);
    tracker.record(event(340, "map_chunk", 3, payload(source, "chunk")));
    const auto snapshot = tracker.snapshot("world-connection");
    require(snapshot->block(-44, 0, 80) == 8191 && snapshot->block(-47, 0, 80) == 17 && snapshot->block(-46, 0, 80) == 18,
        "Published legacy observations must preserve raw unknown values and distinct metadata cells.");
    m1tmc::WorldBlockQuery query;
    query.position = {{-44, 0, 80}};
    query.state = 8191;
    auto matches = m1tmc::search_world_blocks(snapshot, mapping, query);
    require(matches.chunks.size() == 1 && matches.chunks.front()->count == 1,
        "Unknown legacy states must remain searchable by exact wire value.");
    query.name = "stone";
    matches = m1tmc::search_world_blocks(snapshot, mapping, query);
    require(matches.chunks.front()->count == 0, "Unknown legacy states must not acquire neighboring names.");
    query.state.reset();
    query.position = {{-47, 0, 80}};
    query.properties["metadata"] = "1";
    matches = m1tmc::search_world_blocks(snapshot, mapping, query);
    require(matches.chunks.front()->count == 1, "Named legacy searches must honor metadata filters.");
    query.properties["metadata"] = "2";
    matches = m1tmc::search_world_blocks(snapshot, mapping, query);
    require(matches.chunks.front()->count == 0, "Distinct metadata must not collapse into one named match.");
    const auto region = m1tmc::summarize_world_region(snapshot, {{-47, 0, 80}, {-44, 0, 80}});
    require(region.known == 4 && region.states.at(17) == 1 && region.states.at(18) == 1 && region.states.at(8191) == 1,
        "Region counts must preserve individual metadata and unknown legacy values.");

    nlohmann::json table = nlohmann::json::array();
    for (int state = 0; state < 32; ++state) {
        table.push_back({state < 16 ? "minecraft:air" : "minecraft:stone", {{"block_id", std::to_string(state >> 4)}, {"metadata", std::to_string(state & 15)}}});
    }
    table[18] = nullptr;
    nlohmann::json report{{"format", 2}, {"tables", {table}}, {"releases", {{{"protocol", 107}, {"release", "1.9"}, {"table", 0}}}}};
    auto decoded = m1tmc::decode_block_state_reports(report.dump());
    require(decoded && decoded->find(107, 17) && !decoded->find(107, 18) && !decoded->find(107, 8191),
        "An incomplete legacy name mapping must preserve explicit unknown slots.");
    report["tables"][0][17][1]["metadata"] = "2";
    require(!m1tmc::decode_block_state_reports(report.dump()), "Legacy mapping imports must reject altered numeric source identity.");
    auto modern = m1tmc::test::world::synthetic_block_reports();
    modern["tables"][0][1] = nullptr;
    require(!m1tmc::decode_block_state_reports(modern.dump()), "Sparse legacy mappings must not weaken flattened-table validation.");
}

void check_masked_chunk_families() {
    const auto mapping = m1tmc::builtin_block_states();
    for (int protocol : {735, 751, 755}) {
        const auto source = fixture(protocol);
        const auto& layout = *m1tmc::get_protocol_definition(protocol)->chunks;
        const auto registry_data = m1tmc::decode_world_registry_codec(payload(source, "registry"), true, layout.fixed_dimension_height, true,
            layout.fixed_biome_ids);
        require(registry_data && registry_data->dimensions.size() == 3 && registry_data->biome_count == (layout.fixed_biome_ids.empty() ? 3 : 79) &&
                registry_data->biome_ids.back() == 173,
            "Historical registries must preserve sparse biome IDs and transmitted dimension identities.");
        const auto raw = payload(source, "chunk");
        const auto decode = [&](const vector<byte>& bytes, const m1tmc::WorldChunk* previous = nullptr) {
            return m1tmc::decode_chunk_packet(bytes, registry_data->dimensions.front(), layout, registry_data->biome_count, previous, registry_data->biome_ids);
        };
        const auto chunk = decode(raw);
        require(chunk.has_value(), "Masked column must decode: " + (chunk ? std::string{} : chunk.error()));
        require(chunk->blocks.size() == 65536 && chunk->min_y == 0 && chunk->height == 256,
            "Historical columns must use their verified vertical format, independently of logical height.");
        for (const auto& row : source.at("samples")) {
            const auto offset = row[1].get<int>() * 256 + row[2].get<int>() * 16 + row[0].get<int>();
            require(chunk->blocks[offset] == row[3].get<int>(), "Masked sections must preserve ascending order and padded palette values.");
        }
        const auto non_air = std::ranges::count_if(chunk->blocks, [&](auto state) { return !m1tmc::world_air(state, layout); });
        require(source.at("non_air").get<std::int64_t>() == non_air,
            "Masked palettes must preserve exact non-air counts and all three air identities.");
        for (const auto length : {std::size_t{8}, raw.size() / 2, raw.size() - 1}) {
            require(!decode(vector<byte>(raw.begin(), raw.begin() + length)), "Truncated historical columns must be rejected.");
        }
        auto malformed = raw;
        malformed.push_back(byte{0});
        require(!decode(malformed), "Historical chunks must consume exactly their payload.");
        malformed = raw;
        const auto biome_offset = source.at("offsets").at("biomes").get<std::size_t>();
        malformed.at(biome_offset + (layout.sections == m1tmc::ChunkSectionLayout::MaskedFixedBiomes ? 3 : 2)) = byte{70};
        require(!decode(malformed), "Unregistered sparse biome IDs must be rejected even below the maximum ID.");
        const auto first_section = source.at("offsets").at("sections").at(0).get<std::size_t>();
        malformed = raw;
        malformed.at(first_section + 2) = byte{0};
        require(!decode(malformed), "Historical sections must reject the later single-valued palette encoding.");
        malformed = raw;
        malformed.at(first_section) = byte{0};
        malformed.at(first_section + 1) = byte{0};
        require(!decode(malformed), "Non-air counts must agree with the decoded state values.");
        malformed = raw;
        malformed.at(first_section + 3) = byte{129};
        require(!decode(malformed), "Padded word counts must match the exact palette width.");
        malformed = raw;
        malformed.at(first_section + 11) |= byte{127};
        malformed.at(first_section + 12) = byte{255};
        require(!decode(malformed), "Direct palette values outside the exact release range must be rejected.");
        const auto second_section = source.at("offsets").at("sections").at(1).get<std::size_t>();
        malformed = raw;
        malformed.at(second_section + 30) |= byte{31};
        require(!decode(malformed), "Indirect palettes must reject out-of-range packed indices.");
        malformed = raw;
        malformed.at(layout.sections == m1tmc::ChunkSectionLayout::MaskedBitSet ? 13 : layout.sections == m1tmc::ChunkSectionLayout::MaskedFixedBiomes ? 12 : 11) = byte{127};
        require(!decode(malformed), "Primary masks must not refer to sections outside dimension bounds.");
        auto wrong = layout;
        wrong.sections = m1tmc::ChunkSectionLayout::Continuous;
        require(!m1tmc::decode_chunk_packet(raw, registry_data->dimensions.front(), wrong, registry_data->biome_count),
            "Masked historical chunks must reject the incompatible 1.18 layout.");
        wrong = layout;
        wrong.sections = layout.sections == m1tmc::ChunkSectionLayout::MaskedBitSet ? m1tmc::ChunkSectionLayout::Masked : m1tmc::ChunkSectionLayout::MaskedBitSet;
        require(!m1tmc::decode_chunk_packet(raw, registry_data->dimensions.front(), wrong, registry_data->biome_count, nullptr, registry_data->biome_ids),
            "VarInt and BitSet primary masks must not be interchangeable.");
        const auto light = payload(source, "light");
        require(m1tmc::validate_world_light_packet(light, registry_data->dimensions.front(), layout).has_value(),
            "Historical light masks and their separate array encodings must validate.");
        require(!m1tmc::validate_world_light_packet(std::span(light).first(light.size() - 1), registry_data->dimensions.front(), layout),
            "Truncated separate lighting must be rejected.");
        auto extra_light = light;
        extra_light.push_back(byte{0});
        require(!m1tmc::validate_world_light_packet(extra_light, registry_data->dimensions.front(), layout), "Lighting must reject trailing bytes.");

        WorldTracker tracker;
        seed(tracker, source);
        tracker.record(event(protocol, "map_chunk", 3, raw));
        const auto original = tracker.snapshot("world-connection");
        require(original->retained_chunks == 1 && original->dimension.available && original->world_name == "minecraft:overworld",
            "Join Game must establish terrain ownership without Configuration packets.");
        tracker.record(event(protocol, "update_light", 4, light));
        require(tracker.snapshot("world-connection")->rejected == 0, "Valid separate lighting must not reject or replace terrain.");
        tracker.record(event(protocol, "update_light", 5, extra_light));
        require(tracker.snapshot("world-connection")->rejected == 1 && tracker.snapshot("world-connection")->retained_chunks == 1,
            "Malformed light data must be reported without fabricating terrain or altering decoded blocks.");
        if (source.contains("partial")) {
            const auto partial = payload(source, "partial");
            require(!decode(partial), "A partial update cannot fabricate the missing baseline column.");
            const auto merged = decode(partial, &*chunk);
            require(merged && merged->blocks[16 * 256] == 9 && merged->blocks[0] == chunk->blocks[0] && merged->blocks[40 * 256] == chunk->blocks[40 * 256],
                "Partial packets must replace only the masked sections.");
            tracker.record(event(protocol, "map_chunk", 6, partial));
            require(tracker.snapshot("world-connection")->block(-48, 16, 80) == 9 && original->block(-48, 16, 80) != 9 &&
                    tracker.snapshot("world-connection")->chunk(-3, 5)->loaded_sequence == 3,
                "Partial merges must preserve immutable snapshots and column load identity.");
        }
        const auto* states = mapping->states(protocol);
        const auto ore = std::find_if(states->begin(), states->end(), [](const auto& state) { return state.name == "minecraft:diamond_ore"; });
        require(ore != states->end(), "Historical state tables must identify diamond ore exactly.");
        const auto ore_id = static_cast<int>(ore - states->begin());
        tracker.record(event(protocol, "block_change", 7, update(-44, 90, 88, ore_id)));
        m1tmc::WorldBlockQuery query;
        query.name = "diamond_ore";
        auto matches = m1tmc::search_world_blocks(tracker.snapshot("world-connection"), mapping, query);
        require(matches.chunks.size() == 1 && matches.chunks[0]->count >= 1, "Historical block changes must be searchable by their release-specific name.");
        const auto region = m1tmc::summarize_world_region(tracker.snapshot("world-connection"), {{-44, 90, 88}, {-44, 90, 88}});
        require(region.known == 1 && region.states.at(ore_id) == 1, "Region inspection must preserve exact observed historical IDs.");
        vector<byte> multiple;
        if (layout.sections == m1tmc::ChunkSectionLayout::MaskedFixedBiomes) {
            fixed(multiple, static_cast<uint64_t>(-3), 4);
            fixed(multiple, 5, 4);
            integer(multiple, 1);
            multiple.push_back(byte{0x48});
            multiple.push_back(byte{90});
            integer(multiple, 1);
        } else {
            fixed(multiple, (static_cast<uint64_t>(-3) & 0x3fffff) << 42 | uint64_t{5} << 20 | 5, 8);
            multiple.push_back(byte{1});
            integer(multiple, 1);
            integer(multiple, (1 << 12) | (4 << 8) | (8 << 4) | 10);
        }
        tracker.record(event(protocol, "multi_block_change", 8, multiple));
        require(tracker.snapshot("world-connection")->block(-44, 90, 88) == 1, "Column and section update formats must target the correct block.");
        tracker.record(event(protocol, "map_chunk", 9, raw));
        require(tracker.snapshot("world-connection")->block(-44, 90, 88) == 0, "Full replacements must clear omitted air sections rather than retain old blocks.");
        tracker.record(event(protocol, "respawn", 10, payload(source, "respawn_overworld")));
        require(tracker.snapshot("world-connection")->retained_chunks == 1, "Same-dimension respawns must retain compatible observations.");
        tracker.record(event(protocol, "respawn", 11, payload(source, "respawn_nether")));
        require(tracker.snapshot("world-connection")->chunks.empty() && tracker.snapshot("world-connection")->dimension.height == 256,
            "Dimension travel must invalidate chunks and preserve physical height even with a 128-block logical height.");
        tracker.record(event(protocol, "respawn", 12, payload(source, "respawn_overworld")));
        tracker.record(event(protocol, "map_chunk", 13, raw));
        unload(tracker, protocol, -3, 5);
        require(!tracker.snapshot("world-connection")->block(-44, 90, 88), "Historical unloads must remove search and region evidence.");
        seed(tracker, source, "historical-reconnect");
        require(tracker.snapshot("historical-reconnect")->chunks.empty(), "Reconnects must not inherit prior columns.");
        tracker.record(event(protocol, "map_chunk", 3, raw, "historical-reconnect"));
        auto generation = event(protocol, "map_chunk", 4, raw, "historical-reconnect");
        ++*generation.protocol_generation;
        tracker.record(generation);
        require(tracker.snapshot("historical-reconnect")->chunks.empty(), "Protocol generations must not reuse historical registry ownership.");
        tracker.record_loss();
        require(tracker.snapshot("world-connection")->chunks.empty() && original->retained_chunks == 1,
            "Loss must invalidate current terrain while retained immutable snapshots remain unchanged.");

        const auto published = fixture(protocol, "-join");
        WorldTracker reference;
        reference.record(event(protocol, "login", 2, payload(published, "login")));
        const auto observed = reference.snapshot("world-connection");
        require(observed->dimension.available && observed->dimension.min_y == 0 && observed->dimension.height == 256 &&
                observed->world_name == "minecraft:overworld", "Re-encoded published Join Game data must establish actual historical dimensions.");
        reference.record(event(protocol, "map_chunk", 3, raw));
        require(reference.snapshot("world-connection")->retained_chunks == 1, "Published sparse registries must accept compatible historical chunk fixtures.");
        auto truncated_login = payload(published, "login");
        truncated_login.pop_back();
        reference.record(event(protocol, "login", 4, truncated_login));
        require(!reference.snapshot("world-connection")->dimension.available && reference.snapshot("world-connection")->chunks.empty(),
            "Malformed Join Game must not install partial registry state or preserve stale terrain.");
        std::cout << "PASS historical masked family " << protocol << ": registries, palettes, partial updates, lights and lifecycle\n";
    }
    for (int protocol : {736, 753, 754, 756}) {
        const auto source = fixture(protocol);
        WorldTracker tracker;
        seed(tracker, source);
        tracker.record(event(protocol, "map_chunk", 3, payload(source, "chunk")));
        require(tracker.snapshot("world-connection")->retained_chunks == 1, "Every registered historical release must select its verified layout and mapping.");
    }
    require(mapping->states(735)->size() == 17104 && mapping->states(736) == mapping->states(735) &&
            mapping->states(751)->size() == 17112 && mapping->states(753) == mapping->states(751) && mapping->states(754) == mapping->states(751) &&
            mapping->states(755) == mapping->states(756) && mapping->states(755) == mapping->states(757),
        "Only byte-equivalent historical state identities may share immutable tables.");
}

void check_preconfiguration_world_family() {
    for (int protocol : {757, 759, 763}) {
        const auto source = fixture(protocol);
        const auto& layout = *m1tmc::get_protocol_definition(protocol)->chunks;
        WorldTracker tracker;
        tracker.record(registry(protocol, payload(source, "registry")));
        require(!tracker.snapshot("world-connection"), "Pre-Configuration protocols must ignore fabricated Configuration registry events.");
        seed(tracker, source);
        tracker.record(event(protocol, "map_chunk", 3, payload(source, "chunk")));
        const auto original = tracker.snapshot("world-connection");
        require(original->retained_chunks == 1 && original->dimension.min_y == -64 && original->dimension.height == 384,
            "Join Game must establish the dimension and negative-Y terrain without a Configuration phase.");
        require(!layout.inline_dimension || original->dimension.name.empty(), "Inline dimension NBT must not invent a registry type name.");
        const auto& variable = source.at("variable_world");
        tracker.record(event(protocol, "login", 10, payload(variable, "login")));
        const auto changed = tracker.snapshot("world-connection");
        const int minimum = variable.at("minimum_y");
        const int height = variable.at("height");
        require(changed->chunks.empty() && changed->world > original->world && original->retained_chunks == 1 &&
                changed->dimension.min_y == minimum && changed->dimension.height == height,
            "A new Join Game registry must replace old bounds atomically and preserve immutable retained snapshots.");
        tracker.record(event(protocol, "map_chunk", 11, payload(variable, "chunk")));
        const auto terrain = tracker.snapshot("world-connection");
        require(terrain->retained_chunks == 1 && terrain->block(-48, minimum, 80).has_value() &&
                !terrain->block(-48, minimum - 1, 80) && !terrain->block(-48, minimum + height, 80),
            "Section counts and vertical indexing must follow observed variable-height bounds.");
        if (layout.inline_dimension) {
            seed(tracker, source);
            tracker.record(event(protocol, "map_chunk", 3, payload(source, "chunk")));
            auto dimension = respawn(source, 0, "minecraft:overworld");
            const vector<byte> key{byte{1}, byte{0}, byte{12}, byte{'h'}, byte{'a'}, byte{'s'}, byte{'_'}, byte{'s'}, byte{'k'}, byte{'y'}, byte{'l'}, byte{'i'}, byte{'g'}, byte{'h'}, byte{'t'}};
            const auto flag = std::search(dimension.begin(), dimension.end(), key.begin(), key.end());
            require(flag != dimension.end(), "Inline dimension fixture must transmit its skylight identity.");
            flag[key.size()] = byte{0};
            tracker.record(event(protocol, "respawn", 12, dimension));
            require(tracker.snapshot("world-connection")->chunks.empty(),
                "Changed inline dimension definitions must invalidate terrain even when names and bounds do not change.");
        }
        tracker.record_loss();
        tracker.record(event(protocol, "respawn", 13, respawn(source, 0, "minecraft:overworld")));
        require(!tracker.snapshot("world-connection")->dimension.available,
            "Respawn alone must not restore registry ownership after observation loss.");
        seed(tracker, source, "reconnected-world");
        tracker.record(event(protocol, "map_chunk", 3, payload(source, "chunk"), "reconnected-world"));
        require(tracker.snapshot("reconnected-world")->retained_chunks == 1, "A reconnect must establish fresh registry and terrain ownership.");
        auto malformed = payload(source, "login");
        malformed.pop_back();
        tracker.record(event(protocol, "login", 20, malformed, "reconnected-world"));
        require(!tracker.snapshot("reconnected-world")->dimension.available && tracker.snapshot("reconnected-world")->chunks.empty(),
            "An incomplete Join Game must invalidate the old world without installing partial registry data.");
        auto wrong = layout;
        wrong.named_nbt = false;
        require(!m1tmc::decode_chunk_packet(payload(source, "chunk"), original->dimension, wrong),
            "Named NBT chunk data must reject an incompatible anonymous-root layout.");
        wrong = layout;
        wrong.light_trust_edges = !wrong.light_trust_edges;
        require(!m1tmc::decode_chunk_packet(payload(source, "chunk"), original->dimension, wrong),
            "Chunk lighting flags cannot be borrowed across historical layout families.");
        const auto capture = fixture(protocol, "-join");
        WorldTracker captured;
        captured.record(event(protocol, "login", 2, payload(capture, "login")));
        const auto observed = captured.snapshot("world-connection");
        require(observed && observed->dimension.available && observed->dimension.min_y == -64 && observed->dimension.height == 384 &&
                observed->world_name == "minecraft:overworld", "Re-encoded published Join Game data must establish its actual observed world bounds.");
        captured.record(event(protocol, "map_chunk", 3, payload(source, "chunk")));
        require(captured.snapshot("world-connection")->retained_chunks == 1, "Published registries must accept valid compatible chunk palettes.");
    }
    for (int protocol : {758, 760, 761, 762}) {
        const auto source = fixture(protocol);
        WorldTracker tracker;
        seed(tracker, source);
        tracker.record(event(protocol, "map_chunk", 3, payload(source, "chunk")));
        require(tracker.snapshot("world-connection")->retained_chunks == 1, "Other verified releases must retain their exact registry and palette ranges.");
    }
}

void check_biome_registry_lifecycle() {
    constexpr int protocol = 775;
    const auto source = fixture(protocol);
    WorldTracker tracker;
    seed(tracker, source);
    tracker.record(event(protocol, "map_chunk", 3, payload(source, "chunk")));
    const auto original = tracker.snapshot("world-connection");
    require(original->retained_chunks == 1, "The initial observed biome registry must permit this column.");
    vector<byte> smaller;
    text(smaller, "minecraft:worldgen/biome");
    integer(smaller, 32);
    for (int index = 0; index < 32; ++index) {
        text(smaller, "minecraft:fixture_biome_" + std::to_string(index));
        smaller.push_back(byte{0});
    }
    tracker.record(registry(protocol, smaller));
    require(tracker.snapshot("world-connection")->chunks.empty() && original->retained_chunks == 1,
        "Changing registry identities must invalidate current terrain while preserving immutable published snapshots.");
    tracker.record(event(protocol, "login", 4, payload(source, "login")));
    tracker.record(event(protocol, "map_chunk", 5, payload(source, "chunk")));
    require(tracker.snapshot("world-connection")->chunk(-3, 5)->status == WorldChunkStatus::Unavailable,
        "The tracker must apply the newly observed biome bound to subsequent chunks.");
    tracker.record(event(protocol, "start_configuration", 6, {}));
    tracker.record(registry(protocol, payload(source, "registry")));
    tracker.record(event(protocol, "login", 7, payload(source, "login")));
    tracker.record(event(protocol, "map_chunk", 8, payload(source, "chunk")));
    require(tracker.snapshot("world-connection")->retained_chunks == 1,
        "Reconfiguration must clear old biome bounds when that registry has not been observed again.");
    seed(tracker, source, "new-biome-session");
    tracker.record(event(protocol, "map_chunk", 3, payload(source, "chunk"), "new-biome-session"));
    require(tracker.snapshot("new-biome-session")->retained_chunks == 1,
        "A reconnect must use its own registry state.");
}

void check_chunk_boundaries() {
    for (const int protocol : {769, 772}) {
        const auto source = fixture(protocol);
        const auto original = payload(source, "chunk");
        const auto& layout = *m1tmc::get_protocol_definition(protocol)->chunks;
        m1tmc::PacketReader reader(original);
        require(reader.read_span(8).has_value(), "Fixture must contain chunk coordinates.");
        if (layout.nbt_heightmaps) {
            const auto heightmap = m1tmc::decode_nbt_structure(reader.remaining(), {16384, 32, 4096, 2 * 1024 * 1024});
            require(reader.read_span(heightmap.consumed).has_value(), "Fixture heightmap must fit.");
        } else {
            const auto count = reader.read_varint();
            require(count.has_value(), "Fixture heightmap count must decode.");
            for (int index = 0; index < *count; ++index) {
                require(reader.read_varint().has_value(), "Heightmap kind must decode.");
                const auto words = reader.read_varint();
                require(words && reader.read_span(static_cast<std::size_t>(*words) * 8).has_value(), "Heightmap words must fit.");
            }
        }
        const auto length_offset = original.size() - reader.remaining().size();
        const auto length = reader.read_varint();
        require(length && reader.read_span(*length).has_value(), "Fixture section body must fit.");
        vector<byte> sections;
        for (int section = 0; section < 24; ++section) {
            fixed(sections, 4096, 2);
            sections.insert(sections.end(), {byte{0}, byte{1}});
            if (layout.packed_length) {
                sections.push_back(byte{0});
            }
            sections.insert(sections.end(), {byte{0}, byte{1}});
            if (layout.packed_length) {
                sections.push_back(byte{0});
            }
        }
        vector<byte> solid(original.begin(), original.begin() + length_offset);
        integer(solid, static_cast<int32_t>(sections.size()));
        solid.insert(solid.end(), sections.begin(), sections.end());
        solid.insert(solid.end(), reader.remaining().begin(), reader.remaining().end());
        WorldTracker tracker;
        seed(tracker, source);
        tracker.record(event(protocol, "map_chunk", 3, solid));
        finish_meshes(tracker);
        const auto isolated = tracker.snapshot("world-connection")->chunk(-3, 5)->mesh->faces.size();
        require(isolated == 4 * 16 * 384 + 2 * 256, "Interior block faces must be culled across vertical sections.");
        solid[3] = byte{254};
        tracker.record(event(protocol, "map_chunk", 4, solid));
        finish_meshes(tracker);
        const auto joined = tracker.snapshot("world-connection");
        require(joined->chunk(-3, 5)->mesh->faces.size() == isolated - 16 * 384 && joined->chunk(-2, 5)->mesh->faces.size() == isolated - 16 * 384,
            "Adjacent decoded chunks must remove shared faces without rebuilding unrelated chunks.");
        const auto left_mesh = joined->chunk(-3, 5)->mesh;
        const auto right_mesh = joined->chunk(-2, 5)->mesh;
        tracker.record(event(protocol, "block_change", 5, update(-33, 0, 88, 0)));
        const auto pending = tracker.snapshot("world-connection");
        require(pending->pending_meshes == 2 && pending->chunk(-3, 5)->mesh == left_mesh && pending->chunk(-2, 5)->mesh == right_mesh,
            "A shared-edge edit must preserve both old meshes until their replacements are ready.");
        finish_meshes(tracker);
        const auto opened = tracker.snapshot("world-connection");
        require(
            opened->chunk(-3, 5)->mesh->faces.size() == left_mesh->faces.size() + 5 && opened->chunk(-2, 5)->mesh->faces.size() == right_mesh->faces.size() + 1,
            "Removing a boundary block must expose the exact faces on both sides of the chunk edge.");
        tracker.record(event(protocol, "block_change", 6, update(-33, 0, 88, 1)));
        finish_meshes(tracker);
        vector<byte> unload;
        fixed(unload, 5, 4);
        fixed(unload, static_cast<uint64_t>(-2), 4);
        tracker.record(event(protocol, "unload_chunk", 5, unload));
        finish_meshes(tracker);
        require(tracker.snapshot("world-connection")->chunk(-3, 5)->mesh->faces.size() == isolated,
            "Unloading a neighbor must expose the retained chunk boundary again.");
        m1tmc::WorldTrackerLimits limits{1, 0, 2 * 1024 * 1024, 32768};
        limits.mesh_bytes = isolated * sizeof(m1tmc::WorldFace) + 2 * sizeof(m1tmc::WorldMesh);
        WorldTracker pressured(limits);
        seed(pressured, source);
        center(pressured, protocol, -3, 5);
        pressured.record(event(protocol, "map_chunk", 3, column(solid, -3, 5)));
        pressured.record(event(protocol, "map_chunk", 4, column(solid, 0, 5)));
        finish_meshes(pressured);
        require(pressured.snapshot("world-connection")->deferred_meshes == 1, "Actual mesh pressure must defer a distant loaded column.");
        auto empty = column(solid, -3, 5);
        vector<byte> encoded_size;
        integer(encoded_size, static_cast<int32_t>(sections.size()));
        const auto start = length_offset + encoded_size.size();
        for (int section = 0; section < 24; ++section) {
            const auto offset = start + section * (sections.size() / 24);
            empty[offset] = empty[offset + 1] = empty[offset + 3] = byte{0};
        }
        pressured.record(event(protocol, "map_chunk", 5, empty));
        finish_meshes(pressured);
        const auto recovered = pressured.snapshot("world-connection");
        require(recovered->deferred_meshes == 0 && recovered->chunk(-3, 5)->mesh->faces.empty() && recovered->chunk(0, 5)->mesh &&
                recovered->mesh_bytes <= limits.mesh_bytes,
            "Freed mesh storage must resume unrelated deferred work without moving the player, rebuilding blocked meshes repeatedly, or inventing air.");
    }
}

void check_large_view_coverage() {
    const auto source = fixture(772);
    const auto raw = payload(source, "chunk");
    WorldTracker tracker;
    seed(tracker, source);
    center(tracker, 772, 0, 0);
    const auto started = std::chrono::steady_clock::now();
    for (int x = -16; x <= 16; ++x) {
        for (int z = -16; z <= 16; ++z) {
            tracker.record(event(772, "map_chunk", 3 + (x + 16) * 33 + z + 16, column(raw, x, z)));
        }
    }
    const auto decoded = std::chrono::steady_clock::now();
    double maximum_poll = 0;
    for (int attempt = 0; attempt < 4096 && tracker.snapshot("world-connection")->pending_meshes; ++attempt) {
        const auto before = std::chrono::steady_clock::now();
        tracker.poll();
        maximum_poll = std::max(maximum_poll, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - before).count());
    }
    const auto view = tracker.snapshot("world-connection");
    std::size_t retained = 0;
    std::size_t meshed = 0;
    std::size_t faces = 0;
    for (const auto& chunk : view->chunks) {
        retained += chunk->status == WorldChunkStatus::Decoded;
        meshed += chunk->mesh != nullptr;
        faces += chunk->mesh ? chunk->mesh->faces.size() : 0;
    }
    std::cout << "33x33 full-column protocol fixture: " << retained << "/1089 retained, " << meshed << " meshed, " << faces << " faces, " << view->bytes
              << " block bytes, " << view->mesh_bytes << " mesh bytes; decode "
              << std::chrono::duration_cast<std::chrono::milliseconds>(decoded - started).count() << " ms, mesh "
              << std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - decoded).count() << " ms, maximum poll "
              << maximum_poll << " ms (CPU only)\n";
    require(retained == 1089 && meshed == 1089 && view->loaded_chunks == 1089 && view->pending_meshes == 0 && view->deferred_meshes == 0 &&
            view->evicted == 0 && view->not_retained == 0,
        "Every successfully decoded loaded column beyond the old count limit must eventually be retained and meshed.");
    require(view->bytes <= 1024 * 1024 * 1024 && view->mesh_bytes <= 256 * 1024 * 1024,
        "Large views must remain within explicit data and actual geometry budgets.");
    const auto untouched = view->chunk(-16, -16);
    center(tracker, 772, 16, 16);
    tracker.poll();
    require(tracker.snapshot("world-connection")->chunk(-16, -16) == untouched,
        "Camera/player priority changes must not erase distant loaded state or reconstruct valid meshes.");
    unload(tracker, 772, 16, 16);
    auto current = tracker.snapshot("world-connection");
    require(current->loaded_chunks == 1088 && current->retained_chunks == 1088 && !current->block(256, 64, 256),
        "Only an authoritative unload removes an observed loaded column.");
    tracker.record(event(772, "respawn", 5000, respawn(source, 1, "minecraft:the_nether")));
    current = tracker.snapshot("world-connection");
    require(current->chunks.empty() && current->loaded_chunks == 0, "Dimension changes must invalidate the entire large view atomically.");
}

void check_mesh_progress() {
    const auto source = fixture(772);
    const auto raw = payload(source, "chunk");
    WorldTracker tracker;
    seed(tracker, source);
    seed(tracker, source, "second-world");
    center(tracker, 772, 0, 0);
    for (int x = 0; x < 8; ++x) {
        tracker.record(event(772, "map_chunk", x + 3, column(raw, x, 0)));
    }
    tracker.record(event(772, "map_chunk", 3, raw, "second-world"));
    for (int frame = 0; frame < 64; ++frame) {
        tracker.record(event(772, "block_change", 20 + frame, update(3, -44, 8, frame % 2 ? 0 : 9)));
        tracker.poll();
    }
    const auto view = tracker.snapshot("world-connection");
    for (int x = 0; x < 8; ++x) {
        require(view->chunk(x, 0)->mesh != nullptr, "Continuous nearby changes must not starve older distant mesh jobs.");
    }
    require(tracker.snapshot("second-world")->chunk(-3, 5)->mesh != nullptr, "An active connection's mesh work must not starve another retained connection.");
}

void check_movement_retention(int protocol) {
    const auto source = fixture(protocol);
    const auto raw = payload(source, "chunk");
    WorldTracker tracker;
    seed(tracker, source);
    std::set<std::pair<int, int>> loaded;
    uint64_t sequence = 3;
    const auto started = std::chrono::steady_clock::now();
    const auto visit = [&](int player_x) {
        center(tracker, protocol, player_x, 0);
        std::set<std::pair<int, int>> next;
        for (int x = player_x - 8; x <= player_x + 8; ++x) {
            for (int z = -8; z <= 8; ++z) {
                next.emplace(x, z);
                if (!loaded.contains({x, z})) {
                    tracker.record(event(protocol, "map_chunk", sequence++, column(raw, x, z)));
                }
            }
        }
        for (const auto& coordinate : loaded) {
            if (!next.contains(coordinate)) {
                unload(tracker, protocol, coordinate.first, coordinate.second);
            }
        }
        loaded = std::move(next);
        tracker.poll();
        const auto snapshot = tracker.snapshot("world-connection");
        for (const auto& coordinate : loaded) {
            const auto chunk = snapshot->chunk(coordinate.first, coordinate.second);
            require(chunk && chunk->status == WorldChunkStatus::Decoded,
                "Every column in the observed 17 by 17 view must remain retained during movement and return visits.");
        }
        require(snapshot->evicted == 0 && snapshot->not_retained == 0, "A normal 289-column server view must not thrash when block or mesh data grows.");
        require(snapshot->bytes <= 1024 * 1024 * 1024 && snapshot->mesh_bytes <= 256 * 1024 * 1024 && snapshot->chunks.size() <= 289 + 128,
            "Raw blocks, meshes and unload records must obey independent bounds.");
    };
    for (int x = 0; x <= 12; ++x) {
        visit(x);
    }
    for (int x = 11; x >= 0; --x) {
        visit(x);
    }
    const auto snapshot = tracker.snapshot("world-connection");
    require(snapshot->decoded_chunks == 289 + 24 * 17 && snapshot->server_unloads == 24 * 17,
        "Decoded chunk packets, server unloads and actual local evictions must be separate counters.");
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count();
    std::cout << "Protocol " << protocol << ": 697 full-column fixtures, 24 chunk-boundary crossings, zero local evictions in " << elapsed
              << " ms (CPU only)\n";
}

void check_mesh_updates_and_pressure() {
    for (const int protocol : {769, 772}) {
        const auto source = fixture(protocol);
        const auto raw = payload(source, "chunk");
        WorldTracker tracker;
        seed(tracker, source);
        center(tracker, protocol, -3, 5);
        tracker.record(event(protocol, "map_chunk", 3, raw));
        tracker.record(event(protocol, "map_chunk", 4, column(raw, -2, 5)));
        finish_meshes(tracker);
        auto before = tracker.snapshot("world-connection");
        const auto neighbor = before->chunk(-2, 5)->mesh;
        for (int frame = 0; frame < 12; ++frame) {
            const auto old_mesh = before->chunk(-3, 5)->mesh;
            for (int change = 0; change < 8; ++change) {
                tracker.record(event(protocol, "block_change", 5 + frame * 8 + change, update(-44, -44, 88, change % 2 ? 0 : 9)));
                const auto changed = tracker.snapshot("world-connection");
                require(changed->chunk(-3, 5)->mesh == old_mesh && changed->chunk(-2, 5)->mesh == neighbor,
                    "Door-like repeated state changes, placement and breaking must keep both existing meshes visible while queued.");
                require(changed->pending_meshes == 1, "Interior block changes must coalesce into one rebuild without dirtying neighbors.");
            }
            const auto builds = before->mesh_rebuilds;
            tracker.poll();
            before = tracker.snapshot("world-connection");
            require(before->chunk(-3, 5)->mesh->sequence == before->chunk(-3, 5)->sequence,
                "Replacement geometry must identify the exact block observation used to build it.");
            require(before->chunk(-3, 5)->mesh != old_mesh && before->chunk(-2, 5)->mesh == neighbor && before->mesh_rebuilds == builds + 1,
                "Publishing a finished update must atomically replace only the affected mesh.");
        }
        tracker.record(event(protocol, "block_change", 200, update(-44, -44, 88, 0)));
        require(tracker.snapshot("world-connection")->pending_meshes == 0, "Identical block states must not schedule redundant mesh or GPU updates.");
        tracker.record(event(protocol, "block_change", 201, update(-33, -44, 88, 9)));
        require(tracker.snapshot("world-connection")->pending_meshes == 2, "Chunk-edge edits must invalidate both sides of a shared boundary.");
        const auto immutable = before->chunk(-3, 5)->mesh;
        tracker.poll();
        require(before->chunk(-3, 5)->mesh == immutable, "Previously published mesh evidence must remain immutable.");

        m1tmc::WorldTrackerLimits limits{1, 9, 3 * 1024 * 1024, 128};
        limits.mesh_bytes = 2 * (sizeof(m1tmc::WorldMesh) + 128 * sizeof(m1tmc::WorldFace));
        WorldTracker bounded(limits);
        seed(bounded, source);
        center(bounded, protocol, 0, 0);
        for (int x = -8; x <= 8; ++x) {
            bounded.record(event(protocol, "map_chunk", 10 + x, column(raw, x, 0)));
        }
        for (int poll = 0; poll < 12; ++poll) {
            bounded.poll();
        }
        auto snapshot = bounded.snapshot("world-connection");
        require(snapshot->retained_chunks == 9 && snapshot->resource_limited_chunks == 8 && snapshot->chunk(-4, 0) && snapshot->chunk(4, 0),
            "Local pressure must retain the nearest columns rather than arrival order.");
        require(snapshot->mesh_bytes <= limits.mesh_bytes && snapshot->mesh_rebuilds >= 2 && snapshot->deferred_meshes == 7 && snapshot->pending_meshes == 0,
            "Mesh pressure must defer distant geometry without repeated reconstruction or block eviction.");
        const auto settled_builds = snapshot->mesh_rebuilds;
        for (int poll = 0; poll < 12; ++poll) {
            bounded.poll();
        }
        require(bounded.snapshot("world-connection")->mesh_rebuilds == settled_builds,
            "Memory-limited meshes must not be rebuilt repeatedly while conditions stay unchanged.");
        const auto visible_mesh = snapshot->chunk(0, 0)->mesh;
        bounded.record(event(protocol, "block_change", 90, update(4, -44, 8, 9)));
        require(
            bounded.snapshot("world-connection")->chunk(0, 0)->mesh == visible_mesh, "Even at the geometry limit a pending block edit must keep its old mesh.");
        bounded.poll();
        snapshot = bounded.snapshot("world-connection");
        require(snapshot->chunk(0, 0)->mesh && snapshot->chunk(0, 0)->mesh != visible_mesh && snapshot->mesh_evictions == 0,
            "Rebuilding an admitted mesh must not evict other geometry merely to reserve temporary work.");
        const auto evictions = snapshot->evicted;
        for (int repeat = 0; repeat < 32; ++repeat) {
            bounded.record(event(protocol, "map_chunk", 100 + repeat, column(raw, 100, 100)));
        }
        for (int x = 100; x < 400; ++x) {
            unload(bounded, protocol, x, 100);
        }
        snapshot = bounded.snapshot("world-connection");
        require(snapshot->evicted == evictions && snapshot->not_retained >= 32 && snapshot->server_unloads == 300 && snapshot->chunks.size() <= 17 + 1 + 128,
            "Rejected distant arrivals and pruned unload records must not evict nearby blocks or inflate local eviction counts.");
        center(bounded, protocol, 4, 0);
        for (int poll = 0; poll < 12; ++poll) {
            bounded.poll();
        }
        snapshot = bounded.snapshot("world-connection");
        require(snapshot->chunk(4, 0)->mesh && snapshot->chunk(3, 0)->mesh && snapshot->evicted == evictions,
            "Changing the observed player center must move the geometry budget without discarding retained blocks.");
        require(snapshot->mesh_rebuilds > settled_builds && snapshot->mesh_evictions == 2 && snapshot->mesh_bytes <= limits.mesh_bytes,
            "A stable center must not repeatedly evict and rebuild the same geometry.");

        WorldTracker byte_bounded({1, 64, 768 * 1024, 128});
        seed(byte_bounded, source);
        center(byte_bounded, protocol, 0, 0);
        for (int x = -8; x <= 8; ++x) {
            byte_bounded.record(event(protocol, "map_chunk", 10 + x, column(raw, x, 0)));
        }
        finish_meshes(byte_bounded);
        snapshot = byte_bounded.snapshot("world-connection");
        require(snapshot->retained_chunks == 3 && snapshot->resource_limited_chunks == 14 && snapshot->bytes <= 768 * 1024 && snapshot->chunk(-1, 0) &&
                snapshot->chunk(0, 0) && snapshot->chunk(1, 0),
            "The byte budget must retain nearby raw columns independently of geometry allocation.");
        const auto builds = snapshot->mesh_rebuilds;
        for (int repeat = 0; repeat < 16; ++repeat) {
            byte_bounded.record(event(protocol, "map_chunk", 100 + repeat, column(raw, 2, 0)));
            byte_bounded.poll();
        }
        snapshot = byte_bounded.snapshot("world-connection");
        require(snapshot->pending_meshes == 0 && snapshot->mesh_rebuilds == builds,
            "Repeated unretained arrivals beside a retained column must not cause neighbor remesh thrashing.");
    }
}

void check_known_pack_dimension_bounds(int protocol) {
    const auto source = fixture(protocol);
    const auto definition = m1tmc::get_protocol_definition(protocol);
    vector<byte> omitted;
    text(omitted, "minecraft:dimension_type");
    integer(omitted, 1);
    text(omitted, "minecraft:overworld");
    omitted.push_back(byte{0});
    WorldTracker unknown;
    unknown.record(registry(protocol, omitted));
    unknown.record(event(protocol, "login", 2, payload(source, "login")));
    require(!unknown.snapshot("world-connection")->dimension.available, "Omitted dimension NBT must remain unavailable without verified pack negotiation.");
    WorldTracker known;
    vector<byte> packs;
    integer(packs, 1);
    text(packs, "minecraft");
    text(packs, "core");
    text(packs, std::string(definition->minecraft_releases.front()));
    auto offer = registry(protocol, packs);
    offer.original.identifier = *definition->chunks->known_pack_offer;
    known.record(offer);
    offer.original.context.direction = m1tmc::PacketDirection::ClientToServer;
    offer.original.identifier = *definition->chunks->known_pack_reply;
    known.record(offer);
    known.record(registry(protocol, omitted));
    known.record(event(protocol, "login", 2, payload(source, "login")));
    require(known.snapshot("world-connection")->dimension.available && !known.snapshot("world-connection")->dimension.transmitted,
        "An exact observed built-in pack agreement may resolve omitted vanilla bounds with explicit provenance.");
    require(known.snapshot("world-connection")->release == definition->minecraft_releases.front(),
        "The actual server core release must survive registry and Play transitions.");
    WorldTracker unrecognized;
    vector<byte> unknown_packs;
    integer(unknown_packs, 1);
    text(unknown_packs, "minecraft");
    text(unknown_packs, "core");
    text(unknown_packs, "1.21.unknown");
    auto unknown_offer = registry(protocol, unknown_packs);
    unknown_offer.original.identifier = *definition->chunks->known_pack_offer;
    unrecognized.record(unknown_offer);
    unrecognized.record(registry(protocol, payload(source, "registry")));
    unrecognized.record(event(protocol, "login", 2, payload(source, "login")));
    unrecognized.record(event(protocol, "map_chunk", 3, payload(source, "chunk")));
    const auto unidentified = unrecognized.snapshot("world-connection");
    require(unidentified->dimension.available && unidentified->release == "1.21.unknown" && !unidentified->chunks.empty() &&
            !m1tmc::builtin_block_states()->states(protocol, unidentified->release),
        "An unrecognized observed release must retain numeric terrain without borrowing protocol-only names.");
    unrecognized.record(event(protocol, "start_configuration", 4, {}));
    require(unrecognized.snapshot("world-connection")->release.empty() && unrecognized.snapshot("world-connection")->chunks.empty(),
        "Configuration restart must invalidate the prior release and terrain together.");
    auto invalid_registry = payload(source, "registry");
    const vector<byte> height_name{byte{3}, byte{0}, byte{6}, byte{'h'}, byte{'e'}, byte{'i'}, byte{'g'}, byte{'h'}, byte{'t'}};
    const auto height = std::search(invalid_registry.begin(), invalid_registry.end(), height_name.begin(), height_name.end());
    require(height != invalid_registry.end(), "Fixture must contain the transmitted height tag.");
    std::fill(height + height_name.size(), height + height_name.size() + 4, byte{0});
    known.record(registry(protocol, invalid_registry));
    known.record(event(protocol, "login", 2, payload(source, "login")));
    require(!known.snapshot("world-connection")->dimension.available, "Known-pack data must never override an explicitly transmitted invalid dimension.");
}

void check_chunk_and_session_retention_budgets(int protocol) {
    const auto source = fixture(protocol);
    WorldTracker bounded({1, 2, 1024 * 1024, 128});
    seed(bounded, source);
    const auto started = std::chrono::steady_clock::now();
    for (int x = 0; x < 5; ++x) {
        auto chunk = payload(source, "chunk");
        chunk[0] = chunk[1] = chunk[2] = byte{0};
        chunk[3] = static_cast<byte>(x);
        bounded.record(event(protocol, "map_chunk", x + 3, std::move(chunk)));
    }
    finish_meshes(bounded);
    const auto snapshot = bounded.snapshot("world-connection");
    require(snapshot->retained_chunks == 2 && snapshot->resource_limited_chunks == 3 && snapshot->bytes <= 1024 * 1024 && snapshot->evicted == 3,
        "Retention must obey both chunk and byte limits.");
    require(std::any_of(snapshot->chunks.begin(), snapshot->chunks.end(),
                [](const auto& chunk) { return chunk->mesh && chunk->mesh->limited && chunk->mesh->faces.size() <= 128; }),
        "Geometry truncation must be explicit while full block data remains accessible.");
    seed(bounded, source, "next-connection");
    require(!bounded.snapshot("world-connection"), "Session retention must also remain bounded.");
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count();
    std::cout << "Bounded five-column fixture preparation for protocol " << protocol << ": " << elapsed << " ms\n";
}

void check_unavailable_world_coverage() {
    WorldTracker exhausted({1, 0, 0, 128});
    const auto source = fixture(772);
    seed(exhausted, source);
    exhausted.record(event(772, "map_chunk", 3, payload(source, "chunk")));
    const auto unavailable = exhausted.snapshot("world-connection");
    require(unavailable->chunks.empty() && unavailable->bytes == 0 && unavailable->metadata_discards == 1 && unavailable->not_retained == 1,
        "Even a budget unable to retain metadata must terminate safely and explicitly report incomplete coverage counts.");
    WorldTracker unsupported;
    auto unknown = event(47, "map_chunk", 1, {});
    unknown.original.context.protocol_version = 3;
    unsupported.record(unknown);
    require(!unsupported.snapshot("world-connection"), "Unregistered protocols must not acquire terrain observations.");
}

std::shared_ptr<m1tmc::WorldSnapshot> region_snapshot() {
    auto source = std::make_shared<m1tmc::WorldSnapshot>();
    source->protocol = 769;
    auto left = std::make_shared<m1tmc::WorldChunk>();
    left->x = -1;
    left->z = -1;
    left->min_y = -64;
    left->height = 384;
    left->status = WorldChunkStatus::Decoded;
    left->blocks.resize(384 * 256, 0);
    left->blocks[255] = 1;
    auto right = std::make_shared<m1tmc::WorldChunk>(*left);
    right->x = 0;
    right->blocks[240] = 9;
    source->chunks = {left, right};
    return source;
}

void check_region_bounds_known_air_and_unload() {
    using m1tmc::WorldBlockRegion;
    using m1tmc::WorldChunk;
    auto source = region_snapshot();
    const auto left = source->chunks.front();
    const auto right = source->chunks.back();
    const WorldBlockRegion bounds{{-1, -64, -1}, {0, -63, 0}};
    auto summary = m1tmc::summarize_world_region(source, bounds);
    require(bounds.volume() == 8 && bounds.dimensions() == std::array<std::uint64_t, 3>{2, 2, 2},
        "Region dimensions must include both corners across zero and chunk boundaries.");
    require(summary.known == 4 && summary.air == 2 && summary.states.at(1) == 1 && summary.states.at(9) == 1,
        "Regions must distinguish unobserved cells from known air and count exact observed states.");
    require(bounds.contains(-0.5, -63.5, -0.5) && !bounds.contains(1, -63.5, -0.5) && !bounds.contains(0, std::numeric_limits<double>::quiet_NaN(), 0),
        "Entity inclusion must use the cuboid's inclusive block corners and exclusive outer faces.");
    auto unloaded = std::make_shared<WorldChunk>(*right);
    unloaded->status = WorldChunkStatus::Unloaded;
    source->chunks = {left, unloaded};
    summary = m1tmc::summarize_world_region(source, bounds);
    require(summary.known == 2 && summary.air == 1 && !summary.states.contains(9),
        "Server unloads must remove current region contents rather than preserve stale types.");
}

void check_sparse_region_volume_and_overflow() {
    using m1tmc::WorldBlockRegion;
    auto source = region_snapshot();
    const auto left = source->chunks.front();
    source->chunks = {left};
    const WorldBlockRegion huge{{-30000000, -64, -30000000}, {30000000, 319, 30000000}};
    const auto started = std::chrono::steady_clock::now();
    const auto summary = m1tmc::summarize_world_region(source, huge);
    require(huge.volume() && summary.known == left->blocks.size(), "Large regions must scan retained observations only, without allocating their volume.");
    std::cout << "Large sparse region: " << *huge.volume() << " cells, " << summary.known << " observed, "
              << std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count() << " ms\n";
    const WorldBlockRegion overflow{{INT32_MIN, INT32_MIN, INT32_MIN}, {INT32_MAX, INT32_MAX, INT32_MAX}};
    require(!overflow.volume(), "Extreme region volumes must not overflow their counters.");
}

void check_region_cancellation_discards_partial_counts() {
    using m1tmc::WorldBlockRegion;
    using m1tmc::WorldChunk;
    using m1tmc::WorldSnapshot;
    auto source = region_snapshot();
    const auto left = source->chunks.front();
    source->chunks = {left};
    const WorldBlockRegion huge{{-30000000, -64, -30000000}, {30000000, 319, 30000000}};
    std::stop_source stop;
    stop.request_stop();
    const auto cancelled = m1tmc::summarize_world_region(source, huge, stop.get_token());
    require(cancelled.cancelled && cancelled.known == 0 && cancelled.air == 0 && cancelled.states.empty(),
        "Cancelled region inspection must not publish partial counts.");
    const auto complete = m1tmc::summarize_world_region(source, huge);
    require(!complete.cancelled && complete.known > 256, "The fixture must contain more than one row of observed blocks.");
    unsigned checks = 0;
    const auto interrupted = m1tmc::summarize_world_region_with_cancellation(source, huge, [&] { return ++checks == 4; });
    require(checks == 4 && interrupted.cancelled && interrupted.known == 0 && interrupted.air == 0 && interrupted.states.empty(),
        "Cancellation after scanning the first row must discard every partial count.");
    require(interrupted.source == source && interrupted.region == huge, "Cancelled results must retain their source and requested region.");
    unsigned completed_checks = 0;
    m1tmc::summarize_world_region_with_cancellation(source, huge, [&] {
        ++completed_checks;
        return false;
    });
    checks = 0;
    const auto late = m1tmc::summarize_world_region_with_cancellation(source, huge, [&] { return ++checks == completed_checks; });
    require(late.cancelled && late.known == 0 && late.air == 0 && late.states.empty(),
        "Cancellation at final publication must also discard populated state counts.");
}

void check_complete_search_positions_and_bounds() {
    using m1tmc::WorldBlockRegion;
    using m1tmc::WorldChunk;
    auto source = region_snapshot();
    const auto left = source->chunks.front();
    source->chunks = {left};
    m1tmc::WorldBlockQuery query;
    query.state = 0;
    require(m1tmc::search_world_blocks(source, {}, query).chunks[0]->count == 0, "Region air inspection must not change non-air search semantics.");
    auto solid = std::make_shared<WorldChunk>(*left);
    solid->blocks.assign(solid->blocks.size(), 1);
    source->chunks = {solid};
    query.state = 1;
    const auto matches = m1tmc::search_world_blocks(source, {}, query);
    require(matches.source == source && matches.chunks[0]->count == 98304 && matches.chunks[0]->positions.size() == 98304 &&
            matches.chunks[0]->bounds == WorldBlockRegion{{-16, -64, -16}, {-1, 319, -1}},
        "Complete results must retain their source and every matching position with full bounds.");
    const auto& positions = matches.chunks[0]->positions;
    for (std::size_t index = 0; index < positions.size(); ++index) {
        const m1tmc::WorldBlockPosition expected{-16 + static_cast<int32_t>(index % 16), -64 + static_cast<int32_t>(index / 256),
            -16 + static_cast<int32_t>(index / 16 % 16)};
        require(positions[index] == expected, "Enumeration must include every exact coordinate once, ordered by Y, Z and X for progressive consumers.");
    }
}

void check_live_block_search(int protocol) {
    const auto source = fixture(protocol);
    WorldTracker tracker;
    const auto* definition = m1tmc::get_protocol_definition(protocol);
    vector<byte> packs;
    integer(packs, 1);
    text(packs, "minecraft");
    text(packs, "core");
    text(packs, std::string(definition->minecraft_releases.front()));
    if (definition->chunks->known_pack_offer) {
        auto offer = registry(protocol, packs);
        offer.original.identifier = *definition->chunks->known_pack_offer;
        tracker.record(offer);
    }
    seed(tracker, source);
    tracker.record(event(protocol, "map_chunk", 3, payload(source, "chunk")));
    const auto mapping = m1tmc::builtin_block_states();
    m1tmc::WorldBlockQuery query;
    query.name = "diamond_ore";
    auto result = m1tmc::search_world_blocks(tracker.snapshot("world-connection"), mapping, query);
    require(result.chunks.size() == 1 && result.chunks[0]->count == 0, "Initial packet fixture must contain no ore matches.");
    const auto* ore_states = mapping->states(protocol);
    const auto ore_state = std::find_if(ore_states->begin(), ore_states->end(), [](const auto& state) { return state.name == "minecraft:diamond_ore"; });
    require(ore_state != ore_states->end(), "The observed release must identify diamond ore before preparing the update fixture.");
    const auto ore = static_cast<int>(ore_state - ore_states->begin());
    tracker.record(event(protocol, "block_change", 4, update(-44, 80, 88, ore)));
    result = m1tmc::search_world_blocks(tracker.snapshot("world-connection"), mapping, query, std::make_shared<const m1tmc::WorldBlockSearch>(result));
    require(result.chunks[0]->count == 1 && result.chunks[0]->positions.front() == m1tmc::WorldBlockPosition{-44, 80, 88},
        "An actual block-change packet must add a version-correct name result.");
    tracker.record(event(protocol, "map_chunk", 5, column(payload(source, "chunk"), -2, 5)));
    tracker.record(event(protocol, "block_change", 6, update(-28, 80, 88, ore)));
    result = m1tmc::search_world_blocks(tracker.snapshot("world-connection"), mapping, query, std::make_shared<const m1tmc::WorldBlockSearch>(result));
    require(result.chunks.size() == 2 && result.chunks[0]->count == 1 && result.chunks[1]->count == 1,
        "Newly arriving chunk and block packets must extend the active search.");
    unload(tracker, protocol, -3, 5);
    result = m1tmc::search_world_blocks(tracker.snapshot("world-connection"), mapping, query, std::make_shared<const m1tmc::WorldBlockSearch>(result));
    require(result.chunks.size() == 1 && result.chunks[0]->count == 1 && result.scanned == 0,
        "Server unloads must remove matches while reusing unchanged observed columns.");
    const auto* states = mapping->states(protocol);
    const auto door = std::find_if(
        states->begin(), states->end(), [](const auto& state) { return state.name == "minecraft:oak_door" && state.properties.at("open") == "true"; });
    require(door != states->end(), "Every supported release must contain verified door properties.");
    tracker.record(event(protocol, "block_change", 10001, update(-28, 80, 88, static_cast<int>(door - states->begin()))));
    query.name = "minecraft:oak_door";
    query.properties = {{"open", "true"}};
    result = m1tmc::search_world_blocks(tracker.snapshot("world-connection"), mapping, query);
    require(result.chunks[0]->count == 1, "Door changes must be searchable by their exact observed properties.");
    tracker.record(event(protocol, "block_change", 10002, update(-28, 80, 88, 0)));
    result = m1tmc::search_world_blocks(tracker.snapshot("world-connection"), mapping, query, std::make_shared<const m1tmc::WorldBlockSearch>(result));
    require(result.chunks[0]->count == 0, "Breaking a block must remove its named search result.");
}

void check_builtin_block_catalog() {
    const auto bundled = m1tmc::builtin_block_states();
    require(bundled && bundled == m1tmc::builtin_block_states(), "The verified catalog must be available offline and shared without repeated expansion.");
    require(bundled->states(769)->size() == 27866 && bundled->states(770)->size() == 27914 && bundled->states(771)->size() == 27946 &&
            bundled->states(772)->size() == 27946,
        "Bundled mappings must cover every state of all verified terrain protocols.");
    require(bundled->find(769, 4329)->name == "minecraft:diamond_ore" && bundled->find(772, 4338)->name == "minecraft:diamond_ore" &&
            bundled->find(769, 3009)->name == "minecraft:chest" && bundled->find(772, 3018)->name == "minecraft:chest",
        "Block names must resolve using actual per-version IDs.");
    require(bundled->find(769, 4688)->name == "minecraft:oak_door" && bundled->find(769, 4688)->properties.at("open") == "false" &&
            bundled->find(772, 4697)->properties.at("open") == "false",
        "Actual door states must preserve named properties.");
    require(bundled->find(769, 4338)->name != "minecraft:diamond_ore" && !bundled->find(3, 4338) && !bundled->find(772, 65535),
        "Unsupported protocols and state IDs must never borrow another release's mapping.");
    struct MappingFixture {
        int protocol;
        int maximum;
        int ore;
        int snow;
    };
    for (const auto& item : {MappingFixture{773, 29670, 5106, 6718}, {774, 29670, 5106, 6718},
             {775, 29872, 5307, 6919}, {776, 32365, 5307, 6919}, {777, 35722, 6863, 8589}}) {
        require(bundled->states(item.protocol)->size() == static_cast<std::size_t>(item.maximum + 1) &&
                bundled->find(item.protocol, item.ore)->name == "minecraft:diamond_ore" &&
                bundled->find(item.protocol, item.snow)->properties.at("layers") == "1" &&
                bundled->find(item.protocol, item.maximum)->name == "minecraft:firefly_bush",
            "Modern mappings must preserve registry bounds, shifted identities and integer property values.");
    }
    struct HistoricalMapping {
        int protocol;
        int maximum;
        int ore;
        int snow;
        std::string_view last;
    };
    for (const auto& item : {HistoricalMapping{393, 8581, 3048, 3415, "minecraft:structure_block"},
             {401, 8598, 3049, 3416, "minecraft:structure_block"}, {404, 8598, 3049, 3416, "minecraft:structure_block"},
             {477, 11270, 3352, 3919, "minecraft:composter"}, {480, 11270, 3352, 3919, "minecraft:composter"},
             {485, 11270, 3352, 3919, "minecraft:composter"}, {490, 11270, 3352, 3919, "minecraft:composter"},
             {498, 11270, 3352, 3919, "minecraft:composter"}, {573, 11336, 3352, 3919, "minecraft:honeycomb_block"},
             {575, 11336, 3352, 3919, "minecraft:honeycomb_block"}, {578, 11336, 3352, 3919, "minecraft:honeycomb_block"},
             {735, 17103, 3354, 3921, "minecraft:quartz_bricks"},
             {736, 17103, 3354, 3921, "minecraft:quartz_bricks"}, {751, 17111, 3354, 3921, "minecraft:quartz_bricks"},
             {753, 17111, 3354, 3921, "minecraft:quartz_bricks"}, {754, 17111, 3354, 3921, "minecraft:quartz_bricks"},
             {755, 20341, 3410, 3990, "minecraft:potted_flowering_azalea_bush"}, {756, 20341, 3410, 3990, "minecraft:potted_flowering_azalea_bush"},
             {757, 20341, 3410, 3990, "minecraft:potted_flowering_azalea_bush"},
             {758, 20341, 3410, 3990, "minecraft:potted_flowering_azalea_bush"},
             {759, 21447, 3608, 4230, "minecraft:reinforced_deepslate"}, {760, 21447, 3608, 4230, "minecraft:reinforced_deepslate"},
             {761, 23231, 4222, 5606, "minecraft:reinforced_deepslate"}, {762, 23724, 4270, 5768, "minecraft:decorated_pot"},
             {763, 24134, 4274, 5772, "minecraft:decorated_pot"}, {764, 24275, 4274, 5772, "minecraft:decorated_pot"},
             {765, 26643, 4274, 5772, "minecraft:trial_spawner"}, {766, 26683, 4274, 5772, "minecraft:heavy_core"},
             {767, 26683, 4274, 5772, "minecraft:heavy_core"}, {768, 27317, 4326, 5938, "minecraft:pale_hanging_moss"}}) {
        require(bundled->states(item.protocol)->size() == static_cast<std::size_t>(item.maximum + 1) &&
                bundled->find(item.protocol, item.ore)->name == "minecraft:diamond_ore" &&
                bundled->find(item.protocol, item.snow)->properties.at("layers") == "1" &&
                bundled->find(item.protocol, item.maximum)->name == item.last,
            "Historical releases must preserve every state range and their exact names and properties.");
        const auto& layout = *m1tmc::get_protocol_definition(item.protocol)->chunks;
        require(bundled->find(item.protocol, layout.void_air)->name == "minecraft:void_air" &&
                bundled->find(item.protocol, layout.cave_air)->name == "minecraft:cave_air",
            "Air IDs must match each release's observed palette identity.");
    }
    require(bundled->states(765, "1.20.3") == bundled->states(765, "1.20.4") && bundled->states(766) == bundled->states(767),
        "Verified identical historical state tables must share immutable storage.");
    require(bundled->states(773) == bundled->states(774) && bundled->find(777, 35000) && !bundled->find(776, 35000),
        "Only equal state tables may share storage; IDs above 32767 must retain their unsigned identity.");
    require(!bundled->find(772, 9, "1.21.99") && !bundled->find(769, 9, "1.21.8"),
        "An explicit unknown or incompatible release must never fall back to protocol-only lookup.");
    require(bundled->states(771, "1.21.6") == bundled->states(772, "1.21.7") && bundled->states(772, "1.21.7") == bundled->states(772, "1.21.8"),
        "Verified equal release mappings must share a single immutable runtime table.");
}

void check_block_catalog_import_validation() {
    using m1tmc::BlockStateMapping;
    const auto bundled = m1tmc::builtin_block_states();
    auto reports = m1tmc::test::world::synthetic_block_reports();
    const auto decoded = m1tmc::decode_block_state_reports(reports.dump());
    require(decoded.has_value(), "Complete local synthetic reports must import without assuming release equivalence.");
    const auto mapping = std::make_shared<const BlockStateMapping>(*decoded);
    require(mapping->find(769, 9)->name == "minecraft:diamond_ore" && mapping->find(772, 9)->name == "minecraft:oak_door" &&
            mapping->find(772, 9)->properties.at("open") == "false",
        "Equal numeric IDs must retain their exact protocol-specific names and properties.");
    require(!mapping->find(773, 9) && !mapping->find(769, 65535), "Missing protocols and invalid state IDs must have no fallback.");
    require(reports["releases"].size() > 3 && bundled->releases.size() == 84, "The catalog must load additional releases without a fixed report count.");
    const auto shared = reports["releases"].back()["table"].get<std::size_t>();
    auto different = reports["tables"][shared];
    different[9][0] = "minecraft:different";
    reports["releases"].back()["table"] = reports["tables"].size();
    reports["tables"].push_back(std::move(different));
    auto divergent = m1tmc::decode_block_state_reports(reports.dump());
    require(divergent && !divergent->find(772, 9) && divergent->find(772, 9, "1.21.7")->name == "minecraft:oak_door" &&
            divergent->find(772, 9, "1.21.8")->name == "minecraft:different",
        "Different mappings sharing a protocol require the exact observed release.");
    reports["releases"].erase(reports["releases"].size() - 1);
    const auto missing = m1tmc::decode_block_state_reports(reports.dump());
    require(missing && !missing->find(772, 9) && missing->find(772, 9, "1.21.7") && !missing->find(772, 9, "1.21.8"),
        "A missing release must not invalidate known mappings or borrow another release's table.");
    auto metadata_only = reports;
    metadata_only["releases"].push_back({{"release", "1.21.9"}, {"protocol", 773}, {"table", 0}});
    const auto separate = m1tmc::decode_block_state_reports(metadata_only.dump());
    require(!separate, "A newly supported terrain layout must reject a mismatched block-state table size.");
    reports["releases"][0]["release"] = "1.21.99";
    require(!m1tmc::decode_block_state_reports(reports.dump()), "Unregistered release identities must be rejected.");
    reports = m1tmc::test::world::synthetic_block_reports();
    reports["releases"][0]["table"] = -1;
    require(!m1tmc::decode_block_state_reports(reports.dump()), "Invalid table references must be rejected.");
    reports["releases"][0]["table"] = 0;
    auto duplicate = reports;
    duplicate["releases"].push_back(duplicate["releases"][0]);
    require(!m1tmc::decode_block_state_reports(duplicate.dump()), "Duplicate release definitions must be rejected.");
    auto malformed = reports;
    malformed["tables"][0][9][1]["open"] = 1;
    require(!m1tmc::decode_block_state_reports(malformed.dump()), "Non-text state properties must fail without partial publication.");
    require(!m1tmc::decode_block_state_reports(std::string(64 * 1024 * 1024 + 1, ' ')), "Catalog input must obey its byte bound.");
    reports["tables"][0].erase(3);
    require(
        !m1tmc::decode_block_state_reports(reports.dump()) && !m1tmc::decode_block_state_reports("{}"), "Incomplete or malformed tables must fail atomically.");
}

void check_block_search_updates_filters_and_cancellation() {
    using m1tmc::BlockStateMapping;
    using m1tmc::WorldBlockQuery;
    using m1tmc::WorldBlockSearch;
    using m1tmc::WorldChunk;
    using m1tmc::WorldSnapshot;
    const auto reports = m1tmc::test::world::synthetic_block_reports();
    const auto decoded = m1tmc::decode_block_state_reports(reports.dump());
    require(decoded.has_value(), "The synthetic search catalog must decode before exercising query behavior.");
    const auto mapping = std::make_shared<const BlockStateMapping>(*decoded);
    auto snapshot = std::make_shared<WorldSnapshot>();
    snapshot->session = "observed-source";
    snapshot->protocol = 769;
    snapshot->world = 3;
    snapshot->world_name = "minecraft:overworld";
    snapshot->dimension = {"minecraft:overworld", -64, 384, true};
    require(m1tmc::search_world_blocks({}, {}, {}).chunks.empty() && m1tmc::search_world_blocks(snapshot, {}, {}).chunks.empty(),
        "Missing and empty observations must return no fabricated results.");
    auto left = std::make_shared<WorldChunk>();
    left->x = -1;
    left->z = -1;
    left->min_y = -64;
    left->height = 384;
    left->status = WorldChunkStatus::Decoded;
    left->sequence = 20;
    left->loaded_sequence = 19;
    left->blocks.resize(384 * 256, 0);
    left->blocks[255] = 9;
    left->blocks[256 + 255] = 10;
    auto right = std::make_shared<WorldChunk>(*left);
    right->x = 0;
    right->blocks[240] = 9;
    snapshot->chunks = {left, right};
    auto partial = std::make_shared<WorldChunk>(*left);
    partial->blocks.pop_back();
    auto unavailable = std::make_shared<WorldSnapshot>(*snapshot);
    unavailable->chunks = {partial};
    require(m1tmc::search_world_blocks(unavailable, mapping, {}).chunks.empty(),
        "Incomplete chunk arrays must not be searched as complete observations.");
    partial->status = WorldChunkStatus::ResourceLimited;
    partial->blocks = left->blocks;
    require(m1tmc::search_world_blocks(unavailable, mapping, {}).chunks.empty(),
        "Unavailable retained data must not contribute matching positions.");
    WorldBlockQuery query;
    query.name = "diamond_ore";
    auto result = m1tmc::search_world_blocks(snapshot, mapping, query);
    require(result.chunks.size() == 2 && result.chunks[0]->count == 1 && result.chunks[1]->count == 2 &&
            result.chunks[0]->positions.front() == m1tmc::WorldBlockPosition{-1, -64, -1},
        "Name search must include underground blocks and negative chunk boundaries using actual observed arrays.");
    const auto cached = std::make_shared<const WorldBlockSearch>(result);
    auto unchanged = std::make_shared<WorldSnapshot>(*snapshot);
    unchanged->revision++;
    result = m1tmc::search_world_blocks(unchanged, mapping, query, cached);
    require(result.scanned == 0 && result.chunks[0] == cached->chunks[0],
        "Mesh-only snapshots must reuse complete per-chunk results without scanning block arrays.");
    auto changed = std::make_shared<WorldChunk>(*left);
    changed->blocks[255] = 1;
    changed->sequence++;
    {
        auto chunks = unchanged->chunks.values();
        chunks[0] = changed;
        unchanged->chunks = std::move(chunks);
    }
    result = m1tmc::search_world_blocks(unchanged, mapping, query, cached);
    require(result.chunks[0]->count == 0 && result.scanned == changed->blocks.size() && result.chunks[1] == cached->chunks[1],
        "Updates must rescan only changed columns while retaining unchanged search results.");
    query = {};
    query.name = "door";
    query.properties = {{"open", "true"}};
    result = m1tmc::search_world_blocks(snapshot, mapping, query);
    require(result.chunks[0]->count == 1 && result.chunks[0]->positions[0][1] == -63,
        "Property filters must use exact observed states rather than block names alone.");
    query = {};
    query.position = m1tmc::WorldBlockPosition{0, -64, -1};
    result = m1tmc::search_world_blocks(snapshot, {}, query);
    require(result.scanned == 1 && result.chunks.size() == 1 && result.chunks[0]->count == 1,
        "Coordinate search must work without metadata and read just the observed coordinate.");
    query.position = m1tmc::WorldBlockPosition{16, -64, -1};
    require(m1tmc::search_world_blocks(snapshot, {}, query).chunks.empty(), "Unknown terrain must never be treated as matching air or blocks.");
    query = {};
    query.state = 9;
    result = m1tmc::search_world_blocks(snapshot, {}, query);
    require(result.chunks[0]->count == 1, "Exact numeric search must remain usable without name metadata.");
    query.state = 0;
    require(m1tmc::search_world_blocks(snapshot, {}, query).chunks[0]->count == 0, "Air is known but must not become a selectable non-air search result.");
    query.state = 1;
    changed->blocks.assign(384 * 256, 1);
    unchanged->chunks = {changed};
    result = m1tmc::search_world_blocks(unchanged, mapping, query);
    require(
        result.chunks[0]->count == 384 * 256 && result.chunks[0]->positions.size() == 384 * 256, "Counts and positions must enumerate all observed matches.");
    auto unloaded = std::make_shared<WorldChunk>(*changed);
    unloaded->status = WorldChunkStatus::Unloaded;
    unchanged->chunks = {unloaded};
    require(m1tmc::search_world_blocks(unchanged, mapping, query).chunks.empty(), "Unloaded columns must not contribute stale matches.");
    auto reconnected = *snapshot;
    reconnected.session = "new-connection";
    require(!m1tmc::same_world_source(*snapshot, reconnected), "Search source identity must reject reconnects.");
    reconnected = *snapshot;
    reconnected.release = "1.21.99";
    require(!m1tmc::same_world_source(*snapshot, reconnected), "Release identity changes must invalidate named search results.");
    reconnected = *snapshot;
    ++reconnected.world;
    require(!m1tmc::same_world_source(*snapshot, reconnected), "Dimension lifetimes must invalidate prior results.");
    reconnected = *snapshot;
    ++reconnected.protocol_generation;
    require(!m1tmc::same_world_source(*snapshot, reconnected), "Protocol-generation changes must invalidate search ownership.");
    auto next_source = std::make_shared<WorldSnapshot>(reconnected);
    query.name = "diamond_ore";
    query.state.reset();
    auto fresh = m1tmc::search_world_blocks(next_source, mapping, query, cached);
    require(fresh.scanned == left->blocks.size() + right->blocks.size(), "A new source must never reuse prior session/generation result caches.");
    next_source->protocol = 772;
    fresh = m1tmc::search_world_blocks(next_source, mapping, query);
    require(fresh.chunks[0]->count == 0 && fresh.chunks[1]->count == 0, "The same raw state IDs in another protocol must use that protocol's own mapping.");
    query = {};
    query.state = 1;
    std::stop_source cancellation;
    cancellation.request_stop();
    require(
        m1tmc::search_world_blocks(snapshot, mapping, query, {}, cancellation.get_token()).cancelled, "Cancelled search must not publish a completed result.");
    m1tmc::WorldChunks::Storage chunks;
    for (int x = 0; x < 300; ++x) {
        auto chunk = std::make_shared<WorldChunk>(*changed);
        chunk->x = x;
        chunks.push_back(std::move(chunk));
    }
    snapshot->chunks = std::move(chunks);
    const auto started = std::chrono::steady_clock::now();
    result = m1tmc::search_world_blocks(snapshot, {}, query);
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count();
    require(result.chunks.size() == 300 && result.scanned == 300 * 384 * 256,
        "Hundreds of columns must be scanned directly without manufacturing smaller terrain chunks.");
    for (const auto& matches : result.chunks) {
        require(matches->count == 384 * 256 && matches->positions.size() == matches->count,
            "Every chunk must enumerate all matches, including those beyond the former sample limit.");
    }
    std::cout << "Synthetic 300-column search: " << result.scanned << " states in " << elapsed << " ms\n";
    std::stop_source running;
    auto pending =
        std::async(std::launch::async, [snapshot, query, token = running.get_token()] { return m1tmc::search_world_blocks(snapshot, {}, query, {}, token); });
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    const auto stopped = std::chrono::steady_clock::now();
    running.request_stop();
    require(pending.get().cancelled, "Stopping a running large search must reject its partial result.");
    std::cout << "Cancellation response: " << std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - stopped).count()
              << " ms\n";
}

void check_search_during_world_observation() {
    const auto fixture_data = fixture(769);
    const auto raw = payload(fixture_data, "chunk");
    WorldTracker tracker;
    seed(tracker, fixture_data);
    for (int x = 0; x < 300; ++x) {
        tracker.record(event(769, "map_chunk", 3 + x, column(raw, x, 5)));
    }
    tracker.record(event(769, "block_change", 400, update(4, 80, 88, 9)));
    const auto source = tracker.snapshot("world-connection");
    m1tmc::WorldBlockQuery query;
    std::promise<void> started;
    auto ready = started.get_future();
    auto searching = std::async(std::launch::async, [source, query, signal = std::move(started)]() mutable {
        signal.set_value();
        return m1tmc::search_world_blocks(source, {}, query);
    });
    ready.wait();
    tracker.record(event(769, "block_change", 401, update(4, 80, 88, 0)));
    tracker.record(event(769, "map_chunk", 402, column(raw, 1, 5)));
    unload(tracker, 769, 2, 5);
    const auto current = tracker.snapshot("world-connection");
    require(current->block(4, 80, 88) == 0 && current->chunk(1, 5)->sequence == 402 &&
            current->chunk(1, 5)->loaded_sequence == source->chunk(1, 5)->loaded_sequence && !current->block(36, 80, 88),
        "Observation must publish block changes, replacements and removals while an immutable World search runs independently.");
    const auto previous = std::make_shared<const m1tmc::WorldBlockSearch>(searching.get());
    require(!previous->cancelled && previous->source == source && previous->source->block(4, 80, 88) == 9 && previous->chunks.size() == 300,
        "Concurrent updates must leave a complete search bound to its original observation snapshot.");
    const auto& positions = previous->chunks.front()->positions;
    require(std::find(positions.begin(), positions.end(), m1tmc::WorldBlockPosition{4, 80, 88}) != positions.end(),
        "An earlier search must enumerate the old observed state rather than mixing in newer updates.");
    const auto refreshed = m1tmc::search_world_blocks(current, {}, query, previous);
    require(refreshed.chunks.size() == 299 && refreshed.scanned == 2 * 384 * 256 && refreshed.chunks[0] != previous->chunks[0] &&
            refreshed.chunks[1] != previous->chunks[1] && refreshed.chunks[2] == previous->chunks[3],
        "Refreshing must rescan changed and replaced columns, omit removals and reuse all unaffected results.");
    for (const auto& matches : refreshed.chunks) {
        require(matches->positions.size() == matches->count, "Refresh after concurrent observation must preserve complete enumeration.");
    }
    tracker.record_loss();
    const auto lost = tracker.snapshot("world-connection");
    require(!m1tmc::same_world_source(*source, *lost) && m1tmc::search_world_blocks(lost, {}, query, previous).chunks.empty(),
        "Observation loss must invalidate old search ownership without restoring retained chunks.");
}

void check_chunk_snapshot_storage() {
    auto west = std::make_shared<m1tmc::WorldChunk>();
    west->x = -12;
    west->z = 3;
    auto east = std::make_shared<m1tmc::WorldChunk>();
    east->x = 40;
    east->z = -6;
    m1tmc::WorldSnapshot original;
    original.chunks = {east, west};
    require(original.chunk(-12, 3) == west.get() && original.chunk(40, -6) == east.get() && !original.chunk(-12, -6),
        "Immutable chunk storage must resolve exact signed coordinates independently of insertion order.");
    auto copy = original;
    require(&copy.chunks.values() == &original.chunks.values(), "Metadata copies must share the immutable chunk list.");
    copy.chunks = {east};
    require(!copy.chunk(-12, 3) && original.chunk(-12, 3) == west.get(), "Replacing a snapshot's terrain must not mutate retained historical storage.");
}

void check_geometry_boundary() {
    m1tmc::WorldChunk chunk;
    chunk.status = m1tmc::WorldChunkStatus::Decoded;
    chunk.height = 1;
    chunk.sequence = 17;
    chunk.blocks.resize(256);
    chunk.blocks[0] = 1;
    const auto& layout = *m1tmc::get_protocol_definition(772)->chunks;
    auto mesh = m1tmc::build_world_mesh(chunk, {}, layout, 3);
    require(mesh && mesh->limited && mesh->faces.size() == 3 && mesh->sequence == 17,
        "Geometry construction must retain source identity and respect its explicit face budget.");
    std::stop_source cancelled;
    cancelled.request_stop();
    require(!m1tmc::build_world_mesh(chunk, {}, layout, 100, cancelled.get_token()), "Cancelled geometry calculations must not publish a partial mesh.");
    auto neighbor = chunk;
    neighbor.blocks.assign(256, 1);
    mesh = m1tmc::build_world_mesh(chunk, {&neighbor}, layout, 100);
    require(mesh && mesh->faces.size() == 5, "A known occupied neighbor must hide the shared face.");
    neighbor.status = m1tmc::WorldChunkStatus::Unloaded;
    mesh = m1tmc::build_world_mesh(chunk, {&neighbor}, layout, 100);
    require(mesh && mesh->faces.size() == 6 && (mesh->faces.front().side & 128),
        "An unloaded neighbor must remain an uncertain boundary, not confirmed solid or known air.");
    chunk.blocks.clear();
    require(!m1tmc::build_world_mesh(chunk, {}, layout, 100), "Incomplete decoded storage must be rejected before indexing it.");
}

}

int main(int argc, char** argv) {
    try {
        if (argc == 2 && std::string_view(argv[1]) == "--coverage-only") {
            check_large_view_coverage();
            return 0;
        }
        check_world_identity_agreement();
        check_missing_world_identity();
        check_packet_routing_and_publication();
        for (int protocol : {757, 759, 763}) {
            check_full_column_decode_validation(protocol);
            check_framed_column_observations_and_lifecycle(protocol);
            check_live_block_search(protocol);
            check_block_observations(protocol);
        }
        check_array_chunk_families();
        check_pre_registry_chunk_families();
        check_legacy_numeric_identities();
        check_masked_chunk_families();
        check_preconfiguration_world_family();
        for (int protocol : {764, 766, 768}) {
            check_full_column_decode_validation(protocol);
            check_framed_column_observations_and_lifecycle(protocol);
            check_live_block_search(protocol);
        }
        for (int protocol : {773, 774, 775, 776, 777}) {
            check_full_column_decode_validation(protocol);
            check_framed_column_observations_and_lifecycle(protocol);
            check_known_pack_dimension_bounds(protocol);
            check_live_block_search(protocol);
        }
        for (int protocol : {769, 770, 771, 772}) {
            check_client_block_actions(protocol);
        }
        check_block_observations(769);
        check_block_observations(772);
        check_large_view_coverage();
        check_mesh_progress();
        check_chunk_snapshot_storage();
        check_publication_storage();
        check_geometry_boundary();
        check_region_bounds_known_air_and_unload();
        check_sparse_region_volume_and_overflow();
        check_region_cancellation_discards_partial_counts();
        check_complete_search_positions_and_bounds();
        check_builtin_block_catalog();
        check_block_catalog_import_validation();
        check_block_search_updates_filters_and_cancellation();
        check_search_during_world_observation();
        check_full_column_decode_validation(769);
        check_framed_column_observations_and_lifecycle(769);
        check_full_column_decode_validation(770);
        check_framed_column_observations_and_lifecycle(770);
        check_full_column_decode_validation(771);
        check_framed_column_observations_and_lifecycle(771);
        check_full_column_decode_validation(772);
        check_framed_column_observations_and_lifecycle(772);
        for (int protocol : {769, 770, 771, 772}) {
            check_live_block_search(protocol);
        }
        for (const int protocol : {769, 770, 771, 772}) {
            check_known_pack_dimension_bounds(protocol);
            check_chunk_and_session_retention_budgets(protocol);
        }
        check_historical_registry_capture();
        check_biome_registry_lifecycle();
        check_unavailable_world_coverage();
        check_chunk_boundaries();
        check_movement_retention(769);
        check_movement_retention(772);
        check_mesh_updates_and_pressure();
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
