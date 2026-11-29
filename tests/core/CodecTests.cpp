// SPDX-License-Identifier: MPL-2.0

#include "TestSupport.hpp"
#include "codec/MinecraftFrameDecoder.hpp"
#include "codec/MinecraftFrameEncoder.hpp"
#include "codec/VarInt.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <string>
#include <vector>

namespace {

using m1tmc::decode_varint;
using m1tmc::encode_minecraft_frame;
using m1tmc::encode_varint;
using m1tmc::MAXIMUM_FRAME_BUFFER_BYTES;
using m1tmc::MAXIMUM_MINECRAFT_PACKET_BYTES;
using m1tmc::MINECRAFT_READ_BUFFER_BYTES;
using m1tmc::MinecraftFrameDecodeError;
using m1tmc::MinecraftFrameDecoder;
using m1tmc::MinecraftFrameEncodeError;
using m1tmc::VarIntError;
using m1tmc::test::require;
using std::array;
using std::byte;
using std::int32_t;
using std::numeric_limits;
using std::size_t;
using std::span;
using std::string;
using std::vector;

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

    require(frame_decoder.append(first_fragment).has_value(), "First frame fragment should fit in the decoder buffer.");

    const auto first_result = frame_decoder.next_frame();

    require(first_result.has_value(), "First frame fragment should not fail.");
    require(!first_result->has_value(), "Incomplete frame should not be emitted.");
    require(frame_decoder.append(second_fragment).has_value(), "Second frame fragment should fit in the decoder buffer.");

    const auto second_result = frame_decoder.next_frame();

    require(second_result.has_value(), "Completed fragmented frame should decode.");
    require(second_result->has_value(), "Completed fragmented frame should be emitted.");
    require((**second_result).packet_data.size() == 3, "Decoded frame should contain 3 bytes.");
    require((**second_result).packet_data == vector<byte>({byte{0x00}, byte{0x01}, byte{0x02}}), "Decoded frame payload should match the original bytes.");
}

