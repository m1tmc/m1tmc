// SPDX-License-Identifier: MPL-2.0

#include "transport/ProxySession.hpp"

#include "codec/MinecraftFrameEncoder.hpp"
#include "protocol/MinecraftPacketDecoder.hpp"
#include "protocol/ProtocolVersion.hpp"
#include "protocol/play/PlayPacketName.hpp"
#include "platform/SynchronizedOutput.hpp"

#include <algorithm>
#include <iostream>
#include <utility>

namespace m1tmc {

using boost::system::error_code;
using std::byte;
using std::cout;
using std::expected;
using std::int32_t;
using std::int64_t;
using std::max;
using std::optional;
using std::shared_ptr;
using std::size_t;
using std::string;
using std::string_view;
using std::uint64_t;
using std::vector;
using std::chrono::duration_cast;
using std::chrono::milliseconds;

InterceptionSnapshot ProxySession::interception_snapshot() {
    expire_interception();

    InterceptionSnapshot snapshot;
    snapshot.ready = can_inject();
    snapshot.armed = interception.armed();
    snapshot.direction = interception.direction();
    snapshot.identifier = interception.identifier();

    snapshot.held = interception.head();
    snapshot.hold_mode = interception.hold_mode();
    snapshot.policy = interception.policy();
    snapshot.edited = interception.edited();
    snapshot.edit_revision = interception.revision();

    snapshot.frames = interception.queued_frames();
    snapshot.bytes = interception.queued_bytes();
    snapshot.maximum_frames = interception.frame_limit();
    snapshot.maximum_bytes = interception.byte_limit();

    if (snapshot.held && interception.deadline()) {
        const auto remaining = *interception.deadline() - PacketInterception::Clock::now();
        snapshot.remaining_ms = max<int64_t>(0, duration_cast<milliseconds>(remaining).count());
    }

    snapshot.last_decision = last_interception_decision;
    snapshot.last_write = last_interception_write;

    return snapshot;
}

string ProxySession::interception_command(const InterceptionCommand& command) {
    expire_script_replacement();

    if (script_replacement_active()) {
        return "A script replacement is enabled. Stop the script before manual interception.";
    }

    expire_interception();

    if (!can_inject()) {
        return "Interception requires an active encrypted Play session with a supported protocol.";
    }

    if (command.expected_revision &&
        (!interception.head() ||
         interception.head()->sequence != command.sequence ||
         interception.revision() != *command.expected_revision)) {
        return "Held packet changed or expired. Nothing applied. Check the current hold.";
    }

    expected<void, string> result;

    switch (command.action) {
        case InterceptionAction::Arm: {
            const PacketContext context{*client_protocol_version, protocol_state, command.direction};

            if (is_play_state_transition_packet(command.identifier, context)) {
                return "Protocol state-transition packets cannot be held or edited.";
            }

            optional<milliseconds> timeout;

            if (command.hold_mode != InterceptionHoldMode::UntilReleased) {
                timeout = milliseconds(command.timeout_ms);
            }

            const auto armed = interception.arm(command.direction, command.identifier, timeout, command.policy);

            if (!armed) {
                return armed.error();
            }

            cancel_interception_timeout();

            return "One-shot interception enabled. A timeout or overflow forwards originals and disables the rule. Matching uses the outgoing packet before interception.";
        }
        case InterceptionAction::Disable:
            if (interception.head()) {
                return release_interception(interception.head()->sequence, InterceptionRelease::Disable);
            }

            cancel_interception_timeout();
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
        return "Held edits reset.";
    }

    return "Held packet edits saved. Forward releases the edited packet.";
}

bool ProxySession::process_play_frame(const MinecraftFrame& wire_frame, const MinecraftFrame& packet_frame, const PacketContext& context, vector<byte>& output) {
    const string_view direction = context.direction == PacketDirection::ClientToServer ? "Client -> server" : "Server -> client";
    auto packet = decode_minecraft_packet(packet_frame.packet_data);

    if (!packet) {
        SynchronizedOutput(cout) << "[WARN] [Interception] " << direction << " Play packet could not be decoded for inspection.\n";
        handle_inspection_failure();

        return false;
    }

    if (context.direction == PacketDirection::ClientToServer) {
        const auto name = get_play_packet_name(packet->identifier, context);
        if (name && agent_encryption_enabled) {
            InterfacePackets correction(context.protocol_version);
            if (minecraft.menu.receive(correction, context.protocol_version, *name, packet->payload)) {
                correct_menu(correction.packets);
                return !connection_closed;
            }
        }
        if (name && minecraft.local_interaction(*name, packet->payload)) {
            return true;
        }
    }

    const auto observed_generation = protocol_generation;
    const bool state_change = inspect_play_state_change(*packet, context);

    if (connection_closed || !client_frame_inspection_enabled || !server_frame_inspection_enabled) {
        return false;
    }

    auto event = play_event_source.make_received_event(std::move(*packet), context);
    event.protocol_generation = observed_generation;

    if (event.decode_error) {
        publish_event(std::move(event));
        handle_inspection_failure();

        return false;
    }

    auto frame = encode_minecraft_frame(wire_frame.packet_data);

    if (!frame) {
        close_connection();

        return false;
    }

    const bool script_active = !state_change && script_replacement_active();
    const bool manual_active = !state_change &&
                               (interception.armed() || interception.head()) &&
                               context.direction == interception.direction();

    if (!script_active && !manual_active) {
        const bool replaced = observe_interface(context, event.original.identifier, event.original.payload, output);
        publish_event(std::move(event));

        if (connection_closed) {
            return false;
        }

        if (!replaced) {
            output.insert(output.end(), frame->begin(), frame->end());
        }

        return true;
    }

    const MinecraftPacket outgoing{event.original.identifier, event.original.payload};

    if (script_active) {
        stage_script_replacement(std::move(event), outgoing, std::move(*frame), output);
    } else {
        stage_manual_interception(std::move(event), outgoing, std::move(*frame), output);
    }

    return !connection_closed;
}

void ProxySession::stage_manual_interception(PlayPacketEvent event, const MinecraftPacket& outgoing, vector<byte> frame, vector<byte>& output) {
    const PacketContext context = event.original.context;
    const auto& previous_head = interception.head();
    const uint64_t held_sequence = previous_head ? previous_head->sequence : event.sequence;
    const int32_t held_identifier = previous_head ? previous_head->packet.identifier : outgoing.identifier;
    const size_t held_frames = interception.queued_frames();
    const size_t held_bytes = interception.queued_bytes();
    auto result = interception.offer(outgoing, context, event.sequence, std::move(frame), PacketInterception::Clock::now());

    if (result.step == InterceptionStep::Held) {
        interception_generation = protocol_generation;
        interception_compression = compression_threshold;
    }

    publish_event(std::move(event));

    if (connection_closed) {
        return;
    }

    if (!result.output.empty()) {
        if (result.step == InterceptionStep::Pass) {
            if (observe_interface(context, outgoing.identifier, outgoing.payload, output)) {
                result.output.clear();
            }
        } else {
            observe_released_frames(result.output, context);
        }
    }
    output.insert(output.end(), result.output.begin(), result.output.end());

    switch (result.step) {
        case InterceptionStep::Held: {
            const auto& head = interception.head();

            if (!head) {
                return;
            }

            schedule_interception_timeout();
            auto decision = play_event_source.make_interception_event(head->context, head->packet.identifier, head->sequence, "held", interception.queued_frames(), interception.queued_bytes());
            publish_event(std::move(decision));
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

bool ProxySession::interception_context_matches(const PacketContext& context) const {
    return can_inject() &&
           interception_generation == protocol_generation &&
           interception_compression == compression_threshold &&
           context.protocol_version == client_protocol_version &&
           context.state == protocol_state;
}

string ProxySession::release_interception(uint64_t sequence, InterceptionRelease action) {
    const auto& head = interception.head();

    if (!head || head->sequence != sequence) {
        return "Held packet sequence changed. Select the current packet again.";
    }

    if (!interception_context_matches(head->context)) {
        close_connection();

        return "Interception context changed; session closed.";
    }

    const PacketContext context = head->context;
    const int32_t identifier = head->packet.identifier;
    const size_t frames = interception.queued_frames();
    const size_t bytes = interception.queued_bytes();
    const bool drop = action == InterceptionRelease::Drop;
    const bool selective = interception.policy() == InterceptionPolicy::SelectedOnly;
    const bool apply_edit = action == InterceptionRelease::Forward;
    auto replacement = apply_edit ? interception.edited() : std::nullopt;
    auto plaintext = apply_edit ? interception.forward(sequence, compression_threshold) : interception.release(sequence, drop);

    if (!plaintext) {
        return plaintext.error();
    }

    cancel_interception_timeout();

    vector<byte> encrypted_output;

    if (!plaintext->empty()) {
        observe_released_frames(*plaintext, context);
    }
    if (!plaintext->empty()) {
        const auto release_failed = [&](string message) {
            publish_event(play_event_source.make_interception_event(context, identifier, sequence, "release_failed", frames, bytes));
            close_connection();

            return message;
        };
        auto& destination = outbound(context.direction);

        if (!destination.encryptor || !destination.queue.can_push(plaintext->size())) {
            return release_failed("Interception release failed; session closed.");
        }

        auto encrypted = destination.encryptor->process(*plaintext);

        if (!encrypted) {
            return release_failed("Interception encryption failed; session closed.");
        }

        encrypted_output = std::move(*encrypted);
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

    auto decision = play_event_source.make_interception_event(context, identifier, sequence, std::move(decision_action), frames, bytes);
    const bool edited = replacement.has_value();
    decision.interception->replacement = std::move(replacement);

    if (encrypted_output.empty()) {
        publish_event(std::move(decision));
    } else {
        const auto queued = queue_packet_write(std::move(decision), std::move(encrypted_output));

        if (!queued) {
            return queued.error();
        }
    }

    flush_interface_cleanup();

    if (selective) {
        if (drop) {
            return "Held packet dropped. Later packets were not held. Interception disabled.";
        }

        return edited ? "Edited held packet queued at the current stream position." : "Original held packet queued at the current stream position.";
    }

    if (drop && plaintext->empty()) {
        return "Held packet dropped. No buffered packets to forward. Interception disabled.";
    }

    if (edited) {
        return "Edited packet queued, followed by unchanged buffered packets. Interception disabled.";
    }

    if (drop) {
        return "Held packet dropped. Later buffered packets queued unchanged. Interception disabled.";
    }

    return "Held packet and later buffered packets queued unchanged. Interception disabled.";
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
    cancel_interception_timeout();

    if (connection_closed || !interception.head() || !interception.deadline()) {
        return;
    }

    const auto deadline = *interception.deadline();
    const auto sequence = interception.head()->sequence;
    interception_timer.expires_at(deadline);
    const shared_ptr<ProxySession> session = shared_from_this();
    interception_timer.async_wait([session, sequence, deadline](const error_code& error) {
        if (!error &&
            session->interception.head() &&
            session->interception.head()->sequence == sequence &&
            session->interception.deadline() == deadline) {
            session->expire_interception();
        }
    });
}

}
