#include "transport/ProxySession.hpp"

#include <algorithm>
#include <utility>

namespace m1tmc {

using boost::system::error_code;
using std::move;
using std::size_t;
using std::to_string;
using std::vector;

InterceptionSnapshot ProxySession::interception_snapshot() {
    if (interception.expired(PacketInterception::Clock::now())) release_interception(interception.head()->sequence, false, "timeout_forward");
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
    if (snapshot.held) snapshot.remaining_ms = std::max<std::int64_t>(0, std::chrono::duration_cast<std::chrono::milliseconds>(interception.deadline() - PacketInterception::Clock::now()).count());
    snapshot.last_decision = last_interception_decision;
    snapshot.last_write = last_interception_write;
    return snapshot;
}

void ProxySession::cancel_interception_timeout() {
    try {
        interception_timer.cancel();
    } catch (const boost::system::system_error&) {
    }
}

void ProxySession::schedule_interception_timeout() {
    interception_timer.expires_at(interception.deadline());
    interception_timer.async_wait([current_session = shared_from_this()](const error_code& error) {
        if (error || current_session->connection_closed) return;
        auto& held = current_session->interception;
        if (held.expired(PacketInterception::Clock::now())) current_session->release_interception(held.head()->sequence, false, "timeout_forward");
    });
}

std::expected<void, std::string> ProxySession::arm_script_replacement(const MinecraftPacket& packet, PacketDirection direction, std::uint64_t timeout_ms, ReplacementCompletion completion) {
    if (!can_inject()) return std::unexpected("Replacement requires an active encrypted protocol-772 Play session.");
    if (interception.armed() || interception.head()) return std::unexpected("Manual interception is active; disable it before a script replacement.");
    const auto result = script_replacement.arm(packet, {772, ProtocolState::Play, direction}, timeout_ms, PacketReplacement::Clock::now());
    if (!result) return result;
    replacement_completion = std::move(completion);
    return {};
}

void ProxySession::cancel_script_replacement() {
    script_replacement.cancel();
    replacement_completion = {};
}

void ProxySession::stage_interception(PlayPacketEvent event, vector<std::byte> frame, vector<std::byte>& output) {
    const auto context = event.original.context;
    if (script_replacement.active()) {
        const MinecraftPacket original{event.original.identifier, event.original.payload};
        const auto& outgoing = event.transform->packet ? *event.transform->packet : original;
        auto result = script_replacement.offer(outgoing, context, event.sequence, move(frame), compression_threshold, PacketReplacement::Clock::now());
        const auto original_sequence = event.sequence;
        const auto identifier = outgoing.identifier;
        publish_event(move(event));
        output.insert(output.end(), result.frame.begin(), result.frame.end());
        if (result.completion) {
            auto decision = play_event_source.make_interception_event(context, identifier, original_sequence, result.replacement ? "script_replaced" : "script_replacement_failed", 0, 0);
            decision.interception->replacement = move(result.replacement);
            publish_event(move(decision));
            auto completion = std::move(replacement_completion);
            if (completion) completion(std::move(*result.completion));
        }
        return;
    }
    if ((!interception.armed() && !interception.head()) || context.direction != interception.direction()) {
        publish_event(move(event));
        output.insert(output.end(), frame.begin(), frame.end());
        return;
    }
    const auto old_sequence = interception.head() ? interception.head()->sequence : event.sequence;
    const auto old_frames = interception.queued_frames();
    const auto old_bytes = interception.queued_bytes();
    MinecraftPacket original{event.original.identifier, move(event.original.payload)};
    const auto& outgoing = event.transform->packet ? *event.transform->packet : original;
    const auto old_identifier = interception.head() ? interception.head()->packet.identifier : outgoing.identifier;
    auto result = interception.offer(outgoing, context, event.sequence, move(frame), PacketInterception::Clock::now());
    event.original.payload = move(original.payload);
    publish_event(move(event));
    output.insert(output.end(), result.output.begin(), result.output.end());
    if (result.step == InterceptionStep::Held) {
        schedule_interception_timeout();
        const auto& head = *interception.head();
        publish_event(play_event_source.make_interception_event(head.context, head.packet.identifier, head.sequence, "held", interception.queued_frames(), interception.queued_bytes()));
    } else if (result.step == InterceptionStep::TimeoutForward || result.step == InterceptionStep::OverflowForward) {
        cancel_interception_timeout();
        publish_event(play_event_source.make_interception_event(context, old_identifier, old_sequence, result.step == InterceptionStep::TimeoutForward ? "timeout_forward" : "overflow_forward", old_frames, old_bytes));
    }
}

std::string ProxySession::release_interception(std::uint64_t sequence, bool drop, std::string action) {
    if (!interception.head() || interception.head()->sequence != sequence) return "Held sequence no longer matches; select the current held packet again.";
    if (!can_inject()) {
        close_connection();
        return "Interception context changed; session closed.";
    }
    const auto context = interception.head()->context;
    const auto identifier = interception.head()->packet.identifier;
    const auto frames = interception.queued_frames();
    const auto bytes = interception.queued_bytes();
    const auto replacement = !drop && action == "forward" ? interception.edited() : std::optional<MinecraftPacket>{};
    auto plaintext = !drop && action == "forward" ? interception.forward(sequence, compression_threshold) : interception.release(sequence, drop);
    if (!plaintext) return plaintext.error();
    cancel_interception_timeout();
    vector<std::byte> encrypted_output;
    if (!plaintext->empty()) {
        auto& queue = context.direction == PacketDirection::ClientToServer ? server_writes : client_writes;
        auto& cipher = context.direction == PacketDirection::ClientToServer ? agent_server_encryptor : agent_client_encryptor;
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
    auto decision = play_event_source.make_interception_event(context, identifier, sequence, replacement ? "forward_edited" : move(action), frames, bytes);
    decision.interception->replacement = replacement;
    const auto release_sequence = decision.sequence;
    publish_event(move(decision));
    if (!encrypted_output.empty()) {
        queue_write(context.direction, move(encrypted_output), [this, context, identifier, sequence, release_sequence](const error_code& error, size_t count) {
            auto& byte_count = context.direction == PacketDirection::ClientToServer ? client_to_server_byte_count : server_to_client_byte_count;
            byte_count += count;
            publish_event(play_event_source.make_delivery_event(release_sequence, context, identifier, !error, error ? error.message() : "", sequence));
            if (error) close_connection();
        });
    }
    if (drop && plaintext->empty()) return "Held packet dropped; no followers to forward. Interception disarmed.";
    if (replacement) return "Edited held packet and unchanged followers queued. Interception disarmed; Minecraft acceptance is not confirmed.";
    return drop ? "Held packet dropped; later buffered packets queued unchanged. Interception disarmed." : "Held packet and buffered followers queued unchanged. Interception disarmed; Minecraft acceptance is not confirmed.";
}

std::string ProxySession::interception_command(const InterceptionCommand& command) {
    if (script_replacement.active()) return "A script replacement is armed. Stop the script before manual interception.";
    if (interception.expired(PacketInterception::Clock::now())) release_interception(interception.head()->sequence, false, "timeout_forward");
    if (!can_inject()) return "Interception requires an active encrypted protocol-772 Play session.";
    switch (command.action) {
        case InterceptionAction::Arm: {
            const auto armed = interception.arm(command.direction, command.identifier, std::chrono::milliseconds(command.timeout_ms));
            if (!armed) return armed.error();
            return "One-shot interception armed. Timeout or queue overflow forwards unchanged and disarms. Matching uses the outgoing packet after automatic transforms.";
        }
        case InterceptionAction::Disable:
            if (interception.head()) return release_interception(interception.head()->sequence, false, "disabled_forward");
            interception.clear();
            return "Interception disabled.";
        case InterceptionAction::Forward:
            return release_interception(command.sequence, false, "forward");
        case InterceptionAction::Drop:
            return release_interception(command.sequence, true, "drop");
        case InterceptionAction::Edit:
        case InterceptionAction::EditField:
        case InterceptionAction::Reset:
            break;
        default:
            return "Unsupported interception action.";
    }
    if (!interception.head() || interception.head()->sequence != command.sequence) {
        return "Held sequence no longer matches; select the current held packet again.";
    }
    std::expected<void, std::string> result;
    if (command.action == InterceptionAction::Edit) result = interception.edit(command.sequence, command.payload);
    else if (command.action == InterceptionAction::EditField) result = interception.edit_field(command.sequence, command.expression);
    else result = interception.reset(command.sequence);
    if (!result) return result.error();
    if (command.action == InterceptionAction::Reset) return "Held edits reset. Nothing sent.";
    return "Held edit saved locally. Only explicit Forward sends edits; timeout/overflow/disable forwards the original.";
}

}
