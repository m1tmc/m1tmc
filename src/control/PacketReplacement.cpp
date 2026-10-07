#include "control/PacketReplacement.hpp"
#include "protocol/StructuredPacketDecoder.hpp"

namespace m1tmc {

using std::expected;
using std::string;
using std::unexpected;

expected<void, string> PacketReplacement::arm(const MinecraftPacket& value, const PacketContext& context, std::uint64_t timeout_ms, Clock::time_point now) {
    if (packet) return unexpected("A script replacement is already armed.");
    if (timeout_ms < 100 || timeout_ms > 10000) return unexpected("Replacement timeout must be 100..10000 milliseconds.");
    if (value.payload.size() > 4096) return unexpected("Script replacements are limited to 4 KiB.");
    const auto encoded = encode_injected_packet(value, context, std::nullopt);
    if (!encoded) return unexpected(encoded.error());
    const auto decoded = decode_packet_structure(value, context);
    if (decoded.status == StructuredDecodeStatus::Malformed) return unexpected("Replacement packet layout is malformed.");
    packet = value;
    selected = context;
    deadline = now + std::chrono::milliseconds(timeout_ms);
    return {};
}

PacketReplacementResult PacketReplacement::offer(const MinecraftPacket& outgoing, const PacketContext& context, std::uint64_t sequence, std::vector<std::byte> frame, std::optional<std::int32_t> compression, Clock::time_point now) {
    PacketReplacementResult result{std::move(frame), {}, {}};
    if (!packet) return result;
    if (now >= deadline) {
        cancel();
        result.completion = unexpected("Replacement timed out; packet forwarded unchanged.");
        return result;
    }
    if (context.protocol_version != selected.protocol_version || context.state != selected.state) {
        cancel();
        result.completion = unexpected("Replacement protocol context changed; packet forwarded unchanged.");
        return result;
    }
    if (context.direction != selected.direction || outgoing.identifier != packet->identifier) return result;
    const auto encoded = encode_injected_packet(*packet, context, compression);
    if (!encoded) result.completion = unexpected("Replacement encoding failed; packet forwarded unchanged: " + encoded.error());
    else {
        result.frame = *encoded;
        result.replacement = *packet;
        result.completion = sequence;
    }
    cancel();
    return result;
}

bool PacketReplacement::active() const { return packet.has_value(); }
void PacketReplacement::cancel() { packet.reset(); }

}
