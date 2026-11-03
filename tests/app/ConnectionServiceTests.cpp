// SPDX-License-Identifier: MPL-2.0

#include "TestSupport.hpp"
#include "WorldFixtureSupport.hpp"
#include "app/ConnectionService.hpp"
#include "codec/MinecraftFrameEncoder.hpp"
#include "protocol/HandshakePacketEncoder.hpp"
#include "protocol/MinecraftPacketEncoder.hpp"

#include <boost/asio/buffer.hpp>
#include <boost/asio/write.hpp>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <thread>

namespace {

using boost::asio::buffer;
using boost::asio::io_context;
using boost::asio::write;
using boost::asio::ip::address_v4;
using boost::asio::ip::tcp;
using boost::system::error_code;
using m1tmc::ConnectionService;
using m1tmc::encode_handshake_packet;
using m1tmc::encode_minecraft_frame;
using m1tmc::encode_minecraft_packet;
using m1tmc::HandshakeIntent;
using m1tmc::MinecraftPacket;
using m1tmc::PlayPacketEvent;
using m1tmc::ProtocolState;
using m1tmc::ProxyConnectionState;
using m1tmc::ProxySettings;
using m1tmc::test::encode_minecraft_string;
using m1tmc::test::require;
using std::string;
using std::to_string;
using std::chrono::milliseconds;
using std::chrono::steady_clock;
using std::filesystem::path;

void wait_until(ConnectionService& service, const std::function<bool()>& done) {
    const auto deadline = steady_clock::now() + std::chrono::seconds(3);
    while (!done() && steady_clock::now() < deadline) {
        service.io_context().restart();
        service.io_context().run_for(milliseconds(10));
    }

    require(done(), "Connection service operation must complete within its test deadline.");
}

ProxySettings relay_settings(io_context& context, unsigned short target) {
    tcp::acceptor available(context, {address_v4::loopback(), 0});
    ProxySettings settings;
    settings.server_address = "127.0.0.1";
    settings.server_port = to_string(target);
    settings.listen_port = to_string(available.local_endpoint().port());
    settings.mode = "relay";
    return settings;
}

class ScriptServiceHarness : public ConnectionService {
public:
    void prepare_run() {
        experiment = std::make_unique<m1tmc::ExperimentRunner>(
            io_context(), [](auto, const auto&, auto) -> std::expected<std::uint64_t, string> { return 1; }, [](const string&) {});
        experiment->run(7, 772, "wait 10000\nsend c2s 0x34 0000");
    }
};

class WorldServiceHarness : public ConnectionService {
public:
    void prepare() {
        options.play_log = m1tmc::PlayLogMode::None;
        set_block_observer([](auto, const auto&) {});
        start_events();
    }
    void observe(PlayPacketEvent event) {
        require(observations->dispatcher()->publish(std::move(event)), "A fixture packet must fit the bounded observation queue.");
    }
    std::shared_ptr<const m1tmc::WorldSnapshot> observed() const { return observations->world_snapshot("world-connection"); }
};

void test_chunk_loading_does_not_overflow_workflow_events() {
    const auto fixture = m1tmc::test::world::fixture(772);
    WorldServiceHarness service;
    service.prepare();
    service.observe(m1tmc::test::world::registry(772, m1tmc::test::world::payload(fixture, "registry")));
    service.observe(m1tmc::test::world::event(772, "login", 2, m1tmc::test::world::payload(fixture, "login")));
    for (std::uint64_t sequence = 3; sequence < 83; ++sequence) {
        service.observe(m1tmc::test::world::event(772, "map_chunk", sequence, m1tmc::test::world::payload(fixture, "chunk")));
        const auto deadline = steady_clock::now() + std::chrono::seconds(3);
        while (steady_clock::now() < deadline) {
            const auto view = service.observed();
            if (view && view->observation_sequence >= sequence) {
                break;
            }
            std::this_thread::sleep_for(milliseconds(1));
        }
        const auto view = service.observed();
        require(view && view->observation_sequence == sequence, "The real background world decoder must process each queued fixture.");
    }
    service.io_context().restart();
    service.io_context().poll();
    const auto view = service.observed();
    require(view && view->dimension.available && view->retained_chunks == 1 && view->loss_epoch == 0,
        "Initial chunk observations must not fill the 32-event workflow bridge and invalidate otherwise complete terrain.");
    service.stop_proxy();
}

void test_script_results_survive_stop() {
    ScriptServiceHarness service;
    require(!service.entity_snapshot(7).enabled && !service.entity_history_snapshot(7, 42, 1).enabled,
        "A stopped shared service must not fabricate entity snapshots or history.");
    service.prepare_run();
    const auto run = service.script_snapshot().run_id;

    require(service.script_snapshot().active() && service.stop_script(run + 1).contains("no longer matches") && service.script_snapshot().active(),
        "A stale run token must not stop the current script.");

    service.stop_proxy();
    const auto result = service.script_snapshot();

    require(result.run_id == run && result.phase == m1tmc::ExperimentPhase::Stopped && !service.script_trace_snapshot().empty(),
        "Proxy stop must cancel future steps and retain the last structured result and trace.");
    require(!service.start_script(7, "send c2s 0x34 0000"), "A stopped proxy must not restart a retained script.");

    service.stop_proxy();

    require(service.script_snapshot().run_id == run && service.script_snapshot().phase == m1tmc::ExperimentPhase::Stopped,
        "Repeated cleanup must preserve the terminal run result.");
    const auto local = service.start_script(0, "protocol 769\nshow-any number 42\n");
    require(local && *local > run && service.session_snapshots().empty(),
        "A stopped proxy must allow a local calculation without recycling the previous run identity.");
    service.io_context().run();
    require(service.script_snapshot().phase == m1tmc::ExperimentPhase::Completed && service.script_snapshot().shown_values->begin()->second->value == 42,
        "Local calculations must retain the existing service's value evidence without a Minecraft session.");
    service.stop_proxy();
    const auto next = service.start_script(0, "protocol 769\nlet n = 1\nwait 1000\nshow-any number {\"variable\":\"n\"}\n");
    require(next && *next > *local && service.stop_script(*local).contains("no longer matches") && service.script_snapshot().active(),
        "Cleanup and a later local run must preserve monotonic run IDs and reject stale Stop requests.");
    service.stop_script(*next);
    require(!service.start_script(0, "protocol 769\nsend c2s 0x7fff -\n"), "Local execution must never acquire packet-sending permission.");
}

void test_start_stop_and_sessions() {
    ConnectionService service;
    auto& context = service.io_context();
    tcp::acceptor upstream(context, {address_v4::loopback(), 0});
    const auto settings = relay_settings(context, upstream.local_endpoint().port());

    require(service.snapshot().state == ProxyConnectionState::Stopped, "Constructing the shared service must not listen or contact a server.");
    require(service.begin_start(settings).has_value(), "Valid settings must begin asynchronous startup.");
    require(service.snapshot().state == ProxyConnectionState::Starting, "Startup must expose address resolution before a listener exists.");
    require(!service.begin_start(settings), "Duplicate starts must leave the current startup intact.");

    wait_until(service, [&] { return service.snapshot().state != ProxyConnectionState::Starting; });

    require(service.snapshot().state == ProxyConnectionState::Listening, "Successful resolution must create a listener without a terminal interface.");
    require(service.session_snapshots().empty(), "Listening must not create an upstream session before a local client connects.");
    require(!service.entity_alias_server(1), "A listener without a session must not fabricate an alias scope.");

    tcp::socket client(context), peer(context);
    bool accepted = false;
    upstream.async_accept(peer, [&](const error_code& error) {
        require(!error, "The local upstream fixture must accept the proxy session.");

        accepted = true;
    });
    client.connect({address_v4::loopback(), static_cast<unsigned short>(std::stoul(settings.listen_port))});
    wait_until(service, [&] { return accepted && service.session_snapshots().size() == 1; });
    const auto alias_server = service.entity_alias_server(1);
    require(alias_server && alias_server->host == settings.server_address && to_string(alias_server->port) == settings.server_port &&
            !service.entity_alias_server(99),
        "Alias scope must come from the actual active session's upstream target, and missing sessions must have no scope.");
    require(!service.interception_snapshot(1).ready && service.interception_command(1, {m1tmc::InterceptionAction::Arm}).contains("encrypted Play"),
        "The shared service must preserve interception restrictions for a relay connection.");
    require(!service.start_script(1, "send c2s 0x34 0000") && !service.script_snapshot().run_id,
        "The service must refuse script execution on relay sessions without creating a run.");

    const auto handshake = encode_handshake_packet({772, "original.invalid", 25565, HandshakeIntent::Status}).value();
    const auto framed = encode_minecraft_frame(handshake).value();
    write(client, buffer(framed));
    wait_until(service, [&] { return service.session_snapshots().front().client_bytes > 0; });

    require(service.session_snapshots().front().protocol == 772, "Live snapshots must expose the protocol reported by Minecraft.");

    service.stop_proxy();

    require(service.snapshot().state == ProxyConnectionState::Stopped && service.session_snapshots().empty(),
        "Stop must close all sessions and clear the listener state.");
    require(!service.entity_alias_server(1), "A stopped service must not assign its prior server to a new alias request.");

    tcp::acceptor reused(context, {address_v4::loopback(), static_cast<unsigned short>(std::stoul(settings.listen_port))});
    reused.close();
    service.stop_proxy();

    require(service.begin_start(settings).has_value(), "A stopped service must support restarting in the same process.");

    wait_until(service, [&] { return service.snapshot().state != ProxyConnectionState::Starting; });

    require(service.snapshot().state == ProxyConnectionState::Listening, "Restart must not be affected by callbacks from the previous listener.");
}

void test_errors_and_cancelled_startup() {
    ConnectionService service;
    auto& context = service.io_context();
    tcp::acceptor occupied(context, {address_v4::loopback(), 0});
    auto settings = relay_settings(context, occupied.local_endpoint().port());
    auto invalid = settings;
    invalid.server_address.clear();

    require(!service.begin_start(invalid) && service.snapshot().state == ProxyConnectionState::Stopped, "Validation errors must not start networking.");
    require(service.begin_start(settings).has_value(), "Cancellation fixture must begin startup.");

    service.stop_proxy();
    context.restart();
    context.run_for(milliseconds(30));

    require(service.snapshot().state == ProxyConnectionState::Stopped, "Cancelled DNS callbacks must not resurrect a stopped proxy.");

    settings.listen_port = to_string(occupied.local_endpoint().port());

    require(service.begin_start(settings).has_value(), "Occupied ports must be reported by asynchronous startup.");

    wait_until(service, [&] { return service.snapshot().state != ProxyConnectionState::Starting; });

    require(service.snapshot().state == ProxyConnectionState::Stopped && service.snapshot().message.contains("already in use"),
        "Listener failures must leave the service stopped with an actionable error.");
}

void test_live_observer() {
    ConnectionService service;
    auto& context = service.io_context();
    tcp::acceptor upstream(context, {address_v4::loopback(), 0});
    auto settings = relay_settings(context, upstream.local_endpoint().port());
    settings.mode = "offline-intercept";
    std::vector<PlayPacketEvent> observed;
    service.set_packet_observer([&](std::uint64_t session, const PlayPacketEvent& event) {
        require(session == 1, "The service observer must preserve the session number.");

        observed.push_back(event);
        if (event.original.context.state == ProtocolState::Play) {
            service.set_packet_observer({});
        }
    });

    require(service.begin_start(settings).has_value(), "The live observer fixture must start.");

    wait_until(service, [&] { return service.snapshot().state == ProxyConnectionState::Listening; });
    tcp::socket client(context), peer(context);
    bool connected = false;
    upstream.async_accept(peer, [&](const error_code& error) {
        require(!error, "The live observer fixture must accept its upstream connection.");

        connected = true;
    });
    client.connect({address_v4::loopback(), static_cast<unsigned short>(std::stoul(settings.listen_port))});
    wait_until(service, [&] { return connected; });
    const auto handshake = encode_minecraft_frame(encode_handshake_packet({47, "local.invalid", 25565, HandshakeIntent::Login}).value()).value();
    write(client, buffer(handshake));
    const auto send = [](tcp::socket& socket, const MinecraftPacket& packet) {
        const auto data = encode_minecraft_frame(encode_minecraft_packet(packet).value()).value();
        write(socket, buffer(data));
    };
    send(client, {0, encode_minecraft_string("Tester")});
    wait_until(service, [&] { return observed.size() == 2 && service.session_snapshots().front().state == ProtocolState::Login; });
    auto success = encode_minecraft_string("00000000-0000-0000-0000-000000000000");
    const auto name = encode_minecraft_string("Tester");
    success.insert(success.end(), name.begin(), name.end());
    send(peer, {2, success});
    wait_until(service, [&] { return service.session_snapshots().front().state == ProtocolState::Play; });
    send(peer, {32767, {std::byte{0x41}}});
    wait_until(service, [&] { return !observed.empty() && observed.back().original.context.state == ProtocolState::Play; });

    require(observed.size() == 4 && observed[0].original.context.state == ProtocolState::Handshake && observed[0].protocol_generation == 0 &&
            observed[1].original.context.state == ProtocolState::Login && observed[1].original.name == "login_start" &&
            observed[2].original.context.state == ProtocolState::Login && observed[2].original.name == "login_success",
        "The service observer must receive each original protocol phase, including generation-zero Handshake and Login, before Play.");
    require(observed.back().original.identifier == 32767 && observed.back().original.payload == std::vector{std::byte{0x41}},
        "Live observers must receive unknown packet bytes without a file capture.");

    send(peer, {32766, {std::byte{0x42}}});
    context.restart();
    context.run_for(milliseconds(20));

    require(observed.size() == 4 && service.session_snapshots().size() == 1,
        "An observer must be able to unregister itself without disrupting forwarding or session lifetime.");
}

void test_agent_socket_error_context() {
    ConnectionService service;
    auto settings = relay_settings(service.io_context(), 25565);
    const auto file = std::filesystem::temp_directory_path() / ("m1tmc-existing-agent-" + to_string(steady_clock::now().time_since_epoch().count()));
    struct Cleanup {
        path file;
        ~Cleanup() {
            std::error_code error;
            std::filesystem::remove(file, error);
        }
    } cleanup{file};
    {
        std::ofstream output(file);
        output << "keep this file";
    }
    settings.mode = "agent-intercept";
    settings.agent_socket = file.string();

    require(service.begin_start(settings).has_value(), "Agent socket startup must use asynchronous connection setup.");

    wait_until(service, [&] { return service.snapshot().state != ProxyConnectionState::Starting; });
    std::ifstream input(file);
    const string content{std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};

    require(service.snapshot().state == ProxyConnectionState::Stopped && service.snapshot().message.contains("Java-agent socket") &&
            service.snapshot().message.contains(file.string()),
        "Agent socket startup errors must identify the failing endpoint rather than reporting an ambiguous bind error.");
    require(content == "keep this file", "Socket startup must never delete or overwrite an existing path.");
}

void test_capture_cannot_be_overwritten() {
    ConnectionService service;
    auto settings = relay_settings(service.io_context(), 25565);
    const auto directory = std::filesystem::temp_directory_path() / ("m1tmc-service-" + to_string(steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directory(directory);
    struct Cleanup {
        path directory;
        ~Cleanup() {
            std::error_code error;
            std::filesystem::remove_all(directory, error);
        }
    } cleanup{directory};
    const auto file = directory / "capture.jsonl";
    settings.capture_enabled = true;
    settings.capture_path = file.string();

    require(service.begin_start(settings).has_value(), "A new capture path must be accepted before resolution.");

    {
        std::ofstream output(file);
        output << "keep this file";
    }
    wait_until(service, [&] { return service.snapshot().state != ProxyConnectionState::Starting; });
    std::ifstream input(file);
    const string contents{std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};

    require(service.snapshot().state == ProxyConnectionState::Stopped && contents == "keep this file",
        "A capture created during DNS resolution must never be truncated.");
    require(!service.begin_start(settings), "An existing capture must also be rejected before starting DNS.");
}

void test_server_display_endpoints() {
    for (const auto* host : {"localhost", "2001:db8::1"}) {
        ConnectionService service;
        ProxySettings settings;
        settings.mode = "relay";
        settings.server_address = host;
        settings.server_port = "25570";
        require(service.begin_start(settings).has_value(), "A valid server must enter startup before resolution completes.");
        const string expected = settings.server_address == "localhost" ? "localhost:25570" : "[2001:db8::1]:25570";
        require(service.snapshot().server == expected, "The connection snapshot must preserve configured hostnames and bracket IPv6 addresses with their port.");
        service.stop_proxy();
    }
}

}

int main(int argc, char** argv) {
    test_server_display_endpoints();
    test_script_results_survive_stop();
    test_chunk_loading_does_not_overflow_workflow_events();
    if (argc == 2 && std::string_view(argv[1]) == "--scripts-only") {
        return 0;
    }
    test_start_stop_and_sessions();
    test_errors_and_cancelled_startup();
    test_capture_cannot_be_overwritten();
    test_live_observer();
    test_agent_socket_error_context();
}
