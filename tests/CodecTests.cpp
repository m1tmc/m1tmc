#include "codec/MinecraftFrameDecoder.hpp"
#include "codec/MinecraftFrameEncoder.hpp"
#include "codec/VarInt.hpp"

#include <array>
#include <cstddef>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using m1tmc::MinecraftFrameDecoder;
using m1tmc::VarIntError;
using m1tmc::decode_varint;
using m1tmc::encode_varint;
using m1tmc::encode_minecraft_frame;
using std::array;
using std::byte;
using std::runtime_error;
using std::string;
using std::vector;

void require(bool condition, const string& failure_message) {
    if (!condition) {
        throw runtime_error(failure_message);
    }
}

void test_single_byte_varint() {
    const array encoded_data{byte{0x7F}};
    const auto result = decode_varint(encoded_data);

    require(result.has_value(), "Single-byte VarInt should decode successfully.");
    require(result->has_value(), "Single-byte VarInt should be complete.");
    require((**result).value == 127, "Single-byte VarInt should decode to 127.");
    require((**result).encoded_byte_count == 1, "Single-byte VarInt should consume 1 byte.");
}

void test_multi_byte_varint() {
    const array encoded_data{byte{0xAC}, byte{0x02}};
    const auto result = decode_varint(encoded_data);

    require(result.has_value(), "Multi-byte VarInt should decode successfully.");
    require(result->has_value(), "Multi-byte VarInt should be complete.");
    require((**result).value == 300, "Multi-byte VarInt should decode to 300.");
    require((**result).encoded_byte_count == 2, "Multi-byte VarInt should consume 2 bytes.");
}

void test_incomplete_varint() {
    const array encoded_data{byte{0x80}};
    const auto result = decode_varint(encoded_data);

    require(result.has_value(), "Incomplete VarInt should not be treated as malformed.");
    require(!result->has_value(), "Incomplete VarInt should request more data.");
}

void test_malformed_varint() {
    const array encoded_data{byte{0x80}, byte{0x80}, byte{0x80}, byte{0x80}, byte{0x10}};
    const auto result = decode_varint(encoded_data);

    require(!result.has_value(), "Oversized VarInt should fail.");
    require(result.error() == VarIntError::TooLong, "Oversized VarInt should report TooLong.");
}

void test_fragmented_frame() {
    MinecraftFrameDecoder frame_decoder;
    const array first_fragment{byte{0x03}, byte{0x00}};
    const array second_fragment{byte{0x01}, byte{0x02}};

    const auto first_result = frame_decoder.consume(first_fragment);
    require(first_result.has_value(), "First frame fragment should not fail.");
    require(first_result->empty(), "Incomplete frame should not be emitted.");

    const auto second_result = frame_decoder.consume(second_fragment);
    require(second_result.has_value(), "Completed fragmented frame should decode.");
    require(second_result->size() == 1, "Exactly one frame should be emitted.");
    require(second_result->front().packet_data.size() == 3, "Decoded frame should contain 3 bytes.");
    require(second_result->front().packet_data == vector<byte>({byte{0x00}, byte{0x01}, byte{0x02}}), "Decoded frame payload should match the original bytes.");
}

void test_coalesced_frames() {
    MinecraftFrameDecoder frame_decoder;
    const array received_data{byte{0x01}, byte{0x00}, byte{0x02}, byte{0x01}, byte{0x02}};
    const auto result = frame_decoder.consume(received_data);

    require(result.has_value(), "Coalesced frames should decode.");
    require(result->size() == 2, "2 coalesced frames should be emitted separately.");
    require(result->at(0).packet_data == vector<byte>({byte{0x00}}), "First coalesced frame should match.");
    require(result->at(1).packet_data == vector<byte>({byte{0x01}, byte{0x02}}), "Second coalesced frame should match.");
}

void test_varint_encoding() {
    const vector<byte> encoded_data = encode_varint(300);
    require(encoded_data == vector<byte>({byte{0xAC}, byte{0x02}}), "VarInt 300 should encode correctly.");
}

void test_frame_encoding() {
    const array packet_data{byte{0x00}, byte{0x01}, byte{0x02}};
    const auto result = encode_minecraft_frame(packet_data);

    require(result.has_value(), "Minecraft frame should encode successfully.");
    require(*result == vector<byte>({byte{0x03}, byte{0x00}, byte{0x01}, byte{0x02}}), "Minecraft frame should contain its VarInt length prefix.");
}

}

int main() {
    test_single_byte_varint();
    test_multi_byte_varint();
    test_incomplete_varint();
    test_malformed_varint();
    test_fragmented_frame();
    test_coalesced_frames();
    test_varint_encoding();
    test_frame_encoding();
    return 0;
}
