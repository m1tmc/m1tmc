// SPDX-License-Identifier: MPL-2.0

#include "TestSupport.hpp"
#include "codec/VarInt.hpp"
#include "protocol/login/LoginPacketDecoder.hpp"

#include <cstddef>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

constexpr m1tmc::PacketContext C2S{772, m1tmc::ProtocolState::Login, m1tmc::PacketDirection::ClientToServer};
constexpr m1tmc::PacketContext S2C{772, m1tmc::ProtocolState::Login, m1tmc::PacketDirection::ServerToClient};

using m1tmc::decode_encryption_request_packet;
using m1tmc::decode_encryption_response_packet;
using m1tmc::decode_login_start_packet;
using m1tmc::decode_set_compression_packet;
using m1tmc::encode_varint;
using m1tmc::test::require;
using std::byte;
using std::string;
using std::vector;

void append_string(vector<byte>& packet_data, const string& value) {
    const vector<byte> encoded_length = encode_varint(static_cast<std::int32_t>(value.size()));
    packet_data.insert(packet_data.end(), encoded_length.begin(), encoded_length.end());

    for (const char character : value) {
        packet_data.push_back(byte{static_cast<unsigned char>(character)});
    }
}

void append_byte_array(vector<byte>& packet_data, const vector<byte>& value) {
    const vector<byte> encoded_length = encode_varint(static_cast<std::int32_t>(value.size()));
    packet_data.insert(packet_data.end(), encoded_length.begin(), encoded_length.end());
    packet_data.insert(packet_data.end(), value.begin(), value.end());
}

void test_login_start() {
    vector<byte> packet_data{byte{0x00}};
    append_string(packet_data, "Player");

    for (unsigned int byte_value = 0; byte_value < 16; ++byte_value) {
        packet_data.push_back(byte{static_cast<unsigned char>(byte_value)});
    }

    const auto result = decode_login_start_packet(packet_data, C2S);

    require(result.has_value(), "Valid Login Start should decode.");
    require(result->username == "Player", "Login Start username should decode correctly.");
    require(result->player_uuid && result->player_uuid->front() == byte{0x00}, "Login Start UUID should contain the first byte.");
    require(result->player_uuid->back() == byte{0x0F}, "Login Start UUID should contain the last byte.");
}

void test_encryption_request() {
    vector<byte> packet_data{byte{0x01}};
    append_string(packet_data, "");
    append_byte_array(packet_data, {byte{0x01}, byte{0x02}, byte{0x03}});
    append_byte_array(packet_data, {byte{0x04}, byte{0x05}, byte{0x06}, byte{0x07}});
    packet_data.push_back(byte{0x01});

    const auto result = decode_encryption_request_packet(packet_data, S2C);

    require(result.has_value(), "Valid Encryption Request should decode.");
    require(result->server_identifier.empty(), "Encryption Request server identifier should decode.");
    require(result->public_key.size() == 3, "Encryption Request public key should decode.");
    require(result->verify_token.size() == 4, "Encryption Request verify token should decode.");
    require(result->should_authenticate, "Encryption Request authentication flag should decode.");
}

void test_encryption_response() {
    vector<byte> packet_data{byte{0x01}};
    append_byte_array(packet_data, {byte{0x01}, byte{0x02}, byte{0x03}});
    append_byte_array(packet_data, {byte{0x04}, byte{0x05}});

    const auto result = decode_encryption_response_packet(packet_data, C2S);

    require(result.has_value(), "Valid Encryption Response should decode.");
    require(result->encrypted_shared_secret.size() == 3, "Encrypted shared secret should decode.");
    require(result->encrypted_verify_token.size() == 2, "Encrypted verify token should decode.");
}

void test_set_compression() {
    vector<byte> packet_data{byte{0x03}};

    const vector<byte> encoded_threshold = encode_varint(256);
    packet_data.insert(packet_data.end(), encoded_threshold.begin(), encoded_threshold.end());

    const auto result = decode_set_compression_packet(packet_data, S2C);

    require(result.has_value(), "Valid Set Compression should decode.");
    require(result->threshold == 256, "Set Compression threshold should decode correctly.");
}

