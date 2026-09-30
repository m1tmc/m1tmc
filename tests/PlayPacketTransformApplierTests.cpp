#include "codec/MinecraftCompression.hpp"
#include "protocol/MinecraftPacket.hpp"
#include "protocol/play/PlayPacketTransformAction.hpp"
#include "protocol/play/PlayPacketTransformApplier.hpp"
#include "protocol/play/PlayPacketTransformApplyError.hpp"
#include "protocol/play/PlayPacketTransformResult.hpp"

#include <cstddef>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using m1tmc::apply_play_packet_transform;
using m1tmc::decode_compressed_packet;
using m1tmc::MinecraftPacket;
using m1tmc::PlayPacketTransformAction;
using m1tmc::PlayPacketTransformApplyError;
using m1tmc::PlayPacketTransformResult;
using std::byte;
using std::nullopt;
using std::runtime_error;
using std::string;
using std::vector;

void require(bool condition, const string& failure_message) {
    if (!condition) {
        throw runtime_error(failure_message);
    }
}

void test_pass_preserves_uncompressed_wire_packet() {
    const vector<byte> wire_packet{byte{0x34}, byte{0x00}, byte{0x05}};
    const auto result = apply_play_packet_transform(wire_packet, PlayPacketTransformResult::pass(), nullopt);

    require(result.has_value(), "Pass application should succeed.");
    require(result->has_value(), "Pass application should produce wire packet data.");
    require(**result == wire_packet, "Pass application should preserve the original wire packet exactly.");
}

void test_pass_preserves_compressed_wire_packet() {
    const vector<byte> wire_packet{byte{0x00}, byte{0x34}, byte{0x00}, byte{0x05}};
    const auto result = apply_play_packet_transform(wire_packet, PlayPacketTransformResult::pass(), 256);

    require(result.has_value(), "Compressed Pass application should succeed.");
    require(result->has_value(), "Compressed Pass application should produce wire packet data.");
    require(**result == wire_packet, "Pass must not recompress an unchanged packet.");
}

void test_drop_produces_no_wire_packet() {
    const vector<byte> wire_packet{byte{0x34}, byte{0x00}, byte{0x05}};
    const auto result = apply_play_packet_transform(wire_packet, PlayPacketTransformResult::drop(), nullopt);

    require(result.has_value(), "Drop application should succeed.");
    require(!result->has_value(), "Drop application should produce no wire packet.");
}

void test_modify_encodes_replacement_packet() {
    const vector<byte> original_wire_packet{byte{0x34}, byte{0x00}, byte{0x05}};
    const MinecraftPacket replacement{0x34, {byte{0x00}, byte{0x00}}};
    const auto result = apply_play_packet_transform(original_wire_packet, PlayPacketTransformResult::modify(replacement), nullopt);

    require(result.has_value(), "Modify application should succeed.");
    require(result->has_value(), "Modify application should produce wire packet data.");
    require(**result == vector<byte>{byte{0x34}, byte{0x00}, byte{0x00}}, "Modify application should encode the replacement packet.");
}

void test_modify_encodes_uncompressed_packet_below_threshold() {
    const vector<byte> original_wire_packet{byte{0x00}, byte{0x34}, byte{0x00}, byte{0x05}};
    const MinecraftPacket replacement{0x34, {byte{0x00}, byte{0x00}}};
    const auto result = apply_play_packet_transform(original_wire_packet, PlayPacketTransformResult::modify(replacement), 256);

    require(result.has_value(), "Below-threshold Modify application should succeed.");
    require(result->has_value(), "Below-threshold Modify application should produce wire packet data.");
    require(**result == vector<byte>{byte{0x00}, byte{0x34}, byte{0x00}, byte{0x00}}, "Below-threshold packet should contain a zero Data Length.");
}

