// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "TestSupport.hpp"
#include "ui/TuiTestSupport.hpp"
#include "control/DraftWorkspace.hpp"
#include "events/PlayPacketEvent.hpp"

namespace m1tmc::test::tui {

using std::byte;
using std::expected;
using std::string;
using std::uint64_t;
using std::unexpected;

inline PlayPacketEvent packet(std::uint64_t sequence, PacketDirection direction, std::int32_t identifier, std::size_t bytes = 2) {
    PlayPacketEvent event;
    event.sequence = sequence;
    event.original.context = {MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, direction};
    event.original.identifier = identifier;
    event.original.payload.assign(bytes, byte{0});

    return event;
}

struct DraftFixture {
    m1tmc::PacketDraftStore store;
    std::deque<m1tmc::DraftSendStatus> sends;

    unsigned int sent = 0;
    std::uint64_t sequence = 100;

    DraftWorkspaceAccess access() {
        DraftWorkspaceAccess result;
        result.snapshot = [this](uint64_t) {
            return DraftWorkspaceSnapshot{store.snapshot(), sends};
        };
        result.create = [this](uint64_t, const PacketHistoryEntry& entry) {
            return store.create(entry);
        };
        result.change = [this](uint64_t, const DraftCommand& command) -> expected<void, string> {
            switch (command.action) {
                case DraftAction::EditField:
                    return store.edit_field(command.id, command.expression);
                case DraftAction::Edit:
                    return store.edit(command.id, command.payload);
                case DraftAction::Reset:
                    return store.reset(command.id);
                case DraftAction::Delete:
                    if (!store.erase(command.id)) {
                        return unexpected("Missing draft.");
                    }

                    return {};
            }

            return unexpected("Unexpected draft action.");
        };
        result.send = [this](uint64_t, uint64_t id) -> expected<uint64_t, string> {
            if (!store.find(id)) {
                return unexpected("Missing draft.");
            }
            ++sent;

            PlayPacketEvent queued = packet(++sequence, PacketDirection::ClientToServer, 0x34);
            queued.injected = true;
            queued.draft_id = id;
            m1tmc::track_draft_send(sends, queued);

            PlayPacketEvent delivered;
            delivered.delivery = m1tmc::PlayPacketDelivery{sequence, true, {}};
            m1tmc::track_draft_send(sends, delivered);

            return sequence;
        };
        return result;
    }
};

}
