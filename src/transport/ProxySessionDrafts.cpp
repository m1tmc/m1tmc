// SPDX-License-Identifier: MPL-2.0

#include "transport/ProxySession.hpp"

namespace m1tmc {

using std::expected;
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
    if (connection_closed || entry.context.protocol_version != client_protocol_version || entry.context.state != protocol_state) {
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

expected<uint64_t, string> ProxySession::stage_mutation(string_view batch_id, size_t index) {
    const auto batch = mutation_snapshot(batch_id);
    if (!batch) {
        return unexpected(batch.error());
    }
    return mutation_workspace.stage(packet_drafts, batch_id, index);
}

}
