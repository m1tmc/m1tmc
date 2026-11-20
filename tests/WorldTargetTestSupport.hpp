// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "WorldPickTestSupport.hpp"
#include "research/WorldTarget.hpp"

namespace m1tmc::test::target {

inline PlayPacketEvent client(int protocol, const std::string& name, std::vector<std::byte> data) {
    PlayPacketEvent result;
    result.original.context = {protocol, ProtocolState::Play, PacketDirection::ClientToServer};
    result.original.payload = std::move(data);
    result.original.identifier = play_packet_identifier(protocol, PacketDirection::ClientToServer, name);
    return result;
}

inline PlayPacketEvent movement(int protocol, const std::string& name, std::array<double, 3> position = {-47.5, 70, 80.5}, float yaw = 0, float pitch = 90) {
    std::vector<std::byte> data;
    if (name == "position" || name == "position_look") {
        for (std::size_t index = 0; index < position.size(); ++index) {
            world::fixed(data, std::bit_cast<std::uint64_t>(position[index]), 8);
            if (protocol <= 5 && index == 1) {
                world::fixed(data, std::bit_cast<std::uint64_t>(position[index] + static_cast<double>(1.62f)), 8);
            }
        }
    }
    if (name == "look" || name == "position_look") {
        world::fixed(data, std::bit_cast<std::uint32_t>(yaw), 4);
        world::fixed(data, std::bit_cast<std::uint32_t>(pitch), 4);
    }
    data.push_back(std::byte{1});
    return client(protocol, name, std::move(data));
}

inline PlayPacketEvent pose(int protocol, int id, int value) {
    std::vector<std::byte> data;
    world::integer(data, id);
    data.push_back(std::byte{6});
    int serializer = 21;
    if (protocol <= 760) {
        serializer = 18;
    } else if (protocol == 761) {
        serializer = 19;
    } else if (protocol <= 765 || protocol >= 773) {
        serializer = 20;
    }
    world::integer(data, serializer);
    world::integer(data, value);
    data.push_back(std::byte{255});
    return world::event(protocol, "entity_metadata", 0, std::move(data));
}

inline PlayPacketEvent correction(int protocol, int flags = 0, float yaw = 30, float pitch = 15) {
    std::vector<std::byte> data;
    if (protocol < 768) {
        for (const double value : {-47.5, 72.0, 80.5}) {
            world::fixed(data, std::bit_cast<std::uint64_t>(value), 8);
        }
        world::fixed(data, std::bit_cast<std::uint32_t>(yaw), 4);
        world::fixed(data, std::bit_cast<std::uint32_t>(pitch), 4);
        data.push_back(static_cast<std::byte>(flags));
        if (protocol >= 107) {
            world::integer(data, 7);
        }
        if (protocol >= 755 && protocol <= 761) {
            data.push_back(std::byte{0});
        }
    } else {
        world::integer(data, 7);
        for (const double value : {-47.5, 72.0, 80.5, 0.0, 0.0, 0.0}) {
            world::fixed(data, std::bit_cast<std::uint64_t>(value), 8);
        }
        world::fixed(data, std::bit_cast<std::uint32_t>(yaw), 4);
        world::fixed(data, std::bit_cast<std::uint32_t>(pitch), 4);
        world::fixed(data, flags, 4);
    }
    return world::event(protocol, "position", 0, std::move(data));
}

inline PlayPacketEvent teleport_confirmation(int protocol, int id = 7) {
    std::vector<std::byte> data;
    world::integer(data, id);
    if (protocol == 777) {
        for (const double value : {-47.5, 72.0, 80.5}) {
            world::fixed(data, std::bit_cast<std::uint64_t>(value), 8);
        }
        data.insert(data.end(), 8, std::byte{0});
    }
    return client(protocol, "teleport_confirm", std::move(data));
}

inline WorldTargetInput input(const pick::Service& service) {
    const auto terrain = service.terrain();
    return {terrain, service.session->targeting_snapshot(terrain ? terrain->release : std::string_view{})};
}

inline WorldBlockPosition look_down(pick::Service& service) {
    const auto source = service.terrain();
    const auto* definition = get_protocol_definition(service.protocol);
    for (int y = source->dimension.min_y + source->dimension.height - 8; y >= source->dimension.min_y; --y) {
        const auto state = source->block(-48, y, 80);
        if (state && !world_air(*state, *definition->chunks)) {
            service.send(movement(service.protocol, "position_look", {-47.5, y + 4.0, 80.5}));
            return {-48, y, 80};
        }
    }
    throw std::runtime_error("The decoded native fixture must contain a block column");
}

inline void load_corridor(pick::Service& service) {
    const auto source = world::fixture(service.protocol);
    const auto original = world::payload(source, "chunk");
    for (int x = -2; x <= 16; ++x) {
        std::vector<std::byte> data;
        world::fixed(data, static_cast<std::uint32_t>(x), 4);
        world::fixed(data, 5, 4);
        data.insert(data.end(), original.begin() + 8, original.end());
        service.send(world::event(service.protocol, "map_chunk", 0, std::move(data)));
    }
    service.wait_world(service.session->snapshot(2).observation_sequence);
}

inline void change_block(pick::Service& service, WorldBlockPosition point, int state) {
    std::vector<std::byte> data;
    world::fixed(data,
        (static_cast<std::uint64_t>(point[0]) & 0x3ffffff) << 38 | (static_cast<std::uint64_t>(point[2]) & 0x3ffffff) << 12 |
            (static_cast<std::uint64_t>(point[1]) & 4095),
        8);
    world::integer(data, state);
    service.send(world::event(service.protocol, "block_change", 0, std::move(data)));
    service.wait_world(service.session->snapshot(2).observation_sequence);
}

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
        if (value->x == cx && value->z == cz) {
            auto chunk = std::make_shared<WorldChunk>(*value);
            const auto index = (point[1] - chunk->min_y) * 256 + (point[2] - cz * 16) * 16 + point[0] - cx * 16;
            chunk->blocks.at(index) = state;
            value = std::move(chunk);
            source.chunks = std::move(chunks);
            return;
        }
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
