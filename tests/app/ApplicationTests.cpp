// SPDX-License-Identifier: MPL-2.0

#include "TestSupport.hpp"
#include "platform/Files.hpp"
#include "app/ProxyOptions.hpp"
#include "transport/ProxyServer.hpp"
#include "transport/ProxySession.hpp"

#include <boost/asio/buffer.hpp>

#include <array>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <functional>
#include <initializer_list>
#include <memory>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace {

using boost::asio::buffer;
using boost::asio::io_context;
using boost::asio::ip::address_v4;
using boost::asio::ip::tcp;
using boost::system::error_code;
using m1tmc::DraftAction;
using m1tmc::InterceptionAction;
using m1tmc::PacketDirection;
using m1tmc::parse_proxy_options;
using m1tmc::PlayLogMode;
using m1tmc::ProxyMode;
using m1tmc::ProxyServer;
using m1tmc::ProxySession;
using m1tmc::UpstreamTarget;
using m1tmc::test::require;
using std::array;
using std::byte;
using std::make_shared;
using std::make_unique;
using std::size_t;
using std::string;
using std::string_view;
using std::uint64_t;
using std::vector;
using std::weak_ptr;
using std::chrono::milliseconds;
using std::chrono::steady_clock;
using std::filesystem::path;

auto options(std::initializer_list<string_view> arguments) {
    return parse_proxy_options({arguments.begin(), arguments.size()});
}

void test_options() {
    const auto basic = options({"--mode", "relay", "127.0.0.1", "25565", "server", "25565"});

    require(
        basic &&
        basic->mode == ProxyMode::Relay &&
        basic->listen.port() == 25565 &&
        basic->target_host == "server",
        "Endpoint parsing must preserve the existing relay invocation."
    );
    require(
        basic->play_log == PlayLogMode::Important &&
        !basic->capture_path &&
        !basic->tui,
        "Defaults must remain transparent, headless and without file capture."
    );

    const auto agent =
        options({"--mode", "agent-intercept", "--agent-socket", "/tmp/key.sock", "--play-log", "all", "--tui", "on", "::1", "1", "server", "65535"});

    require(
        agent &&
        agent->mode == ProxyMode::AgentIntercept &&
        agent->play_log == PlayLogMode::All &&
        agent->tui,
        "TUI startup must preserve explicit packet verbosity and agent mode."
    );
    require(
        agent->listen.address().is_v6() &&
        agent->listen.port() == 1 &&
        agent->target_port == 65535,
        "IPv6 endpoints, boundary ports must be preserved."
    );

    const auto capture = options({"--mode", "offline-intercept", "--capture", "file with spaces.jsonl", "--capture-payload", "full", "--capture-packets",
        "0x34,0x0a", "--capture-max-bytes", "0", "127.0.0.1", "25566", "localhost", "25565"});

    require(
        capture &&
        capture->capture_path->string() == "file with spaces.jsonl" &&
        capture->capture.maximum_bytes == 0 &&
        capture->capture.packet_ids.size() == 2,
        "Capture options must retain full payloads, filters, paths and unlimited size."
    );

    const auto multiple = options({"--mode", "agent-intercept", "--program", "watch.m1t", "--session", "2", "--session", "7", "127.0.0.1", "auto", "localhost:25565"});
    require(multiple && multiple->program_sessions.size() == 2 && multiple->program_sessions.contains(7), "Repeated session selections must remain independent.");
    require(!options({"--mode", "agent-intercept", "--program", "watch.m1t", "--session", "2", "--session", "2", "127.0.0.1", "auto", "localhost:25565"}), "Duplicate session numbers must be rejected.");

    const auto unicode = options({"--mode", "agent-intercept", "--agent-socket", "agent \xc3\xa9.sock", "--capture", "live capture \xc3\xa9.jsonl",
        "--session", "1", "--program", "script \xe4\xb8\xad.m1t", "127.0.0.1", "25565", "server", "25565"});

    require(unicode && unicode->capture_path == path(u"live capture \u00e9.jsonl"), "Capture paths must decode UTF-8 independently of the native code page.");
    require(unicode->agent_socket == path(u"agent \u00e9.sock"), "Agent socket paths must decode UTF-8 independently of the native code page.");
    require(unicode->program_path == path(u"script \u4e2d.m1t"), "Script paths must decode UTF-8 independently of the native code page.");

    for (const auto* mode : {"online-intercept", "invalid"}) {
        require(!options({"--mode", mode, "127.0.0.1", "25565", "server", "25565"}), "Removed and unknown modes must remain rejected.");
    }

    for (const auto* port : {"0", "65536", "-1", "+1", "1x", ""}) {
        require(!options({"--mode", "relay", "127.0.0.1", port, "server", "25565"}), "Invalid listen ports must fail before networking.");
        require(!options({"--mode", "relay", "127.0.0.1", "25565", "server", port}), "Invalid target ports must fail before networking.");
    }

    require(!options({}), "Missing arguments must return usage.");
    const auto default_socket = m1tmc::default_agent_socket();
    const auto automatic = options({"--mode", "agent-intercept", "127.0.0.1", "auto", "[::1]:25570"});
    require(
        default_socket.empty() ? !automatic : (
            automatic &&
            automatic->agent_socket == default_socket &&
            automatic->automatic_listen_port &&
            automatic->listen.port() == 25565 &&
            automatic->target_host == "::1" &&
            automatic->target_port == 25570
        ),
        "CLI online inspection must use the shared socket default and accept a complete destination."
    );
    const auto override_port = options({"--mode", "relay", "127.0.0.1", "25565", "server:25570", "25571"});
    require(override_port && override_port->target_port == 25571 && !override_port->automatic_listen_port, "Legacy positional ports must remain explicit overrides.");
    require(!options({"--mode", "agent-intercept", "--agent-socket", "", "127.0.0.1", "25565", "server"}), "An empty explicit socket override must be rejected.");
    require(!options({"--mode", "relay", "--capture-payload", "metadata", "127.0.0.1", "25565", "server", "25565"}), "Capture policy must require a file target.");

    const auto relay_ui = options({"--mode", "relay", "--tui", "on", "127.0.0.1", "25565", "server", "25565"});

    require(
        relay_ui &&
        relay_ui->tui &&
        relay_ui->mode == ProxyMode::Relay,
        "TUI startup must allow relay mode without an agent socket."
    );

    const auto offline_ui = options({"--mode", "offline-intercept", "--tui", "on", "127.0.0.1", "25565", "server", "25565"});

    require(
        offline_ui &&
        offline_ui->tui &&
        offline_ui->mode == ProxyMode::OfflineIntercept,
        "TUI startup must allow offline mode without an agent socket."
    );
    require(!options({"--mode", "relay", "--console", "on", "127.0.0.1", "25565", "server", "25565"}), "Removed console mode must remain rejected.");
    require(!options({"--mode", "relay", "--play-log", "127.0.0.1", "25565", "server", "25565"}), "Options must not consume endpoint arguments as a missing value.");
    require(!options({"--mode", "relay", "localhost", "25565", "server", "25565"}), "Listen addresses must be numeric IP addresses.");

    for (const auto* flag : {"--force-held-slot", "--force-difficulty"}) {
        const auto removed = options({"--mode", "relay", flag, "0", "127.0.0.1", "25565", "server", "25565"});

        require(!removed && removed.error().contains("Unknown option"), "Demo flags must be rejected explicitly rather than silently accepted.");
    }
}

