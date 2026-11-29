// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "protocol/StructuredPacketDecoder.hpp"
#include "research/CommandEvidence.hpp"
#include "research/FingerprintCollector.hpp"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>

namespace m1tmc {

inline constexpr std::size_t COMPLETION_REQUEST_BYTES = 2048;
inline constexpr std::int64_t COMPLETION_REQUEST_TIMEOUT_US = 30000000;

enum class CompletionTarget { Unknown, Root, Argument };

struct CompletionRequest {
    std::optional<std::int32_t> transaction;
    std::string input;
};

struct CompletionContext {
    std::string input;
    CompletionTarget target = CompletionTarget::Unknown;

    std::size_t start = 0;
    std::size_t end = 0;
    std::size_t root_start = 0;
    std::size_t root_end = 0;
};

std::optional<CompletionRequest> decode_completion_request(const MinecraftPacket& packet, const PacketContext& context);
std::optional<CompletionContext> match_completion(const FingerprintRequest& request, const FingerprintSource& response, const CommandEvidence& commands);
std::optional<CompletionContext> completion_context(const FingerprintEvidence& evidence);
std::optional<std::string> completed_root(const CompletionContext& context, std::string_view suggestion);
std::string_view completion_target_name(CompletionTarget target);

std::expected<std::string, StructuredDecodeStatus> fingerprint_gameplay_value(const MinecraftPacket& packet, const PacketContext& context, FingerprintSignal signal, std::size_t maximum = 512);

}
