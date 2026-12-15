// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "capture/CaptureIndex.hpp"
#include "research/EntityTracker.hpp"

#include <memory>

namespace m1tmc {

struct WorldSnapshot;

inline constexpr std::uint64_t MAXIMUM_CAPTURE_ENTITY_SCAN_BYTES = 256 * 1024 * 1024;

struct CaptureEntityReplay {
    EntityTracker tracker;
    std::size_t row = 0;
    std::size_t session = 0;
    std::string session_id;
    std::uint64_t line = 0;
    std::uint64_t sequence = 0;
    std::int64_t elapsed_us = 0;
    std::uint64_t observed = 0;
    std::uint64_t ignored = 0;
    std::uint64_t gaps = 0;
    std::uint64_t invalid_lines = 0;
    std::uint64_t missing_sequences = 0;
    std::uint64_t metadata = 0;
    std::uint64_t oversized = 0;
    std::uint64_t drop_records = 0;
    std::shared_ptr<const WorldSnapshot> terrain;
};

std::expected<CaptureEntityReplay, std::string> reconstruct_capture_entities(const CaptureIndex& index, std::size_t row, std::stop_token cancellation = {}, std::uint64_t maximum_bytes = MAXIMUM_CAPTURE_ENTITY_SCAN_BYTES);

}
