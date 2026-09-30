#include "protocol/play/PlayPacketTransformApplier.hpp"

#include "codec/MinecraftCompression.hpp"
#include "protocol/MinecraftPacketEncoder.hpp"

#include <cstddef>
#include <expected>
#include <optional>
#include <utility>
#include <vector>

namespace m1tmc {

using std::byte;
using std::expected;
using std::move;
using std::optional;
using std::span;
using std::unexpected;
using std::vector;

expected<optional<vector<byte>>, PlayPacketTransformApplyError> apply_play_packet_transform(span<const byte> original_wire_packet_data, const PlayPacketTransformResult& transform_result, optional<std::int32_t> compression_threshold) {
    if (transform_result.action == PlayPacketTransformAction::Pass) {
        if (transform_result.packet) {
            return unexpected(PlayPacketTransformApplyError::InvalidTransformResult);
        }

        return optional<vector<byte>>{vector<byte>(original_wire_packet_data.begin(), original_wire_packet_data.end())};
    }

    if (transform_result.action == PlayPacketTransformAction::Drop) {
        if (transform_result.packet) {
            return unexpected(PlayPacketTransformApplyError::InvalidTransformResult);
        }

        return optional<vector<byte>>{};
    }

    if (transform_result.action != PlayPacketTransformAction::Modify || !transform_result.packet) {
        return unexpected(PlayPacketTransformApplyError::InvalidTransformResult);
    }

    auto encoded_packet = encode_minecraft_packet(*transform_result.packet);
    if (!encoded_packet) {
        return unexpected(PlayPacketTransformApplyError::PacketEncodingFailed);
    }

    if (!compression_threshold) {
        return optional<vector<byte>>{move(*encoded_packet)};
    }

    auto compressed_packet = encode_compressed_packet(*encoded_packet, *compression_threshold);
    if (!compressed_packet) {
        return unexpected(PlayPacketTransformApplyError::PacketCompressionFailed);
    }

    return optional<vector<byte>>{move(*compressed_packet)};
}

}