void wait_until(io_context& context, const std::function<bool()>& ready, std::source_location location = std::source_location::current()) {
    const auto deadline = steady_clock::now() + milliseconds(2000);
    context.restart();

    while (!ready()) {
        require(context.run_one_until(deadline) != 0, std::string("Asynchronous session operation did not complete within 2 seconds in ") + location.function_name(), location);
    }
}

void test_session_ownership() {
    io_context context;
    tcp::acceptor upstream(context, {address_v4::loopback(), 0});
    ProxyServer server(
        context, {address_v4::loopback(), 0}, {"127.0.0.1", upstream.local_endpoint().port(), upstream.local_endpoint()}, ProxyMode::Relay, {}, {});
    server.start();
    tcp::socket client(context);
    tcp::socket peer(context);
    bool connected = false;
    upstream.async_accept(peer, [&](const auto& error) {
        require(!error, "Test upstream must accept the client.");

        connected = true;
    });
    client.connect(server.listen_endpoint());
    wait_until(context, [&] { return connected && server.session_snapshots().size() == 1; });
    const auto number = server.session_snapshots().front().number;
    vector<uint64_t> closed_sessions;
    server.set_session_closed_observer([&](uint64_t closed) {
        for (const auto& session : server.session_snapshots()) {
            require(session.number != closed, "Closure notifications must follow removal from the active registry.");
        }

        closed_sessions.push_back(closed);
    });

    require(number == 1, "The first live connection must retain its session number.");

    const auto send = server.script_send(number, {0x34, {std::byte{0}, std::byte{0}}}, PacketDirection::ClientToServer);

    require(!send && send.error().contains("active encrypted"), "A live relay session must reject injection without writing traffic.");

    client.close();
    wait_until(context, [&] { return server.session_snapshots().empty(); });

    require(!server.packet_snapshot(number, 1), "Closed sessions must no longer supply packet bytes.");
    require(closed_sessions == vector<uint64_t>{number}, "An observer installed after accept must receive session closure exactly once.");
    require(!server.mutation_snapshot(number, "batch"), "Closed sessions must not supply executable mutation batches.");

    const auto draft_send = server.send_draft(number, 1);

    require(!draft_send && draft_send.error().contains("no longer active"), "Closed sessions must reject draft sends.");

    const auto draft_change = server.change_draft(number, {DraftAction::Reset, 1, {}, {}});

    require(!draft_change && draft_change.error().contains("no longer active"), "Closed sessions must reject draft changes.");
    require(server.interception_command(number, {InterceptionAction::Arm}).contains("no longer active"), "Closed sessions must reject interception.");
    require(!server.script_send(number, {0x34, {}}, PacketDirection::ClientToServer), "Closed sessions must reject script sends.");

    tcp::socket second(context);
    tcp::socket third(context);
    second.connect(server.listen_endpoint());
    third.connect(server.listen_endpoint());
    wait_until(context, [&] { return server.session_snapshots().size() == 2; });
    const auto sessions = server.session_snapshots();

    require(sessions[0].number == 2 && sessions[1].number == 3, "Reconnection and concurrent sessions must have distinct monotonic IDs.");

    server.stop();

    require(server.session_snapshots().empty(), "Shutdown must remove all owned sessions immediately.");
    require(closed_sessions == vector<uint64_t>{1, 2, 3}, "Shutdown must notify each remaining session exactly once.");

    server.stop();

    require(closed_sessions.size() == 3, "Repeated shutdown must not repeat session closure notifications.");

    context.restart();
    context.run();

    require(server.session_snapshots().empty(), "Cancelled accept/read callbacks must not resurrect stopped sessions.");
}

