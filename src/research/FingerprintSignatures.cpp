#include "research/FingerprintSignatures.hpp"
#include "research/FingerprintContext.hpp"
#include "codec/PacketReader.hpp"
#include "codec/VarInt.hpp"
#include "protocol/versions/v772/ConfigurationPacketDefinitions.hpp"
#include "protocol/versions/v772/PlayPacketDefinitions.hpp"

#include <algorithm>
#include <array>
#include <tuple>
#include <utility>

namespace m1tmc {

using std::array;
using std::byte;
using std::move;
using std::nullopt;
using std::size_t;
using std::span;
using std::string;
using std::string_view;
using std::tie;
using std::uint64_t;
using std::vector;

namespace {

struct Signature {
    string_view id;
    string_view candidate;
    string_view key;
    string_view root;
    string_view name_space;
    string_view source;
};

constexpr array<Signature, 8> SIGNATURES{{
    {"essentials.command", "Essentials family", "plugin.candidate", "essentials", "essentials", "https://github.com/EssentialsX/Essentials/blob/2.x/Essentials/src/main/resources/plugin.yml"},
    {"luckperms.command", "LuckPerms", "plugin.candidate", "luckperms", "luckperms", "https://luckperms.net/wiki/Command-Usage"},
    {"worldedit.command", "WorldEdit", "plugin.candidate", "worldedit", "worldedit", "https://worldedit.enginehub.org/en/latest/commands/"},
    {"worldguard.command", "WorldGuard", "plugin.candidate", "worldguard", "worldguard", "https://worldguard.enginehub.org/en/latest/commands/"},
    {"viaversion.command", "ViaVersion", "plugin.candidate", "viaversion", "viaversion", "https://viaversion.atlassian.net/wiki/spaces/VIAVERSION/pages/54100023/Installation"},
    {"grimac.command", "GrimAC", "anticheat.candidate", "grim", "grimac", "https://github.com/GrimAnticheat/Grim/wiki/Commands"},
    {"vulcan.command", "Vulcan", "anticheat.candidate", "vulcan", "vulcan", "https://vulcanac.net/wiki/usage/commands/"},
    {"nocheatplus.command", "NoCheatPlus", "anticheat.candidate", "nocheatplus", "nocheatplus", "https://github.com/NoCheatPlus/NoCheatPlus/blob/master/NCPPlugin/src/main/resources/plugin.yml"}
}};

void add_match(vector<FingerprintFinding>& findings, const FingerprintEvidence& evidence, string_view id, string_view key, string_view candidate, string_view signal, string_view value, string_view source, FingerprintConfidence confidence) {
    auto found = std::ranges::find_if(findings, [&](const auto& entry) { return entry.session == evidence.first.session && entry.key == key && entry.value == candidate; });
    if (found == findings.end()) {
        string reason;
        if (key == "integration.candidate") reason = "Exact plugin-messaging channel hint. Compatible implementations and forwarding plugins can use it; this does not establish a BungeeCord proxy, installed plugin, backend location or version.";
        else if (candidate == "Essentials family") reason = "Command-name signature suggests the Essentials family, including EssentialsX and compatible forks. Names can be reused, hidden or proxied; installation, exact implementation and version are unverified.";
        else reason = "Command-name signature suggests this candidate. Names can be customized, reused, hidden or proxied; installation, implementation location and version are unverified. Compatible forks may expose the same commands.";
        findings.push_back({evidence.first.session, FingerprintFindingKind::Inferred, string(key), string(candidate), reason, confidence, {evidence.id}});
        found = findings.end() - 1;
    }
    if (confidence > *found->confidence) found->confidence = confidence;
    if (std::ranges::find(found->evidence_ids, evidence.id) == found->evidence_ids.end()) found->evidence_ids.push_back(evidence.id);
    const auto match = std::ranges::find_if(found->signature_matches, [&](const auto& entry) { return entry.signature == id && entry.signal == signal && entry.value == value; });
    if (match == found->signature_matches.end()) found->signature_matches.push_back({string(id), string(signal), string(value), string(source), {evidence.id}});
    else if (std::ranges::find(match->evidence_ids, evidence.id) == match->evidence_ids.end()) match->evidence_ids.push_back(evidence.id);
}

bool supported_channel(const FingerprintEvidence& evidence) {
    const auto& source = evidence.first;
    if (source.context.protocol_version != MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8 || evidence.sample.payload.size() > 128 * 1024) return false;
    const bool configuration = source.context.state == ProtocolState::Configuration && source.packet_id == v772::CLIENTBOUND_CONFIGURATION_CUSTOM_PAYLOAD_PACKET_IDENTIFIER;
    const bool play = source.context.state == ProtocolState::Play && source.packet_id == v772::CLIENTBOUND_CUSTOM_PAYLOAD_PACKET_IDENTIFIER;
    if (!configuration && !play) return false;
    PacketReader reader(evidence.sample.payload);
    const auto channel = reader.read_string(512);
    if (!channel) return false;
    if (evidence.signal == FingerprintSignal::PayloadChannel) return *channel == evidence.value;
    if (evidence.signal != FingerprintSignal::RegisteredChannel || *channel != "minecraft:register") return false;
    const auto length = decode_varint(evidence.sample.payload);
    if (!length || !length->has_value()) return false;
    const size_t offset = (**length).encoded_byte_count + channel->size();
    const auto data = span<const byte>(evidence.sample.payload).subspan(offset);
    const string_view names(reinterpret_cast<const char*>(data.data()), data.size());
    bool matched = false;
    size_t count = 0, start = 0;
    while (start < names.size()) {
        const auto end = names.find('\0', start);
        const auto name = names.substr(start, end == string_view::npos ? names.size() - start : end - start);
        if (name.empty() || name.size() > 512 || ++count > 128) return false;
        const auto colon = name.find(':');
        if (colon == 0 || colon == name.size() - 1) return false;
        for (size_t index = 0; index < name.size(); ++index) {
            const char character = name[index];
            if ((character >= 'a' && character <= 'z') || (character >= '0' && character <= '9') || character == '.' || character == '-' || character == '_') continue;
            if (character == ':' && index == colon) continue;
            if (character == '/' && (colon == string_view::npos || index > colon)) continue;
            return false;
        }
        if (name == evidence.value) matched = true;
        if (end == string_view::npos) break;
        start = end + 1;
    }
    return matched;
}

}

void append_fingerprint_signatures(FingerprintReport& report, span<const FingerprintEvidence* const> evidence, span<const FingerprintCommandTree> commands, FingerprintAnalysisLimits limits) {
    vector<FingerprintFinding> candidates;
    for (const auto& tree : commands) {
        for (const auto& root : tree.commands.roots) {
            if (root.empty() || root.size() > limits.value_bytes) continue;
            const auto name_space = command_namespace(root);
            for (const auto& signature : SIGNATURES) {
                const bool namespaced = name_space == signature.name_space;
                if (root != signature.root && !namespaced) continue;
                add_match(candidates, *tree.evidence, signature.id, signature.key, signature.candidate, namespaced ? "command.namespace" : "command.root", namespaced ? name_space : string_view(root), signature.source, namespaced ? FingerprintConfidence::Medium : FingerprintConfidence::Low);
            }
        }
    }
    for (const auto* entry : evidence) {
        if (limits.contextual && entry->request) {
            const auto context = completion_context(*entry);
            const auto root = context ? completed_root(*context, entry->value) : nullopt;
            if (root) {
                const auto name_space = command_namespace(*root);
                for (const auto& signature : SIGNATURES) {
                    const bool namespaced = name_space == signature.name_space && command_namespace(entry->value) == signature.name_space;
                    const bool branded = entry->value == signature.root && (*root == signature.root || name_space == signature.name_space);
                    if (!branded && !namespaced) continue;
                    add_match(candidates, *entry, signature.id, signature.key, signature.candidate, namespaced ? "command.completion.namespace" : "command.completion.root", namespaced ? name_space : string_view(entry->value), signature.source, FingerprintConfidence::Low);
                }
            }
        }
        if (entry->value != "bungeecord:main" || !supported_channel(*entry)) continue;
        if (entry->signal != FingerprintSignal::PayloadChannel && entry->signal != FingerprintSignal::RegisteredChannel) continue;
        const bool used = entry->signal == FingerprintSignal::PayloadChannel;
        add_match(candidates, *entry, "bungeecord.messaging", "integration.candidate", "BungeeCord-compatible messaging", fingerprint_signal_name(entry->signal), entry->value, "https://docs.papermc.io/paper/dev/plugin-messaging/", used ? FingerprintConfidence::Medium : FingerprintConfidence::Low);
    }
    std::ranges::sort(candidates, [](const auto& left, const auto& right) { return tie(left.session, left.key, left.value) < tie(right.session, right.key, right.value); });
    for (auto& candidate : candidates) {
        if (candidate.value.size() > limits.value_bytes || report.findings.size() >= limits.findings) { ++report.omitted_findings; continue; }
        if (candidate.key == "integration.candidate") candidate.reason += *candidate.confidence == FingerprintConfidence::Medium ? " Medium confidence reflects observed use of the outer channel; its data remains opaque." : " Low confidence reflects registration alone; actual channel use is unobserved.";
        else {
            const bool only_completions = std::ranges::all_of(candidate.signature_matches, [](const auto& match) { return match.signal.starts_with("command.completion."); });
            candidate.reason += only_completions ? " Low confidence reflects an exact transaction-matched autocomplete root signature; registration and execution are unverified." : *candidate.confidence == FingerprintConfidence::Medium ? " Medium confidence reflects an exact advertised namespace match." : " Low confidence reflects only an exact branded root-command name.";
        }
        std::ranges::sort(candidate.evidence_ids);
        std::ranges::sort(candidate.signature_matches, [](const auto& left, const auto& right) { return tie(left.signature, left.signal, left.value) < tie(right.signature, right.signal, right.value); });
        for (auto& match : candidate.signature_matches) std::ranges::sort(match.evidence_ids);
        report.findings.push_back(move(candidate));
    }
}

}
