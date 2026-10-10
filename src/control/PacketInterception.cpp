#include "control/PacketInterception.hpp"
#include "control/PacketInjection.hpp"
#include "protocol/PacketFieldEditor.hpp"

#include <utility>

namespace m1tmc {

using std::byte;
using std::expected;
using std::move;
using std::size_t;
using std::string;
using std::unexpected;
using std::vector;

PacketInterception::PacketInterception(size_t maximum_frames, size_t maximum_bytes) : maximum_frames(maximum_frames), maximum_bytes(maximum_bytes) {}

expected<void, string> PacketInterception::arm(PacketDirection direction, std::int32_t identifier, std::chrono::milliseconds value) {
    if (held) return unexpected("A packet is already held; forward, drop, or disable interception first.");
    if (identifier < 0 || (direction != PacketDirection::ClientToServer && direction != PacketDirection::ServerToClient)) return unexpected("Invalid interception direction or packet ID.");
    if (value.count() < 100 || value.count() > 30000) return unexpected("Interception timeout must be 100..30000 milliseconds.");
    selected_direction = direction;
    selected_identifier = identifier;
    timeout = value;
    enabled = true;
    return {};
}

InterceptionResult PacketInterception::offer(const MinecraftPacket& packet, const PacketContext& context, std::uint64_t sequence, vector<byte> frame, Clock::time_point now) {
    if (context.direction != selected_direction) return {InterceptionStep::Pass, move(frame)};
    if (expired(now)) {
        auto output = disable();
        output.insert(output.end(), frame.begin(), frame.end());
        return {InterceptionStep::TimeoutForward, move(output)};
    }
    if (!held && (!enabled || packet.identifier != selected_identifier)) return {InterceptionStep::Pass, move(frame)};
    if (frames.size() >= maximum_frames || frame.size() > maximum_bytes - bytes || (!held && packet.payload.size() > 65536)) {
        auto output = disable();
        output.insert(output.end(), frame.begin(), frame.end());
        return {InterceptionStep::OverflowForward, move(output)};
    }
    const bool first = !held;
    if (first) {
        held = PacketHistoryEntry{sequence, context, packet, false};
        expires = now + timeout;
        enabled = false;
    }
    bytes += frame.size();
    frames.push_back(move(frame));
    return {first ? InterceptionStep::Held : InterceptionStep::Buffered, {}};
}

vector<byte> PacketInterception::drain(bool drop) {
    vector<byte> output;
    output.reserve(bytes);
    for (size_t index = 0; index < frames.size(); ++index) {
        if (drop && index == 0) continue;
        output.insert(output.end(), frames[index].begin(), frames[index].end());
    }
    clear();
    return output;
}

expected<vector<byte>, string> PacketInterception::release(std::uint64_t sequence, bool drop) {
    if (!held || held->sequence != sequence) return unexpected("Held sequence no longer matches; select the current held packet again.");
    return drain(drop);
}

expected<void, string> PacketInterception::edit(std::uint64_t sequence, const vector<byte>& payload) {
    if (!held || held->sequence != sequence) return unexpected("Held sequence no longer matches; select the current held packet again.");
    if (payload.size() > 65536) return unexpected("Held edits are limited to 64 KiB.");
    MinecraftPacket replacement{held->packet.identifier, payload};
    const auto encoded = encode_injected_packet(replacement, held->context, std::nullopt);
    if (!encoded) return unexpected(encoded.error());
    const auto structure = decode_packet_structure(replacement, held->context);
    if (structure.status == StructuredDecodeStatus::Malformed) return unexpected("Edited packet layout is malformed: " + structure.message);
    if (payload == held->packet.payload) edited_packet.reset();
    else edited_packet = move(replacement);
    ++edit_revision;
    return {};
}

expected<void, string> PacketInterception::edit_field(std::uint64_t sequence, std::string_view expression) {
    if (!held || held->sequence != sequence) return unexpected("Held sequence no longer matches; select the current held packet again.");
    const auto payload = edit_packet_field(edited_packet ? *edited_packet : held->packet, held->context, expression);
    if (!payload) return unexpected(payload.error());
    return edit(sequence, *payload);
}

expected<void, string> PacketInterception::reset(std::uint64_t sequence) {
    if (!held || held->sequence != sequence) return unexpected("Held sequence no longer matches; select the current held packet again.");
    edited_packet.reset();
    ++edit_revision;
    return {};
}

expected<vector<byte>, string> PacketInterception::forward(std::uint64_t sequence, std::optional<std::int32_t> compression_threshold) {
    if (!held || held->sequence != sequence) return unexpected("Held sequence no longer matches; select the current held packet again.");
    if (!edited_packet) return release(sequence, false);
    auto replacement = encode_injected_packet(*edited_packet, held->context, compression_threshold);
    if (!replacement) return unexpected(replacement.error());
    if (replacement->size() > maximum_bytes - (bytes - frames.front().size())) return unexpected("Edited frame exceeds the remaining interception buffer budget; reset or drop it.");
    bytes = bytes - frames.front().size() + replacement->size();
    frames.front() = move(*replacement);
    return drain(false);
}

const std::optional<MinecraftPacket>& PacketInterception::edited() const { return edited_packet; }
std::uint64_t PacketInterception::revision() const { return edit_revision; }

vector<byte> PacketInterception::disable() { return drain(false); }
void PacketInterception::clear() { frames.clear(); held.reset(); edited_packet.reset(); edit_revision = 0; bytes = 0; enabled = false; }
bool PacketInterception::blocks(PacketDirection direction) const { return held && selected_direction == direction; }
bool PacketInterception::armed() const { return enabled; }
bool PacketInterception::expired(Clock::time_point now) const { return held && now >= expires; }
const std::optional<PacketHistoryEntry>& PacketInterception::head() const { return held; }
PacketInterception::Clock::time_point PacketInterception::deadline() const { return expires; }
size_t PacketInterception::frame_limit() const { return maximum_frames; }
size_t PacketInterception::byte_limit() const { return maximum_bytes; }
size_t PacketInterception::queued_frames() const { return frames.size(); }
size_t PacketInterception::queued_bytes() const { return bytes; }
PacketDirection PacketInterception::direction() const { return selected_direction; }
std::int32_t PacketInterception::identifier() const { return selected_identifier; }

}
