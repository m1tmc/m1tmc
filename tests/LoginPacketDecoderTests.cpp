#include "protocol/login/LoginPacketDecoder.hpp"

#include "codec/VarInt.hpp"

#include <cstddef>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using m1tmc::decode_encryption_request_packet;
using m1tmc::decode_encryption_response_packet;
using m1tmc::decode_login_start_packet;
using m1tmc::decode_set_compression_packet;
using m1tmc::encode_varint;
using std::byte;
using std::runtime_error;
using std::string;
using std::vector;

void require(bool condition, const string& failure_message) {
    if (!condition) {
        throw runtime_error(failure_message);
    }
}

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

    const auto result = decode_login_start_packet(packet_data);

    require(result.has_value(), "Valid Login Start should decode.");
    require(result->username == "Player", "Login Start username should decode correctly.");
    require(result->player_uuid.front() == byte{0x00}, "Login Start UUID should contain the first byte.");
    require(result->player_uuid.back() == byte{0x0F}, "Login Start UUID should contain the last byte.");
}

void test_encryption_request() {
    vector<byte> packet_data{byte{0x01}};
    append_string(packet_data, "");
    append_byte_array(packet_data, {byte{0x01}, byte{0x02}, byte{0x03}});
    append_byte_array(packet_data, {byte{0x04}, byte{0x05}, byte{0x06}, byte{0x07}});
    packet_data.push_back(byte{0x01});

    const auto result = decode_encryption_request_packet(packet_data);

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

    const auto result = decode_encryption_response_packet(packet_data);

    require(result.has_value(), "Valid Encryption Response should decode.");
    require(result->encrypted_shared_secret.size() == 3, "Encrypted shared secret should decode.");
    require(result->encrypted_verify_token.size() == 2, "Encrypted verify token should decode.");
}

void test_set_compression() {
    vector<byte> packet_data{byte{0x03}};

    const vector<byte> encoded_threshold = encode_varint(256);
    packet_data.insert(packet_data.end(), encoded_threshold.begin(), encoded_threshold.end());

    const auto result = decode_set_compression_packet(packet_data);

    require(result.has_value(), "Valid Set Compression should decode.");
    require(result->threshold == 256, "Set Compression threshold should decode correctly.");
}

void test_set_compression_rejects_trailing_data() {
    vector<byte> packet_data{byte{0x03}};

    const vector<byte> encoded_threshold = encode_varint(256);
    packet_data.insert(packet_data.end(), encoded_threshold.begin(), encoded_threshold.end());
    packet_data.push_back(byte{0x00});

    const auto result = decode_set_compression_packet(packet_data);

    require(!result.has_value(), "Set Compression with trailing data should be rejected.");
}

void test_set_compression_preserves_negative_threshold() {
    vector<byte> packet_data{byte{0x03}};

    const vector<byte> encoded_threshold = encode_varint(-1);
    packet_data.insert(packet_data.end(), encoded_threshold.begin(), encoded_threshold.end());

    const auto result = decode_set_compression_packet(packet_data);

    require(result.has_value(), "Negative Set Compression threshold should decode as a wire value.");
    require(result->threshold == -1, "Negative Set Compression threshold should be preserved.");
}

}

int main() {
    test_login_start();
    test_encryption_request();
    test_encryption_response();
    test_set_compression();
    test_set_compression_rejects_trailing_data();
    test_set_compression_preserves_negative_threshold();
    return 0;
}
