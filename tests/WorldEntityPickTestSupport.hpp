// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "WorldTargetTestSupport.hpp"
#include "protocol/EntityType.hpp"

namespace m1tmc::test::entity_pick {

inline PlayPacketEvent spawn(int id, std::string_view type, std::array<double, 3> position) {
    std::int32_t type_id = 0;

    while (get_entity_type_name(772, type_id) && get_entity_type_name(772, type_id) != type) {
        ++type_id;
    }

    require(get_entity_type_name(772, type_id) == type, "The entity fixture type must exist in the supported release.");

    std::vector<std::byte> data;
    world::integer(data, id);
    data.insert(data.end(), 16, std::byte{0});
    world::integer(data, type_id);

    for (const double value : position) {
        world::fixed(data, std::bit_cast<std::uint64_t>(value), 8);
    }

    data.insert(data.end(), 10, std::byte{0});

    return world::event(772, "spawn_entity", 0, std::move(data));
}

inline PlayPacketEvent remove(int id) {
    std::vector<std::byte> data;
    world::integer(data, 1);
    world::integer(data, id);

    return world::event(772, "entity_destroy", 0, std::move(data));
}

inline PlayPacketEvent metadata(int id, std::string_view type, std::string_view name, int serializer, std::vector<std::byte> value) {
    int index = 0;

    while (index < 255 && get_entity_metadata_name(772, type, index) != name) {
        ++index;
    }

    require(index < 255, "The shape fixture must use an existing named metadata field.");

    std::vector<std::byte> data;
    world::integer(data, id);
    data.push_back(static_cast<std::byte>(index));
    world::integer(data, serializer);
    data.insert(data.end(), value.begin(), value.end());
    data.push_back(std::byte{255});

    return world::event(772, "entity_metadata", 0, std::move(data));
}

inline PlayPacketEvent scale(int id, double value) {
    std::vector<std::byte> data;
    world::integer(data, id);
    world::integer(data, 1);
    world::integer(data, 25);
    world::fixed(data, std::bit_cast<std::uint64_t>(value), 8);
    world::integer(data, 0);

    return world::event(772, "entity_update_attributes", 0, std::move(data));
}

inline WorldTargetInput input(const pick::Service& service, double height = 131.5) {
    auto source = service.terrain();

    return {source, service.session->targeting_snapshot(source->release), ClientCamera{{-47.5, height, 80.5}, {1, 0, 0}}, true};
}

class Service : public pick::Service {
public:
    void prepare_scene() {
        prepare(772, true, true);
        target::load_corridor(*this);
        send(spawn(43, "zombie", {253, 131, 80.5}));
        send(spawn(44, "zombie", {237, 132, 80.5}));
        wait_activity();
    }

    void wait_activity() const {
        const auto sequence = session->snapshot(2).observation_sequence;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);

        while (std::chrono::steady_clock::now() < deadline) {
            const auto activity = history();

            if (activity && std::any_of(activity->entries.begin(), activity->entries.end(), [&](const auto& entry) {
                return entry.source_sequence() >= sequence;
            })) {
                return;
            }

            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }

        throw std::runtime_error("The entity observation must reach the existing activity dispatcher");
    }

    std::uint64_t arm_entity() {
        auto request = binding();
        request.persistent_input = true;
        request.entity = true;

        return arm(request);
    }

    WorldTargetResult click(std::uint64_t sequence, double height = 131.5) {
        auto result = target_observed_world(input(*this, height));

        require(client_click(sequence, result), "A fresh captured entity observation must reach the existing selection request.");

        return result;
    }
};

}
