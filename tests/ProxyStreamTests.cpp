#include "TestSupport.hpp"
#include "transport/ProxyServer.hpp"
#include "protocol/ProtocolVersion.hpp"
#include "codec/MinecraftCompression.hpp"
#include "codec/MinecraftFrameEncoder.hpp"
#include "codec/VarInt.hpp"
#include "control/PacketCampaign.hpp"
#include "control/PacketCampaignWorkspace.hpp"
#include "crypto/Crypto.hpp"
#include "protocol/HandshakePacketEncoder.hpp"
#include "protocol/MinecraftPacketEncoder.hpp"
#include "protocol/versions/v772/PacketDefinitions.hpp"

#include <boost/asio/read.hpp>
#include <boost/asio/write.hpp>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

using m1tmc::test::require;
using m1tmc::MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8;

namespace {

using boost::asio::async_read;
using boost::asio::buffer;
using boost::asio::io_context;
using boost::asio::ip::address_v4;
using boost::asio::ip::tcp;
using boost::asio::write;
using boost::system::error_code;
using m1tmc::AesCfb8Cipher;
using m1tmc::AgentKeyStore;
using m1tmc::DraftAction;
using m1tmc::HandshakeIntent;
using m1tmc::InterceptionAction;
using m1tmc::MinecraftPacket;
using m1tmc::MinecraftSharedSecret;
using m1tmc::PacketCampaignRunner;
using m1tmc::PacketCampaignOptions;
using m1tmc::PacketCampaignStatus;
using m1tmc::PacketCampaignWindowStatus;
using m1tmc::PacketDirection;
using m1tmc::PlayPacketEvent;
using m1tmc::PlayPacketEventDispatcher;
using m1tmc::ProtocolState;
using m1tmc::ProxyMode;
using m1tmc::ProxyServer;
using m1tmc::encode_compressed_packet;
using m1tmc::encode_handshake_packet;
using m1tmc::encode_minecraft_frame;
using m1tmc::encode_minecraft_packet;
using m1tmc::encode_varint;
using m1tmc::fingerprint_agent_secret;
using m1tmc::parse_packet_mutation_recipe;
using m1tmc::parse_packet_campaign_evidence;
using m1tmc::serialize_packet_campaign_evidence;
using m1tmc::test::v772::find_play_packet_identifier;
using m1tmc::test::v772::CLIENTBOUND_PLAY_PACKET_NAMES;
using std::byte;
using std::expected;
using std::chrono::milliseconds;
using std::chrono::steady_clock;
using std::int32_t;
using std::make_shared;
using std::move;
using std::nullopt;
using std::optional;
using std::shared_ptr;
using std::size_t;
using std::span;
using std::string;
using std::uint64_t;
using std::vector;

constexpr MinecraftSharedSecret SECRET{byte{1}, byte{2}, byte{3}, byte{4}};
constexpr int32_t COMPRESSION = 8;
constexpr PacketDirection C2S = PacketDirection::ClientToServer;
constexpr PacketDirection S2C = PacketDirection::ServerToClient;

vector<byte> joined(span<const byte> first, span<const byte> second) {
    vector<byte> result(first.begin(), first.end());
    result.insert(result.end(), second.begin(), second.end());
    return result;
}

vector<byte> framed(const MinecraftPacket& packet, optional<int32_t> compression = nullopt) {
    auto data = encode_minecraft_packet(packet);
    require(data.has_value(), "Fixture packet must encode.");
    if (compression) {
        auto compressed = encode_compressed_packet(*data, *compression);
        require(compressed.has_value(), "Fixture packet must compress.");
        data = move(*compressed);
    }
    auto frame = encode_minecraft_frame(*data);
    require(frame.has_value(), "Fixture packet must frame.");
    return move(*frame);
}

vector<byte> encrypted(AesCfb8Cipher& cipher, span<const byte> data) {
    auto output = cipher.process(data);
    require(output.has_value(), "Fixture encryption/decryption must succeed.");
    return move(*output);
}

struct Fixture {
    int32_t protocol_version;
    io_context context;
    tcp::acceptor upstream{context, {address_v4::loopback(), 0}};
    shared_ptr<AgentKeyStore> keys = make_shared<AgentKeyStore>();
    ProxyServer server;
    tcp::socket client{context}, peer{context};
    AesCfb8Cipher client_encryptor = AesCfb8Cipher::create_encryptor(SECRET).value();
    AesCfb8Cipher peer_decryptor = AesCfb8Cipher::create_decryptor(SECRET).value();
    AesCfb8Cipher peer_encryptor = AesCfb8Cipher::create_encryptor(SECRET).value();
    AesCfb8Cipher client_decryptor = AesCfb8Cipher::create_decryptor(SECRET).value();

