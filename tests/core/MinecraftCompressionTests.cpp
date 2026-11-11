// SPDX-License-Identifier: MPL-2.0

#include "TestSupport.hpp"
#include "codec/MinecraftCompression.hpp"
#include "codec/MinecraftFrame.hpp"
#include "codec/VarInt.hpp"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using m1tmc::decode_compressed_packet;
using m1tmc::decode_varint;
using m1tmc::encode_compressed_packet;
using m1tmc::encode_varint;
using m1tmc::MAXIMUM_MINECRAFT_PACKET_BYTES;
using m1tmc::MinecraftCompressionError;
using m1tmc::test::require;
using std::byte;
using std::int32_t;
using std::numeric_limits;
using std::string;
using std::vector;

void test_uncompressed_packet_round_trip() {
    const vector<byte> packet_data{byte{0x02}, byte{0x10}, byte{0x20}, byte{0x30}};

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
    vector<byte> encoded_packet{byte{0x20}, byte{0x01}, byte{0x02}, byte{0x03}, byte{0x04}};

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

        require(
            !decoded && decoded.error() == MinecraftCompressionError::DecompressionFailed, "The declared size must match the complete decompressed payload.");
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

void test_bounded_payload_decompression() {
    const vector<byte> raw(512, byte{0x43});
    const auto encoded = encode_compressed_packet(raw, 1);
    require(encoded.has_value(), "The bounded payload fixture must compress.");
    const auto data = std::span(*encoded).subspan(encode_varint(raw.size()).size());
    require(m1tmc::decompress_zlib_payload(data, raw.size(), raw.size()) == raw &&
            m1tmc::decompress_zlib_payload(data, std::nullopt, raw.size()) == raw,
        "Payload decoding must support exact sizes and bounded unknown-size streams.");
    require(!m1tmc::decompress_zlib_payload(data, std::nullopt, raw.size() - 1) &&
            !m1tmc::decompress_zlib_payload(data, raw.size() - 1, raw.size()) &&
            !m1tmc::decompress_zlib_payload(data, raw.size(), raw.size() - 1),
        "Declared and actual output sizes must respect the supplied decompression limit.");
    auto suffix = vector<byte>(data.begin(), data.end());
    suffix.push_back(byte{0});
    require(!m1tmc::decompress_zlib_payload(suffix, std::nullopt, raw.size()) &&
            !m1tmc::decompress_zlib_payload(data.first(data.size() - 1), std::nullopt, raw.size()),
        "Unknown-size payloads must still reject suffix bytes and truncated zlib streams.");
    const vector<byte> empty_zlib{byte{0x78}, byte{0x9c}, byte{3}, byte{0}, byte{0}, byte{0}, byte{0}, byte{1}};
    const auto empty = m1tmc::decompress_zlib_payload(empty_zlib, 0, 0);
    require(empty && empty->empty(), "A complete empty zlib stream must validate without an output allocation.");
}

void test_compression_resource_limits() {
    const int32_t high_threshold = numeric_limits<int32_t>::max();
    const vector<byte> oversized(MAXIMUM_MINECRAFT_PACKET_BYTES + 1, byte{0});
    const auto raw = decode_compressed_packet(oversized, high_threshold);

    require(!raw && raw.error() == MinecraftCompressionError::PacketTooLarge, "A zero Data Length must not bypass the compression-envelope size limit.");

    const auto declared = encode_varint(static_cast<int32_t>(MAXIMUM_MINECRAFT_PACKET_BYTES + 1));
    const auto inflated = decode_compressed_packet(declared, 1);

    require(
        !inflated && inflated.error() == MinecraftCompressionError::PacketTooLarge, "Oversized declared decompression must fail before allocating its output.");

    for (const int32_t threshold : {0, 1, high_threshold}) {
        const auto empty = encode_compressed_packet({}, threshold);

        require(!empty && empty.error() == MinecraftCompressionError::InvalidDataLength, "Empty packets must not produce unusable compression envelopes.");
    }
    const auto missing = decode_compressed_packet(vector<byte>{byte{0}}, high_threshold);

    require(!missing && missing.error() == MinecraftCompressionError::InvalidDataLength, "An uncompressed envelope must contain packet bytes.");

    const vector<byte> maximum(MAXIMUM_MINECRAFT_PACKET_BYTES, byte{0x42});
    const auto oversized_envelope = encode_compressed_packet(maximum, high_threshold);

    require(!oversized_envelope && oversized_envelope.error() == MinecraftCompressionError::PacketTooLarge,
        "An uncompressed encoding must account for its Data Length byte.");

    const auto compressed = encode_compressed_packet(maximum, 1);

    require(compressed.has_value(), "A compressible packet at the decoded-size limit must remain valid.");

    const auto restored = decode_compressed_packet(*compressed, 1);

    require(restored && *restored == maximum, "The exact decompression limit must retain every payload byte.");

    vector<byte> boundary(MAXIMUM_MINECRAFT_PACKET_BYTES - 1, byte{0x42});
    const auto uncompressed = encode_compressed_packet(boundary, high_threshold);

    require(uncompressed && uncompressed->size() == MAXIMUM_MINECRAFT_PACKET_BYTES, "A raw envelope at the wire-size limit must be accepted.");
    require(decode_compressed_packet(*uncompressed, high_threshold) == boundary, "A boundary-sized raw packet must round-trip exactly.");

    std::uint32_t random = 123456;
    for (auto& value : boundary) {
        random ^= random << 13;
        random ^= random >> 17;
        random ^= random << 5;
        value = static_cast<byte>(random & 255);
    }
    const auto expanded = encode_compressed_packet(boundary, 1);

    require(!expanded && expanded.error() == MinecraftCompressionError::PacketTooLarge,
        "Zlib expansion must not emit an envelope larger than the frame-size policy.");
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
    test_bounded_payload_decompression();
    test_compression_resource_limits();
    return 0;
}
