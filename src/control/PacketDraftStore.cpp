#include "control/PacketInspection.hpp"
#include "control/PacketDraftStore.hpp"
#include "control/PacketInjection.hpp"
#include "protocol/PacketFieldEditor.hpp"

#include <algorithm>
#include <iomanip>
#include <limits>
#include <sstream>
#include <utility>

namespace m1tmc {

using std::byte;
using std::expected;
using std::min;
using std::max;
using std::move;
using std::nullopt;
using std::numeric_limits;
using std::optional;
using std::ostringstream;
using std::size_t;
using std::string;
using std::uint64_t;
using std::unexpected;
using std::vector;
using std::hex;
using std::dec;
using std::setfill;
using std::setw;
using std::to_integer;

PacketDraftStore::PacketDraftStore(size_t maximum_drafts, size_t maximum_bytes) : maximum_drafts(maximum_drafts), maximum_bytes(maximum_bytes) {}

expected<uint64_t, string> PacketDraftStore::create(const PacketHistoryEntry& entry) {
    if (drafts.size() >= maximum_drafts || entry.packet.payload.size() > 65536 || 2 * entry.packet.payload.size() > maximum_bytes - retained_bytes) {
        return unexpected("Draft capacity exceeded; delete a draft or reduce its payload size.");
    }
    if (next_id == numeric_limits<uint64_t>::max()) {
        return unexpected("Draft IDs exhausted.");
    }
    const auto encoded = encode_injected_packet(entry.packet, entry.context, nullopt);
    if (!encoded) {
        return unexpected(encoded.error());
    }
    const auto id = next_id++;
    drafts.emplace(id, PacketDraft{id, entry.sequence, entry.context, entry.packet, entry.packet.payload});
    retained_bytes += 2 * entry.packet.payload.size();
    return id;
}

expected<void, string> PacketDraftStore::edit(uint64_t id, const vector<byte>& payload) {
    const auto found = drafts.find(id);
    if (found == drafts.end()) {
        return unexpected("Draft does not exist in this session.");
    }
    auto& draft = found->second;
    const auto other_bytes = retained_bytes - draft.original_payload.size() - max(draft.original_payload.size(), draft.packet.payload.size());
    if (payload.size() > 65536 || draft.original_payload.size() + max(draft.original_payload.size(), payload.size()) > maximum_bytes - other_bytes) {
        return unexpected("Draft payload exceeds its size or storage limit.");
    }
    MinecraftPacket replacement{draft.packet.identifier, payload};
    const auto encoded = encode_injected_packet(replacement, draft.context, nullopt);
    if (!encoded) {
        return unexpected(encoded.error());
    }
    draft.packet = move(replacement);
    retained_bytes = other_bytes + draft.original_payload.size() + max(draft.original_payload.size(), payload.size());
    return {};
}

expected<void, string> PacketDraftStore::edit_field(uint64_t id, std::string_view expression) {
    const auto found = drafts.find(id);
    if (found == drafts.end()) return unexpected("Draft does not exist in this session.");
    const auto payload = edit_packet_field(found->second.packet, found->second.context, expression);
    if (!payload) return unexpected(payload.error());
    return edit(id, *payload);
}

optional<PacketDraft> PacketDraftStore::find(uint64_t id) const {
    const auto found = drafts.find(id);
    return found == drafts.end() ? nullopt : optional<PacketDraft>(found->second);
}

bool PacketDraftStore::erase(uint64_t id) {
    const auto found = drafts.find(id);
    if (found == drafts.end()) {
        return false;
    }
    retained_bytes -= found->second.original_payload.size() + max(found->second.original_payload.size(), found->second.packet.payload.size());
    drafts.erase(found);
    return true;
}

vector<PacketDraft> PacketDraftStore::snapshot() const {
    vector<PacketDraft> result;
    for (const auto& [id, draft] : drafts) result.push_back(draft);
    return result;
}

string PacketDraftStore::list() const {
    ostringstream output;
    output << drafts.size() << " drafts, " << retained_bytes << " reserved payload bytes (original + editable, including reset space). Drafts expire when this session closes.\n";
    for (const auto& [id, draft] : drafts) {
        output << id << " source=" << draft.source_sequence << ' ' << (draft.context.direction == PacketDirection::ClientToServer ? "c2s" : "s2c") << " id=0x" << hex << draft.packet.identifier << dec << " name=" << packet_name(draft.packet, draft.context) << " bytes=" << draft.packet.payload.size() << '\n';
    }
    return output.str();
}

string PacketDraftStore::inspect(uint64_t id) const {
    const auto draft = find(id);
    if (!draft) {
        return "Draft does not exist in this session.";
    }
    ostringstream output;
    output << "Draft " << id << ", source sequence " << draft->source_sequence << ", " << (draft->context.direction == PacketDirection::ClientToServer ? "c2s" : "s2c") << ", protocol " << draft->context.protocol_version << ", id=0x" << hex << draft->packet.identifier << dec << ", " << draft->packet.payload.size() << " bytes\n";
    output << describe_packet(draft->packet, draft->context);
    return output.str();
}

expected<void, string> PacketDraftStore::reset(uint64_t id) {
    const auto found = drafts.find(id);
    if (found == drafts.end()) {
        return unexpected("Draft does not exist in this session.");
    }
    return edit(id, found->second.original_payload);
}

string PacketDraftStore::compare(uint64_t id) const {
    const auto draft = find(id);
    if (!draft) {
        return "Draft does not exist in this session.";
    }
    const MinecraftPacket original{draft->packet.identifier, draft->original_payload};
    return "Original:\n" + describe_packet(original, draft->context) + "\nEdited:\n" + describe_packet(draft->packet, draft->context) + "\n" + compare_packet_payloads(draft->original_payload, draft->packet.payload);
}

}