    Fixture(ProxyMode mode = ProxyMode::AgentIntercept, shared_ptr<PlayPacketEventDispatcher> events = {}, int32_t version = 772)
        : protocol_version(version), server(context, {address_v4::loopback(), 0}, {"127.0.0.1", upstream.local_endpoint().port(), upstream.local_endpoint()}, mode, move(events), keys) {
        server.enable_history();
        server.start();
        bool connected = false;
        upstream.async_accept(peer, [&](const error_code& error) {
            require(!error, "Fixture upstream must accept the proxy.");
            connected = true;
        });
        client.connect(server.listen_endpoint());
        until([&] { return connected && server.session_snapshots().size() == 1; });
    }

    ~Fixture() {
        server.stop();
    }

    void until(const std::function<bool()>& ready) {
        const auto deadline = steady_clock::now() + milliseconds(2000);
        while (!ready() && steady_clock::now() < deadline) {
            context.restart();
            context.run_for(milliseconds(5));
        }
        require(ready(), "Proxy stream operation did not complete.");
    }

    vector<byte> receive(tcp::socket& socket, size_t count) {
        vector<byte> data(count);
        bool complete = false;
        async_read(socket, buffer(data), [&](const error_code& error, size_t size) {
            require(!error && size == count, "Proxy must forward the complete expected byte stream.");
            complete = true;
        });
        until([&] { return complete; });
        return data;
    }

    void client_packet(span<const byte> data) {
        write(client, buffer(encrypted(client_encryptor, data)));
    }

    void server_packet(span<const byte> data) {
        write(peer, buffer(encrypted(peer_encryptor, data)));
    }

    void expect_upstream(span<const byte> plaintext) {
        require(encrypted(peer_decryptor, receive(peer, plaintext.size())) == vector<byte>(plaintext.begin(), plaintext.end()), "Upstream plaintext must preserve frame boundaries, bytes and ordering.");
    }

    void expect_client(span<const byte> plaintext) {
        require(encrypted(client_decryptor, receive(client, plaintext.size())) == vector<byte>(plaintext.begin(), plaintext.end()), "Client plaintext must preserve frame boundaries, bytes and ordering.");
    }

    void begin_login() {
        const auto handshake = encode_handshake_packet({protocol_version, "local.invalid", 25565, HandshakeIntent::Login});
        require(handshake.has_value(), "Fixture handshake must encode.");
        const auto frame = encode_minecraft_frame(*handshake).value();
        const auto rewritten = encode_handshake_packet({protocol_version, "127.0.0.1", upstream.local_endpoint().port(), HandshakeIntent::Login});
        const auto expected = encode_minecraft_frame(*rewritten).value();
        write(client, buffer(frame.data(), 1));
        context.restart();
        context.run_for(milliseconds(5));
        vector<byte> login_payload{byte{6}, byte{'T'}, byte{'e'}, byte{'s'}, byte{'t'}, byte{'e'}, byte{'r'}};
        const auto& layout = m1tmc::get_protocol_definition(protocol_version)->login_layout;
        if (layout.signature) {
            login_payload.push_back(byte{0});
        }
        if (layout.uuid == m1tmc::LoginUuidMode::Optional) {
            login_payload.push_back(byte{0});
        } else if (layout.uuid == m1tmc::LoginUuidMode::Required) {
            login_payload.resize(login_payload.size() + 16);
        }
        const auto login = framed({0, move(login_payload)});
        write(client, buffer(joined(span<const byte>(frame).subspan(1), login)));
        require(receive(peer, expected.size() + login.size()) == joined(expected, login), "Fragmented handshake and trailing Login Start must be rewritten and forwarded once.");
    }

    void begin_encryption() {
        begin_login();
        const auto& layout = m1tmc::get_protocol_definition(protocol_version)->login_layout;
        vector<byte> request_payload{byte{0}};
        if (layout.short_byte_arrays) {
            request_payload.insert(request_payload.end(), {byte{0}, byte{1}, byte{42}, byte{0}, byte{1}, byte{43}});
        } else {
            request_payload.insert(request_payload.end(), {byte{1}, byte{42}, byte{1}, byte{43}});
        }
        if (layout.authentication_flag) {
            request_payload.push_back(byte{1});
        }
        const auto request = framed({1, move(request_payload)});
        write(peer, buffer(request));
        require(receive(client, request.size()) == request, "Encryption Request must remain unchanged.");
        const vector<byte> encrypted_secret{byte{44}};
        const auto fingerprint = fingerprint_agent_secret(encrypted_secret);
        require(fingerprint && keys->store({1, *fingerprint, SECRET}), "The fixture must register exactly one matching agent secret.");
        vector<byte> response_payload;
        if (layout.short_byte_arrays) {
            response_payload = {byte{0}, byte{1}, byte{44}, byte{0}, byte{1}, byte{45}};
        } else {
            response_payload = {byte{1}, byte{44}};
            if (layout.signed_encryption_response) {
                response_payload.push_back(byte{1});
            }
            response_payload.insert(response_payload.end(), {byte{1}, byte{45}});
        }
        const auto response = framed({1, move(response_payload)});
        const auto trailing = framed({127, {byte{46}}});
        write(client, buffer(joined(response, encrypted(client_encryptor, trailing))));
        const auto forwarded = receive(peer, response.size() + trailing.size());
        require(std::equal(response.begin(), response.end(), forwarded.begin()), "Encryption Response must retain its plaintext prefix.");
        require(encrypted(peer_decryptor, span<const byte>(forwarded).subspan(response.size())) == trailing, "Coalesced encrypted trailing bytes must be consumed and forwarded once.");
    }

