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

void wait_until(InputControlService& service, const std::function<bool()>& ready) {
    const auto deadline = std::chrono::steady_clock::now() + 3s;

    while (!ready() && std::chrono::steady_clock::now() < deadline) {
        service.io_context().restart();
        service.io_context().run_for(5ms);
    }

    require(ready(), "Native input-control fixture did not reach the expected state.");
}

void send(tcp::socket& socket, std::int32_t id, std::vector<std::byte> payload) {
    const auto packet = m1tmc::encode_minecraft_packet({id, std::move(payload)}).value();
    const auto frame = m1tmc::encode_minecraft_frame(packet).value();
    boost::asio::write(socket, buffer(frame));
}

m1tmc::AgentInputControl exchange(InputControlService& service, const std::filesystem::path& socket, const m1tmc::AgentInput& input) {
    std::vector<std::byte> bytes{std::byte{'M'}, std::byte{'1'}, std::byte{'I'}, std::byte{'2'}};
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

    boost::asio::local::stream_protocol::socket client(service.io_context());
    client.connect(boost::asio::local::stream_protocol::endpoint(socket.string()));
    boost::asio::write(client, buffer(bytes));

    std::array<std::byte, 16> response{};
    const auto operation = "Input control acknowledgement for request " + std::to_string(input.request) + ", sequence " + std::to_string(input.sequence) + ", revision " + std::to_string(input.control_revision);
    m1tmc::test::read_agent_reply(service.io_context(), client, response, operation);
    m1tmc::AgentInputControl control;

    for (std::size_t index = 0; index < 8; ++index) {
        control.revision = (control.revision << 8) | std::to_integer<std::uint64_t>(response[index]);
        control.request = (control.request << 8) | std::to_integer<std::uint64_t>(response[8 + index]);
    }

    return control;
}

void check_controls(bool region, bool entity = false) {
    m1tmc::test::AgentSocketDirectory directory("m1ic-");
    InputControlService service;
    tcp::acceptor upstream(service.io_context(), {address_v4::loopback(), 0});
    const auto socket = directory.socket_path();
    service.prepare(upstream.local_endpoint(), socket);
    tcp::socket client(service.io_context()), peer(service.io_context());
    bool connected = false;
    upstream.async_accept(peer, [&](const auto& error) {
        require(!error, "The local upstream must accept.");

        connected = true;
    });
    client.connect(service.endpoint());
    wait_until(service, [&] { return connected; });

    const auto* protocol = m1tmc::get_protocol_definition(772);
    const auto handshake = m1tmc::encode_handshake_packet({772, "local.invalid", 25565, m1tmc::HandshakeIntent::Login}).value();
    const auto frame = m1tmc::encode_minecraft_frame(handshake).value();
    boost::asio::write(client, buffer(frame));
    auto login = m1tmc::test::encode_minecraft_string("Tester");
    login.resize(login.size() + 16);
    send(client, 0, std::move(login));
    wait_until(service, [&] { return service.session_snapshots().front().state == m1tmc::ProtocolState::Login; });

    std::vector<std::byte> success(16);
    m1tmc::test::world::text(success, "Tester");
    success.push_back(std::byte{0});

    if (protocol->login_layout.strict_error_handling) {
        success.push_back(std::byte{0});
    }

    send(peer, protocol->login.success, std::move(success));
    service.io_context().restart();
    service.io_context().run_for(10ms);
    send(client, *protocol->login.acknowledged, {});
    wait_until(service, [&] { return service.session_snapshots().front().state == m1tmc::ProtocolState::Configuration; });

    std::vector<std::byte> packs;
    m1tmc::test::world::integer(packs, 1);

    for (const auto* value : {"minecraft", "core", "1.21.8"}) {
        m1tmc::test::world::text(packs, value);
    }

    send(peer, *protocol->chunks->known_pack_offer, packs);
    send(client, *protocol->chunks->known_pack_reply, packs);
    const auto fixture = m1tmc::test::world::fixture(772);
    send(peer, protocol->chunks->registry_data, m1tmc::test::world::payload(fixture, "registry"));
    send(peer, *protocol->finish_configuration, {});
    service.io_context().restart();
    service.io_context().run_for(10ms);
    send(client, *protocol->finish_configuration, {});
    wait_until(service, [&] { return service.session_snapshots().front().state == m1tmc::ProtocolState::Play; });
    const auto world_login = m1tmc::test::world::event(772, "login", 0, m1tmc::test::world::payload(fixture, "login"));
    send(peer, world_login.original.identifier, world_login.original.payload);
    wait_until(service, [&] {
        const auto world = service.world_snapshot(1);

        return world && world->dimension.available && !world->world_name.empty() && world->release == "1.21.8";
    });

    const auto source = service.world_snapshot(1);
    m1tmc::WorldPickBinding binding{1, source->session, source->protocol, source->protocol_generation, source->world_name,
        source->dimension_sequence, source->loss_epoch};
    binding.persistent_input = true;
    binding.region = region;
    binding.entity = entity;
    auto input = service.bind_input(source->session);

    if (region || entity) {
        const auto chunk = m1tmc::test::world::payload(fixture, "chunk");

        for (int x = -3; x <= 16; ++x) {
            std::vector<std::byte> data;
            m1tmc::test::world::fixed(data, static_cast<std::uint32_t>(x), 4);
            m1tmc::test::world::fixed(data, 5, 4);
            data.insert(data.end(), chunk.begin() + 8, chunk.end());
            const auto event = m1tmc::test::world::event(772, "map_chunk", 0, std::move(data));
            send(peer, event.original.identifier, event.original.payload);
        }

        std::vector<std::byte> data;
        m1tmc::test::world::fixed(data, (std::uint64_t{253} << 38) | (std::uint64_t{80} << 12) | 131, 8);
        m1tmc::test::world::integer(data, 1);
        const auto event = m1tmc::test::world::event(772, "block_change", 0, std::move(data));
        send(peer, event.original.identifier, event.original.payload);
        wait_until(service, [&] {
            const auto world = service.world_snapshot(1);

            return world && world->block(253, 131, 80) == 1;
        });
    }

    if (entity) {
        const auto event = m1tmc::test::entity_pick::spawn(43, "zombie", {200, 131, 80.5});
        send(peer, event.original.identifier, event.original.payload);
        wait_until(service, [&] { return !service.targeting_snapshot(1).entities.empty(); });
    }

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

    require(service.arm_world_pick(1, binding).has_value(), "The fixture must rearm before testing session shutdown.");

    control = exchange(service, socket, input);
    input.control_revision = control.revision;
    input.active_request = control.request;
    exchange(service, socket, input);
    service.stop_proxy();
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
