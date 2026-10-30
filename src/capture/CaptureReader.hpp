// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "protocol/MinecraftPacket.hpp"
#include "protocol/PacketContext.hpp"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <expected>
#include <functional>
#include <istream>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>

namespace m1tmc {

inline constexpr std::size_t MAXIMUM_CAPTURE_SESSIONS = 1024;
inline constexpr std::size_t MAXIMUM_CAPTURE_DIAGNOSTICS = 10;

struct CapturedPacket {
    std::int32_t identifier = 0;
    std::uint64_t payload_size = 0;
    std::optional<std::vector<std::byte>> payload;
};

struct CaptureRecord {
    nlohmann::json fields;
    PacketContext context;
    std::string session;
    std::uint64_t sequence = 0;
    std::string event;
    std::optional<CapturedPacket> original;
    std::optional<CapturedPacket> result;
    std::optional<CapturedPacket> replacement;
    bool result_is_original = false;
};

struct CaptureReadStats {
    std::uint64_t lines = 0;
    std::uint64_t records = 0;
    std::uint64_t invalid = 0;
    bool io_error = false;
    bool cancelled = false;
};

struct CaptureRecordLocation {
    std::uint64_t line = 0;
    std::uint64_t offset = 0;
    std::uint64_t length = 0;
    std::uint64_t fingerprint = 0;
};

inline constexpr std::size_t CAPTURE_LINE_LIMIT = 16 * 1024 * 1024;

std::expected<CaptureRecord, std::string> parse_capture_record(std::string_view line);
std::expected<CaptureRecord, std::string> read_capture_line(std::istream& input, std::uint64_t line);
std::uint64_t capture_fingerprint(std::string_view bytes);
CaptureReadStats scan_capture(std::istream& input, const std::function<void(const CaptureRecord&, const CaptureRecordLocation&)>& record,
    const std::function<void(std::uint64_t, std::string_view)>& problem, std::stop_token cancellation = {});
CaptureReadStats read_capture(std::istream& input, const std::function<void(const CaptureRecord&, std::uint64_t)>& record,
    const std::function<void(std::uint64_t, std::string_view)>& problem);

}
