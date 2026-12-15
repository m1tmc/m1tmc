// SPDX-License-Identifier: MPL-2.0

#include "research/WorldTracker.hpp"
#include "WorldCoordinates.hpp"

#include <algorithm>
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

const WorldChunk* WorldSnapshot::chunk(int32_t x, int32_t z) const {
    return chunks.find(x, z);
}

std::optional<uint16_t> WorldSnapshot::block(int32_t x, int32_t y, int32_t z) const {
    const auto* value = chunk(world_detail::chunk_coordinate(x), world_detail::chunk_coordinate(z));

    if (
        !value ||
        value->status != WorldChunkStatus::Decoded ||
        y < value->min_y ||
        y >= value->min_y + value->height
    ) {
        return {};
    }

    const auto offset = static_cast<size_t>(y - value->min_y) * 256 + (z - value->z * 16) * 16 + (x - value->x * 16);

    return offset < value->blocks.size() ? std::optional<uint16_t>{value->blocks[offset]} : std::nullopt;
}

WorldBlockEnvironment WorldSnapshot::environment(int32_t x, int32_t y, int32_t z) const {
    WorldBlockEnvironment result;
    if (!block(x, y, z)) {
        return result;
    }

    const auto& column = *chunk(world_detail::chunk_coordinate(x), world_detail::chunk_coordinate(z));
    const auto local_x = x - column.x * 16;
    const auto local_y = y - column.min_y;
    const auto local_z = z - column.z * 16;
    const auto offset = static_cast<size_t>(local_y) * 256 + local_z * 16 + local_x;
    const auto biome = column.column_biomes
        ? offset % 256
        : static_cast<size_t>(local_y / 4) * 16 + (local_z / 4) * 4 + local_x / 4;

    if (biome < column.biomes.size()) {
        result.biome = column.biomes[biome];
    }

    const auto light = [&](const WorldLightLayers& layers) -> std::optional<unsigned> {
        const auto layer = layers.find(local_y / 16);
        if (layer == layers.end()) {
            return {};
        }
        if (!layer->second) {
            return 0;
        }

        const auto index = offset % 4096 / 2;
        if (index >= layer->second->size()) {
            return {};
        }
        const auto pair = std::to_integer<unsigned>((*layer->second)[index]);
        return (pair >> (4 * (offset % 2))) & 15;
    };

    result.sky_light = light(column.lighting.sky);
    result.block_light = light(column.lighting.block);
    const auto entity = column.block_entities.find(offset);
    if (entity != column.block_entities.end()) {
        result.block_entity = entity->second;
    }

    return result;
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

WorldRegionSummary summarize_world_region_with_cancellation(shared_ptr<const WorldSnapshot> source, const WorldBlockRegion& region, const std::function<bool()>& cancellation_requested) {
    WorldRegionSummary result{std::move(source), region, 0, 0, {}, false};

    const auto cancel = [&] {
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
    return left.session == right.session &&
        left.protocol == right.protocol &&
        left.release == right.release &&
        left.world == right.world &&
        left.protocol_generation == right.protocol_generation &&
        left.loss_epoch == right.loss_epoch &&
        left.dimension_sequence == right.dimension_sequence &&
        left.world_name == right.world_name &&
        left.dimension.name == right.dimension.name &&
        left.dimension.min_y == right.dimension.min_y &&
        left.dimension.height == right.dimension.height;
}

bool same_world_blocks(const WorldSnapshot& left, const WorldSnapshot& right) {
    if (!same_world_source(left, right) || left.chunks.size() != right.chunks.size()) {
        return false;
    }

    for (size_t index = 0; index < left.chunks.size(); ++index) {
        const auto& left_chunk = *left.chunks[index];
        const auto& right_chunk = *right.chunks[index];

        if (
            left_chunk.x != right_chunk.x ||
            left_chunk.z != right_chunk.z ||
            left_chunk.sequence != right_chunk.sequence ||
            left_chunk.loaded_sequence != right_chunk.loaded_sequence ||
            left_chunk.status != right_chunk.status
        ) {
            return false;
        }
    }

    return true;
}

WorldBlockSearch search_world_blocks(shared_ptr<const WorldSnapshot> source, shared_ptr<const BlockStateMapping> mapping, const WorldBlockQuery& query, shared_ptr<const WorldBlockSearch> previous, std::stop_token stop) {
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
    const bool numeric = query.state && query.name.empty() && query.properties.empty();
    const bool searchable = numeric && *query.state <= layout.maximum_state && !world_air(*query.state, layout);
    size_t remaining = WorldBlockSearch::maximum_positions;
    std::vector<bool> accepted;
    const auto prepare_filter = [&] {
        accepted.resize(static_cast<size_t>(layout.maximum_state) + 1, false);
        const auto* identities = result.mapping ? result.mapping->states(result.source->protocol, result.source->release) : nullptr;

        for (size_t state = 0; state < accepted.size(); ++state) {
            if ((state & 255) == 0 && stop.stop_requested()) {
                result.cancelled = true;

                return false;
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

        return true;
    };

    std::map<std::pair<int32_t, int32_t>, shared_ptr<const WorldChunkMatches>> reusable;

    if (
        previous &&
        previous->source &&
        previous->mapping == result.mapping &&
        previous->query == query &&
        same_world_source(*previous->source, *result.source)
    ) {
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

        if (query.position && (world_detail::chunk_coordinate((*query.position)[0]) != chunk->x || world_detail::chunk_coordinate((*query.position)[2]) != chunk->z)) {
            continue;
        }

        const auto cached = reusable.find({chunk->x, chunk->z});

        if (cached != reusable.end() && cached->second->sequence == chunk->sequence && cached->second->loaded_sequence == chunk->loaded_sequence) {
            if (cached->second->count > remaining) {
                result.limited = true;
                result.chunks.clear();

                return result;
            }

            remaining -= cached->second->count;
            result.chunks.push_back(cached->second);
            continue;
        }

        if (!numeric && accepted.empty() && !prepare_filter()) {
            return result;
        }

        auto matches = make_shared<WorldChunkMatches>(WorldChunkMatches{
            chunk->x,
            chunk->z,
            chunk->sequence,
            chunk->loaded_sequence,
            0,
            {},
            {}
        });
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

        for (size_t index = first; index < last; ++index) {
            if ((index & 4095) == 0 && stop.stop_requested()) {
                result.cancelled = true;

                return result;
            }

            ++result.scanned;
            const auto state = chunk->blocks[index];

            const bool match = numeric ? searchable && state == *query.state : state < accepted.size() && accepted[state];

            if (match) {
                if (!remaining) {
                    result.limited = true;
                    result.chunks.clear();

                    return result;
                }

                --remaining;
                ++matches->count;

                if (matches->count == 4096 && index - first < 8192) {
                    matches->positions.reserve(last - first);
                }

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

                matches->positions.push_back({chunk->x * 16 + x, chunk->min_y + static_cast<int32_t>(index / 256), chunk->z * 16 + z});
            }
        }

        if (matches->count) {
            matches->bounds = WorldBlockRegion{
                {chunk->x * 16 + minimum_x, chunk->min_y + static_cast<int32_t>(first_match / 256), chunk->z * 16 + minimum_z},
                {chunk->x * 16 + maximum_x, chunk->min_y + static_cast<int32_t>(last_match / 256), chunk->z * 16 + maximum_z}
            };
        }

        result.chunks.push_back(std::move(matches));
    }

    result.cancelled = stop.stop_requested();

    return result;
}

bool current_world_block_observation(const WorldSnapshot& world, const WorldBlockObservation& event, const WorldBlockChange& change) {
    if (
        world.session != event.session ||
        world.protocol != event.protocol ||
        world.protocol_generation != event.protocol_generation ||
        world.world != event.world ||
        world.loss_epoch != event.loss_epoch ||
        world.world_name != event.dimension ||
        !world.dimension.available ||
        !event.sequence ||
        event.sequence > world.observation_sequence
    ) {
        return false;
    }

    if (event.action) {
        return (event.action->kind == "interact" || event.action->kind == "dig") && event.action->details.is_object();
    }

    if (event.sequence < change.loaded_sequence || change.previous == change.current) {
        return false;
    }

    const auto* chunk = world.chunk(world_detail::chunk_coordinate(change.position[0]), world_detail::chunk_coordinate(change.position[2]));

    return chunk &&
        chunk->status == WorldChunkStatus::Decoded &&
        chunk->loaded_sequence == change.loaded_sequence &&
        change.position[1] >= chunk->min_y &&
        change.position[1] < chunk->min_y + chunk->height;
}

}
