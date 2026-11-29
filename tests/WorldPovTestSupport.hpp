// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "WorldTargetTestSupport.hpp"
#include "protocol/EntityType.hpp"

namespace m1tmc::test::pov {

inline PlayPacketEvent spawn(int protocol, int id, const std::string& type = "player", std::array<double, 3> position = {-47.5, 64, 80.5}, int yaw = 0, int pitch = 0, int object_data = 0) {
    const bool separate_player = type == "player" && protocol < 764;
    const bool living = protocol < 759 && (
        type == "zombie" ||
        type == "fox" ||
        type == "cow" ||
        type == "sheep" ||
        type == "pig" ||
        type == "creeper" ||
        type == "skeleton" ||
        type == "horse" ||
        type == "villager" ||
        type == "zombie_villager" ||
        type == "pillager" ||
        type == "vindicator" ||
        type == "evoker" ||
        type == "witch"
    );
    const auto folded = [](std::string value) {
        for (auto& character : value) {
            if (character >= 'A' && character <= 'Z') {
                character += 'a' - 'A';
            }
        }

        return value;
    };
    int type_id = -1;

    for (int candidate = 0; candidate < 512; ++candidate) {
        const auto name = get_entity_type_name(protocol, candidate, !separate_player && !living);

        if (name && (
            folded(std::string(*name)) == folded(type) ||
            (protocol < 315 && *name == "EntityHorse" && type == "horse") ||
            (protocol < 315 && *name == "MinecartRideable" && type == "minecart")
        )) {
            type_id = candidate;
            break;
        }
    }

    require(separate_player || type_id >= 0, "POV fixture type must exist in the bundled protocol registry.");
    const auto packet = separate_player ? "named_entity_spawn" : living ? "spawn_entity_living" : "spawn_entity";
    std::vector<std::byte> data;
    world::integer(data, id);

    if (separate_player && protocol <= 5) {
        world::text(data, protocol == 4 ? "01010101010101010101010101010101" : "01010101-0101-0101-0101-010101010101");
        world::text(data, "Alice");

        if (protocol == 5) {
            world::integer(data, 0);
        }
    } else if (separate_player || protocol >= 107) {
        data.insert(data.end(), 16, std::byte{1});
    }

    if (!separate_player) {
        if ((protocol <= 404 && !living) || (living && protocol < 315)) {
            data.push_back(static_cast<std::byte>(type_id));
        } else {
            world::integer(data, type_id);
        }
    }

    for (const auto value : position) {
        if (protocol <= 47) {
            world::fixed(data, static_cast<std::uint32_t>(static_cast<std::int32_t>(std::floor(value * 32))), 4);
        } else {
            world::fixed(data, std::bit_cast<std::uint64_t>(value), 8);
        }
    }

    if (protocol >= 773) {
        data.push_back(std::byte{0});
    }

    data.push_back(static_cast<std::byte>(separate_player || living ? yaw : pitch));
    data.push_back(static_cast<std::byte>(separate_player || living ? pitch : yaw));

    if (!separate_player) {
        if (living || protocol >= 759) {
            data.push_back(std::byte{37});
        }

        if (!living) {
            if (protocol < 759) {
                world::fixed(data, object_data, 4);
            } else {
                world::integer(data, object_data);
            }
        }

        if (protocol < 773 && (protocol >= 107 || living || object_data > 0)) {
            data.insert(data.end(), 6, std::byte{0});
        }
    }

    if (separate_player && protocol <= 47) {
        world::fixed(data, 0, 2);
    }

    if (protocol < 573 && (separate_player || living)) {
        data.push_back(protocol <= 47 ? std::byte{127} : std::byte{255});
    }

    return world::event(protocol, packet, 0, std::move(data));
}

inline PlayPacketEvent remove(int protocol, int id) {
    std::vector<std::byte> data;

    if (protocol != 755) {
        world::integer(data, 1);
    }

    if (protocol <= 5) {
        world::fixed(data, id, 4);
    } else {
        world::integer(data, id);
    }

    return world::event(protocol, protocol == 755 ? "destroy_entity" : "entity_destroy", 0, std::move(data));
}

inline PlayPacketEvent rotate(int protocol, int id, int yaw, int pitch = 0, bool head = false) {
    std::vector<std::byte> data;

    if (protocol <= 5) {
        world::fixed(data, id, 4);
    } else {
        world::integer(data, id);
    }

    data.push_back(static_cast<std::byte>(yaw));

    if (!head) {
        data.push_back(static_cast<std::byte>(pitch));

        if (protocol > 5) {
            data.push_back(std::byte{1});
        }
    }

    return world::event(protocol, head ? "entity_head_rotation" : "entity_look", 0, std::move(data));
}

inline PlayPacketEvent move(int protocol, int id, int delta_x = 4096, int yaw = 0, int pitch = 0) {
    std::vector<std::byte> data;

    if (protocol <= 5) {
        world::fixed(data, id, 4);
    } else {
        world::integer(data, id);
    }

    if (protocol == 777) {
        world::integer(data, 1);
    }

    const int width = protocol <= 47 ? 1 : 2;
    world::fixed(data, static_cast<std::uint16_t>(delta_x), width);
    world::fixed(data, 0, width);
    world::fixed(data, 0, width);
    data.push_back(static_cast<std::byte>(yaw));
    data.push_back(static_cast<std::byte>(pitch));

    if (protocol > 5 && protocol != 777) {
        data.push_back(std::byte{1});
    }

    return world::event(protocol, "entity_move_look", 0, std::move(data));
}

inline PlayPacketEvent teleport(int protocol, int id, std::array<double, 3> position, float yaw, float pitch, int flags = 0) {
    std::vector<std::byte> data;

    if (protocol <= 5) {
        world::fixed(data, id, 4);
    } else {
        world::integer(data, id);
    }

    for (const auto value : position) {
        if (protocol <= 47) {
            world::fixed(data, static_cast<std::uint32_t>(static_cast<std::int32_t>(std::floor(value * 32))), 4);
        } else {
            world::fixed(data, std::bit_cast<std::uint64_t>(value), 8);
        }
    }

    if (protocol < 768) {
        data.push_back(static_cast<std::byte>(static_cast<int>(yaw * 256 / 360)));
        data.push_back(static_cast<std::byte>(static_cast<int>(pitch * 256 / 360)));

        if (protocol > 5) {
            data.push_back(std::byte{1});
        }

        return world::event(protocol, "entity_teleport", 0, std::move(data));
    }

    data.insert(data.end(), 24, std::byte{0});
    world::fixed(data, std::bit_cast<std::uint32_t>(yaw), 4);
    world::fixed(data, std::bit_cast<std::uint32_t>(pitch), 4);
    world::fixed(data, flags, 4);
    data.push_back(std::byte{1});

    return world::event(protocol, "entity_teleport", 0, std::move(data));
}

inline EntityRecord entity(const pick::Service& service, int id = 43) {
    const auto state = service.session->entity_snapshot("id:" + std::to_string(id), true, 1);
    require(!state.entries.empty(), "The native packet fixture must retain its entity record.");

    return state.entries.front();
}

}
