// SPDX-License-Identifier: MPL-2.0

#include "NativeOperations.hpp"

#include "codec/Utf8.hpp"

#include <algorithm>
#include <charconv>

namespace m1tmc::native {

namespace {

std::u32string scalars(string_view text) {
    const auto bytes = std::as_bytes(std::span(text));
    std::u32string result;
    size_t position = 0;

    while (position < bytes.size()) {
        const auto point = next_utf8(bytes, position);

        if (!point) {
            throw std::invalid_argument("Invalid UTF-8.");
        }

        result.push_back(*point);
    }

    return result;
}

string from_codepoints(const json& points) {
    string result;

    for (const auto& value : points) {
        const auto point = count(value, 0x10ffff);

        if (point >= 0xd800 && point <= 0xdfff) {
            throw std::invalid_argument("A surrogate is not a Unicode scalar.");
        }

        if (point <= 0x7f) {
            result.push_back(static_cast<char>(point));
            continue;
        }

        if (point <= 0x7ff) {
            result.push_back(static_cast<char>(0xc0 | (point >> 6)));
        } else {
            if (point <= 0xffff) {
                result.push_back(static_cast<char>(0xe0 | (point >> 12)));
            } else {
                result.push_back(static_cast<char>(0xf0 | (point >> 18)));
                result.push_back(static_cast<char>(0x80 | ((point >> 12) & 63)));
            }

            result.push_back(static_cast<char>(0x80 | ((point >> 6) & 63)));
        }

        result.push_back(static_cast<char>(0x80 | (point & 63)));
    }

    return result;
}

bool matches(string_view text, string_view pattern, ProgramWork& work) {
    const auto input = scalars(text);
    const auto tokens = scalars(pattern);

    if (input.size() * tokens.size() > 1024 * 1024) {
        throw std::invalid_argument("Pattern matching exceeds 1048576 comparisons.");
    }

    std::vector<unsigned char> matched(input.size() + 1);
    matched[0] = true;

    for (auto token : tokens) {
        work.charge(input.size() + 1);

        if (token == U'*') {
            for (size_t i = 1; i <= input.size(); ++i) {
                matched[i] = matched[i] || matched[i - 1];
            }
        } else {
            for (size_t i = input.size(); i > 0; --i) {
                matched[i] = matched[i - 1] && (token == U'?' || token == input[i - 1]);
            }

            matched[0] = false;
        }
    }

    return matched.back();
}

void append(string& output, string_view part) {
    if (part.size() > MAXIMUM_NATIVE_STRING_BYTES - output.size()) {
        throw std::invalid_argument("String exceeds 4096 bytes.");
    }

    output.append(part);
}

json split_or_replace(string_view text, string_view separator, const string* replacement) {
    if (separator.empty()) {
        throw std::invalid_argument("Use a nonempty separator.");
    }

    string output;
    auto items = json::array();

    while (true) {
        const auto next = text.find(separator);
        const auto part = text.substr(0, next);

        if (replacement) {
            append(output, part);

            if (next != string_view::npos) {
                append(output, *replacement);
            }
        } else {
            if (items.size() >= MAXIMUM_COLLECTION_ENTRIES) {
                throw std::invalid_argument("Split exceeds 1024 items.");
            }

            items.push_back(string(part));
        }

        if (next == string_view::npos) {
            break;
        }

        text.remove_prefix(next + separator.size());
    }

    if (replacement) {
        return output;
    }

    return items;
}

string fixed(const json& value, size_t digits) {
    if (value.is_number_integer()) {
        string result = program_number_text(value);

        if (digits) {
            result += "." + string(digits, '0');
        }

        return result;
    }

    char buffer[64];
    const auto formatted = std::to_chars(buffer, buffer + sizeof(buffer), decimal(value), std::chars_format::fixed, static_cast<int>(digits));

    if (formatted.ec != std::errc{}) {
        throw std::invalid_argument("Cannot format this number.");
    }

    return string(buffer, formatted.ptr);
}

}

json text(string_view name, const json& args, ProgramWork& work) {
    if (name == "from_codepoints") {
        return from_codepoints(args[0]);
    }

    if (name == "fixed") {
        return fixed(args[0], count(args[1], 17));
    }

    if (name == "join") {
        string result;

        for (size_t index = 0; index < args[0].size(); ++index) {
            const auto& item = args[0][index];

            if (!item.is_string()) {
                throw std::invalid_argument("Join requires a list of strings.");
            }

            if (index) {
                append(result, text_of(args[1]));
            }

            append(result, text_of(item));
        }

        return result;
    }

    const string_view input = text_of(args[0]);

    if (name == "upper" || name == "lower") {
        string result(input);

        for (auto& c : result) {
            if (name == "upper" && c >= 'a' && c <= 'z') {
                c -= 'a' - 'A';
            } else if (name == "lower" && c >= 'A' && c <= 'Z') {
                c += 'a' - 'A';
            }
        }

        return result;
    }

    if (name == "trim") {
        constexpr string_view spaces = " \t\r\n\v\f";
        const auto first = input.find_first_not_of(spaces);

        if (first == string_view::npos) {
            return "";
        }

        return string(input.substr(first, input.find_last_not_of(spaces) - first + 1));
    }

    if (name == "characters" || name == "codepoints") {
        const auto points = scalars(input);

        if (name == "characters") {
            return points.size();
        }

        if (points.size() > MAXIMUM_COLLECTION_ENTRIES) {
            throw std::invalid_argument("More than 1024 code points.");
        }

        return json::array_t(points.begin(), points.end());
    }

    if (name == "substring") {
        const auto bytes = std::as_bytes(std::span(input));
        std::vector<size_t> positions{0};
        size_t position = 0;

        while (position < input.size()) {
            if (!next_utf8(bytes, position)) {
                throw std::invalid_argument("Invalid UTF-8.");
            }

            positions.push_back(position);
        }

        const auto start = offset(args[1], args[2], positions.size() - 1);
        const auto end = start + integer_bits(args[2]);

        return string(input.substr(positions[start], positions[end] - positions[start]));
    }

    const auto& part = text_of(args[1]);

    if (name == "starts_with") {
        return input.starts_with(part);
    }

    if (name == "ends_with") {
        return input.ends_with(part);
    }

    if (name == "matches") {
        return matches(input, part, work);
    }

    if (name == "find") {
        const auto found = input.find(part);

        if (found == string_view::npos) {
            return -1;
        }

        return scalars(input.substr(0, found)).size();
    }

    return split_or_replace(input, part, name == "replace_text" ? &text_of(args[2]) : nullptr);
}

}
