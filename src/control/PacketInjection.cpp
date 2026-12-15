// SPDX-License-Identifier: MPL-2.0

#include "control/PacketInjection.hpp"

#include "codec/MinecraftCompression.hpp"
#include "codec/MinecraftFrameEncoder.hpp"
#include "protocol/MinecraftPacketEncoder.hpp"
#include "protocol/PacketValidation.hpp"
#include "protocol/ProtocolVersion.hpp"

#include <charconv>
#include <utility>

namespace m1tmc {

using std::byte;
using std::errc;
using std::expected;
using std::from_chars;
using std::int32_t;
using std::optional;
using std::string;
using std::string_view;
using std::unexpected;
using std::vector;

namespace {

constexpr std::size_t MAXIMUM_INJECTED_PAYLOAD_BYTES = 1024 * 1024;

}

expected<PacketSelector, string> parse_packet_selector(string_view direction, string_view identifier) {
    if (direction != "c2s" && direction != "s2c") {
        return unexpected("Direction must be c2s or s2c.");
    }

    const bool hexadecimal = identifier.starts_with("0x") || identifier.starts_with("0X");

    if (hexadecimal) {
        identifier.remove_prefix(2);
    }

    if (identifier.empty()) {
        return unexpected("Packet ID is missing.");
    }

    int32_t id = 0;
    const auto parsed = from_chars(identifier.data(), identifier.data() + identifier.size(), id, hexadecimal ? 16 : 10);

    if (parsed.ec != errc{} || parsed.ptr != identifier.data() + identifier.size() || id < 0) {
        return unexpected("Packet ID must be a nonnegative 32-bit integer.");
    }

    const PacketDirection flow = direction == "c2s" ? PacketDirection::ClientToServer : PacketDirection::ServerToClient;

    return PacketSelector{flow, id};
}

expected<vector<byte>, string> encode_injected_packet(const MinecraftPacket& packet, const PacketContext& context, optional<int32_t> compression_threshold) {
    const bool supported_protocol = is_supported_interception_protocol(context.protocol_version);
    const bool valid_direction = context.direction == PacketDirection::ClientToServer || context.direction == PacketDirection::ServerToClient;

    if (context.state != ProtocolState::Play || !supported_protocol || !valid_direction) {
        return unexpected("Custom packet transmission requires a supported Play context.");
    }

    if (packet.identifier < 0 || packet.payload.size() > MAXIMUM_INJECTED_PAYLOAD_BYTES) {
        return unexpected("Invalid packet ID or payload larger than 1 MiB.");
    }

    if (is_play_state_transition_packet(packet.identifier, context)) {
        return unexpected("Protocol state-transition packets must come from the live connection.");
    }

    if (!validate_play_packet(packet, context)) {
        return unexpected("Known packet payload failed validation.");
    }

    auto encoded = encode_minecraft_packet(packet);

    if (!encoded) {
        return unexpected("Packet encoding failed.");
    }

    if (compression_threshold) {
        auto compressed = encode_compressed_packet(*encoded, *compression_threshold);

        if (!compressed) {
            return unexpected("Packet compression failed.");
        }

        *encoded = std::move(*compressed);
    }

    auto frame = encode_minecraft_frame(*encoded);

    if (!frame) {
        return unexpected("Packet framing failed.");
    }

    return std::move(*frame);
}

}
