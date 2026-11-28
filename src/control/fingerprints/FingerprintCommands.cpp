// SPDX-License-Identifier: MPL-2.0

#include "control/FingerprintFiles.hpp"

#include "control/FingerprintInspection.hpp"
#include "research/FingerprintComparison.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <charconv>

namespace m1tmc {

using nlohmann::json;
using std::expected;
using std::move;
using std::size_t;
using std::span;
using std::string;
using std::string_view;
using std::uint64_t;
using std::unexpected;

namespace {

constexpr string_view INSPECTION_HELP =
    "Usage: m1tmc inspect-fingerprint <file> [--session <number>] [--evidence <id>]\nSaved files are read-only; evidence IDs refer to this file's original packet samples.\n";
constexpr string_view COMPARISON_HELP =
    "Usage: m1tmc compare-fingerprints <before-file> <after-file> [--before-session <number>] [--after-session <number>]\nSelect one session per side when a file contains several sessions. Session numbers are local to each recording.\nExit 0 means comparison completed; differences are not errors. No packets are sent.\n";

expected<uint64_t, string> positive_number(string_view text) {
    uint64_t value = 0;
    const auto result = std::from_chars(text.data(), text.data() + text.size(), value);

    if (result.ec != std::errc{} || result.ptr != text.data() + text.size() || !value) {
        return unexpected("Session and evidence IDs must be positive decimal integers.");
    }

    return value;
}

}

int run_fingerprint_inspection(span<const string_view> arguments, std::ostream& output, std::ostream& errors) {
    if (arguments.size() == 1 && arguments.front() == "--help") {
        output << INSPECTION_HELP;
        return 0;
    }
    if (arguments.empty() || arguments.size() % 2 == 0) {
        errors << INSPECTION_HELP;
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
            errors << INSPECTION_HELP;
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

        archive->snapshot = move(selected->snapshot);
    }

    if (evidence) {
        const auto found = std::ranges::find(archive->snapshot.entries, evidence, &FingerprintEvidence::id);

        if (found == archive->snapshot.entries.end()) {
            errors << "Evidence ID is absent from the selected saved snapshot.\n";
            return 1;
        }

        output << describe_fingerprint_packet(*found);
    } else {
        output << "Saved fingerprint | target=" << json(archive->target).dump(-1, ' ', true) << " | saved_at_unix_us=" << archive->saved_at_unix_us << '\n'
               << describe_fingerprint_report(analyze_fingerprint(archive->snapshot));
    }

    return 0;
}

int run_fingerprint_comparison(span<const string_view> arguments, std::ostream& output, std::ostream& errors) {
    if (arguments.size() == 1 && arguments.front() == "--help") {
        output << COMPARISON_HELP;
        return 0;
    }
    if (arguments.size() < 2 || arguments.size() % 2 != 0) {
        errors << COMPARISON_HELP;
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
            errors << COMPARISON_HELP;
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