void test_destroy_pending_accept() {
    io_context context;
    tcp::acceptor upstream(context, {address_v4::loopback(), 0});
    {
        ProxyServer server(
            context, {address_v4::loopback(), 0}, {"127.0.0.1", upstream.local_endpoint().port(), upstream.local_endpoint()}, ProxyMode::Relay, {}, {});
        server.start();
    }

    context.run();
}

void test_stopped_session_connect() {
    io_context context;
    tcp::acceptor listener(context, {address_v4::loopback(), 0});
    tcp::socket client(context);
    tcp::socket accepted(context);
    client.connect(listener.local_endpoint());
    listener.accept(accepted);

    auto session = make_shared<ProxySession>(
        std::move(accepted), context, UpstreamTarget{"127.0.0.1", listener.local_endpoint().port(), listener.local_endpoint()}, ProxyMode::Relay, nullptr, nullptr);
    const weak_ptr<ProxySession> lifetime = session;
    int closures = 0;
    session->set_closed_callback([&closures] {
        ++closures;
    });
    session->stop();
    session->stop();
    session->connect_to_server();
    session.reset();

    require(lifetime.expired() && closures == 1, "Connecting a stopped session must not schedule I/O or retain the session.");

    context.run();

    require(closures == 1, "Shutdown must notify the owner only once.");
}

void test_failed_upstream_connection() {
    io_context context;
    tcp::acceptor refused(context);
    refused.open(tcp::v4());
    refused.bind({address_v4::loopback(), 0});
    const auto target = refused.local_endpoint();
    size_t closed_notifications = 0;
    m1tmc::ProxyTimeouts timeouts;
    timeouts.connect = milliseconds(100);
    ProxyServer server(context, {address_v4::loopback(), 0}, {"127.0.0.1", target.port(), target}, ProxyMode::Relay, {}, {}, timeouts);
    const auto listener = server.listen_endpoint();

    require(listener != target, "The refused upstream must remain distinct from the proxy listener.");

    server.set_session_closed_observer([&](uint64_t) {
        ++closed_notifications;
    });
    server.start();

    tcp::socket client(context);
    const auto connect_started = steady_clock::now();
    client.connect(server.listen_endpoint());
    array<byte, 1> data{};
    bool disconnected = false;
    client.async_read_some(buffer(data), [&disconnected](const error_code& error, size_t) {
        require(static_cast<bool>(error), "An unavailable upstream must close the client after connection failure or the configured connect timeout.");

        disconnected = true;
    });
    try {
        wait_until(context, [&disconnected] { return disconnected; });
    } catch (const std::exception& error) {
        throw std::runtime_error(string(error.what()) + "; active_sessions=" + std::to_string(server.session_snapshots().size()) +
            "; closed_notifications=" + std::to_string(closed_notifications) + "; upstream_port=" + std::to_string(target.port()) +
            "; listener_port=" + std::to_string(listener.port()) + "; connect_timeout_ms=" + std::to_string(timeouts.connect.count()) +
            "; elapsed_ms=" + std::to_string(std::chrono::duration_cast<milliseconds>(steady_clock::now() - connect_started).count()) +
            "; client_read_completed=" + (disconnected ? "true" : "false"));
    }

    require(server.session_snapshots().empty() && closed_notifications == 1, "A failed upstream connection must remove its session and report its closure exactly once.");

    server.stop();
    server.start();
    context.restart();
    context.run();

    require(server.session_snapshots().empty(), "Starting a stopped server must not schedule new accepts.");
}

