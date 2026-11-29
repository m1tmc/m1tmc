// SPDX-License-Identifier: MPL-2.0

#include "transport/ProxySession.hpp"

#include "control/PacketInjection.hpp"

#include <utility>

namespace m1tmc {

using std::expected;
using std::move;
using std::optional;
using std::size_t;
using std::string;
using std::string_view;
using std::uint64_t;
using std::unexpected;

DraftWorkspaceSnapshot ProxySession::draft_snapshot() const {
    return {packet_drafts.snapshot(), draft_sends};
}

expected<uint64_t, string> ProxySession::create_draft(const PacketHistoryEntry& entry) {
    if (connection_closed ||
        entry.context.protocol_version != client_protocol_version ||
        entry.context.state != protocol_state) {
        return unexpected("Packet context no longer matches the active session.");
    }

    return packet_drafts.create(entry);
}

expected<void, string> ProxySession::change_draft(const DraftCommand& command) {
    if (connection_closed) {
        return unexpected("Session is no longer active.");
    }

    switch (command.action) {
        case DraftAction::Edit:
            return packet_drafts.edit(command.id, command.payload);
        case DraftAction::EditField:
            return packet_drafts.edit_field(command.id, command.expression);
        case DraftAction::Reset:
            return packet_drafts.reset(command.id);
        case DraftAction::Delete:
            if (!packet_drafts.erase(command.id)) {
                return unexpected("Draft does not exist in this session.");
            }

            return {};
    }

    return unexpected("Unsupported draft action.");
}

expected<uint64_t, string> ProxySession::send_draft(uint64_t id) {
    if (connection_closed) {
        return unexpected("Session is no longer active.");
    }

    const optional<PacketDraft> draft = packet_drafts.find(id);

    if (!draft) {
        return unexpected("Draft does not exist in this session.");
    }

    const PacketContext& context = draft->context;

    if (context.protocol_version != client_protocol_version || context.state != protocol_state) {
        return unexpected("Draft context no longer matches the active session.");
    }

    return queue_injected_packet(draft->packet, context.direction, draft->source_sequence, draft->id);
}

expected<PacketMutationBatch, string> ProxySession::generate_mutations(uint64_t id, const PacketMutationRecipe& recipe) {
    if (connection_closed) {
        return unexpected("Session is no longer active.");
    }

    const optional<PacketDraft> draft = packet_drafts.find(id);

    if (!draft) {
        return unexpected("Draft does not exist in this session.");
    }

    const PacketContext& context = draft->context;

    if (context.protocol_version != client_protocol_version || context.state != protocol_state) {
        return unexpected("Draft context no longer matches the active session.");
    }

    return mutation_workspace.generate(packet_drafts, id, recipe);
}

expected<uint64_t, string> ProxySession::stage_mutation(string_view batch_id, size_t index) {
    const auto batch = mutation_snapshot(batch_id);

    if (!batch) {
        return unexpected(batch.error());
    }

    return mutation_workspace.stage(packet_drafts, batch_id, index);
}

expected<PacketMutationBatch, string> ProxySession::mutation_snapshot(string_view batch_id) const {
    if (connection_closed) {
        return unexpected("Session is no longer active.");
    }

    const optional<PacketMutationBatch>& batch = mutation_workspace.snapshot();

    if (!batch || batch->id != batch_id) {
        return unexpected("Mutation batch no longer matches the active session.");
    }

    const PacketContext& context = batch->source.context;

    if (context.protocol_version != client_protocol_version || context.state != protocol_state) {
        return unexpected("Mutation context no longer matches the active session.");
    }

    return *batch;
}

expected<uint64_t, string> ProxySession::queue_injected_packet(const MinecraftPacket& packet, PacketDirection direction, optional<uint64_t> replay_of, optional<uint64_t> draft_id) {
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

    auto& destination = outbound(direction);

    if (!destination.queue.can_push(frame->size())) {
        return unexpected("Injection rejected: output queue is full.");
    }

    auto encrypted = destination.encryptor->process(*frame);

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

}
