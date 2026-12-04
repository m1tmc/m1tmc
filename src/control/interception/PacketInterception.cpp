// SPDX-License-Identifier: MPL-2.0

#include "control/PacketInterception.hpp"

#include "control/PacketInjection.hpp"
#include "protocol/PacketFieldEditor.hpp"
#include "protocol/StructuredPacketDecoder.hpp"

#include <algorithm>
#include <utility>

namespace m1tmc {

using std::byte;
using std::expected;
using std::int32_t;
using std::nullopt;
using std::optional;
using std::size_t;
using std::string;
using std::string_view;
using std::uint64_t;
using std::unexpected;
using std::vector;
using std::chrono::milliseconds;

PacketInterception::PacketInterception(size_t maximum_frames, size_t maximum_bytes) : maximum_frames(maximum_frames), maximum_bytes(maximum_bytes) {
}

expected<void, string> PacketInterception::arm(PacketDirection direction, int32_t identifier, optional<milliseconds> selected_timeout, InterceptionPolicy policy) {
    if (held_packet) {
        return unexpected("A packet is already held; forward, drop, or disable interception first.");
    }

    const bool valid_direction = direction == PacketDirection::ClientToServer || direction == PacketDirection::ServerToClient;

    if (identifier < 0 || !valid_direction) {
        return unexpected("Invalid interception direction or packet ID.");
    }

    if (selected_timeout &&
        (*selected_timeout < milliseconds(MINIMUM_INTERCEPTION_TIMEOUT_MS) ||
         *selected_timeout > milliseconds(MAXIMUM_INTERCEPTION_TIMEOUT_MS))) {
        return unexpected("Interception timeout must be 100..30000 milliseconds.");
    }

    if (policy != InterceptionPolicy::PreserveOrder && policy != InterceptionPolicy::SelectedOnly) {
        return unexpected("Invalid interception holding policy.");
    }

    selected_policy = policy;
    selected_direction = direction;
    selected_identifier = identifier;
    timeout = selected_timeout;
    rule_armed = true;

    return {};
}

InterceptionResult PacketInterception::offer(const MinecraftPacket& packet, const PacketContext& context, uint64_t sequence, vector<byte> frame, Clock::time_point now) {
    if (context.direction != selected_direction) {
        return {InterceptionStep::Pass, std::move(frame)};
    }

    if (expired(now)) {
        vector<byte> output = disable();
        output.insert(output.end(), frame.begin(), frame.end());

        return {InterceptionStep::TimeoutForward, std::move(output)};
    }

    if (held_packet && selected_policy == InterceptionPolicy::SelectedOnly) {
        return {InterceptionStep::Pass, std::move(frame)};
    }

    if (!held_packet && (!rule_armed || packet.identifier != selected_identifier)) {
        return {InterceptionStep::Pass, std::move(frame)};
    }

    const bool first_match = !held_packet;
    const bool frame_limit_reached = held_frames.size() >= maximum_frames;
    const bool byte_limit_reached = frame.size() > maximum_bytes - buffered_bytes;
    const bool payload_too_large = first_match && packet.payload.size() > MAXIMUM_PAYLOAD_BYTES;

    if (frame_limit_reached || byte_limit_reached || payload_too_large) {
        vector<byte> output = disable();
        output.insert(output.end(), frame.begin(), frame.end());

        return {InterceptionStep::OverflowForward, std::move(output)};
    }

    if (first_match) {
        held_packet = PacketHistoryEntry{sequence, context, packet, false};
        expires = timeout ? optional<Clock::time_point>{now + *timeout} : nullopt;
        rule_armed = false;
    }

    buffered_bytes += frame.size();
    held_frames.push_back(std::move(frame));

    return {first_match ? InterceptionStep::Held : InterceptionStep::Buffered, {}};
}

expected<vector<byte>, string> PacketInterception::release(uint64_t sequence, bool drop) {
    if (!matches_held_sequence(sequence)) {
        return unexpected("Held sequence no longer matches; select the current held packet again.");
    }

    return drain(drop);
}

expected<vector<byte>, string> PacketInterception::forward(uint64_t sequence, optional<int32_t> compression_threshold) {
    if (!matches_held_sequence(sequence)) {
        return unexpected("Held sequence no longer matches; select the current held packet again.");
    }

    if (!edited_packet) {
        return release(sequence, false);
    }

    auto replacement = encode_injected_packet(*edited_packet, held_packet->context, compression_threshold);

    if (!replacement) {
        return unexpected(replacement.error());
    }

    const size_t follower_bytes = buffered_bytes - held_frames.front().size();

    if (replacement->size() > maximum_bytes - follower_bytes) {
        return unexpected("Edited frame exceeds the remaining interception buffer budget; reset or drop it.");
    }

    buffered_bytes = follower_bytes + replacement->size();
    held_frames.front() = std::move(*replacement);

    return drain(false);
}

vector<byte> PacketInterception::disable() {
    return drain(false);
}

void PacketInterception::clear() {
    expires.reset();
    held_frames.clear();
    held_packet.reset();
    edited_packet.reset();

    edit_revision = 0;
    buffered_bytes = 0;
    rule_armed = false;
}

expected<void, string> PacketInterception::edit(uint64_t sequence, const vector<byte>& payload) {
    if (!matches_held_sequence(sequence)) {
        return unexpected("Held sequence no longer matches; select the current held packet again.");
    }

    if (payload.size() > MAXIMUM_PAYLOAD_BYTES) {
        return unexpected("Held edits are limited to 64 KiB.");
    }

    MinecraftPacket replacement{held_packet->packet.identifier, payload};
    const auto encoded = encode_injected_packet(replacement, held_packet->context, nullopt);

    if (!encoded) {
        return unexpected(encoded.error());
    }

    const auto structure = decode_packet_structure(replacement, held_packet->context);

    if (structure.status == StructuredDecodeStatus::Malformed) {
        return unexpected("Edited packet layout is malformed: " + structure.message);
    }

    if (payload == held_packet->packet.payload) {
        edited_packet.reset();
    } else {
        edited_packet = std::move(replacement);
    }

    ++edit_revision;

    return {};
}

expected<void, string> PacketInterception::edit_field(uint64_t sequence, string_view expression) {
    if (!matches_held_sequence(sequence)) {
        return unexpected("Held sequence no longer matches; select the current held packet again.");
    }

    const MinecraftPacket& current = edited_packet ? *edited_packet : held_packet->packet;
    const auto payload = edit_packet_field(current, held_packet->context, expression);

    if (!payload) {
        return unexpected(payload.error());
    }

    return edit(sequence, *payload);
}

expected<void, string> PacketInterception::reset(uint64_t sequence) {
    if (!matches_held_sequence(sequence)) {
        return unexpected("Held sequence no longer matches; select the current held packet again.");
    }

    edited_packet.reset();
    ++edit_revision;

    return {};
}

bool PacketInterception::armed() const {
    return rule_armed;
}

PacketDirection PacketInterception::direction() const {
    return selected_direction;
}

int32_t PacketInterception::identifier() const {
    return selected_identifier;
}

InterceptionHoldMode PacketInterception::hold_mode() const {
    return timeout ? InterceptionHoldMode::Timed : InterceptionHoldMode::UntilReleased;
}

InterceptionPolicy PacketInterception::policy() const {
    return selected_policy;
}

bool PacketInterception::blocks(PacketDirection direction) const {
    return held_packet && selected_direction == direction;
}

const optional<PacketHistoryEntry>& PacketInterception::head() const {
    return held_packet;
}

const optional<MinecraftPacket>& PacketInterception::edited() const {
    return edited_packet;
}

uint64_t PacketInterception::revision() const {
    return edit_revision;
}

optional<PacketInterception::Clock::time_point> PacketInterception::deadline() const {
    return expires;
}

bool PacketInterception::expired(Clock::time_point now) const {
    return held_packet && expires && now >= *expires;
}

size_t PacketInterception::frame_limit() const {
    return selected_policy == InterceptionPolicy::SelectedOnly ? std::min(size_t{1}, maximum_frames) : maximum_frames;
}

size_t PacketInterception::byte_limit() const {
    return maximum_bytes;
}

size_t PacketInterception::queued_frames() const {
    return held_frames.size();
}

size_t PacketInterception::queued_bytes() const {
    return buffered_bytes;
}

bool PacketInterception::matches_held_sequence(uint64_t sequence) const {
    return held_packet && held_packet->sequence == sequence;
}

vector<byte> PacketInterception::drain(bool drop) {
    vector<byte> output;
    output.reserve(buffered_bytes);

    const size_t first_frame = drop ? 1 : 0;

    for (size_t index = first_frame; index < held_frames.size(); ++index) {
        const vector<byte>& frame = held_frames[index];
        output.insert(output.end(), frame.begin(), frame.end());
    }

    clear();

    return output;
}

}
