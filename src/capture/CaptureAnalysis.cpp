// SPDX-License-Identifier: MPL-2.0

#include "capture/CaptureAnalysis.hpp"

#include "control/PacketInspection.hpp"
#include "ui/localization/Localization.hpp"

#include <algorithm>
#include <iomanip>
#include <limits>
#include <sstream>

namespace m1tmc {

using std::size_t;
using std::string;
using std::string_view;
using std::to_string;
using std::uint64_t;
using std::vector;

namespace {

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

vector<string> CaptureAnalysis::lines(uint64_t offset, uint64_t limit) const {
    vector<string> output{
        community_messages().text("cli.capture.statistics.intro"),
        community_messages().text("cli.capture.statistics.packets", {
            {"received", to_string(total.received)},
            {"injected", to_string(total.injected)},
            {"bytes", to_string(total.bytes)},
            {"metadata", to_string(total.metadata)}
        }),
        community_messages().text("cli.capture.statistics.outcomes", {
            {"modified", to_string(total.modified)},
            {"dropped", to_string(total.dropped)},
            {"errors", to_string(total.errors)}
        }),
        community_messages().text("cli.capture.statistics.lifecycle", {
            {"interceptions", to_string(events[interception_event])},
            {"injection_receipts", to_string(events[delivery_event])},
            {"release_receipts", to_string(events[interception_delivery_event])}
        }),
        community_messages().text("cli.capture.statistics.writes", {
            {"written", to_string(written)},
            {"failed", to_string(failed)}
        }),
        community_messages().text("cli.capture.statistics.no_double_count"),
        community_messages().text("cli.capture.statistics.groups_order")
    };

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

    output.push_back(community_messages().text("cli.capture.statistics.groups_shown", {
        {"shown", to_string(page.size())},
        {"total", to_string(groups.size())},
        {"offset", to_string(offset)}
    }));

    if (group_limit) {
        output.push_back(community_messages().text("cli.capture.statistics.group_limit"));
    }

    if (overflow) {
        output.push_back(community_messages().text("cli.capture.statistics.overflow"));
    }

    return output;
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

}
