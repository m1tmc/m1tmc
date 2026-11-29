// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "WorldActivityTestSupport.hpp"
#include "codec/MinecraftFrameEncoder.hpp"
#include "research/WorldTarget.hpp"
#include "codec/PacketReader.hpp"
#include "protocol/MinecraftPacketEncoder.hpp"

#include <algorithm>

namespace m1tmc::test::pick {

class Service : public ConnectionService {
public:
    std::shared_ptr<ProxySession> session;
    int protocol = 772;
    std::uint64_t next_request = 0;

    void prepare(int selected_protocol, bool chunks = true, bool observe_release = false) {
        protocol = selected_protocol;
        options.play_log = PlayLogMode::None;
        start_events();

        session = std::make_shared<ProxySession>(boost::asio::ip::tcp::socket(io_context()), io_context(), UpstreamTarget{}, ProxyMode::OfflineIntercept, observations->dispatcher(), nullptr);
        session->enable_history();
        ProxySessionTestAccess::context(*session, protocol, ProtocolState::Configuration, 4);
        const auto source = world::fixture(protocol);

        if (protocol >= 764) {
            auto registry = world::registry(protocol, world::payload(source, "registry"));
            send(registry);
        }

        if (observe_release) {
            const auto* definition = get_protocol_definition(protocol);

            require(definition->chunks->known_pack_offer && definition->chunks->known_pack_reply,
                "Release-offer fixtures require a protocol with known-pack negotiation.");
            std::vector<std::byte> packs;
            world::integer(packs, 1);

            for (const auto* value : {"minecraft", "core", "1.21.8"}) {
                world::text(packs, value);
            }

            PlayPacketEvent offered;
            offered.original.context = {protocol, ProtocolState::Configuration, PacketDirection::ServerToClient};
            offered.original.identifier = *definition->chunks->known_pack_offer;
            offered.original.payload = packs;
            send(offered);
            offered.original.context.direction = PacketDirection::ClientToServer;
            offered.original.identifier = *definition->chunks->known_pack_reply;
            send(offered);
        }

        ProxySessionTestAccess::context(*session, protocol, ProtocolState::Play, 5);
        send(world::event(protocol, "login", 0, world::payload(source, "login")));

        if (chunks) {
            send(world::event(protocol, "map_chunk", 0, world::payload(source, "chunk")));
        }

        wait_world(session->snapshot(2).observation_sequence);
    }

    void send(const PlayPacketEvent& packet) {
        const auto data = encode_minecraft_packet({packet.original.identifier, packet.original.payload});

        require(data.has_value(), "Fixture packet must encode.");

        const auto wire = encode_minecraft_frame(*data);

        require(wire.has_value(), "Fixture frame must encode.");

        const auto forwarded = ProxySessionTestAccess::receive(*session, *wire, packet.original.context.direction);

        require(forwarded && *forwarded == *wire, "Picking must preserve exact framed packet bytes and forwarding order.");
    }

    std::shared_ptr<const WorldSnapshot> terrain() const { return observations->world_snapshot(session->snapshot(2).identity); }

    std::shared_ptr<const WorldActivitySnapshot> history() const { return observations->activity().snapshot(session->snapshot(2).identity, 5); }

    WorldPickBinding binding() const {
        const auto source = terrain();

        require(source && source->dimension.available, "The pick fixture must have observed world identity.");

        return {0, source->session, protocol, 5, source->world_name, source->dimension_sequence, source->loss_epoch, session->snapshot(2).observation_sequence};
    }

    std::uint64_t arm(WorldPickBinding request) {
        request.request = ++next_request;
        request.after_sequence = session->snapshot(2).observation_sequence;

        require(observations->activity().arm_pick(request).has_value(), "The real activity latch must accept the current fixture world.");

        return request.request;
    }

    WorldPickSnapshot pick() const { return observations->activity().pick_snapshot(); }

    void activate_client() {
        observations->activity().set_client_input(pick().binding.request, true);
    }

    bool client_click(std::uint64_t sequence, WorldTargetResult result) {
        const auto request = pick().binding.request;
        observations->activity().set_client_input(request, true);

        return observations->activity().capture_client_target(request, sequence, std::move(result));
    }

