// SPDX-License-Identifier: MPL-2.0

#include "research/WorldTracker.hpp"
#include "research/EntityTracker.hpp"

#include "codec/PacketReader.hpp"
#include "protocol/StructuredPacketDecoder.hpp"
#include "protocol/play/PlayPacketName.hpp"
#include "research/WorldGeometry.hpp"

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <limits>

namespace m1tmc {

using std::int32_t;
using std::int64_t;
using std::make_shared;
using std::shared_ptr;
using std::size_t;
using std::string;
using std::uint16_t;
using std::uint64_t;

namespace {

int32_t chunk_coordinate(int32_t value) {
    return value >= 0 ? value / 16 : static_cast<int32_t>((static_cast<int64_t>(value) - 15) / 16);
}

const PacketField* field(const std::vector<PacketField>& fields, const string& name) {
    const auto found = std::find_if(fields.begin(), fields.end(), [&](const auto& item) { return item.name == name; });
    return found == fields.end() ? nullptr : &*found;
}

std::optional<string> field_text(const PacketField* value, const std::vector<std::byte>& payload) {
    if (!value || value->offset > payload.size() || value->length > payload.size() - value->offset) {
        return {};
    }
    PacketReader input{std::span(payload).subspan(value->offset, value->length)};
    const auto result = input.read_string(256);
    return result && !input.has_remaining_data() ? std::optional<string>{*result} : std::nullopt;
}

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
        const auto* item = field(decoded.fields, name);
        return item ? item->integer : std::nullopt;
    };
    const auto status = digging ? integer("status") : std::optional<int64_t>{0};
    if (!status) {
        return std::unexpected("Block action status is unavailable");
    }
    if (digging && (*status < 0 || *status > 2)) {
        return std::optional<WorldBlockAction>{};
    }
    const auto* location = field(decoded.fields, "location");
    const auto face = integer(digging ? "face" : "direction");
    const auto sequence = integer("sequence");
    if (!location || !face || *face < 0 || *face > 5 || !sequence || *sequence < 0) {
        return std::unexpected("Block action target, face or sequence is unavailable");
    }
    WorldBlockAction action;
    action.kind = digging ? "dig" : "interact";
    action.details = {{"face", *face}, {"actionSequence", *sequence}};
    for (size_t axis = 0; axis < 3; ++axis) {
        const auto* coordinate = field(location->children, string(1, "xyz"[axis]));
        if (!coordinate || !coordinate->integer || *coordinate->integer < std::numeric_limits<int32_t>::min() ||
            *coordinate->integer > std::numeric_limits<int32_t>::max()) {
            return std::unexpected("Block target coordinates are unavailable");
        }
        action.position[axis] = static_cast<int32_t>(*coordinate->integer);
    }
    if (digging) {
        const string phases[]{"start", "cancel", "finish"};
        action.phase = phases[*status];
        action.details["status"] = *status;
    } else {
        const auto hand = integer("hand");
        if (!hand || (*hand != 0 && *hand != 1)) {
            return std::unexpected("Block interaction hand is unavailable");
        }
        action.details["hand"] = *hand;
        action.details["handName"] = *hand == 0 ? "main_hand" : "off_hand";
        action.details["hitLocation"] = nlohmann::json::array();
        for (const auto* name : {"cursorX", "cursorY", "cursorZ"}) {
            const auto* value = field(decoded.fields, name);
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
            const auto* value = field(decoded.fields, name);
            if (!value || !value->encoding || value->encoding->kind != "bool" || !value->integer) {
                return std::unexpected("Block interaction flags are unavailable");
            }
            action.details[name] = *value->integer != 0;
        }
    }
    return action;
}

bool core_version(const string& version, const ProtocolDefinition& protocol) {
    return std::find(protocol.minecraft_releases.begin(), protocol.minecraft_releases.end(), version) != protocol.minecraft_releases.end();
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
    if (decoded_x < -2097152 || decoded_x > 2097151 || decoded_z < -2097152 || decoded_z > 2097151) {
        return {};
    }
    return std::pair{decoded_x, decoded_z};
}

}

const WorldChunk* WorldSnapshot::chunk(int32_t x, int32_t z) const {
    return chunks.find(x, z);
}

std::optional<uint16_t> WorldSnapshot::block(int32_t x, int32_t y, int32_t z) const {
    const auto* value = chunk(chunk_coordinate(x), chunk_coordinate(z));
    if (!value || value->status != WorldChunkStatus::Decoded || y < value->min_y || y >= value->min_y + value->height) {
        return {};
    }
    const auto offset = static_cast<size_t>(y - value->min_y) * 256 + (z - value->z * 16) * 16 + (x - value->x * 16);
    return offset < value->blocks.size() ? std::optional<uint16_t>{value->blocks[offset]} : std::nullopt;
}

WorldBlockRegion WorldBlockRegion::from_corners(const WorldBlockPosition& first, const WorldBlockPosition& second) {
    WorldBlockRegion result;
    for (std::size_t axis = 0; axis < 3; ++axis) {
        result.minimum[axis] = std::min(first[axis], second[axis]);
        result.maximum[axis] = std::max(first[axis], second[axis]);
    }
    return result;
}

std::array<uint64_t, 3> WorldBlockRegion::dimensions() const {
    std::array<uint64_t, 3> result{};
    for (int axis = 0; axis < 3; ++axis) {
        if (minimum[axis] > maximum[axis]) {
            return {};
        }
        result[axis] = static_cast<uint64_t>(static_cast<int64_t>(maximum[axis]) - minimum[axis]) + 1;
    }
    return result;
}

std::optional<uint64_t> WorldBlockRegion::volume() const {
    uint64_t result = 1;
    for (const auto size : dimensions()) {
        if (!size || size > std::numeric_limits<uint64_t>::max() / result) {
            return {};
        }
        result *= size;
    }
    return result;
}

