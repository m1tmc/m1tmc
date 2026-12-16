// SPDX-License-Identifier: MPL-2.0

#include "TestSupport.hpp"
#include "WorldFixtureSupport.hpp"
#include "agent/AgentKeyReceiver.hpp"
#include "agent/AgentSocketTestSupport.hpp"
#include "app/ConnectionService.hpp"
#include "codec/MinecraftFrameEncoder.hpp"
#include "protocol/HandshakePacketEncoder.hpp"
#include "protocol/MinecraftPacketEncoder.hpp"
#include "protocol/play/PlayPacketName.hpp"

#include <boost/asio/buffer.hpp>
#include <boost/asio/read.hpp>
#include <boost/asio/local/stream_protocol.hpp>

#include <boost/asio/write.hpp>

#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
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

void wait_until(ConnectionService& service, const std::function<bool()>& done, std::source_location location = std::source_location::current()) {
    const auto deadline = steady_clock::now() + std::chrono::seconds(3);

    while (!done() && steady_clock::now() < deadline) {
        service.io_context().restart();
        service.io_context().run_for(milliseconds(10));
    }

    require(done(), "Connection service operation must complete within its test deadline.", location);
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

struct Directory {
    path root = m1tmc::test::temporary_directory("m1tmc-startup-");

    ~Directory() {
        std::error_code error;
        std::filesystem::remove_all(root, error);
    }
};

class LifecycleServiceHarness : public ConnectionService {
public:
    using ConnectionService::ConnectionService;
    using ConnectionService::prepare_listener;

    bool resources_stopped() const {
        return !proxy && !agent && !agent_key_deadline && !keys && !capture &&
            (!observations || !observations->running());
    }

    m1tmc::PacketHistorySnapshot history(std::uint64_t session) const {
        return proxy ? proxy->history_snapshot(session, {}) : m1tmc::PacketHistorySnapshot{};
    }
};

class ScriptServiceHarness : public ConnectionService {
public:
    void prepare_run() {
        program_runner = std::make_unique<m1tmc::ProgramRunner>(
            io_context(), [](auto, const auto&, auto) -> std::expected<std::uint64_t, string> { return 1; },
            [](const string&) {}, m1tmc::ProgramRunner::Replace{}, m1tmc::ProgramRunner::CancelReplacement{},
            [](auto number) { return m1tmc::SessionSnapshot{number, m1tmc::ProtocolState::Play, 772, true, true}; });
        program_runner->run(7, 772, "wait 10000\nsend c2s 0x34 0000");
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

    std::shared_ptr<const m1tmc::WorldSnapshot> observed() const {
        return observations->world_snapshot("world-connection");
    }
};

class InputServiceHarness : public ConnectionService {
public:
    void input_socket(const path& socket) {
        options.agent_socket = socket;
        start_agent();
    }

    m1tmc::Sha256Digest credentials(const m1tmc::AgentKeyFingerprint& fingerprint, const string& session) {
        m1tmc::AgentKey key{1, fingerprint, {}};
        key.shared_secret.fill(std::byte{0x72});
        const auto token = m1tmc::sha256_digest(key.shared_secret).value();

        require(keys->store(key) && keys->take(fingerprint, session).has_value(), "Input credentials must bind to the actual connection.");

        return token;
    }
};

void send(tcp::socket& socket, const MinecraftPacket& packet) {
    const auto data = encode_minecraft_frame(encode_minecraft_packet(packet).value()).value();

    write(socket, buffer(data));
}

void test_late_input_readiness() {
    Directory reference_cache;
#ifdef _WIN32
    constexpr auto data_environment = "LOCALAPPDATA";
    const auto set_directory = [](const std::string& value) {
        _putenv_s(data_environment, value.c_str());
    };
#else
    constexpr auto data_environment = "XDG_DATA_HOME";
    const auto set_directory = [](const std::string& value) {
        if (value.empty()) {
            unsetenv(data_environment);
        } else {
            setenv(data_environment, value.c_str(), 1);
        }
    };
#endif
    const auto* previous = std::getenv(data_environment);
    struct RestoreDirectory {
        decltype(set_directory) set;
        std::string previous;
        ~RestoreDirectory() {
            set(previous);
        }
    } restore{set_directory, previous ? previous : ""};
    set_directory(reference_cache.root.string());
    std::atomic<int> preparation_requests = 0;
    InputServiceHarness service;
    service.enable_entity_reference_preparation([&](const m1tmc::GeometryDatasetVersion& version, std::stop_token) {
        require(version.matches(47, "1.8.9"), "Historical preparation must use the authenticated exact release.");

        ++preparation_requests;

        return std::expected<void, std::string>(std::unexpected("Fixture acquisition unavailable"));
    });
    auto& context = service.io_context();
    tcp::acceptor upstream(context, {address_v4::loopback(), 0});
    auto settings = relay_settings(context, upstream.local_endpoint().port());
    settings.mode = "offline-intercept";

    require(service.begin_start(settings).has_value(), "Input readiness fixture must start.");

    wait_until(service, [&] { return service.snapshot().state == ProxyConnectionState::Listening; });
    tcp::socket client(context), peer(context);
    bool connected = false;
    upstream.async_accept(peer, [&](const error_code& error) {
        require(!error, "Input readiness fixture must accept its upstream.");

        connected = true;
    });
    client.connect({address_v4::loopback(), static_cast<unsigned short>(std::stoul(settings.listen_port))});
    wait_until(service, [&] { return connected; });
    const auto handshake = encode_minecraft_frame(encode_handshake_packet({47, "local.invalid", 25565, HandshakeIntent::Login}).value()).value();
    write(client, buffer(handshake));
    send(client, {0, encode_minecraft_string("Tester")});
    wait_until(service, [&] { return service.session_snapshots().front().state == ProtocolState::Login; });
    auto success = encode_minecraft_string("00000000-0000-0000-0000-000000000000");
    const auto name = encode_minecraft_string("Tester");
    success.insert(success.end(), name.begin(), name.end());
    send(peer, {2, success});
    wait_until(service, [&] { return service.session_snapshots().front().state == ProtocolState::Play; });
    send(peer, {m1tmc::test::play_packet_identifier(47, m1tmc::PacketDirection::ServerToClient, "login"), m1tmc::test::world::payload(m1tmc::test::world::fixture(47), "login")});
    wait_until(service, [&] { return service.world_snapshot(1) && service.world_snapshot(1)->dimension.available; });
    m1tmc::test::AgentSocketDirectory directory("m1-input-");
    const auto socket_path = directory.socket_path();
    service.input_socket(socket_path);
    m1tmc::AgentKeyFingerprint fingerprint{};
    fingerprint.fill(std::byte{0x37});
    const auto token = service.credentials(fingerprint, service.session_snapshots().front().identity);
    const auto exchange = [&](std::vector<std::byte> message, std::size_t size, bool bad_auth = false) {
        std::copy(fingerprint.begin(), fingerprint.end(), message.begin() + 4);
        std::copy(token.begin(), token.end(), message.begin() + 36);

        if (bad_auth) {
            message[36] ^= std::byte{1};
        }

        boost::asio::local::stream_protocol::socket socket(context);
        socket.connect(socket_path.string());
        write(socket, buffer(message));
        wait_until(service, [&] { return socket.available() >= size; });
        std::vector<std::byte> response(size);
        boost::asio::read(socket, buffer(response));

        return response;
    };
    const auto put = [](auto& message, std::size_t offset, std::uint64_t value, std::size_t width = 8) {
        for (std::size_t index = 0; index < width; ++index) {
            message[offset + index] = static_cast<std::byte>(value >> ((width - index - 1) * 8));
        }
    };
    const auto report = [&](std::uint64_t sequence, std::uint64_t flags, std::uint64_t failure = 0, bool bad_auth = false) {
        std::vector<std::byte> message(m1tmc::AGENT_INPUT_STATUS_BYTE_COUNT);
        message[0] = std::byte{'M'};
        message[1] = std::byte{'1'};
        message[2] = std::byte{'S'};
        message[3] = std::byte{'1'};
        put(message, 68, sequence);
        put(message, 76, flags);
        put(message, 84, failure);
        const string release = "1.8.9";
        std::copy(release.begin(), release.end(), reinterpret_cast<char*>(message.data() + 92));

        return exchange(std::move(message), 1, bad_auth).front() == std::byte{1};
    };
    using m1tmc::WorldInputReadiness;

    require(service.entity_reference_release(1).empty() && preparation_requests == 0, "Play on a shared protocol must leave the release unresolved until exact evidence arrives.");
    require(service.world_input_status(1).readiness == WorldInputReadiness::WaitingForAgent, "World readiness must not imply agent readiness.");
    require(!report(1, 127, 0, true) && service.world_input_status(1).readiness == WorldInputReadiness::WaitingForAgent, "Unauthenticated diagnostic claims must never establish agent presence or capability.");
    require(report(1, 1) && service.world_input_status(1).readiness == WorldInputReadiness::Preparing, "Partial hook installation must remain preparing.");
    require(service.entity_reference_release(1) == "1.8.9", "The authenticated configured agent must resolve the exact historical release.");

    wait_until(service, [&] { return preparation_requests == 1; });

    require(!report(1, 127), "Replayed diagnostic status must not change readiness.");
    require(report(2, 31) && service.world_input_status(1).readiness == WorldInputReadiness::ContextUnavailable, "Installed hooks must still require a fresh validated gameplay context.");

    std::uint64_t revision = 0;
    std::uint64_t active = 0;
    const auto heartbeat = [&] {
        std::vector<std::byte> message(m1tmc::AGENT_TARGET_INPUT_BYTE_COUNT);
        message[0] = std::byte{'M'};
        message[1] = std::byte{'1'};
        message[2] = std::byte{'I'};
        message[3] = std::byte{'3'};
        put(message, 116, std::bit_cast<std::uint64_t>(1.0));
        put(message, 172, revision);
        put(message, 180, active);
        const string release = "1.8.9";
        std::copy(release.begin(), release.end(), reinterpret_cast<char*>(message.data() + 140));
        const auto world = service.world_snapshot(1);
        const auto player = service.targeting_snapshot(1).player;

        require(player.has_value(), "Join Game must establish a real player lifetime.");

        put(message, 196, world->dimension_sequence);
        put(message, 204, 0, 4);
        put(message, 208, player->id, 4);
        const auto response = exchange(std::move(message), 32);
        const auto get = [&](std::size_t offset) {
            std::uint64_t value = 0;

            for (std::size_t index = offset; index < offset + 8; ++index) {
                value = (value << 8) | std::to_integer<unsigned>(response[index]);
            }

            return value;
        };
        revision = get(0);
        active = get(8);
    };

    for (int mode = 0; mode < 3; ++mode) {
        const auto world = service.world_snapshot(1);
        m1tmc::WorldPickBinding binding{static_cast<std::uint64_t>(mode + 1), world->session, 47, world->protocol_generation,
            world->world_name, world->dimension_sequence, world->loss_epoch};
        binding.persistent_input = true;
        binding.entity = mode == 1;
        binding.region = mode == 2;

        require(service.arm_world_pick(1, binding).has_value(), "Explicit selection may wait for late input readiness.");
        require(report(3 + mode, 127), "Fresh complete hook capabilities must publish.");

        heartbeat();
        heartbeat();

        require(service.world_input_status(1).readiness == WorldInputReadiness::Ready && service.world_pick_snapshot().client_input, "Only authenticated context and exact control acknowledgements may activate capture.");

        context.restart();
        context.run_for(m1tmc::AGENT_INPUT_LEASE + milliseconds(1));
        const auto expired = service.world_pick_snapshot();

        require(expired.phase == m1tmc::WorldPickPhase::Waiting && !expired.client_input, "Lease expiry must stop capture while preserving armed intent for all selection modes.");

        heartbeat();

        require(service.world_pick_snapshot().client_input, "Fresh authenticated input must recover without another arm command.");

        service.cancel_world_pick(binding.request, "Stopped");
        heartbeat();
        heartbeat();

        require(service.world_pick_snapshot().phase == m1tmc::WorldPickPhase::Cancelled, "Stop must receive the current disarm acknowledgement.");
    }

    require(report(6, 0, 1) && service.world_input_status(1).diagnostic.contains("mappings unavailable"), "Missing mappings must be distinct from missing hooks.");
    require(report(7, 3, 2) && service.world_input_status(1).readiness == WorldInputReadiness::HookUnavailable, "Failed hooks must be reported distinctly from a preparing agent.");
    require(report(8, 31, 3) && service.world_input_status(1).diagnostic.contains("could not access"), "A mapping access error must remain visible.");
    require(report(9, 127) && service.world_input_status(1).readiness == WorldInputReadiness::Ready, "A newer successful initialization must replace an earlier failure automatically.");
    require(preparation_requests == 1, "Agent heartbeat and capability changes must not repeat extraction.");

    service.stop_proxy();
}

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

    require(
        view &&
        view->dimension.available &&
        view->retained_chunks == 1 &&
        view->loss_epoch == 0,
        "Initial chunk observations must not fill the 32-event workflow bridge and invalidate otherwise complete terrain."
    );

    service.stop_proxy();
}

void test_script_results_survive_stop() {
    ScriptServiceHarness service;

    require(!service.entity_snapshot(7).enabled && !service.entity_history_snapshot(7, 42, 1).enabled, "A stopped shared service must not fabricate entity snapshots or history.");

    service.prepare_run();
    const auto run = service.script_snapshot().run_id;

    require(
        service.script_snapshot().active() &&
        service.stop_script(run + 1).contains("no longer matches") &&
        service.script_snapshot().active(),
        "A stale run token must not stop the current script."
    );

    service.stop_proxy();
    const auto result = service.script_snapshot();

    require(
        result.run_id == run &&
        result.phase == m1tmc::ProgramPhase::Stopped &&
        !service.script_trace_snapshot().empty(),
        "Proxy stop must cancel future steps and retain the last structured result and trace."
    );
    require(!service.start_script(7, "send c2s 0x34 0000"), "A stopped proxy must not restart a retained script.");

    service.stop_proxy();

    require(service.script_snapshot().run_id == run && service.script_snapshot().phase == m1tmc::ProgramPhase::Stopped, "Repeated cleanup must preserve the terminal run result.");

    const auto local = service.start_script(0, "protocol 769\nshow 42\n");

    require(
        local &&
        *local > run &&
        service.session_snapshots().empty(),
        "A stopped proxy must allow a local calculation without recycling the previous run identity."
    );

    service.io_context().run();

    require(service.script_snapshot().phase == m1tmc::ProgramPhase::Completed && service.script_snapshot().shown_values->begin()->second->value == 42, "Local calculations must retain the existing service's value evidence without a Minecraft session.");

    service.stop_proxy();
    const auto next = service.start_script(0, "protocol 769\nlet n = 1\nwait 1000\nshow n\n");

    require(
        next &&
        *next > *local &&
        service.stop_script(*local).contains("no longer matches") &&
        service.script_snapshot().active(),
        "Cleanup and a later local run must preserve monotonic run IDs and reject stale Stop requests."
    );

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

    require(
        alias_server &&
        alias_server->host == settings.server_address &&
        to_string(alias_server->port) == settings.server_port &&
        !service.entity_alias_server(99),
        "Alias scope must come from the actual active session's upstream target, and missing sessions must have no scope."
    );
    require(!service.interception_snapshot(1).ready && service.interception_command(1, {m1tmc::InterceptionAction::Arm}).contains("encrypted Play"), "The shared service must preserve interception restrictions for a relay connection.");
    require(!service.start_script(1, "send c2s 0x34 0000") && !service.script_snapshot().run_id, "The service must refuse script execution on relay sessions without creating a run.");

    const auto handshake = encode_handshake_packet({772, "original.invalid", 25565, HandshakeIntent::Status}).value();
    const auto framed = encode_minecraft_frame(handshake).value();
    write(client, buffer(framed));
    wait_until(service, [&] { return service.session_snapshots().front().client_bytes > 0; });

    require(service.session_snapshots().front().protocol == 772, "Live snapshots must expose the protocol reported by Minecraft.");

    service.stop_proxy();

    require(service.snapshot().state == ProxyConnectionState::Stopped && service.session_snapshots().empty(), "Stop must close all sessions and clear the listener state.");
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
    context.run();

    require(service.snapshot().state == ProxyConnectionState::Stopped, "Cancelled DNS callbacks must not resurrect a stopped proxy.");

    settings.server_port = settings.listen_port;
    settings.listen_port = to_string(occupied.local_endpoint().port());

    require(service.begin_start(settings).has_value(), "Occupied ports must be reported by asynchronous startup.");

    wait_until(service, [&] { return service.snapshot().state != ProxyConnectionState::Starting; });

    require(service.snapshot().state == ProxyConnectionState::Stopped && service.snapshot().message.contains("already in use"), "Listener failures must leave the service stopped with an actionable error.");
}

void test_automatic_loopback_port() {
    ConnectionService service;
    auto& context = service.io_context();
    const auto loopback = address_v4::loopback();
    tcp::acceptor upstream(context, {loopback, 0});
    auto settings = relay_settings(context, upstream.local_endpoint().port());
    settings.server_address += ':' + settings.server_port;
    settings.listen_port.clear();

    auto local_server = settings;
    local_server.server_address = "127.0.0.1:25565";
    require(service.begin_start(local_server).has_value(), "An unavailable local server must allow automatic port selection.");
    wait_until(service, [&] { return service.snapshot().state != ProxyConnectionState::Starting; });
    require(service.snapshot().state == ProxyConnectionState::Listening && service.snapshot().listen != local_server.server_address, "The proxy must leave the server endpoint free for a restart.");

    tcp::acceptor occupied(context, {loopback, 25565});
    service.stop_proxy();
    occupied.close();

    local_server.listen_port = "25565";
    require(service.begin_start(local_server).has_value(), "Explicit addresses must be compared after resolution.");
    wait_until(service, [&] { return service.snapshot().state != ProxyConnectionState::Starting; });
    require(service.snapshot().state == ProxyConnectionState::Stopped && service.snapshot().message.contains("matches the server address"), "An explicit listener must not forward to itself.");

    occupied = tcp::acceptor(context, {loopback, 25565});
    require(service.begin_start(settings).has_value(), "An automatic port must allow startup with a busy default port.");
    wait_until(service, [&] { return service.snapshot().state != ProxyConnectionState::Starting; });

    const auto automatic = service.snapshot();
    require(
        automatic.state == ProxyConnectionState::Listening &&
        automatic.server == settings.server_address &&
        automatic.listen.starts_with("127.0.0.1:") &&
        automatic.listen != "127.0.0.1:25565",
        "The listener must publish the actual alternate loopback endpoint."
    );

    const auto port = static_cast<unsigned short>(std::stoul(automatic.listen.substr(10)));
    tcp::socket client(context);
    client.connect({loopback, port});
    wait_until(service, [&] { return service.session_snapshots().size() == 1; });
    service.stop_proxy();

    settings.listen_port = "25565";
    require(service.begin_start(settings).has_value(), "An explicit port must proceed to binding.");
    wait_until(service, [&] { return service.snapshot().state != ProxyConnectionState::Starting; });
    require(
        service.snapshot().state == ProxyConnectionState::Stopped &&
        service.snapshot().message.contains("25565 is already in use"),
        "An explicitly selected default-numbered port must fail instead of silently changing."
    );
}

void test_restart_before_cancelled_startup_completes() {
    ConnectionService service;
    auto& context = service.io_context();
    tcp::acceptor occupied(context, {address_v4::loopback(), 0});
    const auto settings = relay_settings(context, occupied.local_endpoint().port());
    auto cancelled = settings;
    cancelled.listen_port = to_string(occupied.local_endpoint().port());

    require(service.begin_start(cancelled).has_value(), "The first lookup must start before the event loop runs.");

    service.stop_proxy();
    service.stop_proxy();

    require(service.begin_start(settings).has_value(), "A replacement lookup may start before cancelled callbacks run.");

    wait_until(service, [&] { return service.snapshot().state != ProxyConnectionState::Starting; });
    const auto status = service.snapshot();

    require(status.state == ProxyConnectionState::Listening && status.listen == "127.0.0.1:" + settings.listen_port, "Cancelled lookup and deadline callbacks must leave the replacement listener intact.");
}

void test_live_observer(bool retain_capture) {
    LifecycleServiceHarness service;
    auto& context = service.io_context();
    tcp::acceptor upstream(context, {address_v4::loopback(), 0});
    auto settings = relay_settings(context, upstream.local_endpoint().port());
    settings.mode = "offline-intercept";
    std::vector<PlayPacketEvent> observed;
    const auto observe = [&](std::uint64_t session, const PlayPacketEvent& event) {
        require(session == 1, "The service observer must preserve the session number.");

        observed.push_back(event);

        if (event.original.context.state == ProtocolState::Play) {
            service.set_packet_observer({});
        }
    };
    auto callback_owner = std::make_shared<int>(42);
    const std::weak_ptr<int> callback_lifetime = callback_owner;

    if (retain_capture) {
        service.set_packet_observer([&, observe, owner = callback_owner](std::uint64_t session, const PlayPacketEvent& event) {
            observe(session, event);

            require(!callback_lifetime.expired() && *owner == 42, "Self-unregistration must retain the active callback's captured resources until it returns.");
        });
    } else {
        service.set_packet_observer(observe);
    }

    callback_owner.reset();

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
    send(client, {0, encode_minecraft_string("Tester")});
    wait_until(service, [&] { return observed.size() == 2 && service.session_snapshots().front().state == ProtocolState::Login; });
    auto success = encode_minecraft_string("00000000-0000-0000-0000-000000000000");
    const auto name = encode_minecraft_string("Tester");
    success.insert(success.end(), name.begin(), name.end());
    send(peer, {2, success});
    wait_until(service, [&] { return service.session_snapshots().front().state == ProtocolState::Play; });
    send(peer, {32767, {std::byte{0x41}}});
    wait_until(service, [&] { return !observed.empty() && observed.back().original.context.state == ProtocolState::Play; });

    require(
        observed.size() == 4 &&
        observed[0].original.context.state == ProtocolState::Handshake &&
        observed[0].protocol_generation == 0 &&
        observed[1].original.context.state == ProtocolState::Login &&
        observed[1].original.name == "login_start" &&
        observed[2].original.context.state == ProtocolState::Login &&
        observed[2].original.name == "login_success",
        "The service observer must receive each original protocol phase, including generation-zero Handshake and Login, before Play."
    );
    require(observed.back().original.identifier == 32767 && observed.back().original.payload == std::vector{std::byte{0x41}}, "Live observers must receive unknown packet bytes without a file capture.");
    require(callback_lifetime.expired(), "An unregistered callback must release its captured resources after returning.");

    send(peer, {32766, {std::byte{0x42}}});
    context.restart();
    context.run_for(milliseconds(20));

    require(observed.size() == 4 && service.session_snapshots().size() == 1, "An observer must be able to unregister itself without disrupting forwarding or session lifetime.");

    const auto history = service.history(1);

    require(std::ranges::any_of(history.entries, [](const auto& entry) { return entry.packet.identifier == 32766 && entry.packet.payload == std::vector{std::byte{0x42}}; }), "Asynchronous startup must retain packet history without a terminal UI or a registered external observer.");

    service.stop_proxy();

    require(service.resources_stopped(), "Stopping an observed connection must release listener, agent and output resources.");
}

void test_partial_start_cleanup_and_recovery() {
    Directory directory;
    LifecycleServiceHarness service;
    auto& context = service.io_context();
    tcp::acceptor occupied(context, {address_v4::loopback(), 0});
    auto settings = relay_settings(context, 25565);
    settings.capture_enabled = true;
    settings.capture_path = (directory.root / "missing" / "capture.jsonl").string();

    require(service.begin_start(settings).has_value(), "An unavailable capture destination must be reported asynchronously.");

    wait_until(service, [&] { return service.snapshot().state != ProxyConnectionState::Starting; });

    require(service.snapshot().message.contains("Could not open packet capture file") && service.resources_stopped(), "Capture initialization failure must retain its error and leave no active startup resources.");

    const auto failed_capture = directory.root / "failed.jsonl";
    const auto socket = directory.root / "agent.sock";
    settings.capture_path = failed_capture.string();
    settings.mode = "agent-intercept";
    settings.agent_socket = socket.string();
    const auto available_port = settings.listen_port;
    settings.listen_port = to_string(occupied.local_endpoint().port());

    require(service.begin_start(settings).has_value(), "Startup must be retryable after capture initialization fails.");

    wait_until(service, [&] { return service.snapshot().state != ProxyConnectionState::Starting; });

    require(
        service.snapshot().message.contains("already in use") &&
        service.resources_stopped() &&
        !m1tmc::test::agent_socket_path_exists(socket),
        "Bind failure after capture, agent and observation initialization must close every resource and remove the owned agent socket."
    );
    require(std::filesystem::is_regular_file(failed_capture), "Failed startup must preserve the capture it created.");

    service.stop_proxy();
    service.stop_proxy();

    require(service.resources_stopped(), "Repeated cleanup after partial initialization must remain safe.");

    const auto capture = directory.root / "restarted.jsonl";
    settings.listen_port = available_port;
    settings.capture_path = capture.string();

    require(service.begin_start(settings).has_value(), "A fresh capture destination must allow restarting after bind failure.");

    wait_until(service, [&] { return service.snapshot().state != ProxyConnectionState::Starting; });

    require(
        service.snapshot().state == ProxyConnectionState::Listening &&
        std::filesystem::exists(capture) &&
        m1tmc::test::is_agent_socket(socket),
        "Recovery must recreate the capture, agent registration endpoint and listener."
    );

    service.stop_proxy();
    service.stop_proxy();

    require(
        service.resources_stopped() &&
        !m1tmc::test::agent_socket_path_exists(socket) &&
        std::filesystem::exists(capture) &&
        std::filesystem::exists(failed_capture),
        "Normal and repeated stop must release the recovered resources while retaining both capture files."
    );
}

void test_listener_preparation_capture_policy() {
    Directory directory;
    const auto file = directory.root / "capture.jsonl";
    {
        std::ofstream output(file);
        output << "keep this capture";
    }

    m1tmc::ProxyOptions options;
    options.listen = {address_v4::loopback(), 0};
    options.capture_path = file;
    LifecycleServiceHarness service(options);
    const m1tmc::UpstreamTarget target{"127.0.0.1", 25565, {address_v4::loopback(), 25565}};
    bool rejected = false;
    try {
        service.prepare_listener(target);
    } catch (const std::runtime_error& error) {
        rejected = string(error.what()).contains("Choose a new file");
    }

    std::ifstream input(file);
    const string contents{std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
    input.close();

    require(
        rejected &&
        contents == "keep this capture" &&
        service.resources_stopped(),
        "Listener preparation must reject an existing capture before allocating agent or observation resources."
    );

    options.capture_path = directory.root / "new.jsonl";
    LifecycleServiceHarness retry(options);
    retry.prepare_listener(target);

    require(std::filesystem::file_size(*options.capture_path) == 0 && !retry.fingerprint_snapshot().enabled, "A fresh capture must open without enabling headless history.");

    retry.stop_proxy();

    require(retry.resources_stopped(), "A prepared listener must support cleanup before its accept loop starts.");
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

    require(
        service.snapshot().state == ProxyConnectionState::Stopped &&
        service.snapshot().message.contains("Java-agent socket") &&
        service.snapshot().message.contains(file.string()),
        "Agent socket startup errors must identify the failing endpoint rather than reporting an ambiguous bind error."
    );
    require(content == "keep this file", "Socket startup must never delete or overwrite an existing path.");
}

void test_capture_cannot_be_overwritten() {
    ConnectionService service;
    auto settings = relay_settings(service.io_context(), 25565);
    Directory directory;
    const auto file = directory.root / "capture.jsonl";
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

    require(service.snapshot().state == ProxyConnectionState::Stopped && contents == "keep this file", "A capture created during DNS resolution must never be truncated.");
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
    return m1tmc::test::run([&] {
        m1tmc::test::run_case("test_server_display_endpoints", test_server_display_endpoints);
        m1tmc::test::run_case("test_script_results_survive_stop", test_script_results_survive_stop);
        m1tmc::test::run_case("test_late_input_readiness", test_late_input_readiness);
        m1tmc::test::run_case("test_chunk_loading_does_not_overflow_workflow_events", test_chunk_loading_does_not_overflow_workflow_events);

        if (argc == 2 && std::string_view(argv[1]) == "--scripts-only") {
            return 0;
        }

        m1tmc::test::run_case("test_start_stop_and_sessions", test_start_stop_and_sessions);
        m1tmc::test::run_case("test_errors_and_cancelled_startup", test_errors_and_cancelled_startup);
        m1tmc::test::run_case("test_automatic_loopback_port", test_automatic_loopback_port);
        m1tmc::test::run_case("test_restart_before_cancelled_startup_completes", test_restart_before_cancelled_startup_completes);
        m1tmc::test::run_case("test_capture_cannot_be_overwritten", test_capture_cannot_be_overwritten);
        m1tmc::test::run_case("test_live_observer", [] { test_live_observer(false); });
        m1tmc::test::run_case("test_live_observer_capture_lifetime", [] { test_live_observer(true); });
        m1tmc::test::run_case("test_partial_start_cleanup_and_recovery", test_partial_start_cleanup_and_recovery);
        m1tmc::test::run_case("test_listener_preparation_capture_policy", test_listener_preparation_capture_policy);
        m1tmc::test::run_case("test_agent_socket_error_context", test_agent_socket_error_context);

        return 0;
    });
}
