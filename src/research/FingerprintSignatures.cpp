// SPDX-License-Identifier: MPL-2.0

#include "research/FingerprintSignatures.hpp"

#include "codec/PacketReader.hpp"
#include "codec/VarInt.hpp"
#include "protocol/ProtocolVersion.hpp"
#include "research/FingerprintContext.hpp"

#include <algorithm>
#include <array>
#include <tuple>
#include <utility>

namespace m1tmc {

using std::array;
using std::byte;
using std::move;
using std::size_t;
using std::span;
using std::string;
using std::string_view;
using std::tie;
using std::vector;

namespace {

constexpr size_t MAXIMUM_CHANNEL_BYTES = 512;
constexpr size_t MAXIMUM_REGISTERED_CHANNELS = 128;
constexpr size_t MAXIMUM_SIGNATURE_PAYLOAD_BYTES = 128 * 1024;

struct Signature {
    string_view id;
    string_view candidate;
    string_view key;
    string_view root;
    string_view name_space;
    string_view source;
};

constexpr array<Signature, 8> SIGNATURES{{{"essentials.command", "Essentials family", "plugin.candidate", "essentials", "essentials",
                                              "https://github.com/EssentialsX/Essentials/blob/2.x/Essentials/src/main/resources/plugin.yml"},
    {"luckperms.command", "LuckPerms", "plugin.candidate", "luckperms", "luckperms", "https://luckperms.net/wiki/Command-Usage"},
    {"worldedit.command", "WorldEdit", "plugin.candidate", "worldedit", "worldedit", "https://worldedit.enginehub.org/en/latest/commands/"},
    {"worldguard.command", "WorldGuard", "plugin.candidate", "worldguard", "worldguard", "https://worldguard.enginehub.org/en/latest/commands/"},
    {"viaversion.command", "ViaVersion", "plugin.candidate", "viaversion", "viaversion",
        "https://viaversion.atlassian.net/wiki/spaces/VIAVERSION/pages/54100023/Installation"},
    {"grimac.command", "GrimAC", "anticheat.candidate", "grim", "grimac", "https://github.com/GrimAnticheat/Grim/wiki/Commands"},
    {"vulcan.command", "Vulcan", "anticheat.candidate", "vulcan", "vulcan", "https://vulcanac.net/wiki/usage/commands/"},
    {"nocheatplus.command", "NoCheatPlus", "anticheat.candidate", "nocheatplus", "nocheatplus",
        "https://github.com/NoCheatPlus/NoCheatPlus/blob/master/NCPPlugin/src/main/resources/plugin.yml"}}};

string candidate_reason(string_view key, string_view candidate) {
    if (key == "integration.candidate") {
        return "Exact plugin-messaging channel hint. Compatible implementations and forwarding plugins can use it; this does not establish a BungeeCord proxy, installed plugin, backend location or version.";
    }
    if (candidate == "Essentials family") {
        return "Command-name signature suggests the Essentials family, including EssentialsX and compatible forks. Names can be reused, hidden or proxied; installation, exact implementation and version are unverified.";
    }
    return "Command-name signature suggests this candidate. Names can be customized, reused, hidden or proxied; installation, implementation location and version are unverified. Compatible forks may expose the same commands.";
}

void add_match(vector<FingerprintFinding>& findings, const FingerprintEvidence& evidence, string_view id, string_view key, string_view candidate,
    string_view signal, string_view value, string_view source, FingerprintConfidence confidence) {
    auto finding = std::ranges::find_if(
        findings, [&](const FingerprintFinding& entry) { return entry.session == evidence.first.session && entry.key == key && entry.value == candidate; });
    if (finding == findings.end()) {
        const auto reason = candidate_reason(key, candidate);
        findings.push_back({evidence.first.session, FingerprintFindingKind::Inferred, string(key), string(candidate), reason, confidence, {evidence.id}});
        finding = findings.end() - 1;
    }
    if (confidence > *finding->confidence) {
        finding->confidence = confidence;
    }
    if (std::ranges::find(finding->evidence_ids, evidence.id) == finding->evidence_ids.end()) {
        finding->evidence_ids.push_back(evidence.id);
    }
    const auto match = std::ranges::find_if(finding->signature_matches,
        [&](const FingerprintSignatureMatch& entry) { return entry.signature == id && entry.signal == signal && entry.value == value; });
    if (match == finding->signature_matches.end()) {
        finding->signature_matches.push_back({string(id), string(signal), string(value), string(source), {evidence.id}});
    } else if (std::ranges::find(match->evidence_ids, evidence.id) == match->evidence_ids.end()) {
        match->evidence_ids.push_back(evidence.id);
    }
}

bool valid_registered_channel(string_view name) {
    if (name.empty() || name.size() > MAXIMUM_CHANNEL_BYTES) {
        return false;
    }
    const auto colon = name.find(':');
    if (colon == 0 || colon == name.size() - 1) {
        return false;
    }
    for (size_t index = 0; index < name.size(); ++index) {
        const char character = name[index];
        const bool letter = character >= 'a' && character <= 'z';
        const bool digit = character >= '0' && character <= '9';
        if (letter || digit || character == '.' || character == '-' || character == '_') {
            continue;
        }
        if (character == ':' && index == colon) {
            continue;
        }
        if (character == '/' && (colon == string_view::npos || index > colon)) {
            continue;
        }
        return false;
    }
    return true;
}

bool registration_contains(span<const byte> data, string_view channel) {
    const string_view names(reinterpret_cast<const char*>(data.data()), data.size());
    bool matched = false;
    size_t count = 0;
    size_t start = 0;
    while (start < names.size()) {
        const auto end = names.find('\0', start);
        const auto length = end == string_view::npos ? names.size() - start : end - start;
        const auto name = names.substr(start, length);
        if (!valid_registered_channel(name) || ++count > MAXIMUM_REGISTERED_CHANNELS) {
            return false;
        }
        if (name == channel) {
            matched = true;
        }
        if (end == string_view::npos) {
            break;
        }
        start = end + 1;
    }
    return matched;
}

bool supported_channel(const FingerprintEvidence& evidence) {
    const auto& source = evidence.first;
    if (!is_supported_interception_protocol(source.context.protocol_version) || evidence.sample.payload.size() > MAXIMUM_SIGNATURE_PAYLOAD_BYTES) {
        return false;
    }
    const auto configuration_id = get_configuration_custom_payload_identifier(source.context);
    const bool configuration = configuration_id && source.packet_id == *configuration_id;
    const bool play = source.context.direction == PacketDirection::ServerToClient && is_play_packet(source.packet_id, "custom_payload", source.context);
    if (!configuration && !play) {
        return false;
    }
    PacketReader reader(evidence.sample.payload);
    const auto channel = reader.read_string(MAXIMUM_CHANNEL_BYTES);
    if (!channel) {
        return false;
    }
    if (evidence.signal == FingerprintSignal::PayloadChannel) {
        return *channel == evidence.value;
    }
    if (evidence.signal != FingerprintSignal::RegisteredChannel || *channel != "minecraft:register") {
        return false;
    }
    const auto length = decode_varint(evidence.sample.payload);
    if (!length || !length->has_value()) {
        return false;
    }
    const size_t offset = (**length).encoded_byte_count + channel->size();
    return registration_contains(span<const byte>(evidence.sample.payload).subspan(offset), evidence.value);
}

void match_command_roots(vector<FingerprintFinding>& candidates, const FingerprintCommandTree& tree, size_t maximum_value) {
    for (const string& root : tree.commands.roots) {
        if (root.empty() || root.size() > maximum_value) {
            continue;
        }
        const auto name_space = command_namespace(root);
        for (const Signature& signature : SIGNATURES) {
            const bool namespaced = name_space == signature.name_space;
            if (root != signature.root && !namespaced) {
                continue;
            }
            const string_view signal = namespaced ? "command.namespace" : "command.root";
            const string_view value = namespaced ? name_space : string_view(root);
            const auto confidence = namespaced ? FingerprintConfidence::Medium : FingerprintConfidence::Low;
            add_match(candidates, *tree.evidence, signature.id, signature.key, signature.candidate, signal, value, signature.source, confidence);
        }
    }
}

void match_completion_root(vector<FingerprintFinding>& candidates, const FingerprintEvidence& entry) {
    const auto context = completion_context(entry);
    if (!context) {
        return;
    }
    const auto root = completed_root(*context, entry.value);
    if (!root) {
        return;
    }
    const auto name_space = command_namespace(*root);
    for (const Signature& signature : SIGNATURES) {
        const bool namespaced = name_space == signature.name_space && command_namespace(entry.value) == signature.name_space;
        const bool branded = entry.value == signature.root && (*root == signature.root || name_space == signature.name_space);
        if (!branded && !namespaced) {
            continue;
        }
        const string_view signal = namespaced ? "command.completion.namespace" : "command.completion.root";
        const string_view value = namespaced ? name_space : string_view(entry.value);
        add_match(candidates, entry, signature.id, signature.key, signature.candidate, signal, value, signature.source, FingerprintConfidence::Low);
    }
}

void explain_confidence(FingerprintFinding& candidate) {
    if (candidate.key == "integration.candidate") {
        if (*candidate.confidence == FingerprintConfidence::Medium) {
            candidate.reason += " Medium confidence reflects observed use of the outer channel; its data remains opaque.";
        } else {
            candidate.reason += " Low confidence reflects registration alone; actual channel use is unobserved.";
        }
        return;
    }
    const bool only_completions = std::ranges::all_of(
        candidate.signature_matches, [](const FingerprintSignatureMatch& match) { return match.signal.starts_with("command.completion."); });
    if (only_completions) {
        candidate.reason += " Low confidence reflects an exact transaction-matched autocomplete root signature; registration and execution are unverified.";
    } else if (*candidate.confidence == FingerprintConfidence::Medium) {
        candidate.reason += " Medium confidence reflects an exact advertised namespace match.";
    } else {
        candidate.reason += " Low confidence reflects only an exact branded root-command name.";
    }
}

}

void append_fingerprint_signatures(
    FingerprintReport& report, span<const FingerprintEvidence* const> evidence, span<const FingerprintCommandTree> commands, FingerprintAnalysisLimits limits) {
    vector<FingerprintFinding> candidates;
    for (const auto& tree : commands) {
        match_command_roots(candidates, tree, limits.value_bytes);
    }
    for (const FingerprintEvidence* entry : evidence) {
        if (limits.contextual && entry->request) {
            match_completion_root(candidates, *entry);
        }
        if (entry->value != "bungeecord:main" || !supported_channel(*entry)) {
            continue;
        }
        if (entry->signal != FingerprintSignal::PayloadChannel && entry->signal != FingerprintSignal::RegisteredChannel) {
            continue;
        }
        const bool used = entry->signal == FingerprintSignal::PayloadChannel;
        const auto confidence = used ? FingerprintConfidence::Medium : FingerprintConfidence::Low;
        add_match(candidates, *entry, "bungeecord.messaging", "integration.candidate", "BungeeCord-compatible messaging",
            fingerprint_signal_name(entry->signal), entry->value, "https://docs.papermc.io/paper/dev/plugin-messaging/", confidence);
    }
    std::ranges::sort(candidates, [](const FingerprintFinding& left, const FingerprintFinding& right) {
        return tie(left.session, left.key, left.value) < tie(right.session, right.key, right.value);
    });
    for (auto& candidate : candidates) {
        if (candidate.value.size() > limits.value_bytes || report.findings.size() >= limits.findings) {
            ++report.omitted_findings;
            continue;
        }
        explain_confidence(candidate);
        std::ranges::sort(candidate.evidence_ids);
        std::ranges::sort(candidate.signature_matches, [](const FingerprintSignatureMatch& left, const FingerprintSignatureMatch& right) {
            return tie(left.signature, left.signal, left.value) < tie(right.signature, right.signal, right.value);
        });
        for (auto& match : candidate.signature_matches) {
            std::ranges::sort(match.evidence_ids);
        }
        report.findings.push_back(move(candidate));
    }
}

}
