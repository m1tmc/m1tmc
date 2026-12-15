// SPDX-License-Identifier: MPL-2.0

#include "ProxyStreamTests.hpp"
#include "ProxyTestSupport.hpp"

#include <array>
#include <chrono>
#include <cstddef>
#include <string>
#include <utility>
#include <vector>

using m1tmc::test::require;

namespace m1tmc::test::stream {

using boost::asio::buffer;
using boost::asio::write;
using boost::asio::ip::tcp;
using boost::system::error_code;
using m1tmc::encode_handshake_packet;
using m1tmc::encode_minecraft_frame;
using m1tmc::encode_varint;
using m1tmc::HandshakeIntent;
using m1tmc::PlayPacketEvent;
using m1tmc::ProxyMode;
using m1tmc::test::proxy::C2S;
using m1tmc::test::proxy::COMPRESSION;
using m1tmc::test::proxy::Fixture;
using m1tmc::test::proxy::framed;
using m1tmc::test::proxy::joined;
using std::byte;
using std::expected;
using std::size_t;
using std::span;
using std::string;
using std::uint64_t;
using std::vector;
using std::chrono::milliseconds;

void test_raw_relay_bidirectional() {
    Fixture fixture(ProxyMode::Relay);
    const auto handshake = encode_handshake_packet({999, "local.invalid", 25565, HandshakeIntent::Login}).value();
    const auto frame = encode_minecraft_frame(handshake).value();
    const auto rewritten = encode_handshake_packet({999, "127.0.0.1", fixture.upstream.local_endpoint().port(), HandshakeIntent::Login}).value();
    const auto expected_handshake = encode_minecraft_frame(rewritten).value();
    const vector<byte> client_data(200000, byte{0xff});
    const vector<byte> server_data(200000, byte{0xfe});

    write(fixture.client, buffer(frame.data(), 1));
    fixture.context.restart();
    fixture.context.run_for(milliseconds(5));

    require(fixture.peer.available() == 0, "A fragmented handshake must remain buffered until it is complete.");

    write(fixture.client, buffer(joined(span<const byte>(frame).subspan(1), client_data)));
    const vector<byte> expected_client_data = joined(expected_handshake, client_data);

    require(fixture.receive(fixture.peer, expected_client_data.size()) == expected_client_data, "Raw relay must rewrite only the handshake and preserve a client stream larger than the receive buffer.");

    write(fixture.peer, buffer(server_data));

    require(fixture.receive(fixture.client, server_data.size()) == server_data, "Raw relay must preserve a server stream larger than the receive buffer.");

    fixture.until([&] {
        const auto snapshot = fixture.server.session_snapshots().front();

        return snapshot.client_bytes == expected_client_data.size() && snapshot.server_bytes == server_data.size();
    });
    const auto snapshot = fixture.server.session_snapshots().front();

    require(
        snapshot.protocol == 999 &&
        !snapshot.inspecting &&
        !snapshot.ready,
        "An unsupported relay protocol must remain connected without inspection or injection."
    );
}

void test_status_passthrough() {
    Fixture fixture(ProxyMode::OfflineIntercept);
    const auto handshake = encode_handshake_packet({772, "local.invalid", 25565, HandshakeIntent::Status}).value();
    const auto rewritten = encode_handshake_packet({772, "127.0.0.1", fixture.upstream.local_endpoint().port(), HandshakeIntent::Status}).value();
    write(fixture.client, buffer(encode_minecraft_frame(handshake).value()));
    const auto expected_handshake = encode_minecraft_frame(rewritten).value();

    require(fixture.receive(fixture.peer, expected_handshake.size()) == expected_handshake, "Status must retain the upstream handshake address rewrite.");

    const auto request = framed({0, {}});
    write(fixture.client, buffer(request));

    require(fixture.receive(fixture.peer, request.size()) == request, "Status requests must remain unchanged.");

    const string json = R"({ "version": {"name":"test", "protocol":772}, "players":{"max":20,"online":1}, "description":{"text":"Original server description"} })";
    const auto payload = m1tmc::test::encode_minecraft_string(json);
    const auto response = framed({0, std::move(payload)});
    const auto pong = framed({1, vector<byte>(8, byte{42})});
    write(fixture.peer, buffer(response.data(), 3));
    fixture.context.restart();
    fixture.context.run_for(milliseconds(5));
    write(fixture.peer, buffer(joined(span<const byte>(response).subspan(3), pong)));
    const auto expected = joined(response, pong);

    require(fixture.receive(fixture.client, expected.size()) == expected, "Offline interception must preserve original Status JSON, whitespace and Pong bytes without a demo MOTD.");
}

void test_offline_encryption_request() {
    auto reason = SessionEnd::None;
    Fixture fixture(ProxyMode::OfflineIntercept);
    fixture.server.set_session_end_observer([&](uint64_t, SessionEnd end) { reason = end; });
    fixture.begin_login();

    const auto request = framed({1, {byte{0}, byte{1}, byte{42}, byte{1}, byte{43}, byte{1}}});
    write(fixture.peer, buffer(request));
    fixture.until([&] { return fixture.server.session_snapshots().empty(); });

    require(reason == SessionEnd::EncryptionRequired, "Offline mode must explain why the server's encryption request ended the session.");
    require(fixture.client.available() == 0, "Offline mode must stop before forwarding the encryption request.");
}

void test_duplicate_compression_closes_session() {
    Fixture fixture;
    fixture.begin_encryption();
    fixture.server_packet(joined(framed({3, {byte{COMPRESSION}}}), framed({3, {byte{COMPRESSION}}}, COMPRESSION)));
    fixture.until([&] { return fixture.server.session_snapshots().empty(); });
}

void test_encryption_response_before_request_closes_session() {
    Fixture fixture;
    fixture.begin_login();
    write(fixture.client, buffer(framed({1, {byte{1}, byte{44}, byte{1}, byte{45}}})));
    fixture.until([&] { return fixture.server.session_snapshots().empty(); });
}

void test_login_acknowledged_before_success_closes_session() {
    Fixture fixture;
    fixture.begin_encryption();
    fixture.client_packet(framed({3, {}}));
    fixture.until([&] { return fixture.server.session_snapshots().empty(); });
}

void test_malformed_login_acknowledged_closes_session() {
    Fixture fixture;
    fixture.begin_encryption();
    const auto success = framed({2, fixture.success_payload()});

    fixture.server_packet(success);

    fixture.expect_client(success);

    fixture.client_packet(framed({3, {byte{0}}}));
    fixture.until([&] { return fixture.server.session_snapshots().empty(); });
}

void test_finish_configuration_before_request_closes_session() {
    Fixture fixture;
    fixture.begin_encryption();
    const auto success = framed({2, fixture.success_payload()});

    fixture.server_packet(success);

    fixture.expect_client(success);

    const auto acknowledged = framed({3, {}});

    fixture.client_packet(acknowledged);

    fixture.expect_upstream(acknowledged);

    fixture.client_packet(framed({3, {}}));
    fixture.until([&] { return fixture.server.session_snapshots().empty(); });
}

void test_negative_compression_threshold_preserves_unwrapped_packets() {
    Fixture fixture;
    fixture.begin_encryption();
    const auto disabled = framed({3, encode_varint(-1)});
    const auto success = framed({2, fixture.success_payload()});

    fixture.server_packet(joined(disabled, success));

    fixture.expect_client(joined(disabled, success));

    const auto snapshot = fixture.server.session_snapshots().front();

    require(!snapshot.compression_threshold, "A negative threshold must leave subsequent packets unwrapped.");

    const auto acknowledged = framed({3, {}});

    fixture.client_packet(acknowledged);

    fixture.expect_upstream(acknowledged);

    const auto finished = framed({3, {}});

    fixture.server_packet(finished);

    fixture.expect_client(finished);

    fixture.client_packet(joined(finished, framed({0x34, {byte{0}, byte{5}}})));

    fixture.expect_upstream(joined(finished, framed({0x34, {byte{0}, byte{5}}})));

    require(fixture.server.session_snapshots().front().ready, "Uncompressed encrypted traffic must still reach an injectable Play session.");
}

void test_relay_inspection_failure_preserves_traffic() {
    Fixture fixture(ProxyMode::Relay);
    fixture.begin_login();
    const auto premature_acknowledgement = framed({3, {}});
    write(fixture.client, buffer(premature_acknowledgement));

    require(fixture.receive(fixture.peer, premature_acknowledgement.size()) == premature_acknowledgement, "Relay mode must preserve the packet that caused inspection to stop.");
    require(!fixture.server.session_snapshots().front().inspecting, "A relay validation failure must disable inspection.");

    const vector<byte> opaque_data(100, byte{0xff});

    write(fixture.peer, buffer(opaque_data));

    require(fixture.receive(fixture.client, opaque_data.size()) == opaque_data, "Traffic must continue in both directions after relay inspection stops.");
}

void test_oversized_lengths_follow_failure_policy() {
    for (const auto mode : {ProxyMode::Relay, ProxyMode::AgentIntercept}) {
        Fixture fixture(mode);

        if (mode == ProxyMode::Relay) {
            fixture.begin_login();
        } else {
            fixture.enter_play();
        }

        auto malformed = encode_varint(8 * 1024 * 1024 + 1);
        malformed.insert(malformed.end(), {byte{0xab}, byte{0}, byte{0xff}});

        if (mode == ProxyMode::Relay) {
            write(fixture.client, buffer(malformed));

            require(fixture.receive(fixture.peer, malformed.size()) == malformed, "Relay inspection must forward the oversized length prefix and every original trailing byte.");
            require(!fixture.server.session_snapshots().front().inspecting, "Oversized relay frames must stop inspection without retaining their frame buffer.");

            const vector<byte> following{byte{0}, byte{0xff}, byte{0x80}, byte{1}};

            write(fixture.client, buffer(following));

            require(fixture.receive(fixture.peer, following.size()) == following, "Relay traffic must continue unchanged after a resource-policy failure.");
        } else {
            fixture.client_packet(malformed);
            fixture.until([&] { return fixture.server.session_snapshots().empty(); });

            require(fixture.peer.available() == 0, "Encrypted interception must close before forwarding oversized or malformed packet bytes.");
        }
    }
}

void test_active_session_limit_and_recovery() {
    Fixture fixture(ProxyMode::Relay);
    vector<tcp::socket> clients;
    clients.reserve(64);

    for (size_t index = 0; index < 63; ++index) {
        clients.emplace_back(fixture.context);
        clients.back().connect(fixture.server.listen_endpoint());
        fixture.until([&] { return fixture.server.session_snapshots().size() == index + 2; });
    }

    tcp::socket rejected(fixture.context);
    rejected.connect(fixture.server.listen_endpoint());
    rejected.non_blocking(true);
    error_code error;
    std::array<byte, 1> bytes{};
    fixture.until([&] {
        rejected.read_some(buffer(bytes), error);

        return error == boost::asio::error::eof || error == boost::asio::error::connection_reset;
    });

    require(fixture.server.session_snapshots().size() == 64, "An extra connection must not create another session or evict existing ones.");

    clients.front().close(error);
    fixture.until([&] { return fixture.server.session_snapshots().size() == 63; });
    tcp::socket replacement(fixture.context);
    replacement.connect(fixture.server.listen_endpoint());
    fixture.until([&] { return fixture.server.session_snapshots().size() == 64; });

    require(fixture.server.session_snapshots().back().number == 65, "Closing a session must restore capacity without reusing session IDs.");
}

void test_shutdown_with_pending_writes() {
    vector<PlayPacketEvent> receipts;
    Fixture fixture;
    fixture.enter_play();

    fixture.server.set_packet_observer([&receipts](uint64_t number, const PlayPacketEvent& event) {
        require(number == 1, "Write receipts must retain their session number during shutdown.");

        if (event.delivery) {
            receipts.push_back(event);
        }
    });

    vector<uint64_t> sequences;

    for (int slot = 0; slot < 3; ++slot) {
        const auto queued = fixture.server.script_send(1, {0x34, {byte{0}, static_cast<byte>(slot)}}, C2S);

        require(queued.has_value(), "The fixture must queue each injection before shutdown.");

        sequences.push_back(*queued);
    }

    require(receipts.empty(), "Queueing writes must not report completed socket writes.");

    fixture.server.stop();

    require(fixture.server.session_snapshots().empty(), "Shutdown must remove the session before late I/O callbacks run.");
    require(receipts.size() == sequences.size(), "Shutdown must issue one cancellation receipt for each active or pending write.");

    for (size_t index = 0; index < receipts.size(); ++index) {
        const auto& delivery = *receipts[index].delivery;

        require(
            delivery.send_sequence == sequences[index] &&
            !delivery.written &&
            !delivery.error.empty(),
            "Cancelled writes must retain their sequence and must not claim a confirmed socket write."
        );
    }

    fixture.context.restart();
    fixture.context.run();

    require(receipts.size() == sequences.size() && fixture.server.session_snapshots().empty(), "Late write completions must not duplicate receipts or restore a closed session.");
}

}

int main() {
    using namespace m1tmc::test::stream;

    test_encrypted_test_run();
    test_raw_relay_bidirectional();
    test_status_passthrough();
    test_offline_encryption_request();
    test_encrypted_stream_and_interception();
    test_duplicate_compression_closes_session();
    test_encryption_response_before_request_closes_session();
    test_login_acknowledged_before_success_closes_session();
    test_malformed_login_acknowledged_closes_session();
    test_finish_configuration_before_request_closes_session();
    test_negative_compression_threshold_preserves_unwrapped_packets();
    test_relay_inspection_failure_preserves_traffic();
    test_oversized_lengths_follow_failure_policy();
    test_active_session_limit_and_recovery();
    test_shutdown_with_pending_writes();
    test_script_replacement_callback_binding();
    test_observer_stop_during_hold(false);
    test_observer_stop_during_hold(true);
    test_observer_stop_during_injection();
    test_observer_stop_during_release();
    test_nested_injection_order();
}
