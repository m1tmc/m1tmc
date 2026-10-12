#include "codec/MinecraftCompression.hpp"
#include "codec/VarInt.hpp"

#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using m1tmc::decode_compressed_packet;
using m1tmc::decode_varint;
using m1tmc::encode_compressed_packet;
using m1tmc::MinecraftCompressionError;
using std::byte;
using std::runtime_error;
using std::string;
using std::vector;

void require(bool condition, const string& failure_message) {
    if (!condition) {
        throw runtime_error(failure_message);
    }
}

void test_uncompressed_packet_round_trip() {
    const vector<byte> packet_data{
        byte{0x02},
        byte{0x10},
        byte{0x20},
        byte{0x30}
    };

    const auto encoded_packet = encode_compressed_packet(packet_data, 256);

    require(encoded_packet.has_value(), "Packet below compression threshold should encode.");

    const auto data_length = decode_varint(*encoded_packet);

    require(data_length.has_value(), "Compression data length should decode.");
    require(data_length->has_value(), "Compression data length should be complete.");
    require((**data_length).value == 0, "Packet below threshold should use zero Data Length.");

    const auto decoded_packet = decode_compressed_packet(*encoded_packet, 256);

    require(decoded_packet.has_value(), "Uncompressed packet should decode.");
    require(*decoded_packet == packet_data, "Uncompressed packet should survive round trip.");
}

void test_compressed_packet_round_trip() {
    vector<byte> packet_data(512, byte{0x42});
    packet_data.front() = byte{0x05};

    const auto encoded_packet = encode_compressed_packet(packet_data, 64);

    require(encoded_packet.has_value(), "Packet above compression threshold should encode.");

    const auto data_length = decode_varint(*encoded_packet);

    require(data_length.has_value(), "Compressed Data Length should decode.");
    require(data_length->has_value(), "Compressed Data Length should be complete.");
    require((**data_length).value == 512, "Compressed Data Length should contain the uncompressed size.");

    const auto decoded_packet = decode_compressed_packet(*encoded_packet, 64);

    require(decoded_packet.has_value(), "Compressed packet should decode.");
    require(*decoded_packet == packet_data, "Compressed packet should survive round trip.");
}

void test_packet_at_threshold_is_compressed() {
    const vector<byte> packet_data(16, byte{0x33});

    const auto encoded_packet = encode_compressed_packet(packet_data, 16);

    require(encoded_packet.has_value(), "Packet exactly at threshold should encode.");

    const auto data_length = decode_varint(*encoded_packet);

    require(data_length.has_value() && data_length->has_value(), "Compressed Data Length should decode.");
    require((**data_length).value == 16, "Packet exactly at threshold should be compressed.");
}

void test_reject_compressed_packet_below_threshold() {
    const vector<byte> packet_data(32, byte{0x44});

    const auto encoded_packet = encode_compressed_packet(packet_data, 1);

    require(encoded_packet.has_value(), "Test packet should encode as compressed.");

    const auto decoded_packet = decode_compressed_packet(*encoded_packet, 64);

    require(!decoded_packet.has_value(), "Compressed packet below negotiated threshold should be rejected.");
}

void test_reject_uncompressed_packet_at_threshold() {
    vector<byte> encoded_packet{byte{0x00}};

    for (int byte_index = 0; byte_index < 16; ++byte_index) {
        encoded_packet.push_back(byte{0x55});
    }

    const auto decoded_packet = decode_compressed_packet(encoded_packet, 16);

    require(!decoded_packet.has_value(), "Uncompressed packet at negotiated threshold should be rejected.");
}

void test_reject_invalid_compressed_data() {
    vector<byte> encoded_packet{
        byte{0x20},
        byte{0x01},
        byte{0x02},
        byte{0x03},
        byte{0x04}
    };

    const auto decoded_packet = decode_compressed_packet(encoded_packet, 1);

    require(!decoded_packet.has_value(), "Invalid zlib stream should be rejected.");
}

void test_reject_negative_threshold() {
    const vector<byte> packet_data{byte{0x00}};

    require(!encode_compressed_packet(packet_data, -1).has_value(), "Negative compression threshold should be rejected when encoding.");
    require(!decode_compressed_packet(packet_data, -1).has_value(), "Negative compression threshold should be rejected when decoding.");
}

void test_reject_inexact_zlib_streams() {
    const vector<byte> payload(32, byte{0x42});
    const auto encoded = encode_compressed_packet(payload, 1);
    require(encoded.has_value(), "The fixture must produce a valid compressed packet.");

    for (const byte declared_size : {byte{31}, byte{33}}) {
        vector<byte> wrong_size = *encoded;
        wrong_size.front() = declared_size;
        const auto decoded = decode_compressed_packet(wrong_size, 1);
        require(!decoded && decoded.error() == MinecraftCompressionError::DecompressionFailed,
            "The declared size must match the complete decompressed payload.");
    }

    vector<byte> trailing_data = *encoded;
    trailing_data.push_back(byte{0});
    const auto with_trailing_data = decode_compressed_packet(trailing_data, 1);
    require(!with_trailing_data && with_trailing_data.error() == MinecraftCompressionError::DecompressionFailed,
        "A zlib stream must consume every compressed input byte.");

    vector<byte> truncated_data = *encoded;
    truncated_data.pop_back();
    const auto truncated = decode_compressed_packet(truncated_data, 1);
    require(!truncated && truncated.error() == MinecraftCompressionError::DecompressionFailed,
        "A truncated zlib stream must fail even when it produces all expected payload bytes.");
}

}

int main() {
    test_uncompressed_packet_round_trip();
    test_compressed_packet_round_trip();
    test_packet_at_threshold_is_compressed();
    test_reject_compressed_packet_below_threshold();
    test_reject_uncompressed_packet_at_threshold();
    test_reject_invalid_compressed_data();
    test_reject_negative_threshold();
    test_reject_inexact_zlib_streams();
    return 0;
}
