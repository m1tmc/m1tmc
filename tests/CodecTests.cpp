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
    frame_decoder.append(first_fragment);
    const auto first_result = frame_decoder.next_frame();
    require(first_result.has_value(), "First frame fragment should not fail.");
    require(!first_result->has_value(), "Incomplete frame should not be emitted.");
    frame_decoder.append(second_fragment);
    const auto second_result = frame_decoder.next_frame();
    require(second_result.has_value(), "Completed fragmented frame should decode.");
    require(second_result->has_value(), "Completed fragmented frame should be emitted.");
    require((**second_result).packet_data.size() == 3, "Decoded frame should contain 3 bytes.");
    require((**second_result).packet_data == vector<byte>({byte{0x00}, byte{0x01}, byte{0x02}}), "Decoded frame payload should match the original bytes.");
}

void test_coalesced_frames() {
    MinecraftFrameDecoder frame_decoder;

    const array received_data{byte{0x01}, byte{0x00}, byte{0x02}, byte{0x01}, byte{0x02}};
    frame_decoder.append(received_data);

    const auto first_result = frame_decoder.next_frame();
    const auto second_result = frame_decoder.next_frame();
    const auto third_result = frame_decoder.next_frame();

    require(first_result.has_value() && first_result->has_value(), "First coalesced frame should decode.");
    require(second_result.has_value() && second_result->has_value(), "Second coalesced frame should decode.");
    require(third_result.has_value() && !third_result->has_value(), "No third frame should be emitted.");

    require((**first_result).packet_data == vector<byte>({byte{0x00}}), "First coalesced frame should match.");
    require((**second_result).packet_data == vector<byte>({byte{0x01}, byte{0x02}}), "Second coalesced frame should match.");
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

void test_take_buffered_frame_data() {
    MinecraftFrameDecoder frame_decoder;
    const array received_data{byte{0x01}, byte{0x00}, byte{0xAA}, byte{0xBB}, byte{0xCC}};
    frame_decoder.append(received_data);

    const auto frame = frame_decoder.next_frame();
    require(frame.has_value() && frame->has_value(), "First frame should decode before buffered data is taken.");
    require((**frame).packet_data == vector<byte>{byte{0x00}}, "Decoded frame should contain only the first packet.");

    const auto trailing_data = frame_decoder.take_buffered_data();
    require(trailing_data == vector<byte>{byte{0xAA}, byte{0xBB}, byte{0xCC}}, "Taking buffered data should preserve all trailing bytes.");

    const auto empty_result = frame_decoder.next_frame();
    require(empty_result.has_value() && !empty_result->has_value(), "Decoder should be empty after buffered data is taken.");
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
    test_take_buffered_frame_data();
    return 0;
}
