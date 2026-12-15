// SPDX-License-Identifier: MPL-2.0

#include "capture/CaptureEntities.hpp"
#include "protocol/play/PlayPacketName.hpp"
#include "research/WorldTracker.hpp"
#include "research/entities/EntityPackets.hpp"

#include <limits>
#include <utility>

namespace m1tmc {

using std::expected;
using std::int32_t;
using std::int64_t;
using std::numeric_limits;
using std::optional;
using std::size_t;
using std::string;
using std::uint64_t;
using std::unexpected;

expected<CaptureEntityReplay, string> reconstruct_capture_entities(const CaptureIndex& index, size_t row, std::stop_token cancellation, uint64_t maximum_bytes) {
    if (row >= index.entries().size()) {
        return unexpected("Select an indexed capture record before reconstructing entities.");
    }

    if (cancellation.stop_requested()) {
        return unexpected("Entity reconstruction cancelled.");
    }

    auto input = index.reader();

    if (!input) {
        return unexpected(input.error());
    }

    WorldTracker world({.sessions = 1, .bytes = 64 * 1024 * 1024, .mesh_bytes = 32 * 1024 * 1024});
    std::stop_callback stop_world(cancellation, [&world] { world.stop(); });

    CaptureEntityReplay result;
    result.row = row;
    result.session = index.entries()[row].session;
    result.session_id = index.sessions()[result.session];

    uint64_t previous_line = 0;
    uint64_t previous_sequence = 0;
    int64_t previous_elapsed = 0;
    uint64_t read_bytes = 0;
    optional<int32_t> protocol;
    bool invalid_pending = false;

    for (size_t position = 0; position <= row; ++position) {
        if (cancellation.stop_requested()) {
            return unexpected("Entity reconstruction cancelled.");
        }

        const auto& entry = index.entries()[position];

        if (entry.location.length > maximum_bytes - read_bytes) {
            return unexpected("Entity reconstruction exceeds its 256 MiB scan budget. Select an earlier packet.");
        }

        read_bytes += entry.location.length;

        const auto invalid = entry.location.line - previous_line - 1;
        previous_line = entry.location.line;
        result.invalid_lines += invalid;
        invalid_pending = invalid_pending || invalid != 0;

        auto record = input->load(entry);

        if (!record) {
            return unexpected(record.error());
        }

        if (entry.session != result.session) {
            continue;
        }

        const auto elapsed = record->fields.at("elapsed_us").get<uint64_t>();
        const auto timestamp = record->fields.at("timestamp_unix_us").get<uint64_t>();

        if (elapsed > static_cast<uint64_t>(numeric_limits<int64_t>::max()) ||
            timestamp > static_cast<uint64_t>(numeric_limits<int64_t>::max())) {
            return unexpected("Capture time exceeds the supported reconstruction range.");
        }

        if (record->sequence <= previous_sequence ||
            static_cast<int64_t>(elapsed) < previous_elapsed ||
            (protocol && *protocol != record->context.protocol_version)) {
            return unexpected("Session sequence, elapsed time or protocol is inconsistent. Entity reconstruction stopped.");
        }

        const auto missing = record->sequence - previous_sequence - 1;
        result.missing_sequences += missing;
        previous_sequence = record->sequence;
        previous_elapsed = static_cast<int64_t>(elapsed);
        protocol = record->context.protocol_version;

        const bool dropped = record->fields.at("dropped_events_before").get<uint64_t>() != 0;
        const bool observed = record->event == "play_packet_processed";
        const bool metadata = observed && (!record->original || !record->original->payload);
        const bool oversized = observed &&
            record->original &&
            record->original->payload_size > EntityTrackerLimits{}.packet_bytes &&
            entity_packets::is_relevant_packet(get_play_packet_name(record->original->identifier, record->context).value_or(""), record->context.direction);

        result.metadata += metadata;
        result.oversized += oversized;
        result.drop_records += dropped;

        const bool loss = invalid_pending || missing || dropped || metadata;
        if (loss) {
            world.record_loss();
        }

        if (loss || oversized) {
            const auto reason = metadata || oversized ? "original payload unavailable or oversized" : "missing, filtered or malformed records";
            result.tracker.record_gap(record->sequence, reason);
            ++result.gaps;
        }

        invalid_pending = false;
        result.line = entry.location.line;
        result.sequence = record->sequence;
        result.elapsed_us = static_cast<int64_t>(elapsed);

        if (!observed) {
            ++result.ignored;
            continue;
        }

        ++result.observed;

        if (metadata) {
            continue;
        }

        PlayPacketEvent event;
        event.origin = PlayPacketOrigin::Received;
        event.session_id = record->session;
        event.sequence = record->sequence;
        event.elapsed_us = result.elapsed_us;
        event.timestamp_unix_us = static_cast<int64_t>(timestamp);
        event.original = {record->context, record->original->identifier, {}, std::move(*record->original->payload)};

        world.record(event);
        if (!oversized) {
            result.tracker.record(event);
        }
    }

    result.terrain = world.snapshot(result.session_id);
    const auto pending = result.terrain ? result.terrain->pending_meshes : 0;
    for (size_t pass = 0; pass < pending && result.terrain && result.terrain->pending_meshes; ++pass) {
        world.poll();
        result.terrain = world.snapshot(result.session_id);
    }

    if (cancellation.stop_requested()) {
        return unexpected("Entity reconstruction cancelled.");
    }

    return result;
}

}