    void acknowledge_selections(std::uint64_t request, std::uint64_t sequence) {
        observations->activity().acknowledge_selections(request, sequence);
    }

    void disarm_client(std::uint64_t request) {
        if (pick().phase != WorldPickPhase::Cancelled) {
            observations->activity().disarm_client_input(request, "Selection disabled");
        }
    }

    void finish() { observations->dispatcher()->close(); }

    void change_dimension(const std::string& name) {
        const auto source = world::fixture(protocol);

        if (protocol < 769) {
            require(name == "minecraft:the_nether" || name == "minecraft:overworld", "Historical dimension fixture must name a published fixture world.");
            send(world::event(protocol, "respawn", 0, world::payload(source, name == "minecraft:the_nether" ? "respawn_nether" : "respawn_overworld")));
            wait_world(session->snapshot(2).observation_sequence);

            return;
        }

        const auto login = world::payload(source, "login");
        const auto input = world::event(protocol, "login", 0, login);
        const auto fields = decode_packet_structure({input.original.identifier, login}, input.original.context);
        const auto found = std::find_if(fields.fields.begin(), fields.fields.end(), [](const auto& field) { return field.name == "worldState"; });
        require(found != fields.fields.end(), "Dimension fixture must expose its existing decoded world state.");

        PacketReader reader{std::span(login).subspan(found->offset, found->length)};

        require(reader.read_varint() && reader.read_string(256), "Dimension fixture type and name must decode.");

        std::vector<std::byte> data;
        world::integer(data, 1);
        world::text(data, name);
        data.insert(data.end(), reader.remaining().begin(), reader.remaining().end());
        data.push_back(std::byte{0});
        send(world::event(protocol, "respawn", 0, data));
        wait_world(session->snapshot(2).observation_sequence);
    }

    void cancel(std::uint64_t request) { observations->activity().cancel_pick(request, "Pick cancelled"); }

    void wait_world(std::uint64_t sequence) const {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);

        while (std::chrono::steady_clock::now() < deadline) {
            const auto source = terrain();

            if (source && source->observation_sequence >= sequence) {
                return;
            }

            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }

        throw std::runtime_error("The real world observation dispatcher must catch up");
    }

    void wait_observations(std::uint64_t observations) const {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);

        while (std::chrono::steady_clock::now() < deadline) {
            const auto source = history();

            if (source && source->observations >= observations) {
                return;
            }

            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }

        throw std::runtime_error("Decoded client interaction must reach retained activity");
    }

    WorldPickSnapshot wait_pick() const {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);

        while (std::chrono::steady_clock::now() < deadline) {
            auto result = pick();

            if (result.phase != WorldPickPhase::Waiting) {
                return result;
            }

            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }

        throw std::runtime_error("A pending pick must complete through decoded observations");
    }
};

inline PlayPacketEvent entity_action(int protocol, int action, int id = 43, int hand = 0) {
    std::vector<std::byte> data;
    world::integer(data, id);
    world::integer(data, action);

    if (action == 2) {
        for (float value : {0.25f, 0.5f, 0.75f}) {
            world::fixed(data, std::bit_cast<std::uint32_t>(value), 4);
        }
    }

    if (action == 0 || action == 2) {
        world::integer(data, hand);
    }

    data.push_back(std::byte{0});
    PlayPacketEvent result;
    result.original.context = {protocol, ProtocolState::Play, PacketDirection::ClientToServer};
    result.original.identifier = play_packet_identifier(protocol, PacketDirection::ClientToServer, "use_entity");
    result.original.payload = std::move(data);

    return result;
}

inline PlayPacketEvent spawn(int protocol, double x = -47.25, int id = 43) {
    auto result = activity::spawn(0, x);
    result.original.context.protocol_version = protocol;
    result.original.identifier = play_packet_identifier(protocol, PacketDirection::ServerToClient, "spawn_entity");
    result.original.payload[0] = static_cast<std::byte>(id);
    std::vector<std::byte> z;
    world::fixed(z, std::bit_cast<std::uint64_t>(80.25), 8);
    std::copy(z.begin(), z.end(), result.original.payload.begin() + 35);

    return result;
}

}
