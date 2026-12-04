// SPDX-License-Identifier: MPL-2.0

#include "capture/PlayPacketCaptureWriter.hpp"

#include "capture/PlayPacketCaptureSerializer.hpp"

#include <ios>
#include <utility>

namespace m1tmc {

using std::expected;
using std::lock_guard;
using std::make_shared;
using std::ofstream;
using std::shared_ptr;
using std::uint64_t;
using std::unexpected;
using std::chrono::milliseconds;
using std::chrono::steady_clock;

namespace {

constexpr uint64_t CAPTURE_FLUSH_BYTE_THRESHOLD = 256 * 1024;
constexpr auto CAPTURE_FLUSH_INTERVAL = milliseconds(250);

}

PlayPacketCaptureWriter::PlayPacketCaptureWriter(ofstream output_stream, PlayPacketCaptureOptions options) : options(std::move(options)), output_stream(std::move(output_stream)) {
}

expected<void, PlayPacketCaptureError> PlayPacketCaptureWriter::write(const PlayPacketEvent& event) {
    lock_guard lock(output_mutex);
    const CaptureState state = capture_state.load();

    if (state == CaptureState::Failed) {
        return unexpected(PlayPacketCaptureError::WriteFailed);
    }

    if (state == CaptureState::LimitReached) {
        return unexpected(PlayPacketCaptureError::SizeLimitReached);
    }

    if (!matches_capture_filter(event, options)) {
        ++filtered;
        pending_dropped_events += event.dropped_events_before;
        return {};
    }

    const auto mode = event.original.context.state == ProtocolState::Login ? CapturePayloadMode::Metadata : options.payload_mode;
    const auto record = serialize_play_packet_event_json(event, mode, pending_dropped_events);
    const uint64_t record_bytes = record.size() + 1;
    const uint64_t previous_bytes = bytes_written.load();

    if (options.maximum_bytes != 0 && record_bytes > options.maximum_bytes - previous_bytes) {
        capture_state.store(CaptureState::LimitReached);
        const auto flushed = flush_locked();

        if (!flushed) {
            return flushed;
        }

        return unexpected(PlayPacketCaptureError::SizeLimitReached);
    }

    output_stream << record << '\n';

    if (!output_stream) {
        capture_state.store(CaptureState::Failed);
        return unexpected(PlayPacketCaptureError::WriteFailed);
    }

    bytes_since_flush += record_bytes;
    const auto now = steady_clock::now();

    if (bytes_since_flush >= CAPTURE_FLUSH_BYTE_THRESHOLD || now - last_flush >= CAPTURE_FLUSH_INTERVAL) {
        const auto flushed = flush_locked();

        if (!flushed) {
            return flushed;
        }
    }

    pending_dropped_events = 0;
    bytes_written.store(previous_bytes + record_bytes);
    ++records;

    return {};
}

expected<void, PlayPacketCaptureError> PlayPacketCaptureWriter::flush() {
    lock_guard lock(output_mutex);

    return flush_locked();
}

CaptureStatus PlayPacketCaptureWriter::status() const {
    return {capture_state.load(), bytes_written.load(), records.load(), filtered.load(), options};
}

expected<void, PlayPacketCaptureError> PlayPacketCaptureWriter::flush_locked() {
    output_stream.flush();
    bytes_since_flush = 0;
    last_flush = steady_clock::now();

    if (!output_stream) {
        capture_state.store(CaptureState::Failed);
        return unexpected(PlayPacketCaptureError::WriteFailed);
    }

    return {};
}

expected<shared_ptr<PlayPacketCaptureWriter>, PlayPacketCaptureError> create_play_packet_capture_writer(const std::filesystem::path& path, PlayPacketCaptureOptions options, bool exclusive) {
    ofstream output_stream(path, std::ios::out | std::ios::binary | (exclusive ? std::ios::noreplace : std::ios::trunc));

    if (!output_stream) {
        return unexpected(PlayPacketCaptureError::OpenFailed);
    }

    return make_shared<PlayPacketCaptureWriter>(std::move(output_stream), std::move(options));
}

}
