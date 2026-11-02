// SPDX-License-Identifier: MPL-2.0

#include "codec/MinecraftFrameEncoder.hpp"
#include "control/PacketInjection.hpp"
#include "protocol/MinecraftPacketDecoder.hpp"
#include "protocol/ProtocolVersion.hpp"
#include "transport/ProxySession.hpp"

#include <algorithm>
#include <iostream>
#include <syncstream>
#include <utility>

namespace m1tmc {

using boost::system::error_code;
using std::byte;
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
        if (!error && session->interception.head() && session->interception.head()->sequence == sequence &&
            session->interception.deadline() == deadline) {
            session->expire_interception();
        }
    });
}

expected<void, string> ProxySession::arm_script_replacement(
    const PacketReplacementRequest& packet, PacketDirection direction, uint64_t timeout_ms, ReplacementCompletion completion, ExecutionPermission permission) {
    const auto armed = add_script_replacement(packet, direction, timeout_ms, "Experiment script", move(completion), move(permission), false);
    if (!armed) {
        return unexpected(armed.error());
    }
    return {};
}

expected<uint64_t, string> ProxySession::arm_interception_rule(
    const PacketReplacementRequest& packet, PacketDirection direction, uint64_t timeout_ms, string name, ExecutionPermission permission) {
    if (!packet.rule || name.empty() || name.size() > 96 || name.find_first_of("\r\n\t") != string::npos) {
        return unexpected("A native rule requires an immutable compiled rule and a name of 1..96 bytes.");
    }
    return add_script_replacement(packet, direction, timeout_ms, move(name), {}, move(permission), true);
}

bool ProxySession::script_replacement_active() const {
    return std::any_of(script_replacements.begin(), script_replacements.end(), [](const auto& rule) { return rule.packet.active(); });
}

expected<uint64_t, string> ProxySession::add_script_replacement(const PacketReplacementRequest& packet, PacketDirection direction, uint64_t timeout_ms,
    string name, ReplacementCompletion completion, ExecutionPermission permission, bool managed) {
    expire_script_replacement();
    if (!can_inject()) {
        return unexpected("Replacement requires an active encrypted Play session with a supported protocol.");
    }
    if (interception.armed() || interception.head()) {
        return unexpected("Manual interception is active; disable it before a script replacement.");
    }
    const auto active = std::count_if(script_replacements.begin(), script_replacements.end(), [](const auto& rule) { return rule.packet.active(); });
    if (static_cast<size_t>(active) >= MAXIMUM_INTERCEPTION_RULES) {
        return unexpected("At most four interception rules may be active per session.");
    }
    if (active && (!managed || std::any_of(script_replacements.begin(), script_replacements.end(), [](const auto& rule) {
            return rule.packet.active() && !rule.managed;
        }))) {
        return unexpected("An experiment replacement is exclusive; stop it before arming native rules.");
    }
    const PacketContext context{*client_protocol_version, protocol_state, direction};
    ScriptReplacement entry;
    const auto allowed = permission ? permission : std::make_shared<std::atomic<bool>>(true);
    const auto armed = entry.packet.arm(packet, context, timeout_ms, PacketReplacement::Clock::now(), allowed);
    if (!armed) {
        return unexpected(armed.error());
    }
    entry.managed = managed;
    entry.completion = move(completion);
    entry.view.id = ++next_replacement;
    entry.view.protocol_generation = protocol_generation;
    entry.view.name = move(name);
    entry.view.context = context;
    entry.view.identifier = packet.packet.identifier;
    entry.view.continuous = packet.rule && packet.rule->continuous;
    entry.view.active = true;
    entry.view.decision = packet.rule ? packet.rule->decision : "modify";
    entry.view.message = "Armed; first true predicate wins. Decisions do not confirm socket writes or acceptance.";
    if (managed) {
        entry.view.permission = allowed;
    }
    while (script_replacements.size() >= 16) {
        const auto old = std::find_if(script_replacements.begin(), script_replacements.end(), [](const auto& rule) { return !rule.packet.active(); });
        script_replacements.erase(old);
    }
    const auto id = entry.view.id;
    script_replacements.push_back(move(entry));
    schedule_script_replacement_timeout();
    return id;
}

void ProxySession::schedule_script_replacement_timeout() {
    if (interception.armed() || interception.head()) {
        return;
    }
    auto deadline = PacketReplacement::Clock::time_point::max();
    for (const auto& rule : script_replacements) {
        if (rule.packet.active()) {
            deadline = std::min(deadline, rule.packet.deadline());
        }
    }
    cancel_interception_timeout();
    if (connection_closed || deadline == PacketReplacement::Clock::time_point::max()) {
        return;
    }
    interception_timer.expires_at(deadline);
    const shared_ptr<ProxySession> session = shared_from_this();
    interception_timer.async_wait([session](const error_code& error) {
        if (!error) {
            session->expire_script_replacement();
        }
    });
}

