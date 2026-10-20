#include "events/PlayPacketEventSource.hpp"
#include "protocol/PacketValidation.hpp"
#include "protocol/ProtocolVersion.hpp"
#include "protocol/configuration/ConfigurationPacketDecoder.hpp"
#include "protocol/play/PlayPacketName.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <string>
#include <utility>

namespace m1tmc {

using std::atomic;
using std::chrono::duration_cast;
using std::chrono::microseconds;
using std::chrono::nanoseconds;
using std::chrono::steady_clock;
using std::chrono::system_clock;
using std::int32_t;
using std::move;
using std::optional;
using std::size_t;
using std::string;
using std::to_string;
using std::uint64_t;

namespace {

atomic<uint64_t> next_session_id{1};
const string RUN_ID = to_string(duration_cast<nanoseconds>(system_clock::now().time_since_epoch()).count());

}

PlayPacketEventSource::PlayPacketEventSource() : session_id(RUN_ID + "-" + to_string(next_session_id.fetch_add(1))), started_at(steady_clock::now()) {}

PlayPacketEvent PlayPacketEventSource::make_event(MinecraftPacket packet, const PacketContext& context) {
    auto event = make_base_event();
    const auto checked = validate_play_packet(packet, context);
    if (!checked) {
        event.decode_error = checked.error();
    }
    auto name = get_play_packet_name(packet.identifier, context);
    if (context.state == ProtocolState::Configuration && get_finish_configuration_identifier(context) == packet.identifier) {
        name = "finish_configuration";
        const auto decoded = decode_finish_configuration_packet(packet, context);
        if (!decoded) {
            event.decode_error = decoded.error() == ConfigurationPacketDecodeError::TrailingPacketData
                ? PacketValidationError::TrailingPacketData : PacketValidationError::InvalidPacketData;
        }
    }
    if (get_configuration_custom_payload_identifier(context) == packet.identifier) {
        name = "custom_payload";
    }
    event.original = {context, packet.identifier, name, move(packet.payload)};
    return event;
}

PlayPacketEvent PlayPacketEventSource::make_base_event() {
    PlayPacketEvent event;
    event.session_id = session_id;
    event.sequence = next_sequence++;
    event.timestamp_unix_us = duration_cast<microseconds>(system_clock::now().time_since_epoch()).count();
    event.elapsed_us = duration_cast<microseconds>(steady_clock::now() - started_at).count();
    return event;
}

PlayPacketEvent PlayPacketEventSource::make_received_event(MinecraftPacket packet, const PacketContext& context) {
    auto event = make_event(move(packet), context);
    event.origin = PlayPacketOrigin::Received;
    return event;
}

PlayPacketEvent PlayPacketEventSource::make_injected_event(MinecraftPacket packet, const PacketContext& context) {
    auto event = make_event(move(packet), context);
    event.origin = PlayPacketOrigin::Injected;
    event.injected = true;
    return event;
}

PlayPacketEvent PlayPacketEventSource::make_delivery_event(uint64_t send_sequence, const PacketContext& context, int32_t identifier, bool written, string error, optional<uint64_t> held_sequence) {
    auto event = make_base_event();
    event.original.context = context;
    event.original.identifier = identifier;
    event.delivery = PlayPacketDelivery{send_sequence, written, move(error), held_sequence};
    return event;
}

PlayPacketEvent PlayPacketEventSource::make_interception_event(const PacketContext& context, int32_t identifier, uint64_t held_sequence, string action, size_t frames, size_t bytes) {
    auto event = make_base_event();
    event.original.context = context;
    event.original.identifier = identifier;
    event.interception = PlayPacketInterception{held_sequence, move(action), frames, bytes};
    return event;
}

}
