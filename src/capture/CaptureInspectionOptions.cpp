// SPDX-License-Identifier: MPL-2.0

#include "capture/CaptureInspection.hpp"

#include "ui/localization/Localization.hpp"

#include <charconv>
#include <limits>
#include <utility>

namespace m1tmc {

using std::errc;
using std::expected;
using std::from_chars;
using std::int32_t;
using std::move;
using std::numeric_limits;
using std::size_t;
using std::span;
using std::string;
using std::string_view;
using std::uint64_t;
using std::unexpected;

namespace {

constexpr size_t MAXIMUM_SESSION_FILTER_CHARACTERS = 1024;
constexpr uint64_t MAXIMUM_INSPECTION_PAGE_RECORDS = 1000;

expected<uint64_t, string> parse_number(string_view value, uint64_t maximum, bool hexadecimal = false) {
    int base = 10;

    if (hexadecimal && (value.starts_with("0x") || value.starts_with("0X"))) {
        base = 16;
        value.remove_prefix(2);
    }

    if (value.empty()) {
        return unexpected(community_messages().text("cli.capture.options.numeric"));
    }

    uint64_t number = 0;
    const auto parsed = from_chars(value.data(), value.data() + value.size(), number, base);

    if (parsed.ec != errc{} ||
        parsed.ptr != value.data() + value.size() ||
        number > maximum) {
        return unexpected(community_messages().text("cli.capture.options.numeric"));
    }

    return number;
}

bool apply_flag(CaptureInspectionOptions& options, string_view option) {
    if (option == "--stats") {
        options.statistics = true;
    } else if (option == "--tui") {
        options.tui = true;
    } else if (option == "--details") {
        options.details = true;
    } else if (option == "--sessions") {
        options.sessions = true;
    } else {
        return false;
    }

    return true;
}

expected<void, string> apply_option(CaptureInspectionOptions& options, string_view option, string_view value) {
    if (option == "--hex") {
        auto parsed = parse_capture_byte_pattern(value);

        if (!parsed) {
            return unexpected(parsed.error());
        }

        options.hex = move(*parsed);
    } else if (option == "--payload") {
        if (value == "any") {
            options.payload_selection = CapturePayloadSelection::Any;
        } else if (value == "original") {
            options.payload_selection = CapturePayloadSelection::Original;
        } else if (value == "result") {
            options.payload_selection = CapturePayloadSelection::Result;
        } else if (value == "replacement") {
            options.payload_selection = CapturePayloadSelection::Replacement;
        } else {
            return unexpected(community_messages().text("cli.capture.options.scope"));
        }
    } else if (option == "--session") {
        if (value.empty() || value.size() > MAXIMUM_SESSION_FILTER_CHARACTERS) {
            return unexpected(community_messages().text("cli.capture.options.session"));
        }

        options.session = value;
    } else if (option == "--direction") {
        if (value == "c2s") {
            options.direction = PacketDirection::ClientToServer;
        } else if (value == "s2c") {
            options.direction = PacketDirection::ServerToClient;
        } else if (value == "both") {
            options.direction.reset();
        } else {
            return unexpected(community_messages().text("cli.capture.options.direction"));
        }
    } else if (option == "--event") {
        if (value != "processed" &&
            value != "injected" &&
            value != "interception" &&
            value != "delivery" &&
            value != "interception_delivery") {
            return unexpected(community_messages().text("cli.capture.options.event"));
        }

        options.event = "play_packet_" + string(value);
    } else if (option == "--packet" ||
               option == "--sequence" ||
               option == "--offset" ||
               option == "--limit") {
        uint64_t maximum = numeric_limits<uint64_t>::max();

        if (option == "--packet") {
            maximum = numeric_limits<int32_t>::max();
        } else if (option == "--limit") {
            maximum = MAXIMUM_INSPECTION_PAGE_RECORDS;
        }

        const auto parsed = parse_number(value, maximum, option == "--packet");

        if (!parsed || ((option == "--sequence" || option == "--limit") && *parsed == 0)) {
            return unexpected(community_messages().text("cli.capture.options.invalid", {{"option", capture_display_text(option)}}));
        }

        if (option == "--packet") {
            options.identifier = static_cast<int32_t>(*parsed);
        } else if (option == "--sequence") {
            options.sequence = *parsed;
        } else if (option == "--offset") {
            options.offset = *parsed;
        } else {
            options.limit = *parsed;
        }
    } else {
        return unexpected(community_messages().text("cli.capture.options.unknown", {{"option", capture_display_text(option)}}));
    }

    return {};
}

expected<void, string> validate_options(const CaptureInspectionOptions& options) {
    if (options.sequence && !options.session) {
        return unexpected(community_messages().text("cli.capture.options.sequence"));
    }

    if (options.sessions && (options.details || options.sequence)) {
        return unexpected(community_messages().text("cli.capture.options.sessions"));
    }

    if (options.tui &&
        (options.sessions ||
         options.details ||
         options.offset != 0 ||
         options.limit != DEFAULT_CAPTURE_INSPECTION_LIMIT)) {
        return unexpected(community_messages().text("cli.capture.options.tui"));
    }

    if (options.statistics && (options.sessions || options.details)) {
        return unexpected(community_messages().text("cli.capture.options.stats"));
    }

    if (!options.hex &&
        options.payload_selection != CapturePayloadSelection::Any &&
        !options.tui) {
        return unexpected(community_messages().text("cli.capture.options.payload"));
    }

    return {};
}

}

expected<CaptureInspectionOptions, string> parse_capture_inspection_options(span<const string_view> arguments) {
    if (arguments.empty() || arguments.front().empty()) {
        return unexpected(community_messages().text("cli.capture.options.path"));
    }

    CaptureInspectionOptions options;
    options.path = arguments.front();

    for (size_t index = 1; index < arguments.size(); ++index) {
        const auto option = arguments[index];

        if (apply_flag(options, option)) {
            continue;
        }

        ++index;

        if (index == arguments.size()) {
            return unexpected(community_messages().text("cli.capture.options.missing", {{"option", capture_display_text(option)}}));
        }

        const auto applied = apply_option(options, option, arguments[index]);

        if (!applied) {
            return unexpected(applied.error());
        }
    }

    const auto valid = validate_options(options);

    if (!valid) {
        return unexpected(valid.error());
    }

    return options;
}

}
