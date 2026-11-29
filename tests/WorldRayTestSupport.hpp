// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "TestSupport.hpp"
#include "research/WorldTarget.hpp"

#include <array>
#include <cmath>
#include <memory>

namespace m1tmc::test::target {

inline std::shared_ptr<WorldSnapshot> air_world(std::int32_t start, std::int32_t end, std::int32_t z = 0) {
    auto source = std::make_shared<WorldSnapshot>();
    source->session = "ray-fixture";
    source->protocol = 772;
    source->protocol_generation = 5;
    source->world = 1;
    source->dimension_sequence = 2;
    source->world_name = "minecraft:overworld";
    source->dimension = {"minecraft:overworld", -16, 32, true, true};
    WorldChunks::Storage chunks;

    for (auto x = start; x <= end; ++x) {
        auto chunk = std::make_shared<WorldChunk>();
        chunk->x = x;
        chunk->z = z;
        chunk->min_y = -16;
        chunk->height = 32;
        chunk->status = WorldChunkStatus::Decoded;
        chunk->sequence = 3;
        chunk->loaded_sequence = 3;
        chunk->blocks.resize(32 * 256, 0);
        chunks.push_back(std::move(chunk));
    }

    source->chunks = std::move(chunks);

    return source;
}

inline void block(WorldSnapshot& source, WorldBlockPosition point, std::uint16_t state = 1) {
    const auto cx = static_cast<std::int32_t>(std::floor(point[0] / 16.0));
    const auto cz = static_cast<std::int32_t>(std::floor(point[2] / 16.0));
    auto chunks = source.chunks.values();

    for (auto& value : chunks) {
        if (value->x != cx || value->z != cz) {
            continue;
        }

        auto chunk = std::make_shared<WorldChunk>(*value);
        const auto index = (point[1] - chunk->min_y) * 256 + (point[2] - cz * 16) * 16 + point[0] - cx * 16;
        chunk->blocks.at(index) = state;
        value = std::move(chunk);
        source.chunks = std::move(chunks);

        return;
    }

    throw std::runtime_error("Ray fixture block must belong to decoded chunk data");
}

inline WorldTargetInput ray(std::shared_ptr<const WorldSnapshot> source, std::array<double, 3> feet = {0.5, 0, 0.5}, double yaw = -90, double pitch = 0) {
    WorldTargetInput result;
    result.source = source;

    auto& observed = result.observed;
    observed.session = source->session;
    observed.protocol = source->protocol;
    observed.protocol_generation = source->protocol_generation;
    observed.world = source->world;
    observed.world_sequence = source->dimension_sequence;
    observed.dimension = source->world_name;

    EntityPosition position;
    position.x = feet[0];
    position.y = feet[1];
    position.z = feet[2];
    position.sequence = 4;
    observed.player = TargetEntity{42, 1, 1, "player", position, EntityPose{0, 3}};

    observed.orientation.yaw = yaw;
    observed.orientation.pitch = pitch;
    observed.orientation.position.sequence = 4;
    observed.orientation.angles.sequence = 4;
    observed.orientation.continuity.sequence = 4;
    observed.orientation.observed_at = std::chrono::steady_clock::now();

    return result;
}

}