void test_set_compression_rejects_trailing_data() {
    vector<byte> packet_data{byte{0x03}};

    const vector<byte> encoded_threshold = encode_varint(256);
    packet_data.insert(packet_data.end(), encoded_threshold.begin(), encoded_threshold.end());
    packet_data.push_back(byte{0x00});

    const auto result = decode_set_compression_packet(packet_data, S2C);

    require(!result.has_value(), "Set Compression with trailing data should be rejected.");
}

void test_set_compression_preserves_negative_threshold() {
    vector<byte> packet_data{byte{0x03}};

    const vector<byte> encoded_threshold = encode_varint(-1);
    packet_data.insert(packet_data.end(), encoded_threshold.begin(), encoded_threshold.end());

    const auto result = decode_set_compression_packet(packet_data, S2C);

    require(result.has_value(), "Negative Set Compression threshold should decode as a wire value.");
    require(result->threshold == -1, "Negative Set Compression threshold should be preserved.");
}

void test_context_and_acknowledgement() {
    const std::vector<std::byte> acknowledged{std::byte{3}};

    require(m1tmc::decode_login_acknowledged_packet(acknowledged, C2S).has_value(),
        "A client acknowledgement must validate its version, direction and empty payload.");
    require(m1tmc::decode_login_acknowledged_packet(std::vector<std::byte>{std::byte{0x83}, std::byte{0}}, C2S).has_value(),
        "An otherwise valid VarInt identifier must not assume a single-byte encoding.");

    for (const auto& bytes : std::vector<std::vector<std::byte>>{{}, {std::byte{2}}, {std::byte{3}, std::byte{0}}}) {
        require(!m1tmc::decode_login_acknowledged_packet(bytes, C2S), "Missing, wrong and trailing acknowledgement data must be rejected.");
    }
    for (auto context : {C2S, S2C}) {
        context.protocol_version = m1tmc::test::UNREGISTERED_PROTOCOL;

        require(!m1tmc::decode_login_start_packet({}, context) && !m1tmc::decode_encryption_request_packet({}, context) &&
                !m1tmc::decode_encryption_response_packet({}, context) && !m1tmc::decode_set_compression_packet({}, context) &&
                !m1tmc::decode_login_acknowledged_packet(acknowledged, context),
            "Unknown protocols must not borrow the bundled Login layout.");

        context.protocol_version = 772;
        context.state = m1tmc::ProtocolState::Play;

        require(!m1tmc::decode_login_acknowledged_packet(acknowledged, context), "The same ID in Play must not change the Login state.");
    }

    require(!m1tmc::decode_login_acknowledged_packet(acknowledged, S2C), "Server traffic must not be interpreted as a client acknowledgement.");
}

void test_login_families() {
    vector<byte> username{byte{0}};
    append_string(username, "Player");
    for (int version : {4, 5, 47, 108, 340, 485, 758}) {
        const m1tmc::PacketContext context{version, m1tmc::ProtocolState::Login, m1tmc::PacketDirection::ClientToServer};
        const auto decoded = decode_login_start_packet(username, context);

        require(decoded && decoded->username == "Player" && !decoded->player_uuid, "Older Login Start packets must not require a UUID.");

        auto trailing = username;
        trailing.push_back(byte{0});

        require(!decode_login_start_packet(trailing, context), "A username-only layout must reject trailing data.");
        require(
            !m1tmc::decode_login_acknowledged_packet(vector<byte>{byte{3}}, context), "Pre-Configuration protocols must not accept a Login acknowledgement.");
    }
    auto signature = username;
    signature.push_back(byte{0});

    require(decode_login_start_packet(signature, {759, m1tmc::ProtocolState::Login, m1tmc::PacketDirection::ClientToServer}).has_value(),
        "Protocol 759 has optional signature data without a UUID field.");
    require(!decode_login_start_packet(username, {759, m1tmc::ProtocolState::Login, m1tmc::PacketDirection::ClientToServer}),
        "The signature presence byte must not be skipped.");

    auto optional_uuid = username;
    optional_uuid.push_back(byte{0});
    for (int version : {761, 762, 763}) {
        const auto decoded = decode_login_start_packet(optional_uuid, {version, m1tmc::ProtocolState::Login, m1tmc::PacketDirection::ClientToServer});

        require(decoded && !decoded->player_uuid, "Optional UUID layouts must preserve absence rather than inventing an all-zero profile.");
    }
    auto signed_uuid = signature;
    signed_uuid.push_back(byte{0});

    require(decode_login_start_packet(signed_uuid, {760, m1tmc::ProtocolState::Login, m1tmc::PacketDirection::ClientToServer}).has_value(),
        "Protocol 760 includes both signature and UUID presence bytes.");

    auto signed_profile = username;
    signed_profile.push_back(byte{1});
    m1tmc::test::append_big_endian(signed_profile, 1, 8);
    append_byte_array(signed_profile, {byte{42}});
    append_byte_array(signed_profile, {byte{43}});
    signed_profile.push_back(byte{1});
    signed_profile.resize(signed_profile.size() + 16);

    require(decode_login_start_packet(signed_profile, {760, m1tmc::ProtocolState::Login, m1tmc::PacketDirection::ClientToServer})->player_uuid.has_value(),
        "Present signatures and UUIDs must consume their full encoded fields.");

    auto required_uuid = username;
    required_uuid.resize(required_uuid.size() + 16);
    for (int version : {764, 765, 766, 772, 775, 776, 777}) {
        const m1tmc::PacketContext context{version, m1tmc::ProtocolState::Login, m1tmc::PacketDirection::ClientToServer};

        require(decode_login_start_packet(required_uuid, context)->player_uuid.has_value(),
            "Configuration-era Login Start packets must preserve the required UUID.");
        require(!decode_login_start_packet(optional_uuid, context), "Optional UUID bytes must not be interpreted as a required UUID layout.");
    }
}

