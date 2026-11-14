// SPDX-License-Identifier: MPL-2.0

#include "TestSupport.hpp"
#include "codec/MinecraftCompression.hpp"
#include "codec/MinecraftFrameEncoder.hpp"
#include "control/ExperimentValue.hpp"
#include "events/PlayPacketEventDispatcher.hpp"
#include "events/PlayPacketEventSource.hpp"
#include "protocol/HandshakePacketEncoder.hpp"
#include "protocol/MinecraftPacketEncoder.hpp"
#include "protocol/ProtocolVersion.hpp"
#include "transport/PacketWriteQueue.hpp"
#include "transport/ProxySession.hpp"

#include <boost/asio/error.hpp>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <future>
#include <limits>
#include <map>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using m1tmc::MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8;
using m1tmc::test::require;

namespace m1tmc {

struct ProxySessionTestAccess {
    static void configuration(ProxySession& session, bool compressed) {
        session.client_protocol_version = 772;
        session.protocol_state = ProtocolState::Configuration;
        session.protocol_generation = 3;
        if (compressed) {
            session.compression_threshold = 8;
        }
    }
    static void inspect(ProxySession& session, std::span<const std::byte> bytes, PacketDirection direction) { session.inspect_received_data(bytes, direction); }
    static void ready_for_replacement(ProxySession& session) {
        configuration(session, false);
        session.protocol_state = ProtocolState::Play;
        session.agent_encryption_enabled = true;
    }
    static void advance_generation(ProxySession& session) { ++session.protocol_generation; }
    static void expire_replacement(ProxySession& session, PacketReplacement::Clock::time_point now) { session.expire_script_replacement(now); }
    static std::optional<std::vector<std::byte>> boundary(ProxySession& session, std::span<const std::byte> bytes) {
        return session.process_client_encryption_boundary(bytes);
    }
    static std::optional<std::vector<std::byte>> encrypted(ProxySession& session, std::span<const std::byte> bytes, PacketDirection direction) {
        return session.process_agent_encrypted_data(bytes, direction);
    }
    static std::optional<std::vector<std::byte>> receive(ProxySession& session, std::span<const std::byte> bytes, PacketDirection direction) {
        return session.process_intercepted_data(bytes, direction);
    }
};

}