bool WorldBlockRegion::contains(double x, double y, double z) const {
    const std::array<double, 3> point{x, y, z};
    for (int axis = 0; axis < 3; ++axis) {
        if (!std::isfinite(point[axis]) || point[axis] < minimum[axis] || point[axis] >= static_cast<double>(maximum[axis]) + 1) {
            return false;
        }
    }
    return true;
}

WorldRegionSummary summarize_world_region(shared_ptr<const WorldSnapshot> source, const WorldBlockRegion& region, std::stop_token stop) {
    return summarize_world_region_with_cancellation(std::move(source), region, [stop] { return stop.stop_requested(); });
}

WorldRegionSummary summarize_world_region_with_cancellation(
    shared_ptr<const WorldSnapshot> source, const WorldBlockRegion& region, const std::function<bool()>& cancellation_requested) {
    WorldRegionSummary result{std::move(source), region, 0, 0, {}, false};
    auto cancel = [&] {
        if (!cancellation_requested()) {
            return false;
        }
        result.known = 0;
        result.air = 0;
        result.states.clear();
        result.cancelled = true;
        return true;
    };
    if (cancel() || !result.source || !region.volume()) {
        return result;
    }
    const auto* protocol = get_protocol_definition(result.source->protocol);
    if (!protocol || !protocol->chunks) {
        return result;
    }
    std::vector<uint64_t> counts(65536, 0);
    for (const auto& chunk : result.source->chunks) {
        if (cancel()) {
            return result;
        }
        if (chunk->status != WorldChunkStatus::Decoded || chunk->height <= 0 || chunk->blocks.size() != static_cast<size_t>(chunk->height) * 256) {
            continue;
        }
        const std::array<int64_t, 3> base{static_cast<int64_t>(chunk->x) * 16, chunk->min_y, static_cast<int64_t>(chunk->z) * 16};
        const std::array<int64_t, 3> size{16, chunk->height, 16};
        std::array<int64_t, 3> first;
        std::array<int64_t, 3> last;
        for (int axis = 0; axis < 3; ++axis) {
            first[axis] = std::max(base[axis], static_cast<int64_t>(region.minimum[axis])) - base[axis];
            last[axis] = std::min(base[axis] + size[axis] - 1, static_cast<int64_t>(region.maximum[axis])) - base[axis];
        }
        for (auto y = first[1]; y <= last[1]; ++y) {
            if (cancel()) {
                return result;
            }
            for (auto z = first[2]; z <= last[2]; ++z) {
                for (auto x = first[0]; x <= last[0]; ++x) {
                    ++counts[chunk->blocks[y * 256 + z * 16 + x]];
                    ++result.known;
                }
            }
        }
    }
    for (size_t state = 0; state < counts.size(); ++state) {
        if ((state & 255) == 0 && cancel()) {
            return result;
        }
        if (counts[state]) {
            result.states.emplace(static_cast<uint16_t>(state), counts[state]);
            if (world_air(static_cast<uint16_t>(state), *protocol->chunks)) {
                result.air += counts[state];
            }
        }
    }
    cancel();
    return result;
}

bool same_world_source(const WorldSnapshot& left, const WorldSnapshot& right) {
    return left.session == right.session && left.protocol == right.protocol && left.release == right.release && left.world == right.world &&
        left.protocol_generation == right.protocol_generation && left.loss_epoch == right.loss_epoch && left.dimension_sequence == right.dimension_sequence &&
        left.world_name == right.world_name && left.dimension.name == right.dimension.name && left.dimension.min_y == right.dimension.min_y &&
        left.dimension.height == right.dimension.height;
}

bool same_world_blocks(const WorldSnapshot& left, const WorldSnapshot& right) {
    if (!same_world_source(left, right) || left.chunks.size() != right.chunks.size()) {
        return false;
    }
    for (size_t index = 0; index < left.chunks.size(); ++index) {
        const auto& a = *left.chunks[index];
        const auto& b = *right.chunks[index];
        if (a.x != b.x || a.z != b.z || a.sequence != b.sequence || a.loaded_sequence != b.loaded_sequence || a.status != b.status) {
            return false;
        }
    }
    return true;
}

