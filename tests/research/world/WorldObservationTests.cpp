// SPDX-License-Identifier: MPL-2.0

#include "WorldPovTestSupport.hpp"
#include "protocol/BlockState.hpp"
#include "protocol/LocalGeometry.hpp"

#include <future>
#include <iostream>

namespace {

using m1tmc::test::require;
namespace world = m1tmc::test::world;

class DispatchService : public m1tmc::test::pick::Service {
public:
    m1tmc::PlayPacketDispatchProgress progress() const {
        return observations->progress();
    }

    void await_dispatch() const {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);

        while (std::chrono::steady_clock::now() < deadline) {
            const auto state = progress();

            if (state.completed == state.accepted) {
                return;
            }

            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }

        throw std::runtime_error("Observation stalled before queued work completed");
    }
};

void check_cold_metadata() {
    require(!m1tmc::available_block_states(), "Cold observation must start without initialized material metadata.");

    auto loading = std::async(std::launch::async, [] {
        return m1tmc::builtin_block_states();
    });
    DispatchService service;
    service.prepare(47);
    std::vector<std::byte> update;
    world::fixed(update, (static_cast<std::uint64_t>(-44) & 0x3ffffff) << 38 | std::uint64_t{90} << 26 | 88, 8);
    world::integer(update, 16);

    service.send(world::event(47, "block_change", 0, std::move(update)));
    service.wait_world(service.session->snapshot(1).observation_sequence);

    require(loading.wait_for(std::chrono::seconds(0)) != std::future_status::ready, "World updates must finish while the full bundled metadata catalog is still being validated.");
    require(service.terrain()->block_updates == 1, "The cold regression must traverse the actual changed-block observer.");
    require(!m1tmc::available_local_geometry(47, "1.8.9"), "Observation must not initialize optional geometry.");

    service.send(m1tmc::test::pov::spawn(47, 43));
    const auto initial = service.progress().completed;

    for (int frame = 0; frame < 160; ++frame) {
        service.send(m1tmc::test::target::movement(47, "position_look", {-47.5 + frame / 16.0, 70, 80.5}));
        std::vector<std::byte> movement;
        world::integer(movement, 43);
        movement.insert(movement.end(), {std::byte{32}, std::byte{0}, std::byte{0}, std::byte{1}});

        service.send(world::event(47, "rel_entity_move", 0, std::move(movement)));

        if (frame % 8 == 0) {
            service.send(world::event(47, "map_chunk", 0, world::payload(world::fixture(47), "chunk")));
        }

        service.await_dispatch();
    }

    service.finish();
    const auto progress = service.progress();
    const auto state = service.session->entity_snapshot({}, false, 128);

    require(
        progress.completed == progress.accepted &&
        progress.completed > initial + 160 &&
        progress.queued_events == 0,
        "Sustained terrain and movement must progress through framing, observation and publication with bounded storage."
    );
    require(
        state.local_player &&
        state.local_player->position &&
        state.local_player->position->x > -38,
        "The entity tracker must retain the final live player position while metadata loads."
    );

    const auto remote = std::ranges::find_if(state.entries, [](const auto& entity) {
        return entity.id == 43;
    });

    require(
        remote != state.entries.end() &&
        remote->position &&
        remote->position->x > 100,
        "Remote entity movement must remain current throughout sustained terrain loading."
    );
    require(service.terrain()->loaded_chunks == 1 && loading.get(), "Existing terrain and verified metadata must both complete.");
}

void check_loss_recovery(int protocol) {
    const auto source = world::fixture(protocol);
    m1tmc::WorldTracker tracker;

    if (protocol >= 764) {
        tracker.record(world::registry(protocol, world::payload(source, "registry")));
    }

    tracker.record(world::event(protocol, "login", 2, world::payload(source, "login")));
    tracker.record(world::event(protocol, "map_chunk", 3, world::payload(source, "chunk")));

    const auto previous = tracker.snapshot("world-connection");

    require(
        previous &&
        previous->dimension.available &&
        !previous->chunks.empty(),
        "Recovery requires real observed terrain."
    );

    tracker.record_loss();

    require(tracker.snapshot("world-connection")->chunks.empty(), "Loss must immediately remove all old terrain.");

    tracker.record(world::event(protocol, "map_chunk", 4, world::payload(source, "chunk")));

    require(!tracker.snapshot("world-connection")->dimension.available, "A chunk alone cannot prove dimension continuity.");

    auto proof = std::make_shared<m1tmc::EntitySpatialBatch>();
    proof->dimension = previous->world_name;
    proof->world_sequence = previous->dimension_sequence + 1;
    auto movement = world::event(protocol, "map_chunk", 5, world::payload(source, "chunk"));
    movement.entities = proof;

    tracker.record(movement);

    require(!tracker.snapshot("world-connection")->dimension.available, "Another World lifetime cannot restore old dimension context.");

    proof = std::make_shared<m1tmc::EntitySpatialBatch>(*proof);
    proof->world_sequence = previous->dimension_sequence;
    movement.entities = proof;
    movement.injected = true;

    tracker.record(movement);

    require(!tracker.snapshot("world-connection")->dimension.available, "Injected evidence cannot restore live ownership.");

    movement.injected = false;
    movement.sequence = 6;

    tracker.record(movement);

    const auto recovered = tracker.snapshot("world-connection");

    require(
        recovered->dimension.available &&
        recovered->loaded_chunks == 1 &&
        recovered->loss_epoch > previous->loss_epoch &&
        recovered->chunks.front()->loaded_sequence == 6,
        "Authoritative matching continuity must accept fresh chunks without reconnecting or restoring old terrain."
    );
    require(previous->chunks.front()->loaded_sequence == 3, "Historical snapshots must remain immutable.");

    tracker.record_loss();
    movement.protocol_generation = 6;

    tracker.record(movement);

    require(!tracker.snapshot("world-connection")->dimension.available, "Protocol replacement must require fresh identity.");
}

}

int main() {
    try {
        check_cold_metadata();

        for (const int protocol : {5, 47, 393, 755, 772, 775, 777}) {
            check_loss_recovery(protocol);
        }

        std::cout << "PASS: cold metadata, sustained observation and safe continuity recovery\n";

        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';

        return 1;
    }
}
