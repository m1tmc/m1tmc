// SPDX-License-Identifier: MPL-2.0

#pragma once

#include <cstdint>
#include <filesystem>
#include <initializer_list>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace m1tmc {

class Localization {
public:
    using Arguments = std::initializer_list<std::pair<std::string_view, std::string_view>>;

    Localization();
    Localization(std::string_view language, const std::filesystem::path& directory);

    static bool valid_language(std::string_view language);
    static std::vector<std::string> available_languages(const std::filesystem::path& directory);

    const std::string& language() const;
    const std::string& warning() const;
    std::string text(std::string_view key, Arguments arguments = {}, std::optional<std::uint64_t> count = {}) const;

private:
    struct Message {
        std::string one;
        std::string other;
        bool plural = false;
    };

    std::map<std::string, Message, std::less<>> english;
    std::map<std::string, Message, std::less<>> translated;
    std::string selected_language = "en";
    std::string selection_warning;
    bool singular_one = true;
};

Localization& community_messages();

}
