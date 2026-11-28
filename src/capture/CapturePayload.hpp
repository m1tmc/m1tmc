// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "capture/CaptureReader.hpp"

#include <span>

namespace m1tmc {

enum class CapturePayloadSelection { Any, Original, Result, Replacement };

struct CaptureBytePattern {
    std::vector<std::byte> bytes;
    std::vector<std::size_t> fallback;
};

struct CaptureByteMatch {
    CapturePayloadSelection source;
    std::size_t offset;
};

struct CaptureByteSearch {
    bool searchable = false;
    std::optional<CaptureByteMatch> match;
};

std::expected<CaptureBytePattern, std::string> parse_capture_byte_pattern(std::string_view text);
std::expected<CaptureBytePattern, std::string> make_capture_byte_pattern(std::span<const std::byte> bytes);
const CapturedPacket* capture_payload(const CaptureRecord& record, CapturePayloadSelection selection);
CaptureByteSearch search_capture_bytes(const CaptureRecord& record, const CaptureBytePattern& pattern, CapturePayloadSelection selection);
std::string_view capture_payload_name(CapturePayloadSelection selection);

}
