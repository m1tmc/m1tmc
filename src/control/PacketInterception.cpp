#include "control/PacketInterception.hpp"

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
    if (!held || held->sequence != sequence) return unexpected("Held sequence no longer matches; run held <session> again.");
    return drain(drop);
}

vector<byte> PacketInterception::disable() { return drain(false); }
void PacketInterception::clear() { frames.clear(); held.reset(); bytes = 0; enabled = false; }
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
