// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "control/PacketDraftStore.hpp"

#include <deque>
#include <functional>

namespace m1tmc {

enum class DraftAction { Edit, EditField, Reset, Delete };

struct DraftCommand {
    DraftAction action;
    std::uint64_t id;
    std::vector<std::byte> payload;
    std::string expression = {};
};

struct DraftSendStatus {
    std::uint64_t sequence;
    std::uint64_t draft_id;
    std::optional<bool> written;
    std::string error;
};

struct DraftWorkspaceSnapshot {
    std::vector<PacketDraft> drafts;
    std::deque<DraftSendStatus> sends;
};

struct DraftWorkspaceAccess {
    std::function<DraftWorkspaceSnapshot(std::uint64_t)> snapshot;
    std::function<std::expected<std::uint64_t, std::string>(std::uint64_t, const PacketHistoryEntry&)> create;
    std::function<std::expected<void, std::string>(std::uint64_t, const DraftCommand&)> change;
    std::function<std::expected<std::uint64_t, std::string>(std::uint64_t, std::uint64_t)> send;
};

void track_draft_send(std::deque<DraftSendStatus>& sends, const PlayPacketEvent& event);

}
