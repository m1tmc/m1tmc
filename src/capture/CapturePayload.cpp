// SPDX-License-Identifier: MPL-2.0

#include "capture/CapturePayload.hpp"

#include "codec/Hex.hpp"
#include "ui/localization/Localization.hpp"

namespace m1tmc {

using std::byte;
using std::expected;
using std::size_t;
using std::string;
using std::string_view;
using std::unexpected;
using std::vector;

namespace {

constexpr size_t MAXIMUM_HEX_SEARCH_CHARACTERS = 1024;
constexpr size_t MAXIMUM_HEX_SEARCH_BYTES = 256;
constexpr size_t MAXIMUM_BYTE_SEARCH_BYTES = 4096;

bool valid_fallback_table(const CaptureBytePattern& pattern) {
    if (pattern.bytes.empty() || pattern.fallback.size() != pattern.bytes.size()) {
        return false;
    }

    for (size_t index = 0; index < pattern.fallback.size(); ++index) {
        if (pattern.fallback[index] > index) {
            return false;
        }
    }

    return true;
}

std::optional<size_t> find_pattern(std::span<const byte> payload, const CaptureBytePattern& pattern) {
    size_t matched_bytes = 0;

    for (size_t index = 0; index < payload.size(); ++index) {
        while (matched_bytes && payload[index] != pattern.bytes[matched_bytes]) {
            matched_bytes = pattern.fallback[matched_bytes - 1];
        }

        if (payload[index] == pattern.bytes[matched_bytes]) {
            ++matched_bytes;
        }

        if (matched_bytes == pattern.bytes.size()) {
            return index + 1 - matched_bytes;
        }
    }

    return {};
}

}

expected<CaptureBytePattern, string> parse_capture_byte_pattern(string_view text) {
    if (text.size() > MAXIMUM_HEX_SEARCH_CHARACTERS) {
        return unexpected(community_messages().text("cli.capture.hex.limit"));
    }

    vector<byte> bytes;
    int high_nibble = -1;

    for (char value : text) {
        if (value == ' ' || value == '\t' || value == '\r' || value == '\n') {
            continue;
        }

        const int digit = hexadecimal_digit(value);

        if (digit < 0) {
            return unexpected(community_messages().text("cli.capture.hex.pairs"));
        }

        if (high_nibble < 0) {
            high_nibble = digit;
        } else {
            bytes.push_back(static_cast<byte>((high_nibble << 4) | digit));
            high_nibble = -1;
        }
    }

    if (high_nibble >= 0 || bytes.empty() || bytes.size() > MAXIMUM_HEX_SEARCH_BYTES) {
        return unexpected(community_messages().text("cli.capture.hex.bytes"));
    }

    return make_capture_byte_pattern(bytes);
}

expected<CaptureBytePattern, string> make_capture_byte_pattern(std::span<const byte> bytes) {
    if (bytes.empty() || bytes.size() > MAXIMUM_BYTE_SEARCH_BYTES) {
        return unexpected("Byte search requires 1..4096 bytes");
    }

    CaptureBytePattern pattern;
    pattern.bytes.assign(bytes.begin(), bytes.end());
    pattern.fallback.resize(pattern.bytes.size());

    size_t prefix_length = 0;

    for (size_t index = 1; index < pattern.bytes.size(); ++index) {
        while (prefix_length && pattern.bytes[index] != pattern.bytes[prefix_length]) {
            prefix_length = pattern.fallback[prefix_length - 1];
        }

        if (pattern.bytes[index] == pattern.bytes[prefix_length]) {
            ++prefix_length;
        }

        pattern.fallback[index] = prefix_length;
    }

    return pattern;
}

string_view capture_payload_name(CapturePayloadSelection selection) {
    switch (selection) {
        case CapturePayloadSelection::Original:
            return "original";
        case CapturePayloadSelection::Result:
            return "result";
        case CapturePayloadSelection::Replacement:
            return "replacement";
        default:
            return "any";
    }
}

const CapturedPacket* capture_payload(const CaptureRecord& record, CapturePayloadSelection selection) {
    switch (selection) {
        case CapturePayloadSelection::Any:
            return nullptr;
        case CapturePayloadSelection::Original:
            return record.original ? &*record.original : nullptr;
        case CapturePayloadSelection::Replacement:
            return record.replacement ? &*record.replacement : nullptr;
        case CapturePayloadSelection::Result:
        default:
            if (record.result_is_original) {
                return record.original ? &*record.original : nullptr;
            }

            return record.result ? &*record.result : nullptr;
    }
}

CaptureByteSearch search_capture_bytes(const CaptureRecord& record, const CaptureBytePattern& pattern, CapturePayloadSelection selection) {
    CaptureByteSearch result;

    if (!valid_fallback_table(pattern)) {
        return result;
    }

    for (const auto source : {CapturePayloadSelection::Original, CapturePayloadSelection::Result, CapturePayloadSelection::Replacement}) {
        if (selection != CapturePayloadSelection::Any && selection != source) {
            continue;
        }

        const CapturedPacket* packet = capture_payload(record, source);

        if (!packet || !packet->payload) {
            continue;
        }

        result.searchable = true;
        const auto offset = find_pattern(*packet->payload, pattern);

        if (offset) {
            result.match = CaptureByteMatch{source, *offset};
            return result;
        }
    }

    return result;
}

}
