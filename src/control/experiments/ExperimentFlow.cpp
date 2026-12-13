// SPDX-License-Identifier: MPL-2.0

#include "control/ExperimentFlow.hpp"

#include "control/ExperimentScript.hpp"
#include "control/ExperimentExpression.hpp"

#include <charconv>
#include <map>
#include <sstream>

namespace m1tmc {

using std::expected;
using std::size_t;
using std::string;
using std::string_view;
using std::unexpected;
using std::vector;

namespace {

constexpr size_t MAXIMUM_SOURCE_LINE_BYTES = 8192;
constexpr size_t MAXIMUM_CONTROL_DEPTH = 8;
constexpr unsigned int MAXIMUM_REPEAT_COUNT = 16;

struct SourceBlock {
    size_t start;
    string kind;
    unsigned count = 0;
    bool has_else = false;
};

struct RepeatBlock {
    size_t end;
    unsigned count;
};

using RepeatBlocks = std::map<size_t, RepeatBlock>;

expected<void, string> read_source_lines(string_view text, vector<ExperimentSourceLine>& lines, RepeatBlocks& repeats) {
    vector<SourceBlock> blocks;
    std::istringstream input{string(text)};
    string line;
    size_t number = 0;
    size_t physical_line = 0;
    string continued;
    int braces = 0;

    while (std::getline(input, line)) {
        ++physical_line;

        if (continued.empty()) {
            number = physical_line;
        }

        const auto error = [number](const string& reason) {
            return unexpected("Line " + std::to_string(number) + ": " + reason);
        };

        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }

        const auto first = line.find_first_not_of(" \t");

        if (first == string::npos) {
            continue;
        }

        line = line.substr(first, line.find_last_not_of(" \t") - first + 1);

        if (braces || line.starts_with("insert ") || line.starts_with("webhook ") || line.starts_with("show ") || line.starts_with("return ") || line.starts_with("call ") || line.starts_with("let ") || line.starts_with("state ") || line.contains('=')) {
            bool quoted = false;
            bool escaped = false;

            for (const char ch : line) {
                if (escaped) {
                    escaped = false;
                } else if (quoted && ch == '\\') {
                    escaped = true;
                } else if (ch == '"') {
                    quoted = !quoted;
                } else if (!quoted && ch == '{') {
                    ++braces;
                } else if (!quoted && ch == '}' && braces) {
                    --braces;
                }
            }

            if (braces) {
                continued += line + " ";
                continue;
            }

            if (!continued.empty()) {
                line = continued + line;
                continued.clear();
            }
        }

        if (lines.size() == MAXIMUM_SCRIPT_STATEMENTS) {
            return error("Script exceeds 256 source statements.");
        }

        std::istringstream tokens(line);
        string action;
        string argument;
        string extra;
        tokens >> action;

        const bool handler_body = blocks.size() == 1 && blocks.front().kind == "handler";
        const bool function_body = blocks.size() == 1 && blocks.front().kind == "function";
        const bool large_value = (blocks.empty() || handler_body) && (action == "store" || action == "let");

        if (line.size() > MAXIMUM_SOURCE_LINE_BYTES && !large_value) {
            return error("Line exceeds 8192 bytes.");
        }

        const size_t index = lines.size();
        lines.push_back({number, line});

        const auto equals = line.find('=');

        if (equals != string::npos && !line.substr(equals).starts_with("==")) {
            const auto target = line.substr(0, line.find_first_of(" \t="));

            if (experiment_name(target) && line.find_first_not_of(" \t", target.size()) == equals) {
                lines.back().text = target + " " + line.substr(equals);
                continue;
            }
        }

        if (action == "endhandler") {
            return error("Close an event handler with end.");
        }

        if (action == "on" || action == "every") {
            if (!blocks.empty()) {
                return error("Declare event handlers at the top level.");
            }

            blocks.push_back({index, "handler"});
            continue;
        }

        if (action == "endfunction") {
            return error("Close a function with end.");
        }

        if (action == "function" && !blocks.empty()) {
            return error("Declare functions at the top level.");
        }

        if (action == "if" ||
            action == "function" ||
            action == "for" ||
            action == "while" ||
            action == "if-input" ||
            action == "repeat" ||
            action == "foreach" ||
            action == "while-input") {
            if (blocks.size() == MAXIMUM_CONTROL_DEPTH + (!blocks.empty() && blocks.front().kind == "handler")) {
                return error("Control blocks exceed 8 levels.");
            }

            string kind = action;

            if (action == "if-input") {
                kind = "if";
            } else if (action == "while-input") {
                kind = "while";
            }

            SourceBlock block{index, kind};
            if (block.kind == "repeat") {
                tokens >> argument;
                const auto parsed = std::from_chars(argument.data(), argument.data() + argument.size(), block.count);

                if (parsed.ec != std::errc{} ||
                    parsed.ptr != argument.data() + argument.size() ||
                    block.count < 1 ||
                    block.count > MAXIMUM_REPEAT_COUNT ||
                    (tokens >> extra)) {
                    return error("repeat requires a literal count from 1 to 16.");
                }
            }

            blocks.push_back(block);
        } else if (action == "else") {
            if (blocks.empty() ||
                blocks.back().kind != "if" ||
                blocks.back().has_else ||
                (tokens >> extra)) {
                return error("else requires an unmatched if and no arguments.");
            }

            blocks.back().has_else = true;
        } else if (action == "end" ||
            action == "endif" ||
            action == "endrepeat" ||
            action == "endfor" ||
            action == "endwhile") {
            string_view kind = "if";

            if (action == "end" && !blocks.empty()) {
                kind = blocks.back().kind;
                lines.back().text = "end" + string(kind);

                if (kind == "foreach") {
                    lines.back().text = "endfor";
                }

                lines[blocks.back().start].modern = true;
            } else if (action == "endrepeat") {
                kind = "repeat";
            } else if (action == "endfor") {
                kind = "foreach";
            } else if (action == "endwhile") {
                kind = "while";
            }

            if (blocks.empty() ||
                blocks.back().kind != kind ||
                (tokens >> extra)) {
                return error("Mismatched block ending or unexpected arguments.");
            }

            const SourceBlock block = blocks.back();
            if (block.kind == "repeat" && action == "endrepeat") {
                repeats.emplace(block.start, RepeatBlock{index, block.count});
            }

            blocks.pop_back();
        } else if (action == "packet" && !blocks.empty() && !handler_body && !function_body) {
            return error("Declare packet templates outside control blocks.");
        }
    }

