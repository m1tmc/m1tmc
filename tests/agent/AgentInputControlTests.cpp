// SPDX-License-Identifier: MPL-2.0

#include "WorldFixtureSupport.hpp"
#include "WorldEntityPickTestSupport.hpp"
#include "WorldMousePickTestSupport.hpp"
#include "agent/AgentSocketTestSupport.hpp"
#include "app/ConnectionService.hpp"
#include "codec/MinecraftFrameEncoder.hpp"
#include "protocol/HandshakePacketEncoder.hpp"
#include "protocol/MinecraftPacketEncoder.hpp"

#include <boost/asio/local/stream_protocol.hpp>
#include <boost/asio/read.hpp>
#include <boost/asio/write.hpp>

#include <bit>
#include <cstdio>
#include <thread>

namespace {

using namespace std::chrono_literals;
using boost::asio::buffer;
using boost::asio::ip::address_v4;
using boost::asio::ip::tcp;
using m1tmc::test::require;

class InputControlService : public m1tmc::ConnectionService {
public:
    void prepare(const tcp::endpoint& upstream, const std::filesystem::path& socket) {
        options.play_log = m1tmc::PlayLogMode::None;
        options.agent_socket = socket;
        start_agent();
        start_events();
        proxy = std::make_unique<m1tmc::ProxyServer>(io_context(), tcp::endpoint(address_v4::loopback(), 0),
            m1tmc::UpstreamTarget{"127.0.0.1", upstream.port(), upstream}, m1tmc::ProxyMode::OfflineIntercept,
            observations->dispatcher(), keys);
        proxy->enable_history();
        proxy->start();
    }

    tcp::endpoint endpoint() const {
        return proxy->listen_endpoint();
    }

    void replace_observations() {
        start_events();
    }

