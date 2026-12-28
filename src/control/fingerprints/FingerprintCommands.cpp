// SPDX-License-Identifier: MPL-2.0

#include "control/FingerprintFiles.hpp"

#include "control/FingerprintInspection.hpp"
#include "research/FingerprintComparison.hpp"
#include "ui/localization/Localization.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <charconv>

namespace m1tmc {

using nlohmann::json;
using std::expected;
using std::size_t;
using std::span;
using std::string;
using std::string_view;
using std::uint64_t;
using std::unexpected;

namespace {

expected<uint64_t, string> positive_number(string_view text) {
    uint64_t value = 0;
    const auto result = std::from_chars(text.data(), text.data() + text.size(), value);

    if (result.ec != std::errc{} || result.ptr != text.data() + text.size() || !value) {
        return unexpected(community_messages().text("cli.fingerprint.ids"));
    }

    return value;
}

}

int run_fingerprint_inspection(span<const string_view> arguments, std::ostream& output, std::ostream& errors) {
    if (arguments.size() == 1 && arguments.front() == "--help") {
        output << community_messages().text("cli.fingerprint.inspection_help");
        return 0;
    }
    if (arguments.empty() || arguments.size() % 2 == 0) {
        errors << community_messages().text("cli.fingerprint.inspection_help");
        return 1;
    }

    uint64_t session = 0;
    uint64_t evidence = 0;

    for (size_t index = 1; index < arguments.size(); index += 2) {
        const auto number = positive_number(arguments[index + 1]);

        if (!number) {
            errors << number.error() << '\n';
            return 1;
        }

        if (arguments[index] == "--session" && !session) {
            session = *number;
        } else if (arguments[index] == "--evidence" && !evidence) {
            evidence = *number;
        } else {
            errors << community_messages().text("cli.fingerprint.inspection_help");
            return 1;
        }
    }

    auto archive = load_fingerprint_archive(arguments.front());

    if (!archive) {
        errors << archive.error() << '\n';
        return 1;
    }
    if (session) {
        auto selected = make_fingerprint_archive(archive->snapshot, session, archive->target);

        if (!selected) {
            errors << selected.error() << '\n';
            return 1;
        }

        archive->snapshot = std::move(selected->snapshot);
    }

    if (evidence) {
        const auto found = std::ranges::find(archive->snapshot.entries, evidence, &FingerprintEvidence::id);

        if (found == archive->snapshot.entries.end()) {
            errors << community_messages().text("cli.fingerprint.evidence");
            return 1;
        }

        output << describe_fingerprint_packet(*found);
    } else {
        output << community_messages().text("cli.fingerprint.saved", {
            {"target", json(archive->target).dump(-1, ' ', true)},
            {"timestamp", std::to_string(archive->saved_at_unix_us)}
        })
               << describe_fingerprint_report(analyze_fingerprint(archive->snapshot), archive->snapshot);
    }

    return 0;
}

int run_fingerprint_comparison(span<const string_view> arguments, std::ostream& output, std::ostream& errors) {
    if (arguments.size() == 1 && arguments.front() == "--help") {
        output << community_messages().text("cli.fingerprint.comparison_help");
        return 0;
    }
    if (arguments.size() < 2 || arguments.size() % 2 != 0) {
        errors << community_messages().text("cli.fingerprint.comparison_help");
        return 1;
    }

    uint64_t before_session = 0;
    uint64_t after_session = 0;

    for (size_t index = 2; index < arguments.size(); index += 2) {
        const auto number = positive_number(arguments[index + 1]);

        if (!number) {
            errors << number.error() << '\n';
            return 1;
        }

        if (arguments[index] == "--before-session" && !before_session) {
            before_session = *number;
        } else if (arguments[index] == "--after-session" && !after_session) {
            after_session = *number;
        } else {
            errors << community_messages().text("cli.fingerprint.comparison_help");
            return 1;
        }
    }

    const auto before = load_fingerprint_archive(arguments[0]);
    const auto after = load_fingerprint_archive(arguments[1]);

    if (!before || !after) {
        errors << (!before ? before.error() : after.error()) << '\n';
        return 1;
    }

    const auto comparison = compare_fingerprint_archives(*before, *after, before_session, after_session);

    if (!comparison) {
        errors << comparison.error() << '\n';
        return 1;
    }

    output << describe_fingerprint_comparison(*comparison);

    return 0;
}

}