void test_encryption_families() {
    const vector<byte> short_request{byte{1}, byte{0}, byte{0}, byte{1}, byte{42}, byte{0}, byte{1}, byte{43}};
    const vector<byte> short_response{byte{1}, byte{0}, byte{1}, byte{44}, byte{0}, byte{1}, byte{45}};

    require(decode_encryption_request_packet(short_request, {5, m1tmc::ProtocolState::Login, m1tmc::PacketDirection::ServerToClient})->should_authenticate,
        "Legacy encryption arrays use short lengths and implicit authentication.");
    require(
        decode_encryption_response_packet(short_response, {5, m1tmc::ProtocolState::Login, m1tmc::PacketDirection::ClientToServer})->encrypted_shared_secret ==
            vector<byte>{byte{44}},
        "Legacy encrypted secrets must retain their exact bytes.");
    require(decode_encryption_request_packet(short_request, {4, m1tmc::ProtocolState::Login, m1tmc::PacketDirection::ServerToClient}).has_value() &&
            decode_encryption_response_packet(short_response, {4, m1tmc::ProtocolState::Login, m1tmc::PacketDirection::ClientToServer}).has_value(),
        "Protocol 4 encryption retains short lengths in both directions.");
    require(!decode_encryption_request_packet(short_request, {47, m1tmc::ProtocolState::Login, m1tmc::PacketDirection::ServerToClient}),
        "Short-length arrays must not be borrowed by a VarInt layout.");

    const vector<byte> request{byte{1}, byte{0}, byte{1}, byte{42}, byte{1}, byte{43}};
    for (int version : {47, 108, 485, 758, 760, 764, 765}) {
        require(decode_encryption_request_packet(request, {version, m1tmc::ProtocolState::Login, m1tmc::PacketDirection::ServerToClient})->should_authenticate,
            "Older VarInt encryption requests omit the authentication flag.");
    }
    auto flagged = request;
    flagged.push_back(byte{0});
    for (int version : {766, 772, 775, 776, 777}) {
        const auto context = m1tmc::PacketContext{version, m1tmc::ProtocolState::Login, m1tmc::PacketDirection::ServerToClient};

        require(!decode_encryption_request_packet(request, context), "Flagged encryption requests must not accept a missing boolean.");
        require(!decode_encryption_request_packet(flagged, context)->should_authenticate, "An explicit false authentication flag must remain false.");
    }
    const vector<byte> token_response{byte{1}, byte{1}, byte{44}, byte{1}, byte{1}, byte{45}};
    auto signed_response = vector<byte>{byte{1}, byte{1}, byte{44}, byte{0}};
    m1tmc::test::append_big_endian(signed_response, 2, 8);
    append_byte_array(signed_response, {byte{46}});
    for (int version : {759, 760}) {
        const m1tmc::PacketContext context{version, m1tmc::ProtocolState::Login, m1tmc::PacketDirection::ClientToServer};

        require(decode_encryption_response_packet(token_response, context)->encrypted_verify_token == vector<byte>{byte{45}},
            "The verify-token branch must consume its discriminator.");

        const auto response = decode_encryption_response_packet(signed_response, context);

        require(response && response->encrypted_shared_secret == vector<byte>{byte{44}} && response->encrypted_verify_token.empty(),
            "The signed branch must preserve the encrypted secret and consume salt/signature data.");

        auto truncated = signed_response;
        truncated.pop_back();

        require(!decode_encryption_response_packet(truncated, context), "A truncated signed response must not enable encryption.");
    }
}

