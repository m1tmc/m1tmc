// SPDX-License-Identifier: MPL-2.0

#include "control/InterceptionWorkspace.hpp"

#include "control/PacketInjection.hpp"

#include <charconv>
#include <sstream>

namespace m1tmc {

using std::errc;
using std::expected;
using std::from_chars;
using std::istringstream;
using std::string;
using std::string_view;
using std::unexpected;

expected<InterceptionCommand, string> parse_interception_rule(string_view text) {
    if (text.size() > MAXIMUM_INTERCEPTION_RULE_CHARACTERS) {
        return unexpected("Interception rule exceeds 96 characters.");
    }

    istringstream input{string(text)};
    string direction;
    string identifier;

    if (!(input >> direction >> identifier)) {
        return unexpected("Use <c2s|s2c> <packet-id> [<100..30000|unlimited> [selected|ordered]].");
    }

    const auto selector = parse_packet_selector(direction, identifier);

    if (!selector) {
        return unexpected(selector.error());
    }

    InterceptionCommand command{InterceptionAction::Arm};
    command.direction = selector->direction;
    command.identifier = selector->identifier;

    string timeout;

    if (input >> timeout && timeout == "unlimited") {
        command.hold_mode = InterceptionHoldMode::UntilReleased;
    } else if (!timeout.empty()) {
        const auto parsed = from_chars(timeout.data(), timeout.data() + timeout.size(), command.timeout_ms);
        const bool complete_number = parsed.ec == errc{} && parsed.ptr == timeout.data() + timeout.size();

        if (!complete_number ||
            command.timeout_ms < MINIMUM_INTERCEPTION_TIMEOUT_MS ||
            command.timeout_ms > MAXIMUM_INTERCEPTION_TIMEOUT_MS) {
            return unexpected("Interception timeout must be between 100 and 30000 milliseconds.");
        }
    }

    string policy;

    if (input >> policy) {
        if (policy == "selected") {
            command.policy = InterceptionPolicy::SelectedOnly;
        } else if (policy != "ordered") {
            return unexpected("Holding policy must be selected or ordered.");
        }
    }

    string extra;

    if (input >> extra) {
        return unexpected("Unexpected interception rule arguments.");
    }

    return command;
}

}