void test_coalesced_frames() {
    MinecraftFrameDecoder frame_decoder;

    const array received_data{byte{0x01}, byte{0x00}, byte{0x02}, byte{0x01}, byte{0x02}};

    require(frame_decoder.append(received_data).has_value(), "Coalesced frames should fit in the decoder buffer.");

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

void test_signed_varint_boundaries() {
    const vector<int32_t> values{numeric_limits<int32_t>::min(), -1, 0, 127, 128, numeric_limits<int32_t>::max()};
    const vector<vector<byte>> encoded_values{
        {byte{0x80}, byte{0x80}, byte{0x80}, byte{0x80}, byte{0x08}},
        {byte{0xff}, byte{0xff}, byte{0xff}, byte{0xff}, byte{0x0f}},
        {byte{0x00}},
        {byte{0x7f}},
        {byte{0x80}, byte{0x01}},
        {byte{0xff}, byte{0xff}, byte{0xff}, byte{0xff}, byte{0x07}}
    };

    for (size_t index = 0; index < values.size(); ++index) {
        require(encode_varint(values[index]) == encoded_values[index], "Signed VarInt boundaries must have the expected wire bytes.");

        const auto decoded = decode_varint(encoded_values[index]);

        require(decoded && decoded->has_value(), "Every signed VarInt boundary must decode.");
        require((**decoded).value == values[index], "Decoding must preserve all 32 signed bits.");
        require((**decoded).encoded_byte_count == encoded_values[index].size(), "Decoding must consume only the encoded VarInt.");
    }
}

void test_frame_at_every_fragment_boundary() {
    const vector<byte> payload(200, byte{0x42});

    const vector<byte> encoded = encode_minecraft_frame(payload).value();

    for (size_t split = 0; split < encoded.size(); ++split) {
        MinecraftFrameDecoder decoder;

        require(decoder.append(span(encoded).first(split)).has_value(), "The first fragment must fit at every split boundary.");

        const auto incomplete = decoder.next_frame();

        require(incomplete && !incomplete->has_value(), "A partial length prefix or payload must wait for more bytes.");

        require(decoder.append(span(encoded).subspan(split)).has_value(), "The remaining fragment must fit at every split boundary.");

        const auto complete = decoder.next_frame();

        require(complete && complete->has_value(), "Every fragmentation boundary must recover a complete frame.");
        require((**complete).packet_data == payload, "Fragmentation must preserve every payload byte.");
        require(decoder.take_buffered_data().empty(), "A complete frame must consume its bytes exactly once.");
    }
}

void test_invalid_frame_lengths() {
    for (int32_t length : {0, -1, 8 * 1024 * 1024 + 1}) {
        MinecraftFrameDecoder decoder;

        require(decoder.append(encode_varint(length)).has_value(), "Length-prefix bytes must fit before their value is validated.");

        const auto result = decoder.next_frame();

        require(!result, "Invalid frame lengths must fail before a payload is buffered.");

        const auto expected_error = length > 0 ? MinecraftFrameDecodeError::PacketTooLarge : MinecraftFrameDecodeError::InvalidPacketLength;

        require(result.error() == expected_error, "Length validation must preserve its error category.");
    }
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

    require(frame_decoder.append(received_data).has_value(), "The frame and trailing data should fit in the decoder buffer.");

    const auto frame = frame_decoder.next_frame();

    require(frame.has_value() && frame->has_value(), "First frame should decode before buffered data is taken.");
    require((**frame).packet_data == vector<byte>{byte{0x00}}, "Decoded frame should contain only the first packet.");

    const auto trailing_data = frame_decoder.take_buffered_data();

    require(trailing_data == vector<byte>{byte{0xAA}, byte{0xBB}, byte{0xCC}}, "Taking buffered data should preserve all trailing bytes.");

    const auto empty_result = frame_decoder.next_frame();

    require(empty_result.has_value() && !empty_result->has_value(), "Decoder should be empty after buffered data is taken.");
}

void test_frame_resource_limits() {
    MinecraftFrameDecoder decoder;
    const vector<byte> oversized_buffer(MAXIMUM_FRAME_BUFFER_BYTES + 1, byte{0});

    const auto rejected = decoder.append(oversized_buffer);

    require(
        !rejected &&
        rejected.error() == MinecraftFrameDecodeError::BufferLimitReached &&
        decoder.take_buffered_data().empty(),
        "Oversized input must be rejected before any bytes enter the decoder."
    );

    const vector<byte> full_buffer(MAXIMUM_FRAME_BUFFER_BYTES, byte{0x42});

    require(decoder.append(full_buffer).has_value(), "The exact buffer budget must be accepted.");
    require(!decoder.append(array{byte{0}}) && decoder.take_buffered_data() == full_buffer, "A rejected append must retain the buffered bytes exactly.");
    require(decoder.append(array{byte{1}, byte{7}}).has_value(), "The decoder must be reusable after buffered data is taken.");

    decoder.clear();

    const auto cleared = decoder.next_frame();

    require(cleared && !cleared->has_value(), "Clearing must remove both buffered data and cursor state.");

    const auto empty = encode_minecraft_frame({});

    require(!empty && empty.error() == MinecraftFrameEncodeError::InvalidPacketLength, "The encoder must reject zero-length frames that the decoder cannot accept.");

    const vector<byte> oversized_packet(MAXIMUM_MINECRAFT_PACKET_BYTES + 1, byte{0});

    const auto too_large = encode_minecraft_frame(oversized_packet);

    require(!too_large && too_large.error() == MinecraftFrameEncodeError::PacketTooLarge, "Encoding must use the same packet-size policy as decoding.");
}

void test_large_frame_with_coalesced_tail() {
    const vector<byte> payload(MAXIMUM_MINECRAFT_PACKET_BYTES, byte{0x42});

    const auto frame = encode_minecraft_frame(payload);

    require(frame.has_value(), "A packet at the maximum size must still encode.");

    MinecraftFrameDecoder decoder;

    require(decoder.append(span<const byte>(*frame).first(frame->size() - 1)).has_value(), "A maximum-sized fragmented frame must fit.");

    const auto incomplete = decoder.next_frame();

    require(incomplete && !incomplete->has_value(), "The final payload byte must remain required.");

    vector<byte> tail(MINECRAFT_READ_BUFFER_BYTES, byte{0x55});
    tail.front() = byte{0x42};

    require(decoder.append(tail).has_value(), "A read completing a maximum-sized frame may also contain trailing bytes.");

    const auto complete = decoder.next_frame();

    require(complete && complete->has_value() && (**complete).packet_data == payload, "The maximum-sized frame must retain every original byte.");

    require(decoder.take_buffered_data() == vector<byte>(tail.begin() + 1, tail.end()), "Taking buffered data must return only the unread coalesced tail.");
}

void test_coalesced_cursor_and_compaction() {
    MinecraftFrameDecoder decoder;
    vector<byte> frames;

    for (size_t index = 0; index < 65536; ++index) {
        frames.insert(frames.end(), {byte{1}, static_cast<byte>(index & 255)});
    }
    frames.insert(frames.end(), {byte{3}, byte{10}});

    require(decoder.append(frames).has_value(), "A coalesced sequence must fit the decoder budget.");

    for (size_t index = 0; index < 65536; ++index) {
        const auto result = decoder.next_frame();

        require(result && result->has_value() && (**result).packet_data == vector<byte>{static_cast<byte>(index & 255)}, "Cursor-based decoding must preserve coalesced frame order.");
    }

    const auto partial = decoder.next_frame();

    require(partial && !partial->has_value(), "The final partial frame must wait after earlier frames are consumed.");
    require(decoder.append(array{byte{11}, byte{12}, byte{1}, byte{13}}).has_value(), "Compaction must retain an unread partial frame before appending.");

    const auto completed = decoder.next_frame();
    const auto following = decoder.next_frame();

    require(completed && completed->has_value() && (**completed).packet_data == vector<byte>{byte{10}, byte{11}, byte{12}}, "Compaction must preserve every partial-frame byte.");

    require(
        following &&
        following->has_value() &&
        (**following).packet_data == vector<byte>{byte{13}} &&
        decoder.take_buffered_data().empty(),
        "The following frame must be decoded once and leave no stale data."
    );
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
    test_signed_varint_boundaries();
    test_frame_at_every_fragment_boundary();
    test_invalid_frame_lengths();
    test_frame_encoding();
    test_take_buffered_frame_data();
    test_frame_resource_limits();
    test_large_frame_with_coalesced_tail();
    test_coalesced_cursor_and_compaction();

    return 0;
}
