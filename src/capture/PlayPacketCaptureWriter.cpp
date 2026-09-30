#include "capture/PlayPacketCaptureWriter.hpp"

#include "capture/PlayPacketCaptureSerializer.hpp"

#include <expected>
#include <fstream>
#include <ios>
#include <memory>
#include <mutex>
#include <utility>

namespace m1tmc {

using std::expected;
using std::lock_guard;
using std::make_shared;
using std::move;
using std::ofstream;
using std::shared_ptr;
using std::unexpected;

PlayPacketCaptureWriter::PlayPacketCaptureWriter(ofstream output_stream) : output_stream(move(output_stream)) {}

expected<void, PlayPacketCaptureError> PlayPacketCaptureWriter::write(const PlayPacketObservation& observation) {
    lock_guard lock(output_mutex);

    output_stream << serialize_play_packet_observation_json(observation) << '\n';
    output_stream.flush();

    if (!output_stream) {
        return unexpected(PlayPacketCaptureError::WriteFailed);
    }

    return {};
}

expected<shared_ptr<PlayPacketCaptureWriter>, PlayPacketCaptureError>
create_play_packet_capture_writer(const std::filesystem::path& path) {
    ofstream output_stream(path, std::ios::out | std::ios::trunc);

    if (!output_stream) {
        return unexpected(PlayPacketCaptureError::OpenFailed);
    }

    return make_shared<PlayPacketCaptureWriter>(move(output_stream));
}

}
