// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "capture/CaptureAnalysis.hpp"
#include "capture/CaptureReader.hpp"

#include <expected>
#include <filesystem>
#include <ostream>
#include <span>

namespace m1tmc {

std::string capture_display_text(std::string_view value, bool multiline = false);

inline constexpr std::uint64_t DEFAULT_CAPTURE_INSPECTION_LIMIT = 20;

struct CaptureInspectionOptions {
    std::filesystem::path path;
    std::optional<std::string> session;
    std::optional<PacketDirection> direction;
    std::optional<std::int32_t> identifier;
    std::optional<std::uint64_t> sequence;
    std::optional<std::string> event;
    std::uint64_t offset = 0;
    std::uint64_t limit = DEFAULT_CAPTURE_INSPECTION_LIMIT;
    std::optional<CaptureBytePattern> hex;
    CapturePayloadSelection payload_selection = CapturePayloadSelection::Any;
    bool statistics = false;
    bool tui = false;
    bool details = false;
    bool sessions = false;
};

std::expected<CaptureInspectionOptions, std::string> parse_capture_inspection_options(std::span<const std::string_view> arguments);
std::string describe_capture_record(const CaptureRecord& record, std::uint64_t line);
int inspect_capture(std::istream& input, const CaptureInspectionOptions& options, std::ostream& output, std::ostream& errors);
int run_capture_inspection(std::span<const std::string_view> arguments, std::ostream& output, std::ostream& errors);

}