void ProxySession::expire_script_replacement(PacketReplacement::Clock::time_point now) {
    vector<ReplacementCompletion> completions;
    bool changed = false;
    for (auto& rule : script_replacements) {
        if (!rule.packet.active()) {
            continue;
        }
        const bool cancelled = rule.view.permission && !rule.view.permission->load();
        const bool invalid = !can_inject() || rule.view.protocol_generation != protocol_generation || rule.view.context.state != protocol_state ||
            rule.view.context.protocol_version != client_protocol_version;
        if (!cancelled && !invalid && now < rule.packet.deadline()) {
            continue;
        }
        changed = true;
        rule.packet.cancel();
        rule.view.active = false;
        rule.view.message = invalid ? "Revoked; session or protocol generation changed."
            : cancelled             ? "Disarmed; source or permission invalidated."
                                    : "Expired before a qualifying packet arrived.";
        if (rule.view.permission) {
            rule.view.permission->store(false);
        }
        if (rule.completion) {
            completions.push_back(move(rule.completion));
        }
    }
    if (changed) {
        schedule_script_replacement_timeout();
    }
    for (auto& completion : completions) {
        completion(unexpected("Replacement expired or was cancelled; packet forwarding remains unchanged."));
    }
}

void ProxySession::cancel_script_replacement() {
    for (auto& rule : script_replacements) {
        if (!rule.managed) {
            rule.packet.cancel();
            rule.completion = {};
            rule.view.active = false;
            rule.view.message = "Stopped.";
        }
    }
    schedule_script_replacement_timeout();
}

void ProxySession::disarm_interception_rule(uint64_t id) {
    for (auto& rule : script_replacements) {
        if (rule.managed && rule.packet.active() && (!id || rule.view.id == id)) {
            rule.view.permission->store(false);
            rule.packet.cancel();
            rule.view.active = false;
            rule.view.message = "Disarmed explicitly.";
        }
    }
    schedule_script_replacement_timeout();
}

vector<ReplacementCompletion> ProxySession::cancel_script_replacements(const string& reason) {
    vector<ReplacementCompletion> completions;
    for (auto& rule : script_replacements) {
        if (!rule.packet.active()) {
            continue;
        }
        rule.packet.cancel();
        rule.view.active = false;
        rule.view.message = reason;
        if (rule.view.permission) {
            rule.view.permission->store(false);
        }
        if (rule.completion) {
            completions.push_back(move(rule.completion));
        }
    }
    cancel_interception_timeout();
    return completions;
}

vector<PacketReplacementSnapshot> ProxySession::interception_rules() {
    expire_script_replacement();
    vector<PacketReplacementSnapshot> result;
    for (const auto& rule : script_replacements) {
        if (rule.managed) {
            auto view = rule.view;
            if (view.active && !view.continuous) {
                view.remaining_ms = max<int64_t>(0, duration_cast<milliseconds>(rule.packet.deadline() - PacketReplacement::Clock::now()).count());
            }
            result.push_back(move(view));
        }
    }
    return result;
}

void ProxySession::stage_interception(PlayPacketEvent event, vector<byte> frame, vector<byte>& output) {
    const PacketDirection direction = event.original.context.direction;
    const bool manual_active = interception.armed() || interception.head();
    if (!script_replacement_active() && (!manual_active || direction != interception.direction())) {
        publish_event(move(event));
        if (!connection_closed) {
            output.insert(output.end(), frame.begin(), frame.end());
        }
        return;
    }

    const MinecraftPacket outgoing{event.original.identifier, event.original.payload};
    if (script_replacement_active()) {
        stage_script_replacement(move(event), outgoing, move(frame), output);
    } else {
        stage_manual_interception(move(event), outgoing, move(frame), output);
    }
}

