#include "capture/PlayPacketCaptureWriter.hpp"

#include "capture/PlayPacketCaptureSerializer.hpp"

#include <expected>
#include <fstream>
#include <ios>
#include <memory>
#include <mutex>
#include <utility>

namespace m1tmc {

using std::chrono::milliseconds;
using std::chrono::steady_clock;
using std::expected;
using std::lock_guard;
using std::make_shared;
using std::move;
using std::ofstream;
using std::shared_ptr;
using std::unexpected;

PlayPacketCaptureWriter::PlayPacketCaptureWriter(ofstream output_stream, PlayPacketCaptureOptions options) : options(move(options)), output_stream(move(output_stream)) {}

expected<void, PlayPacketCaptureError> PlayPacketCaptureWriter::write(const PlayPacketEvent& event) {
    lock_guard lock(output_mutex);

    if (capture_state.load() == CaptureState::Failed) return unexpected(PlayPacketCaptureError::WriteFailed);
    if (limit_reached) return unexpected(PlayPacketCaptureError::SizeLimitReached);
    if (!matches_capture_filter(event, options)) {
        ++filtered;
        pending_dropped_events += event.dropped_events_before;
        return {};
    }
    const auto record = serialize_play_packet_event_json(event, options.payload_mode, pending_dropped_events);
    if (options.maximum_bytes != 0 && record.size() + 1 > options.maximum_bytes - bytes_written) {
        limit_reached = true;
        capture_state.store(CaptureState::LimitReached);
        output_stream.flush();
        if (!output_stream) {
            capture_state.store(CaptureState::Failed);
            return unexpected(PlayPacketCaptureError::WriteFailed);
        }
        return unexpected(PlayPacketCaptureError::SizeLimitReached);
    }
    output_stream << record << '\n';
    bytes_since_flush += record.size() + 1;
    bytes_written += record.size() + 1;
    pending_dropped_events = 0;
    const auto now = steady_clock::now();
    if (bytes_since_flush >= 256 * 1024 || now - last_flush >= milliseconds(250)) {
        output_stream.flush();
        bytes_since_flush = 0;
        last_flush = now;
    }

    if (!output_stream) {
        capture_state.store(CaptureState::Failed);
        return unexpected(PlayPacketCaptureError::WriteFailed);
    }

    published_bytes.store(bytes_written);
    ++records;
    return {};
}

CaptureStatus PlayPacketCaptureWriter::status() const {
    return {capture_state.load(), published_bytes.load(), records.load(), filtered.load(), options};
}

expected<void, PlayPacketCaptureError> PlayPacketCaptureWriter::flush() {
    lock_guard lock(output_mutex);
    output_stream.flush();
    bytes_since_flush = 0;
    last_flush = steady_clock::now();
    if (!output_stream) {
        capture_state.store(CaptureState::Failed);
        return unexpected(PlayPacketCaptureError::WriteFailed);
    }
    return {};
}

expected<shared_ptr<PlayPacketCaptureWriter>, PlayPacketCaptureError> create_play_packet_capture_writer(const std::filesystem::path& path, PlayPacketCaptureOptions options) {
    ofstream output_stream(path, std::ios::out | std::ios::trunc | std::ios::binary);

    if (!output_stream) {
        return unexpected(PlayPacketCaptureError::OpenFailed);
    }

    return make_shared<PlayPacketCaptureWriter>(move(output_stream), move(options));
}

}