WorldBlockSearch search_world_blocks(shared_ptr<const WorldSnapshot> source, shared_ptr<const BlockStateMapping> mapping, const WorldBlockQuery& query,
    shared_ptr<const WorldBlockSearch> previous, std::stop_token stop) {
    WorldBlockSearch result{std::move(source), std::move(mapping), query, {}, 0, false};
    result.cancelled = stop.stop_requested();
    if (!result.source || result.cancelled) {
        return result;
    }
    const auto* protocol = get_protocol_definition(result.source->protocol);
    if (!protocol || !protocol->chunks) {
        return result;
    }
    const auto& layout = *protocol->chunks;
    std::vector<bool> accepted(static_cast<size_t>(layout.maximum_state) + 1, false);
    const auto* identities = result.mapping ? result.mapping->states(result.source->protocol, result.source->release) : nullptr;
    for (size_t state = 0; state < accepted.size(); ++state) {
        if ((state & 255) == 0 && stop.stop_requested()) {
            result.cancelled = true;
            return result;
        }
        const auto* identity = identities && state < identities->size() ? &(*identities)[state] : nullptr;
        bool match = !query.state || state == *query.state;
        if (!query.name.empty()) {
            match = match && identity && identity->name.find(query.name) != string::npos;
        }
        for (const auto& [name, value] : query.properties) {
            match = match && identity && identity->properties.contains(name) && identity->properties.at(name) == value;
        }
        accepted[state] = match && !world_air(static_cast<uint16_t>(state), layout);
    }
    std::map<std::pair<int32_t, int32_t>, shared_ptr<const WorldChunkMatches>> reusable;
    if (previous && previous->source && previous->mapping == result.mapping && previous->query == query &&
        same_world_source(*previous->source, *result.source)) {
        for (const auto& chunk : previous->chunks) {
            reusable.emplace(std::pair{chunk->x, chunk->z}, chunk);
        }
    }
    for (const auto& chunk : result.source->chunks) {
        if (stop.stop_requested()) {
            result.cancelled = true;
            break;
        }
        if (chunk->status != WorldChunkStatus::Decoded || chunk->height <= 0 || chunk->blocks.size() != static_cast<size_t>(chunk->height) * 256) {
            continue;
        }
        if (query.position && (chunk_coordinate((*query.position)[0]) != chunk->x || chunk_coordinate((*query.position)[2]) != chunk->z)) {
            continue;
        }
        const auto cached = reusable.find({chunk->x, chunk->z});
        if (cached != reusable.end() && cached->second->sequence == chunk->sequence && cached->second->loaded_sequence == chunk->loaded_sequence) {
            result.chunks.push_back(cached->second);
            continue;
        }
        auto matches = make_shared<WorldChunkMatches>(WorldChunkMatches{chunk->x, chunk->z, chunk->sequence, chunk->loaded_sequence, 0, {}, {}});
        size_t first = 0;
        size_t last = chunk->blocks.size();
        if (query.position) {
            const auto& position = *query.position;
            if (position[1] < chunk->min_y || position[1] >= chunk->min_y + chunk->height) {
                continue;
            }
            first = static_cast<size_t>(position[1] - chunk->min_y) * 256 + (position[2] - chunk->z * 16) * 16 + (position[0] - chunk->x * 16);
            last = first + 1;
        }
        int minimum_x = 16;
        int maximum_x = -1;
        int minimum_z = 16;
        int maximum_z = -1;
        size_t first_match = 0;
        size_t last_match = 0;
        std::array<std::uint32_t, 256> sample_indices;
        std::array<std::uint32_t, 256> sample_scores;
        sample_indices.fill(UINT32_MAX);
        sample_scores.fill(UINT32_MAX);
        const auto sample = [&](size_t index) {
            const auto y = index / 256;
            const auto bucket = y * 16 / chunk->height * 16 + index / 16 % 16 / 4 * 4 + index % 16 / 4;
            const auto score = static_cast<std::uint32_t>(index) * 2654435761u;
            if (score < sample_scores[bucket]) {
                sample_scores[bucket] = score;
                sample_indices[bucket] = static_cast<std::uint32_t>(index);
            }
        };
        for (size_t index = first; index < last; ++index) {
            if ((index & 4095) == 0 && stop.stop_requested()) {
                result.cancelled = true;
                return result;
            }
            ++result.scanned;
            const auto state = chunk->blocks[index];
            if (state < accepted.size() && accepted[state]) {
                ++matches->count;
                const auto x = static_cast<int>(index % 16);
                const auto z = static_cast<int>(index / 16 % 16);
                if (matches->count == 1) {
                    first_match = index;
                }
                last_match = index;
                if (x < minimum_x) {
                    minimum_x = x;
                }
                if (x > maximum_x) {
                    maximum_x = x;
                }
                if (z < minimum_z) {
                    minimum_z = z;
                }
                if (z > maximum_z) {
                    maximum_z = z;
                }
                if (matches->count <= 256) {
                    matches->positions.push_back({chunk->x * 16 + x, chunk->min_y + static_cast<int32_t>(index / 256), chunk->z * 16 + z});
                } else {
                    if (matches->count == 257) {
                        for (const auto& position : matches->positions) {
                            sample(static_cast<size_t>(position[1] - chunk->min_y) * 256 + (position[2] - chunk->z * 16) * 16 + position[0] - chunk->x * 16);
                        }
                        matches->positions.clear();
                    }
                    sample(index);
                }
            }
        }
        if (matches->count > 256) {
            for (const auto index : sample_indices) {
                if (index != UINT32_MAX) {
                    matches->positions.push_back({chunk->x * 16 + static_cast<int32_t>(index % 16), chunk->min_y + static_cast<int32_t>(index / 256),
                        chunk->z * 16 + static_cast<int32_t>(index / 16 % 16)});
                }
            }
        }
        if (matches->count) {
            matches->bounds = WorldBlockRegion{{chunk->x * 16 + minimum_x, chunk->min_y + static_cast<int32_t>(first_match / 256), chunk->z * 16 + minimum_z},
                {chunk->x * 16 + maximum_x, chunk->min_y + static_cast<int32_t>(last_match / 256), chunk->z * 16 + maximum_z}};
        }
        result.chunks.push_back(std::move(matches));
    }
    return result;
}

bool current_world_block_observation(const WorldSnapshot& world, const WorldBlockObservation& event, const WorldBlockChange& change) {
    if (world.session != event.session || world.protocol != event.protocol || world.protocol_generation != event.protocol_generation ||
        world.world != event.world || world.loss_epoch != event.loss_epoch || world.world_name != event.dimension || !world.dimension.available ||
        !event.sequence || event.sequence > world.observation_sequence) {
        return false;
    }
    if (event.action) {
        return (event.action->kind == "interact" || event.action->kind == "dig") && event.action->details.is_object();
    }
    if (event.sequence < change.loaded_sequence || change.previous == change.current) {
        return false;
    }
    const auto* chunk = world.chunk(chunk_coordinate(change.position[0]), chunk_coordinate(change.position[2]));
    return chunk && chunk->status == WorldChunkStatus::Decoded && chunk->loaded_sequence == change.loaded_sequence && change.position[1] >= chunk->min_y &&
        change.position[1] < chunk->min_y + chunk->height;
}

