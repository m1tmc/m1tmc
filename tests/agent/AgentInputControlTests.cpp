// SPDX-License-Identifier: MPL-2.0

#include "WorldFixtureSupport.hpp"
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

class Service : public m1tmc::ConnectionService {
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

    tcp::endpoint endpoint() const { return proxy->listen_endpoint(); }
    void replace_observations() { start_events(); }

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

void until(Service& service, const std::function<bool()>& ready) {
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

m1tmc::AgentInputControl exchange(Service& service, const std::filesystem::path& socket, const m1tmc::AgentInput& input) {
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
    service.io_context().restart();
    service.io_context().run_for(10ms);
    std::array<std::byte, 16> response{};
    boost::asio::read(client, buffer(response));
    m1tmc::AgentInputControl control;
    for (std::size_t index = 0; index < 8; ++index) {
        control.revision = (control.revision << 8) | std::to_integer<std::uint64_t>(response[index]);
        control.request = (control.request << 8) | std::to_integer<std::uint64_t>(response[8 + index]);
    }
    return control;
}

void check_controls() {
    const auto directory = m1tmc::test::temporary_directory("m1ic-");
    struct Cleanup {
        std::filesystem::path directory;
        ~Cleanup() { std::error_code ignored; std::filesystem::remove_all(directory, ignored); }
    } cleanup{directory};
    Service service;
    tcp::acceptor upstream(service.io_context(), {address_v4::loopback(), 0});
    const auto socket = directory / "agent.sock";
    service.prepare(upstream.local_endpoint(), socket);
    tcp::socket client(service.io_context()), peer(service.io_context());
    bool connected = false;
    upstream.async_accept(peer, [&](const auto& error) { require(!error, "The local upstream must accept."); connected = true; });
    client.connect(service.endpoint());
    until(service, [&] { return connected; });
    const auto* protocol = m1tmc::get_protocol_definition(772);
    const auto handshake = m1tmc::encode_handshake_packet({772, "local.invalid", 25565, m1tmc::HandshakeIntent::Login}).value();
    const auto frame = m1tmc::encode_minecraft_frame(handshake).value();
    boost::asio::write(client, buffer(frame));
    auto login = m1tmc::test::encode_minecraft_string("Tester");
    login.resize(login.size() + 16);
    send(client, 0, std::move(login));
    until(service, [&] { return service.session_snapshots().front().state == m1tmc::ProtocolState::Login; });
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
    until(service, [&] { return service.session_snapshots().front().state == m1tmc::ProtocolState::Configuration; });
    std::vector<std::byte> packs;
    m1tmc::test::world::integer(packs, 1);
    for (const auto* value : {"minecraft", "core", "1.21.8"}) {
        m1tmc::test::world::text(packs, value);
    }
    send(peer, protocol->chunks->known_pack_offer, packs);
    send(client, protocol->chunks->known_pack_reply, packs);
    const auto fixture = m1tmc::test::world::fixture(772);
    send(peer, protocol->chunks->registry_data, m1tmc::test::world::payload(fixture, "registry"));
    send(peer, *protocol->finish_configuration, {});
    service.io_context().restart();
    service.io_context().run_for(10ms);
    send(client, *protocol->finish_configuration, {});
    until(service, [&] { return service.session_snapshots().front().state == m1tmc::ProtocolState::Play; });
    const auto world_login = m1tmc::test::world::event(772, "login", 0, m1tmc::test::world::payload(fixture, "login"));
    send(peer, world_login.original.identifier, world_login.original.payload);
    until(service, [&] { const auto world = service.world_snapshot(1); return world && world->dimension.available && !world->world_name.empty() && world->release == "1.21.8"; });
    const auto source = service.world_snapshot(1);
    m1tmc::WorldPickBinding binding{1, source->session, source->protocol, source->protocol_generation, source->world_name,
        source->dimension_sequence, source->loss_epoch};
    binding.persistent_block = true;
    auto input = service.bind_input(source->session);
    const auto armed = service.arm_world_pick(1, binding);
    require(armed.has_value(), "The real service must arm its accepted observed world: " + (armed ? std::string{} : armed.error()));
    auto control = exchange(service, socket, input);
    require(control.request == 1 && service.world_pick_snapshot().capture_pending && !service.world_pick_snapshot().client_input,
        "Issuing an arm command must not claim that client capture is already active.");
    input.control_revision = control.revision;
    input.active_request = control.request;
    input.dropped_observations = 4;
    exchange(service, socket, input);
    require(service.world_pick_snapshot().client_input && service.world_pick_snapshot().dropped_input == 4,
        "The applied arm acknowledgement and dropped observations must reach World selection state.");
    service.cancel_world_pick(1, "Disabled by user");
    require(service.world_pick_snapshot().phase == m1tmc::WorldPickPhase::Disarming, "Disable must remain pending while input may still be captured.");
    auto disabled = exchange(service, socket, input);
    require(disabled.revision > control.revision && !disabled.request && service.world_pick_snapshot().phase == m1tmc::WorldPickPhase::Disarming,
        "An obsolete active acknowledgement must receive the newer disable without falsely confirming inactivity.");
    input.control_revision = disabled.revision;
    input.active_request = 0;
    exchange(service, socket, input);
    service.cancel_world_pick(1, "Repeated disable");
    require(service.world_pick_snapshot().phase == m1tmc::WorldPickPhase::Cancelled && !service.world_pick_snapshot().capture_pending,
        "The matching inactive acknowledgement must complete disable idempotently.");
    binding.request = 2;
    require(service.arm_world_pick(1, binding).has_value(), "A stopped selection must permit a new request.");
    control = exchange(service, socket, input);
    input.control_revision = control.revision;
    input.active_request = control.request;
    auto invalid = input;
    invalid.token[0] ^= std::byte{1};
    require(!exchange(service, socket, invalid).request && !service.world_pick_snapshot().client_input,
        "An unauthenticated client must not acknowledge another client's capture.");
    exchange(service, socket, input);
    service.cancel_world_pick(2, "Communication lost");
    std::this_thread::sleep_for(m1tmc::AGENT_INPUT_LEASE + 20ms);
    require(service.world_pick_snapshot().phase == m1tmc::WorldPickPhase::Cancelled,
        "Loss of acknowledgement must complete disarming only after the last granted lease expires.");
    binding.request = 3;
    require(service.arm_world_pick(1, binding).has_value(), "The fixture must rearm before testing session shutdown.");
    control = exchange(service, socket, input);
    input.control_revision = control.revision;
    input.active_request = control.request;
    exchange(service, socket, input);
    service.stop_proxy();
    service.replace_observations();
    require(service.world_pick_snapshot().phase == m1tmc::WorldPickPhase::Disarming,
        "Disconnect and replacement observations must retain unconfirmed capture ownership until safe expiry.");
    std::this_thread::sleep_for(m1tmc::AGENT_INPUT_LEASE + 20ms);
    require(service.world_pick_snapshot().phase == m1tmc::WorldPickPhase::Cancelled,
        "A replaced session must release its retained control state after safe lease expiry.");
}

}

int main() {
    try {
        check_controls();
        std::puts("PASS: authenticated native input controls, acknowledgement, stale state, lease expiry and session replacement");
        return 0;
    } catch (const std::exception& failure) {
        std::fprintf(stderr, "%s\n", failure.what());
        return 1;
    }
}
