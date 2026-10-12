#include "transport/ProxySession.hpp"

#include "protocol/login/LoginPacketDecoder.hpp"

#include <cstdint>
#include <iostream>
#include <syncstream>
#include <utility>

namespace m1tmc {

using std::cout;
using std::int32_t;
using std::move;
using std::osyncstream;

namespace {

constexpr int32_t LOGIN_START_PACKET_IDENTIFIER = 0x00;
constexpr int32_t LOGIN_ENCRYPTION_PACKET_IDENTIFIER = 0x01;
constexpr int32_t LOGIN_SUCCESS_PACKET_IDENTIFIER = 0x02;
constexpr int32_t LOGIN_ACKNOWLEDGED_PACKET_IDENTIFIER = 0x03;
constexpr int32_t SET_COMPRESSION_PACKET_IDENTIFIER = 0x03;

}

void ProxySession::inspect_client_login_frame(const MinecraftFrame& frame) {
    const auto packet_identifier = decode_login_packet_identifier(frame.packet_data);
    if (!packet_identifier) {
        osyncstream(cout) << "Client -> server Login packet identifier could not be decoded.\n";
        handle_inspection_failure();
        return;
    }

    switch (*packet_identifier) {
        case LOGIN_START_PACKET_IDENTIFIER:
            inspect_login_start(frame);
            return;
        case LOGIN_ENCRYPTION_PACKET_IDENTIFIER:
            inspect_encryption_response(frame);
            return;
        case LOGIN_ACKNOWLEDGED_PACKET_IDENTIFIER:
            inspect_login_acknowledged(frame);
            return;
        default:
            osyncstream(cout) << "Client -> server Login packet: id=" << *packet_identifier << '\n';
            return;
    }
}

void ProxySession::inspect_login_start(const MinecraftFrame& frame) {
    const auto login_start = decode_login_start_packet(frame.packet_data);
    if (!login_start) {
        osyncstream(cout) << "Client -> server Login Start was malformed.\n";
        handle_inspection_failure();
        return;
    }

    if (entity_tracker) {
        entity_tracker->set_local_profile(login_start->username, login_start->player_uuid);
    }

    osyncstream(cout)
        << "Client -> server LOGIN START\n"
        << "  Username: " << login_start->username << '\n'
        << "  UUID:     16 bytes\n";
}

void ProxySession::inspect_encryption_response(const MinecraftFrame& frame) {
    if (proxy_mode == ProxyMode::OfflineIntercept) {
        osyncstream(cout) << "Unexpected Encryption Response from local client while interception is enabled.\n";
        close_connection();
        return;
    }

    const auto response = decode_encryption_response_packet(frame.packet_data);
    if (!response) {
        osyncstream(cout) << "Client -> server Encryption Response was malformed.\n";
        handle_inspection_failure();
        return;
    }
    if (!encryption_request_received) {
        osyncstream(cout) << "Client sent Encryption Response before the server requested encryption.\n";
        handle_inspection_failure();
        return;
    }

    osyncstream(cout)
        << "Client -> server ENCRYPTION RESPONSE\n"
        << "  Encrypted shared secret: " << response->encrypted_shared_secret.size() << " bytes\n"
        << "  Encrypted verify token:  " << response->encrypted_verify_token.size() << " bytes\n";

    if (proxy_mode == ProxyMode::Relay) {
        client_frame_inspection_enabled = false;
        server_frame_inspection_enabled = false;
        osyncstream(cout)
            << "Relay mode: encryption begins after this packet; "
            << "subsequent traffic will be relayed without packet inspection.\n";
        return;
    }

    enable_agent_encryption(*response);
}

void ProxySession::enable_agent_encryption(const EncryptionResponsePacket& response) {
    if (!agent_key_store) {
        osyncstream(cout) << "Agent interception has no AES key store.\n";
        close_connection();
        return;
    }

    const auto fingerprint = fingerprint_agent_secret(response.encrypted_shared_secret);
    if (!fingerprint) {
        osyncstream(cout) << "Could not fingerprint the login's encrypted secret.\n";
        close_connection();
        return;
    }

    const auto agent_key = agent_key_store->take(*fingerprint);
    if (!agent_key) {
        osyncstream(cout) << "No matching agent secret for this login. Check that the M1K2 Java agent is loaded and connected to this proxy.\n";
        close_connection();
        return;
    }

    auto client_decryptor = AesCfb8Cipher::create_decryptor(agent_key->shared_secret);
    auto server_encryptor = AesCfb8Cipher::create_encryptor(agent_key->shared_secret);
    auto server_decryptor = AesCfb8Cipher::create_decryptor(agent_key->shared_secret);
    auto client_encryptor = AesCfb8Cipher::create_encryptor(agent_key->shared_secret);
    if (!client_decryptor || !server_encryptor || !server_decryptor || !client_encryptor) {
        osyncstream(cout) << "Agent AES-128-CFB8 cipher initialization failed.\n";
        close_connection();
        return;
    }

    agent_client_decryptor.emplace(move(*client_decryptor));
    agent_server_encryptor.emplace(move(*server_encryptor));
    agent_server_decryptor.emplace(move(*server_decryptor));
    agent_client_encryptor.emplace(move(*client_encryptor));
    agent_encryption_enabled = true;

    osyncstream(cout)
        << "Agent AES-128-CFB8 transparent re-encryption enabled for JVM PID "
        << agent_key->process_identifier << ".\n";
}

void ProxySession::inspect_login_acknowledged(const MinecraftFrame& frame) {
    if (!login_success_received) {
        osyncstream(cout) << "Client sent Login Acknowledged before Login Success.\n";
        handle_inspection_failure();
        return;
    }
    if (frame.packet_data.size() != 1) {
        osyncstream(cout) << "Client -> server Login Acknowledged was malformed.\n";
        handle_inspection_failure();
        return;
    }

    protocol_state = ProtocolState::Configuration;
    osyncstream(cout)
        << "Client -> server LOGIN ACKNOWLEDGED\n"
        << "Protocol state: Login -> Configuration\n";
}

void ProxySession::inspect_server_login_frame(const MinecraftFrame& frame) {
    const auto packet_identifier = decode_login_packet_identifier(frame.packet_data);
    if (!packet_identifier) {
        osyncstream(cout) << "Server -> client Login packet identifier could not be decoded.\n";
        handle_inspection_failure();
        return;
    }

    switch (*packet_identifier) {
        case LOGIN_ENCRYPTION_PACKET_IDENTIFIER:
            inspect_encryption_request(frame);
            return;
        case SET_COMPRESSION_PACKET_IDENTIFIER:
            inspect_set_compression(frame);
            return;
        case LOGIN_SUCCESS_PACKET_IDENTIFIER:
            login_success_received = true;
            osyncstream(cout) << "Server -> client LOGIN SUCCESS\n";
            return;
        default:
            return;
    }
}

void ProxySession::inspect_encryption_request(const MinecraftFrame& frame) {
    if (proxy_mode == ProxyMode::OfflineIntercept) {
        osyncstream(cout) << "Offline interception cannot continue because the server requested online-mode encryption.\n";
        close_connection();
        return;
    }

    const auto request = decode_encryption_request_packet(frame.packet_data);
    if (!request) {
        osyncstream(cout) << "Server -> client Encryption Request was malformed.\n";
        handle_inspection_failure();
        return;
    }
    if (encryption_request_received) {
        osyncstream(cout) << "Server sent Encryption Request more than once.\n";
        handle_inspection_failure();
        return;
    }

    encryption_request_received = true;
    osyncstream(cout)
        << "Server -> client ENCRYPTION REQUEST\n"
        << "  Server ID:           \"" << request->server_identifier << "\"\n"
        << "  Public key:          " << request->public_key.size() << " bytes\n"
        << "  Verify token:        " << request->verify_token.size() << " bytes\n"
        << "  Should authenticate: " << (request->should_authenticate ? "yes" : "no") << '\n';
}

void ProxySession::inspect_set_compression(const MinecraftFrame& frame) {
    if (set_compression_received) {
        osyncstream(cout) << "Server sent Set Compression more than once.\n";
        handle_inspection_failure();
        return;
    }

    const auto set_compression = decode_set_compression_packet(frame.packet_data);
    if (!set_compression) {
        osyncstream(cout) << "Server -> client Set Compression was malformed.\n";
        handle_inspection_failure();
        return;
    }

    set_compression_received = true;
    if (set_compression->threshold < 0) {
        compression_threshold.reset();
        osyncstream(cout) << "Server -> client SET COMPRESSION: disabled\n";
        return;
    }

    compression_threshold = set_compression->threshold;
    osyncstream(cout)
        << "Server -> client SET COMPRESSION\n"
        << "  Threshold: " << *compression_threshold << " bytes\n";
}

}