void test_destroy_connected_server() {
    io_context context;
    tcp::acceptor upstream(context, {address_v4::loopback(), 0});
    tcp::socket client(context);
    tcp::socket peer(context);
    {
        ProxyServer server(
            context, {address_v4::loopback(), 0}, {"127.0.0.1", upstream.local_endpoint().port(), upstream.local_endpoint()}, ProxyMode::Relay, {}, {});
        server.start();
        bool connected = false;
        upstream.async_accept(peer, [&connected](const error_code& error) {
            require(!error, "The fixture upstream must accept before server destruction.");

            connected = true;
        });
        client.connect(server.listen_endpoint());
        wait_until(context, [&] { return connected && server.session_snapshots().size() == 1; });
    }

    context.restart();
    context.run();
    array<byte, 1> data{};
    error_code error;
    client.read_some(buffer(data), error);

    require(static_cast<bool>(error), "Destroying a connected server must close the client after pending callbacks are drained.");
}

void test_closed_observer_replaces_itself() {
    io_context context;
    tcp::acceptor upstream(context, {address_v4::loopback(), 0});
    ProxyServer server(
        context, {address_v4::loopback(), 0}, {"127.0.0.1", upstream.local_endpoint().port(), upstream.local_endpoint()}, ProxyMode::Relay, {}, {});
    server.start();
    tcp::socket client(context), peer(context);
    bool connected = false;
    upstream.async_accept(peer, [&](const error_code& error) {
        require(!error, "Observer fixture must connect to its upstream.");

        connected = true;
    });
    client.connect(server.listen_endpoint());
    wait_until(context, [&] { return connected; });
    auto owner = make_shared<int>(42);
    const weak_ptr<int> lifetime = owner;
    size_t notifications = 0;
    server.set_session_closed_observer([owner, lifetime, &server, &notifications](uint64_t) {
        const auto saved_lifetime = lifetime;
        auto* saved_server = &server;
        auto* saved_notifications = &notifications;
        saved_server->set_session_closed_observer([saved_notifications](uint64_t) {
            ++*saved_notifications;
        });

        require(!saved_lifetime.expired(), "Replacing an observer must retain the executing callback's captured objects until it returns.");

        ++*saved_notifications;
    });
    owner.reset();
    client.close();
    wait_until(context, [&] { return server.session_snapshots().empty(); });

    require(notifications == 1 && lifetime.expired(), "The replaced observer must finish exactly once and then release its captures.");
}

void test_destroy_server_from_closed_observer() {
    io_context context;
    tcp::acceptor upstream(context, {address_v4::loopback(), 0});
    auto server = make_unique<ProxyServer>(context, tcp::endpoint{address_v4::loopback(), 0},
        UpstreamTarget{"127.0.0.1", upstream.local_endpoint().port(), upstream.local_endpoint()}, ProxyMode::Relay, nullptr, nullptr);
    server->start();
    tcp::socket first(context), peer(context), pending(context);
    bool connected = false;
    upstream.async_accept(peer, [&](const error_code& error) {
        require(!error, "Destruction fixture must connect before shutdown.");

        connected = true;
    });
    first.connect(server->listen_endpoint());
    wait_until(context, [&] { return connected; });
    pending.connect(server->listen_endpoint());
    size_t notifications = 0;
    server->set_session_closed_observer([&](uint64_t number) {
        require(number == 1, "A pending accept must not create a session during shutdown.");

        auto* saved_context = &context;
        auto* saved_notifications = &notifications;
        server.reset();
        saved_context->poll();
        ++*saved_notifications;
    });
    server->stop();
    context.restart();
    context.run();

    require(!server && notifications == 1, "Observer-triggered destruction must safely cancel the ready accept and complete shutdown once.");
}

}

int main(int count, char** arguments) {
    return m1tmc::test::run([&] {
        test_options();

        if (count == 2 && std::string_view(arguments[1]) == "--options-only") {
            return 0;
        }

        test_session_ownership();
        test_destroy_pending_accept();
        test_stopped_session_connect();
        test_failed_upstream_connection();
        test_destroy_connected_server();
        test_closed_observer_replaces_itself();
        test_destroy_server_from_closed_observer();

        return 0;
    });
}
