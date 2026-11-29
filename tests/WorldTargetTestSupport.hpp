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
    const auto x = static_cast<std::uint64_t>(point[0]) & 0x3ffffff;
    const auto y = static_cast<std::uint64_t>(point[1]) & 4095;
    const auto z = static_cast<std::uint64_t>(point[2]) & 0x3ffffff;
    world::fixed(data, x << 38 | z << 12 | y, 8);
    world::integer(data, state);
    service.send(world::event(service.protocol, "block_change", 0, std::move(data)));
    service.wait_world(service.session->snapshot(2).observation_sequence);
}

}
