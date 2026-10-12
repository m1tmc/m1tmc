#pragma once

#include "protocol/MinecraftPacket.hpp"
#include "protocol/PacketDirection.hpp"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace m1tmc {

enum class ExperimentAction {
    Send,
    Packet,
    Set,
    SetValue,
    Capture,
    Let,
    If,
    Else,
    Replace,
    CapturePacket,
    Wait,
    Await
};

struct ExperimentStep {
    ExperimentAction action = ExperimentAction::Send;
    std::string name;
    std::string expression;
    std::string field;
    std::size_t line = 0;
    std::size_t jump = 0;
    std::uint64_t wait_ms = 0;
    PacketDirection direction = PacketDirection::ClientToServer;
    MinecraftPacket packet{};
    std::optional<std::uint64_t> await_ms;
    std::string condition;
};

struct ExperimentScript {
    std::vector<ExperimentStep> steps;
    std::size_t sends = 0;
    std::uint64_t duration_ms = 0;
};

std::expected<ExperimentScript, std::string> parse_experiment_script(std::string_view text);
std::expected<ExperimentScript, std::string> load_experiment_script(const std::filesystem::path& path);

}
