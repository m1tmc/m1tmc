// SPDX-License-Identifier: MPL-2.0

#include "ui/localization/Localization.hpp"

#include "EnglishCatalog.hpp"
#include "platform/Files.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <set>

namespace m1tmc {

namespace {

constexpr std::size_t MAXIMUM_CATALOG_BYTES = 1024 * 1024;

std::optional<std::set<std::string>> parameters(std::string_view text) {
    std::set<std::string> names;

    for (std::size_t index = 0; index < text.size(); ++index) {
        if (text[index] == '}') {
            return {};
        }

        if (text[index] != '{') {
            continue;
        }

        const auto end = text.find('}', index + 1);

        if (end == std::string_view::npos || end == index + 1) {
            return {};
        }

        const auto name = text.substr(index + 1, end - index - 1);

        if (name.find('{') != std::string_view::npos) {
            return {};
        }

        names.emplace(name);
        index = end;
    }

    return names;
}

}

bool Localization::valid_language(std::string_view language) {
    return !language.empty() && language.size() <= 35 &&
        std::ranges::all_of(language, [](unsigned char character) {
            return (character >= 'a' && character <= 'z') ||
                (character >= '0' && character <= '9') || character == '-';
        }) && language.front() != '-' && language.back() != '-' && language.find("--") == std::string_view::npos;
}

std::vector<std::string> Localization::available_languages(const std::filesystem::path& directory) {
    std::vector<std::string> languages{"en"};

    if (directory.empty()) {
        return languages;
    }

    std::error_code error;
    std::filesystem::directory_iterator entry(directory, error);
    const std::filesystem::directory_iterator end;

    while (!error && entry != end) {
        const auto file = entry->path();
        const auto tag = file.stem().string();

        if (file.extension() == ".json" && tag != "en" && valid_language(tag) && entry->is_regular_file(error)) {
            const Localization candidate(tag, directory);

            if (candidate.warning().empty()) {
                languages.push_back(tag);
            }
        }

        entry.increment(error);
    }

    std::ranges::sort(languages.begin() + 1, languages.end());

    return languages;
}

Localization::Localization() {
    const auto document = nlohmann::json::parse(ENGLISH_CATALOG);

    for (const auto& [key, value] : document.at("messages").items()) {
        if (value.is_string()) {
            english.emplace(key, Message{value.get<std::string>(), {}, false});
        } else {
            english.emplace(key, Message{value.at("one").get<std::string>(), value.at("other").get<std::string>(), true});
        }
    }
}

Localization::Localization(std::string_view language, const std::filesystem::path& directory) : Localization() {
    if (language == "en") {
        return;
    }

    if (!valid_language(language)) {
        selection_warning = "Invalid language selection; using English.";
        return;
    }

    if (directory.empty()) {
        selection_warning = "Language catalog unavailable; using English.";
        return;
    }

    const auto contents = read_bounded_file(directory / (std::string(language) + ".json"), MAXIMUM_CATALOG_BYTES);

    if (!contents) {
        selection_warning = "Language catalog unavailable; using English.";
        return;
    }

    try {
        const auto document = nlohmann::json::parse(*contents);
        const auto catalog_language = document.at("language").get<std::string>();
        const auto rule = document.at("plural_rule").get<std::string>();

        if (catalog_language != language || !document.at("messages").is_object() || (rule != "one-other" && rule != "other")) {
            selection_warning = "Invalid language catalog; using English.";
            return;
        }

        singular_one = rule == "one-other";

        for (const auto& [key, source] : english) {
            const auto entry = document.at("messages").find(key);

            if (entry == document.at("messages").end()) {
                continue;
            }

            Message message;
            message.plural = source.plural;

            if (!source.plural && entry->is_string()) {
                message.one = entry->get<std::string>();
            } else if (source.plural && entry->is_object() && entry->size() == (singular_one ? 2 : 1) && entry->contains("other") && entry->at("other").is_string()) {
                message.other = entry->at("other").get<std::string>();

                if (singular_one && entry->contains("one") && entry->at("one").is_string()) {
                    message.one = entry->at("one").get<std::string>();
                } else if (!singular_one) {
                    message.one = message.other;
                }
            }

            if (
                message.one.empty() ||
                (source.plural && message.other.empty()) ||
                parameters(message.one) != parameters(source.one) ||
                (source.plural && parameters(message.other) != parameters(source.other))
            ) {
                continue;
            }

            translated.emplace(key, std::move(message));
        }

        selected_language = language;
    } catch (const nlohmann::json::exception&) {
        translated.clear();
        selection_warning = "Invalid language catalog; using English.";
    }
}

const std::string& Localization::language() const {
    return selected_language;
}

const std::string& Localization::warning() const {
    return selection_warning;
}

std::string Localization::text(std::string_view key, Arguments arguments, std::optional<std::uint64_t> count) const {
    const auto source = english.find(key);

    if (source == english.end()) {
        return std::string(key);
    }

    const auto translation = translated.find(key);
    const bool localized = translation != translated.end();
    const auto& message = localized ? translation->second : source->second;
    const bool one = count == 1 && (!localized || singular_one);
    const auto& pattern = message.plural && !one ? message.other : message.one;
    std::string result;

    for (std::size_t index = 0; index < pattern.size();) {
        if (pattern[index] != '{') {
            result += pattern[index++];
            continue;
        }

        const auto end = pattern.find('}', index + 1);

        if (end == std::string::npos) {
            result += pattern.substr(index);
            break;
        }

        const auto name = std::string_view(pattern).substr(index + 1, end - index - 1);
        const auto argument = std::ranges::find_if(arguments, [name](const auto& value) { return value.first == name; });

        if (name == "count" && count) {
            result += std::to_string(*count);
        } else if (argument != arguments.end()) {
            result += argument->second;
        } else {
            result += pattern.substr(index, end - index + 1);
        }

        index = end + 1;
    }

    return result;
}

Localization& community_messages() {
    static Localization messages;
    return messages;
}

}
