#include "transport/ProxySession.hpp"
#include "control/PacketInjection.hpp"
#include "codec/MinecraftFrameEncoder.hpp"
#include "protocol/MinecraftPacketDecoder.hpp"
#include "protocol/ProtocolVersion.hpp"

#include <algorithm>
#include <iostream>
#include <syncstream>
#include <utility>

namespace m1tmc {

using boost::system::error_code;
using std::byte;
using std::chrono::duration_cast;
using std::chrono::milliseconds;
using std::cout;
using std::expected;
using std::int32_t;
using std::int64_t;
using std::max;
using std::move;
using std::optional;
using std::osyncstream;
using std::shared_ptr;
using std::size_t;
using std::string;
using std::string_view;
using std::uint64_t;
using std::unexpected;
using std::vector;

InterceptionSnapshot ProxySession::interception_snapshot() {
    expire_interception();
    InterceptionSnapshot snapshot;
    snapshot.ready = can_inject();
    snapshot.armed = interception.armed();
    snapshot.direction = interception.direction();
    snapshot.identifier = interception.identifier();
    snapshot.held = interception.head();
    snapshot.edited = interception.edited();
    snapshot.edit_revision = interception.revision();
    snapshot.frames = interception.queued_frames();
    snapshot.bytes = interception.queued_bytes();
    snapshot.maximum_frames = interception.frame_limit();
    snapshot.maximum_bytes = interception.byte_limit();
    if (snapshot.held) {
        const auto remaining = interception.deadline() - PacketInterception::Clock::now();
        snapshot.remaining_ms = max<int64_t>(0, duration_cast<milliseconds>(remaining).count());
    }
    snapshot.last_decision = last_interception_decision;
    snapshot.last_write = last_interception_write;
    return snapshot;
}

void ProxySession::expire_interception() {
    if (connection_closed || connection_closing || !interception.expired(PacketInterception::Clock::now())) {
        return;
    }
    const uint64_t sequence = interception.head()->sequence;
    release_interception(sequence, InterceptionRelease::Timeout);
}

void ProxySession::cancel_interception_timeout() {
    cancel_timer(interception_timer);
}

void ProxySession::schedule_interception_timeout() {
    if (connection_closed || !interception.head()) {
        return;
    }
    interception_timer.expires_at(interception.deadline());
    const shared_ptr<ProxySession> session = shared_from_this();
    interception_timer.async_wait([session](const error_code& error) {
        if (!error) {
            session->expire_interception();
        }
    });
}

expected<void, string> ProxySession::arm_script_replacement(const PacketReplacementRequest& packet, PacketDirection direction,
    uint64_t timeout_ms, ReplacementCompletion completion, ReplacementPermission permission) {
    if (!can_inject()) {
        return unexpected("Replacement requires an active encrypted Play session with a supported protocol.");
    }
    if (interception.armed() || interception.head()) {
        return unexpected("Manual interception is active; disable it before a script replacement.");
    }

    const PacketContext context{*client_protocol_version, protocol_state, direction};
    if (is_play_state_transition_packet(packet.packet.identifier, context)) {
        return unexpected("Protocol state-transition packets cannot be replaced by scripts.");
    }
    const auto armed = script_replacement.arm(packet, context, timeout_ms, PacketReplacement::Clock::now(), move(permission));
    if (!armed) {
        return armed;
    }
    replacement_completion = move(completion);
    if (packet.rule && packet.rule->continuous) {
        return {};
    }
    interception_timer.expires_at(script_replacement.deadline());
    const shared_ptr<ProxySession> session = shared_from_this();
    interception_timer.async_wait([session](const error_code& error) {
        if (!error) {
            session->expire_script_replacement();
        }
    });
    return {};
}

void ProxySession::expire_script_replacement() {
    if (connection_closed || connection_closing || !script_replacement.active() || PacketReplacement::Clock::now() < script_replacement.deadline()) {
        return;
    }
    script_replacement.cancel();
    auto completion = move(replacement_completion);
    if (completion) {
        completion(unexpected("Replacement timed out before a matching packet arrived."));
    }
}

void ProxySession::cancel_script_replacement() {
    if (script_replacement.active()) {
        script_replacement.cancel();
        cancel_interception_timeout();
    }
    replacement_completion = {};
}

void ProxySession::stage_interception(PlayPacketEvent event, vector<byte> frame, vector<byte>& output) {
    const PacketDirection direction = event.original.context.direction;
    const bool manual_active = interception.armed() || interception.head();
    if (!script_replacement.active() && (!manual_active || direction != interception.direction())) {
        publish_event(move(event));
        if (!connection_closed) {
            output.insert(output.end(), frame.begin(), frame.end());
        }
        return;
    }

    const MinecraftPacket outgoing{event.original.identifier, event.original.payload};
    if (script_replacement.active()) {
        stage_script_replacement(move(event), outgoing, move(frame), output);
    } else {
        stage_manual_interception(move(event), outgoing, move(frame), output);
    }
}

void ProxySession::stage_script_replacement(PlayPacketEvent event, const MinecraftPacket& outgoing,
    vector<byte> frame, vector<byte>& output) {
    const PacketContext context = event.original.context;
    const uint64_t sequence = event.sequence;
    auto result = script_replacement.offer(outgoing, context, sequence, move(frame), compression_threshold, PacketReplacement::Clock::now(), &event);
    ReplacementCompletion completion;
    if (result.completion) {
        if (script_replacement.active()) {
            completion = replacement_completion;
        } else {
            cancel_interception_timeout();
            completion = move(replacement_completion);
        }
    }

    publish_event(move(event));
    if (connection_closed) {
        if (completion) {
            completion(unexpected("Session closed before replacement."));
        }
        return;
    }
    output.insert(output.end(), result.frame.begin(), result.frame.end());
    if (!result.completion) {
        return;
    }

    const string action = result.decision.empty() ? "script_replacement_failed" : result.decision;
    auto decision = play_event_source.make_interception_event(context, outgoing.identifier, sequence, action, 0, 0);
    decision.interception->replacement = move(result.replacement);
    publish_event(move(decision));
    if (completion) {
        if (connection_closed) {
            completion(unexpected("Session closed before replacement."));
        } else {
            completion(move(*result.completion));
        }
    }
}

void ProxySession::stage_manual_interception(PlayPacketEvent event, const MinecraftPacket& outgoing,
    vector<byte> frame, vector<byte>& output) {
    const PacketContext context = event.original.context;
    uint64_t held_sequence = event.sequence;
    int32_t held_identifier = outgoing.identifier;
    if (interception.head()) {
        held_sequence = interception.head()->sequence;
        held_identifier = interception.head()->packet.identifier;
    }
    const size_t held_frames = interception.queued_frames();
    const size_t held_bytes = interception.queued_bytes();
    auto result = interception.offer(outgoing, context, event.sequence, move(frame), PacketInterception::Clock::now());

    publish_event(move(event));
    if (connection_closed) {
        return;
    }
    output.insert(output.end(), result.output.begin(), result.output.end());
    switch (result.step) {
        case InterceptionStep::Held: {
            if (!interception.head()) {
                return;
            }
            schedule_interception_timeout();
            const PacketHistoryEntry& head = *interception.head();
            auto decision = play_event_source.make_interception_event(head.context, head.packet.identifier, head.sequence,
                "held", interception.queued_frames(), interception.queued_bytes());
            publish_event(move(decision));
            break;
        }
        case InterceptionStep::TimeoutForward:
        case InterceptionStep::OverflowForward: {
            cancel_interception_timeout();
            const string action = result.step == InterceptionStep::TimeoutForward ? "timeout_forward" : "overflow_forward";
            publish_event(play_event_source.make_interception_event(context, held_identifier, held_sequence, action, held_frames, held_bytes));
            break;
        }
        case InterceptionStep::Pass:
        case InterceptionStep::Buffered:
            break;
    }
}

bool ProxySession::process_play_frame(const MinecraftFrame& wire_frame, const MinecraftFrame& packet_frame,
    const PacketContext& context, vector<byte>& output) {
    const string_view direction = context.direction == PacketDirection::ClientToServer ? "Client -> server" : "Server -> client";
    auto packet = decode_minecraft_packet(packet_frame.packet_data);
    if (!packet) {
        osyncstream(cout) << direction << " Play packet could not be decoded for inspection.\n";
        handle_inspection_failure();
        return false;
    }

    const auto observed_generation = protocol_generation;
    const bool state_change = inspect_play_state_change(*packet, context);
    if (connection_closed || !client_frame_inspection_enabled || !server_frame_inspection_enabled) {
        return false;
    }
    auto event = play_event_source.make_received_event(move(*packet), context);
    event.protocol_generation = observed_generation;
    if (event.decode_error) {
        publish_event(move(event));
        handle_inspection_failure();
        return false;
    }
    auto frame = encode_minecraft_frame(wire_frame.packet_data);
    if (!frame) {
        close_connection();
        return false;
    }
    if (state_change) {
        publish_event(move(event));
        if (!connection_closed) {
            output.insert(output.end(), frame->begin(), frame->end());
        }
    } else {
        stage_interception(move(event), move(*frame), output);
    }
    return !connection_closed;
}

expected<void, string> ProxySession::queue_packet_write(PlayPacketEvent event, vector<byte> data) {
    const PacketContext context = event.original.context;
    const int32_t identifier = event.original.identifier;
    const uint64_t sequence = event.sequence;
    optional<uint64_t> held_sequence;
    if (event.interception) {
        held_sequence = event.interception->held_sequence;
    }

    const bool queued = queue_write(context.direction, move(data),
        [this, context, identifier, sequence, held_sequence](const error_code& error, size_t count) {
            if (context.direction == PacketDirection::ClientToServer) {
                client_to_server_byte_count += count;
            } else {
                server_to_client_byte_count += count;
            }
            string error_message;
            if (error) {
                error_message = error.message();
            }
            publish_event(play_event_source.make_delivery_event(sequence, context, identifier, !error, move(error_message), held_sequence));
        });
    if (!queued) {
        return unexpected("Packet write rejected; session closed.");
    }

    publish_event(move(event));
    if (connection_closed) {
        return unexpected("Session closed before packet write completed.");
    }
    return {};
}

expected<uint64_t, string> ProxySession::queue_injected_packet(const MinecraftPacket& packet, PacketDirection direction,
    optional<uint64_t> replay_of, optional<uint64_t> draft_id) {
    if (!can_inject()) {
        return unexpected("Injection requires an active encrypted Play session with a supported protocol.");
    }
    if (interception.blocks(direction)) {
        return unexpected("Injection blocked while a packet is held in this direction; forward or drop it first.");
    }

    const PacketContext context{*client_protocol_version, protocol_state, direction};
    auto frame = encode_injected_packet(packet, context, compression_threshold);
    if (!frame) {
        return unexpected(frame.error());
    }
    PacketWriteQueue& queue = direction == PacketDirection::ClientToServer ? server_writes : client_writes;
    if (!queue.can_push(frame->size())) {
        return unexpected("Injection rejected: output queue is full.");
    }
    optional<AesCfb8Cipher>& cipher = direction == PacketDirection::ClientToServer ? agent_server_encryptor : agent_client_encryptor;
    auto encrypted = cipher->process(*frame);
    if (!encrypted) {
        close_connection();
        return unexpected("Injection encryption failed; session closed.");
    }

    auto event = play_event_source.make_injected_event(packet, context);
    event.replay_of = replay_of;
    event.draft_id = draft_id;
    const uint64_t sequence = event.sequence;
    const auto queued = queue_packet_write(move(event), move(*encrypted));
    if (!queued) {
        return unexpected(queued.error());
    }
    return sequence;
}

string ProxySession::release_interception(uint64_t sequence, InterceptionRelease action) {
    if (!interception.head() || interception.head()->sequence != sequence) {
        return "Held sequence no longer matches; select the current held packet again.";
    }
    if (!can_inject()) {
        close_connection();
        return "Interception context changed; session closed.";
    }

    const PacketContext context = interception.head()->context;
    const int32_t identifier = interception.head()->packet.identifier;
    const size_t frames = interception.queued_frames();
    const size_t bytes = interception.queued_bytes();
    const bool drop = action == InterceptionRelease::Drop;
    optional<MinecraftPacket> replacement;
    expected<vector<byte>, string> plaintext;
    if (action == InterceptionRelease::Forward) {
        replacement = interception.edited();
        plaintext = interception.forward(sequence, compression_threshold);
    } else {
        plaintext = interception.release(sequence, drop);
    }
    if (!plaintext) {
        return plaintext.error();
    }
    cancel_interception_timeout();

    vector<byte> encrypted_output;
    if (!plaintext->empty()) {
        PacketWriteQueue& queue = context.direction == PacketDirection::ClientToServer ? server_writes : client_writes;
        optional<AesCfb8Cipher>& cipher = context.direction == PacketDirection::ClientToServer ? agent_server_encryptor : agent_client_encryptor;
        if (!cipher || !queue.can_push(plaintext->size())) {
            publish_event(play_event_source.make_interception_event(context, identifier, sequence, "release_failed", frames, bytes));
            close_connection();
            return "Interception release failed; session closed.";
        }
        auto encrypted = cipher->process(*plaintext);
        if (!encrypted) {
            publish_event(play_event_source.make_interception_event(context, identifier, sequence, "release_failed", frames, bytes));
            close_connection();
            return "Interception encryption failed; session closed.";
        }
        encrypted_output = move(*encrypted);
    }

    string decision_action;
    switch (action) {
        case InterceptionRelease::Forward:
            decision_action = replacement ? "forward_edited" : "forward";
            break;
        case InterceptionRelease::Drop:
            decision_action = "drop";
            break;
        case InterceptionRelease::Disable:
            decision_action = "disabled_forward";
            break;
        case InterceptionRelease::Timeout:
            decision_action = "timeout_forward";
            break;
    }
    auto decision = play_event_source.make_interception_event(context, identifier, sequence, move(decision_action), frames, bytes);
    decision.interception->replacement = replacement;
    if (encrypted_output.empty()) {
        publish_event(move(decision));
    } else {
        const auto queued = queue_packet_write(move(decision), move(encrypted_output));
        if (!queued) {
            return queued.error();
        }
    }

    if (drop && plaintext->empty()) {
        return "Held packet dropped; no followers to forward. Interception disarmed.";
    }
    if (replacement) {
        return "Edited held packet and unchanged followers queued. Interception disarmed; Minecraft acceptance is not confirmed.";
    }
    if (drop) {
        return "Held packet dropped; later buffered packets queued unchanged. Interception disarmed.";
    }
    return "Held packet and buffered followers queued unchanged. Interception disarmed; Minecraft acceptance is not confirmed.";
}

string ProxySession::interception_command(const InterceptionCommand& command) {
    if (script_replacement.active()) {
        return "A script replacement is armed. Stop the script before manual interception.";
    }
    expire_interception();
    if (!can_inject()) {
        return "Interception requires an active encrypted Play session with a supported protocol.";
    }
    if (command.expected_revision && (!interception.head() || interception.head()->sequence != command.sequence || interception.revision() != *command.expected_revision)) {
        return "Held packet changed or expired. Review the current hold; nothing was applied.";
    }

    expected<void, string> result;
    switch (command.action) {
        case InterceptionAction::Arm: {
            const PacketContext context{*client_protocol_version, protocol_state, command.direction};
            if (is_play_state_transition_packet(command.identifier, context)) {
                return "Protocol state-transition packets cannot be held or edited.";
            }
            const auto armed = interception.arm(command.direction, command.identifier, milliseconds(command.timeout_ms));
            if (!armed) {
                return armed.error();
            }
            return "One-shot interception armed. Timeout or queue overflow forwards unchanged and disarms. Matching uses the outgoing packet before interception.";
        }
        case InterceptionAction::Disable:
            if (interception.head()) {
                return release_interception(interception.head()->sequence, InterceptionRelease::Disable);
            }
            interception.clear();
            return "Interception disabled.";
        case InterceptionAction::Forward:
            return release_interception(command.sequence, InterceptionRelease::Forward);
        case InterceptionAction::ForwardEdited: {
            const auto edited = interception.edit(command.sequence, command.payload);
            if (!edited) {
                return edited.error();
            }
            expire_interception();
            return release_interception(command.sequence, InterceptionRelease::Forward);
        }
        case InterceptionAction::Drop:
            return release_interception(command.sequence, InterceptionRelease::Drop);
        case InterceptionAction::Edit:
            result = interception.edit(command.sequence, command.payload);
            break;
        case InterceptionAction::EditField:
            result = interception.edit_field(command.sequence, command.expression);
            break;
        case InterceptionAction::Reset:
            result = interception.reset(command.sequence);
            break;
        default:
            return "Unsupported interception action.";
    }
    if (!result) {
        return result.error();
    }
    if (command.action == InterceptionAction::Reset) {
        return "Held edits reset. Nothing sent.";
    }
    return "Held edit saved locally. Only explicit Forward sends edits; timeout/overflow/disable forwards the original.";
}

}