    vector<byte> success_payload() const {
        const auto& layout = m1tmc::get_protocol_definition(protocol_version)->login_layout;
        vector<byte> payload;
        if (layout.success_uuid_binary) {
            payload.resize(16);
        } else {
            payload = m1tmc::test::encode_minecraft_string("00000000-0000-0000-0000-000000000000");
        }
        const auto name = m1tmc::test::encode_minecraft_string("Tester");
        payload.insert(payload.end(), name.begin(), name.end());
        if (layout.success_properties) {
            payload.push_back(byte{0});
        }
        if (layout.strict_error_handling) {
            payload.push_back(byte{0});
        }
        return payload;
    }

    void enter_play() {
        begin_encryption();
        const auto definition = m1tmc::get_protocol_definition(protocol_version);
        optional<int32_t> compression;
        vector<byte> server_data;
        if (definition->login.set_compression) {
            server_data = framed({*definition->login.set_compression, {byte{COMPRESSION}}});
            compression = COMPRESSION;
        }
        const auto success = framed({definition->login.success, success_payload()}, compression);
        server_data.insert(server_data.end(), success.begin(), success.end());
        if (!definition->login.acknowledged) {
            const auto first_play = framed({32767, {byte{47}}}, compression);
            server_data.insert(server_data.end(), first_play.begin(), first_play.end());
        }
        server_packet(server_data);
        expect_client(server_data);
        if (definition->login.acknowledged) {
            const auto acknowledged = framed({*definition->login.acknowledged, {}}, compression);
            const auto configuration = framed({127, {byte{47}}}, compression);
            client_packet(joined(acknowledged, configuration));
            expect_upstream(joined(acknowledged, configuration));
            const auto finished = framed({*definition->finish_configuration, {}}, compression);
            server_packet(finished);
            expect_client(finished);
            const auto slot_id = m1tmc::test::play_packet_identifier(protocol_version, C2S, "held_item_slot");
            const auto slot = framed({slot_id, {byte{0}, byte{5}}}, compression);
            client_packet(joined(finished, slot));
            expect_upstream(joined(finished, slot));
        } else {
            const auto slot_id = m1tmc::test::play_packet_identifier(protocol_version, C2S, "held_item_slot");
            const auto slot = framed({slot_id, {byte{0}, byte{5}}}, compression);
            client_packet(slot);
            expect_upstream(slot);
        }
        const auto snapshot = server.session_snapshots().front();
        require(snapshot.state == ProtocolState::Play && snapshot.ready && snapshot.compression_threshold == compression && snapshot.protocol == protocol_version,
            "Encryption, compression and family-specific transitions must reach the selected Play session.");
    }

};

void test_encrypted_campaign() {
    Fixture fixture;
    fixture.enter_play();
    const auto history = fixture.server.history_snapshot(1, {});
    require(!history.entries.empty(), "The campaign fixture must retain a source packet.");
    const auto source = history.entries.back();
    const auto draft = fixture.server.create_draft(1, source);
    require(draft.has_value(), "Campaign source must become a draft.");
    const auto recipe = parse_packet_mutation_recipe("field slotId 0,9,1");
    const auto generated = fixture.server.generate_mutations(1, *draft, *recipe);
    require(generated.has_value(), "The active session must generate campaign cases.");
    require(!fixture.server.mutation_snapshot(1, "stale"), "Stale batch identities must not select the current batch.");
    const auto batch = fixture.server.mutation_snapshot(1, generated->id);
    require(batch.has_value(), "Campaign execution must use the session's authoritative batch.");
    vector<PlayPacketEvent> events;
    PacketCampaignRunner runner(fixture.context, [&](uint64_t number, const MinecraftPacket& packet, PacketDirection direction, uint64_t replay_of) {
        return fixture.server.script_send(number, packet, direction, replay_of);
    }, [&](uint64_t number) -> optional<m1tmc::SessionSnapshot> {
        for (const auto& session : fixture.server.session_snapshots()) {
            if (session.number == number) {
                return session;
            }
        }
        return {};
    });
    fixture.server.set_packet_observer([observer = runner.observer(), &events](uint64_t number, const PlayPacketEvent& event) {
        events.push_back(event);
        observer(number, event);
    });
    fixture.server.set_session_closed_observer(runner.closed_observer());
    const auto zero = framed({0x34, {byte{0}, byte{0}}}, COMPRESSION);
    const auto one = framed({0x34, {byte{0}, byte{1}}}, COMPRESSION);
    PacketCampaignOptions options{1, 3, 5};
    options.response_ms = 100;
    require(runner.start(1, *batch, options).has_value(), "The encrypted campaign must start.");
    fixture.expect_upstream(zero);
    fixture.until([&] { return runner.snapshot().cases[0].responses.status == PacketCampaignWindowStatus::Open; });
    const MinecraftPacket inventory{find_play_packet_identifier(CLIENTBOUND_PLAY_PACKET_NAMES, "set_slot"), {byte{0}, byte{1}, byte{0}, byte{5}, byte{0}}};
    const auto inventory_frame = framed(inventory, COMPRESSION);
    fixture.server_packet(inventory_frame);
    fixture.expect_client(inventory_frame);
    fixture.expect_upstream(one);
    fixture.until([&] { return runner.snapshot().cases[2].responses.status == PacketCampaignWindowStatus::Open; });
    vector<byte> position_payload = encode_varint(1);
    for (int component = 0; component < 6; ++component) {
        m1tmc::test::append_big_endian(position_payload, 0, 8);
    }
    for (int component = 0; component < 3; ++component) {
        m1tmc::test::append_big_endian(position_payload, 0, 4);
    }
    const MinecraftPacket position{find_play_packet_identifier(CLIENTBOUND_PLAY_PACKET_NAMES, "position"), move(position_payload)};
    const auto position_frame = framed(position, COMPRESSION);
    fixture.server_packet(position_frame);
    fixture.expect_client(position_frame);
    fixture.until([&] { return runner.snapshot().status == PacketCampaignStatus::Completed; });
    const auto result = runner.snapshot();
    require(result.cases[0].responses.inventory_updates == 1 && result.cases[2].responses.player_corrections == 1, "Encrypted replies must remain associated with separate confirmed-write observation windows.");
    require(result.cases[0].responses.packets[0].packet.payload == inventory.payload && result.cases[2].responses.packets[0].packet.payload == position.payload, "Response analysis must preserve original decoded wire bytes without changing forwarding.");
    const auto evidence = serialize_packet_campaign_evidence(result);
    require(evidence.has_value(), "Actual encrypted campaign evidence must be serializable.");
    const auto reopened = parse_packet_campaign_evidence(*evidence);
    require(reopened && serialize_packet_campaign_evidence(*reopened) == evidence, "Actual encrypted campaign evidence, including a skipped case, must reopen with exact candidate and response bytes.");
    size_t injections = 0;
    size_t deliveries = 0;
    for (const auto& event : events) {
        if (event.injected) {
            ++injections;
            require(event.replay_of == source.sequence && !event.draft_id, "Campaign captures must retain local source provenance without creating drafts.");
        }
        if (event.delivery) {
            ++deliveries;
            require(event.delivery->written, "Completed campaign cases must have real socket write receipts.");
        }
    }
    require(injections == 2 && deliveries == 2, "Rejected cases must not appear on the encrypted wire or as successful sends.");
    require(runner.start(1, *batch, {1, 3, 5000}).has_value(), "The same batch must support a subsequent explicit run.");
    fixture.expect_upstream(zero);
    runner.stop();
    fixture.context.restart();
    fixture.context.run_for(milliseconds(10));
    require(runner.snapshot().status == PacketCampaignStatus::Stopped && fixture.peer.available() == 0, "Cancellation during pacing must leave no extra encrypted traffic.");
    const auto original = framed({0x34, {byte{0}, byte{5}}}, COMPRESSION);
    const auto forwarded = original;
    fixture.client_packet(original);
    fixture.expect_upstream(forwarded);
    fixture.server.interception_command(1, {InterceptionAction::Arm, C2S, 0x34});
    fixture.client_packet(original);
    fixture.until([&] { return fixture.server.interception_snapshot(1).held.has_value(); });
    require(runner.start(1, *batch, {1, 1, 0}).has_value(), "A campaign must use the ordinary injection validation path.");
    fixture.until([&] { return runner.snapshot().status == PacketCampaignStatus::Failed; });
    require(fixture.peer.available() == 0, "A held packet must block campaign injection without adding encrypted bytes.");
    const auto held = fixture.server.interception_snapshot(1).held->sequence;
    fixture.server.interception_command(1, {InterceptionAction::Forward, C2S, 0, held});
    fixture.expect_upstream(forwarded);
    require(runner.start(1, *batch, {1, 3, 5000}).has_value(), "The campaign must remain usable after cancellation and normal forwarding.");
    fixture.expect_upstream(zero);
    fixture.peer.close();
    fixture.until([&] { return runner.snapshot().status == PacketCampaignStatus::Failed; });
    require(fixture.server.session_snapshots().empty(), "A disconnected campaign must not retain or migrate its original session.");
    fixture.server.set_packet_observer({});
    fixture.server.set_session_closed_observer({});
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
    auto payload = encode_varint(static_cast<std::int32_t>(json.size()));
    for (char character : json) {
        payload.push_back(static_cast<byte>(character));
    }
    const auto response = framed({0, move(payload)});
    const auto pong = framed({1, vector<byte>(8, byte{42})});
    write(fixture.peer, buffer(response.data(), 3));
    fixture.context.restart();
    fixture.context.run_for(milliseconds(5));
    write(fixture.peer, buffer(joined(span<const byte>(response).subspan(3), pong)));
    const auto expected = joined(response, pong);
    require(fixture.receive(fixture.client, expected.size()) == expected, "Offline interception must preserve original Status JSON, whitespace and Pong bytes without a demo MOTD.");
}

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
    require(snapshot.protocol == 999 && !snapshot.inspecting && !snapshot.ready, "An unsupported relay protocol must remain connected without inspection or injection.");
}

