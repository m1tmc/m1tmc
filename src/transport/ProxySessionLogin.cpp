// SPDX-License-Identifier: MPL-2.0

#include "transport/ProxySession.hpp"

#include "protocol/MinecraftPacketDecoder.hpp"
#include "protocol/ProtocolVersion.hpp"
#include "protocol/login/LoginPacketDecoder.hpp"
#include "platform/SynchronizedOutput.hpp"

#include <cstdint>
#include <iostream>
#include <utility>

namespace m1tmc {

using std::cout;

void ProxySession::inspect_login_frame(const MinecraftFrame& frame, PacketDirection direction) {
    const PacketContext context{client_protocol_version.value_or(-1), ProtocolState::Login, direction};
    auto packet = decode_minecraft_packet(frame.packet_data);

    if (!packet) {
        SynchronizedOutput(cout) << "[ERROR] [Protocol] Login packet identifier could not be decoded.\n";
        handle_inspection_failure();
        return;
    }

    auto event = play_event_source.make_received_event(std::move(*packet), context);
    const auto identifiers = get_login_packet_identifiers(context);
    const bool from_client = direction == PacketDirection::ClientToServer;

    if (identifiers) {
        const auto id = event.original.identifier;
        bool invalid_order;

        if (from_client) {
            invalid_order = (id == identifiers->encryption_response && !encryption_request_received) ||
                            (id == identifiers->acknowledged && !login_success_received);
        } else {
            invalid_order = (id == identifiers->encryption_request && encryption_request_received) ||
                            (id == identifiers->set_compression && set_compression_received) ||
                            (id == identifiers->success && login_success_received);
        }

        if (invalid_order) {
            event.decode_error = PacketValidationError::InvalidPacketData;
        }
    }

    const bool invalid = !identifiers || event.decode_error.has_value();
    publish_event(std::move(event));

    if (invalid) {
        SynchronizedOutput(cout) << "[ERROR] [Protocol] Login packet was malformed, unsupported or out of order.\n";
        handle_inspection_failure();
        return;
    }

    if (from_client) {
        inspect_client_login_frame(frame);
    } else {
        inspect_server_login_frame(frame);
    }
}

void ProxySession::inspect_client_login_frame(const MinecraftFrame& frame) {
    const auto packet_identifier = decode_login_packet_identifier(frame.packet_data);

    if (!packet_identifier) {
        SynchronizedOutput(cout) << "[ERROR] [Protocol] Client -> server Login packet identifier could not be decoded.\n";
        handle_inspection_failure();
        return;
    }

    const auto identifiers = get_login_packet_identifiers({client_protocol_version.value_or(-1), protocol_state, PacketDirection::ClientToServer});

    if (!identifiers) {
        handle_inspection_failure();
        return;
    }

    if (*packet_identifier == identifiers->start) {
        inspect_login_start(frame);
        return;
    }

    if (*packet_identifier == identifiers->encryption_response) {
        inspect_encryption_response(frame);
        return;
    }

    if (*packet_identifier == identifiers->acknowledged) {
        inspect_login_acknowledged(frame);
        return;
    }

    SynchronizedOutput(cout) << "[INFO] [Protocol] Client -> server Login packet: id=" << *packet_identifier << '\n';
}

void ProxySession::inspect_login_start(const MinecraftFrame& frame) {
    const auto login_start = decode_login_start_packet(frame.packet_data, {client_protocol_version.value_or(-1), protocol_state, PacketDirection::ClientToServer});

    if (!login_start) {
        SynchronizedOutput(cout) << "[ERROR] [Protocol] Client -> server Login Start was malformed.\n";
        handle_inspection_failure();
        return;
    }

    if (entity_tracker && login_start->player_uuid) {
        entity_tracker->set_local_profile(login_start->username, *login_start->player_uuid);
    }

    SynchronizedOutput(cout) << "[INFO] [Protocol] Client -> server LOGIN START\n"
                      << "  UUID:     " << (login_start->player_uuid ? "16 bytes" : "absent") << '\n';
}

void ProxySession::inspect_encryption_response(const MinecraftFrame& frame) {
    if (proxy_mode == ProxyMode::OfflineIntercept) {
        SynchronizedOutput(cout) << "[WARN] [Protocol] Unexpected Encryption Response from local client while interception is enabled.\n";
        close_connection();
        return;
    }

    const auto response = decode_encryption_response_packet(frame.packet_data, {client_protocol_version.value_or(-1), protocol_state, PacketDirection::ClientToServer});

    if (!response) {
        SynchronizedOutput(cout) << "[ERROR] [Protocol] Client -> server Encryption Response was malformed.\n";
        handle_inspection_failure();
        return;
    }

    if (!encryption_request_received) {
        SynchronizedOutput(cout) << "[ERROR] [Protocol] Client sent Encryption Response before the server requested encryption.\n";
        handle_inspection_failure();
        return;
    }

    SynchronizedOutput(cout) << "[INFO] [Protocol] Client -> server ENCRYPTION RESPONSE\n"
                      << "  Encrypted shared secret: " << response->encrypted_shared_secret.size() << " bytes\n"
                      << "  Encrypted verify token:  " << response->encrypted_verify_token.size() << " bytes\n";

    wire_encryption_started = true;

    if (proxy_mode == ProxyMode::Relay) {
        disable_frame_inspection();
        SynchronizedOutput(cout) << "[INFO] [Protocol] Relay mode: encryption begins after this packet; "
                          << "subsequent traffic will be relayed without packet inspection.\n";
        return;
    }

    enable_agent_encryption(*response);
}

void ProxySession::enable_agent_encryption(const EncryptionResponsePacket& response) {
    if (!agent_key_store) {
        SynchronizedOutput(cout) << "[ERROR] [Protocol] Agent interception has no AES key store.\n";
        close_connection();
        return;
    }

    const auto fingerprint = fingerprint_agent_secret(response.encrypted_shared_secret);

    if (!fingerprint) {
        SynchronizedOutput(cout) << "[ERROR] [Protocol] Could not fingerprint the login's encrypted secret.\n";
        close_connection();
        return;
    }

    auto agent_key = agent_key_store->take(*fingerprint, play_event_source.identity());

    if (!agent_key) {
        SynchronizedOutput(cout) << "[ERROR] [Protocol] No matching Java-agent key for this login. Check the -javaagent JVM argument and agent socket path in this Minecraft profile, restart Minecraft, then reconnect.\n";
        close_connection(SessionEnd::RegistrationMissing);
        return;
    }

    auto client_decryptor = AesCfb8Cipher::create_decryptor(agent_key->shared_secret);
    auto server_encryptor = AesCfb8Cipher::create_encryptor(agent_key->shared_secret);
    auto server_decryptor = AesCfb8Cipher::create_decryptor(agent_key->shared_secret);
    auto client_encryptor = AesCfb8Cipher::create_encryptor(agent_key->shared_secret);
    agent_key->clear_secret();

    if (!client_decryptor || !server_encryptor || !server_decryptor || !client_encryptor) {
        SynchronizedOutput(cout) << "[ERROR] [Protocol] Agent AES-128-CFB8 cipher initialization failed.\n";
        close_connection();
        return;
    }

    agent_client_decryptor.emplace(std::move(*client_decryptor));
    server_endpoint.encryptor.emplace(std::move(*server_encryptor));
    agent_server_decryptor.emplace(std::move(*server_decryptor));
    client_endpoint.encryptor.emplace(std::move(*client_encryptor));
    agent_encryption_enabled = true;

    SynchronizedOutput(cout) << "[INFO] [Protocol] Agent AES-128-CFB8 transparent re-encryption enabled for JVM PID " << agent_key->process_identifier << ".\n";
}

void ProxySession::inspect_login_acknowledged(const MinecraftFrame& frame) {
    if (!login_success_received) {
        SynchronizedOutput(cout) << "[INFO] [Protocol] Client sent Login Acknowledged before Login Success.\n";
        handle_inspection_failure();
        return;
    }

    if (!decode_login_acknowledged_packet(frame.packet_data, {client_protocol_version.value_or(-1), protocol_state, PacketDirection::ClientToServer})) {
        SynchronizedOutput(cout) << "[ERROR] [Protocol] Client -> server Login Acknowledged was malformed.\n";
        handle_inspection_failure();
        return;
    }

    set_protocol_state(ProtocolState::Configuration);
    SynchronizedOutput(cout) << "[INFO] [Protocol] Client -> server LOGIN ACKNOWLEDGED\n"
                      << "Protocol state: Login -> Configuration\n";
}

void ProxySession::inspect_server_login_frame(const MinecraftFrame& frame) {
    const auto packet_identifier = decode_login_packet_identifier(frame.packet_data);

    if (!packet_identifier) {
        SynchronizedOutput(cout) << "[ERROR] [Protocol] Server -> client Login packet identifier could not be decoded.\n";
        handle_inspection_failure();
        return;
    }

    const auto identifiers = get_login_packet_identifiers({client_protocol_version.value_or(-1), protocol_state, PacketDirection::ServerToClient});

    if (!identifiers) {
        handle_inspection_failure();
        return;
    }

    if (*packet_identifier == identifiers->encryption_request) {
        inspect_encryption_request(frame);
        return;
    }

    if (*packet_identifier == identifiers->set_compression) {
        inspect_set_compression(frame);
        return;
    }

    if (*packet_identifier == identifiers->success) {
        const auto success = decode_login_success_packet(frame.packet_data, {client_protocol_version.value_or(-1), protocol_state, PacketDirection::ServerToClient});

        if (!success || login_success_received) {
            SynchronizedOutput(cout) << "[ERROR] [Protocol] Server -> client Login Success was malformed or repeated.\n";
            handle_inspection_failure();
            return;
        }

        if (entity_tracker) {
            entity_tracker->set_local_profile(success->username, success->player_uuid);
        }

        login_success_received = true;
        SynchronizedOutput(cout) << "[INFO] [Protocol] Server -> client LOGIN SUCCESS\n";

        if (!identifiers->acknowledged) {
            set_protocol_state(ProtocolState::Play);
            SynchronizedOutput(cout) << "[INFO] [Protocol] Protocol state: Login -> Play\n";
        }

        return;
    }
}

void ProxySession::inspect_encryption_request(const MinecraftFrame& frame) {
    if (proxy_mode == ProxyMode::OfflineIntercept) {
        SynchronizedOutput(cout) << "[ERROR] [Protocol] The server requested encryption. Choose Online inspection with the Java agent or Relay.\n";
        close_connection(SessionEnd::EncryptionRequired);
        return;
    }

    const auto request = decode_encryption_request_packet(frame.packet_data, {client_protocol_version.value_or(-1), protocol_state, PacketDirection::ServerToClient});

    if (!request) {
        SynchronizedOutput(cout) << "[ERROR] [Protocol] Server -> client Encryption Request was malformed.\n";
        handle_inspection_failure();
        return;
    }

    if (encryption_request_received) {
        SynchronizedOutput(cout) << "[ERROR] [Protocol] Server sent Encryption Request more than once.\n";
        handle_inspection_failure();
        return;
    }

    encryption_request_received = true;
    SynchronizedOutput(cout) << "[INFO] [Protocol] Server -> client ENCRYPTION REQUEST\n"
                      << "  Server ID:           " << request->server_identifier.size() << " bytes\n"
                      << "  Public key:          " << request->public_key.size() << " bytes\n"
                      << "  Verify token:        " << request->verify_token.size() << " bytes\n"
                      << "  Should authenticate: " << (request->should_authenticate ? "yes" : "no") << '\n';
}

void ProxySession::inspect_set_compression(const MinecraftFrame& frame) {
    if (set_compression_received) {
        SynchronizedOutput(cout) << "[ERROR] [Protocol] Server sent Set Compression more than once.\n";
        handle_inspection_failure();
        return;
    }

    const auto set_compression = decode_set_compression_packet(frame.packet_data, {client_protocol_version.value_or(-1), protocol_state, PacketDirection::ServerToClient});

    if (!set_compression) {
        SynchronizedOutput(cout) << "[ERROR] [Protocol] Server -> client Set Compression was malformed.\n";
        handle_inspection_failure();
        return;
    }

    set_compression_received = true;

    if (set_compression->threshold < 0) {
        compression_threshold.reset();
        SynchronizedOutput(cout) << "[INFO] [Protocol] Server -> client SET COMPRESSION: disabled\n";
        return;
    }

    compression_threshold = set_compression->threshold;
    SynchronizedOutput(cout) << "[INFO] [Protocol] Server -> client SET COMPRESSION\n"
                      << "  Threshold: " << *compression_threshold << " bytes\n";
}

}