void ProxySession::stage_script_replacement(PlayPacketEvent event, const MinecraftPacket& outgoing, vector<byte> frame, vector<byte>& output) {
    const PacketContext context = event.original.context;
    const uint64_t sequence = event.sequence;
    expire_script_replacement();
    PacketReplacementResult result;
    result.frame = move(frame);
    ReplacementCompletion completion;
    bool finished = false;
    for (auto& rule : script_replacements) {
        if (!rule.packet.active()) {
            continue;
        }
        auto offered = rule.packet.offer(outgoing, context, sequence, move(result.frame), compression_threshold, PacketReplacement::Clock::now(), &event);
        const bool selected = !rule.managed ? offered.completion.has_value() : offered.selected || (offered.completion && !*offered.completion);
        if (selected || !rule.packet.active()) {
            rule.view.active = rule.packet.active();
            finished = finished || !rule.view.active;
            if (offered.completion) {
                if (*offered.completion) {
                    ++rule.view.accepted;
                    rule.view.accepted_sequence = **offered.completion;
                    rule.view.message = rule.view.active ? "Armed; forwarding decision staged, acceptance unconfirmed."
                                                         : "Completed; forwarding decision staged, acceptance unconfirmed.";
                } else {
                    rule.view.failed = !rule.view.permission || rule.view.permission->load();
                    rule.view.message = offered.completion->error();
                }
                completion = rule.packet.active() ? rule.completion : move(rule.completion);
            }
            if (!rule.packet.active() && rule.view.permission) {
                rule.view.permission->store(false);
            }
        }
        result = move(offered);
        if (selected) {
            break;
        }
        result.completion.reset();
        result.decision.clear();
    }
    if (finished) {
        schedule_script_replacement_timeout();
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

void ProxySession::stage_manual_interception(PlayPacketEvent event, const MinecraftPacket& outgoing, vector<byte> frame, vector<byte>& output) {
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

    if (result.step == InterceptionStep::Held) {
        interception_generation = protocol_generation;
        interception_compression = compression_threshold;
    }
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
            auto decision = play_event_source.make_interception_event(
                head.context, head.packet.identifier, head.sequence, "held", interception.queued_frames(), interception.queued_bytes());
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

bool ProxySession::process_play_frame(
    const MinecraftFrame& wire_frame, const MinecraftFrame& packet_frame, const PacketContext& context, vector<byte>& output) {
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

    const bool queued = queue_write(context.direction, move(data), [this, context, identifier, sequence, held_sequence](const error_code& error, size_t count) {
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

expected<uint64_t, string> ProxySession::queue_injected_packet(
    const MinecraftPacket& packet, PacketDirection direction, optional<uint64_t> replay_of, optional<uint64_t> draft_id) {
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

bool ProxySession::interception_context_matches() const {
    return interception.head() && can_inject() && interception_generation == protocol_generation &&
        interception_compression == compression_threshold && interception.head()->context.protocol_version == client_protocol_version &&
        interception.head()->context.state == protocol_state;
}

string ProxySession::release_interception(uint64_t sequence, InterceptionRelease action) {
    if (!interception.head() || interception.head()->sequence != sequence) {
        return "Held sequence no longer matches; select the current held packet again.";
    }
    if (!interception_context_matches()) {
        close_connection();
        return "Interception context changed; session closed.";
    }

    const PacketContext context = interception.head()->context;
    const int32_t identifier = interception.head()->packet.identifier;
    const size_t frames = interception.queued_frames();
    const size_t bytes = interception.queued_bytes();
    const bool drop = action == InterceptionRelease::Drop;
    const bool selective = interception.policy() == InterceptionPolicy::SelectedOnly;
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

    if (selective) {
        if (drop) {
            return "Held packet dropped. Later packets were not held. Interception disarmed.";
        }
        return replacement ? "Edited held packet queued at the current stream position; Minecraft acceptance is not confirmed."
                           : "Original held packet queued at the current stream position; Minecraft acceptance is not confirmed.";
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
    expire_script_replacement();
    if (script_replacement_active()) {
        return "A script replacement is armed. Stop the script before manual interception.";
    }
    expire_interception();
    if (!can_inject()) {
        return "Interception requires an active encrypted Play session with a supported protocol.";
    }
    if (command.expected_revision &&
        (!interception.head() || interception.head()->sequence != command.sequence || interception.revision() != *command.expected_revision)) {
        return "Held packet changed or expired. Review the current hold; nothing was applied.";
    }

    expected<void, string> result;
    switch (command.action) {
        case InterceptionAction::Arm: {
            const PacketContext context{*client_protocol_version, protocol_state, command.direction};
            if (is_play_state_transition_packet(command.identifier, context)) {
                return "Protocol state-transition packets cannot be held or edited.";
            }
            const optional<milliseconds> timeout = command.hold_mode == InterceptionHoldMode::UntilReleased
                ? std::nullopt : optional<milliseconds>{milliseconds(command.timeout_ms)};
            const auto armed = interception.arm(command.direction, command.identifier, timeout, command.policy);
            if (!armed) {
                return armed.error();
            }
            cancel_interception_timeout();
            return "One-shot interception armed. A configured timeout or queue overflow forwards unchanged and disarms. Matching uses the outgoing packet before interception.";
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
        return "Held edits reset. Nothing sent.";
    }
    return "Held edit saved locally. Only explicit Forward sends edits; timeout/overflow/disable forwards the original.";
}

}