    m1tmc::AgentInput bind_input(const std::string& session) {
        m1tmc::AgentKey key{42, {}, {}};
        key.fingerprint.fill(std::byte{0x31});
        key.shared_secret.fill(std::byte{0x72});
        m1tmc::AgentInput input;
        input.fingerprint = key.fingerprint;
        input.token = m1tmc::sha256_digest(key.shared_secret).value();
        input.release = "1.21.8";

        require(keys->store(key) && keys->take(key.fingerprint, session).has_value(), "Synthetic input credentials must bind to the actual accepted session.");

        key.clear_secret();

        return input;
    }
};

void wait_until(InputControlService& service, const std::function<bool()>& ready, std::string_view operation) {
    const auto deadline = std::chrono::steady_clock::now() + 3s;

    while (!ready() && std::chrono::steady_clock::now() < deadline) {
        service.io_context().restart();
        service.io_context().run_for(5ms);
    }

    require(ready(), std::string(operation) + " timed out.");
}

template<typename Start>
void complete_socket_operation(boost::asio::io_context& context, const std::string& operation, Start start) {
    auto result = std::make_shared<std::optional<boost::system::error_code>>();
    start([result](const boost::system::error_code& error) { *result = error; });

    const auto deadline = std::chrono::steady_clock::now() + 3s;
    context.restart();

    while (!result->has_value()) {
        require(std::chrono::steady_clock::now() < deadline && context.run_one_until(deadline) != 0, operation + " timed out.");
    }

    const auto& error = result->value();
    require(!error, operation + " failed, error=" + error.category().name() + ':' + std::to_string(error.value()) + " (" + error.message() + ").");
}

template<typename Socket>
void connect(boost::asio::io_context& context, Socket& socket, const typename Socket::endpoint_type& endpoint, const std::string& operation) {
    complete_socket_operation(context, operation, [&](auto done) {
        socket.async_connect(endpoint, done);
    });
}

template<typename Socket>
void write_bytes(boost::asio::io_context& context, Socket& socket, const std::shared_ptr<std::vector<std::byte>>& bytes, const std::string& operation) {
    complete_socket_operation(context, operation, [&](auto done) {
        boost::asio::async_write(socket, buffer(*bytes), [bytes, done](const auto& error, std::size_t) { done(error); });
    });
}

void forward_frame(boost::asio::io_context& context, tcp::socket& sender, tcp::socket& receiver, std::vector<std::byte> frame, std::string_view packet) {
    auto sent = std::make_shared<std::vector<std::byte>>(std::move(frame));
    auto received = std::make_shared<std::vector<std::byte>>(sent->size());
    const std::string name(packet);

    write_bytes(context, sender, sent, "Sending " + name);
    complete_socket_operation(context, "Receiving forwarded " + name, [&](auto done) {
        boost::asio::async_read(receiver, buffer(*received), [received, done](const auto& error, std::size_t) { done(error); });
    });

    require(*sent == *received, "The proxy changed the forwarded " + name + " frame.");
}

void forward_packet(boost::asio::io_context& context, tcp::socket& sender, tcp::socket& receiver, std::int32_t id, std::vector<std::byte> payload, std::string_view name) {
    const auto packet = m1tmc::encode_minecraft_packet({id, std::move(payload)}).value();
    forward_frame(context, sender, receiver, m1tmc::encode_minecraft_frame(packet).value(), name);
}

m1tmc::AgentInputControl exchange(InputControlService& service, const std::filesystem::path& socket, const m1tmc::AgentInput& input) {
    std::vector<std::byte> bytes{std::byte{'M'}, std::byte{'1'}, std::byte{'I'}, input.target ? std::byte{'3'} : std::byte{'2'}};
    bytes.insert(bytes.end(), input.fingerprint.begin(), input.fingerprint.end());
    bytes.insert(bytes.end(), input.token.begin(), input.token.end());

    for (auto value : {input.request, input.sequence, input.timestamp_ms}) {
        m1tmc::test::world::fixed(bytes, value, 8);
    }

    for (const auto* vector : {&input.origin, &input.direction}) {
        for (auto value : *vector) {
            m1tmc::test::world::fixed(bytes, std::bit_cast<std::uint64_t>(value), 8);
        }
    }

    for (auto character : input.release) {
        bytes.push_back(static_cast<std::byte>(character));
    }

    bytes.resize(172);

    for (auto value : {input.control_revision, input.active_request, input.dropped_observations}) {
        m1tmc::test::world::fixed(bytes, value, 8);
    }

    require(bytes.size() == m1tmc::AGENT_INPUT_BYTE_COUNT, "The Java input-control wire layout must match the native receiver.");

    if (input.target) {
        const auto& hit = *input.target;
        m1tmc::test::world::fixed(bytes, hit.world_sequence, 8);
        m1tmc::test::world::fixed(bytes, static_cast<std::uint32_t>(hit.dimension), 4);
        m1tmc::test::world::fixed(bytes, static_cast<std::uint32_t>(hit.player_id), 4);
        m1tmc::test::world::fixed(bytes, static_cast<std::uint32_t>(hit.kind), 4);
        const auto coordinates = hit.kind == m1tmc::ClientTargetKind::Entity ? m1tmc::WorldBlockPosition{hit.entity_id, 0, 0} : hit.block;
        for (const auto coordinate : coordinates) {
            m1tmc::test::world::fixed(bytes, static_cast<std::uint32_t>(coordinate), 4);
        }
        for (const auto component : hit.point) {
            m1tmc::test::world::fixed(bytes, std::bit_cast<std::uint64_t>(component), 8);
        }
        m1tmc::test::world::fixed(bytes, hit.entity_lifetime, 8);
        require(bytes.size() == m1tmc::AGENT_TARGET_INPUT_BYTE_COUNT, "The target frame must use the existing M1I3 wire layout.");
    }

    auto& context = service.io_context();
    boost::asio::local::stream_protocol::socket client(context);
    const auto operation = "input control for request " + std::to_string(input.request) + ", sequence " + std::to_string(input.sequence) + ", revision " + std::to_string(input.control_revision) + ", active request " + std::to_string(input.active_request);

    connect(context, client, boost::asio::local::stream_protocol::endpoint(socket.string()), "Connecting for " + operation);
    write_bytes(context, client, std::make_shared<std::vector<std::byte>>(std::move(bytes)), "Sending " + operation);

    std::vector<std::byte> response(input.target ? 32 : 16);
    m1tmc::test::read_agent_reply(context, client, response, "Reading acknowledgement for " + operation);
    m1tmc::AgentInputControl control;

    for (std::size_t index = 0; index < 8; ++index) {
        control.revision = (control.revision << 8) | std::to_integer<std::uint64_t>(response[index]);
        control.request = (control.request << 8) | std::to_integer<std::uint64_t>(response[8 + index]);
        if (input.target) {
            control.world_sequence = (control.world_sequence << 8) | std::to_integer<std::uint64_t>(response[16 + index]);
            control.entity_lifetime = (control.entity_lifetime << 8) | std::to_integer<std::uint64_t>(response[24 + index]);
        }
    }

    return control;
}

void check_mixed_clicks(InputControlService& service, const std::filesystem::path& socket, m1tmc::AgentInput input) {
    const auto request = input.active_request;
    const auto scene = service.targeting_snapshot(1);
    require(scene.player && scene.entities.size() == 1, "The crosshair fixture needs its observed player and remote entity.");
    m1tmc::ClientTarget block;
    block.kind = m1tmc::ClientTargetKind::Block;
    block.player_id = scene.player->id;
    block.block = {253, 131, 80};
    block.point = {253, 131.5, 80.5};

    input.target = block;
    const auto context = exchange(service, socket, input);
    require(context.world_sequence == scene.world_sequence && context.world_sequence != 0, "The authenticated client must receive the observed world identity.");
    block.world_sequence = context.world_sequence;

    auto entity = block;
    entity.kind = m1tmc::ClientTargetKind::Entity;
    entity.entity_id = scene.entities.front().id;
    entity.point = {200, 131.5, 80.5};
    input.target = entity;
    entity.entity_lifetime = exchange(service, socket, input).entity_lifetime;
    require(entity.entity_lifetime == scene.entities.front().lifetime && entity.entity_lifetime != 0, "The crosshair must acknowledge the observed entity lifetime before selection.");

    input.request = request;
    input.origin = {-47.5, 131.5, 80.5};
    input.direction = {1, 0, 0};
    const auto click = [&](std::optional<m1tmc::ClientTarget> target) {
        input.target = target;
        ++input.sequence;
        input.timestamp_ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
        const auto reply = exchange(service, socket, input);
        require(reply.request == request && reply.revision == input.control_revision, "Successive mixed clicks must retain one authenticated capture lease.");
    };

    auto miss = block;
    miss.kind = m1tmc::ClientTargetKind::Missing;
    auto old_world = block;
    --old_world.world_sequence;
    auto old_entity = entity;
    ++old_entity.entity_lifetime;
    click(block);
    click(entity);
    click(miss);
    click({});
    click(old_world);
    click(old_entity);
    click(block);

    const auto captured = service.world_pick_snapshot();
    const auto& queue = captured.client_inputs;
    require(captured.phase == m1tmc::WorldPickPhase::Waiting && queue.size() == 7, "Mixed capture must retain all attempts in click order and stay armed.");
    for (const int index : {0, 6}) {
        require(queue[index].target->client_confirmed && queue[index].target->selectable && queue[index].target->intersections.front().block == block.block, "The reported block must win even with a closer entity on the camera ray.");
    }
    require(queue[1].target->client_confirmed && queue[1].target->selectable && queue[1].target->intersections.front().entity->lifetime == entity.entity_lifetime, "The same request must select the report's exact entity lifetime.");
    for (const int index : {2, 3, 4, 5}) {
        require(!queue[index].target->selectable && queue[index].target->intersections.empty(), "Misses, ray-only clicks and stale world or lifetime evidence must never produce a substitute target.");
    }

    service.acknowledge_world_selections(request + 1, queue.back().sequence);
    require(service.world_pick_snapshot().client_inputs.size() == 7, "A foreign acknowledgement must leave the mixed queue intact.");
    service.acknowledge_world_selections(request, queue[1].sequence);
    require(service.world_pick_snapshot().client_inputs.front().sequence == queue[2].sequence, "Only acknowledged mixed attempts may leave the queue.");
}

void check_controls(bool region, bool entity = false) {
    m1tmc::test::AgentSocketDirectory directory("m1ic-");
    InputControlService service;
    auto& context = service.io_context();
    tcp::acceptor upstream(context, {address_v4::loopback(), 0});
    const auto socket = directory.socket_path();
    service.prepare(upstream.local_endpoint(), socket);
    tcp::socket client(context), peer(context);
    connect(context, client, service.endpoint(), "Connecting to the local listener");
    complete_socket_operation(context, "Accepting the local upstream connection", [&](auto done) {
        upstream.async_accept(peer, done);
    });

    const auto* protocol = m1tmc::get_protocol_definition(772);
    const auto target = upstream.local_endpoint();
    const auto handshake = m1tmc::encode_handshake_packet({772, target.address().to_string(), target.port(), m1tmc::HandshakeIntent::Login}).value();
    forward_frame(context, client, peer, m1tmc::encode_minecraft_frame(handshake).value(), "handshake");
    auto login = m1tmc::test::encode_minecraft_string("Tester");
    login.resize(login.size() + 16);
    forward_packet(context, client, peer, 0, std::move(login), "login start");

    const auto require_state = [&](m1tmc::ProtocolState expected, std::string_view name) {
        const auto sessions = service.session_snapshots();
        require(sessions.size() == 1 && sessions.front().state == expected, "The fixture must enter " + std::string(name) + '.');
    };
    require_state(m1tmc::ProtocolState::Login, "Login");

    std::vector<std::byte> success(16);
    m1tmc::test::world::text(success, "Tester");
    success.push_back(std::byte{0});

    if (protocol->login_layout.strict_error_handling) {
        success.push_back(std::byte{0});
    }

    forward_packet(context, peer, client, protocol->login.success, std::move(success), "login success");
    forward_packet(context, client, peer, *protocol->login.acknowledged, {}, "login acknowledgement");
    require_state(m1tmc::ProtocolState::Configuration, "Configuration");

    std::vector<std::byte> packs;
    m1tmc::test::world::integer(packs, 1);

    for (const auto* value : {"minecraft", "core", "1.21.8"}) {
        m1tmc::test::world::text(packs, value);
    }

    forward_packet(context, peer, client, *protocol->chunks->known_pack_offer, packs, "known pack offer");
    forward_packet(context, client, peer, *protocol->chunks->known_pack_reply, packs, "known pack reply");
    const auto fixture = m1tmc::test::world::fixture(772);
    forward_packet(context, peer, client, protocol->chunks->registry_data, m1tmc::test::world::payload(fixture, "registry"), "registry data");
    forward_packet(context, peer, client, *protocol->finish_configuration, {}, "finish configuration");
    forward_packet(context, client, peer, *protocol->finish_configuration, {}, "finish configuration acknowledgement");
    require_state(m1tmc::ProtocolState::Play, "Play");
    const auto world_login = m1tmc::test::world::event(772, "login", 0, m1tmc::test::world::payload(fixture, "login"));
    forward_packet(context, peer, client, world_login.original.identifier, world_login.original.payload, "world login");
    wait_until(service, [&] {
        const auto world = service.world_snapshot(1);

        return world && world->dimension.available && !world->world_name.empty() && world->release == "1.21.8";
    }, "Waiting for the observed world and dimension");

    const auto source = service.world_snapshot(1);
    m1tmc::WorldPickBinding binding{1, source->session, source->protocol, source->protocol_generation, source->world_name, source->dimension_sequence, source->loss_epoch};
    binding.persistent_input = true;
    binding.region = region;
    binding.entity = entity;
    auto input = service.bind_input(source->session);

    if (region || entity) {
        std::fputs("Sending and draining distant target geometry frames.\n", stderr);
        std::fflush(stderr);
        const auto chunk = m1tmc::test::world::payload(fixture, "chunk");

        for (int x = -3; x <= 16; ++x) {
            std::vector<std::byte> data;
            m1tmc::test::world::fixed(data, static_cast<std::uint32_t>(x), 4);
            m1tmc::test::world::fixed(data, 5, 4);
            data.insert(data.end(), chunk.begin() + 8, chunk.end());
            const auto event = m1tmc::test::world::event(772, "map_chunk", 0, std::move(data));
            forward_packet(context, peer, client, event.original.identifier, event.original.payload, "chunk x=" + std::to_string(x) + ", z=5");
        }

        std::vector<std::byte> data;
        m1tmc::test::world::fixed(data, (std::uint64_t{253} << 38) | (std::uint64_t{80} << 12) | 131, 8);
        m1tmc::test::world::integer(data, 1);
        const auto event = m1tmc::test::world::event(772, "block_change", 0, std::move(data));
        forward_packet(context, peer, client, event.original.identifier, event.original.payload, "distant block update");
        wait_until(service, [&] {
            const auto world = service.world_snapshot(1);

            return world && world->block(253, 131, 80) == 1;
        }, "Waiting for the observed distant block");
    }

    if (entity) {
        const auto event = m1tmc::test::entity_pick::spawn(43, "zombie", {200, 131, 80.5});
        forward_packet(context, peer, client, event.original.identifier, event.original.payload, "distant entity spawn");
        wait_until(service, [&] { return !service.targeting_snapshot(1).entities.empty(); }, "Waiting for the observed distant entity");
    }

    std::fputs("Exchanging input control commands and acknowledgements.\n", stderr);
    std::fflush(stderr);
    const auto armed = service.arm_world_pick(1, binding);

    require(armed.has_value(), "The real service must arm its accepted observed world: " + (armed ? std::string{} : armed.error()));

    auto control = exchange(service, socket, input);

    require(
        control.request == 1 &&
        service.world_pick_snapshot().capture_pending &&
        !service.world_pick_snapshot().client_input,
        "Issuing an arm command must not claim that client capture is already active."
    );

    input.release = "1.21.7";

    require(exchange(service, socket, input).request == control.request, "A verified client release sharing the observed protocol must not be confused with the server's geometry release.");

    input.release = "1.21.8";
    input.control_revision = control.revision;
    input.active_request = control.request;
    input.dropped_observations = region || entity ? 0 : 4;
    exchange(service, socket, input);

    require(service.world_pick_snapshot().client_input && service.world_pick_snapshot().dropped_input == input.dropped_observations, "The applied arm acknowledgement and dropped observations must reach World selection state.");

    if (region || entity) {
        input.request = 1;
        input.origin = {-47.5, 131.5, 80.5};
        input.direction = {1, 0, 0};

        for (std::uint64_t sequence = 1; sequence <= 4; ++sequence) {
            input.sequence = sequence;
            input.timestamp_ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
            const auto active = exchange(service, socket, input);

            require(active.request == 1 && active.revision == control.revision, "Each authenticated click must keep the same capture revision armed.");
        }

        const auto selected = service.world_pick_snapshot();

        if (entity) {
            require(
                selected.client_inputs.size() == 4 &&
                selected.client_inputs.front().target->selectable &&
                selected.client_inputs.back().target->intersections.front().entity->id == 43 &&
                selected.client_inputs.front().target->intersections.front().distance > 200,
                "Actual authenticated socket clicks must target observed entity boxes at extended range in the same armed request."
            );

        } else {
            require(
                selected.completed_regions.size() == 2 &&
                selected.completed_regions.front().corners[0]->distance > 300 &&
                selected.completed_regions.back().corners[1]->position == m1tmc::WorldBlockPosition{253, 131, 80},
                "Actual authenticated socket observations must raycast distant blocks and preserve two regions without UI polling."
            );
        }

        auto stale = input;
        --stale.control_revision;
        stale.sequence = 5;
        exchange(service, socket, stale);

        require(service.world_pick_snapshot().client_input && service.world_pick_snapshot().input_sequence == 4, "Stale controls must neither capture a corner nor regress acknowledged Region capture.");

        input.sequence = 0;
        input.request = 0;
    }

    service.cancel_world_pick(1, "Disabled by user");

    require(service.world_pick_snapshot().phase == m1tmc::WorldPickPhase::Disarming, "Disable must remain pending while input may still be captured.");

    auto disabled = exchange(service, socket, input);

    require(
        disabled.revision > control.revision &&
        !disabled.request &&
        service.world_pick_snapshot().phase == m1tmc::WorldPickPhase::Disarming,
        "An obsolete active acknowledgement must receive the newer disable without falsely confirming inactivity."
    );

    input.control_revision = disabled.revision;
    input.active_request = 0;
    exchange(service, socket, input);
    service.cancel_world_pick(1, "Repeated disable");

    require(service.world_pick_snapshot().phase == m1tmc::WorldPickPhase::Cancelled && !service.world_pick_snapshot().capture_pending, "The matching inactive acknowledgement must complete disable idempotently.");

    binding.request = 2;

    require(service.arm_world_pick(1, binding).has_value(), "A stopped selection must permit a new request.");

    control = exchange(service, socket, input);
    input.control_revision = control.revision;
    input.active_request = control.request;
    auto invalid = input;
    invalid.token[0] ^= std::byte{1};

    require(!exchange(service, socket, invalid).request && !service.world_pick_snapshot().client_input, "An unauthenticated client must not acknowledge another client's capture.");

    exchange(service, socket, input);

    if (region || entity) {
        auto late_click = input;
        late_click.request = 1;
        late_click.sequence = 1;
        const auto now = std::chrono::system_clock::now().time_since_epoch();
        late_click.timestamp_ms = std::chrono::duration_cast<std::chrono::milliseconds>(now).count();
        const auto active = exchange(service, socket, late_click);
        const auto selection = service.world_pick_snapshot();

        require(
            active.request == 2 &&
            active.revision == control.revision &&
            selection.client_input,
            "A late click from a cancelled request must leave the new acknowledgement active."
        );
        require(
            selection.input_sequence == 0 &&
            !selection.client_target &&
            selection.client_inputs.empty() &&
            selection.completed_regions.empty(),
            "Acknowledging the new capture must not publish a click from the previous request."
        );
    }

    service.cancel_world_pick(2, "Communication lost");
    std::this_thread::sleep_for(m1tmc::AGENT_INPUT_LEASE + 20ms);

    require(service.world_pick_snapshot().phase == m1tmc::WorldPickPhase::Cancelled, "Loss of acknowledgement must complete disarming only after the last granted lease expires.");

    if (region || entity) {
        binding.request = 3;

        require(service.arm_world_pick(1, binding).has_value(), "Region mode must permit explicit rearming after safe expiry.");

        control = exchange(service, socket, input);
        input.control_revision = control.revision;
        input.active_request = control.request;
        exchange(service, socket, input);
        std::this_thread::sleep_for(m1tmc::AGENT_INPUT_LEASE + 20ms);

        require(service.world_pick_snapshot().phase == m1tmc::WorldPickPhase::Waiting && !service.world_pick_snapshot().client_input, "An expired capture lease must stop input while preserving the explicitly armed mode.");
        require(exchange(service, socket, input).request == 3 && service.world_pick_snapshot().client_input, "Fresh authenticated control must resume the same mode without a manual rearm.");

        service.cancel_world_pick(3, "Stopped");
        control = exchange(service, socket, input);
        input.control_revision = control.revision;
        input.active_request = 0;
        exchange(service, socket, input);
        binding.request = 4;

        require(service.arm_world_pick(1, binding).has_value(), "The fixture must explicitly rearm before testing stale clicks.");

        control = exchange(service, socket, input);
        input.control_revision = control.revision;
        input.active_request = control.request;
        input.request = 4;
        input.sequence = 5;
        input.timestamp_ms = 1;
        const auto stopped = exchange(service, socket, input);

        require(
            !stopped.request &&
            stopped.revision > control.revision &&
            service.world_pick_snapshot().phase == m1tmc::WorldPickPhase::Disarming,
            "A stale captured click must initiate acknowledged disarm instead of silently skipping a required corner."
        );

        input.control_revision = stopped.revision;
        input.active_request = 0;
        input.sequence = 0;
        input.request = 0;
        exchange(service, socket, input);
    }

    binding.request = region || entity ? 5 : 3;
    if (entity) {
        binding.entity = false;
        binding.block_or_entity = true;
    }

    require(service.arm_world_pick(1, binding).has_value(), "The fixture must rearm before testing session shutdown.");

    control = exchange(service, socket, input);
    input.control_revision = control.revision;
    input.active_request = control.request;
    exchange(service, socket, input);
    if (binding.block_or_entity) {
        check_mixed_clicks(service, socket, input);
    }
    std::fputs("Stopping the connection and joining the observation dispatcher.\n", stderr);
    std::fflush(stderr);
    service.stop_proxy();
    std::fputs("Connection stopped. Replacing the observation dispatcher.\n", stderr);
    std::fflush(stderr);
    service.replace_observations();

    require(service.world_pick_snapshot().phase == m1tmc::WorldPickPhase::Disarming, "Disconnect and replacement observations must retain unconfirmed capture ownership until safe expiry.");

    std::this_thread::sleep_for(m1tmc::AGENT_INPUT_LEASE + 20ms);

    require(service.world_pick_snapshot().phase == m1tmc::WorldPickPhase::Cancelled, "A replaced session must release its retained control state after safe lease expiry.");
}

}

int main() {
    try {
        std::fputs("RUN: input control geometry setup\n", stderr);
        std::fflush(stderr);
        m1tmc::test::MousePickGeometry geometry;
        std::fputs("PASS: input control geometry setup\n", stderr);
        std::fflush(stderr);

        m1tmc::test::run_case("single target input controls", [] { check_controls(false); });
        m1tmc::test::run_case("region input controls", [] { check_controls(true); });
        m1tmc::test::run_case("entity input controls", [] { check_controls(false, true); });
        std::puts("PASS: authenticated native input controls, acknowledgement, stale state, lease expiry and session replacement");

        return 0;
    } catch (const std::exception& failure) {
        std::fprintf(stderr, "%s\n", failure.what());

        return 1;
    }
}
