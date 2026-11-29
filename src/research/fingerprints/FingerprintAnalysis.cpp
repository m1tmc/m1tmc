// SPDX-License-Identifier: MPL-2.0

#include "research/FingerprintAnalysis.hpp"

#include "protocol/ProtocolVersion.hpp"
#include "research/CommandEvidence.hpp"
#include "research/FingerprintContext.hpp"
#include "research/FingerprintSignatures.hpp"

#include <algorithm>
#include <array>
#include <map>
#include <set>
#include <span>
#include <tuple>
#include <utility>

namespace m1tmc {

using std::array;
using std::map;
using std::move;
using std::nullopt;
using std::optional;
using std::pair;
using std::set;
using std::size_t;
using std::span;
using std::string;
using std::string_view;
using std::tie;
using std::to_string;
using std::uint64_t;
using std::vector;

namespace {

struct ClaimDescription {
    FingerprintFindingKind kind;
    string_view reason;
};

optional<ClaimDescription> claim_description(FingerprintSignal signal) {
    switch (signal) {
        case FingerprintSignal::StatusVersion:
            return ClaimDescription{
                FingerprintFindingKind::Advertised,
                "Version name advertised in Status; it can be customized."
            };
        case FingerprintSignal::StatusPlayersOnline:
        case FingerprintSignal::StatusPlayersMaximum:
            return ClaimDescription{
                FingerprintFindingKind::Advertised,
                "Player count reported in the server-list response at receipt; it may be customized and is not a live player census or tested capacity."
            };
        case FingerprintSignal::StatusProtocol:
            return ClaimDescription{
                FingerprintFindingKind::Advertised,
                "Protocol advertised in Status; it is distinct from the client's handshake version."
            };
        case FingerprintSignal::SecureChat:
            return ClaimDescription{
                FingerprintFindingKind::Advertised,
                "Secure-chat policy advertised in Status; runtime enforcement is not tested."
            };
        case FingerprintSignal::ServerBrand:
            return ClaimDescription{
                FingerprintFindingKind::Advertised,
                "Server brand received in minecraft:brand; this is a self-report."
            };
        case FingerprintSignal::PayloadChannel:
            return ClaimDescription{
                FingerprintFindingKind::Observed,
                "Original server traffic used this channel; its sender and payload semantics are not identified."
            };
        case FingerprintSignal::RegisteredChannel:
            return ClaimDescription{
                FingerprintFindingKind::Advertised,
                "Server advertised this channel in minecraft:register; registration does not prove use or plugin identity."
            };
        case FingerprintSignal::CommandTree:
            return ClaimDescription{
                FingerprintFindingKind::Observed,
                "Original command tree received for this session; its SHA-256 identifies these bytes, not the server implementation."
            };
        case FingerprintSignal::CommandSuggestion:
            return ClaimDescription{
                FingerprintFindingKind::Observed,
                "Original autocomplete response contained this text; it may be a command, argument or player name. The input context and plugin owner are undetermined."
            };
        case FingerprintSignal::SystemMessage:
            return ClaimDescription{
                FingerprintFindingKind::Observed,
                "Literal system-message text or untranslated component keys received during gameplay; wording is customizable and does not establish plugin ownership."
            };
        case FingerprintSignal::MenuTitle:
            return ClaimDescription{
                FingerprintFindingKind::Observed,
                "Literal menu-title text or untranslated component keys received during gameplay; this does not establish a plugin or associate the menu with a particular preceding action."
            };
    }

    return nullopt;
}

bool valid_source(const FingerprintEvidence& entry) {
    if (entry.id == 0 || entry.observations == 0 || entry.first.session == 0 || entry.first.session != entry.last.session) {
        return false;
    }

    const auto& first = entry.first;
    const auto& last = entry.last;

    if (first.context.direction != PacketDirection::ServerToClient || last.context.direction != PacketDirection::ServerToClient) {
        return false;
    }

    if (first.context.state != last.context.state || first.context.protocol_version != last.context.protocol_version) {
        return false;
    }

    if (first.packet_id != last.packet_id || entry.sample.identifier != first.packet_id) {
        return false;
    }

    switch (entry.signal) {
        case FingerprintSignal::StatusVersion:
        case FingerprintSignal::StatusProtocol:
        case FingerprintSignal::SecureChat:
        case FingerprintSignal::StatusPlayersOnline:
        case FingerprintSignal::StatusPlayersMaximum:
            return first.context.state == ProtocolState::Status;
        case FingerprintSignal::CommandTree:
        case FingerprintSignal::CommandSuggestion:
        case FingerprintSignal::SystemMessage:
        case FingerprintSignal::MenuTitle:
            return supports_play_context(first.context);
        default:
            return is_supported_interception_protocol(first.context.protocol_version) &&
                (first.context.state == ProtocolState::Configuration || first.context.state == ProtocolState::Play);
    }
}

bool is_space(char value) {
    return value == ' ' || value == '\t' || value == '\r' || value == '\n';
}

bool leading_token(string_view value, string_view token) {
    if (!value.starts_with(token)) {
        return false;
    }

    if (value.size() == token.size()) {
        return true;
    }

    const char next = value[token.size()];

    if (is_space(next) || next == '(') {
        return true;
    }

    if (next != '/' && next != '-' && next != ':') {
        return false;
    }

    return value.size() > token.size() + 1 &&
        value[token.size() + 1] >= '0' &&
        value[token.size() + 1] <= '9';
}

string_view software_family(string_view value) {
    while (!value.empty() && is_space(value.front())) {
        value.remove_prefix(1);
    }

    while (!value.empty() && is_space(value.back())) {
        value.remove_suffix(1);
    }

    string folded(value);

    for (char& character : folded) {
        if (character >= 'A' && character <= 'Z') {
            character = static_cast<char>(character + ('a' - 'A'));
        }
    }

    constexpr array<pair<string_view, string_view>, 12> families{{
        {"paper", "Paper"},
        {"purpur", "Purpur"},
        {"spigot", "Spigot"},
        {"craftbukkit", "CraftBukkit"},
        {"bukkit", "Bukkit"},
        {"fabric", "Fabric"},
        {"fabric-loader", "Fabric"},
        {"forge", "Forge"},
        {"neoforge", "NeoForge"},
        {"quilt", "Quilt"},
        {"quilt-loader", "Quilt"},
        {"vanilla", "Vanilla-compatible"}
    }};

    for (const auto& [token, family] : families) {
        if (leading_token(folded, token)) {
            return family;
        }
    }

    return {};
}

void add_finding(FingerprintReport& report, size_t maximum, const FingerprintEvidence& entry, FingerprintFindingKind kind, string_view key, string_view value, string_view reason, optional<FingerprintConfidence> confidence = nullopt) {
    const auto found = std::ranges::find_if(report.findings, [&](const FingerprintFinding& finding) {
        return finding.session == entry.first.session &&
            finding.kind == kind &&
            finding.key == key &&
            finding.value == value;
    });

    if (found == report.findings.end()) {
        if (report.findings.size() >= maximum) {
            ++report.omitted_findings;
            return;
        }

        report.findings.push_back({entry.first.session, kind, string(key), string(value), string(reason), confidence, {entry.id}});
        return;
    }

    if (std::ranges::find(found->evidence_ids, entry.id) == found->evidence_ids.end()) {
        found->evidence_ids.push_back(entry.id);
    }

    if (confidence && (!found->confidence || *confidence > *found->confidence)) {
        found->confidence = confidence;
        found->reason = reason;
    }
}

bool single_claim(FingerprintSignal signal) {
    return signal == FingerprintSignal::StatusVersion ||
        signal == FingerprintSignal::StatusProtocol ||
        signal == FingerprintSignal::SecureChat ||
        signal == FingerprintSignal::ServerBrand;
}

struct EvidenceContext {
    optional<CommandEvidence> commands;
    optional<CompletionContext> completion;
};

optional<EvidenceContext> read_evidence_context(const FingerprintEvidence& entry, FingerprintAnalysisLimits limits) {
    EvidenceContext result;

    if (entry.request) {
        if (limits.contextual) {
            result.completion = completion_context(entry);
        }

        if (!result.completion) {
            return nullopt;
        }
    }

    if (entry.signal == FingerprintSignal::SystemMessage || entry.signal == FingerprintSignal::MenuTitle) {
        const auto value = fingerprint_gameplay_value(entry.sample, entry.first.context, entry.signal, limits.value_bytes);

        if (!limits.contextual || !value || *value != entry.value) {
            return nullopt;
        }
    }

    if (entry.signal == FingerprintSignal::CommandTree) {
        if (entry.command_tree && command_evidence_matches(*entry.command_tree, entry.sample, entry.first.context)) {
            result.commands = *entry.command_tree;
        } else {
            result.commands = decode_command_evidence(entry.sample, entry.first.context);
        }

        if (result.commands->status != CommandEvidenceStatus::Complete || result.commands->summary != entry.value) {
            return nullopt;
        }
    }

    return result;
}

void add_completion_findings(FingerprintReport& report, size_t maximum, const FingerprintEvidence& entry, const CompletionContext& completion) {
    if (completion.target == CompletionTarget::Root) {
        const auto root = completed_root(completion, entry.value);

        if (root) {
            add_finding(report, maximum, entry, FingerprintFindingKind::Observed, "command.completion.root", *root, "Server autocomplete suggested this root for a retained input and matching transaction. This does not prove registration, execution or plugin ownership.");
        }
    } else if (completion.target == CompletionTarget::Argument) {
        add_finding(report, maximum, entry, FingerprintFindingKind::Observed, "command.completion.argument", entry.value, "Transaction-matched autocomplete replaces an argument in the retained input. This text is not a command root or plugin identity.");
    }
}

void add_software_findings(FingerprintReport& report, size_t maximum, const FingerprintEvidence& entry) {
    if (entry.signal == FingerprintSignal::ServerBrand || entry.signal == FingerprintSignal::StatusVersion) {
        const auto family = software_family(entry.value);

        if (!family.empty()) {
            string_view reason = "Recognized leading token in the advertised Status version name; this is a weak software hint.";
            auto confidence = FingerprintConfidence::Low;

            if (entry.signal == FingerprintSignal::ServerBrand) {
                reason = "Recognized leading server-brand token; self-reported, so forks, proxies and spoofing remain possible.";
                confidence = FingerprintConfidence::Medium;
            }

            add_finding(report, maximum, entry, FingerprintFindingKind::Inferred, "software.family", family, reason, confidence);
        }
    }

    if (entry.signal == FingerprintSignal::StatusProtocol) {
        for (const auto& protocol : supported_protocols()) {
            if (entry.value == to_string(protocol.version)) {
                add_finding(report, maximum, entry, FingerprintFindingKind::Inferred, "minecraft.compatibility", string(protocol.releases), "Advertised protocol " + to_string(protocol.version) + " is used by these releases; translation or customized Status data can hide the actual backend release.", FingerprintConfidence::Low);
            }
        }
    }
}

void detect_claim_conflict(FingerprintReport& report, size_t maximum, FingerprintSignal signal, const vector<const FingerprintEvidence*>& entries) {
    set<string_view> values;

    for (const FingerprintEvidence* entry : entries) {
        values.insert(entry->value);
    }

    if (values.size() < 2) {
        return;
    }

    for (const FingerprintEvidence* entry : entries) {
        add_finding(report, maximum, *entry, FingerprintFindingKind::Conflict, fingerprint_signal_name(signal), "multiple advertised values", "Advertised values changed within this session; all alternatives are retained, and no single value is treated as authoritative.");
    }
}

void detect_family_conflicts(FingerprintReport& report, size_t maximum) {
    map<uint64_t, vector<size_t>> families;

    for (size_t index = 0; index < report.findings.size(); ++index) {
        const auto& finding = report.findings[index];

        if (finding.kind == FingerprintFindingKind::Inferred && finding.key == "software.family") {
            families[finding.session].push_back(index);
        }
    }

    for (const auto& [session, indexes] : families) {
        if (indexes.size() < 2) {
            continue;
        }

        FingerprintFinding conflict{
            session,
            FingerprintFindingKind::Conflict,
            "software.family",
            "multiple candidates",
            "Different software-family tokens appeared in this session; a fork, proxy, backend switch or customized claim may explain them.",
            nullopt,
            {}
        };

        for (const size_t index : indexes) {
            auto& finding = report.findings[index];
            finding.confidence = FingerprintConfidence::Low;
            finding.reason += " Conflicting family claims in this session reduce confidence.";
            conflict.evidence_ids.insert(conflict.evidence_ids.end(), finding.evidence_ids.begin(), finding.evidence_ids.end());
        }

        if (report.findings.size() < maximum) {
            report.findings.push_back(move(conflict));
        } else {
            ++report.omitted_findings;
        }
    }
}

void add_command_findings(FingerprintReport& report, span<const FingerprintCommandTree> trees, FingerprintAnalysisLimits limits) {
    for (const auto& tree : trees) {
        for (const string& root : tree.commands.roots) {
            if (root.empty() || root.size() > limits.value_bytes) {
                ++report.omitted_findings;
                continue;
            }

            add_finding(report, limits.findings, *tree.evidence, FingerprintFindingKind::Advertised, "command.root", root, "Literal directly under the received command root; visibility depends on this session and permissions. Execution and plugin ownership are unverified.");

            const auto prefix = command_namespace(root);

            if (!prefix.empty()) {
                add_finding(report, limits.findings, *tree.evidence, FingerprintFindingKind::Observed, "command.namespace", prefix, "Prefix of an advertised root command; namespaces can be customized, proxied or reused, so this does not establish plugin identity or version.");
            }
        }
    }
}

void sort_findings(FingerprintReport& report) {
    for (auto& finding : report.findings) {
        std::ranges::sort(finding.evidence_ids);
        const auto duplicates = std::ranges::unique(finding.evidence_ids);
        finding.evidence_ids.erase(duplicates.begin(), duplicates.end());
    }

    std::ranges::sort(report.findings, [](const FingerprintFinding& left, const FingerprintFinding& right) {
        return tie(left.session, left.key, left.kind, left.value) < tie(right.session, right.key, right.kind, right.value);
    });
}

}

string_view fingerprint_finding_kind_name(FingerprintFindingKind kind) {
    switch (kind) {
        case FingerprintFindingKind::Advertised:
            return "advertised";
        case FingerprintFindingKind::Observed:
            return "observed";
        case FingerprintFindingKind::Inferred:
            return "inferred";
        case FingerprintFindingKind::Conflict:
            return "conflict";
    }

    return "unknown";
}

string_view fingerprint_confidence_name(FingerprintConfidence confidence) {
    return confidence == FingerprintConfidence::Medium ? "medium" : "low";
}

FingerprintReport analyze_fingerprint(const FingerprintSnapshot& snapshot, FingerprintAnalysisLimits limits) {
    FingerprintReport report;
    report.enabled = snapshot.enabled;
    report.stats = snapshot.stats;

    if (!report.enabled) {
        return report;
    }

    if (limits.signatures) {
        report.signature_catalog = limits.contextual ? FINGERPRINT_SIGNATURE_CATALOG : "m18.6-1";
    }

    map<pair<uint64_t, FingerprintSignal>, vector<const FingerprintEvidence*>> claims;
    vector<FingerprintCommandTree> command_trees;
    vector<const FingerprintEvidence*> analyzed;
    set<uint64_t> seen;
    const size_t count = std::min(snapshot.entries.size(), limits.evidence);
    report.omitted_evidence = snapshot.entries.size() - count;

    for (size_t index = 0; index < count; ++index) {
        const auto& entry = snapshot.entries[index];
        const auto description = claim_description(entry.signal);

        if (entry.value.size() > limits.value_bytes || !description || !valid_source(entry) || !seen.insert(entry.id).second) {
            ++report.omitted_evidence;
            continue;
        }

        auto context = read_evidence_context(entry, limits);

        if (!context) {
            ++report.omitted_evidence;
            continue;
        }

        ++report.analyzed_evidence;
        analyzed.push_back(&entry);
        string_view reason = description->reason;

        if (limits.contextual && entry.signal == FingerprintSignal::CommandSuggestion) {
            reason = "Original autocomplete response contained this text. Retained transaction matches are described by command.completion findings; unmatched replies keep unknown input context. Plugin ownership is undetermined.";
        }

        add_finding(report, limits.findings, entry, description->kind, fingerprint_signal_name(entry.signal), entry.value, reason);

        if (context->completion) {
            add_completion_findings(report, limits.findings, entry, *context->completion);
        }

        if (context->commands) {
            command_trees.push_back({&entry, move(*context->commands)});
        }

        if (single_claim(entry.signal)) {
            claims[{entry.first.session, entry.signal}].push_back(&entry);
        }

        add_software_findings(report, limits.findings, entry);
    }

    for (const auto& [key, entries] : claims) {
        detect_claim_conflict(report, limits.findings, key.second, entries);
    }

    detect_family_conflicts(report, limits.findings);

    if (limits.signatures) {
        append_fingerprint_signatures(report, analyzed, command_trees, limits);
    }

    add_command_findings(report, command_trees, limits);
    sort_findings(report);

    return report;
}

}
