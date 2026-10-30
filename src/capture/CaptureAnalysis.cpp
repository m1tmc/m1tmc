// SPDX-License-Identifier: MPL-2.0

#include "capture/CaptureAnalysis.hpp"

#include "codec/Hex.hpp"
#include "control/PacketInspection.hpp"

#include <algorithm>
#include <iomanip>
#include <limits>
#include <span>
#include <sstream>

namespace m1tmc {

using std::byte;
using std::expected;
using std::size_t;
using std::string;
using std::string_view;
using std::to_string;
using std::uint64_t;
using std::unexpected;
using std::vector;

namespace {

constexpr size_t MAXIMUM_HEX_SEARCH_CHARACTERS = 1024;
constexpr size_t MAXIMUM_HEX_SEARCH_BYTES = 256;
constexpr size_t MAXIMUM_ANALYSIS_GROUPS = 4096;

constexpr unsigned int processed_event = 0;
constexpr unsigned int injected_event = 1;
constexpr unsigned int interception_event = 2;
constexpr unsigned int delivery_event = 3;
constexpr unsigned int interception_delivery_event = 4;

unsigned int event_index(string_view event) {
    if (event == "play_packet_processed") {
        return processed_event;
    }
    if (event == "play_packet_injected") {
        return injected_event;
    }
    if (event == "play_packet_interception") {
        return interception_event;
    }
    if (event == "play_packet_delivery") {
        return delivery_event;
    }
    return interception_delivery_event;
}

bool valid_fallback_table(const CaptureBytePattern& pattern) {
    if (pattern.bytes.empty() || pattern.fallback.size() != pattern.bytes.size()) {
        return false;
    }
    for (size_t index = 0; index < pattern.fallback.size(); ++index) {
        if (pattern.fallback[index] > index) {
            return false;
        }
    }
    return true;
}

std::optional<size_t> find_pattern(std::span<const byte> payload, const CaptureBytePattern& pattern) {
    size_t matched_bytes = 0;
    for (size_t index = 0; index < payload.size(); ++index) {
        while (matched_bytes && payload[index] != pattern.bytes[matched_bytes]) {
            matched_bytes = pattern.fallback[matched_bytes - 1];
        }
        if (payload[index] == pattern.bytes[matched_bytes]) {
            ++matched_bytes;
        }
        if (matched_bytes == pattern.bytes.size()) {
            return index + 1 - matched_bytes;
        }
    }
    return {};
}

}

expected<CaptureBytePattern, string> parse_capture_byte_pattern(string_view text) {
    if (text.size() > MAXIMUM_HEX_SEARCH_CHARACTERS) {
        return unexpected("Hex search input exceeds 1024 characters");
    }
    CaptureBytePattern pattern;
    int high_nibble = -1;
    for (char value : text) {
        if (value == ' ' || value == '\t' || value == '\r' || value == '\n') {
            continue;
        }
        const int digit = hexadecimal_digit(value);
        if (digit < 0) {
            return unexpected("Hex search requires hexadecimal byte pairs, without 0x prefixes");
        }
        if (high_nibble < 0) {
            high_nibble = digit;
        } else {
            pattern.bytes.push_back(static_cast<byte>((high_nibble << 4) | digit));
            high_nibble = -1;
        }
    }
    if (high_nibble >= 0 || pattern.bytes.empty() || pattern.bytes.size() > MAXIMUM_HEX_SEARCH_BYTES) {
        return unexpected("Hex search requires 1..256 complete bytes");
    }

    return make_capture_byte_pattern(pattern.bytes);
}

expected<CaptureBytePattern, string> make_capture_byte_pattern(std::span<const byte> bytes) {
    if (bytes.empty() || bytes.size() > 4096) {
        return unexpected("Byte search requires 1..4096 bytes");
    }
    CaptureBytePattern pattern;
    pattern.bytes.assign(bytes.begin(), bytes.end());
    pattern.fallback.resize(pattern.bytes.size());
    size_t prefix_length = 0;
    for (size_t index = 1; index < pattern.bytes.size(); ++index) {
        while (prefix_length && pattern.bytes[index] != pattern.bytes[prefix_length]) {
            prefix_length = pattern.fallback[prefix_length - 1];
        }
        if (pattern.bytes[index] == pattern.bytes[prefix_length]) {
            ++prefix_length;
        }
        pattern.fallback[index] = prefix_length;
    }
    return pattern;
}

string_view capture_payload_name(CapturePayloadSelection selection) {
    switch (selection) {
        case CapturePayloadSelection::Original:
            return "original";
        case CapturePayloadSelection::Result:
            return "result";
        case CapturePayloadSelection::Replacement:
            return "replacement";
        default:
            return "any";
    }
}

const CapturedPacket* capture_payload(const CaptureRecord& record, CapturePayloadSelection selection) {
    switch (selection) {
        case CapturePayloadSelection::Any:
            return nullptr;
        case CapturePayloadSelection::Original:
            return record.original ? &*record.original : nullptr;
        case CapturePayloadSelection::Replacement:
            return record.replacement ? &*record.replacement : nullptr;
        case CapturePayloadSelection::Result:
        default:
            if (record.result_is_original) {
                return record.original ? &*record.original : nullptr;
            }
            return record.result ? &*record.result : nullptr;
    }
}

CaptureByteSearch search_capture_bytes(const CaptureRecord& record, const CaptureBytePattern& pattern, CapturePayloadSelection selection) {
    CaptureByteSearch result;
    if (!valid_fallback_table(pattern)) {
        return result;
    }
    for (const auto source : {CapturePayloadSelection::Original, CapturePayloadSelection::Result, CapturePayloadSelection::Replacement}) {
        if (selection != CapturePayloadSelection::Any && selection != source) {
            continue;
        }
        const CapturedPacket* packet = capture_payload(record, source);
        if (!packet || !packet->payload) {
            continue;
        }
        result.searchable = true;
        const auto offset = find_pattern(*packet->payload, pattern);
        if (offset) {
            result.match = CaptureByteMatch{source, *offset};
            return result;
        }
    }
    return result;
}

CaptureObservation capture_observation(const CaptureRecord& record) {
    CaptureObservation observation;
    observation.context = record.context;
    if (record.original) {
        observation.identifier = record.original->identifier;
        observation.payload_size = record.original->payload_size;
        observation.has_payload = record.original->payload.has_value();
    } else {
        observation.identifier = record.fields["packet_id"].get<std::int32_t>();
    }
    observation.event = event_index(record.event);
    if (observation.event == processed_event || observation.event == injected_event) {
        if (record.fields["processing_status"] != "ok") {
            observation.outcome = CaptureOutcome::Error;
        } else if (!record.fields["transform"].is_null()) {
            const auto& action = record.fields["transform"]["action"];
            if (action == "modify") {
                observation.outcome = CaptureOutcome::Modify;
            } else if (action == "drop") {
                observation.outcome = CaptureOutcome::Drop;
            } else {
                observation.outcome = CaptureOutcome::Pass;
            }
        }
    } else if (observation.event == delivery_event || observation.event == interception_delivery_event) {
        observation.written = record.fields["delivery_status"] == "written";
    }
    return observation;
}

void CaptureAnalysis::increase(uint64_t& target, uint64_t amount) {
    if (amount > std::numeric_limits<uint64_t>::max() - target) {
        target = std::numeric_limits<uint64_t>::max();
        overflow = true;
    } else {
        target += amount;
    }
}

void CaptureAnalysis::accumulate(CapturePacketTotals& target, const CaptureObservation& record) {
    if (record.event == processed_event) {
        increase(target.received);
    } else {
        increase(target.injected);
    }
    increase(target.bytes, record.payload_size);
    if (!record.has_payload) {
        increase(target.metadata);
    }
    if (record.outcome == CaptureOutcome::Modify) {
        increase(target.modified);
    }
    if (record.outcome == CaptureOutcome::Drop) {
        increase(target.dropped);
    }
    if (record.outcome == CaptureOutcome::Error) {
        increase(target.errors);
    }
}

void CaptureAnalysis::add(const CaptureObservation& record) {
    if (record.event >= events.size()) {
        return;
    }
    increase(events[record.event]);
    if (record.event == delivery_event || record.event == interception_delivery_event) {
        if (record.written) {
            increase(written);
        } else {
            increase(failed);
        }
    }
    if (record.event != processed_event && record.event != injected_event) {
        return;
    }
    accumulate(total, record);
    const Key key{record.context.protocol_version, record.context.direction, record.identifier};
    if (!groups.contains(key) && groups.size() >= MAXIMUM_ANALYSIS_GROUPS) {
        group_limit = true;
        return;
    }
    accumulate(groups[key], record);
}

vector<string> CaptureAnalysis::lines(uint64_t offset, uint64_t limit) const {
    vector<string> output{"Statistics for matching records; packet groups use ORIGINAL IDs and payload sizes.",
        "Packets: received=" + to_string(total.received) + " injected=" + to_string(total.injected) + " original_payload_bytes=" + to_string(total.bytes) +
            " metadata_only=" + to_string(total.metadata),
        "Outcomes: modify=" + to_string(total.modified) + " drop=" + to_string(total.dropped) + " processing_errors=" + to_string(total.errors),
        "Lifecycle: interception=" + to_string(events[interception_event]) + " injection_receipts=" + to_string(events[delivery_event]) +
            " release_receipts=" + to_string(events[interception_delivery_event]),
        "Write receipts: written=" + to_string(written) + " failed=" + to_string(failed) + " (socket outcomes, not Minecraft acceptance).",
        "Result/replacement bytes and lifecycle events are not counted again as packets or payload bytes.",
        "Groups sorted by observed packet count; captured bytes exclude framing/compression/encryption."};
    const auto page = packet_groups(offset, limit);
    for (const auto& entry : page) {
        const auto& counts = entry.totals;
        std::ostringstream line;
        line << "v" << entry.protocol << ' ' << (entry.direction == PacketDirection::ClientToServer ? "c2s" : "s2c") << " 0x" << std::hex << entry.identifier << std::dec << ' '
             << packet_name({entry.identifier, {}}, {entry.protocol, ProtocolState::Play, entry.direction});
        line << " recv=" << counts.received << " injected=" << counts.injected << " bytes=" << counts.bytes << " metadata=" << counts.metadata
             << " modify=" << counts.modified << " drop=" << counts.dropped << " errors=" << counts.errors;
        output.push_back(line.str());
    }
    output.push_back("Groups shown: " + to_string(page.size()) + "/" + to_string(groups.size()) + " (offset " + to_string(offset) + ").");
    if (group_limit) {
        output.push_back("INCOMPLETE GROUP TABLE: 4096 group limit reached; overall totals still include all matching records.");
    }
    if (overflow) {
        output.push_back("INCOMPLETE TOTALS: counter overflow; affected counters were saturated.");
    }
    return output;
}

vector<CapturePacketGroup> CaptureAnalysis::packet_groups(uint64_t offset, uint64_t limit) const {
    vector<std::pair<Key, CapturePacketTotals>> ordered(groups.begin(), groups.end());
    std::sort(ordered.begin(), ordered.end(), [](const auto& left, const auto& right) {
        const uint64_t left_count = left.second.received + left.second.injected;
        const uint64_t right_count = right.second.received + right.second.injected;
        const bool left_overflow = left_count < left.second.received;
        const bool right_overflow = right_count < right.second.received;
        if (left_overflow != right_overflow) {
            return left_overflow;
        }
        if (left_count != right_count) {
            return left_count > right_count;
        }
        return left.first < right.first;
    });
    vector<CapturePacketGroup> result;
    for (size_t index = 0; index < ordered.size() && result.size() < limit; ++index) {
        if (index < offset) {
            continue;
        }
        const auto& [key, totals] = ordered[index];
        const auto& [protocol, direction, identifier] = key;
        result.push_back({protocol, direction, identifier, totals});
    }
    return result;
}

}
