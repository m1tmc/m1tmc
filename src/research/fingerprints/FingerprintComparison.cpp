// SPDX-License-Identifier: MPL-2.0

#include "research/FingerprintComparison.hpp"

#include "ui/localization/Localization.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <map>
#include <sstream>
#include <utility>

namespace m1tmc {

using nlohmann::json;
using std::expected;
using std::map;
using std::ostringstream;
using std::pair;
using std::size_t;
using std::string;
using std::string_view;
using std::uint64_t;
using std::unexpected;
using std::vector;

namespace {

expected<FingerprintArchive, string> select_session(const FingerprintArchive& archive, uint64_t session, string_view side) {
    if (!session) {
        const auto sessions = fingerprint_sessions(archive.snapshot);

        if (sessions.size() > 1) {
            return unexpected(community_messages().text(side));
        }

        if (archive.session != 0) {
            session = archive.session;
        } else if (!sessions.empty()) {
            session = sessions.front();
        }
    }

    auto result = make_fingerprint_archive(archive.snapshot, session, archive.target);

    if (!result) {
        return unexpected(community_messages().text(string(side) + "_error", {{"reason", result.error()}}));
    }

    result->saved_at_unix_us = archive.saved_at_unix_us;

    return result;
}

vector<string> semantic_values(const vector<FingerprintFinding>& findings) {
    vector<string> values;

    for (const auto& finding : findings) {
        json matches = json::array();

        for (const auto& match : finding.signature_matches) {
            matches.push_back({{"signature", match.signature}, {"signal", match.signal}, {"value", match.value}, {"source", match.source}});
        }

        json value{
            {"value", finding.value},
            {"confidence", finding.confidence ? json(fingerprint_confidence_name(*finding.confidence)) : json(nullptr)},
            {"reason", finding.reason},
            {"signature_matches", std::move(matches)}
        };
        values.push_back(value.dump());
    }

    std::ranges::sort(values);

    return values;
}

string escaped_value(string_view value) {
    return json(value).dump(-1, ' ', true, json::error_handler_t::replace);
}

void describe_side(ostringstream& output, string_view name, const FingerprintArchive& archive, const vector<FingerprintFinding>& findings) {
    output << community_messages().text(name, {
        {"session", std::to_string(archive.session)},
        {"target", escaped_value(archive.target)}
    });

    if (findings.empty()) {
        output << community_messages().text("cli.fingerprint.comparison.empty");
    }

    for (const auto& finding : findings) {
        output << "  " << escaped_value(finding.value);

        if (finding.confidence) {
            output << " confidence=" << fingerprint_confidence_name(*finding.confidence);
        }

        output << " evidence=";

        for (size_t index = 0; index < finding.evidence_ids.size(); ++index) {
            output << (index ? "," : "") << finding.evidence_ids[index];
        }

        output << '\n' << "  " << finding.reason << '\n';

        for (const auto& match : finding.signature_matches) {
            output << community_messages().text("cli.fingerprint.comparison.signature", {
                {"signature", match.signature},
                {"signal", match.signal},
                {"value", escaped_value(match.value)},
                {"source", match.source}
            });
        }
    }
}

}

string_view fingerprint_change_name(FingerprintChangeKind change) {
    switch (change) {
        case FingerprintChangeKind::Added:
            return "added";
        case FingerprintChangeKind::NotObserved:
            return "not observed";
        case FingerprintChangeKind::Changed:
            return "changed";
        case FingerprintChangeKind::Unchanged:
            return "unchanged";
    }

    return "unknown";
}

expected<FingerprintComparison, string> compare_fingerprint_archives(const FingerprintArchive& before, const FingerprintArchive& after, uint64_t before_session, uint64_t after_session) {
    auto left = select_session(before, before_session, "cli.fingerprint.comparison.before_snapshot");
    auto right = select_session(after, after_session, "cli.fingerprint.comparison.after_snapshot");

    if (!left) {
        return unexpected(left.error());
    }

    if (!right) {
        return unexpected(right.error());
    }

    FingerprintComparison comparison{std::move(*left), std::move(*right), {}};
    map<pair<FingerprintFindingKind, string>, FingerprintChange> groups;

    for (const auto& finding : analyze_fingerprint(comparison.before.snapshot).findings) {
        auto& group = groups[{finding.kind, finding.key}];
        group.kind = finding.kind;
        group.key = finding.key;
        group.before.push_back(finding);
    }

    for (const auto& finding : analyze_fingerprint(comparison.after.snapshot).findings) {
        auto& group = groups[{finding.kind, finding.key}];
        group.kind = finding.kind;
        group.key = finding.key;
        group.after.push_back(finding);
    }

    for (auto& [key, group] : groups) {
        static_cast<void>(key);
        std::ranges::sort(group.before, {}, &FingerprintFinding::value);
        std::ranges::sort(group.after, {}, &FingerprintFinding::value);

        if (group.before.empty()) {
            group.change = FingerprintChangeKind::Added;
        } else if (group.after.empty()) {
            group.change = FingerprintChangeKind::NotObserved;
        } else if (semantic_values(group.before) == semantic_values(group.after)) {
            group.change = FingerprintChangeKind::Unchanged;
        } else {
            group.change = FingerprintChangeKind::Changed;
        }

        comparison.changes.push_back(std::move(group));
    }

    return comparison;
}

string describe_fingerprint_change(const FingerprintComparison& comparison, const FingerprintChange& change) {
    ostringstream output;
    output << fingerprint_change_name(change.change) << " | " << fingerprint_finding_kind_name(change.kind) << " | " << change.key << '\n';
    describe_side(output, "cli.fingerprint.comparison.side_before", comparison.before, change.before);
    describe_side(output, "cli.fingerprint.comparison.side_after", comparison.after, change.after);
    output << community_messages().text("cli.fingerprint.comparison.evidence");

    return output.str();
}

string describe_fingerprint_comparison(const FingerprintComparison& comparison) {
    ostringstream output;
    output << community_messages().text("cli.fingerprint.comparison.title");
    output << community_messages().text("cli.fingerprint.comparison.before", {
        {"session", std::to_string(comparison.before.session)},
        {"target", escaped_value(comparison.before.target)},
        {"saved_at_unix_us", std::to_string(comparison.before.saved_at_unix_us)}
    });
    output << community_messages().text("cli.fingerprint.comparison.after", {
        {"session", std::to_string(comparison.after.session)},
        {"target", escaped_value(comparison.after.target)},
        {"saved_at_unix_us", std::to_string(comparison.after.saved_at_unix_us)}
    });

    if (comparison.before.target != comparison.after.target) {
        output << community_messages().text("cli.fingerprint.comparison.targets");
    }

    size_t added = 0;
    size_t absent = 0;
    size_t changed = 0;
    size_t unchanged = 0;

    for (const auto& change : comparison.changes) {
        if (change.change == FingerprintChangeKind::Added) {
            ++added;
        } else if (change.change == FingerprintChangeKind::NotObserved) {
            ++absent;
        } else if (change.change == FingerprintChangeKind::Changed) {
            ++changed;
        } else {
            ++unchanged;
        }
    }

    output << community_messages().text("cli.fingerprint.comparison.groups", {
        {"added", std::to_string(added)},
        {"absent", std::to_string(absent)},
        {"changed", std::to_string(changed)},
        {"unchanged", std::to_string(unchanged)}
    }, comparison.changes.size());
    output << community_messages().text("cli.fingerprint.comparison.limits");

    for (const auto& archive : {&comparison.before, &comparison.after}) {
        const auto& stats = archive->snapshot.stats;

        if (stats.evicted_evidence || stats.skipped_packets || stats.malformed_packets || stats.rejected_signals) {
            output << (archive == &comparison.before ? community_messages().text("cli.fingerprint.comparison.before_partial", {
                {"evicted", std::to_string(stats.evicted_evidence)},
                {"skipped", std::to_string(stats.skipped_packets)},
                {"malformed", std::to_string(stats.malformed_packets)},
                {"rejected", std::to_string(stats.rejected_signals)}
            }) : community_messages().text("cli.fingerprint.comparison.after_partial", {
                {"evicted", std::to_string(stats.evicted_evidence)},
                {"skipped", std::to_string(stats.skipped_packets)},
                {"malformed", std::to_string(stats.malformed_packets)},
                {"rejected", std::to_string(stats.rejected_signals)}
            }));
        }
    }

    for (const auto& change : comparison.changes) {
        output << '\n' << describe_fingerprint_change(comparison, change);
    }

    return output.str();
}

}
