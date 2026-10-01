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

PlayPacketCaptureWriter::PlayPacketCaptureWriter(ofstream output_stream) : output_stream(move(output_stream)) {}

expected<void, PlayPacketCaptureError> PlayPacketCaptureWriter::write(const PlayPacketEvent& event) {
    lock_guard lock(output_mutex);

    const auto record = serialize_play_packet_event_json(event);
    output_stream << record << '\n';
    bytes_since_flush += record.size() + 1;
    const auto now = steady_clock::now();
    if (bytes_since_flush >= 256 * 1024 || now - last_flush >= milliseconds(250)) {
        output_stream.flush();
        bytes_since_flush = 0;
        last_flush = now;
    }

    if (!output_stream) {
        return unexpected(PlayPacketCaptureError::WriteFailed);
    }

    return {};
}

expected<void, PlayPacketCaptureError> PlayPacketCaptureWriter::flush() {
    lock_guard lock(output_mutex);
    output_stream.flush();
    bytes_since_flush = 0;
    last_flush = steady_clock::now();
    if (!output_stream) {
        return unexpected(PlayPacketCaptureError::WriteFailed);
    }
    return {};
}

expected<shared_ptr<PlayPacketCaptureWriter>, PlayPacketCaptureError> create_play_packet_capture_writer(const std::filesystem::path& path) {
    ofstream output_stream(path, std::ios::out | std::ios::trunc);

    if (!output_stream) {
        return unexpected(PlayPacketCaptureError::OpenFailed);
    }

    return make_shared<PlayPacketCaptureWriter>(move(output_stream));
}

}
