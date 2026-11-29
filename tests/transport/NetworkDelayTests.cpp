// SPDX-License-Identifier: MPL-2.0

#include "ProxyTestSupport.hpp"
#include "control/ExperimentRunner.hpp"
#include "transport/ProxySession.hpp"

#include <boost/asio/read.hpp>
#include <boost/asio/write.hpp>

#include <cerrno>
#include <chrono>
#include <cstdio>

namespace m1tmc {

struct ProxySessionTestAccess {
    static void ready(ProxySession& session) {
        session.protocol_state = ProtocolState::Play;
        session.client_protocol_version = 772;
        session.agent_encryption_enabled = true;
    }

    static bool queue(ProxySession& session, std::size_t bytes, PacketWriteCompletion completion, PacketDirection direction = PacketDirection::ClientToServer) {
        return session.queue_write(direction, std::vector<std::byte>(bytes), std::move(completion));
    }
};

}

namespace {

using boost::asio::buffer;
using boost::asio::ip::tcp;
using boost::system::error_code;
using m1tmc::PacketDirection;
using m1tmc::ProxySession;
using m1tmc::ProxySessionTestAccess;
using m1tmc::test::require;
using m1tmc::test::proxy::COMPRESSION;
using m1tmc::test::proxy::encrypted;
using m1tmc::test::proxy::Fixture;
using m1tmc::test::proxy::framed;
using std::byte;
using std::chrono::milliseconds;
using std::chrono::steady_clock;

std::shared_ptr<ProxySession> make_ready_session(boost::asio::io_context& context) {
    auto session = std::make_shared<ProxySession>(tcp::socket(context), context, m1tmc::UpstreamTarget{}, m1tmc::ProxyMode::AgentIntercept, nullptr, nullptr);
    ProxySessionTestAccess::ready(*session);

    return session;
}

void pump(Fixture& fixture, milliseconds duration) {
    fixture.context.restart();
    fixture.context.run_for(duration);
}

void configure(Fixture& fixture, std::optional<std::uint64_t> c2s, std::optional<std::uint64_t> s2c, const m1tmc::ExecutionPermission& permission) {
    const auto session = fixture.server.session_snapshots().front();

    require(fixture.server.set_network_delay(session, c2s, s2c, [permission] { return permission->load(); }).has_value(), "A live Play rule must configure.");
}

void runner_validation() {
    require(m1tmc::parse_experiment_script("protocol 772\nnetwork-delay {\"c2s\":120,\"s2c\":0}\n").has_value(), "Delay-only Workflows must parse without sends.");
    require(!m1tmc::parse_experiment_script("protocol 772\nnetwork-delay {\"c2s\":-1}\n"), "Negative fixed values must fail validation.");
    require(!m1tmc::parse_experiment_script("protocol 772\nnetwork-delay {\"c2s\":1.5}\n"), "Fractional milliseconds must fail validation.");
    require(!m1tmc::parse_experiment_script("protocol 772\nnetwork-delay {\"other\":5}\n"), "Unknown directions must fail validation.");
}

void queue_bounds() {
    boost::asio::io_context context;

    const auto session = make_ready_session(context);

    require(session->set_network_delay(10000, 0, [] { return true; }).has_value(), "Bound fixture must configure.");

    int cancelled = 0;

    for (int index = 0; index < 128; ++index) {
        const auto on_cancelled = [&](const error_code& error, std::size_t count) {
            require(error && count == 0, "Overflow must cancel queued traffic without claiming a write.");

            ++cancelled;
        };

        require(ProxySessionTestAccess::queue(*session, 1, on_cancelled), "The bounded queue must admit 128 writes.");
    }

    require(!ProxySessionTestAccess::queue(*session, 1, {}), "The 129th write must fail explicitly.");
    require(
        session->is_closed() &&
        !session->network_delay_error().empty() &&
        cancelled == 128,
        "Overflow must close and cancel every pending write exactly once."
    );
    require(session->snapshot(1).delayed_writes == 0, "Session close must free writer queues.");

    context.run_for(milliseconds(10));
    m1tmc::PacketWriteQueue queue;
    auto large = std::make_shared<m1tmc::PendingPacketWrite>();
    large->data.resize(64 * 1024 * 1024);

    require(queue.push(large) && !queue.can_push(1), "The byte bound must hold independently of the write count.");

    queue.clear();

    require(queue.bytes() == 0 && queue.can_push(1), "Clearing must restore the byte budget.");
}

void timer_scheduling() {
    boost::asio::io_context context;

    const auto session = make_ready_session(context);

    require(session->set_network_delay(60, 0, [] { return true; }).has_value(), "Timer fixture must configure.");

    const auto started = steady_clock::now();
    bool completed = false;
    bool responsive = false;
    milliseconds elapsed{};

    const auto on_attempted = [&](const error_code& error, std::size_t count) {
        require(error && count == 0, "An unopened test socket must fail honestly at write time.");

        elapsed = std::chrono::duration_cast<milliseconds>(steady_clock::now() - started);
        completed = true;
    };

    require(ProxySessionTestAccess::queue(*session, 1, on_attempted), "A timed write must queue.");
    boost::asio::steady_timer timer(context, milliseconds(5));
    timer.async_wait([&](const error_code& error) {
        require(!error, "Other timer work must remain responsive.");

        responsive = true;
    });
    context.run_for(milliseconds(20));

    require(responsive && !completed, "The real writer must remain scheduled while other worker work completes.");
    require(session->set_network_delay(60, 0, [] { return true; }).has_value(), "An unchanged configuration must remain valid.");
    require(!completed && session->snapshot(1).delayed_writes == 1, "Repeated equal values must retain the original waiting deadline.");

    context.restart();
    context.run_for(milliseconds(100));

    require(completed && elapsed >= milliseconds(60), "The transport timer must defer the actual write attempt by elapsed monotonic time.");

    std::printf("Transport write attempt scheduled after %lld ms (unopened test socket)\n", static_cast<long long>(elapsed.count()));
}

void timer_changes_and_shutdown() {
    for (const bool cancel : {false, true}) {
        boost::asio::io_context context;
        const auto session = make_ready_session(context);
        auto permission = std::make_shared<std::atomic<bool>>(true);

        require(session->set_network_delay(1000, 1000, [permission] { return permission->load(); }).has_value(), "Both direction timers must configure.");

        int completions = 0;
        const auto started = steady_clock::now();

        for (const auto direction : {PacketDirection::ClientToServer, PacketDirection::ServerToClient}) {
            const auto completion = [&](const error_code& error, std::size_t count) {
                require(error && count == 0, "Unopened sockets and cancellation must never claim delivery.");

                ++completions;
            };

            require(ProxySessionTestAccess::queue(*session, 1, completion, direction), "Both directions must retain a pending write.");
        }

        context.run_for(milliseconds(10));

        require(completions == 0 && session->snapshot(1).delayed_writes == 2, "Each direction must wait independently.");

        if (cancel) {
            permission->store(false);
        } else {
            require(session->set_network_delay(0, 0, [] { return true; }).has_value(), "Zero must release waiting directions.");
        }

        context.restart();
        context.run_for(milliseconds(100));

        require(completions == 2 && steady_clock::now() - started < milliseconds(200), "Disable and cancellation must complete pending writes promptly, once each.");
        require(session->snapshot(1).c2s_delay_ms == 0 && session->snapshot(1).s2c_delay_ms == 0, "Released rules must no longer appear active.");
    }

    boost::asio::io_context context;
    const auto session = make_ready_session(context);

    require(session->set_network_delay(1000, 1000, [] { return true; }).has_value(), "Shutdown fixture must configure.");

    int cancelled = 0;

    const auto on_cancelled = [&](const error_code& error, std::size_t count) {
        require(error && count == 0, "Shutdown must discard waiting traffic without claiming a write.");

        ++cancelled;
    };

    require(ProxySessionTestAccess::queue(*session, 10, on_cancelled), "Shutdown traffic must queue.");
    session->stop();
    context.run_for(milliseconds(30));

    require(cancelled == 1 && session->snapshot(1).delayed_write_bytes == 0, "Shutdown must cancel timers and free retained bytes exactly once.");
}

void timing_and_bursts() {
    Fixture fixture;
    fixture.enter_play();

    auto permission = std::make_shared<std::atomic<bool>>(true);
    configure(fixture, 100, 170, permission);
    std::vector<byte> plaintext;

    for (int index = 0; index < 64; ++index) {
        std::vector<byte> payload(4096);
        std::uint32_t state = static_cast<std::uint32_t>(index + 1);

        for (auto& value : payload) {
            state = state * 1664525 + 1013904223;
            value = static_cast<byte>(state >> 24);
        }

        const auto frame = framed({0x7f, std::move(payload)}, COMPRESSION);
        plaintext.insert(plaintext.end(), frame.begin(), frame.end());
    }

    const auto client_data = encrypted(fixture.client_encryptor, plaintext);
    const auto server_data = encrypted(fixture.peer_encryptor, plaintext);
    std::vector<byte> upstream(plaintext.size());
    std::vector<byte> downstream(plaintext.size());
    bool client_sent = false;
    bool server_sent = false;
    bool c2s_done = false;
    bool s2c_done = false;
    bool responsive = false;
    milliseconds c2s_elapsed{};
    milliseconds s2c_elapsed{};
    const auto started = steady_clock::now();
    boost::asio::async_write(fixture.client, buffer(client_data), [&](const error_code& error, std::size_t) {
        require(!error, "Concurrent C2S input must write.");

        client_sent = true;
    });
    boost::asio::async_write(fixture.peer, buffer(server_data), [&](const error_code& error, std::size_t) {
        require(!error, "Concurrent S2C input must write.");

        server_sent = true;
    });
    boost::asio::async_read(fixture.peer, buffer(upstream), [&](const error_code& error, std::size_t) {
        require(!error, "C2S burst must arrive.");

        c2s_elapsed = std::chrono::duration_cast<milliseconds>(steady_clock::now() - started);
        c2s_done = true;
    });
    boost::asio::async_read(fixture.client, buffer(downstream), [&](const error_code& error, std::size_t) {
        require(!error, "S2C burst must arrive.");

        s2c_elapsed = std::chrono::duration_cast<milliseconds>(steady_clock::now() - started);
        s2c_done = true;
    });
    boost::asio::steady_timer responsiveness(fixture.context, milliseconds(10));
    responsiveness.async_wait([&](const error_code& error) {
        require(!error, "Independent worker timer must run.");

        responsive = true;
    });
    pump(fixture, milliseconds(30));

    require(
        responsive &&
        !c2s_done &&
        !s2c_done,
        "Delay scheduling must yield without forwarding early."
    );

    fixture.until([&] { return c2s_done && s2c_done && client_sent && server_sent; });

    require(c2s_elapsed >= milliseconds(100) && s2c_elapsed >= milliseconds(170), "Both directions must incur real elapsed forwarding delay.");
    require(c2s_elapsed < milliseconds(700) && s2c_elapsed < milliseconds(800), "Bursts must pipeline rather than paying the delay serially per read.");
    require(encrypted(fixture.peer_decryptor, upstream) == plaintext, "C2S framing, compression, encryption, FIFO and payloads must remain intact.");
    require(encrypted(fixture.client_decryptor, downstream) == plaintext, "S2C framing, compression, encryption, FIFO and payloads must remain intact.");

    std::printf("Encrypted bidirectional burst: C2S %lld ms, S2C %lld ms\n", static_cast<long long>(c2s_elapsed.count()), static_cast<long long>(s2c_elapsed.count()));
}

void changes_and_cancellation() {
    Fixture fixture;
    fixture.enter_play();

    auto permission = std::make_shared<std::atomic<bool>>(true);
    const auto first = framed({0x34, {byte{0}, byte{1}}}, COMPRESSION);
    const auto second = framed({0x34, {byte{0}, byte{2}}}, COMPRESSION);
    configure(fixture, 1000, 700, permission);
    fixture.client_packet(first);
    pump(fixture, milliseconds(25));

    require(fixture.peer.available() == 0, "A queued C2S frame must wait.");

    configure(fixture, 80, std::nullopt, permission);

    fixture.expect_upstream(first);
    require(fixture.server.session_snapshots().front().s2c_delay_ms == 700, "Changing C2S must retain S2C.");

    fixture.client_packet(second);
    pump(fixture, milliseconds(20));
    configure(fixture, 0, 0, permission);

    fixture.expect_upstream(second);
    require(fixture.server.session_snapshots().front().c2s_delay_ms == 0, "Zero disables a rule.");

    configure(fixture, 1000, 1000, permission);
    fixture.client_packet(first);
    fixture.server_packet(second);
    pump(fixture, milliseconds(20));
    const auto revoked = steady_clock::now();
    permission->store(false);

    fixture.expect_upstream(first);
    fixture.expect_client(second);
    require(steady_clock::now() - revoked < milliseconds(200), "Cancellation must promptly release both FIFO queues.");
    require(fixture.server.session_snapshots().front().c2s_delay_ms == 0 && fixture.server.session_snapshots().front().s2c_delay_ms == 0, "Revoked rules must disappear even without new input.");
}

void binding_and_disconnect() {
    Fixture fixture;

    auto permission = std::make_shared<std::atomic<bool>>(true);
    auto binding = fixture.server.session_snapshots().front();

    require(!fixture.server.set_network_delay(binding, 100, 100, [] { return true; }), "Handshake and login delay must be rejected.");

    fixture.enter_play();

    binding = fixture.server.session_snapshots().front();
    auto stale = binding;
    ++stale.protocol_generation;

    require(!fixture.server.set_network_delay(stale, 10, 10, [] { return true; }), "Stale protocol bindings must fail.");

    stale = binding;
    stale.identity += "stale";

    require(!fixture.server.set_network_delay(stale, 10, 10, [] { return true; }), "Stale session identities must fail.");
    require(!fixture.server.set_network_delay(binding, 10001, 0, [] { return true; }), "Excessive delay must fail.");
    require(!fixture.server.set_network_delay(binding, 10, 0, [] { return false; }), "Cancelled submission must fail.");

    configure(fixture, 1000, 1000, permission);
    const auto frame = framed({0x34, {byte{0}, byte{1}}}, COMPRESSION);

    fixture.client_packet(frame);
    pump(fixture, milliseconds(20));
    error_code error;
    fixture.client.shutdown(tcp::socket::shutdown_send, error);
    fixture.until([&] { return fixture.server.session_snapshots().empty(); });

    require(fixture.peer.available() == 0, "Disconnect must discard waiting traffic.");
    require(!fixture.server.set_network_delay(binding, 1, 1, [] { return true; }), "Closed sessions cannot accept stale rules.");

    Fixture next(fixture.network, 772, m1tmc::test::proxy::SECRET, byte{45});
    next.enter_play();

    const auto current = next.server.session_snapshots().front();

    require(
        current.number != binding.number &&
        current.c2s_delay_ms == 0 &&
        current.s2c_delay_ms == 0,
        "Reconnect must start without inherited rules."
    );
}

}

int main(int argc, char** argv) {
    runner_validation();
    queue_bounds();
    timer_scheduling();
    timer_changes_and_shutdown();

    if (argc > 1 && std::string_view(argv[1]) == "--no-sockets") {
        return 0;
    }

    try {
        timing_and_bursts();
        changes_and_cancellation();
        binding_and_disconnect();
    } catch (const boost::system::system_error& error) {
        if (error.code().value() == EPERM || error.code().value() == EACCES) {
            std::fprintf(stderr, "Socket forwarding checks unavailable: %s\n", error.what());

            return 77;
        }

        throw;
    }
}