WorldTracker::WorldTracker(WorldTrackerLimits configured, Observer observer) : limits(configured), observer(std::move(observer)) {
    limits.sessions = std::min(limits.sessions, size_t{2});
    limits.bytes = std::min(limits.bytes, size_t{1024 * 1024 * 1024});
    limits.mesh_bytes = std::min(limits.mesh_bytes, size_t{256 * 1024 * 1024});
    limits.faces_per_chunk = std::min(limits.faces_per_chunk, size_t{32768});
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

void WorldTracker::reset(State& state, const string& message, bool registry) {
    state.interrupted_dimension.reset();
    state.chunks.clear();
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

void WorldTracker::configure(State& state, const PlayPacketEvent& event, const ProtocolDefinition& protocol) {
    const auto& packet = event.original;
    const bool from_server = packet.context.direction == PacketDirection::ServerToClient;
    if (packet.identifier == (from_server ? protocol.chunks->known_pack_offer : protocol.chunks->known_pack_reply)) {
        PacketReader reader(packet.payload);
        const auto count = reader.read_varint();
        if (!count || *count < 0 || *count > 64) {
            reset(state, "Invalid known-pack negotiation; dimension bounds unavailable", true);
            ++state.view.rejected;
            return;
        }
        bool accepted = false;
        std::set<string> offered;
        std::set<string> server_releases;
        for (int32_t index = 0; index < *count; ++index) {
            const auto space = reader.read_string(256);
            const auto name = reader.read_string(256);
            const auto version = reader.read_string(256);
            if (!space || !name || !version) {
                reset(state, "Truncated known-pack negotiation", true);
                ++state.view.rejected;
                return;
            }
            if (*space == "minecraft" && *name == "core") {
                if (version->empty()) {
                    reset(state, "Missing Minecraft core release", true);
                    ++state.view.rejected;
                    return;
                }
                server_releases.insert(*version);
                if (core_version(*version, protocol)) {
                    offered.insert(*version);
                    accepted = accepted || state.offered_core.contains(*version);
                }
            }
        }
        if (reader.has_remaining_data() || server_releases.size() > 1) {
            reset(state, "Invalid or ambiguous known-pack negotiation", true);
            ++state.view.rejected;
        } else if (from_server) {
            state.view.release = server_releases.empty() ? string{} : *server_releases.begin();
            state.offered_core = std::move(offered);
            state.known_core = false;
        } else {
            state.known_core = accepted;
        }
    } else if (from_server && packet.identifier == protocol.chunks->registry_data) {
        if (protocol.chunks->registry_codec) {
            const auto decoded = decode_world_registry_codec(packet.payload);
            reset(state, decoded ? "Waiting for the observed Play dimension" : "Registry codec unavailable: " + decoded.error(), true);
            if (!decoded) {
                ++state.view.rejected;
                return;
            }
            state.dimensions = decoded->dimensions;
            state.biome_count = decoded->biome_count;
            if (protocol.minecraft_releases.size() == 1) {
                state.view.release = protocol.minecraft_releases.front();
            }
            return;
        }
        const auto biomes = decode_world_biome_count(packet.payload);
        if (!biomes) {
            reset(state, "Biome registry unavailable: " + biomes.error(), true);
            ++state.view.rejected;
            return;
        }
        if (*biomes) {
            if (state.view.dimension.available) {
                reset(state, "Biome registry changed; waiting for fresh world data", false);
            }
            state.biome_count = **biomes;
            return;
        }
        const auto decoded = decode_world_dimensions(packet.payload);
        if (!decoded) {
            reset(state, "Dimension registry unavailable: " + decoded.error(), true);
            ++state.view.rejected;
            return;
        }
        if (decoded->empty()) {
            return;
        }
        reset(state, "Waiting for the observed Play dimension", false);
        state.dimensions = *decoded;
        for (auto& dimension : state.dimensions) {
            if (!dimension.transmitted && state.known_core) {
                if (dimension.name == "minecraft:overworld" || dimension.name == "minecraft:overworld_caves") {
                    dimension = {dimension.name, -64, 384, true};
                } else if (dimension.name == "minecraft:the_nether" || dimension.name == "minecraft:the_end") {
                    dimension = {dimension.name, 0, 256, true};
                }
            }
        }
    }
}

void WorldTracker::enter_world(State& state, const PlayPacketEvent& event, bool login) {
    const auto* definition = get_protocol_definition(event.original.context.protocol_version);
    const auto& layout = *definition->chunks;
    const auto limits = layout.login_registry ? StructuredDecodeLimits{131072, 32, 65536, 2 * 1024 * 1024}
                                             : StructuredDecodeLimits{4096, 32, 1024, 65536};
    const auto decoded = decode_packet_structure({event.original.identifier, event.original.payload}, event.original.context, limits);
    if (layout.numeric_dimension && login) {
        reset(state, "Waiting for observed historical dimension data", true);
        state.biome_ids.assign(layout.fixed_biome_ids.begin(), layout.fixed_biome_ids.end());
        state.biome_count = static_cast<std::uint32_t>(state.biome_ids.size());
        if (definition->minecraft_releases.size() == 1) {
            state.view.release = definition->minecraft_releases.front();
        }
    }
    const auto bytes = [&](const PacketField* value) -> std::optional<std::span<const std::byte>> {
        if (!value || value->offset > event.original.payload.size() || value->length > event.original.payload.size() - value->offset) {
            return {};
        }
        return std::span(event.original.payload).subspan(value->offset, value->length);
    };
    if (layout.login_registry && login) {
        const auto codec = bytes(field(decoded.fields, "dimensionCodec"));
        if (decoded.status != StructuredDecodeStatus::Complete || !codec) {
            reset(state, "Join Game registry data is malformed or incomplete", true);
            ++state.view.rejected;
            return;
        }
        const auto registry = decode_world_registry_codec(*codec, layout.named_nbt, layout.fixed_dimension_height,
            layout.sections != ChunkSectionLayout::Continuous, layout.fixed_biome_ids);
        reset(state, registry ? "Waiting for observed chunks" : "Join Game registry unavailable: " + registry.error(), true);
        if (!registry) {
            ++state.view.rejected;
            return;
        }
        state.dimensions = registry->dimensions;
        state.biome_count = registry->biome_count;
        state.biome_ids = registry->biome_ids;
        if (definition->minecraft_releases.size() == 1) {
            state.view.release = definition->minecraft_releases.front();
        }
    }
    const bool named = layout.registry_codec;
    const auto* spawn = field(decoded.fields, "worldState");
    const PacketField* type = nullptr;
    std::optional<string> name;
    if (named) {
        type = field(decoded.fields, login && layout.fixed_biome_ids.empty() ? "worldType" : "dimension");
        name = field_text(field(decoded.fields, "worldName"), event.original.payload);
    } else if (spawn) {
        type = field(spawn->children, "dimension");
        name = field_text(field(spawn->children, "name"), event.original.payload);
    }
    std::optional<WorldDimension> selected;
    if (layout.numeric_dimension && decoded.status == StructuredDecodeStatus::Complete) {
        type = field(decoded.fields, "dimension");
        if (type && type->integer && *type->integer >= -1 && *type->integer <= 1) {
            selected = WorldDimension{"", 0, 256, true, true, *type->integer == 0};
            name = "Dimension " + std::to_string(*type->integer);
        }
    }
    const auto inline_bytes = layout.inline_dimension ? bytes(field(decoded.fields, "dimension")) : std::nullopt;
    bool inline_changed = false;
    if (layout.inline_dimension && decoded.status == StructuredDecodeStatus::Complete && inline_bytes && name &&
        !state.dimensions.empty() && state.biome_count) {
        const auto dimension = decode_world_inline_dimension(*inline_bytes, layout.fixed_dimension_height);
        if (dimension) {
            selected = *dimension;
            inline_changed = !std::ranges::equal(state.inline_dimension, *inline_bytes);
        }
    }
    if (!layout.inline_dimension && !layout.numeric_dimension && decoded.status == StructuredDecodeStatus::Complete && type && name) {
        if (named) {
            const auto identity = field_text(type, event.original.payload);
            const auto found = std::find_if(state.dimensions.begin(), state.dimensions.end(), [&](const auto& value) { return identity && value.name == *identity; });
            if (found != state.dimensions.end()) {
                selected = *found;
            }
        } else if (type->integer && *type->integer >= 0 && static_cast<size_t>(*type->integer) < state.dimensions.size()) {
            selected = state.dimensions[*type->integer];
        }
    }
    if (!selected) {
        reset(state, layout.numeric_dimension ? "Historical dimension is malformed or unsupported; terrain unavailable"
            : layout.login_registry ? "Dimension identity or bounds unavailable; reconnect to receive Join Game registry data"
                                    : "Dimension identity or bounds unavailable; connect before Configuration registry data arrives", false);
        ++state.view.rejected;
        return;
    }
    const auto dimension = *selected;
    const bool changed = login || inline_changed || state.view.world_name != *name || state.view.dimension.name != dimension.name ||
        state.view.dimension.min_y != dimension.min_y || state.view.dimension.height != dimension.height;
    if (changed) {
        reset(state, "Waiting for observed chunks", false);
    }
    if (inline_bytes && selected) {
        state.inline_dimension.assign(inline_bytes->begin(), inline_bytes->end());
    }
    state.view.world_name = *name;
    state.view.dimension = dimension;
    state.view.dimension_sequence = event.sequence;
    if (!dimension.available) {
        state.view.message = "Dimension bounds were omitted or exceed the supported 512-block height; terrain unavailable";
    }
}

void WorldTracker::remesh(State& state, Coordinate coordinate, const ChunkPacketLayout& layout) {
    const auto found = state.chunks.find(coordinate);
    if (found == state.chunks.end() || found->second->status != WorldChunkStatus::Decoded) {
        return;
    }
    const auto started = std::chrono::steady_clock::now();
    const auto& chunk = *found->second;
    const auto adjacent = [&](int x, int z) -> const WorldChunk* {
        const auto item = state.chunks.find({coordinate.first + x, coordinate.second + z});
        return item != state.chunks.end() && item->second->status == WorldChunkStatus::Decoded ? item->second.get() : nullptr;
    };
    const WorldMeshNeighbors neighbors{adjacent(-1, 0), adjacent(1, 0), adjacent(0, -1), adjacent(0, 1)};
    auto mesh = build_world_mesh(chunk, neighbors, layout, limits.faces_per_chunk, cancellation.get_token());
    if (!mesh) {
        return;
    }
    ++state.view.mesh_rebuilds;
    const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - started).count();
    state.view.mesh_microseconds += elapsed;
    state.view.maximum_mesh_microseconds = std::max(state.view.maximum_mesh_microseconds, static_cast<uint64_t>(elapsed));
    size_t bytes = 0;
    for (const auto& [key, item] : state.chunks) {
        if (key != coordinate && item->mesh) {
            bytes += item->mesh->bytes();
        }
    }
    if (bytes + mesh->bytes() > limits.mesh_bytes) {
        std::vector<Coordinate> released;
        size_t recoverable = 0;
        for (const auto& [key, item] : state.chunks) {
            if (key != coordinate && item->mesh && nearer(state, coordinate, key)) {
                released.push_back(key);
                recoverable += item->mesh->bytes();
            }
        }
        if (bytes - recoverable + mesh->bytes() > limits.mesh_bytes) {
            state.dirty.try_emplace(coordinate, ++state.mesh_ticket);
            state.deferred[coordinate] = mesh->bytes();
            return;
        }
        std::sort(released.begin(), released.end(), [&](auto left, auto right) { return nearer(state, right, left); });
        for (const auto& key : released) {
            if (bytes + mesh->bytes() <= limits.mesh_bytes) {
                break;
            }
            auto next = make_shared<WorldChunk>(*state.chunks.at(key));
            bytes -= next->mesh->bytes();
            const auto cost = next->mesh->bytes();
            next->mesh.reset();
            state.chunks[key] = std::move(next);
            state.chunks_changed = true;
            state.dirty.try_emplace(key, ++state.mesh_ticket);
            state.deferred[key] = cost;
            ++state.view.mesh_evictions;
        }
    }
    if (bytes + mesh->bytes() > limits.mesh_bytes) {
        state.dirty.try_emplace(coordinate, ++state.mesh_ticket);
        state.deferred[coordinate] = mesh->bytes();
        return;
    }
    const auto previous_cost = chunk.mesh ? chunk.mesh->bytes() : 0;
    const auto next_cost = mesh->bytes();
    auto next = make_shared<WorldChunk>(chunk);
    next->mesh = std::move(mesh);
    found->second = std::move(next);
    state.chunks_changed = true;
    if (next_cost < previous_cost) {
        auto available = limits.mesh_bytes - bytes - next_cost;
        for (auto item = state.deferred.begin(); item != state.deferred.end();) {
            const auto current = state.chunks.find(item->first);
            const auto retained = current != state.chunks.end() && current->second->mesh ? current->second->mesh->bytes() : 0;
            const auto needed = item->second - std::min(item->second, retained);
            if (needed <= available) {
                available -= needed;
                item = state.deferred.erase(item);
            } else {
                ++item;
            }
        }
    }
}

void WorldTracker::queue_mesh(State& state, Coordinate coordinate) {
    const auto found = state.chunks.find(coordinate);
    if (found != state.chunks.end() && found->second->status == WorldChunkStatus::Decoded) {
        state.dirty.try_emplace(coordinate, ++state.mesh_ticket);
        state.deferred.erase(coordinate);
    } else {
        state.dirty.erase(coordinate);
        state.deferred.erase(coordinate);
    }
}

void WorldTracker::poll() {
    if (cancellation.stop_requested() || applied_loss != loss_epoch.load()) {
        return;
    }
    const auto started = std::chrono::steady_clock::now();
    int completed = 0;
    auto selected = states.upper_bound(mesh_session);
    for (size_t visited = 0; visited < states.size(); ++visited) {
        if (selected == states.end()) {
            selected = states.begin();
        }
        auto& state = selected->second;
        mesh_session = selected->first;
        ++selected;
        const auto protocol = get_protocol_definition(state.view.protocol);
        if (!protocol || !protocol->chunks || state.dirty.size() == state.deferred.size()) {
            continue;
        }
        const auto candidates = mesh_candidates(state);
        bool changed = false;
        for (const auto& coordinate : candidates) {
            if (completed == 4 || cancellation.stop_requested()) {
                break;
            }
            if (!state.dirty.erase(coordinate)) {
                continue;
            }
            remesh(state, coordinate, *protocol->chunks);
            changed = true;
            ++completed;
            if (std::chrono::steady_clock::now() - started >= std::chrono::milliseconds(4)) {
                break;
            }
        }
        if (changed) {
            publish(state);
        }
        if (completed == 4 || std::chrono::steady_clock::now() - started >= std::chrono::milliseconds(4)) {
            break;
        }
    }
}

bool WorldTracker::nearer(const State& state, Coordinate left, Coordinate right) const {
    if (state.center) {
        const auto distance = [&](Coordinate point) {
            const auto x = std::abs(static_cast<int64_t>(point.first) - state.center->first);
            const auto z = std::abs(static_cast<int64_t>(point.second) - state.center->second);
            return std::pair{std::max(x, z), x + z};
        };
        if (distance(left) != distance(right)) {
            return distance(left) < distance(right);
        }
    } else if (state.chunks.at(left)->sequence != state.chunks.at(right)->sequence) {
        return state.chunks.at(left)->sequence > state.chunks.at(right)->sequence;
    }
    return left < right;
}

std::vector<WorldTracker::Coordinate> WorldTracker::mesh_candidates(State& state) {
    std::vector<Coordinate> candidates;
    for (const auto& [coordinate, ticket] : state.dirty) {
        if (!state.deferred.contains(coordinate)) {
            candidates.push_back(coordinate);
        }
    }
    std::sort(candidates.begin(), candidates.end(), [&](auto left, auto right) { return nearer(state, left, right); });
    if (!candidates.empty() && ++state.mesh_pass % 4 == 0) {
        const auto oldest =
            std::min_element(candidates.begin(), candidates.end(), [&](auto left, auto right) { return state.dirty.at(left) < state.dirty.at(right); });
        std::rotate(candidates.begin(), oldest, oldest + 1);
    }
    return candidates;
}

void WorldTracker::trim(State& state, std::optional<Coordinate> incoming) {
    size_t bytes = 0;
    size_t decoded = 0;
    size_t unloaded = 0;
    for (const auto& [coordinate, chunk] : state.chunks) {
        bytes += chunk->bytes();
        decoded += chunk->status == WorldChunkStatus::Decoded;
        unloaded += chunk->status == WorldChunkStatus::Unloaded;
    }
    while (!state.chunks.empty() && ((limits.chunks && decoded > limits.chunks) || bytes > limits.bytes || unloaded > 128 || state.chunks.size() > 65536)) {
        state.chunks_changed = true;
        auto remove = state.chunks.end();
        for (auto item = state.chunks.begin(); item != state.chunks.end(); ++item) {
            if (item->second->status == WorldChunkStatus::Unloaded && (remove == state.chunks.end() || item->second->sequence < remove->second->sequence)) {
                remove = item;
            }
        }
        if (remove != state.chunks.end()) {
            bytes -= remove->second->bytes();
            --unloaded;
            state.chunks.erase(remove);
            continue;
        }
        for (auto item = state.chunks.begin(); item != state.chunks.end(); ++item) {
            if (item->second->status == WorldChunkStatus::Decoded && (remove == state.chunks.end() || nearer(state, remove->first, item->first))) {
                remove = item;
            }
        }
        if (remove == state.chunks.end()) {
            remove = state.chunks.begin();
            bytes -= remove->second->bytes();
            state.chunks.erase(remove);
            ++state.view.metadata_discards;
            continue;
        }
        const auto key = remove->first;
        if (remove->second->mesh) {
            state.deferred.clear();
        }
        if (state.chunks.size() > 65536) {
            bytes -= remove->second->bytes();
            state.chunks.erase(remove);
            ++state.view.metadata_discards;
        } else {
            auto unavailable = make_shared<WorldChunk>();
            unavailable->x = key.first;
            unavailable->z = key.second;
            unavailable->min_y = remove->second->min_y;
            unavailable->height = remove->second->height;
            unavailable->sequence = remove->second->sequence;
            unavailable->loaded_sequence = remove->second->loaded_sequence;
            unavailable->status = WorldChunkStatus::ResourceLimited;
            bytes -= remove->second->bytes() - unavailable->bytes();
            remove->second = std::move(unavailable);
        }
        --decoded;
        state.dirty.erase(key);
        state.deferred.erase(key);
        if (incoming == key) {
            ++state.view.not_retained;
        } else {
            ++state.view.evicted;
            for (auto offset : {Coordinate{-1, 0}, Coordinate{1, 0}, Coordinate{0, -1}, Coordinate{0, 1}}) {
                queue_mesh(state, {key.first + offset.first, key.second + offset.second});
            }
        }
    }
}

void WorldTracker::replace(State& state, WorldChunk chunk, bool neighbors) {
    const Coordinate coordinate{chunk.x, chunk.z};
    const auto previous = state.chunks.find(coordinate);
    const bool retained = previous != state.chunks.end() && previous->second->status == WorldChunkStatus::Decoded;
    if (chunk.status == WorldChunkStatus::Decoded) {
        chunk.loaded_sequence = retained ? previous->second->loaded_sequence : chunk.sequence;
        if (retained && !chunk.mesh) {
            chunk.mesh = previous->second->mesh;
        }
    }
    if (chunk.status != WorldChunkStatus::Decoded && retained && previous->second->mesh) {
        state.deferred.clear();
    }
    state.chunks[coordinate] = make_shared<const WorldChunk>(std::move(chunk));
    state.chunks_changed = true;
    trim(state, retained ? std::nullopt : std::optional{coordinate});
    queue_mesh(state, coordinate);
    if (neighbors && (retained || (state.chunks.contains(coordinate) && state.chunks.at(coordinate)->status == WorldChunkStatus::Decoded))) {
        for (auto offset : {Coordinate{-1, 0}, Coordinate{1, 0}, Coordinate{0, -1}, Coordinate{0, 1}}) {
            queue_mesh(state, {coordinate.first + offset.first, coordinate.second + offset.second});
        }
    }
}

void WorldTracker::record(const PlayPacketEvent& event) {
    if (cancellation.stop_requested()) {
        return;
    }
    if (event.dropped_events_before) {
        record_loss();
    }
    const auto epoch = loss_epoch.load();
    if (epoch != applied_loss) {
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
            applied_loss = epoch;
            publish(state);
        }
        applied_loss = epoch;
    }
    const auto& packet = event.original;
    if (event.origin != PlayPacketOrigin::Received || event.injected || event.delivery || event.interception || event.replay_of || event.draft_id ||
        event.session_id.empty() || (packet.context.state != ProtocolState::Configuration && packet.context.state != ProtocolState::Play) ||
        limits.sessions == 0) {
        return;
    }
    const auto packet_name = get_play_packet_name(packet.identifier, packet.context);
    const auto retained = states.find(event.session_id);
    if (retained != states.end() && retained->second.interrupted_dimension) {
        auto& state = retained->second;
        if (event.protocol_generation != state.view.protocol_generation || packet.context.state == ProtocolState::Configuration ||
                (packet_name && (*packet_name == "login" || *packet_name == "respawn" || *packet_name == "start_configuration"))) {
            reset(state, "Observation continuity changed; waiting for fresh world identity", true);
            publish(state);
        } else if (event.entities && event.entities->world_sequence == state.view.dimension_sequence &&
                event.entities->dimension == state.view.world_name) {
            state.view.dimension = *state.interrupted_dimension;
            state.interrupted_dimension.reset();
            state.view.message = "Observation continuity confirmed; waiting for fresh chunks";
            publish(state);
        }
    }
    const auto definition = get_protocol_definition(packet.context.protocol_version);
    if (!definition) {
        return;
    }
    const auto name = get_play_packet_name(packet.identifier, packet.context);
    const bool action_packet = observer && packet.context.state == ProtocolState::Play && packet.context.direction == PacketDirection::ClientToServer && name &&
        (*name == "block_place" || *name == "block_dig");
    const bool relevant = packet.context.state == ProtocolState::Configuration ? definition->chunks.has_value() && !definition->chunks->login_registry &&
            !definition->chunks->numeric_dimension &&
            (packet.identifier ==
                    (packet.context.direction == PacketDirection::ServerToClient ? definition->chunks->known_pack_offer
                                                                                 : definition->chunks->known_pack_reply) ||
                (packet.context.direction == PacketDirection::ServerToClient && packet.identifier == definition->chunks->registry_data))
                                                                               : action_packet ||
            (packet.context.direction == PacketDirection::ServerToClient && name &&
                (*name == "login" || *name == "respawn" || *name == "map_chunk" || *name == "map_chunk_bulk" || *name == "unload_chunk" || *name == "block_change" ||
                    *name == "multi_block_change" || *name == "update_view_position" || *name == "start_configuration" ||
                    (*name == "update_light" && definition->chunks && definition->chunks->sections != ChunkSectionLayout::Continuous)));
    if (!relevant) {
        return;
    }
    if (!states.contains(event.session_id) && states.size() == limits.sessions) {
        const auto remove =
            std::min_element(states.begin(), states.end(), [](const auto& left, const auto& right) { return left.second.touched < right.second.touched; });
        {
            std::lock_guard lock(published_mutex);
            published.erase(remove->first);
        }
        states.erase(remove);
    }
    auto& state = states[event.session_id];
    state.touched = ++touched;
    state.view.session = event.session_id;
    if (state.view.protocol && state.view.protocol != packet.context.protocol_version) {
        reset(state, "Protocol identity changed; waiting for fresh registry data", true);
    }
    if (state.view.dimension.available && state.view.protocol_generation && event.protocol_generation &&
        state.view.protocol_generation != *event.protocol_generation) {
        reset(state, "Protocol generation changed; waiting for fresh world data", false);
    }
    state.view.protocol = packet.context.protocol_version;
    state.view.protocol_generation = event.protocol_generation.value_or(0);
    if (!definition->chunks) {
        reset(state, "Terrain decoding is not implemented for protocol " + std::to_string(packet.context.protocol_version), true);
        publish(state);
        return;
    }
    WorldBlockObservation observed;
    const auto& layout = *definition->chunks;
    if (action_packet) {
        if (state.view.dimension.available) {
            const auto decoded = block_action(event, *name == "block_dig");
            if (decoded) {
                observed.action = *decoded;
            } else {
                ++state.view.rejected;
                state.view.message = decoded.error();
            }
        }
    } else if (packet.payload.size() > 2 * 1024 * 1024) {
        reset(state, "World packet exceeds the 2 MiB observation limit; reconnect to restore terrain", true);
        ++state.view.rejected;
    } else if (packet.context.state == ProtocolState::Configuration) {
        configure(state, event, *definition);
    } else if (*name == "start_configuration") {
        reset(state, "Configuration restarted; waiting for fresh dimension data", true);
    } else if (*name == "login" || *name == "respawn") {
        enter_world(state, event, *name == "login");
    } else if (*name == "update_view_position") {
        PacketReader reader(packet.payload);
        const auto x = reader.read_varint();
        const auto z = reader.read_varint();
        if (x && z && !reader.has_remaining_data()) {
            if (state.center != Coordinate{*x, *z}) {
                state.center = Coordinate{*x, *z};
                state.deferred.clear();
            }
        }
    } else if (state.view.dimension.available) {
        if (*name == "map_chunk") {
            const auto position = horizontal(packet.payload);
            const auto previous = position ? state.chunks.find(*position) : state.chunks.end();
            auto decoded = decode_chunk_packet(packet.payload, state.view.dimension, layout, state.biome_count,
                previous != state.chunks.end() ? previous->second.get() : nullptr, state.biome_ids);
            if (decoded) {
                const bool unloaded = decoded->status == WorldChunkStatus::Unloaded;
                if (unloaded) {
                    ++state.view.server_unloads;
                } else {
                    ++state.view.decoded_chunks;
                }
                decoded->sequence = event.sequence;
                replace(state, std::move(*decoded));
                state.view.message = unloaded ? "Chunk unloaded by server" : "Observed terrain · colors identify block-state IDs; shapes are unit cubes";
            } else {
                ++state.view.rejected;
                state.view.message = "Chunk unavailable: " + decoded.error();
                if (const auto position = horizontal(packet.payload)) {
                    WorldChunk unavailable;
                    unavailable.x = position->first;
                    unavailable.z = position->second;
                    unavailable.min_y = state.view.dimension.min_y;
                    unavailable.height = state.view.dimension.height;
                    unavailable.sequence = event.sequence;
                    replace(state, std::move(unavailable));
                }
            }
        } else if (*name == "map_chunk_bulk") {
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
                state.view.message = "Observed bulk chunk data · colors identify block-state IDs; shapes are unit cubes";
            }
        } else if (*name == "update_light") {
            const auto decoded = validate_world_light_packet(packet.payload, state.view.dimension, layout);
            if (!decoded) {
                ++state.view.rejected;
                state.view.message = "Lighting unavailable: " + decoded.error();
            }
        } else if (*name == "unload_chunk") {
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
        } else if (*name == "block_change" || *name == "multi_block_change") {
            const auto decoded = decode_world_block_updates(packet.payload, *name == "multi_block_change", layout);
            if (!decoded) {
                reset(state, "Invalid block update; terrain invalidated: " + decoded.error(), false);
                ++state.view.rejected;
            } else {
                std::map<Coordinate, WorldChunk> changed;
                std::set<Coordinate> boundaries;
                for (const auto& update : *decoded) {
                    const Coordinate coordinate{chunk_coordinate(update.x), chunk_coordinate(update.z)};
                    const auto found = state.chunks.find(coordinate);
                    if (found == state.chunks.end() || found->second->status != WorldChunkStatus::Decoded || update.y < found->second->min_y ||
                        update.y >= found->second->min_y + found->second->height) {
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
                    if (chunk.blocks != state.chunks.at(coordinate)->blocks) {
                        replace(state, std::move(chunk), false);
                    }
                }
                for (const auto& coordinate : boundaries) {
                    queue_mesh(state, coordinate);
                }
            }
        }
    }
    state.view.observation_sequence = event.sequence;
    publish(state);
    if (observer && packet.context.state == ProtocolState::Play) {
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
}

}
