// SPDX-License-Identifier: MPL-2.0

#include "research/FingerprintPresentation.hpp"

#include "research/CommandEvidence.hpp"
#include "ui/localization/Localization.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <set>

namespace m1tmc {

using std::string;
using std::vector;

namespace {

string display_value(const string& raw) {
    const auto quoted = nlohmann::json(raw).dump(-1, ' ', true, nlohmann::json::error_handler_t::replace);
    return quoted.substr(1, quoted.size() - 2);
}

}

vector<string> describe_fingerprint_support(const FingerprintFinding& finding, const FingerprintSnapshot& snapshot, bool details) {
    vector<string> lines;
    std::set<string> references;
    std::set<string> namespaces;
    std::set<std::uint64_t> suggested_namespaces;
    if (finding.key == "command.namespace") {
        namespaces.insert(finding.value);
    }

    for (const auto& match : finding.signature_matches) {
        string line;
        if (match.signal == "command.namespace") {
            namespaces.insert(match.value);
            line = community_messages().text("cli.fingerprint.match.namespace", {{"value", match.value}});
        } else if (match.signal == "command.root") {
            line = community_messages().text("cli.fingerprint.match.command", {{"value", match.value}});
        } else if (match.signal == "command.completion.namespace") {
            suggested_namespaces.insert(match.evidence_ids.begin(), match.evidence_ids.end());
            line = community_messages().text("cli.fingerprint.match.suggested_namespace", {{"value", match.value}});
        } else if (match.signal == "command.completion.root") {
            line = community_messages().text("cli.fingerprint.match.suggestion", {{"value", match.value}});
        } else if (match.signal == "minecraft:register.channel") {
            line = community_messages().text("cli.fingerprint.match.registered", {{"value", match.value}});
        } else if (match.signal == "custom_payload.channel") {
            line = community_messages().text("cli.fingerprint.match.traffic", {{"value", match.value}});
        }

        if (details && finding.signature_matches.size() > 1) {
            string ids;
            for (const auto id : match.evidence_ids) {
                if (!ids.empty()) {
                    ids += ", ";
                }
                ids += std::to_string(id);
            }
            line = community_messages().text("cli.fingerprint.match.evidence", {{"match", line}, {"ids", ids}});
        }

        lines.push_back(std::move(line));
        references.insert(match.source);
    }

    if (finding.kind == FingerprintFindingKind::Inferred || finding.kind == FingerprintFindingKind::Conflict || finding.key == "command.namespace") {
        std::set<string> seen;
        for (const auto& entry : snapshot.entries) {
            if (std::ranges::find(finding.evidence_ids, entry.id) == finding.evidence_ids.end()) {
                continue;
            }

            const auto append = [&](const string& line) {
                if (seen.insert(line).second) {
                    lines.push_back(line);
                }
            };
            const auto value = display_value(entry.value);

            if (entry.signal == FingerprintSignal::ServerBrand) {
                append(community_messages().text("cli.fingerprint.match.brand", {{"value", value}}));
            } else if (entry.signal == FingerprintSignal::StatusVersion) {
                append(community_messages().text("cli.fingerprint.match.version", {{"value", value}}));
            } else if (entry.signal == FingerprintSignal::StatusProtocol) {
                append(community_messages().text("cli.fingerprint.match.protocol", {{"value", value}}));
            } else if (entry.signal == FingerprintSignal::SecureChat) {
                append(community_messages().text("cli.fingerprint.match.secure_chat", {{"value", value}}));
            } else if (entry.command_tree && !namespaces.empty()) {
                for (const auto& root : entry.command_tree->roots) {
                    if (namespaces.contains(command_namespace(root))) {
                        append(community_messages().text("cli.fingerprint.match.command", {{"value", display_value(root)}}));
                    }
                }
            } else if (entry.signal == FingerprintSignal::CommandSuggestion && suggested_namespaces.contains(entry.id)) {
                append(community_messages().text("cli.fingerprint.match.suggestion", {{"value", value}}));
            }
        }
    }

    if (details) {
        for (const auto& source : references) {
            lines.push_back(community_messages().text("cli.fingerprint.match.reference", {{"url", source}}));
        }
    }

    return lines;
}

}
