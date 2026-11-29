// SPDX-License-Identifier: MPL-2.0

#include "PlayPacketEventTests.hpp"
#include "ProxyTestSupport.hpp"
#include "control/ExperimentValue.hpp"
#include "transport/ProxySession.hpp"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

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

    static void inspect(ProxySession& session, std::span<const std::byte> bytes, PacketDirection direction) {
        session.inspect_received_data(bytes, direction);
    }

    static void ready_for_replacement(ProxySession& session) {
        configuration(session, false);
        session.protocol_state = ProtocolState::Play;
        session.agent_encryption_enabled = true;
    }

    static void advance_generation(ProxySession& session) {
        ++session.protocol_generation;
    }

    static void expire_replacement(ProxySession& session, PacketReplacement::Clock::time_point now) {
        session.expire_script_replacement(now);
    }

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

namespace m1tmc::test::events {

using m1tmc::MinecraftPacket;
using m1tmc::PacketContext;
using m1tmc::PacketDirection;
using m1tmc::PlayPacketEvent;
using m1tmc::PlayPacketEventDispatcher;
using m1tmc::ProtocolState;
using m1tmc::test::proxy::framed;
using std::atomic;
using std::byte;
using std::string;
using std::vector;
using std::chrono::seconds;

std::shared_ptr<m1tmc::ProxySession> make_observation_session(boost::asio::io_context& context, std::shared_ptr<PlayPacketEventDispatcher> dispatcher = {}, std::shared_ptr<m1tmc::AgentKeyStore> keys = {}) {
    return std::make_shared<m1tmc::ProxySession>(boost::asio::ip::tcp::socket(context), context, m1tmc::UpstreamTarget{"unused", 25565, {}}, m1tmc::ProxyMode::AgentIntercept, std::move(dispatcher), std::move(keys));
}

void test_login_transport_observation() {
    for (const bool registered : {false, true}) {
        boost::asio::io_context context;
        auto keys = std::make_shared<m1tmc::AgentKeyStore>();
        const auto session = make_observation_session(context, nullptr, keys);
        vector<PlayPacketEvent> events;
        session->set_packet_observer([&](const auto& event) { events.push_back(event); });
        const auto handshake = *m1tmc::encode_minecraft_frame(*m1tmc::encode_handshake_packet({772, "fixture", 25565, m1tmc::HandshakeIntent::Login}));

        require(m1tmc::ProxySessionTestAccess::receive(*session, handshake, PacketDirection::ClientToServer) == handshake, "Login setup must preserve the framed Handshake.");

        auto start = m1tmc::test::encode_minecraft_string("Fixture");
        start.resize(start.size() + 16);
        const auto login = framed({0, start});

        require(m1tmc::ProxySessionTestAccess::receive(*session, login, PacketDirection::ClientToServer) == login && events.back().original.name == "login_start", "Login Start must be observed and forwarded unchanged.");

        const auto request = framed({1, {byte{0}, byte{1}, byte{42}, byte{1}, byte{43}, byte{1}}});

        require(
            m1tmc::ProxySessionTestAccess::receive(*session, request, PacketDirection::ServerToClient) == request &&
            events.back().original.name == "encryption_request",
            "The real server Encryption Request must remain inspectable without exposing secrets to stdout."
        );

        m1tmc::MinecraftSharedSecret secret{};
        secret.fill(byte{0x3a});
        const vector<byte> encrypted_secret{byte{44}};

        if (registered) {
            require(keys->store({1, *m1tmc::fingerprint_agent_secret(encrypted_secret), secret}), "The fixture must register one legitimate matching agent key.");
        }

        auto client = *m1tmc::AesCfb8Cipher::create_encryptor(secret);
        auto upstream = *m1tmc::AesCfb8Cipher::create_decryptor(secret);
        auto server = *m1tmc::AesCfb8Cipher::create_encryptor(secret);
        auto downstream = *m1tmc::AesCfb8Cipher::create_decryptor(secret);
        const auto response = framed({1, {byte{1}, byte{44}, byte{1}, byte{45}}});
        const auto tail = framed({127, {byte{71}}});
        auto combined = response;
        const auto encrypted_tail = *client.process(tail);
        combined.insert(combined.end(), encrypted_tail.begin(), encrypted_tail.end());
        const auto before = events.size();
        m1tmc::ProxySessionTestAccess::inspect(*session, combined, PacketDirection::ClientToServer);

        require(events.size() == before + 1 && events.back().original.name == "encryption_response", "The plaintext Encryption Response must be observed once, and encrypted trailing bytes must not be parsed as plaintext.");

        if (!registered) {
            require(session->is_closed() && !session->snapshot(7).encrypted, "Without a legitimate agent key no encrypted Login observations may be fabricated.");

            continue;
        }

        const auto forwarded = m1tmc::ProxySessionTestAccess::boundary(*session, combined);

        require(
            forwarded &&
            std::equal(response.begin(), response.end(), forwarded->begin()) &&
            upstream.process(std::span(*forwarded).subspan(response.size())) == tail &&
            events.size() == before + 2 &&
            events.back().original.payload == vector<byte>{byte{71}} &&
            !events.back().original.name,
            "The real encryption boundary must preserve the plaintext prefix and decrypt, observe and re-encrypt the tail exactly once."
        );

        vector<byte> success(16);
        const auto username = m1tmc::test::encode_minecraft_string("Fixture");
        success.insert(success.end(), username.begin(), username.end());
        success.push_back(byte{0});

        if (m1tmc::get_protocol_definition(772)->login_layout.strict_error_handling) {
            success.push_back(byte{0});
        }

        auto server_data = framed({3, {byte{8}}});
        const auto success_frame = framed({2, success}, 8);
        server_data.insert(server_data.end(), success_frame.begin(), success_frame.end());
        const auto ciphertext = *server.process(server_data);
        const auto first = m1tmc::ProxySessionTestAccess::encrypted(*session, std::span(ciphertext).first(2), PacketDirection::ServerToClient);
        const auto rest = m1tmc::ProxySessionTestAccess::encrypted(*session, std::span(ciphertext).subspan(2), PacketDirection::ServerToClient);

        require(
            first &&
            first->empty() &&
            rest &&
            downstream.process(*rest) == server_data &&
            events.back().original.name == "login_success" &&
            events.back().original.payload == success &&
            session->snapshot(7).compression_threshold == 8,
            "Set Compression and a coalesced compressed Login Success must be observed in plaintext while preserving encrypted forwarding."
        );

        auto client_data = framed({3, {}}, 8);
        const auto configuration = framed({127, {byte{72}}}, 8);
        client_data.insert(client_data.end(), configuration.begin(), configuration.end());
        const auto output = m1tmc::ProxySessionTestAccess::encrypted(*session, *client.process(client_data), PacketDirection::ClientToServer);

        require(
            output &&
            upstream.process(*output) == client_data &&
            events[events.size() - 2].original.name == "login_acknowledged" &&
            events[events.size() - 2].original.context.state == ProtocolState::Login &&
            events[events.size() - 2].protocol_generation == 1 &&
            events.back().original.context.state == ProtocolState::Configuration &&
            events.back().protocol_generation == 2,
            "A compressed encrypted Login acknowledgement must retain its original state before subsequent Configuration frames."
        );

        for (const auto& event : events) {
            if (event.original.context.state == ProtocolState::Login) {
                const auto value = m1tmc::experiment_packet_value(event);
                const bool compression = event.original.name == "set_compression";

                require(
                    value &&
                    value->at("state") == "login" &&
                    value->at("decodeStatus") == (compression ? "complete" : "unknown") &&
                    value->at("payload").size() == event.original.payload.size() &&
                    (compression ? value->at("fields").at("threshold") == 8 : value->at("fields").empty()),
                    "Login inputs must expose validated compression fields while keeping unsupported layouts raw and unchanged."
                );
            }
        }

        require(!session->can_inject(), "Login observation must not grant injection readiness after a Configuration transition.");

        session->stop();
        context.poll();
    }

    for (const auto& packet : {MinecraftPacket{3, {}}, MinecraftPacket{0, {byte{0}}}}) {
        boost::asio::io_context context;
        const auto session = make_observation_session(context);
        vector<PlayPacketEvent> events;
        session->set_packet_observer([&](const auto& event) { events.push_back(event); });
        const auto handshake = *m1tmc::encode_minecraft_frame(*m1tmc::encode_handshake_packet({772, "fixture", 25565, m1tmc::HandshakeIntent::Login}));
        m1tmc::ProxySessionTestAccess::receive(*session, handshake, PacketDirection::ClientToServer);
        const auto frame = framed(packet);

        require(
            !m1tmc::ProxySessionTestAccess::receive(*session, frame, PacketDirection::ClientToServer) &&
            session->is_closed() &&
            events.back().decode_error &&
            events.back().original.context.state == ProtocolState::Login,
            "Malformed Login Start and out-of-order Login Acknowledged must remain fatal and carry ineligible observation provenance."
        );
    }
}

void test_early_transport_observation() {
    boost::asio::io_context context;
    vector<PlayPacketEvent> direct;
    vector<PlayPacketEvent> dispatched;
    auto dispatcher = std::make_shared<PlayPacketEventDispatcher>([&](const auto& event) { dispatched.push_back(event); });
    const auto session = make_observation_session(context, dispatcher);
    session->set_packet_observer([&](const auto& event) { direct.push_back(event); });
    const auto unexpected = framed({31, {byte{9}}});

    require(
        m1tmc::ProxySessionTestAccess::receive(*session, unexpected, PacketDirection::ServerToClient) == unexpected &&
        direct.size() == 1 &&
        direct.back().original.context.state == ProtocolState::Handshake &&
        !direct.back().original.name,
        "Unexpected clientbound Handshake frames must retain raw observation without inventing a server Handshake layout."
    );

    auto wire = *m1tmc::encode_minecraft_frame(*m1tmc::encode_handshake_packet({772, "original.example", 25565, m1tmc::HandshakeIntent::Status}));
    const auto request = framed({0, {}});

    wire.insert(wire.end(), request.begin(), request.end());

    const auto first = m1tmc::ProxySessionTestAccess::receive(*session, std::span(wire).first(2), PacketDirection::ClientToServer);

    require(
        first &&
        first->empty() &&
        direct.size() == 1,
        "An incomplete early frame must not fabricate an observation."
    );

    const auto rest = m1tmc::ProxySessionTestAccess::receive(*session, std::span(wire).subspan(2), PacketDirection::ClientToServer);

    require(
        rest &&
        *rest == wire &&
        direct.size() == 3 &&
        direct[1].original.name == "handshake" &&
        direct[1].original.context.protocol_version == 772 &&
        direct[1].original.context.state == ProtocolState::Handshake &&
        direct[1].protocol_generation == 0 &&
        direct[2].original.name == "status_request" &&
        direct[2].original.context.state == ProtocolState::Status &&
        direct[2].protocol_generation == 1,
        "Coalesced Handshake and Status frames must forward unchanged and retain their original states and generations."
    );

    const auto response = framed({0, {byte{2}, byte{'{'}, byte{'}'}}});

    require(
        m1tmc::ProxySessionTestAccess::receive(*session, response, PacketDirection::ServerToClient) == response &&
        direct.back().original.name == "status_response",
        "Status responses must reuse the existing string decoder and forward unchanged."
    );

    for (const auto direction : {PacketDirection::ClientToServer, PacketDirection::ServerToClient}) {
        const auto ping = framed({1, vector<byte>(8, byte{0})});

        require(
            m1tmc::ProxySessionTestAccess::receive(*session, ping, direction) == ping &&
            direct.back().original.name == (direction == PacketDirection::ClientToServer ? "ping" : "pong"),
            "Both Status directions must publish validated ping/pong observations without changing bytes."
        );

        const auto value = m1tmc::experiment_packet_value(direct.back());

        require(
            value &&
            value->at("payload").size() == 8 &&
            value->at("state") == "status" &&
            value->at("decodeStatus") == "complete" &&
            value->at("fields").at("payload") == 0,
            "Real framed ping/pong observations must expose validated fields alongside unchanged raw bytes."
        );
    }

    require(
        !session->can_inject() &&
        !session->queue_injected_packet({1, vector<byte>(8, byte{0})}, PacketDirection::ClientToServer) &&
        !session->arm_script_replacement({1, vector<byte>(8, byte{0})}, PacketDirection::ClientToServer, 1000, {}),
        "Early packet visibility must not enable injection or interception replacements."
    );

    const auto malformed = framed({1, {byte{0}}});

    require(
        !m1tmc::ProxySessionTestAccess::receive(*session, malformed, PacketDirection::ServerToClient) &&
        session->is_closed() &&
        direct.back().decode_error &&
        m1tmc::experiment_packet_value(direct.back())->at("decodeStatus") == "malformed",
        "Malformed known Status packets must be observed as invalid and retain the existing fatal inspection policy."
    );

    dispatcher->close();

    require(dispatched.size() == direct.size() && dispatched[1].original.payload == direct[1].original.payload, "The existing dispatcher must receive each early observation once with owned bytes.");

    context.poll();
}

void test_configuration_transport_observation() {
    for (const bool compressed : {false, true}) {
        const auto compression = compressed ? std::optional<std::int32_t>{8} : std::nullopt;
        boost::asio::io_context context;
        vector<PlayPacketEvent> direct;
        vector<PlayPacketEvent> dispatched;
        auto dispatcher = std::make_shared<PlayPacketEventDispatcher>([&](const auto& event) { dispatched.push_back(event); });
        const auto session = make_observation_session(context, dispatcher);
        m1tmc::ProxySessionTestAccess::configuration(*session, compressed);
        session->set_packet_observer([&](const auto& event) { direct.push_back(event); });
        const vector<byte> payload{byte{0x42}, byte{0x19}, byte{0xff}, byte{0}, byte{5}, byte{8}, byte{2}, byte{1}, byte{3}};
        const auto wire = framed({32767, payload}, compression);
        const auto first = m1tmc::ProxySessionTestAccess::receive(*session, std::span(wire).first(2), PacketDirection::ClientToServer);

        require(
            first &&
            first->empty() &&
            direct.empty(),
            "Partial Configuration frames must not fabricate packet observations."
        );

        const auto rest = m1tmc::ProxySessionTestAccess::receive(*session, std::span(wire).subspan(2), PacketDirection::ClientToServer);

        require(
            rest &&
            *rest == wire &&
            direct.size() == 1,
            "The real frame/decompression path must publish exactly once and forward unchanged bytes."
        );

        const auto reverse = m1tmc::ProxySessionTestAccess::receive(*session, wire, PacketDirection::ServerToClient);

        require(
            reverse &&
            *reverse == wire &&
            direct.size() == 2,
            "Both Configuration directions must use the same original observation boundary."
        );

        const auto snapshot = session->snapshot(7);

        require(
            !snapshot.ready &&
            !snapshot.encrypted &&
            snapshot.can_run_packet_handler() &&
            !session->can_inject(),
            "Observation eligibility must not grant Play injection readiness."
        );
        require(
            !session->queue_injected_packet({52, {byte{0}, byte{0}}}, PacketDirection::ClientToServer) &&
            !session->arm_script_replacement({52, {byte{0}, byte{0}}}, PacketDirection::ClientToServer, 1000, {}),
            "The actual injection and replacement APIs must reject Configuration independently of observation eligibility."
        );

        for (const auto& event : direct) {
            const auto value = m1tmc::experiment_packet_value(event);

            require(
                event.origin == m1tmc::PlayPacketOrigin::Received &&
                event.protocol_generation == 3 &&
                event.session_id == snapshot.identity &&
                event.original.context.state == ProtocolState::Configuration &&
                event.original.context.protocol_version == 772 &&
                event.original.payload == payload &&
                !event.original.name &&
                !event.decode_error,
                "Transport observations must retain the original unframed payload, state, version, provenance and session generation."
            );
            require(
                value &&
                value->at("state") == "configuration" &&
                value->at("id") == 32767 &&
                value->at("payload")[0] == 0x42 &&
                value->at("decodeStatus") == "unknown" &&
                value->at("fields").empty(),
                "Unknown Configuration packets must remain useful as native metadata and raw values without invented fields."
            );
        }

        require(direct[0].original.context.direction != direct[1].original.context.direction && direct[1].sequence == direct[0].sequence + 1, "Packet identities must remain ordered across both directions.");

        const PacketContext clientbound{772, ProtocolState::Configuration, PacketDirection::ServerToClient};
        auto custom_payload = m1tmc::test::encode_minecraft_string("example:opaque");
        custom_payload.insert(custom_payload.end(), payload.begin(), payload.end());
        const auto custom = framed({*m1tmc::get_configuration_custom_payload_identifier(clientbound), custom_payload}, compression);
        const auto custom_output = m1tmc::ProxySessionTestAccess::receive(*session, custom, PacketDirection::ServerToClient);
        const auto custom_value = m1tmc::experiment_packet_value(direct.back());

        require(
            custom_output &&
            *custom_output == custom &&
            direct.back().original.name == "custom_payload" &&
            custom_value &&
            custom_value->at("decodeStatus") == "complete" &&
            custom_value->at("fields").at("channel") == "example:opaque" &&
            custom_value->at("fields").at("data") == nlohmann::json::array({66, 25, 255, 0, 5, 8, 2, 1, 3}) &&
            custom_value->at("payload").size() == custom_payload.size(),
            "Plain and compressed Configuration frames must expose the exact channel and opaque data while forwarding unchanged."
        );

        for (const auto direction : {PacketDirection::ServerToClient, PacketDirection::ClientToServer}) {
            const PacketContext packet_context{772, ProtocolState::Configuration, direction};
            const auto finish = framed({*m1tmc::get_finish_configuration_identifier(packet_context), {}}, compression);
            const auto output = m1tmc::ProxySessionTestAccess::receive(*session, finish, direction);

            require(
                output &&
                *output == finish &&
                direct.back().original.name == "finish_configuration" &&
                direct.back().original.context.state == ProtocolState::Configuration &&
                direct.back().protocol_generation == 3,
                "State-transition packets must be attributed to their original Configuration state and generation."
            );
        }

        require(
            session->snapshot(7).state == ProtocolState::Play &&
            session->snapshot(7).protocol_generation == 4 &&
            !session->can_inject(),
            "The existing Configuration transition must advance generation without enabling unencrypted injection."
        );

        dispatcher->close();

        require(dispatched.size() == direct.size() && dispatched[0].original.payload == payload, "The actual dispatcher must retain owned Configuration events after frame buffers expire.");

        session->stop();
        context.poll();
    }

    for (const bool out_of_order : {false, true}) {
        boost::asio::io_context context;
        const auto session = make_observation_session(context);
        m1tmc::ProxySessionTestAccess::configuration(*session, false);
        vector<PlayPacketEvent> events;
        session->set_packet_observer([&](const auto& event) { events.push_back(event); });
        const auto direction = out_of_order ? PacketDirection::ClientToServer : PacketDirection::ServerToClient;
        const PacketContext packet_context{772, ProtocolState::Configuration, direction};
        const MinecraftPacket packet{*m1tmc::get_finish_configuration_identifier(packet_context), out_of_order ? vector<byte>{} : vector<byte>{byte{1}}};
        const auto wire = framed(packet);
        const auto result = m1tmc::ProxySessionTestAccess::receive(*session, wire, direction);

        require(
            !result &&
            session->is_closed() &&
            events.size() == 1 &&
            events[0].decode_error &&
            m1tmc::experiment_packet_value(events[0])->at("decodeStatus") == "malformed",
            "Malformed and out-of-order Configuration completion must remain ineligible and retain the existing fatal inspection policy."
        );
    }
}

void test_replacement_completion_reasons() {
    enum class End { Timeout,
                     Cancelled,
                     Invalidated };

    for (const auto end : {End::Timeout, End::Cancelled, End::Invalidated}) {
        boost::asio::io_context context;
        const auto session = make_observation_session(context);
        m1tmc::ProxySessionTestAccess::ready_for_replacement(*session);
        auto permission = std::make_shared<atomic<bool>>(true);
        vector<string> errors;

        const auto on_completed = [&](std::expected<std::uint64_t, string> result) {
            require(!result, "Ending an unmatched replacement must report a failure, not a send.");

            errors.push_back(result.error());
        };

        require(session->arm_script_replacement({52, {byte{0}, byte{5}}}, PacketDirection::ClientToServer, 1000, on_completed, permission).has_value(), "The socket-free lifecycle fixture must arm a valid replacement.");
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

        require(errors.size() == 1 && errors.front().contains(reason), "Timeout, permission cancellation and protocol invalidation must retain their distinct completion reasons.");
        require(permission->load() == (end != End::Cancelled), "Unmanaged replacement completion must leave execution permission with the owning script.");

        m1tmc::ProxySessionTestAccess::expire_replacement(*session, expired);
        session->stop();
        context.run();

        require(errors.size() == 1, "Repeated expiry, shutdown and cancelled timer handlers must not complete a replacement twice.");
    }
}

}
