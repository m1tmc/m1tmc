// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "TestSupport.hpp"
#include "codec/MinecraftCompression.hpp"
#include "codec/MinecraftFrameEncoder.hpp"
#include "crypto/Crypto.hpp"
#include "protocol/HandshakePacketEncoder.hpp"
#include "protocol/MinecraftPacketEncoder.hpp"
#include "protocol/ProtocolVersion.hpp"
#include "transport/ProxyServer.hpp"

#include <boost/asio/read.hpp>
#include <boost/asio/write.hpp>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <source_location>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace m1tmc::test::proxy {

using boost::asio::async_read;
using boost::asio::buffer;
using boost::asio::io_context;
using boost::asio::write;
using boost::asio::ip::address_v4;
using boost::asio::ip::tcp;
using boost::system::error_code;
using m1tmc::AesCfb8Cipher;
using m1tmc::AgentKeyStore;
using m1tmc::encode_compressed_packet;
using m1tmc::encode_handshake_packet;
using m1tmc::encode_minecraft_frame;
using m1tmc::encode_minecraft_packet;
using m1tmc::encode_varint;
using m1tmc::fingerprint_agent_secret;
using m1tmc::HandshakeIntent;
using m1tmc::MinecraftPacket;
using m1tmc::MinecraftSharedSecret;
using m1tmc::PacketDirection;
using m1tmc::PlayPacketEventDispatcher;
using m1tmc::ProtocolState;
using m1tmc::ProxyMode;
using m1tmc::ProxyServer;
using m1tmc::ProxyTimeouts;
using m1tmc::test::require;
using std::byte;
using std::equal;
using std::function;
using std::int32_t;
using std::make_shared;
using std::nullopt;
using std::optional;
using std::shared_ptr;
using std::size_t;
using std::span;
using std::uint64_t;
using std::vector;
using std::chrono::milliseconds;
using std::chrono::steady_clock;

inline constexpr MinecraftSharedSecret SECRET{byte{1}, byte{2}, byte{3}, byte{4}};
inline constexpr int32_t COMPRESSION = 8;
inline constexpr PacketDirection C2S = PacketDirection::ClientToServer;
inline constexpr PacketDirection S2C = PacketDirection::ServerToClient;

inline vector<byte> joined(span<const byte> first, span<const byte> second) {
    vector<byte> result(first.begin(), first.end());
    result.insert(result.end(), second.begin(), second.end());

    return result;
}

inline vector<byte> framed(const MinecraftPacket& packet, optional<int32_t> compression = nullopt) {
    auto data = encode_minecraft_packet(packet);

    require(data.has_value(), "Fixture packet must encode.");

    if (compression) {
        auto compressed = encode_compressed_packet(*data, *compression);

        require(compressed.has_value(), "Fixture packet must compress.");

        data = std::move(*compressed);
    }

    auto frame = encode_minecraft_frame(*data);

    require(frame.has_value(), "Fixture packet must frame.");

    return std::move(*frame);
}

inline vector<byte> encrypted(AesCfb8Cipher& cipher, span<const byte> data) {
    auto output = cipher.process(data);

    require(output.has_value(), "Fixture encryption/decryption must succeed.");

    return std::move(*output);
}

struct Network {
    io_context context;
    tcp::acceptor upstream{context, {address_v4::loopback(), 0}};
    shared_ptr<AgentKeyStore> keys = make_shared<AgentKeyStore>();
    ProxyServer server;

    Network(ProxyMode mode, shared_ptr<PlayPacketEventDispatcher> events, ProxyTimeouts timeouts)
        : server(context, {address_v4::loopback(), 0}, {"127.0.0.1", upstream.local_endpoint().port(), upstream.local_endpoint()}, mode, std::move(events), keys, timeouts) {
        server.enable_history();
        server.start();
    }

    ~Network() {
        server.stop();
    }
};

struct Fixture {
    shared_ptr<Network> network;
    int32_t protocol_version;
    MinecraftSharedSecret shared_secret;
    byte ciphertext_byte;
    uint64_t session_number = 0;
    io_context& context;
    tcp::acceptor& upstream;
    shared_ptr<AgentKeyStore> keys;
    ProxyServer& server;
    tcp::socket client;
    tcp::socket peer;
    AesCfb8Cipher client_encryptor;
    AesCfb8Cipher peer_decryptor;
    AesCfb8Cipher peer_encryptor;
    AesCfb8Cipher client_decryptor;
    std::source_location scenario;

    Fixture(ProxyMode mode = ProxyMode::AgentIntercept, shared_ptr<PlayPacketEventDispatcher> events = {}, int32_t version = 772, ProxyTimeouts timeouts = {}, std::source_location scenario = std::source_location::current())
        : Fixture(make_shared<Network>(mode, std::move(events), timeouts), version, SECRET, byte{44}, scenario) {}

    Fixture(shared_ptr<Network> network, int32_t version, MinecraftSharedSecret secret, byte ciphertext_byte, std::source_location scenario = std::source_location::current())
        : network(std::move(network)),
          protocol_version(version),
          shared_secret(secret),
          ciphertext_byte(ciphertext_byte),
          context(this->network->context),
          upstream(this->network->upstream),
          keys(this->network->keys),
          server(this->network->server),
          client(context),
          peer(context),
          client_encryptor(AesCfb8Cipher::create_encryptor(secret).value()),
          peer_decryptor(AesCfb8Cipher::create_decryptor(secret).value()),
          peer_encryptor(AesCfb8Cipher::create_encryptor(secret).value()),
          client_decryptor(AesCfb8Cipher::create_decryptor(secret).value()),
          scenario(scenario) {
        bool connected = false;
        upstream.async_accept(peer, [&](const error_code& error) {
            require(!error, "Fixture upstream must accept the proxy.");

            connected = true;
        });
        client.connect(server.listen_endpoint());
        until([&] { return connected; });
        session_number = server.session_snapshots().back().number;
    }

