// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "CaptureEntityTestSupport.hpp"
#include "WorldFixtureSupport.hpp"
#include "app/ConnectionService.hpp"
#include "transport/ProxySession.hpp"

#include <chrono>
#include <thread>

namespace m1tmc {

struct ProxySessionTestAccess {
    static void context(ProxySession& session, std::int32_t protocol, ProtocolState state, std::uint64_t generation) {
        session.client_protocol_version = protocol;
        session.protocol_state = state;
        session.protocol_generation = generation;
    }

    static std::optional<std::vector<std::byte>> receive(ProxySession& session, std::span<const std::byte> bytes, PacketDirection direction) {
        return session.process_intercepted_data(bytes, direction);
    }

    static void publish(ProxySession& session, PlayPacketEvent event) { session.publish_event(std::move(event)); }
};

namespace test::activity {

class Service : public ConnectionService {
public:
    std::shared_ptr<ProxySession> session;

    void prepare() {
        options.play_log = PlayLogMode::None;
        start_events();

        session = std::make_shared<ProxySession>(boost::asio::ip::tcp::socket(io_context()), io_context(), UpstreamTarget{}, ProxyMode::Relay, observations->dispatcher(), nullptr);
        session->enable_history();
    }

    void observe(PlayPacketEvent input) { ProxySessionTestAccess::publish(*session, std::move(input)); }

    void finish() { observations->dispatcher()->close(); }

    std::shared_ptr<const WorldActivitySnapshot> observed(const std::string& identity = "world-connection", std::uint64_t generation = 5) const {
        return world_activity_snapshot(identity, generation);
    }

    std::shared_ptr<const WorldSnapshot> terrain() const { return observations->world_snapshot("world-connection"); }

    std::shared_ptr<const WorldActivitySnapshot> await(std::uint64_t count) const {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);

        while (std::chrono::steady_clock::now() < deadline) {
            const auto view = observed();

            if (view && view->observations >= count) {
                return view;
            }

            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }

        throw std::runtime_error("Activity did not arrive through the real observation dispatcher");
    }
};

inline PlayPacketEvent spawn(std::uint64_t sequence, double x = 0, const std::string& session = "world-connection") {
    auto input = capture_entities::spawn(sequence, x, 1, session);
    input.origin = PlayPacketOrigin::Received;
    input.protocol_generation = 5;
    input.elapsed_us = sequence * 1000;
    input.timestamp_unix_us = 1700000000000000 + input.elapsed_us;

    return input;
}

inline PlayPacketEvent movement(std::uint64_t sequence, bool teleport = false) {
    std::vector<std::byte> data;
    world::integer(data, 42);

    if (teleport) {
        for (const double value : {30.0, 64.0, 5.0}) {
            world::fixed(data, std::bit_cast<std::uint64_t>(value), 8);
        }

        data.insert(data.end(), 36, std::byte{0});
    } else {
        world::fixed(data, 4096, 2);
        world::fixed(data, 0, 2);
        world::fixed(data, 0, 2);
    }

    data.push_back(std::byte{1});
    auto input = world::event(772, teleport ? "entity_teleport" : "rel_entity_move", sequence, std::move(data));
    input.elapsed_us = sequence * 1000;
    input.timestamp_unix_us = 1700000000000000 + input.elapsed_us;

    return input;
}

inline PlayPacketEvent removal(std::uint64_t sequence) {
    return world::event(772, "entity_destroy", sequence, {std::byte{1}, std::byte{42}});
}

inline PlayPacketEvent block_change(int protocol, std::uint64_t sequence, int state) {
    std::vector<std::byte> data;
    world::fixed(data, (static_cast<std::uint64_t>(-48) & 0x3ffffff) << 38 | std::uint64_t{80} << 12 | 64, 8);
    world::integer(data, state);

    return world::event(protocol, "block_change", sequence, std::move(data));
}

}

}
