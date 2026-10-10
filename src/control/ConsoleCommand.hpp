#pragma once

#include "protocol/MinecraftPacket.hpp"
#include "protocol/PacketDirection.hpp"

#include <cstdint>
#include <expected>
#include <string>
#include <string_view>

namespace m1tmc {

enum class ConsoleAction { Help, Sessions, Send, History, Inspect, Replay, DraftCreate, DraftList, DraftInspect, DraftEdit, DraftEditField, DraftSend, DraftDelete, DraftCompare, DraftReset, InterceptArm, InterceptInspect, InterceptForward, InterceptDrop, InterceptOff, InterceptEdit, InterceptEditField, InterceptReset, InterceptCompare, Entities, EntityHistory, Fingerprint, FingerprintEvidence, FingerprintPacket, FingerprintExport, FingerprintCompare, MutationGenerate, MutationList, MutationInspect, MutationDraft, MutationExport, MutationScript };

struct ConsoleCommand {
    ConsoleAction action;
    std::uint64_t session = 0;
    PacketDirection direction = PacketDirection::ClientToServer;
    MinecraftPacket packet{};
    std::uint64_t sequence = 0;
    bool filtered = false;
    std::uint64_t draft_id = 0;
    std::string expression = {};
    std::uint64_t timeout_ms = 5000;
    std::int32_t entity_id = 0;
    std::uint64_t entity_generation = 0;
    bool include_removed_entities = false;
    std::uint64_t evidence_id = 0;
    std::string file_path = {};
    std::uint64_t baseline_session = 0;
};

std::expected<ConsoleCommand, std::string> parse_console_command(std::string_view text);

}