    ~Fixture() {
        if (network.use_count() == 1) {
            server.stop();
        }

        error_code ignored;
        client.close(ignored);
        peer.close(ignored);
    }

    void enter_play(optional<int32_t> selected_compression = COMPRESSION) {
        begin_encryption();

        const auto definition = m1tmc::get_protocol_definition(protocol_version);
        optional<int32_t> compression;
        vector<byte> server_data;

        if (definition->login.set_compression && selected_compression) {
            server_data = framed({*definition->login.set_compression, encode_varint(*selected_compression)});

            if (*selected_compression >= 0) {
                compression = selected_compression;
            }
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

        const auto snapshots = server.session_snapshots();
        const auto snapshot = std::ranges::find(snapshots, session_number, &m1tmc::SessionSnapshot::number);

        require(
            snapshot != snapshots.end() &&
            snapshot->state == ProtocolState::Play &&
            snapshot->ready &&
            snapshot->compression_threshold == compression &&
            snapshot->protocol == protocol_version,
            "Encryption, compression and family-specific transitions must reach the selected Play session."
        );
    }

    void until(const function<bool()>& ready) {
        const auto deadline = steady_clock::now() + milliseconds(2000);

        context.restart();
        while (!ready() && context.run_one_until(deadline)) {
            context.poll();
        }

        require(ready(), "Proxy stream operation did not complete.", scenario);
    }

    vector<byte> receive(tcp::socket& socket, size_t count) {
        vector<byte> data(count);
        bool complete = false;
        async_read(socket, buffer(data), [&](const error_code& error, size_t size) {
            require(!error && size == count, "Proxy must forward the complete expected byte stream. Received " + std::to_string(size) + " of " + std::to_string(count) + " bytes. " + error.message(), scenario);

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

    void expect_upstream(span<const byte> plaintext, std::source_location location = std::source_location::current()) {
        expect_plaintext(peer, peer_decryptor, plaintext, "Upstream", location);
    }

    void expect_client(span<const byte> plaintext, std::source_location location = std::source_location::current()) {
        expect_plaintext(client, client_decryptor, plaintext, "Client", location);
    }

    void expect_plaintext(tcp::socket& socket, AesCfb8Cipher& decryptor, span<const byte> plaintext, std::string_view destination, std::source_location location) {
        const auto actual = encrypted(decryptor, receive(socket, plaintext.size()));

        require(actual.size() == plaintext.size(), "Decryption must preserve the expected plaintext size.", location);

        const auto mismatch = std::mismatch(plaintext.begin(), plaintext.end(), actual.begin(), actual.end());

        if (mismatch.first != plaintext.end()) {
            const auto offset = static_cast<size_t>(mismatch.first - plaintext.begin());

            require(false,
                std::string(destination) + " plaintext mismatch in " + scenario.function_name() + " at byte " + std::to_string(offset) +
                    " of " + std::to_string(plaintext.size()) + ": expected " + std::to_string(std::to_integer<unsigned>(*mismatch.first)) +
                    ", received " + std::to_string(std::to_integer<unsigned>(*mismatch.second)) +
                    ". Frame boundaries, bytes and ordering must be preserved.",
                location);
        }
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

        const auto login = framed({0, std::move(login_payload)});
        write(client, buffer(joined(span<const byte>(frame).subspan(1), login)));

        require(receive(peer, expected.size() + login.size()) == joined(expected, login),
            "Fragmented handshake and trailing Login Start must be rewritten and forwarded once.");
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

        const auto request = framed({1, std::move(request_payload)});
        write(peer, buffer(request));

        require(receive(client, request.size()) == request, "Encryption Request must remain unchanged.");

        const vector<byte> encrypted_secret{ciphertext_byte};
        const auto fingerprint = fingerprint_agent_secret(encrypted_secret);

        require(fingerprint && keys->store({1, *fingerprint, shared_secret}), "The fixture must register exactly one matching agent secret.");

        vector<byte> response_payload;

        if (layout.short_byte_arrays) {
            response_payload = {byte{0}, byte{1}, ciphertext_byte, byte{0}, byte{1}, byte{45}};
        } else {
            response_payload = {byte{1}, ciphertext_byte};

            if (layout.signed_encryption_response) {
                response_payload.push_back(byte{1});
            }

            response_payload.insert(response_payload.end(), {byte{1}, byte{45}});
        }

        const auto response = framed({1, std::move(response_payload)});
        const auto trailing = framed({127, {byte{46}}});
        write(client, buffer(joined(response, encrypted(client_encryptor, trailing))));
        const auto forwarded = receive(peer, response.size() + trailing.size());

        require(equal(response.begin(), response.end(), forwarded.begin()), "Encryption Response must retain its plaintext prefix.");
        require(encrypted(peer_decryptor, span<const byte>(forwarded).subspan(response.size())) == trailing,
            "Coalesced encrypted trailing bytes must be consumed and forwarded once.");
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

        if (layout.success_session_id) {
            payload.resize(payload.size() + 16);
        }

        return payload;
    }
};

}