void test_modify_encodes_compressed_packet_at_threshold() {
    const vector<byte> original_wire_packet{byte{0x00}, byte{0x34}, byte{0x00}, byte{0x05}};
    const MinecraftPacket replacement{0x34, {byte{0x00}, byte{0x00}}};
    const auto result = apply_play_packet_transform(original_wire_packet, PlayPacketTransformResult::modify(replacement), 1);

    require(result.has_value(), "Compressed Modify application should succeed.");
    require(result->has_value(), "Compressed Modify application should produce wire packet data.");

    const auto decoded_packet = decode_compressed_packet(**result, 1);
    require(decoded_packet.has_value(), "Reconstructed compressed packet should decode.");
    require(*decoded_packet == vector<byte>{byte{0x34}, byte{0x00}, byte{0x00}}, "Reconstructed compressed packet should contain the replacement packet.");
}

void test_modify_requires_replacement_packet() {
    const vector<byte> wire_packet{byte{0x34}, byte{0x00}, byte{0x05}};
    const PlayPacketTransformResult transform_result{PlayPacketTransformAction::Modify, nullopt};
    const auto result = apply_play_packet_transform(wire_packet, transform_result, nullopt);

    require(!result.has_value(), "Modify without a replacement packet should fail.");
    require(result.error() == PlayPacketTransformApplyError::InvalidTransformResult, "Missing replacement should report InvalidTransformResult.");
}

void test_pass_rejects_replacement_packet() {
    const vector<byte> wire_packet{byte{0x34}, byte{0x00}, byte{0x05}};
    const PlayPacketTransformResult transform_result{PlayPacketTransformAction::Pass, MinecraftPacket{0x34, {}}};
    const auto result = apply_play_packet_transform(wire_packet, transform_result, nullopt);

    require(!result.has_value(), "Pass with a replacement packet should fail.");
    require(result.error() == PlayPacketTransformApplyError::InvalidTransformResult, "Invalid Pass should report InvalidTransformResult.");
}

void test_drop_rejects_replacement_packet() {
    const vector<byte> wire_packet{byte{0x34}, byte{0x00}, byte{0x05}};
    const PlayPacketTransformResult transform_result{PlayPacketTransformAction::Drop, MinecraftPacket{0x34, {}}};
    const auto result = apply_play_packet_transform(wire_packet, transform_result, nullopt);

    require(!result.has_value(), "Drop with a replacement packet should fail.");
    require(result.error() == PlayPacketTransformApplyError::InvalidTransformResult, "Invalid Drop should report InvalidTransformResult.");
}

void test_modify_reports_packet_encoding_failure() {
    const vector<byte> wire_packet{byte{0x34}};
    const MinecraftPacket replacement{-1, {}};
    const auto result = apply_play_packet_transform(wire_packet, PlayPacketTransformResult::modify(replacement), nullopt);

    require(!result.has_value(), "Invalid replacement packet should fail.");
    require(result.error() == PlayPacketTransformApplyError::PacketEncodingFailed, "Invalid packet should report PacketEncodingFailed.");
}

void test_modify_reports_packet_compression_failure() {
    const vector<byte> wire_packet{byte{0x34}};
    const MinecraftPacket replacement{0x34, {byte{0x00}, byte{0x00}}};
    const auto result = apply_play_packet_transform(wire_packet, PlayPacketTransformResult::modify(replacement), -1);

    require(!result.has_value(), "Invalid compression threshold should fail.");
    require(result.error() == PlayPacketTransformApplyError::PacketCompressionFailed, "Invalid compression threshold should report PacketCompressionFailed.");
}

}

int main() {
    test_pass_preserves_uncompressed_wire_packet();
    test_pass_preserves_compressed_wire_packet();
    test_drop_produces_no_wire_packet();
    test_modify_encodes_replacement_packet();
    test_modify_encodes_uncompressed_packet_below_threshold();
    test_modify_encodes_compressed_packet_at_threshold();
    test_modify_requires_replacement_packet();
    test_pass_rejects_replacement_packet();
    test_drop_rejects_replacement_packet();
    test_modify_reports_packet_encoding_failure();
    test_modify_reports_packet_compression_failure();
    return 0;
}
