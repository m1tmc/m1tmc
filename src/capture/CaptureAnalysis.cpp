#include "capture/CaptureAnalysis.hpp"
#include "control/PacketInspection.hpp"

#include <algorithm>
#include <iomanip>
#include <limits>
#include <sstream>

namespace m1tmc {

using std::byte;
using std::size_t;
using std::string;
using std::string_view;
using std::to_string;
using std::uint64_t;
using std::unexpected;
using std::vector;

std::expected<CaptureBytePattern, string> parse_capture_byte_pattern(string_view text) {
    if (text.size() > 1024) return unexpected("Hex search input exceeds 1024 characters");
    CaptureBytePattern pattern;
    int high = -1;
    for (char value : text) {
        if (value == ' ' || value == '\t' || value == '\r' || value == '\n') continue;
        const int digit = value >= '0' && value <= '9' ? value - '0' : value >= 'a' && value <= 'f' ? value - 'a' + 10 : value >= 'A' && value <= 'F' ? value - 'A' + 10 : -1;
        if (digit < 0) return unexpected("Hex search requires hexadecimal byte pairs, without 0x prefixes");
        if (high < 0) high = digit;
        else { pattern.bytes.push_back(static_cast<byte>((high << 4) | digit)); high = -1; }
    }
    if (high >= 0 || pattern.bytes.empty() || pattern.bytes.size() > 256) return unexpected("Hex search requires 1..256 complete bytes");
    pattern.fallback.resize(pattern.bytes.size());
    for (size_t index = 1, prefix = 0; index < pattern.bytes.size(); ++index) {
        while (prefix && pattern.bytes[index] != pattern.bytes[prefix]) prefix = pattern.fallback[prefix - 1];
        if (pattern.bytes[index] == pattern.bytes[prefix]) ++prefix;
        pattern.fallback[index] = prefix;
    }
    return pattern;
}

string_view capture_payload_name(CapturePayloadSelection selection) {
    switch (selection) {
        case CapturePayloadSelection::Original: return "original";
        case CapturePayloadSelection::Result: return "result";
        case CapturePayloadSelection::Replacement: return "replacement";
        default: return "any";
    }
}

CaptureByteSearch search_capture_bytes(const CaptureRecord& record, const CaptureBytePattern& pattern, CapturePayloadSelection selection) {
    CaptureByteSearch result;
    if (pattern.bytes.empty() || pattern.fallback.size() != pattern.bytes.size()) return result;
    for (const auto source : {CapturePayloadSelection::Original, CapturePayloadSelection::Result, CapturePayloadSelection::Replacement}) {
        if (selection != CapturePayloadSelection::Any && selection != source) continue;
        const auto& packet = source == CapturePayloadSelection::Original ? record.original : source == CapturePayloadSelection::Replacement ? record.replacement : record.result_is_original ? record.original : record.result;
        if (!packet || !packet->payload) continue;
        result.searchable = true;
        size_t prefix = 0;
        for (size_t index = 0; index < packet->payload->size(); ++index) {
            while (prefix && (*packet->payload)[index] != pattern.bytes[prefix]) prefix = pattern.fallback[prefix - 1];
            if ((*packet->payload)[index] == pattern.bytes[prefix]) ++prefix;
            if (prefix == pattern.bytes.size()) { result.match = CaptureByteMatch{source, index + 1 - prefix}; return result; }
        }
    }
    return result;
}

CaptureObservation capture_observation(const CaptureRecord& record) {
    CaptureObservation observation;
    observation.context = record.context;
    observation.identifier = record.original ? record.original->identifier : record.fields["packet_id"].get<std::int32_t>();
    if (record.original) { observation.payload_size = record.original->payload_size; observation.has_payload = record.original->payload.has_value(); }
    const auto& event = record.event;
    observation.event = event == "play_packet_processed" ? 0 : event == "play_packet_injected" ? 1 : event == "play_packet_interception" ? 2 : event == "play_packet_delivery" ? 3 : 4;
    if (observation.event <= 1) {
        if (record.fields["processing_status"] != "ok") observation.outcome = CaptureOutcome::Error;
        else if (!record.fields["transform"].is_null()) {
            const auto& action = record.fields["transform"]["action"];
            observation.outcome = action == "modify" ? CaptureOutcome::Modify : action == "drop" ? CaptureOutcome::Drop : CaptureOutcome::Pass;
        }
    } else if (observation.event >= 3) observation.written = record.fields["delivery_status"] == "written";
    return observation;
}

void CaptureAnalysis::increase(uint64_t& target, uint64_t amount) {
    if (amount > std::numeric_limits<uint64_t>::max() - target) { target = std::numeric_limits<uint64_t>::max(); overflow = true; }
    else target += amount;
}

void CaptureAnalysis::accumulate(CapturePacketTotals& target, const CaptureObservation& record) {
    if (record.event == 0) increase(target.received); else increase(target.injected);
    increase(target.bytes, record.payload_size);
    if (!record.has_payload) increase(target.metadata);
    if (record.outcome == CaptureOutcome::Modify) increase(target.modified);
    if (record.outcome == CaptureOutcome::Drop) increase(target.dropped);
    if (record.outcome == CaptureOutcome::Error) increase(target.errors);
}

void CaptureAnalysis::add(const CaptureObservation& record) {
    if (record.event >= events.size()) return;
    increase(events[record.event]);
    if (record.event >= 3) { if (record.written) increase(written); else increase(failed); }
    if (record.event > 1) return;
    accumulate(total, record);
    const Key key{record.context.protocol_version, record.context.direction, record.identifier};
    if (!groups.contains(key) && groups.size() >= 4096) { group_limit = true; return; }
    accumulate(groups[key], record);
}

vector<string> CaptureAnalysis::lines(uint64_t offset, uint64_t limit) const {
    vector<string> output{
        "Statistics for matching records; packet groups use ORIGINAL IDs and payload sizes.",
        "Packets: received=" + to_string(total.received) + " injected=" + to_string(total.injected) + " original_payload_bytes=" + to_string(total.bytes) + " metadata_only=" + to_string(total.metadata),
        "Outcomes: modify=" + to_string(total.modified) + " drop=" + to_string(total.dropped) + " processing_errors=" + to_string(total.errors),
        "Lifecycle: interception=" + to_string(events[2]) + " injection_receipts=" + to_string(events[3]) + " release_receipts=" + to_string(events[4]),
        "Write receipts: written=" + to_string(written) + " failed=" + to_string(failed) + " (socket outcomes, not Minecraft acceptance).",
        "Result/replacement bytes and lifecycle events are not counted again as packets or payload bytes.",
        "Groups sorted by observed packet count; captured bytes exclude framing/compression/encryption."
    };
    vector<std::pair<Key, CapturePacketTotals>> ordered(groups.begin(), groups.end());
    std::sort(ordered.begin(), ordered.end(), [](const auto& left, const auto& right) {
        const uint64_t left_count = left.second.received + left.second.injected;
        const uint64_t right_count = right.second.received + right.second.injected;
        const auto a = std::pair{left_count < left.second.received, left_count};
        const auto b = std::pair{right_count < right.second.received, right_count};
        return a != b ? a > b : left.first < right.first;
    });
    uint64_t shown = 0;
    for (size_t index = 0; index < ordered.size(); ++index) {
        if (index < offset || shown == limit) continue;
        const auto& [key, counts] = ordered[index];
        const auto& [protocol, direction, identifier] = key;
        std::ostringstream line;
        line << "v" << protocol << ' ' << (direction == PacketDirection::ClientToServer ? "c2s" : "s2c") << " 0x" << std::hex << identifier << std::dec << ' ' << packet_name({identifier, {}}, {protocol, ProtocolState::Play, direction});
        line << " recv=" << counts.received << " injected=" << counts.injected << " bytes=" << counts.bytes << " metadata=" << counts.metadata << " modify=" << counts.modified << " drop=" << counts.dropped << " errors=" << counts.errors;
        output.push_back(line.str());
        ++shown;
    }
    output.push_back("Groups shown: " + to_string(shown) + "/" + to_string(groups.size()) + " (offset " + to_string(offset) + ").");
    if (group_limit) output.push_back("INCOMPLETE GROUP TABLE: 4096 group limit reached; overall totals still include all matching records.");
    if (overflow) output.push_back("INCOMPLETE TOTALS: counter overflow; affected counters were saturated.");
    return output;
}

}
