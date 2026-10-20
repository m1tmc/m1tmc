#include "control/PacketReplacement.hpp"
#include "protocol/StructuredPacketDecoder.hpp"

#include <utility>

namespace m1tmc {

using std::byte;
using std::chrono::milliseconds;
using std::expected;
using std::int32_t;
using std::move;
using std::nullopt;
using std::optional;
using std::string;
using std::uint64_t;
using std::unexpected;
using std::vector;

expected<void, string> PacketReplacement::arm(const MinecraftPacket& replacement, const PacketContext& context,
    uint64_t timeout_ms, Clock::time_point now, ReplacementPermission allowed) {
    if (allowed && !allowed->load()) {
        return unexpected("Replacement was cancelled before arming.");
    }
    if (replacement_packet) {
        return unexpected("A script replacement is already armed.");
    }
    if (timeout_ms < MINIMUM_PACKET_REPLACEMENT_TIMEOUT_MS || timeout_ms > MAXIMUM_PACKET_REPLACEMENT_TIMEOUT_MS) {
        return unexpected("Replacement timeout must be 100..10000 milliseconds.");
    }
    if (replacement.payload.size() > MAXIMUM_PAYLOAD_BYTES) {
        return unexpected("Script replacements are limited to 4 KiB.");
    }

    const auto encoded = encode_injected_packet(replacement, context, nullopt);
    if (!encoded) {
        return unexpected(encoded.error());
    }
    const auto decoded = decode_packet_structure(replacement, context);
    if (decoded.status == StructuredDecodeStatus::Malformed) {
        return unexpected("Replacement packet layout is malformed.");
    }

    permission = move(allowed);
    replacement_packet = replacement;
    selected_context = context;
    replacement_deadline = now + milliseconds(timeout_ms);
    return {};
}

PacketReplacementResult PacketReplacement::offer(const MinecraftPacket& outgoing, const PacketContext& context,
    uint64_t sequence, vector<byte> frame, optional<int32_t> compression, Clock::time_point now) {
    PacketReplacementResult result;
    result.frame = move(frame);
    if (!replacement_packet) {
        return result;
    }
    if (permission && !permission->load()) {
        cancel();
        result.completion = unexpected("Replacement cancelled; packet forwarded unchanged.");
        return result;
    }
    if (now >= replacement_deadline) {
        cancel();
        result.completion = unexpected("Replacement timed out; packet forwarded unchanged.");
        return result;
    }
    if (context.protocol_version != selected_context.protocol_version || context.state != selected_context.state) {
        cancel();
        result.completion = unexpected("Replacement protocol context changed; packet forwarded unchanged.");
        return result;
    }
    if (context.direction != selected_context.direction || outgoing.identifier != replacement_packet->identifier) {
        return result;
    }

    const auto encoded = encode_injected_packet(*replacement_packet, context, compression);
    if (!encoded) {
        result.completion = unexpected("Replacement encoding failed; packet forwarded unchanged: " + encoded.error());
    } else if (permission && !permission->load()) {
        result.completion = unexpected("Replacement cancelled; packet forwarded unchanged.");
    } else {
        result.frame = *encoded;
        result.replacement = *replacement_packet;
        result.completion = sequence;
    }
    cancel();
    return result;
}

bool PacketReplacement::active() const {
    return replacement_packet.has_value();
}

PacketReplacement::Clock::time_point PacketReplacement::deadline() const {
    return replacement_deadline;
}

void PacketReplacement::cancel() {
    replacement_packet.reset();
    permission.reset();
}

}
