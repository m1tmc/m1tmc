// SPDX-License-Identifier: MPL-2.0

#include "research/WorldTracker.hpp"
#include "WorldPacketFields.hpp"
#include "research/EntityTracker.hpp"
#include "WorldCoordinates.hpp"

#include "codec/PacketReader.hpp"
#include "protocol/StructuredPacketDecoder.hpp"
#include "protocol/play/PlayPacketName.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>

namespace m1tmc {

using std::int32_t;
using std::int64_t;
using std::make_shared;
using std::shared_ptr;
using std::size_t;
using std::string;

namespace {

std::expected<std::optional<WorldBlockAction>, string> block_action(const PlayPacketEvent& event, bool digging) {
    const auto& original = event.original;

    if (event.decode_error || original.payload.size() > 256) {
        return std::unexpected("Block action exceeds its supported layout limit");
    }

    const auto decoded = decode_packet_structure({original.identifier, original.payload}, original.context);

    if (decoded.status != StructuredDecodeStatus::Complete) {
        return std::unexpected("Block action layout is malformed or unsupported");
    }

    const auto integer = [&](const string& name) -> std::optional<int64_t> {
        const auto* item = world_detail::field(decoded.fields, name);

        return item ? item->integer : std::nullopt;
    };

    const auto status = digging ? integer("status") : std::optional<int64_t>{0};

    if (!status) {
        return std::unexpected("Block action status is unavailable");
    }

    if (digging && (*status < 0 || *status > 2)) {
        return std::optional<WorldBlockAction>{};
    }

    const auto* location = world_detail::field(decoded.fields, "location");
    const auto face = integer(digging ? "face" : "direction");
    const auto sequence = integer("sequence");

    if (
        !location ||
        !face ||
        *face < 0 ||
        *face > 5 ||
        (sequence && *sequence < 0)
    ) {
        return std::unexpected("Block action target, face or sequence is unavailable");
    }

    WorldBlockAction action;
    action.kind = digging ? "dig" : "interact";
    action.details["face"] = *face;
    if (sequence) {
        action.details["actionSequence"] = *sequence;
    }

    for (size_t axis = 0; axis < 3; ++axis) {
        const auto* coordinate = world_detail::field(location->children, string(1, "xyz"[axis]));

        if (
            !coordinate ||
            !coordinate->integer ||
            *coordinate->integer < std::numeric_limits<int32_t>::min() ||
            *coordinate->integer > std::numeric_limits<int32_t>::max()
        ) {
            return std::unexpected("Block target coordinates are unavailable");
        }

        action.position[axis] = static_cast<int32_t>(*coordinate->integer);
    }

    if (digging) {
        const string phases[]{"start", "cancel", "finish"};
        action.phase = phases[*status];
        action.details["status"] = *status;
    } else {
        if (const auto hand = integer("hand")) {
            if (*hand != 0 && *hand != 1) {
                return std::unexpected("Invalid block interaction hand");
            }

            action.details["hand"] = *hand;
            action.details["handName"] = *hand == 0 ? "main_hand" : "off_hand";
        }

        for (const auto* name : {"cursorX", "cursorY", "cursorZ"}) {
            const auto* value = world_detail::field(decoded.fields, name);

            if (value && value->encoding && value->encoding->kind == "i8" && value->integer) {
                action.details["cursorBytes"].push_back(*value->integer);
                continue;
            }

            if (!value || !value->encoding || value->encoding->kind != "f32") {
                return std::unexpected("Block hit location is unavailable");
            }

            const auto number = nlohmann::json::parse(value->value, nullptr, false);

            if (!number.is_number() || !std::isfinite(number.get<double>())) {
                return std::unexpected("Block hit location must be finite");
            }

            action.details["hitLocation"].push_back(number);
        }

        for (const auto* name : {"insideBlock", "worldBorderHit"}) {
            const auto* value = world_detail::field(decoded.fields, name);

            if (!value) {
                continue;
            }

            if (!value->encoding || value->encoding->kind != "bool" || !value->integer) {
                return std::unexpected("Block interaction flags are unavailable");
            }

            action.details[name] = *value->integer != 0;
        }
    }

    return action;
}

std::optional<std::pair<int32_t, int32_t>> horizontal(std::span<const std::byte> bytes) {
    if (bytes.size() < 8) {
        return {};
    }

    std::uint32_t x = 0;
    std::uint32_t z = 0;

    for (size_t index = 0; index < 4; ++index) {
        x = (x << 8) | std::to_integer<unsigned int>(bytes[index]);
        z = (z << 8) | std::to_integer<unsigned int>(bytes[index + 4]);
    }

    const auto decoded_x = std::bit_cast<int32_t>(x);
    const auto decoded_z = std::bit_cast<int32_t>(z);

    if (
        decoded_x < -2097152 ||
        decoded_x > 2097151 ||
        decoded_z < -2097152 ||
        decoded_z > 2097151
    ) {
        return {};
    }

    return std::pair{decoded_x, decoded_z};
}

}

WorldTracker::WorldTracker(WorldTrackerLimits configured, Observer observer) : limits(configured), observer(std::move(observer)) {
    limits.sessions = std::min(limits.sessions, size_t{2});
    limits.bytes = std::min(limits.bytes, size_t{1024 * 1024 * 1024});
    limits.mesh_bytes = std::min(limits.mesh_bytes, size_t{256 * 1024 * 1024});
    limits.faces_per_chunk = std::min(limits.faces_per_chunk, size_t{32768});
}

void WorldTracker::record(const PlayPacketEvent& event) {
    if (cancellation.stop_requested()) {
        return;
    }

    if (event.dropped_events_before) {
        record_loss();
    }

    apply_loss();

    const auto& packet = event.original;
    const bool configuration = packet.context.state == ProtocolState::Configuration;

    if (
        event.origin != PlayPacketOrigin::Received ||
        event.injected ||
        event.delivery ||
        event.interception ||
        event.replay_of ||
        event.draft_id ||
        event.session_id.empty() ||
        (!configuration && packet.context.state != ProtocolState::Play) ||
        limits.sessions == 0
    ) {
        return;
    }

    const auto name = configuration ? std::nullopt : get_play_packet_name(packet.identifier, packet.context);
    auto session = states.find(event.session_id);

    if (session != states.end()) {
        const auto& view = session->second.view;
        if (
            (event.protocol_generation && *event.protocol_generation < view.protocol_generation) ||
            (!configuration && event.sequence && event.sequence < view.dimension_sequence)
        ) {
            return;
        }
    }

    if (session != states.end() && session->second.interrupted_dimension) {
        auto& state = session->second;

        if (
            event.protocol_generation != state.view.protocol_generation ||
            configuration ||
            name == "login" ||
            name == "respawn" ||
            name == "start_configuration"
        ) {
            reset(state, "Observation continuity changed; waiting for fresh world identity", true);
            publish(state);
        } else if (event.entities && event.entities->world_sequence == state.view.dimension_sequence && event.entities->dimension == state.view.world_name) {
            state.view.dimension = *state.interrupted_dimension;
            state.interrupted_dimension.reset();
            state.view.message = "Observation continuity confirmed; waiting for fresh chunks";
            publish(state);
        }
    }

    const auto* protocol = get_protocol_definition(packet.context.protocol_version);

    if (!protocol) {
        return;
    }

    const auto& layout = protocol->chunks;
    const bool from_server = packet.context.direction == PacketDirection::ServerToClient;
    bool known_packs = false;

    if (configuration) {
        if (!layout || layout->login_registry || layout->numeric_dimension) {
            return;
        }

        known_packs = packet.identifier == (from_server ? layout->known_pack_offer : layout->known_pack_reply);
        const bool registry = from_server && packet.identifier == layout->registry_data;

        if (!known_packs && !registry) {
            return;
        }
    } else if (from_server) {
        if (
            name != "login" &&
            name != "respawn" &&
            name != "start_configuration" &&
            name != "update_view_position" &&
            name != "map_chunk" &&
            name != "map_chunk_bulk" &&
            name != "unload_chunk" &&
            name != "block_change" &&
            name != "multi_block_change" &&
            name != "update_light" &&
            name != "chunk_biomes" &&
            name != "tile_entity_data"
        ) {
            return;
        }
    } else if (!observer || (name != "block_place" && name != "block_dig")) {
        return;
    }

    if (session == states.end()) {
        if (states.size() == limits.sessions) {
            const auto oldest = std::min_element(states.begin(), states.end(), [](const auto& left, const auto& right) { return left.second.touched < right.second.touched; });

            {
                std::lock_guard lock(published_mutex);
                published.erase(oldest->first);
            }

            states.erase(oldest);
        }

        session = states.try_emplace(event.session_id).first;
    }

    auto& state = session->second;
    state.touched = ++touched;
    state.view.session = event.session_id;

    if (state.view.protocol && state.view.protocol != packet.context.protocol_version) {
        reset(state, "Protocol identity changed; waiting for fresh registry data", true);
    }

    if (
        state.view.dimension.available &&
        state.view.protocol_generation &&
        event.protocol_generation &&
        state.view.protocol_generation != *event.protocol_generation
    ) {
        reset(state, "Protocol generation changed; waiting for fresh world data", false);
    }

    state.view.protocol = packet.context.protocol_version;
    state.view.protocol_generation = event.protocol_generation.value_or(0);

    if (!layout) {
        reset(state, "Terrain decoding is unavailable for protocol " + std::to_string(packet.context.protocol_version) + ".", true);
        publish(state);

        return;
    }

    WorldBlockObservation observed;

    if (!configuration && !from_server) {
        if (state.view.dimension.available) {
            auto decoded = block_action(event, name == "block_dig");

            if (decoded) {
                observed.action = std::move(*decoded);
            } else {
                ++state.view.rejected;
                state.view.message = decoded.error();
            }
        }
    } else if (packet.payload.size() > 2 * 1024 * 1024) {
        reset(state, "World packet exceeds the 2 MiB observation limit; reconnect to restore terrain", true);
        ++state.view.rejected;
    } else if (configuration) {
        configure(state, event, *protocol, known_packs);
    } else {
        record_play(state, event, *protocol, *name, observed);
    }

    state.view.observation_sequence = std::max(state.view.observation_sequence, event.sequence);
    publish(state);

    if (!observer || configuration) {
        return;
    }

    if (!observed.changes.empty()) {
        observed.mapping = available_block_states();
    }

    observed.session = state.view.session;
    observed.protocol = state.view.protocol;
    observed.protocol_generation = state.view.protocol_generation;
    observed.world = state.view.world;
    observed.dimension_sequence = state.view.dimension_sequence;
    observed.loss_epoch = applied_loss;
    observed.dimension = state.view.world_name;
    observed.release = state.view.release;

    observed.sequence = event.sequence;
    observed.elapsed_us = event.elapsed_us;
    observed.timestamp_unix_us = event.timestamp_unix_us;
    observed.packet_id = packet.identifier;
    observed.packet_name = *name;

    observer(std::move(observed));
}

void WorldTracker::stop() {
    cancellation.request_stop();
}

void WorldTracker::record_loss() {
    ++loss_epoch;
}

shared_ptr<const WorldSnapshot> WorldTracker::snapshot(const string& session) const {
    if (cancellation.stop_requested()) {
        return {};
    }

    std::lock_guard lock(published_mutex);
    const auto found = published.find(session);

    if (found == published.end()) {
        return {};
    }

    if (found->second->loss_epoch != loss_epoch.load()) {
        auto unavailable = make_shared<WorldSnapshot>();
        unavailable->session = session;
        unavailable->protocol = found->second->protocol;
        unavailable->protocol_generation = found->second->protocol_generation;
        unavailable->loss_epoch = loss_epoch.load();
        unavailable->message = "Observation loss: terrain invalidated; waiting for confirmed continuity and fresh chunk data";

        return unavailable;
    }

    return found->second;
}

void WorldTracker::apply_loss() {
    const auto epoch = loss_epoch.load();

    if (epoch == applied_loss) {
        return;
    }

    applied_loss = epoch;

    for (auto& [session, state] : states) {
        const auto dimension = state.interrupted_dimension.value_or(state.view.dimension);
        const auto name = state.view.world_name;
        const auto sequence = state.view.dimension_sequence;
        const auto world = state.view.world;
        reset(state, "Observation loss: terrain cleared; waiting for confirmed world continuity and fresh chunks", false);

        if (dimension.available && sequence) {
            state.interrupted_dimension = dimension;
            state.view.world_name = name;
            state.view.dimension_sequence = sequence;
            state.view.world = world;
        }

        publish(state);
    }
}

void WorldTracker::reset(State& state, const string& message, bool registry) {
    state.interrupted_dimension.reset();
    state.chunks.clear();
    state.pending_light.clear();
    state.chunks_changed = true;
    state.dirty.clear();
    state.deferred.clear();
    state.center.reset();

    state.view.deferred_meshes = 0;
    state.view.dimension = {};
    state.inline_dimension.clear();
    state.view.world_name.clear();
    state.view.dimension_sequence = 0;
    state.view.message = message;
    ++state.view.world;

    if (registry) {
        state.view.release.clear();
        state.dimensions.clear();
        state.biome_count.reset();
        state.biome_ids.clear();
        state.offered_core.clear();
        state.known_core = false;
    }
}

void WorldTracker::publish(State& state) {
    auto& view = state.view;

    if (state.chunks_changed) {
        WorldChunks::Storage chunks;
        chunks.reserve(state.chunks.size());
        view.bytes = 0;
        view.mesh_bytes = 0;
        view.loaded_chunks = 0;
        view.retained_chunks = 0;
        view.resource_limited_chunks = 0;

        for (const auto& [coordinate, chunk] : state.chunks) {
            chunks.push_back(chunk);
            view.bytes += chunk->bytes();
            view.mesh_bytes += chunk->mesh ? chunk->mesh->bytes() : 0;
            view.loaded_chunks += chunk->status != WorldChunkStatus::Unloaded;
            view.retained_chunks += chunk->status == WorldChunkStatus::Decoded;
            view.resource_limited_chunks += chunk->status == WorldChunkStatus::ResourceLimited;
        }

        view.chunks = WorldChunks(std::move(chunks));
        state.chunks_changed = false;
    }

    view.deferred_meshes = state.deferred.size();
    view.pending_meshes = state.dirty.size() - state.deferred.size();
    view.loss_epoch = applied_loss;
    ++view.revision;

    auto next = make_shared<WorldSnapshot>(view);
    shared_ptr<const WorldSnapshot> previous;

    {
        std::lock_guard lock(published_mutex);
        auto& current = published[state.view.session];
        previous = std::move(current);
        current = std::move(next);
    }
}

void WorldTracker::record_play(State& state, const PlayPacketEvent& event, const ProtocolDefinition& protocol, std::string_view name, WorldBlockObservation& observed) {
    const auto& packet = event.original;

    if (name == "start_configuration") {
        reset(state, "Configuration restarted; waiting for fresh dimension data", true);

        return;
    }

    if (name == "login" || name == "respawn") {
        enter_world(state, event, protocol, name == "login");

        return;
    }

    if (name == "update_view_position") {
        PacketReader reader(packet.payload);
        const auto x = reader.read_varint();
        const auto z = reader.read_varint();

        if (
            x &&
            z &&
            !reader.has_remaining_data() &&
            state.center != Coordinate{*x, *z}
        ) {
            state.center = Coordinate{*x, *z};
            state.deferred.clear();
        }

        return;
    }

    if (!state.view.dimension.available) {
        return;
    }

    const auto& layout = *protocol.chunks;

    if (name == "map_chunk") {
        const auto position = horizontal(packet.payload);
        const auto previous = position ? state.chunks.find(*position) : state.chunks.end();
        const auto* previous_chunk = previous != state.chunks.end() ? previous->second.get() : nullptr;
        auto decoded = decode_chunk_packet(packet.payload, state.view.dimension, layout, state.biome_count, previous_chunk, state.biome_ids);

        if (decoded) {
            const bool unloaded = decoded->status == WorldChunkStatus::Unloaded;

            if (unloaded) {
                ++state.view.server_unloads;
            } else {
                ++state.view.decoded_chunks;
            }

            decoded->sequence = event.sequence;
            replace(state, std::move(*decoded));
            state.view.message = unloaded ? "Chunk unloaded by server" : "Observed terrain. Colors identify block state IDs. Shapes are unit cubes.";
        } else {
            ++state.view.rejected;
            state.view.message = "Chunk unavailable: " + decoded.error();

            if (position) {
                WorldChunk unavailable;
                unavailable.x = position->first;
                unavailable.z = position->second;
                unavailable.min_y = state.view.dimension.min_y;
                unavailable.height = state.view.dimension.height;
                unavailable.sequence = event.sequence;
                replace(state, std::move(unavailable));
            } else {
                reset(state, "Missing chunk coordinates. Terrain cleared.", false);
            }
        }
    } else if (name == "map_chunk_bulk") {
        auto decoded = decode_bulk_chunk_packet(packet.payload, state.view.dimension, layout);

        if (!decoded) {
            reset(state, "Invalid bulk chunk packet; terrain invalidated: " + decoded.error(), false);
            ++state.view.rejected;
        } else {
            for (auto& chunk : *decoded) {
                chunk.sequence = event.sequence;
                replace(state, std::move(chunk));
                ++state.view.decoded_chunks;
            }

            state.view.message = "Observed bulk chunk data. Colors identify block state IDs. Shapes are unit cubes.";
        }
    } else if (name == "update_light" || name == "chunk_biomes" || name == "tile_entity_data") {
        record_environment(state, event, layout, name);
    } else if (name == "unload_chunk") {
        if (const auto position = horizontal(packet.payload); position && packet.payload.size() == 8) {
            ++state.view.server_unloads;
            WorldChunk unloaded;
            unloaded.x = layout.unload_z_first ? position->second : position->first;
            unloaded.z = layout.unload_z_first ? position->first : position->second;
            unloaded.min_y = state.view.dimension.min_y;
            unloaded.height = state.view.dimension.height;
            unloaded.status = WorldChunkStatus::Unloaded;
            unloaded.sequence = event.sequence;
            replace(state, std::move(unloaded));
        } else {
            reset(state, "Invalid chunk unload; terrain invalidated", false);
            ++state.view.rejected;
        }
    } else if (name == "block_change" || name == "multi_block_change") {
        record_block_updates(state, event, layout, name == "multi_block_change", observed);
    }
}

void WorldTracker::record_environment(State& state, const PlayPacketEvent& event, const ChunkPacketLayout& layout, std::string_view name) {
    const auto& payload = event.original.payload;
    const auto& dimension = state.view.dimension;
    const auto column = [&](Coordinate coordinate) -> const WorldChunk* {
        const auto found = state.chunks.find(coordinate);
        if (
            found == state.chunks.end() ||
            found->second->status != WorldChunkStatus::Decoded ||
            event.sequence < found->second->evidence_sequence
        ) {
            ++state.view.ignored_updates;
            return nullptr;
        }

        return found->second.get();
    };

    const auto save = [&](WorldChunk chunk) {
        chunk.evidence_sequence = event.sequence;
        state.chunks[{chunk.x, chunk.z}] = make_shared<const WorldChunk>(std::move(chunk));
        state.chunks_changed = true;
    };

    const auto reject = [&](const string& reason) {
        ++state.view.rejected;
        state.view.message = reason;
        if (name == "update_light") {
            PacketReader reader(payload);
            const auto x = reader.read_varint();
            const auto z = reader.read_varint();

            if (x && z) {
                const Coordinate coordinate{*x, *z};
                state.pending_light.erase(coordinate);
                if (const auto* current = column(coordinate)) {
                    auto chunk = *current;
                    chunk.lighting = {};
                    save(std::move(chunk));
                }
                return;
            }
        }

        reset(state, reason, false);
    };

    if (name == "update_light") {
        auto update = decode_world_light_packet(payload, dimension, layout);
        if (!update) {
            reject(update.error());
            return;
        }

        const Coordinate coordinate{update->x, update->z};
        const auto merge = [&](WorldLighting& target) {
            for (auto& [section, layer] : update->lighting.sky) {
                target.sky[section] = std::move(layer);
            }
            for (auto& [section, layer] : update->lighting.block) {
                target.block[section] = std::move(layer);
            }
        };

        const auto existing = state.chunks.find(coordinate);
        if (
            layout.sections != ChunkSectionLayout::Continuous &&
            (existing == state.chunks.end() || existing->second->status == WorldChunkStatus::Unloaded)
        ) {
            if (existing != state.chunks.end() && event.sequence <= existing->second->evidence_sequence) {
                ++state.view.ignored_updates;
                return;
            }

            if (state.pending_light.size() >= 16 && !state.pending_light.contains(coordinate)) {
                const auto oldest = std::min_element(state.pending_light.begin(), state.pending_light.end(), [](const auto& left, const auto& right) {
                    return left.second.sequence < right.second.sequence;
                });
                state.pending_light.erase(oldest);
                ++state.view.ignored_updates;
            }

            auto& pending = state.pending_light[coordinate];
            if (event.sequence < pending.sequence) {
                ++state.view.ignored_updates;
                return;
            }

            pending.sequence = event.sequence;
            merge(pending.lighting);
            if (pending.lighting.bytes() > limits.bytes / 16) {
                state.pending_light.erase(coordinate);
                ++state.view.ignored_updates;
            }
            return;
        }

        if (const auto* current = column(coordinate)) {
            auto chunk = *current;
            merge(chunk.lighting);
            save(std::move(chunk));
        }
    } else if (name == "chunk_biomes") {
        auto updates = decode_world_biomes(payload, dimension, layout, state.biome_count);
        if (!updates) {
            reject(updates.error());
            return;
        }

        for (auto& update : *updates) {
            if (const auto* current = column({update.x, update.z})) {
                auto chunk = *current;
                chunk.biomes = std::move(update.biomes);
                save(std::move(chunk));
            }
        }
    } else {
        auto update = decode_world_block_entity(payload, layout);
        if (!update) {
            reject(update.error());
            return;
        }
        if (update->y < dimension.min_y || update->y >= dimension.min_y + dimension.height) {
            ++state.view.ignored_updates;
            return;
        }

        const Coordinate coordinate{world_detail::chunk_coordinate(update->x), world_detail::chunk_coordinate(update->z)};
        if (const auto* current = column(coordinate)) {
            const auto offset = static_cast<size_t>(update->y - dimension.min_y) * 256 +
                (update->z - coordinate.second * 16) * 16 + (update->x - coordinate.first * 16);
            auto chunk = *current;
            if (!update->entity.nbt_bytes || world_air(chunk.blocks[offset], layout)) {
                chunk.block_entities.erase(offset);
            } else if (chunk.block_entities.size() < 1024 || chunk.block_entities.contains(offset)) {
                update->entity.sequence = event.sequence;
                chunk.block_entities.insert_or_assign(offset, std::move(update->entity));
            } else {
                ++state.view.ignored_updates;
                return;
            }
            save(std::move(chunk));
        }
    }

    trim(state, std::nullopt);
}

void WorldTracker::record_block_updates(State& state, const PlayPacketEvent& event, const ChunkPacketLayout& layout, bool section, WorldBlockObservation& observed) {
    const auto decoded = decode_world_block_updates(event.original.payload, section, layout);

    if (!decoded) {
        reset(state, "Invalid block update; terrain invalidated: " + decoded.error(), false);
        ++state.view.rejected;

        return;
    }

    std::map<Coordinate, WorldChunk> changed;
    std::set<Coordinate> boundaries;

    for (const auto& update : *decoded) {
        const Coordinate coordinate{world_detail::chunk_coordinate(update.x), world_detail::chunk_coordinate(update.z)};
        const auto found = state.chunks.find(coordinate);

        if (
            found == state.chunks.end() ||
            found->second->status != WorldChunkStatus::Decoded ||
            event.sequence < found->second->evidence_sequence ||
            update.y < found->second->min_y ||
            update.y >= found->second->min_y + found->second->height
        ) {
            ++state.view.ignored_updates;
            continue;
        }

        const auto x = update.x - coordinate.first * 16;
        const auto z = update.z - coordinate.second * 16;
        const auto offset = static_cast<size_t>(update.y - found->second->min_y) * 256 + z * 16 + x;
        auto item = changed.find(coordinate);
        const auto& blocks = item == changed.end() ? found->second->blocks : item->second.blocks;

        if (blocks[offset] == update.state) {
            continue;
        }

        if (item == changed.end()) {
            item = changed.emplace(coordinate, *found->second).first;
        }

        auto& chunk = item->second;
        chunk.sequence = event.sequence;

        if (observer) {
            observed.changes.push_back({{update.x, update.y, update.z}, chunk.blocks[offset], update.state, chunk.loaded_sequence});
        }

        chunk.block_entities.erase(offset);
        chunk.blocks[offset] = update.state;
        ++state.view.block_updates;

        if (x == 0) {
            boundaries.emplace(coordinate.first - 1, coordinate.second);
        } else if (x == 15) {
            boundaries.emplace(coordinate.first + 1, coordinate.second);
        }

        if (z == 0) {
            boundaries.emplace(coordinate.first, coordinate.second - 1);
        } else if (z == 15) {
            boundaries.emplace(coordinate.first, coordinate.second + 1);
        }
    }

    for (auto& [coordinate, chunk] : changed) {
        if (chunk.blocks != state.chunks.at(coordinate)->blocks || chunk.block_entities.size() != state.chunks.at(coordinate)->block_entities.size()) {
            replace(state, std::move(chunk), false);
        }
    }

    for (const auto& coordinate : boundaries) {
        queue_mesh(state, coordinate);
    }
}

}