void test_encrypted_stream_and_interception() {
    Fixture fixture;
    fixture.enter_play();
    const MinecraftPacket unknown{0x7fff, vector<byte>(100000, byte{91})};
    const auto original_difficulty = framed({0x0a, {byte{1}, byte{1}}}, COMPRESSION);
    const auto forwarded_difficulty = original_difficulty;
    fixture.server_packet(joined(original_difficulty, framed(unknown, COMPRESSION)));
    fixture.expect_client(joined(forwarded_difficulty, framed(unknown, COMPRESSION)));

    const auto opaque = framed(unknown, COMPRESSION);
    const auto client_data = encrypted(fixture.client_encryptor, opaque);
    write(fixture.client, buffer(client_data.data(), 1));
    fixture.context.restart();
    fixture.context.run_for(milliseconds(5));
    write(fixture.client, buffer(client_data.data() + 1, client_data.size() - 1));
    fixture.expect_upstream(opaque);
    const auto history = fixture.server.history_snapshot(1, {});
    const auto slot = std::find_if(history.entries.begin(), history.entries.end(), [](const auto& entry) { return entry.packet.identifier == 0x34 && entry.context.direction == C2S; });
    const auto difficulty = std::find_if(history.entries.begin(), history.entries.end(), [](const auto& entry) { return entry.packet.identifier == 0x0a && entry.context.direction == S2C; });
    require(slot != history.entries.end() && slot->packet.payload == vector<byte>{byte{0}, byte{5}}, "History must retain original client bytes before interception.");
    require(difficulty != history.entries.end() && difficulty->packet.payload == vector<byte>{byte{1}, byte{1}}, "History must retain original server bytes before interception.");

    const auto created = fixture.server.create_draft(1, *slot);
    require(created.has_value(), "An original captured packet must create an independent draft.");
    const auto rejected = fixture.server.change_draft(1, {DraftAction::Edit, *created, {byte{0}, byte{9}}, {}});
    require(!rejected, "Invalid draft edits must return an error without sending.");
    const auto edited = fixture.server.change_draft(1, {DraftAction::EditField, *created, {}, "slotId=8"});
    require(edited.has_value(), "Schema field edits must save locally.");
    require(fixture.server.draft_snapshot(1).sends.empty(), "Creating and editing a draft must not queue a send.");
    const auto sent = fixture.server.send_draft(1, *created);
    require(sent.has_value(), "The explicit send operation must return its queued sequence.");
    fixture.expect_upstream(framed({0x34, {byte{0}, byte{8}}}, COMPRESSION));
    const auto drafts = fixture.server.draft_snapshot(1);
    require(drafts.drafts.front().original_payload == vector<byte>{byte{0}, byte{5}}, "Draft edits and sends must preserve the captured original.");
    require(drafts.sends.size() == 1 && drafts.sends.front().sequence == *sent && drafts.sends.front().written == true, "A socket write must update only its matching draft send.");

    fixture.server.interception_command(1, {InterceptionAction::Arm, C2S, 0x34, 0, 30000});
    const auto follower = framed({0x7fff, {byte{92}}}, COMPRESSION);
    fixture.client_packet(joined(framed({0x34, {byte{0}, byte{7}}}, COMPRESSION), follower));
    fixture.until([&] { return fixture.server.interception_snapshot(1).frames == 2; });
    const auto held = fixture.server.interception_snapshot(1);
    require(held.held && held.held->packet.payload == vector<byte>{byte{0}, byte{7}}, "Interception must select the original outgoing packet and retain its followers.");
    require(!fixture.server.script_send(1, {0x34, {byte{0}, byte{8}}}, C2S), "Injection must stay blocked in a held direction.");
    require(!fixture.server.send_draft(1, *created), "Draft sends must also stay blocked in a held direction.");
    const auto injection = fixture.server.script_send(1, {0x0a, {byte{2}, byte{0}}}, S2C);
    require(injection.has_value(), "The opposite direction must remain injectable during a hold.");
    fixture.expect_client(framed({0x0a, {byte{2}, byte{0}}}, COMPRESSION));
    fixture.server.interception_command(1, {InterceptionAction::Edit, C2S, 0, held.held->sequence, 5000, {byte{0}, byte{6}}});
    fixture.server.interception_command(1, {InterceptionAction::Forward, C2S, 0, held.held->sequence});
    fixture.expect_upstream(joined(framed({0x34, {byte{0}, byte{6}}}, COMPRESSION), follower));
    fixture.until([&] { const auto snapshot = fixture.server.interception_snapshot(1); return snapshot.last_write && snapshot.last_write->written; });
    require(!fixture.server.interception_snapshot(1).held, "Writing an edited hold must release the head and its unchanged followers.");

    fixture.server.interception_command(1, {InterceptionAction::Arm, C2S, 0x34});
    fixture.client_packet(framed({0x34, {byte{0}, byte{3}}}, COMPRESSION));
    fixture.until([&] { return fixture.server.interception_snapshot(1).held.has_value(); });
    const auto dropped = fixture.server.interception_snapshot(1).held->sequence;
    fixture.server.interception_command(1, {InterceptionAction::Drop, C2S, 0, dropped});
    fixture.client_packet(follower);
    fixture.expect_upstream(follower);
    require(fixture.server.session_snapshots().size() == 1, "Dropping a held frame must leave the encrypted stream usable.");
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
    require(fixture.receive(fixture.peer, premature_acknowledgement.size()) == premature_acknowledgement,
        "Relay mode must preserve the packet that caused inspection to stop.");
    require(!fixture.server.session_snapshots().front().inspecting, "A relay validation failure must disable inspection.");

    const vector<byte> opaque_data(100, byte{0xff});
    write(fixture.peer, buffer(opaque_data));
    require(fixture.receive(fixture.client, opaque_data.size()) == opaque_data,
        "Traffic must continue in both directions after relay inspection stops.");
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
        require(delivery.send_sequence == sequences[index] && !delivery.written && !delivery.error.empty(), "Cancelled writes must retain their sequence and must not claim a confirmed socket write.");
    }

    fixture.context.restart();
    fixture.context.run();
    require(receipts.size() == sequences.size() && fixture.server.session_snapshots().empty(), "Late write completions must not duplicate receipts or restore a closed session.");
}

