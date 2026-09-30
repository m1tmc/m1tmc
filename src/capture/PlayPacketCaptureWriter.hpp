#pragma once

#include "capture/PlayPacketCaptureError.hpp"
#include "protocol/play/PlayPacketObservation.hpp"

#include <expected>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>

namespace m1tmc {

class PlayPacketCaptureWriter {
public:
    explicit PlayPacketCaptureWriter(std::ofstream output_stream);

    std::expected<void, PlayPacketCaptureError> write(
        const PlayPacketObservation& observation
    );

private:
    std::ofstream output_stream;
    std::mutex output_mutex;
};

std::expected<std::shared_ptr<PlayPacketCaptureWriter>, PlayPacketCaptureError>
create_play_packet_capture_writer(const std::filesystem::path& path);

}