void test_success_families() {
    vector<byte> text_uuid{byte{2}};
    append_string(text_uuid, "00010203-0405-0607-0809-0a0b0c0d0e0f");
    append_string(text_uuid, "Player");
    for (int version : {4, 5, 47, 108, 340, 485}) {
        const auto decoded = m1tmc::decode_login_success_packet(text_uuid, {version, m1tmc::ProtocolState::Login, m1tmc::PacketDirection::ServerToClient});

        require(decoded && decoded->username == "Player" && decoded->player_uuid.front() == byte{0} && decoded->player_uuid.back() == byte{15},
            "Text UUID Login Success must decode a real profile before entering Play.");
    }
    vector<byte> undashed{byte{2}};
    append_string(undashed, "000102030405060708090a0b0c0d0e0f");
    append_string(undashed, "Player");
    require(m1tmc::decode_login_success_packet(undashed, {4, m1tmc::ProtocolState::Login, m1tmc::PacketDirection::ServerToClient}).has_value(),
        "Protocol 4 Login Success accepts the undashed UUID used by that release.");
    vector<byte> binary{byte{2}};
    for (int index = 0; index < 16; ++index) {
        binary.push_back(static_cast<byte>(index));
    }
    append_string(binary, "Player");

    require(m1tmc::decode_login_success_packet(binary, {758, m1tmc::ProtocolState::Login, m1tmc::PacketDirection::ServerToClient}).has_value(),
        "Protocol 758 uses a binary UUID without profile properties.");

    binary.push_back(byte{0});
    for (int version : {759, 760, 763, 764, 765, 772, 775}) {
        const auto context = m1tmc::PacketContext{version, m1tmc::ProtocolState::Login, m1tmc::PacketDirection::ServerToClient};

        require(m1tmc::decode_login_success_packet(binary, context).has_value(), "Modern Login Success must consume its profile-property count.");
        require(!m1tmc::decode_login_success_packet(vector<byte>{byte{2}}, context), "A packet ID alone must not advance the Login state.");
    }
    auto session = binary;
    session.resize(session.size() + 16);
    for (int version : {776, 777}) {
        const m1tmc::PacketContext context{version, m1tmc::ProtocolState::Login, m1tmc::PacketDirection::ServerToClient};
        require(m1tmc::decode_login_success_packet(session, context).has_value() && !m1tmc::decode_login_success_packet(binary, context),
            "26.2 and 26.3 require a complete trailing session UUID before advancing Login.");
        auto truncated = session;
        truncated.pop_back();
        require(!m1tmc::decode_login_success_packet(truncated, context), "Truncated session UUIDs must reject the state transition.");
    }
    require(!m1tmc::decode_login_success_packet(session, S2C), "Older success layouts reject the new session UUID.");
    auto strict = binary;
    strict.push_back(byte{0});
    const auto strict_context = m1tmc::PacketContext{766, m1tmc::ProtocolState::Login, m1tmc::PacketDirection::ServerToClient};

    require(m1tmc::decode_login_success_packet(strict, strict_context).has_value() && !m1tmc::decode_login_success_packet(binary, strict_context),
        "Protocol 766 requires its strict-error-handling boolean.");

    strict.back() = byte{2};

    require(!m1tmc::decode_login_success_packet(strict, strict_context), "An invalid Login Success boolean must be rejected.");

    auto trailing = binary;
    trailing.push_back(byte{0});

    require(!m1tmc::decode_login_success_packet(trailing, S2C), "Protocol 772 must not borrow a removed success boolean from another family.");
}

}

int main() {
    test_login_families();
    test_encryption_families();
    test_success_families();
    test_login_start();
    test_encryption_request();
    test_encryption_response();
    test_set_compression();
    test_set_compression_rejects_trailing_data();
    test_set_compression_preserves_negative_threshold();
    test_context_and_acknowledgement();
    return 0;
}