void test_script_replacement_callback_binding() {
    int first_completions = 0;
    int second_completions = 0;
    vector<int> observed_calls;
    Fixture fixture;
    fixture.enter_play();
    const auto armed = fixture.server.script_replace(1, {0x34, {byte{0}, byte{6}}}, C2S, 10000,
        [&first_completions](expected<uint64_t, string> result) {
            require(result.has_value(), "The first replacement must complete successfully.");
            ++first_completions;
        });
    require(armed.has_value(), "The first replacement must arm.");

    fixture.server.set_packet_observer([&fixture, &observed_calls, &second_completions, calls = 0](uint64_t, const PlayPacketEvent& event) mutable {
        if (event.injected || event.delivery || event.interception || event.original.identifier != 0x34) {
            return;
        }
        observed_calls.push_back(++calls);
        if (calls != 1) {
            return;
        }
        const auto next = fixture.server.script_replace(1, {0x34, {byte{0}, byte{7}}}, C2S, 10000,
            [&second_completions](expected<uint64_t, string> result) {
                require(result.has_value(), "The second replacement must complete successfully.");
                ++second_completions;
            });
        require(next.has_value(), "An observer must be able to arm the next replacement after the first one is consumed.");
    });

    fixture.client_packet(framed({0x34, {byte{0}, byte{5}}}, COMPRESSION));
    fixture.expect_upstream(framed({0x34, {byte{0}, byte{6}}}, COMPRESSION));
    require(first_completions == 1 && second_completions == 0, "A replacement must complete its own callback even if an observer arms the next replacement.");
    fixture.client_packet(framed({0x34, {byte{0}, byte{4}}}, COMPRESSION));
    fixture.expect_upstream(framed({0x34, {byte{0}, byte{7}}}, COMPRESSION));
    require(first_completions == 1 && second_completions == 1 && observed_calls == vector<int>{1, 2}, "Replacement callbacks and mutable observer state must persist independently across packets.");
}

