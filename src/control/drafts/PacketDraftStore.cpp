// SPDX-License-Identifier: MPL-2.0

#include "control/PacketDraftStore.hpp"

#include "control/PacketInjection.hpp"
#include "protocol/PacketFieldEditor.hpp"

#include <algorithm>
#include <limits>
#include <utility>

namespace m1tmc {

using std::byte;
using std::expected;
using std::max;
using std::move;
using std::nullopt;
using std::numeric_limits;
using std::optional;
using std::size_t;
using std::string;
using std::string_view;
using std::uint64_t;
using std::unexpected;
using std::vector;

namespace {

size_t reserved_draft_bytes(size_t original_size, size_t current_size) {
    return original_size + max(original_size, current_size);
}

}

PacketDraftStore::PacketDraftStore(size_t maximum_drafts, size_t maximum_bytes) : maximum_drafts(maximum_drafts), maximum_bytes(maximum_bytes) {
}

expected<uint64_t, string> PacketDraftStore::create(const PacketHistoryEntry& entry) {
    const size_t payload_size = entry.packet.payload.size();
    const size_t required_bytes = reserved_draft_bytes(payload_size, payload_size);

    if (drafts.size() >= maximum_drafts || payload_size > MAXIMUM_PAYLOAD_BYTES || required_bytes > maximum_bytes - retained_bytes) {
        return unexpected("Draft capacity exceeded; delete a draft or reduce its payload size.");
    }

    if (next_id == numeric_limits<uint64_t>::max()) {
        return unexpected("Draft IDs exhausted.");
    }

    const auto encoded = encode_injected_packet(entry.packet, entry.context, nullopt);

    if (!encoded) {
        return unexpected(encoded.error());
    }

    const uint64_t id = next_id++;
    PacketDraft draft{id, entry.sequence, entry.context, entry.packet, entry.packet.payload};
    drafts.emplace(id, move(draft));
    retained_bytes += required_bytes;

    return id;
}

expected<void, string> PacketDraftStore::edit(uint64_t id, const vector<byte>& payload) {
    const auto found = drafts.find(id);

    if (found == drafts.end()) {
        return unexpected("Draft does not exist in this session.");
    }

    PacketDraft& draft = found->second;
    const size_t original_size = draft.original_payload.size();
    const size_t current_bytes = reserved_draft_bytes(original_size, draft.packet.payload.size());
    const size_t other_draft_bytes = retained_bytes - current_bytes;
    const size_t required_bytes = reserved_draft_bytes(original_size, payload.size());

    if (payload.size() > MAXIMUM_PAYLOAD_BYTES || required_bytes > maximum_bytes - other_draft_bytes) {
        return unexpected("Draft payload exceeds its size or storage limit.");
    }

    MinecraftPacket replacement{draft.packet.identifier, payload};
    const auto encoded = encode_injected_packet(replacement, draft.context, nullopt);

    if (!encoded) {
        return unexpected(encoded.error());
    }

    draft.packet = move(replacement);
    retained_bytes = other_draft_bytes + required_bytes;

    return {};
}

expected<void, string> PacketDraftStore::edit_field(uint64_t id, string_view expression) {
    const auto found = drafts.find(id);

    if (found == drafts.end()) {
        return unexpected("Draft does not exist in this session.");
    }

    const PacketDraft& draft = found->second;
    const auto payload = edit_packet_field(draft.packet, draft.context, expression);

    if (!payload) {
        return unexpected(payload.error());
    }

    return edit(id, *payload);
}

bool PacketDraftStore::erase(uint64_t id) {
    const auto found = drafts.find(id);

    if (found == drafts.end()) {
        return false;
    }

    const PacketDraft& draft = found->second;
    retained_bytes -= reserved_draft_bytes(draft.original_payload.size(), draft.packet.payload.size());
    drafts.erase(found);

    return true;
}

expected<void, string> PacketDraftStore::reset(uint64_t id) {
    const auto found = drafts.find(id);

    if (found == drafts.end()) {
        return unexpected("Draft does not exist in this session.");
    }

    return edit(id, found->second.original_payload);
}

optional<PacketDraft> PacketDraftStore::find(uint64_t id) const {
    const auto found = drafts.find(id);

    if (found == drafts.end()) {
        return nullopt;
    }

    return found->second;
}

vector<PacketDraft> PacketDraftStore::snapshot() const {
    vector<PacketDraft> result;
    result.reserve(drafts.size());

    for (const auto& [id, draft] : drafts) {
        result.push_back(draft);
    }

    return result;
}

}