    if (braces) {
        return unexpected("Line " + std::to_string(number) + ": unclosed object.");
    }

    if (!blocks.empty()) {
        const size_t start_line = lines[blocks.back().start].number;
        return unexpected("Line " + std::to_string(start_line) + ": unclosed control block.");
    }

    return {};
}

bool append_expanded_lines(const vector<ExperimentSourceLine>& lines, const RepeatBlocks& repeats, size_t begin, size_t end, vector<ExperimentSourceLine>& expanded) {
    for (size_t index = begin; index < end; ++index) {
        const auto found = repeats.find(index);
        if (found == repeats.end()) {
            if (expanded.size() == MAXIMUM_SCRIPT_STATEMENTS) {
                return false;
            }

            expanded.push_back(lines[index]);
            continue;
        }

        const RepeatBlock& repeat = found->second;
        const size_t body_start = expanded.size();

        if (!append_expanded_lines(lines, repeats, index + 1, repeat.end, expanded)) {
            return false;
        }

        const vector<ExperimentSourceLine> body(expanded.begin() + body_start, expanded.end());
        const size_t extra_statements = body.size() * (repeat.count - 1);

        if (extra_statements > MAXIMUM_SCRIPT_STATEMENTS - expanded.size()) {
            return false;
        }

        for (unsigned iteration = 1; iteration < repeat.count; ++iteration) {
            expanded.insert(expanded.end(), body.begin(), body.end());
        }

        index = repeat.end;
    }

    return true;
}

}

expected<bool, string> evaluate_experiment_condition(string_view expression, const ExperimentVariables& variables, bool validate_only) {
    const auto value = evaluate_experiment_expression(expression, variables, validate_only);

    if (!value || !value->is_boolean()) {
        return unexpected(value ? "Expected a boolean condition." : value.error());
    }

    return value->get<bool>();
}

expected<vector<ExperimentSourceLine>, string> expand_experiment_repeats(string_view text) {
    vector<ExperimentSourceLine> lines;
    RepeatBlocks repeats;

    const auto read = read_source_lines(text, lines, repeats);

    if (!read) {
        return unexpected(read.error());
    }

    vector<ExperimentSourceLine> expanded;

    if (!append_expanded_lines(lines, repeats, 0, lines.size(), expanded)) {
        return unexpected("Expanded script exceeds 256 statements.");
    }

    return expanded;
}

}