void test_observer_stop_during_hold(bool stop_on_decision) {
    vector<PlayPacketEvent> events;
    Fixture fixture;
    fixture.enter_play();
    fixture.server.interception_command(1, {InterceptionAction::Arm, C2S, 0x34});
    fixture.server.set_packet_observer([&fixture, &events, stop_on_decision](uint64_t, const PlayPacketEvent& event) {
        events.push_back(event);
        const bool packet = !event.injected && !event.delivery && !event.interception && event.original.identifier == 0x34;
        const bool held = event.interception && event.interception->action == "held";
        if ((stop_on_decision && held) || (!stop_on_decision && packet)) {
            fixture.server.stop();
        }
    });
    fixture.client_packet(framed({0x34, {byte{0}, byte{5}}}, COMPRESSION));
    fixture.until([&fixture] { return fixture.server.session_snapshots().empty(); });
    fixture.context.restart();
    fixture.context.run();

    size_t closures = 0;
    for (const PlayPacketEvent& event : events) {
        if (event.interception && event.interception->action == "session_closed") {
            ++closures;
        }
    }
    require(closures == 1, "Stopping from a packet or hold observer must clear the hold once and leave no live timeout callback.");
}

void test_observer_stop_during_injection() {
    vector<PlayPacketEvent> events;
    vector<PlayPacketEvent> dispatched;
    const auto dispatcher = make_shared<PlayPacketEventDispatcher>([&dispatched](const PlayPacketEvent& event) {
        dispatched.push_back(event);
    });
    uint64_t send_sequence = 0;
    Fixture fixture(ProxyMode::AgentIntercept, dispatcher);
    fixture.enter_play();
    fixture.server.set_packet_observer([&fixture, &events, &send_sequence](uint64_t, const PlayPacketEvent& event) {
        events.push_back(event);
        if (event.injected) {
            send_sequence = event.sequence;
            fixture.server.stop();
        }
    });
    const auto sent = fixture.server.script_send(1, {0x34, {byte{0}, byte{8}}}, C2S);
    require(!sent && sent.error().contains("closed"), "Stopping during injection publication must reject the send instead of reporting it queued.");
    fixture.context.restart();
    fixture.context.run();
    size_t failures = 0;
    for (const PlayPacketEvent& event : events) {
        if (event.delivery) {
            require(event.delivery->send_sequence == send_sequence && !event.delivery->written, "The rejected injection must retain its own failed receipt.");
            ++failures;
        }
    }
    require(send_sequence != 0 && failures == 1, "A rejected injection must publish exactly one failure receipt.");
    dispatcher->close();
    bool injection_recorded = false;
    bool receipt_recorded = false;
    for (const PlayPacketEvent& event : dispatched) {
        if (event.injected && event.sequence == send_sequence) {
            injection_recorded = true;
        }
        if (event.delivery && event.delivery->send_sequence == send_sequence) {
            require(injection_recorded && !receipt_recorded, "The dispatcher must record the injection before its cancellation receipt exactly once.");
            receipt_recorded = true;
        }
    }
    require(injection_recorded && receipt_recorded, "Observer-triggered closure must retain ordered injection and cancellation events.");
}

