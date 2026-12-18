// SPDX-License-Identifier: MPL-2.0

#include "control/ProgramTrace.hpp"

#include <algorithm>
#include <string_view>
#include <utility>

namespace m1tmc {

namespace {

constexpr std::size_t MAXIMUM_TRACE_BYTES = 64 * 1024;
constexpr std::size_t TRACE_ENTRY_OVERHEAD_BYTES = 256;
constexpr std::size_t MAXIMUM_PREVIEW_NODES = 32;
constexpr unsigned MAXIMUM_PREVIEW_DEPTH = 3;
constexpr std::size_t MAXIMUM_PREVIEW_TEXT_BYTES = 128;
constexpr std::size_t MAXIMUM_PREVIEW_ERROR_BYTES = 512;

std::string trace_text(std::string_view text, std::size_t maximum) {
    std::size_t end = std::min(text.size(), maximum);

    while (end < text.size() && end && (static_cast<unsigned char>(text[end]) & 0xc0) == 0x80) {
        --end;
    }

    return std::string(text.substr(0, end));
}

nlohmann::json trace_preview(const nlohmann::json& value, std::size_t& remaining, unsigned depth, bool& truncated) {
    if (!remaining || depth > MAXIMUM_PREVIEW_DEPTH) {
        truncated = true;

        if (value.is_array()) {
            return nlohmann::json::array();
        }

        if (value.is_object()) {
            return nlohmann::json::object();
        }

        return nlohmann::json{};
    }

    --remaining;

    if (value.is_string()) {
        const auto& text = value.get_ref<const std::string&>();
        truncated = truncated || text.size() > MAXIMUM_PREVIEW_TEXT_BYTES;
        return trace_text(text, MAXIMUM_PREVIEW_TEXT_BYTES);
    }

    if (!value.is_structured()) {
        return value;
    }

    auto result = value.is_array() ? nlohmann::json::array() : nlohmann::json::object();

    for (auto entry = value.begin(); entry != value.end(); ++entry) {
        if (!remaining || (value.is_object() && entry.key().size() > MAXIMUM_PREVIEW_TEXT_BYTES)) {
            truncated = true;
            break;
        }

        auto preview = trace_preview(*entry, remaining, depth + 1, truncated);

        if (value.is_array()) {
            result.push_back(std::move(preview));
        } else {
            result[entry.key()] = std::move(preview);
        }
    }

    return result;
}

}

ProgramTraceEntry ProgramTraceEntry::preview(const nlohmann::json& value, const std::string& type, const std::string& error) {
    ProgramTraceEntry entry;
    entry.type = type;
    entry.error = trace_text(error, MAXIMUM_PREVIEW_ERROR_BYTES);
    entry.truncated = error.size() > entry.error.size();

    std::size_t remaining = MAXIMUM_PREVIEW_NODES;
    entry.value = trace_preview(value, remaining, 0, entry.truncated);
    entry.value_size = value.is_structured() ? value.size() : 0;

    if (value.is_string()) {
        entry.value_size = value.get_ref<const std::string&>().size();
    }

    if (type == "object" &&
        value.contains("payloadSize") &&
        value.contains("protocolVersion") &&
        value.contains("id")) {
        static constexpr const char* packet_keys[] = {
            "id",
            "name",
            "direction",
            "state",
            "protocolVersion",
            "sessionId",
            "sequence",
            "protocolGeneration",
            "payloadSize",
            "origin"
        };

        for (const auto key : packet_keys) {
            if (value.contains(key)) {
                std::size_t budget = 2;
                entry.value[key] = trace_preview(value.at(key), budget, 0, entry.truncated);
            }
        }
    }

    return entry;
}

std::string ProgramTrace::bounded_line(const std::string& line, std::size_t maximum) {
    constexpr std::string_view suffix = " [truncated]";
    if (line.size() <= maximum) {
        return line;
    }

    if (maximum < suffix.size()) {
        return std::string(suffix.substr(0, maximum));
    }

    return trace_text(line, maximum - suffix.size()).append(suffix);
}

void ProgramTrace::append(ProgramTraceEntry entry) {
    if (entry.kind == "expression" && !entry.error.empty() && !failure_line) {
        failure_line = entry.line;
        failure_path = entry.path;
    }

    const auto limit = invocation ? 2 * MAXIMUM_TRACE_BYTES : MAXIMUM_TRACE_BYTES;
    if (bytes >= limit) {
        ++omitted;
        return;
    }

    const auto entry_bytes = entry.value.dump().size() + entry.loops.dump().size() + entry.kind.size() + entry.path.size() + entry.type.size() +
        entry.error.size() + TRACE_ENTRY_OVERHEAD_BYTES;

    if (entry_bytes > limit - bytes) {
        ++omitted;
        return;
    }

    bytes += entry_bytes;
    entries.push_back(std::move(entry));
}

}
