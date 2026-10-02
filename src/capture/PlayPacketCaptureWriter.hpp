#pragma once

#include "capture/PlayPacketCaptureError.hpp"
#include "capture/PlayPacketCaptureOptions.hpp"
#include "events/PlayPacketEvent.hpp"

#include <chrono>
#include <cstddef>
#include <expected>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>

namespace m1tmc {

class PlayPacketCaptureWriter {
public:
    explicit PlayPacketCaptureWriter(std::ofstream output_stream, PlayPacketCaptureOptions options = {});

    std::expected<void, PlayPacketCaptureError> write(const PlayPacketEvent& event);
    std::expected<void, PlayPacketCaptureError> flush();

private:
    PlayPacketCaptureOptions options;
    std::uint64_t bytes_written = 0;
    std::uint64_t pending_dropped_events = 0;
    bool limit_reached = false;
    std::ofstream output_stream;
    std::mutex output_mutex;
    std::size_t bytes_since_flush = 0;
    std::chrono::steady_clock::time_point last_flush = std::chrono::steady_clock::now();
};

std::expected<std::shared_ptr<PlayPacketCaptureWriter>, PlayPacketCaptureError> create_play_packet_capture_writer(const std::filesystem::path& path, PlayPacketCaptureOptions options = {});

}