void test_nested_injection_order() {
    bool second_queued = false;
    Fixture fixture;
    fixture.enter_play();
    fixture.server.set_packet_observer([&fixture, &second_queued](uint64_t, const PlayPacketEvent& event) {
        if (event.injected && event.original.payload == vector<byte>{byte{0}, byte{6}}) {
            const auto next = fixture.server.script_send(1, {0x34, {byte{0}, byte{7}}}, C2S);
            require(next.has_value(), "An injection observer must be able to queue a following injection.");
            second_queued = true;
        }
    });
    const auto first = fixture.server.script_send(1, {0x34, {byte{0}, byte{6}}}, C2S);
    require(first && second_queued, "Both injections must queue before the event loop resumes.");
    const auto expected_data = joined(framed({0x34, {byte{0}, byte{6}}}, COMPRESSION), framed({0x34, {byte{0}, byte{7}}}, COMPRESSION));
    fixture.expect_upstream(expected_data);
}

void test_observer_stop_during_release() {
    vector<PlayPacketEvent> events;
    Fixture fixture;
    fixture.enter_play();
    fixture.server.interception_command(1, {InterceptionAction::Arm, C2S, 0x34});
    fixture.client_packet(framed({0x34, {byte{0}, byte{5}}}, COMPRESSION));
    fixture.until([&fixture] { return fixture.server.interception_snapshot(1).held.has_value(); });
    const uint64_t held_sequence = fixture.server.interception_snapshot(1).held->sequence;
    fixture.server.set_packet_observer([&fixture, &events](uint64_t, const PlayPacketEvent& event) {
        events.push_back(event);
        if (event.interception && event.interception->action == "forward") {
            fixture.server.stop();
        }
    });
    const string result = fixture.server.interception_command(1, {InterceptionAction::Forward, C2S, 0, held_sequence});
    require(result.contains("closed"), "Stopping during release publication must report failure instead of reporting a queued release.");
    fixture.context.restart();
    fixture.context.run();
    size_t failures = 0;
    for (const PlayPacketEvent& event : events) {
        if (event.delivery) {
            require(event.delivery->held_sequence == held_sequence && !event.delivery->written, "A rejected release must keep its held-packet identity.");
            ++failures;
        }
    }
    require(failures == 1, "A release cancelled by its observer must produce exactly one failed receipt.");
}