namespace {

using m1tmc::MinecraftPacket;
using m1tmc::PacketContext;
using m1tmc::PacketDirection;
using m1tmc::PlayPacketEvent;
using m1tmc::PlayPacketEventDispatcher;
using m1tmc::PlayPacketEventSource;
using m1tmc::ProtocolState;
using std::atomic;
using std::byte;
using std::future_status;
using std::map;
using std::promise;
using std::runtime_error;
using std::string;
using std::thread;
using std::vector;
using std::chrono::seconds;

constexpr PacketContext CLIENTBOUND{MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ServerToClient};
constexpr PacketContext SERVERBOUND{MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ClientToServer};

void test_login_transport_observation() {
    for (const bool registered : {false, true}) {
        boost::asio::io_context context;
        auto keys = std::make_shared<m1tmc::AgentKeyStore>();
        const auto session = std::make_shared<m1tmc::ProxySession>(
            boost::asio::ip::tcp::socket(context), context, m1tmc::UpstreamTarget{"unused", 25565, {}}, m1tmc::ProxyMode::AgentIntercept, nullptr, keys);
        vector<PlayPacketEvent> events;
        session->set_packet_observer([&](const auto& event) { events.push_back(event); });
        const auto frame = [](const MinecraftPacket& packet, bool compressed = false) {
            const auto data = *m1tmc::encode_minecraft_packet(packet);
            return *m1tmc::encode_minecraft_frame(compressed ? *m1tmc::encode_compressed_packet(data, 8) : data);
        };
        const auto handshake = *m1tmc::encode_minecraft_frame(*m1tmc::encode_handshake_packet({772, "fixture", 25565, m1tmc::HandshakeIntent::Login}));
        require(m1tmc::ProxySessionTestAccess::receive(*session, handshake, PacketDirection::ClientToServer) == handshake,
            "Login setup must preserve the framed Handshake.");
        auto start = m1tmc::test::encode_minecraft_string("Fixture");
        start.resize(start.size() + 16);
        const auto login = frame({0, start});
        require(
            m1tmc::ProxySessionTestAccess::receive(*session, login, PacketDirection::ClientToServer) == login && events.back().original.name == "login_start",
            "Login Start must be observed and forwarded unchanged.");
        const auto request = frame({1, {byte{0}, byte{1}, byte{42}, byte{1}, byte{43}, byte{1}}});
        require(m1tmc::ProxySessionTestAccess::receive(*session, request, PacketDirection::ServerToClient) == request &&
                events.back().original.name == "encryption_request",
            "The real server Encryption Request must remain inspectable without exposing secrets to stdout.");
        m1tmc::MinecraftSharedSecret secret{};
        secret.fill(byte{0x3a});
        const vector<byte> encrypted_secret{byte{44}};
        if (registered) {
            require(
                keys->store({1, *m1tmc::fingerprint_agent_secret(encrypted_secret), secret}), "The fixture must register one legitimate matching agent key.");
        }
        auto client = *m1tmc::AesCfb8Cipher::create_encryptor(secret);
        auto upstream = *m1tmc::AesCfb8Cipher::create_decryptor(secret);
        auto server = *m1tmc::AesCfb8Cipher::create_encryptor(secret);
        auto downstream = *m1tmc::AesCfb8Cipher::create_decryptor(secret);
        const auto response = frame({1, {byte{1}, byte{44}, byte{1}, byte{45}}});
        const auto tail = frame({127, {byte{71}}});
        auto combined = response;
        const auto encrypted_tail = *client.process(tail);
        combined.insert(combined.end(), encrypted_tail.begin(), encrypted_tail.end());
        const auto before = events.size();
        m1tmc::ProxySessionTestAccess::inspect(*session, combined, PacketDirection::ClientToServer);
        require(events.size() == before + 1 && events.back().original.name == "encryption_response",
            "The plaintext Encryption Response must be observed once, and encrypted trailing bytes must not be parsed as plaintext.");
        if (!registered) {
            require(
                session->is_closed() && !session->snapshot(7).encrypted, "Without a legitimate agent key no encrypted Login observations may be fabricated.");
            continue;
        }
        const auto forwarded = m1tmc::ProxySessionTestAccess::boundary(*session, combined);
        require(forwarded && std::equal(response.begin(), response.end(), forwarded->begin()) &&
                upstream.process(std::span(*forwarded).subspan(response.size())) == tail && events.size() == before + 2 &&
                events.back().original.payload == vector<byte>{byte{71}} && !events.back().original.name,
            "The real encryption boundary must preserve the plaintext prefix and decrypt, observe and re-encrypt the tail exactly once.");
        vector<byte> success(16);
        const auto username = m1tmc::test::encode_minecraft_string("Fixture");
        success.insert(success.end(), username.begin(), username.end());
        success.push_back(byte{0});
        if (m1tmc::get_protocol_definition(772)->login_layout.strict_error_handling) {
            success.push_back(byte{0});
        }
        auto server_data = frame({3, {byte{8}}});
        const auto success_frame = frame({2, success}, true);
        server_data.insert(server_data.end(), success_frame.begin(), success_frame.end());
        const auto ciphertext = *server.process(server_data);
        const auto first = m1tmc::ProxySessionTestAccess::encrypted(*session, std::span(ciphertext).first(2), PacketDirection::ServerToClient);
        const auto rest = m1tmc::ProxySessionTestAccess::encrypted(*session, std::span(ciphertext).subspan(2), PacketDirection::ServerToClient);
        require(first && first->empty() && rest && downstream.process(*rest) == server_data && events.back().original.name == "login_success" &&
                events.back().original.payload == success && session->snapshot(7).compression_threshold == 8,
            "Set Compression and a coalesced compressed Login Success must be observed in plaintext while preserving encrypted forwarding.");
        auto client_data = frame({3, {}}, true);
        const auto configuration = frame({127, {byte{72}}}, true);
        client_data.insert(client_data.end(), configuration.begin(), configuration.end());
        const auto output = m1tmc::ProxySessionTestAccess::encrypted(*session, *client.process(client_data), PacketDirection::ClientToServer);
        require(output && upstream.process(*output) == client_data && events[events.size() - 2].original.name == "login_acknowledged" &&
                events[events.size() - 2].original.context.state == ProtocolState::Login && events[events.size() - 2].protocol_generation == 1 &&
                events.back().original.context.state == ProtocolState::Configuration && events.back().protocol_generation == 2,
            "A compressed encrypted Login acknowledgement must retain its original state before subsequent Configuration frames.");
        for (const auto& event : events) {
            if (event.original.context.state == ProtocolState::Login) {
                const auto value = m1tmc::experiment_packet_value(event);
                const bool compression = event.original.name == "set_compression";
                require(value && value->at("state") == "login" && value->at("decodeStatus") == (compression ? "complete" : "unknown") &&
                        value->at("payload").size() == event.original.payload.size() &&
                        (compression ? value->at("fields").at("threshold") == 8 : value->at("fields").empty()),
                    "Login inputs must expose validated compression fields while keeping unsupported layouts raw and unchanged.");
            }
        }
        require(!session->can_inject(), "Login observation must not grant injection readiness after a Configuration transition.");
        session->stop();
        context.poll();
    }
    for (const auto& packet : {MinecraftPacket{3, {}}, MinecraftPacket{0, {byte{0}}}}) {
        boost::asio::io_context context;
        const auto session = std::make_shared<m1tmc::ProxySession>(
            boost::asio::ip::tcp::socket(context), context, m1tmc::UpstreamTarget{"unused", 25565, {}}, m1tmc::ProxyMode::AgentIntercept, nullptr, nullptr);
        vector<PlayPacketEvent> events;
        session->set_packet_observer([&](const auto& event) { events.push_back(event); });
        const auto handshake = *m1tmc::encode_minecraft_frame(*m1tmc::encode_handshake_packet({772, "fixture", 25565, m1tmc::HandshakeIntent::Login}));
        m1tmc::ProxySessionTestAccess::receive(*session, handshake, PacketDirection::ClientToServer);
        const auto frame = *m1tmc::encode_minecraft_frame(*m1tmc::encode_minecraft_packet(packet));
        require(!m1tmc::ProxySessionTestAccess::receive(*session, frame, PacketDirection::ClientToServer) && session->is_closed() &&
                events.back().decode_error && events.back().original.context.state == ProtocolState::Login,
            "Malformed Login Start and out-of-order Login Acknowledged must remain fatal and carry ineligible observation provenance.");
    }
}

void test_early_transport_observation() {
    boost::asio::io_context context;
    vector<PlayPacketEvent> direct;
    vector<PlayPacketEvent> dispatched;
    auto dispatcher = std::make_shared<PlayPacketEventDispatcher>([&](const auto& event) { dispatched.push_back(event); });
    const auto session = std::make_shared<m1tmc::ProxySession>(
        boost::asio::ip::tcp::socket(context), context, m1tmc::UpstreamTarget{"unused", 25565, {}}, m1tmc::ProxyMode::AgentIntercept, dispatcher, nullptr);
    session->set_packet_observer([&](const auto& event) { direct.push_back(event); });
    const auto frame = [](const MinecraftPacket& packet) {
        return *m1tmc::encode_minecraft_frame(*m1tmc::encode_minecraft_packet(packet));
    };
    const auto unexpected = frame({31, {byte{9}}});
    require(m1tmc::ProxySessionTestAccess::receive(*session, unexpected, PacketDirection::ServerToClient) == unexpected && direct.size() == 1 &&
            direct.back().original.context.state == ProtocolState::Handshake && !direct.back().original.name,
        "Unexpected clientbound Handshake frames must retain raw observation without inventing a server Handshake layout.");
    auto wire = *m1tmc::encode_minecraft_frame(*m1tmc::encode_handshake_packet({772, "original.example", 25565, m1tmc::HandshakeIntent::Status}));
    const auto request = frame({0, {}});
    wire.insert(wire.end(), request.begin(), request.end());
    const auto first = m1tmc::ProxySessionTestAccess::receive(*session, std::span(wire).first(2), PacketDirection::ClientToServer);
    require(first && first->empty() && direct.size() == 1, "An incomplete early frame must not fabricate an observation.");
    const auto rest = m1tmc::ProxySessionTestAccess::receive(*session, std::span(wire).subspan(2), PacketDirection::ClientToServer);
    require(rest && *rest == wire && direct.size() == 3 && direct[1].original.name == "handshake" && direct[1].original.context.protocol_version == 772 &&
            direct[1].original.context.state == ProtocolState::Handshake && direct[1].protocol_generation == 0 && direct[2].original.name == "status_request" &&
            direct[2].original.context.state == ProtocolState::Status && direct[2].protocol_generation == 1,
        "Coalesced Handshake and Status frames must forward unchanged and retain their original states and generations.");
    const auto response = frame({0, {byte{2}, byte{'{'}, byte{'}'}}});
    require(m1tmc::ProxySessionTestAccess::receive(*session, response, PacketDirection::ServerToClient) == response &&
            direct.back().original.name == "status_response",
        "Status responses must reuse the existing string decoder and forward unchanged.");
    for (const auto direction : {PacketDirection::ClientToServer, PacketDirection::ServerToClient}) {
        const auto ping = frame({1, vector<byte>(8, byte{0})});
        require(m1tmc::ProxySessionTestAccess::receive(*session, ping, direction) == ping &&
                direct.back().original.name == (direction == PacketDirection::ClientToServer ? "ping" : "pong"),
            "Both Status directions must publish validated ping/pong observations without changing bytes.");
        const auto value = m1tmc::experiment_packet_value(direct.back());
        require(value && value->at("payload").size() == 8 && value->at("state") == "status" && value->at("decodeStatus") == "complete" &&
                value->at("fields").at("payload") == 0,
            "Real framed ping/pong observations must expose validated fields alongside unchanged raw bytes.");
    }
    require(!session->can_inject() && !session->queue_injected_packet({1, vector<byte>(8, byte{0})}, PacketDirection::ClientToServer) &&
            !session->arm_script_replacement({1, vector<byte>(8, byte{0})}, PacketDirection::ClientToServer, 1000, {}),
        "Early packet visibility must not enable injection or interception replacements.");
    const auto malformed = frame({1, {byte{0}}});
    require(!m1tmc::ProxySessionTestAccess::receive(*session, malformed, PacketDirection::ServerToClient) && session->is_closed() &&
            direct.back().decode_error && m1tmc::experiment_packet_value(direct.back())->at("decodeStatus") == "malformed",
        "Malformed known Status packets must be observed as invalid and retain the existing fatal inspection policy.");
    dispatcher->close();
    require(dispatched.size() == direct.size() && dispatched[1].original.payload == direct[1].original.payload,
        "The existing dispatcher must receive each early observation once with owned bytes.");
    context.poll();
}

void test_configuration_transport_observation() {
    for (const bool compressed : {false, true}) {
        boost::asio::io_context context;
        vector<PlayPacketEvent> direct;
        vector<PlayPacketEvent> dispatched;
        auto dispatcher = std::make_shared<PlayPacketEventDispatcher>([&](const auto& event) { dispatched.push_back(event); });
        const auto session = std::make_shared<m1tmc::ProxySession>(
            boost::asio::ip::tcp::socket(context), context, m1tmc::UpstreamTarget{"unused", 25565, {}}, m1tmc::ProxyMode::AgentIntercept, dispatcher, nullptr);
        m1tmc::ProxySessionTestAccess::configuration(*session, compressed);
        session->set_packet_observer([&](const auto& event) { direct.push_back(event); });
        const auto frame = [&](const MinecraftPacket& packet) {
            const auto body = *m1tmc::encode_minecraft_packet(packet);
            return *m1tmc::encode_minecraft_frame(compressed ? *m1tmc::encode_compressed_packet(body, 8) : body);
        };
        const vector<byte> payload{byte{0x42}, byte{0x19}, byte{0xff}, byte{0}, byte{5}, byte{8}, byte{2}, byte{1}, byte{3}};
        const auto wire = frame({32767, payload});
        const auto first = m1tmc::ProxySessionTestAccess::receive(*session, std::span(wire).first(2), PacketDirection::ClientToServer);
        require(first && first->empty() && direct.empty(), "Partial Configuration frames must not fabricate packet observations.");
        const auto rest = m1tmc::ProxySessionTestAccess::receive(*session, std::span(wire).subspan(2), PacketDirection::ClientToServer);
        require(rest && *rest == wire && direct.size() == 1, "The real frame/decompression path must publish exactly once and forward unchanged bytes.");
        const auto reverse = m1tmc::ProxySessionTestAccess::receive(*session, wire, PacketDirection::ServerToClient);
        require(reverse && *reverse == wire && direct.size() == 2, "Both Configuration directions must use the same original observation boundary.");
        const auto snapshot = session->snapshot(7);
        require(!snapshot.ready && !snapshot.encrypted && snapshot.can_run_packet_handler() && !session->can_inject(),
            "Observation eligibility must not grant Play injection readiness.");
        require(!session->queue_injected_packet({52, {byte{0}, byte{0}}}, PacketDirection::ClientToServer) &&
                !session->arm_script_replacement({52, {byte{0}, byte{0}}}, PacketDirection::ClientToServer, 1000, {}),
            "The actual injection and replacement APIs must reject Configuration independently of observation eligibility.");
        for (const auto& event : direct) {
            const auto value = m1tmc::experiment_packet_value(event);
            require(event.origin == m1tmc::PlayPacketOrigin::Received && event.protocol_generation == 3 && event.session_id == snapshot.identity &&
                    event.original.context.state == ProtocolState::Configuration && event.original.context.protocol_version == 772 &&
                    event.original.payload == payload && !event.original.name && !event.decode_error,
                "Transport observations must retain the original unframed payload, state, version, provenance and session generation.");
            require(value && value->at("state") == "configuration" && value->at("id") == 32767 && value->at("payload")[0] == 0x42 &&
                    value->at("decodeStatus") == "unknown" && value->at("fields").empty(),
                "Unknown Configuration packets must remain useful as native metadata and raw values without invented fields.");
        }
        require(direct[0].original.context.direction != direct[1].original.context.direction && direct[1].sequence == direct[0].sequence + 1,
            "Packet identities must remain ordered across both directions.");
        const PacketContext clientbound{772, ProtocolState::Configuration, PacketDirection::ServerToClient};
        auto custom_payload = m1tmc::test::encode_minecraft_string("example:opaque");
        custom_payload.insert(custom_payload.end(), payload.begin(), payload.end());
        const auto custom = frame({*m1tmc::get_configuration_custom_payload_identifier(clientbound), custom_payload});
        const auto custom_output = m1tmc::ProxySessionTestAccess::receive(*session, custom, PacketDirection::ServerToClient);
        const auto custom_value = m1tmc::experiment_packet_value(direct.back());
        require(custom_output && *custom_output == custom && direct.back().original.name == "custom_payload" && custom_value &&
                custom_value->at("decodeStatus") == "complete" && custom_value->at("fields").at("channel") == "example:opaque" &&
                custom_value->at("fields").at("data") == nlohmann::json::array({66, 25, 255, 0, 5, 8, 2, 1, 3}) &&
                custom_value->at("payload").size() == custom_payload.size(),
            "Plain and compressed Configuration frames must expose the exact channel and opaque data while forwarding unchanged.");
        for (const auto direction : {PacketDirection::ServerToClient, PacketDirection::ClientToServer}) {
            const PacketContext packet_context{772, ProtocolState::Configuration, direction};
            const auto finish = frame({*m1tmc::get_finish_configuration_identifier(packet_context), {}});
            const auto output = m1tmc::ProxySessionTestAccess::receive(*session, finish, direction);
            require(output && *output == finish && direct.back().original.name == "finish_configuration" &&
                    direct.back().original.context.state == ProtocolState::Configuration && direct.back().protocol_generation == 3,
                "State-transition packets must be attributed to their original Configuration state and generation.");
        }
        require(session->snapshot(7).state == ProtocolState::Play && session->snapshot(7).protocol_generation == 4 && !session->can_inject(),
            "The existing Configuration transition must advance generation without enabling unencrypted injection.");
        dispatcher->close();
        require(dispatched.size() == direct.size() && dispatched[0].original.payload == payload,
            "The actual dispatcher must retain owned Configuration events after frame buffers expire.");
        session->stop();
        context.poll();
    }
    for (const bool out_of_order : {false, true}) {
        boost::asio::io_context context;
        const auto session = std::make_shared<m1tmc::ProxySession>(
            boost::asio::ip::tcp::socket(context), context, m1tmc::UpstreamTarget{"unused", 25565, {}}, m1tmc::ProxyMode::AgentIntercept, nullptr, nullptr);
        m1tmc::ProxySessionTestAccess::configuration(*session, false);
        vector<PlayPacketEvent> events;
        session->set_packet_observer([&](const auto& event) { events.push_back(event); });
        const auto direction = out_of_order ? PacketDirection::ClientToServer : PacketDirection::ServerToClient;
        const PacketContext packet_context{772, ProtocolState::Configuration, direction};
        const MinecraftPacket packet{*m1tmc::get_finish_configuration_identifier(packet_context), out_of_order ? vector<byte>{} : vector<byte>{byte{1}}};
        const auto wire = *m1tmc::encode_minecraft_frame(*m1tmc::encode_minecraft_packet(packet));
        const auto result = m1tmc::ProxySessionTestAccess::receive(*session, wire, direction);
        require(!result && session->is_closed() && events.size() == 1 && events[0].decode_error &&
                m1tmc::experiment_packet_value(events[0])->at("decodeStatus") == "malformed",
            "Malformed and out-of-order Configuration completion must remain ineligible and retain the existing fatal inspection policy.");
    }
}

void test_replacement_completion_reasons() {
    enum class End { Timeout, Cancelled, Invalidated };
    for (const auto end : {End::Timeout, End::Cancelled, End::Invalidated}) {
        boost::asio::io_context context;
        const auto session = std::make_shared<m1tmc::ProxySession>(
            boost::asio::ip::tcp::socket(context), context, m1tmc::UpstreamTarget{"unused", 25565, {}}, m1tmc::ProxyMode::AgentIntercept, nullptr, nullptr);
        m1tmc::ProxySessionTestAccess::ready_for_replacement(*session);
        auto permission = std::make_shared<atomic<bool>>(true);
        vector<string> errors;
        require(session->arm_script_replacement({52, {byte{0}, byte{5}}}, PacketDirection::ClientToServer, 1000,
                    [&](std::expected<std::uint64_t, string> result) {
                        require(!result, "Ending an unmatched replacement must report a failure, not a send.");
                        errors.push_back(result.error());
                    },
                    permission).has_value(),
            "The socket-free lifecycle fixture must arm a valid replacement.");
        const auto now = m1tmc::PacketReplacement::Clock::now();
        const auto expired = now + seconds(2);
        string reason;
        if (end == End::Timeout) {
            reason = "timed out";
        } else if (end == End::Cancelled) {
            permission->store(false);
            reason = "cancelled";
        } else {
            m1tmc::ProxySessionTestAccess::advance_generation(*session);
            reason = "protocol generation changed";
        }
        m1tmc::ProxySessionTestAccess::expire_replacement(*session, end == End::Timeout ? expired : now);
        require(errors.size() == 1 && errors.front().contains(reason),
            "Timeout, permission cancellation and protocol invalidation must retain their distinct completion reasons.");
        require(permission->load() == (end != End::Cancelled),
            "Unmanaged replacement completion must leave execution permission with the owning script.");
        m1tmc::ProxySessionTestAccess::expire_replacement(*session, expired);
        session->stop();
        context.run();
        require(errors.size() == 1, "Repeated expiry, shutdown and cancelled timer handlers must not complete a replacement twice.");
    }
}

void test_interception_write_receipts() {
    PlayPacketEventSource source;
    m1tmc::PacketWriteQueue queue;
    vector<PlayPacketEvent> receipts;
    const auto enqueue = [&](std::uint64_t held_sequence) {
        const auto release = source.make_interception_event(SERVERBOUND, 52, held_sequence, "forward", 1, 2);
        auto pending = std::make_shared<m1tmc::PendingPacketWrite>();
        pending->data = {byte{0}, byte{1}};
        pending->completion = [&, sequence = release.sequence, held_sequence](const boost::system::error_code& error, std::size_t) {
            receipts.push_back(source.make_delivery_event(sequence, SERVERBOUND, 52, !error, error ? error.message() : "", held_sequence));
        };

        require(queue.push(pending), "Release must fit the write queue.");

        return release;
    };
    const auto first = enqueue(42);

    require(receipts.empty(), "Queueing a release must not claim that it was written.");

    const auto active = queue.begin_write();
    queue.complete_write();
    active->completion({}, active->data.size());

    require(receipts.size() == 1 && receipts[0].delivery->written && receipts[0].delivery->held_sequence == 42,
        "Successful completion must identify the held packet.");
    require(receipts[0].delivery->send_sequence == first.sequence && receipts[0].sequence > first.sequence && receipts[0].session_id == first.session_id,
        "Receipt must correlate with its release event using a distinct event sequence.");

    const auto second = enqueue(100);
    const auto third = enqueue(200);
    const auto cancelled_active = queue.begin_write();
    queue.cancel(boost::asio::error::operation_aborted);
    queue.cancel(boost::asio::error::operation_aborted);

    require(receipts.size() == 3, "Disconnect must fail active and pending releases once each.");
    require(!receipts[1].delivery->written && !receipts[2].delivery->written && !receipts[1].delivery->error.empty(),
        "Cancelled releases must report failure rather than delivery.");
    require(receipts[1].delivery->send_sequence == second.sequence && receipts[2].delivery->send_sequence == third.sequence,
        "Cancellation receipts must retain their own release identities.");
    require(cancelled_active->data.size() == 2 && !queue.begin_write(), "Cancellation must preserve the active buffer lifetime and empty the queue.");
}

void test_write_queue_resource_limits() {
    m1tmc::PacketWriteQueue queue;
    for (std::size_t index = 0; index < 128; ++index) {
        auto write = std::make_shared<m1tmc::PendingPacketWrite>();
        write->data = {static_cast<byte>(index)};

        require(queue.push(write), "Writes up to the count budget must be accepted.");
    }
    auto extra = std::make_shared<m1tmc::PendingPacketWrite>();
    extra->data = {byte{0xff}};

    require(!queue.push(extra) && !queue.can_push(0), "A full queue must reject new entries even when they have no payload bytes.");

    const auto first = queue.begin_write();

    require(first && first->data == vector<byte>{byte{0}}, "Rejection must preserve the oldest queued write.");

    queue.complete_write();

    require(queue.push(extra), "Completing a write must restore one queue slot.");

    queue.clear();
    auto large = std::make_shared<m1tmc::PendingPacketWrite>();
    large->data.resize(64 * 1024 * 1024);

    require(queue.push(large) && !queue.can_push(1) && !queue.push(extra), "The exact byte budget must be accepted and prevent further payload growth.");
    require(!queue.can_push(std::numeric_limits<std::size_t>::max()), "Byte-limit checks must not overflow for an oversized request.");

    queue.cancel(boost::asio::error::operation_aborted);

    require(queue.push(extra), "Cancellation must reset both byte and count accounting.");
}

void test_source_identity_order_and_outcomes() {
    PlayPacketEventSource source;
    PlayPacketEventSource other;
    auto first = source.make_event(MinecraftPacket{0x0A, {byte{1}, byte{1}}}, CLIENTBOUND);
    const auto second = source.make_event(MinecraftPacket{0x34, {byte{0}, byte{0}}}, SERVERBOUND);
    const auto third = other.make_event(MinecraftPacket{0x7FFF, {byte{0xFF}}}, CLIENTBOUND);

    require(first.session_id == second.session_id && first.session_id != third.session_id, "Sessions must have separate identities.");
    require(first.sequence == 1 && second.sequence == 2 && third.sequence == 1, "Sequence must increase across both directions within each session.");
    require(first.timestamp_unix_us > 0 && second.elapsed_us >= first.elapsed_us && first.elapsed_us >= 0, "Events must have wall-clock and monotonic timing.");
    require(
        first.original.payload == vector<byte>{byte{1}, byte{1}} && !first.decode_error, "Known packets must retain their original bytes after validation.");
    require(!third.original.name && third.original.payload == vector<byte>{byte{0xFF}}, "Unknown packets must retain opaque bytes.");

    const auto malformed = source.make_event(MinecraftPacket{0x0A, {byte{4}}}, CLIENTBOUND);

    require(malformed.decode_error && malformed.original.payload == vector<byte>{byte{4}},
        "Validation failures must remain inspectable with their original bytes.");
}

void test_explicit_packet_provenance() {
    PlayPacketEventSource source;
    const MinecraftPacket packet{52, {byte{0}, byte{1}}};
    const auto received = source.make_received_event(packet, SERVERBOUND);
    const auto injected = source.make_injected_event(packet, SERVERBOUND);
    const auto synthetic = source.make_event(packet, SERVERBOUND);
    const auto delivery = source.make_delivery_event(injected.sequence, SERVERBOUND, 52, true, {});
    const auto interception = source.make_interception_event(SERVERBOUND, 52, received.sequence, "held", 1, 2);
    const auto malformed = source.make_received_event({52, {}}, SERVERBOUND);
    require(received.origin == m1tmc::PlayPacketOrigin::Received && !received.injected && !received.decode_error,
        "Received provenance must be explicitly assigned at the live packet boundary after validation.");
    require(received.session_id == source.identity() && received.original.payload == packet.payload,
        "Session snapshots and observations must share the same immutable event identity and original bytes.");
    require(injected.origin == m1tmc::PlayPacketOrigin::Injected && injected.injected,
        "The injection factory must assign both origin and the existing injection flag.");
    for (const auto* event : {&synthetic, &delivery, &interception}) {
        require(event->origin == m1tmc::PlayPacketOrigin::Synthetic, "Secondary and synthetic events must never inherit received provenance.");
    }
    require(malformed.origin == m1tmc::PlayPacketOrigin::Received && malformed.decode_error,
        "Received origin must preserve validation failures so automation can reject them.");
}

void test_dispatcher_order_ownership_and_drain() {
    vector<PlayPacketEvent> received;
    PlayPacketEventSource source;
    PlayPacketEventDispatcher dispatcher([&received](const PlayPacketEvent& event) { received.push_back(event); });
    auto event = source.make_event(MinecraftPacket{0x7FFF, {byte{0x42}}}, CLIENTBOUND);

    require(dispatcher.publish(event), "Event should be accepted.");

    event.original.payload[0] = byte{0};
    for (int index = 0; index < 20; ++index) {
        require(dispatcher.publish(source.make_event(MinecraftPacket{0x7FFF, {}}, SERVERBOUND)), "Queue should accept small events.");
    }
    dispatcher.close();
    dispatcher.close();

    require(received.size() == 21 && received.front().original.payload == vector<byte>{byte{0x42}}, "Close must drain accepted events with owned payloads.");

    for (unsigned int index = 0; index < received.size(); ++index) {
        require(received[index].sequence == index + 1, "Dispatcher must preserve submission order.");
    }

    require(!dispatcher.publish(event), "Closed dispatcher must reject new events.");
}

void test_slow_sink_does_not_block_publication_and_reports_loss() {
    vector<PlayPacketEvent> received;
    promise<void> entered;
    promise<void> release;
    promise<void> second_processed;
    auto entered_future = entered.get_future();
    auto release_future = release.get_future();
    auto second_future = second_processed.get_future();
    PlayPacketEventSource source;
    PlayPacketEventDispatcher dispatcher(
        [&](const PlayPacketEvent& event) {
            if (event.sequence == 1) {
                entered.set_value();
                release_future.wait();
            }
            received.push_back(event);
            if (event.sequence == 2) {
                second_processed.set_value();
            }
        },
        1);
    const bool first = dispatcher.publish(source.make_event(MinecraftPacket{0x7FFF, {}}, CLIENTBOUND));
    const bool started = entered_future.wait_for(seconds(3)) == future_status::ready;
    if (!first || !started) {
        release.set_value();

        require(false, "Worker must start processing the first event.");
    }
    const bool second = dispatcher.publish(source.make_event(MinecraftPacket{0x7FFF, {}}, CLIENTBOUND));
    const bool third = dispatcher.publish(source.make_event(MinecraftPacket{0x7FFF, {}}, CLIENTBOUND));
    release.set_value();
    const bool progressed = second_future.wait_for(seconds(3)) == future_status::ready;
    const bool fourth = dispatcher.publish(source.make_event(MinecraftPacket{0x7FFF, {}}, CLIENTBOUND));
    dispatcher.close();

    require(second && !third && progressed && fourth, "Bounded queue must accept or reject immediately while the sink is blocked.");
    require(dispatcher.dropped_events() == 1 && received.size() == 3, "Overflow must be counted without stopping the worker.");
    require(
        received.back().sequence == 4 && received.back().dropped_events_before == 1, "Next accepted event must report the loss and preserve its sequence gap.");
}

void test_chunk_backlog_and_polling() {
    promise<void> entered;
    promise<void> release;
    auto ready = entered.get_future();
    auto resume = release.get_future();
    std::size_t received = 0;
    PlayPacketEventDispatcher dispatcher(
        [&](const PlayPacketEvent& event) {
            if (event.sequence == 1) {
                entered.set_value();
                resume.wait();
            }
            ++received;
        },
        1);
    PlayPacketEvent chunk;
    chunk.sequence = 1;
    chunk.original.context = CLIENTBOUND;
    chunk.original.name = "map_chunk";
    const bool first = dispatcher.publish(chunk);
    const bool started = ready.wait_for(seconds(3)) == future_status::ready;
    if (!first || !started) {
        release.set_value();
        require(false, "Chunk observation must enter its background decoder.");
    }
    chunk.sequence = 2;
    const bool second = dispatcher.publish(chunk);
    chunk.sequence = 3;
    const bool overflow = dispatcher.publish(chunk);
    const auto pending = dispatcher.pending_chunks();
    release.set_value();
    dispatcher.close();
    require(second && !overflow && pending == 2 && dispatcher.pending_chunks() == 0 && received == 2,
        "Decode diagnostics must count in-flight and queued chunks, exclude rejected input, and drain to zero.");
    promise<void> polled;
    auto completed = polled.get_future();
    atomic<bool> reported{false};
    PlayPacketEventDispatcher polling([](const PlayPacketEvent&) {},
        [&](std::size_t pending) {
            require(pending == 0, "Idle polling must report its actual decode backlog.");
            if (!reported.exchange(true)) {
                polled.set_value();
            }
        },
        {}, {}, std::chrono::milliseconds{16});
    require(completed.wait_for(seconds(3)) == future_status::ready, "Configured background polling must progress without packet traffic.");
    polling.close();
}

void test_byte_limit_and_sink_failure_isolation() {
    PlayPacketEventSource source;
    PlayPacketEventDispatcher small([](const PlayPacketEvent&) {}, 10, 1);

    require(
        !small.publish(source.make_event(MinecraftPacket{0x7FFF, {}}, CLIENTBOUND)), "Byte limit must reject oversized events independently of event count.");

    small.close();

    require(small.dropped_events() == 1, "Oversized event must be counted as lost.");

    int received = 0;
    int losses = 0;
    PlayPacketEventDispatcher failing([&received](const PlayPacketEvent&) {
        if (++received == 1) {
            throw runtime_error("Sink failure fixture");
        }
    }, PlayPacketEventDispatcher::OutputPoll{}, {}, [&](bool) { ++losses; });

    require(failing.publish(source.make_event(MinecraftPacket{0x7FFF, {}}, CLIENTBOUND)), "First event should enqueue.");
    require(failing.publish(source.make_event(MinecraftPacket{0x7FFF, {}}, CLIENTBOUND)), "Later event should enqueue.");

    failing.close();

    const auto progress = failing.progress();
    require(progress.accepted == 2 && progress.completed == 2 && progress.queued_events == 0 && progress.queued_bytes == 0,
        "Progress must account for failed work and subsequent successful work without retaining queued data.");
    require(losses == 1, "Failed observations must invalidate potentially incomplete evidence without terminating later work.");
    require(received == 2 && failing.sink_failures() == 1, "Sink exceptions must not terminate the worker or affect packet processing.");
}

void test_concurrent_publishers_and_close() {
    constexpr unsigned PRODUCER_COUNT = 4;
    constexpr unsigned EVENTS_PER_PRODUCER = 50;
    vector<PlayPacketEvent> received;
    atomic<bool> accepted{true};
    PlayPacketEventDispatcher dispatcher([&](const PlayPacketEvent& event) { received.push_back(event); });
    vector<thread> producers;
    for (unsigned producer = 0; producer < PRODUCER_COUNT; ++producer) {
        producers.emplace_back([&, producer] {
            PlayPacketEventSource source;
            for (unsigned sequence = 0; sequence < EVENTS_PER_PRODUCER; ++sequence) {
                if (!dispatcher.publish(source.make_event({0x7fff, {static_cast<byte>(producer)}}, CLIENTBOUND))) {
                    accepted.store(false);
                }
            }
        });
    }
    for (auto& producer : producers) {
        producer.join();
    }
    thread first_close([&] { dispatcher.close(); });
    thread second_close([&] { dispatcher.close(); });
    first_close.join();
    second_close.join();

    require(accepted.load() && received.size() == PRODUCER_COUNT * EVENTS_PER_PRODUCER && dispatcher.dropped_events() == 0,
        "Concurrent publication and repeated close must drain every accepted event exactly once.");

    map<string, std::uint64_t> sequences;
    map<string, byte> markers;
    for (const auto& event : received) {
        require(event.sequence == sequences[event.session_id] + 1, "Interleaved publishers must preserve increasing sequences within each capture session.");

        sequences[event.session_id] = event.sequence;
        if (!markers.contains(event.session_id)) {
            markers[event.session_id] = event.original.payload.front();
        }

        require(markers[event.session_id] == event.original.payload.front(), "Event payloads must remain owned by their originating capture session.");
    }

    require(sequences.size() == PRODUCER_COUNT, "Concurrent event sources must create distinct capture identities.");

    for (const auto& [identity, sequence] : sequences) {
        require(sequence == EVENTS_PER_PRODUCER, "Every capture session must retain all of its own submitted events.");
    }
}

}

int main() {
    test_explicit_packet_provenance();
    test_login_transport_observation();
    test_early_transport_observation();
    test_configuration_transport_observation();
    test_replacement_completion_reasons();
    test_interception_write_receipts();
    test_write_queue_resource_limits();
    test_source_identity_order_and_outcomes();
    test_dispatcher_order_ownership_and_drain();
    test_slow_sink_does_not_block_publication_and_reports_loss();
    test_chunk_backlog_and_polling();
    test_byte_limit_and_sink_failure_isolation();
    test_concurrent_publishers_and_close();
}
