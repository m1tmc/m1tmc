// SPDX-License-Identifier: MPL-2.0

#include "transport/ProxySession.hpp"

#include "control/PacketInjection.hpp"
#include "protocol/play/PlayPacketName.hpp"

#include <utility>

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

expected<PacketVariantBatch, string> ProxySession::generate_variants(uint64_t id, const PacketVariationSettings& recipe) {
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

    return variation_workspace.generate(packet_drafts, id, recipe);
}

expected<uint64_t, string> ProxySession::stage_variant(string_view batch_id, size_t index) {
    const auto batch = variant_snapshot(batch_id);

    if (!batch) {
        return unexpected(batch.error());
    }

    return variation_workspace.stage(packet_drafts, batch_id, index);
}

expected<PacketVariantBatch, string> ProxySession::variant_snapshot(string_view batch_id) const {
    if (connection_closed) {
        return unexpected("Session is no longer active.");
    }

    const optional<PacketVariantBatch>& batch = variation_workspace.snapshot();

    if (!batch || batch->id != batch_id) {
        return unexpected("Packet variants no longer match the active session.");
    }

    const PacketContext& context = batch->source.context;

    if (context.protocol_version != client_protocol_version || context.state != protocol_state) {
        return unexpected("Packet variation context no longer matches the active session.");
    }

    return *batch;
}

expected<uint64_t, string> ProxySession::queue_injected_packet(const MinecraftPacket& packet, PacketDirection direction, optional<uint64_t> replay_of, optional<uint64_t> draft_id) {
    if (!can_inject()) {
        return unexpected("Custom packet transmission requires an active encrypted Play session with a supported protocol.");
    }

    if (interception.blocks(direction)) {
        return unexpected("Forward or drop the held packet before sending in this direction.");
    }

    const PacketContext context{*client_protocol_version, protocol_state, direction};
    auto frame = encode_injected_packet(packet, context, compression_threshold);

    if (!frame) {
        return unexpected(frame.error());
    }

    if (direction == PacketDirection::ClientToServer) {
        const auto name = get_play_packet_name(packet.identifier, context);
        if (name && minecraft.menu.local(context.protocol_version, *name, packet.payload)) {
            return unexpected("A local menu interaction cannot be sent to the server.");
        }
        if (name && minecraft.local_interaction(*name, packet.payload)) {
            return unexpected("A local world visual cannot be targeted on the server.");
        }
    }

    optional<MinecraftInterface> previous;
    if (direction == PacketDirection::ServerToClient) {
        previous = minecraft;
        std::vector<std::byte> prefix;
        const auto name = get_play_packet_name(packet.identifier, context);
        if (name != "update_time" && name != "game_state_change") {
            if (observe_interface(context, packet.identifier, packet.payload, prefix)) {
                frame->clear();
            }
        }
        frame->insert(frame->begin(), prefix.begin(), prefix.end());
    }
    auto& destination = outbound(direction);

    if (!destination.queue.can_push(frame->size())) {
        if (previous) {
            minecraft = std::move(*previous);
        }
        return unexpected("Cannot send a custom packet. The output queue is full.");
    }

    auto encrypted = destination.encryptor->process(*frame);

    if (!encrypted) {
        close_connection();

        return unexpected("Could not encrypt the custom packet. Session closed.");
    }

    auto event = play_event_source.make_injected_event(packet, context);
    event.replay_of = replay_of;
    event.draft_id = draft_id;
    const uint64_t sequence = event.sequence;
    const auto queued = queue_packet_write(std::move(event), std::move(*encrypted));

    if (!queued) {
        return unexpected(queued.error());
    }

    return sequence;
}

}