void test_protocol_family_streams() {
    for (int32_t version : {5, 47, 316, 340, 754, 758, 759, 760, 761, 763, 764, 765, 766, 767, 768, 771, 772, 773, 774, 775}) {
        Fixture fixture(ProxyMode::AgentIntercept, {}, version);
        fixture.enter_play();
        const auto compression = fixture.server.session_snapshots().front().compression_threshold;
        const auto slot_id = m1tmc::test::play_packet_identifier(version, C2S, "held_item_slot");
        const auto sent = fixture.server.script_send(1, {slot_id, {byte{0}, byte{4}}}, C2S);
        require(sent.has_value(), "Each representative family must permit an explicitly requested packet through the selected live context.");
        fixture.expect_upstream(framed({slot_id, {byte{0}, byte{4}}}, compression));
        const auto opaque = framed({32767, {byte{0xff}, byte{0}}}, compression);
        fixture.server_packet(opaque);
        fixture.expect_client(opaque);
        const auto history = fixture.server.history_snapshot(1, {});
        require(!history.entries.empty() && history.entries.front().context.protocol_version == version && history.entries.front().packet.payload == vector<byte>{byte{0xff}, byte{0}}, "Unknown payloads and capture context must remain unchanged across families.");
    }
}

void test_configuration_restart() {
    for (int32_t version : {764, 766, 772, 775}) {
        Fixture fixture(ProxyMode::AgentIntercept, {}, version);
        fixture.enter_play();
        const auto start_id = m1tmc::test::play_packet_identifier(version, S2C, "start_configuration");
        const auto ack_id = m1tmc::test::play_packet_identifier(version, C2S, "configuration_acknowledged");
        const auto start = framed({start_id, {}}, COMPRESSION);
        const auto ack = framed({ack_id, {}}, COMPRESSION);
        const auto finish = framed({*m1tmc::get_protocol_definition(version)->finish_configuration, {}}, COMPRESSION);
        require(!fixture.server.script_send(1, {ack_id, {}}, C2S), "Injected state changes must not bypass the live transition sequence.");
        fixture.server_packet(start);
        fixture.expect_client(start);
        require(!fixture.server.session_snapshots().front().ready, "Workbench sends must pause while a Configuration restart is pending.");
        const auto configuration = framed({127, {byte{48}}}, COMPRESSION);
        fixture.client_packet(joined(ack, configuration));
        fixture.expect_upstream(joined(ack, configuration));
        require(fixture.server.session_snapshots().front().state == ProtocolState::Configuration, "Acknowledgement and trailing Configuration bytes must switch state exactly once.");
        fixture.server_packet(finish);
        fixture.expect_client(finish);
        const auto slot_id = m1tmc::test::play_packet_identifier(version, C2S, "held_item_slot");
        const auto slot = framed({slot_id, {byte{0}, byte{5}}}, COMPRESSION);
        fixture.client_packet(joined(finish, slot));
        fixture.expect_upstream(joined(finish, slot));
        require(fixture.server.session_snapshots().front().ready, "A completed restart must resume Play workbench operations.");
    }
}

}

int main() {
    test_protocol_family_streams();
    test_configuration_restart();
    test_encrypted_campaign();
    test_raw_relay_bidirectional();
    test_status_passthrough();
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
