// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "protocol/MinecraftPacket.hpp"
#include "protocol/PacketContext.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace m1tmc {

enum class CommandEvidenceStatus { Complete, Malformed, Limited };

struct CommandEvidence {
    CommandEvidenceStatus status = CommandEvidenceStatus::Malformed;
    std::size_t nodes = 0;
    std::size_t root_index = 0;

    std::optional<std::int32_t> transaction_id;
    std::int32_t start = 0;
    std::int32_t length = 0;

    std::vector<std::string> roots;
    std::vector<std::string> suggestions;
    std::string summary;
    std::string message;
};

CommandEvidence decode_command_evidence(const MinecraftPacket& packet, const PacketContext& context);
bool command_evidence_matches(const CommandEvidence& evidence, const MinecraftPacket& packet, const PacketContext& context);
std::string command_namespace(const std::string& command);

}
