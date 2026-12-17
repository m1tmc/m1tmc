// SPDX-License-Identifier: MPL-2.0

#include "ProxyTestSupport.hpp"
#include "transport/ProxySession.hpp"

#include <boost/asio/error.hpp>
#include <boost/asio/steady_timer.hpp>

#include <array>
#include <chrono>
#include <memory>
#include <random>
#include <string>
#include <vector>

namespace {

using boost::asio::async_write;
using boost::asio::buffer;
using boost::asio::io_context;
using boost::asio::write;
using boost::asio::ip::address_v4;
using boost::asio::ip::tcp;
using boost::system::error_code;
using m1tmc::encode_handshake_packet;
using m1tmc::encode_minecraft_frame;
using m1tmc::get_protocol_definition;
using m1tmc::HandshakeIntent;
using m1tmc::InterceptionAction;
using m1tmc::InterceptionCommand;
using m1tmc::MinecraftPacket;
using m1tmc::PlayPacketEvent;
using m1tmc::ProxyMode;
using m1tmc::ProxySession;
using m1tmc::ProxyTimeouts;
using m1tmc::test::play_packet_identifier;
using m1tmc::test::require;
using m1tmc::test::proxy::C2S;
using m1tmc::test::proxy::COMPRESSION;
using m1tmc::test::proxy::Fixture;
using m1tmc::test::proxy::framed;
using m1tmc::test::proxy::joined;
using m1tmc::test::proxy::S2C;
using std::array;
using std::byte;
using std::expected;
using std::make_shared;
using std::mt19937;
using std::size_t;
using std::string;
using std::uint64_t;
using std::vector;
using std::weak_ptr;
using std::chrono::milliseconds;
using std::chrono::steady_clock;

void pump(io_context& context, milliseconds duration) {
    bool elapsed = false;
    boost::asio::steady_timer interval(context, duration);
    interval.async_wait([&](const error_code& error) {
        require(!error, "The fixture interval must expire normally.");
        elapsed = true;
    });

    context.restart();
    while (!elapsed) {
        require(context.run_one() == 1, "The event loop must remain active until the fixture interval ends.");
    }
}

void send_handshake(Fixture& fixture, HandshakeIntent intent) {
    const auto handshake = encode_handshake_packet({fixture.protocol_version, "local.invalid", 25565, intent}).value();
    const auto rewritten = encode_handshake_packet({fixture.protocol_version, "127.0.0.1", fixture.upstream.local_endpoint().port(), intent}).value();
    const auto expected = encode_minecraft_frame(rewritten).value();
    write(fixture.client, buffer(encode_minecraft_frame(handshake).value()));

    require(fixture.receive(fixture.peer, expected.size()) == expected, "The lifecycle fixture must enter its requested protocol state.");
}

void enter_configuration(Fixture& fixture) {
    fixture.begin_encryption();
    const auto definition = get_protocol_definition(fixture.protocol_version);
    const auto success = joined(framed({*definition->login.set_compression, {byte{COMPRESSION}}}), framed({definition->login.success, fixture.success_payload()}, COMPRESSION));
    fixture.server_packet(success);

    fixture.expect_client(success);

    const auto acknowledged = framed({*definition->login.acknowledged, {}}, COMPRESSION);

    fixture.client_packet(acknowledged);

    fixture.expect_upstream(acknowledged);
}

vector<byte> incompressible_payload(size_t size) {
    mt19937 generator(1);

    vector<byte> payload(size);

    for (byte& value : payload) {
        value = static_cast<byte>(generator() & 255);
    }

    return payload;
}

void test_raw_relay_encryption_snapshot() {
    Fixture fixture(ProxyMode::Relay);
    fixture.begin_encryption();
    const auto current = fixture.server.session_snapshots().front();

    require(
        current.wire_encrypted &&
        !current.encrypted &&
        !current.inspecting &&
        !current.ready &&
        current.state == m1tmc::ProtocolState::Login,
        "Raw relay must report observed wire encryption without claiming inspection, sending readiness or an unobserved Play transition."
    );
}

void test_handshake_timeout_with_partial_input() {
    ProxyTimeouts timeouts;

    timeouts.handshake = milliseconds(150);
    Fixture fixture(ProxyMode::Relay, {}, 772, timeouts);
    size_t closures = 0;
    fixture.server.set_session_closed_observer([&](uint64_t) { ++closures; });
    write(fixture.client, buffer(array{byte{0x80}}));
    pump(fixture.context, milliseconds(90));

    require(fixture.server.session_snapshots().size() == 1, "An incomplete Handshake may wait within its deadline.");

    const auto number = fixture.server.session_snapshots().front().number;
    const auto alias_server = fixture.server.entity_alias_server(number);

    require(
        alias_server &&
        alias_server->host == "127.0.0.1" &&
        alias_server->port == fixture.upstream.local_endpoint().port(),
        "Alias scope must use the configured upstream host and port for this active session."
    );
    require(!fixture.server.entity_alias_server(number + 1), "A missing session must never receive a fallback alias scope.");

    write(fixture.client, buffer(array{byte{0x80}}));

    pump(fixture.context, milliseconds(90));

    require(fixture.server.session_snapshots().empty() && closures == 1, "More incomplete bytes must not restart the absolute Handshake deadline.");
    require(!fixture.server.entity_alias_server(number), "A closed session must release its alias scope.");

    fixture.server.stop();

    pump(fixture.context, milliseconds(20));

    require(closures == 1, "Canceled reads and timers must not close a timed-out session twice.");
}

void test_status_and_login_deadlines() {
    for (const auto intent : {HandshakeIntent::Status, HandshakeIntent::Login}) {
        ProxyTimeouts timeouts;
        timeouts.status = milliseconds(100);
        timeouts.login = milliseconds(100);
        auto reason = m1tmc::SessionEnd::Disconnected;
        Fixture fixture(ProxyMode::Relay, {}, 772, timeouts);
        fixture.server.set_session_end_observer([&](uint64_t, m1tmc::SessionEnd end) { reason = end; });
        send_handshake(fixture, intent);
        const auto packet = framed({127, {byte{1}}});
        const auto started = steady_clock::now();
        pump(fixture.context, milliseconds(60));

        if (intent == HandshakeIntent::Login) {
            const auto elapsed = std::chrono::duration_cast<milliseconds>(steady_clock::now() - started);
            require(elapsed < timeouts.login, "The fixture must dispatch its Login activity before expiry. Wait ms=" + std::to_string(elapsed.count()));
            write(fixture.client, buffer(packet));

            require(fixture.receive(fixture.peer, packet.size()) == packet, "An unrelated Login packet must still pass unchanged.");
        }

        pump(fixture.context, milliseconds(60));

        require(fixture.server.session_snapshots().empty(), "Status and Login must finish within their own absolute deadlines.");
        const auto expected = intent == HandshakeIntent::Status ? m1tmc::SessionEnd::None : m1tmc::SessionEnd::LoginTimedOut;
        require(reason == expected, "Only a Login timeout should replace the last join diagnostic.");
    }
}

void test_configuration_deadlines() {
    for (const bool restarting : {false, true}) {
        ProxyTimeouts timeouts;
        timeouts.configuration = milliseconds(100);
        Fixture fixture(ProxyMode::AgentIntercept, {}, 772, timeouts);

        if (restarting) {
            fixture.enter_play();

            const auto start = framed({play_packet_identifier(772, S2C, "start_configuration"), {}}, COMPRESSION);

            fixture.server_packet(start);

            fixture.expect_client(start);
        } else {
            enter_configuration(fixture);
        }

        pump(fixture.context, milliseconds(130));

        require(fixture.server.session_snapshots().empty(), "Configuration must time out while awaiting either completion or the restart acknowledgement.");
    }
}

void test_play_cancels_setup_deadlines() {
    for (const int version : {47, 772}) {
        ProxyTimeouts timeouts;
        timeouts.handshake = milliseconds(150);
        timeouts.login = milliseconds(150);
        timeouts.configuration = milliseconds(150);
        Fixture fixture(ProxyMode::AgentIntercept, {}, version, timeouts);
        fixture.enter_play();

        pump(fixture.context, milliseconds(190));

        require(fixture.server.session_snapshots().size() == 1 && fixture.server.session_snapshots().front().ready, "Entering native Play must cancel every previous setup deadline.");
    }
}

void test_inactivity_tracks_both_directions() {
    for (const auto mode : {ProxyMode::Relay, ProxyMode::AgentIntercept}) {
        ProxyTimeouts timeouts;
        timeouts.inactivity = milliseconds(180);
        timeouts.login = milliseconds(100);
        Fixture fixture(mode, {}, mode == ProxyMode::Relay ? 999 : 772, timeouts);

        if (mode == ProxyMode::Relay) {
            send_handshake(fixture, HandshakeIntent::Login);
        } else {
            fixture.enter_play();
        }

        const auto packet = framed({32767, {byte{1}, byte{2}}}, COMPRESSION);

        steady_clock::time_point sent;
        for (size_t index = 0; index < 3; ++index) {
            const auto start = steady_clock::now();
            pump(fixture.context, milliseconds(110));
            const auto elapsed = std::chrono::duration_cast<milliseconds>(steady_clock::now() - start);
            require(elapsed < timeouts.inactivity && fixture.server.session_snapshots().size() == 1, "Recent traffic must keep the session alive. Relay=" +
                std::to_string(mode == ProxyMode::Relay) + " interval=" + std::to_string(index) + " wait ms=" + std::to_string(elapsed.count()));

            sent = steady_clock::now();

            if (mode == ProxyMode::Relay) {
                tcp::socket& source = index % 2 == 0 ? fixture.client : fixture.peer;
                tcp::socket& destination = index % 2 == 0 ? fixture.peer : fixture.client;
                write(source, buffer(packet));

                require(fixture.receive(destination, packet.size()) == packet, "Opaque activity must preserve every original byte.");
            } else if (index % 2 == 0) {
                fixture.client_packet(packet);

                fixture.expect_upstream(packet);
            } else {
                fixture.server_packet(packet);

                fixture.expect_client(packet);
            }
        }

        fixture.until([&] { return fixture.server.session_snapshots().empty(); });
        require(steady_clock::now() - sent >= timeouts.inactivity, "The last forwarded packet must restart the full inactivity interval.");
    }
}

void test_stalled_relay_writes() {
    for (const auto direction : {C2S, S2C}) {
        ProxyTimeouts timeouts;
        timeouts.write = milliseconds(100);
        Fixture fixture(ProxyMode::Relay, {}, 999, timeouts);
        send_handshake(fixture, HandshakeIntent::Login);
        tcp::socket& source = direction == C2S ? fixture.client : fixture.peer;
        tcp::socket& destination = direction == C2S ? fixture.peer : fixture.client;
        destination.set_option(tcp::socket::receive_buffer_size(1024));
        const auto data = make_shared<vector<byte>>(16 * 1024 * 1024, byte{0x42});
        bool completed = false;
        async_write(source, buffer(*data), [data, &completed](const error_code&, size_t) { completed = true; });
        fixture.until([&] { return fixture.server.session_snapshots().empty(); });
        error_code ignored;
        source.close(ignored);
        fixture.until([&] { return completed; });
    }
}

void test_write_timeout_cancels_injections_once() {
    for (const auto direction : {C2S, S2C}) {
        vector<PlayPacketEvent> receipts;
        ProxyTimeouts timeouts;
        timeouts.write = milliseconds(500);
        Fixture fixture(ProxyMode::AgentIntercept, {}, 772, timeouts);
        fixture.enter_play();

        tcp::socket& destination = direction == C2S ? fixture.peer : fixture.client;
        destination.set_option(tcp::socket::receive_buffer_size(1024));
        fixture.server.set_packet_observer([&](uint64_t, const PlayPacketEvent& event) {
            if (event.delivery) {
                receipts.push_back(event);
            }
        });
        const MinecraftPacket packet{32767, incompressible_payload(1024 * 1024)};
        vector<uint64_t> sequences;

        for (size_t index = 0; index < 6; ++index) {
            const auto queued = fixture.server.script_send(1, packet, direction);

            require(queued.has_value(), "The timeout fixture must queue its valid injections.");

            sequences.push_back(*queued);
        }

        fixture.until([&] { return fixture.server.session_snapshots().empty(); });

        require(receipts.size() == sequences.size(), "A write timeout must finish every active and pending injection exactly once.");

        size_t failed = 0;

        for (size_t index = 0; index < receipts.size(); ++index) {
            const auto& delivery = *receipts[index].delivery;

            require(delivery.send_sequence == sequences[index], "Timeout receipts must preserve queue order and send identity.");

            if (!delivery.written) {
                ++failed;

                require(!delivery.error.empty(), "Every canceled injection must report its failure.");
            }
        }

        require(failed != 0, "A peer that stops reading must trigger cancellation rather than retain pending writes indefinitely.");

        fixture.server.stop();
        fixture.context.restart();
        fixture.context.run();

        require(receipts.size() == sequences.size(), "Late socket and timer handlers must not duplicate timeout receipts.");
    }
}

void test_disconnect_drains_queued_writes() {
    for (const auto direction : {C2S, S2C}) {
        vector<PlayPacketEvent> receipts;
        Fixture fixture;
        fixture.enter_play();

        fixture.server.set_packet_observer([&](uint64_t, const PlayPacketEvent& event) {
            if (event.delivery) {
                receipts.push_back(event);
            }
        });
        const MinecraftPacket packet{32767, incompressible_payload(1024 * 1024)};
        const auto frame = framed(packet, COMPRESSION);
        vector<byte> expected_bytes;

        for (size_t index = 0; index < 6; ++index) {
            require(fixture.server.script_send(1, packet, direction).has_value(), "The disconnect fixture must queue its injections before EOF.");

            expected_bytes.insert(expected_bytes.end(), frame.begin(), frame.end());
        }

        tcp::socket& source = direction == C2S ? fixture.client : fixture.peer;
        source.shutdown(tcp::socket::shutdown_send);
        fixture.until([&] {
            const auto snapshots = fixture.server.session_snapshots();

            return snapshots.empty() || !snapshots.front().ready;
        });

        require(fixture.server.session_snapshots().size() == 1 && receipts.size() < 6, "EOF must stop new work while retaining outstanding writes until they drain.");
        require(!fixture.server.script_send(1, packet, direction), "A disconnecting session must reject new injections.");

        if (direction == C2S) {
            fixture.expect_upstream(expected_bytes);
        } else {
            fixture.expect_client(expected_bytes);
        }

        fixture.until([&] { return fixture.server.session_snapshots().empty(); });

        require(receipts.size() == 6, "A normal EOF must preserve a single receipt for every queued write.");

        for (const auto& receipt : receipts) {
            require(receipt.delivery->written, "Writes drained before normal closure must retain their successful delivery receipts.");
        }
    }
}

void test_disconnect_has_absolute_deadline() {
    ProxyTimeouts timeouts;

    constexpr size_t packet_count = 96;
    size_t successful = 0;
    size_t failed = 0;
    timeouts.write = milliseconds(500);
    Fixture fixture(ProxyMode::AgentIntercept, {}, 772, timeouts);
    constexpr int compression_threshold = 128 * 1024;
    fixture.enter_play(compression_threshold);
    fixture.peer.set_option(tcp::socket::receive_buffer_size(128 * 1024));

    fixture.server.set_packet_observer([&](uint64_t, const PlayPacketEvent& event) {
        if (event.delivery) {
            if (event.delivery->written) {
                ++successful;
            } else {
                ++failed;
            }
        }
    });
    const MinecraftPacket packet{32767, incompressible_payload(64 * 1024)};

    const auto queue_started = steady_clock::now();
    for (size_t index = 0; index < packet_count; ++index) {
        require(fixture.server.script_send(1, packet, C2S).has_value(), "The drain deadline fixture must queue valid packets before EOF.");
    }

    const auto queued = steady_clock::now();
    fixture.client.shutdown(tcp::socket::shutdown_send);
    fixture.until([&] {
        const auto snapshots = fixture.server.session_snapshots();

        return snapshots.empty() || !snapshots.front().ready;
    });

    if (fixture.server.session_snapshots().size() != 1) {
        const auto enqueue_ms = std::chrono::duration_cast<milliseconds>(queued - queue_started).count();
        const auto elapsed_ms = std::chrono::duration_cast<milliseconds>(steady_clock::now() - queue_started).count();
        require(false, "Expected pending writes at EOF. Enqueue ms=" + std::to_string(enqueue_ms) +
            " total ms=" + std::to_string(elapsed_ms) + " written=" + std::to_string(successful) + " failed=" + std::to_string(failed));
    }

    const size_t completed_before_drain = successful;
    fixture.peer.non_blocking(true);
    array<byte, 128 * 1024> discarded{};
    const auto drain_started = steady_clock::now();
    const auto deadline = drain_started + milliseconds(800);
    size_t read_bytes = 0;
    size_t intervals = 0;

    while (!fixture.server.session_snapshots().empty() && steady_clock::now() < deadline) {
        error_code error;
        read_bytes += fixture.peer.read_some(buffer(discarded), error);
        require(!error || error == boost::asio::error::would_block || error == boost::asio::error::try_again, "The draining peer must remain readable. " + error.message());
        pump(fixture.context, milliseconds(40));
        ++intervals;
    }

    const auto elapsed = std::chrono::duration_cast<milliseconds>(steady_clock::now() - drain_started);
    const auto evidence = " Drain ms=" + std::to_string(elapsed.count()) + " intervals=" + std::to_string(intervals) +
        " read bytes=" + std::to_string(read_bytes) + " initial=" + std::to_string(completed_before_drain) +
        " written=" + std::to_string(successful) + " failed=" + std::to_string(failed);
    require(successful > completed_before_drain, "Individual writes must keep making progress during the drain deadline test." + evidence);
    require(fixture.server.session_snapshots().empty() && failed != 0, "The complete disconnect drain must have a deadline even while individual writes keep completing." + evidence);
    require(successful + failed == packet_count, "Every queued write must settle exactly once." + evidence);
}

void test_quiet_replacement_timeout_and_cancel() {
    Fixture fixture;
    fixture.enter_play();

    const auto before = fixture.server.session_snapshots().front();
    size_t completions = 0;

    const auto on_timeout = [&](expected<uint64_t, string> result) {
        require(!result && result.error().contains("timed out"), "A quiet replacement must report its own timeout.");

        ++completions;
    };

    require(fixture.server.script_replace(1, {0x34, {byte{0}, byte{6}}}, C2S, 100, on_timeout).has_value(), "A quiet replacement must arm.");

    fixture.until([&] { return completions == 1; });
    const auto after = fixture.server.session_snapshots().front();

    require(after.client_bytes == before.client_bytes && after.server_bytes == before.server_bytes, "Replacement expiration must not send test packets or metadata to either peer.");
    require(fixture.server.script_replace(1, {0x34, {byte{0}, byte{7}}}, C2S, 100, [&](expected<uint64_t, string>) { ++completions; }).has_value(),
        "A replacement must arm again after its timeout.");

    fixture.server.cancel_script_replacement(1);

    InterceptionCommand command{InterceptionAction::Arm, C2S, 0x34};
    command.timeout_ms = 100;

    require(fixture.server.interception_command(1, command).contains("enabled"), "Manual interception must arm after the replacement is canceled.");

    const auto original = framed({0x34, {byte{0}, byte{5}}}, COMPRESSION);

    fixture.client_packet(original);
    fixture.until([&] { return fixture.server.interception_snapshot(1).held.has_value(); });
    fixture.server.cancel_script_replacement(1);

    fixture.expect_upstream(original);

    const auto interception = fixture.server.interception_snapshot(1);

    require(
        completions == 1 &&
        interception.last_decision &&
        interception.last_decision->action == "timeout_forward",
        "Canceling an inactive replacement must preserve the manual hold's timeout."
    );
    const auto on_close = [&](expected<uint64_t, string> result) {
        require(!result && result.error().contains("closed"), "Stopping must complete an armed replacement as a closure.");

        ++completions;
    };

    require(fixture.server.script_replace(1, {0x34, {byte{0}, byte{8}}}, C2S, 100, on_close).has_value(), "A replacement must arm before shutdown.");

    fixture.server.stop();
    fixture.context.restart();
    fixture.context.run();

    require(completions == 2, "Shutdown and a canceled replacement timer must complete the request only once.");
}

void test_manual_hold_timer_replacement() {
    vector<PlayPacketEvent> receipts;

    Fixture fixture;
    fixture.enter_play();

    fixture.server.set_packet_observer([&](uint64_t, const PlayPacketEvent& event) {
        if (event.delivery) {
            receipts.push_back(event);
        }
    });
    InterceptionCommand command{InterceptionAction::Arm, C2S, 0x34};
    command.timeout_ms = 100;
    fixture.server.interception_command(1, command);

    require(fixture.server.interception_snapshot(1).armed, "A timed hold must arm before timer replacement.");

    const auto original = framed({0x34, {byte{0}, byte{5}}}, COMPRESSION);

    fixture.client_packet(original);
    fixture.until([&] { return fixture.server.interception_snapshot(1).held.has_value(); });
    auto held = fixture.server.interception_snapshot(1);
    InterceptionCommand release{InterceptionAction::Forward};
    release.sequence = held.held->sequence;
    fixture.server.interception_command(1, release);

    require(!fixture.server.interception_snapshot(1).held, "Explicit forwarding must release the original timed hold.");
    fixture.expect_upstream(original);

    fixture.until([&] { return !receipts.empty(); });

    require(
        receipts.size() == 1 &&
        receipts.front().delivery->written &&
        receipts.front().delivery->held_sequence == release.sequence,
        "The original timed hold must complete its write once with the matching sequence."
    );

    command.hold_mode = m1tmc::InterceptionHoldMode::UntilReleased;
    fixture.server.interception_command(1, command);

    require(fixture.server.interception_snapshot(1).armed, "Unlimited mode must arm after canceling a timed hold.");

    fixture.client_packet(original);
    fixture.until([&] { return fixture.server.interception_snapshot(1).held.has_value(); });
    const auto sequence = fixture.server.interception_snapshot(1).held->sequence;
    pump(fixture.context, milliseconds(150));
    held = fixture.server.interception_snapshot(1);

    require(
        held.held &&
        held.held->sequence == sequence &&
        held.hold_mode == m1tmc::InterceptionHoldMode::UntilReleased,
        "A canceled timer must not release a later unlimited hold."
    );
    require(receipts.size() == 1 && fixture.peer.available() == 0, "Canceling the old timer must not duplicate or transmit either held packet.");

    fixture.server.stop();
    fixture.context.restart();
    fixture.context.run();

    require(fixture.server.session_snapshots().empty(), "Disconnect must clean up an unlimited hold without waiting for a timer.");
    require(receipts.size() == 1, "Disconnect and canceled timers must not complete the original write again.");
}

void test_selective_transport_order_and_transition() {
    Fixture fixture;
    fixture.enter_play();

    InterceptionCommand arm{InterceptionAction::Arm, C2S, 0x34};
    arm.hold_mode = m1tmc::InterceptionHoldMode::UntilReleased;
    arm.policy = m1tmc::InterceptionPolicy::SelectedOnly;
    fixture.server.interception_command(1, arm);

    require(fixture.server.interception_snapshot(1).armed, "Selective transport fixture must arm.");

    const auto held_frame = framed({0x34, {byte{0}, byte{5}}}, COMPRESSION);
    const auto follower = framed({0x34, {byte{0}, byte{6}}}, COMPRESSION);

    fixture.client_packet(joined(held_frame, follower));

    fixture.expect_upstream(follower);

    auto held = fixture.server.interception_snapshot(1);

    require(
        held.held &&
        held.frames == 1 &&
        held.policy == arm.policy,
        "A real encrypted stream must forward the later match while retaining only the head."
    );

    InterceptionCommand edit{InterceptionAction::EditField};
    edit.sequence = held.held->sequence;
    edit.expected_revision = held.edit_revision;
    edit.expression = "slotId=7";
    fixture.server.interception_command(1, edit);
    const auto edited = fixture.server.interception_snapshot(1);

    require(
        edited.held &&
        edited.held->sequence == held.held->sequence &&
        edited.held->packet.identifier == 0x34 &&
        edited.held->packet.payload == vector<byte>{byte{0}, byte{5}} &&
        edited.edited &&
        edited.edited->identifier == 0x34 &&
        edited.edited->payload == vector<byte>{byte{0}, byte{7}} &&
        edited.edit_revision > held.edit_revision,
        "The accepted selective edit must retain the held identity and original bytes, store edited bytes, and advance its revision."
    );

    InterceptionCommand release{InterceptionAction::Forward};
    release.sequence = held.held->sequence;
    release.expected_revision = edited.edit_revision;
    fixture.server.interception_command(1, release);
    const auto forwarded = fixture.server.interception_snapshot(1);

    require(
        !forwarded.held &&
        forwarded.last_decision &&
        forwarded.last_decision->held_sequence == release.sequence &&
        forwarded.last_decision->action == "forward_edited",
        "Explicit forwarding must release the accepted selective edit."
    );

    fixture.expect_upstream(framed({0x34, {byte{0}, byte{7}}}, COMPRESSION));

    fixture.server.interception_command(1, release);
    pump(fixture.context, milliseconds(20));
    const auto stale = fixture.server.interception_snapshot(1);

    require(
        !stale.held &&
        stale.edit_revision == forwarded.edit_revision &&
        stale.last_decision &&
        stale.last_decision->held_sequence == release.sequence &&
        stale.last_decision->action == "forward_edited" &&
        fixture.peer.available() == 0,
        "A stale release must preserve the completed decision and must not transmit duplicate bytes."
    );

    fixture.server.interception_command(1, arm);

    require(fixture.server.interception_snapshot(1).armed, "The transition fixture must rearm after selective forwarding.");

    fixture.client_packet(held_frame);
    fixture.until([&] { return fixture.server.interception_snapshot(1).held.has_value(); });
    const auto transition = framed({play_packet_identifier(772, S2C, "start_configuration"), {}}, COMPRESSION);

    fixture.server_packet(transition);
    fixture.until([&] { return fixture.server.session_snapshots().empty(); });

    require(!fixture.server.interception_snapshot(1).held, "A Play transition must close and clear an incompatible outstanding selective hold.");
}

void test_session_lifetime_after_stop() {
    io_context context;

    tcp::acceptor listener(context, {address_v4::loopback(), 0});
    tcp::acceptor upstream(context, {address_v4::loopback(), 0});
    tcp::socket client(context);
    client.connect(listener.local_endpoint());
    auto accepted = listener.accept();
    auto session = make_shared<ProxySession>(std::move(accepted), context,
                                             m1tmc::UpstreamTarget{"127.0.0.1", upstream.local_endpoint().port(), upstream.local_endpoint()}, ProxyMode::Relay, nullptr, nullptr);
    const weak_ptr<ProxySession> lifetime = session;
    size_t closures = 0;
    session->set_closed_callback([&] { ++closures; });
    session->connect_to_server();
    session->connect_to_server();
    pump(context, milliseconds(10));
    write(client, buffer(array{byte{0x80}}));
    pump(context, milliseconds(10));
    session->stop();
    session->stop();
    session.reset();
    context.restart();
    context.run();

    require(lifetime.expired() && closures == 1, "Stopped sessions must release every pending read, timer, and self-reference exactly once.");
}

void test_connect_timeout_and_refusal() {
    for (const bool stalled : {false, true}) {
        io_context context;
        tcp::acceptor listener(context, {address_v4::loopback(), 0});
        tcp::acceptor upstream(context);
        upstream.open(tcp::v4());
        upstream.bind({address_v4::loopback(), 0});
        upstream.listen(1);
        const auto endpoint = upstream.local_endpoint();
        vector<tcp::socket> waiting;
        size_t connected = 0;
        size_t completed = 0;
        string last_connect_error;

        if (stalled) {
            for (size_t index = 0; index < 8; ++index) {
                waiting.emplace_back(context);
                waiting.back().async_connect(endpoint, [&](const error_code& error) {
                    ++completed;

                    if (error) {
                        last_connect_error = error.message();
                    }

                    if (!error) {
                        ++connected;
                    }
                });
            }

            pump(context, milliseconds(40));

            require(connected != 0 && connected < waiting.size(), "The loopback fixture must fill the upstream listen backlog without accepting connections. connected=" + std::to_string(connected) + " completed=" + std::to_string(completed) + " pending=" + std::to_string(waiting.size() - completed) + " last_error=" + (last_connect_error.empty() ? "none" : last_connect_error));
        } else {
            upstream.close();
        }

        tcp::socket client(context);
        client.connect(listener.local_endpoint());
        auto accepted = listener.accept();
        ProxyTimeouts timeouts;
        timeouts.connect = milliseconds(100);
        auto session = make_shared<ProxySession>(std::move(accepted), context, m1tmc::UpstreamTarget{"127.0.0.1", endpoint.port(), endpoint}, ProxyMode::Relay, nullptr, nullptr, timeouts);
        const weak_ptr<ProxySession> lifetime = session;
        size_t closures = 0;
        session->set_closed_callback([&] { ++closures; });
        const auto connect_started = steady_clock::now();
        session->connect_to_server();
        const auto setup = std::chrono::duration_cast<milliseconds>(steady_clock::now() - connect_started);
        const auto completion_deadline = connect_started + milliseconds(140);
        context.restart();

        size_t handlers = 0;
        while (!session->is_closed()) {
            if (!context.run_one_until(completion_deadline)) {
                const auto elapsed_ms = std::chrono::duration_cast<milliseconds>(steady_clock::now() - connect_started).count();
                require(false, "Upstream connect exceeded 140 ms. Elapsed ms=" + std::to_string(elapsed_ms) +
                    " setup ms=" + std::to_string(setup.count()) + " stopped=" + std::to_string(context.stopped()) +
                    " stalled=" + std::to_string(stalled) + " handlers=" + std::to_string(handlers) +
                    " connected=" + std::to_string(connected) + " completed=" + std::to_string(completed));
            }
            ++handlers;
        }

        const auto connect_elapsed = steady_clock::now() - connect_started;

        require(!stalled || connect_elapsed >= timeouts.connect, "The stalled fixture must exercise the connect deadline rather than immediate refusal. connected=" + std::to_string(connected) + " completed=" + std::to_string(completed) + " pending=" + std::to_string(waiting.size() - completed) + " last_error=" + (last_connect_error.empty() ? "none" : last_connect_error));
        require(session->is_closed() && closures == 1, "Refused and stalled upstream connections must close the session within its connect deadline.");
        require(session->close_reason() == m1tmc::SessionEnd::DestinationUnavailable, "A failed upstream connection must identify the unavailable destination.");

        session.reset();

        error_code ignored;

        for (auto& socket : waiting) {
            socket.close(ignored);
        }

        context.restart();
        context.run();

        require(lifetime.expired() && closures == 1, "A connect timeout must cancel its pending socket operation and release the session exactly once.");
    }
}

}

int main() {
    return m1tmc::test::run([&] {
        test_raw_relay_encryption_snapshot();
        test_handshake_timeout_with_partial_input();
        test_status_and_login_deadlines();
        test_configuration_deadlines();
        test_play_cancels_setup_deadlines();
        test_inactivity_tracks_both_directions();
        test_stalled_relay_writes();
        test_write_timeout_cancels_injections_once();
        test_disconnect_drains_queued_writes();
        test_disconnect_has_absolute_deadline();
        test_quiet_replacement_timeout_and_cancel();
        test_manual_hold_timer_replacement();
        test_selective_transport_order_and_transition();
        test_session_lifetime_after_stop();
        test_connect_timeout_and_refusal();

        return 0;
    });
}
