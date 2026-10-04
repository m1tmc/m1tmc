#pragma once

#include "capture/CaptureReader.hpp"

#include <expected>
#include <filesystem>
#include <ostream>
#include <span>

namespace m1tmc {

struct CaptureInspectionOptions {
    std::filesystem::path path;
    std::optional<std::string> session;
    std::optional<PacketDirection> direction;
    std::optional<std::int32_t> identifier;
    std::optional<std::uint64_t> sequence;
    std::optional<std::string> event;
    std::uint64_t offset = 0;
    std::uint64_t limit = 20;
    bool details = false;
    bool sessions = false;
};

std::expected<CaptureInspectionOptions, std::string> parse_capture_inspection_options(std::span<const std::string_view> arguments);
int inspect_capture(std::istream& input, const CaptureInspectionOptions& options, std::ostream& output, std::ostream& errors);
int run_capture_inspection(std::span<const std::string_view> arguments, std::ostream& output, std::ostream& errors);

}
