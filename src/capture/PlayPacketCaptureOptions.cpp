// SPDX-License-Identifier: MPL-2.0

#include "capture/PlayPacketCaptureOptions.hpp"

#include <charconv>
#include <utility>

namespace m1tmc {

using std::errc;
using std::expected;
using std::from_chars;
using std::int32_t;
using std::move;
using std::set;
using std::string;
using std::string_view;
using std::uint64_t;
using std::unexpected;

namespace {

constexpr std::size_t MAXIMUM_PACKET_FILTER_CHARACTERS = 4096;

expected<set<int32_t>, string> parse_packet_ids(string_view text) {
    if (text.empty() || text.size() > MAXIMUM_PACKET_FILTER_CHARACTERS) {
        return unexpected("Capture packet list must contain comma-separated IDs or all.");
    }

    set<int32_t> identifiers;

    for (;;) {
        const auto separator = text.find(',');
        auto token = text.substr(0, separator);

        int base = 10;

        if (token.starts_with("0x") || token.starts_with("0X")) {
            token.remove_prefix(2);
            base = 16;
        }

        if (token.empty()) {
            return unexpected("Capture packet list contains an empty ID.");
        }

        int32_t identifier = 0;
        const auto parsed = from_chars(token.data(), token.data() + token.size(), identifier, base);

        if (parsed.ec != errc{} ||
            parsed.ptr != token.data() + token.size() ||
            identifier < 0) {
            return unexpected("Capture packet IDs must be nonnegative 32-bit integers, decimal or 0x-prefixed hexadecimal.");
        }

        identifiers.insert(identifier);

        if (separator == string_view::npos) {
            break;
        }

        text.remove_prefix(separator + 1);
    }

    return identifiers;
}

}

bool matches_capture_filter(const PlayPacketEvent& event, const PlayPacketCaptureOptions& options) {
    if (options.direction && *options.direction != event.original.context.direction) {
        return false;
    }

    return options.packet_ids.empty() || options.packet_ids.contains(event.original.identifier);
}

expected<void, string> apply_capture_option(PlayPacketCaptureOptions& options, string_view option, string_view value) {
    if (option == "--capture-payload") {
        if (value == "full") {
            options.payload_mode = CapturePayloadMode::Full;
        } else if (value == "metadata") {
            options.payload_mode = CapturePayloadMode::Metadata;
        } else {
            return unexpected("Capture payload must be full or metadata.");
        }

        return {};
    }

    if (option == "--capture-direction") {
        if (value == "both") {
            options.direction.reset();
        } else if (value == "c2s") {
            options.direction = PacketDirection::ClientToServer;
        } else if (value == "s2c") {
            options.direction = PacketDirection::ServerToClient;
        } else {
            return unexpected("Capture direction must be both, c2s or s2c.");
        }

        return {};
    }

    if (option == "--capture-max-bytes") {
        if (value.empty()) {
            return unexpected("Capture byte limit must be a nonnegative integer; 0 means unlimited.");
        }

        uint64_t limit = 0;
        const auto parsed = from_chars(value.data(), value.data() + value.size(), limit);

        if (parsed.ec != errc{} || parsed.ptr != value.data() + value.size()) {
            return unexpected("Capture byte limit must be a nonnegative integer; 0 means unlimited.");
        }

        options.maximum_bytes = limit;
        return {};
    }

    if (option == "--capture-packets") {
        if (value == "all") {
            options.packet_ids.clear();
            return {};
        }

        auto identifiers = parse_packet_ids(value);

        if (!identifiers) {
            return unexpected(identifiers.error());
        }

        options.packet_ids = move(*identifiers);
        return {};
    }

    return unexpected("Unknown capture option: " + string(option));
}

}
