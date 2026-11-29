// SPDX-License-Identifier: MPL-2.0

#include "WorldActivityTestSupport.hpp"
#include "codec/PacketReader.hpp"

#include <condition_variable>
#include <cstdio>
#include <future>
#include <mutex>

namespace {

using m1tmc::test::require;
using m1tmc::test::activity::block_change;
using m1tmc::test::activity::movement;
using m1tmc::test::activity::removal;
using m1tmc::test::activity::Service;
using m1tmc::test::activity::spawn;
using m1tmc::test::world::block_action;
using m1tmc::test::world::event;
using m1tmc::test::world::fixture;
using m1tmc::test::world::payload;
using m1tmc::test::world::registry;

void check_entities() {
    Service service;
    service.prepare();

    service.observe(spawn(1));
    service.observe(movement(2));
    service.observe(movement(3));
    service.observe(movement(4, true));
    service.observe(removal(5));
    service.observe(spawn(6, 40));
    auto malformed = movement(7);
    malformed.original.payload.resize(2);

    service.observe(malformed);
    service.observe(movement(8));
    service.observe(movement(9, true));
    service.observe(spawn(10));
    service.finish();
    const auto view = service.observed();

    require(
        view &&
        view->observations == 10 &&
        view->entries.size() == 9 &&
        view->coalesced == 1,
        "The real session observation path must retain transitions before snapshots and merge only consecutive movement."
    );

    const auto& rows = view->entries;

    require(
        rows[0].kind == "spawn" &&
        rows[1].kind == "position" &&
        rows[1].observations == 2 &&
        rows[2].kind == "teleport" &&
        rows[3].kind == "remove" &&
        rows[4].kind == "spawn" &&
        rows[5].kind == "tracking_gap" &&
        rows[6].kind == "first_position" &&
        rows[7].kind == "superseded" &&
        rows[8].kind == "spawn",
        "Removal, tracking loss, recovery and ID reuse must remain distinct."
    );
    require(
        rows[1].sequence == 2 &&
        rows[1].last_sequence == 3 &&
        rows[1].position->x == 2 &&
        rows[1].last_elapsed_us == 3000 &&
        rows[1].timestamp_unix_us == 1700000000002000 &&
        rows[1].packet_name == "rel_entity_move" &&
        rows[1].protocol_generation == 5 &&
        rows[1].direction == m1tmc::PacketDirection::ServerToClient &&
        rows[0].origin == m1tmc::PlayPacketOrigin::Received,
        "Aggregates must preserve source timestamps, range, direction and packet provenance without inventing individual rows."
    );
    require(
        rows[0].lifetime == rows[3].lifetime &&
        rows[4].lifetime != rows[0].lifetime &&
        rows.back().lifetime != rows[4].lifetime,
        "Numeric entity IDs must retain exact, separate lifetime identities."
    );
    require(
        rows[1].source_sequence() == 3 &&
        rows[1].is_source_packet(movement(3)) &&
        !rows[1].is_source_packet(movement(2)) &&
        rows[3].is_source_packet(removal(5)),
        "Aggregated endpoint and removal provenance must identify exact source occurrences."
    );
    require(rows[7].is_source_packet(spawn(10)) && rows[8].is_source_packet(spawn(10)), "Multiple world events must support the same exact packet occurrence.");

    auto unrelated = movement(3);
    unrelated.session_id = "different-connection";

    require(!rows[1].is_source_packet(unrelated), "Reused sequence and packet numbers must not match another connection.");

    unrelated = movement(3);
    unrelated.protocol_generation = 6;

    require(!rows[1].is_source_packet(unrelated), "Packet correlation must preserve protocol generation.");

    unrelated = movement(3);
    unrelated.original.context.direction = m1tmc::PacketDirection::ClientToServer;

    require(!rows[1].is_source_packet(unrelated), "Packet correlation must preserve direction.");

    unrelated = movement(3);
    unrelated.origin = m1tmc::PlayPacketOrigin::Synthetic;

    require(!rows[1].is_source_packet(unrelated), "Synthetic lookalikes are not source evidence.");

    unrelated = movement(3);
    unrelated.timestamp_unix_us += 1000000;

    require(rows[1].is_source_packet(unrelated), "Occurrence identity must not rely on approximate timestamp matching.");

    service.stop_proxy();

    require(service.observed()->entries.size() == rows.size(), "Stopped sessions must retain explicitly historical evidence.");

    const auto old_session = service.session;
    service.prepare();
    m1tmc::ProxySessionTestAccess::publish(*old_session, spawn(11));

    service.finish();

    require(!service.observed(), "A stale session callback must never append to a replacement store.");
}

void check_blocks(int protocol) {
    Service service;
    service.prepare();
    const auto source = fixture(protocol);

    service.observe(registry(protocol, payload(source, "registry")));
    service.observe(event(protocol, "login", 2, payload(source, "login")));
    service.observe(event(protocol, "map_chunk", 3, payload(source, "chunk")));
    service.observe(block_change(protocol, 4, 1));
    service.observe(block_change(protocol, 5, 1));
    service.observe(block_change(protocol, 6, 0));
    service.observe(block_action(protocol, "block_place", 7, {-48, 64, 80}));

    for (int phase = 0; phase < 3; ++phase) {
        service.observe(block_action(protocol, "block_dig", 8 + phase, {-48, 64, 80}, phase));
    }

    service.observe(block_action(protocol, "block_dig", 11, {-48, 64, 80}, 3));
    auto malformed = block_change(protocol, 12, 1);
    malformed.original.payload.clear();

    service.observe(malformed);
    service.observe(block_change(protocol, 13, 1));
    service.finish();
    const auto view = service.observed();

    require(
        view &&
        view->entries.size() == 6 &&
        view->entries[0].kind == "block_change" &&
        view->entries[1].kind == "block_change",
        "Initial chunk publication, identical states, malformed updates and unknown baselines must not fabricate changes."
    );
    require(
        view->entries[1].current_state == 0 &&
        view->entries[1].previous_state == 1 &&
        view->entries[0].loaded_sequence == 3 &&
        view->entries[0].world_sequence == 2 &&
        view->entries[0].dimension == "minecraft:overworld",
        "Known air must remain a real confirmed state with chunk and dimension provenance."
    );
    require(
        view->entries[2].kind == "interaction_attempt" &&
        view->entries[3].kind == "dig_start" &&
        view->entries[4].kind == "dig_cancel" &&
        view->entries[5].kind == "dig_finish" &&
        !view->entries[5].current_state &&
        view->entries[2].direction == m1tmc::PacketDirection::ClientToServer,
        "Client actions must remain attempts with start/cancel/finish phases."
    );
}

void check_retention_and_isolation() {
    m1tmc::WorldActivity retained({2, 8, 3, 2});
    m1tmc::EntityTracker entities;
    const auto record = [&](m1tmc::PlayPacketEvent input) {
        input.entities = entities.record_spatial(input);

        retained.record(input);
    };

    record(spawn(1));
    const auto start = std::chrono::steady_clock::now();

    for (std::uint64_t index = 2; index < 50002; ++index) {
        auto input = movement(index);
        input.elapsed_us = index * 10;

        record(input);
    }

    auto view = retained.snapshot("world-connection", 5);

    require(
        view->observations == 50001 &&
        view->coalesced == 49999 &&
        view->entries.size() == 2,
        "High-frequency movement must stay bounded while retaining honest aggregate counts."
    );

    for (std::uint64_t sequence = 50002; sequence < 50042; ++sequence) {
        auto input = movement(sequence);
        input.elapsed_us = 2000000;

        record(input);
        auto action = m1tmc::WorldBlockObservation{};
        action.session = "world-connection";
        action.protocol_generation = 5;
        action.sequence = sequence;
        action.action = m1tmc::WorldBlockAction{{0, 0, 0}, "interact", "", {}};

        retained.record(action);
    }

    view = retained.snapshot("world-connection", 5, 4, 2);

    require(
        view->entries.size() <= 11 &&
        view->omitted_movement == 38 &&
        view->evicted > 0 &&
        view->dispatcher_drops == 4 &&
        view->dispatcher_failures == 2,
        "Movement rate limits, discrete capacity and shared transport diagnostics must be explicit."
    );

    std::size_t discrete = 0;

    for (std::size_t index = 0; index < view->entries.size(); ++index) {
        discrete += !view->entries[index].movement();

        if (index) {
            require(view->entries[index].id > view->entries[index - 1].id, "Retention must preserve observation delivery order.");
        }
    }

    require(discrete == 8, "Movement must not consume the reserved discrete event budget.");

    record(spawn(50043, 0, "other-connection"));

    require(
        retained.snapshot("other-connection", 5)->entries.size() == 2 &&
        retained.snapshot("world-connection", 5)->entries.size() == view->entries.size(),
        "Unrelated connections must have isolated histories."
    );

    auto replacement = spawn(50044);
    replacement.protocol_generation = 6;

    record(replacement);

    require(!retained.snapshot("world-connection", 5) && retained.snapshot("world-connection", 6), "Protocol generations must not share history.");

    record(spawn(50045));

    require(retained.snapshot("world-connection", 6)->protocol_generation == 6, "Late older-generation activity must not replace current history.");

    auto synthetic = spawn(50046);
    synthetic.origin = m1tmc::PlayPacketOrigin::Synthetic;
    synthetic.protocol_generation = 6;
    const auto recorded = retained.snapshot("world-connection", 6)->observations;

    record(synthetic);

    require(retained.snapshot("world-connection", 6)->observations == recorded, "Synthetic fixture metadata must not produce live activity.");

    record(spawn(50047, 0, "third-connection"));

    require(!retained.snapshot("other-connection", 5) && retained.snapshot("third-connection", 5)->evicted_sessions == 1, "Whole connection histories must also have a bounded, diagnosed retention budget.");

    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
    std::printf("50,000 decoded entity moves plus bounded burst processing: %lld ms\n", static_cast<long long>(elapsed));
}

void check_world_boundaries() {
    Service service;
    service.prepare();
    const auto source = fixture(772);

    service.observe(registry(772, payload(source, "registry")));
    service.observe(event(772, "login", 2, payload(source, "login")));
    service.observe(event(772, "map_chunk", 3, payload(source, "chunk")));
    service.observe(spawn(4));
    std::vector<std::byte> unloaded;
    m1tmc::test::world::fixed(unloaded, 80 / 16, 4);
    m1tmc::test::world::fixed(unloaded, static_cast<std::uint64_t>(-48 / 16), 4);

    service.observe(event(772, "unload_chunk", 5, unloaded));
    service.observe(block_change(772, 6, 1));
    service.observe(event(772, "map_chunk", 7, payload(source, "chunk")));
    const auto login = payload(source, "login");
    const auto login_packet = event(772, "login", 2, login);
    const auto decoded = m1tmc::decode_packet_structure({login_packet.original.identifier, login}, login_packet.original.context);
    const auto field = std::find_if(decoded.fields.begin(), decoded.fields.end(), [](const auto& item) {
        return item.name == "worldState";
    });

    require(field != decoded.fields.end(), "Fixture dimension identity must be decoded by the existing infrastructure.");

    m1tmc::PacketReader reader{std::span(login).subspan(field->offset, field->length)};

    require(reader.read_varint() && reader.read_string(256), "Fixture dimension type and name must decode.");

    std::vector<std::byte> respawn;
    m1tmc::test::world::integer(respawn, 1);
    m1tmc::test::world::text(respawn, "minecraft:the_nether");
    respawn.insert(respawn.end(), reader.remaining().begin(), reader.remaining().end());
    respawn.push_back(std::byte{0});

    service.observe(event(772, "respawn", 8, respawn));
    service.observe(spawn(9));
    service.observe(block_action(772, "block_place", 10, {-48, 64, 80}));
    service.finish();
    const auto view = service.observed();

    require(
        view &&
        view->entries.front().dimension == "minecraft:overworld" &&
        view->entries.front().world_sequence == 2 &&
        view->entries.back().dimension == "minecraft:the_nether" &&
        view->entries.back().world_sequence == 8,
        "Retained events must keep their original dimensions across respawn boundaries."
    );

    std::optional<std::uint64_t> first_lifetime;
    std::optional<std::uint64_t> next_lifetime;

    for (const auto& row : view->entries) {
        require(row.kind != "block_change" && row.kind != "remove", "Unloads, reload snapshots and dimension changes must not invent block changes or entity removals.");

        if (row.kind == "world_reset") {
            require(row.dimension == "minecraft:overworld" && row.world_sequence == 2, "Closed entity mappings must retain their previous world identity.");
        }

        if (row.kind == "spawn" && row.sequence == 4) {
            first_lifetime = row.lifetime;
        }

        if (row.kind == "spawn" && row.sequence == 9) {
            next_lifetime = row.lifetime;
        }
    }

    require(
        first_lifetime &&
        next_lifetime &&
        first_lifetime != next_lifetime,
        "Dimension changes must close entity lifetimes before numeric ID reuse."
    );
}

void check_tracking_capacity() {
    m1tmc::EntityTracker entities({1, 0, 0});
    m1tmc::WorldActivity retained;
    auto first = spawn(1);
    first.entities = entities.record_spatial(first);

    retained.record(first);
    auto next = spawn(2);
    next.original.payload[0] = std::byte{43};
    next.entities = entities.record_spatial(next);

    retained.record(next);

    auto view = retained.snapshot("world-connection", 5);

    require(
        view->entries.size() == 3 &&
        view->entries[1].kind == "tracking_evicted" &&
        view->entries[1].entity == 42 &&
        view->entries[2].kind == "spawn",
        "Entity capacity loss must not be reported as actual removal, even with tracker history disabled."
    );
}

void check_shutdown_drain() {
    Service service;
    service.prepare();
    const auto source = fixture(772);

    service.observe(registry(772, payload(source, "registry")));
    service.observe(event(772, "login", 2, payload(source, "login")));
    service.observe(event(772, "map_chunk", 3, payload(source, "chunk")));
    service.observe(block_change(772, 4, 1));
    service.stop_proxy();
    const auto view = service.observed();

    require(
        view &&
        view->entries.size() == 1 &&
        view->entries.front().kind == "block_change",
        "Shutdown must drain received block observations before stopping the tracker."
    );
}

void check_observation_delivery_lifetime() {
    boost::asio::io_context context;
    const auto owner = std::this_thread::get_id();
    std::size_t delivered = 0;
    const auto source = fixture(772);
    std::mutex completion_mutex;
    std::condition_variable completion_ready;
    std::uint64_t completed = 0;
    m1tmc::ConnectionObservations::Outputs outputs;
    outputs.packets = [&](const auto& event) {
        {
            std::lock_guard lock(completion_mutex);
            completed = event.sequence;
        }

        completion_ready.notify_one();
    };

    auto observations = std::make_unique<m1tmc::ConnectionObservations>(context, outputs);
    const auto publish = [&](m1tmc::PlayPacketEvent input) {
        const auto sequence = input.sequence;

        require(observations->dispatcher()->publish(std::move(input)), "Fixture observations must fit the dispatcher.");

        std::unique_lock lock(completion_mutex);

        require(completion_ready.wait_for(lock, std::chrono::seconds(5), [&] {
            return completed >= sequence;
        }),
                "World observation delivery must complete before its existing five-second deadline.");
    };

    publish(registry(772, payload(source, "registry")));
    publish(event(772, "login", 2, payload(source, "login")));
    publish(event(772, "map_chunk", 3, payload(source, "chunk")));
    observations->set_block_observer([&](const auto&) {
        require(std::this_thread::get_id() == owner, "Block callbacks must execute on the connection context, not the decoder worker.");

        ++delivered;
    });

    publish(block_change(772, 4, 1));
    context.poll();

    require(delivered == 1, "Registering an observer after startup must enable delivery.");

    observations->set_block_observer({});

    publish(block_change(772, 5, 2));
    context.restart();
    context.poll();

    require(delivered == 1, "Removing an observer must stop callback delivery without stopping collection.");

    observations->set_block_observer([&](const auto&) {
        ++delivered;
    });

    publish(block_change(772, 6, 3));
    observations->set_block_observer([&](const auto& event) {
        require(event.sequence == 7, "A replacement observer must not receive callbacks queued for the old registration.");

        ++delivered;
        observations->set_block_observer({});
    });
    context.restart();
    context.poll();

    require(delivered == 1, "Replacing a callback must invalidate already queued delivery independently of session shutdown.");

    publish(block_change(772, 7, 4));
    context.restart();
    context.poll();

    require(delivered == 2, "A current callback must be able to unregister itself safely.");

    observations->set_block_observer([&](const auto&) {
        ++delivered;
    });

    publish(block_change(772, 8, 5));
    const auto old_dispatcher = observations->dispatcher();
    observations->stop();

    require(
        !observations->running() &&
        !observations->dispatcher() &&
        !observations->world_snapshot("world-connection") &&
        observations->activity_snapshot("world-connection", 5)->entries.size() == 5,
        "Stopping must release terrain while retaining recorded activity."
    );

    context.restart();
    context.poll();

    require(delivered == 2, "Stopping must invalidate queued callbacks while the observation pipeline remains alive.");

    observations->set_block_observer([&](const auto&) {
        ++delivered;
    });
    observations->stop();
    context.restart();
    context.poll();

    require(delivered == 2, "Stopped observation delivery must remain invalid after observer registration and repeated stop.");

    {
        std::lock_guard lock(completion_mutex);
        completed = 0;
    }

    observations = std::make_unique<m1tmc::ConnectionObservations>(context, outputs);

    require(observations->running() && !old_dispatcher->publish(block_change(772, 9, 6)), "A replacement pipeline must start independently while old dispatchers reject new observations.");

    publish(registry(772, payload(source, "registry")));
    publish(event(772, "login", 2, payload(source, "login")));
    publish(event(772, "map_chunk", 3, payload(source, "chunk")));
    observations->set_block_observer([&](const auto&) {
        ++delivered;
    });

    publish(block_change(772, 10, 6));
    context.restart();
    context.poll();

    require(delivered == 3, "A replacement pipeline must deliver its own current block observations.");

    publish(block_change(772, 11, 7));
    observations.reset();
    context.restart();
    context.poll();

    require(delivered == 3, "Queued callbacks must be invalidated before their owning observation pipeline is destroyed.");
}

void check_dispatcher_overflow() {
    std::promise<void> started;
    std::promise<void> release;
    auto resume = release.get_future().share();
    bool first = true;
    m1tmc::PlayPacketEventDispatcher dispatcher([&](const auto&) {
        if (first) {
            started.set_value();
            first = false;
        }

        resume.wait();
    }, 1, 1024);

    require(dispatcher.publish(spawn(1)), "The first small observation must fit.");

    started.get_future().wait();

    require(dispatcher.publish(spawn(2)) && !dispatcher.publish(spawn(3)), "A blocked sink must have a bounded, counted queue.");

    release.set_value();
    dispatcher.close();

    require(dispatcher.dropped_events() == 1, "Dispatcher overflow must remain visible.");

    m1tmc::PlayPacketEventDispatcher bounded([](const auto&) {}, 5, 1024);

    require(bounded.publish(spawn(1)), "A normal observation must fit the dispatcher byte budget.");

    auto wide = spawn(2);

    auto batch = std::make_shared<m1tmc::EntitySpatialBatch>();
    batch->activity.resize(100);
    wide.entities = batch;

    require(!bounded.publish(wide), "Entity activity attached to packet events must count against the existing dispatcher byte budget.");

    bounded.close();
}

}

int main() {
    try {
        check_entities();

        for (int protocol : {769, 770, 771, 772}) {
            check_blocks(protocol);
        }

        check_retention_and_isolation();
        check_world_boundaries();
        check_tracking_capacity();
        check_shutdown_drain();
        check_observation_delivery_lifetime();
        check_dispatcher_overflow();
        std::puts("PASS: observed world activity, provenance, lifetime isolation, bounded movement and retention");

        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());

        return 1;
    }
}
