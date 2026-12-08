// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "platform/Files.hpp"

#include <algorithm>
#include <filesystem>
#include <random>
#include <stdexcept>
#include <string>
#include <string_view>

namespace m1tmc {

struct AgentSocketRecord {
    static constexpr std::string_view prefix = "m1tmc-agent-socket-v2 ";
    static constexpr std::string_view idle = "m1tmc-agent-socket-v2 idle\n";
    static constexpr std::size_t maximum_size = 256;

    std::string lock_id;
    std::string name;
    std::string identity;

    std::string encode() const {
        return std::string(prefix) + lock_id + "\n" + name + " " + identity + "\n";
    }

    static AgentSocketRecord decode(std::string_view bytes) {
        if (!bytes.starts_with(prefix) || !bytes.ends_with('\n')) {
            return {};
        }

        bytes.remove_prefix(prefix.size());
        bytes.remove_suffix(1);
        const auto end = bytes.find('\n');

        if (end == bytes.npos || end == 0) {
            return {};
        }

        const auto lock_id = bytes.substr(0, end);
        bytes.remove_prefix(end + 1);

        const auto separator = bytes.find(' ');
        const auto name = bytes.substr(0, separator);

        if (separator == bytes.npos || name.empty() || name.size() > 16 || name.find_first_not_of("0123456789abcdef") != name.npos) {
            return {};
        }

        return {std::string(lock_id), std::string(name), std::string(bytes.substr(separator + 1))};
    }

    static std::filesystem::path record_path(std::filesystem::path file) {
        file += ".owner";
        return file;
    }

    static void save(const std::filesystem::path& file, std::string_view record) {
        const auto saved = atomic_save(record_path(file), record);

        if (!saved) {
            throw std::runtime_error("Could not save agent socket ownership. " + saved.error());
        }
    }

    static std::filesystem::path new_stage(const std::filesystem::path& file, std::size_t maximum_path_bytes) {
        const auto prefix_size = file.u8string().size() - file.filename().u8string().size();

        if (file.filename().empty() || prefix_size >= maximum_path_bytes) {
            throw std::invalid_argument("Agent socket path needs a filename");
        }

        std::random_device random;
        const auto length = std::min<std::size_t>(16, maximum_path_bytes - prefix_size);

        auto filename = file.filename().u8string();
        std::ranges::transform(filename, filename.begin(), [](char8_t value) {
            return value >= u8'A' && value <= u8'F' ? static_cast<char8_t>(value - u8'A' + u8'a') : value;
        });

        for (unsigned attempt = 0; attempt < 64; ++attempt) {
            std::string name(length, '0');

            for (auto& digit : name) {
                digit = "0123456789abcdef"[random() & 15];
            }

            const auto stage = file.parent_path() / name;
            if (stage.filename().u8string() != filename && !std::filesystem::exists(std::filesystem::symlink_status(stage))) {
                return stage;
            }
        }

        throw std::runtime_error("No unused staging name fits beside the agent socket");
    }
};

}
