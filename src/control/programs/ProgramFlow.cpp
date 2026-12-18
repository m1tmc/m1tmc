// SPDX-License-Identifier: MPL-2.0

#include "control/ProgramFlow.hpp"

#include "control/Program.hpp"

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

struct SourceBlock {
    size_t start;
    string kind;
    bool has_else = false;
};

}

expected<vector<ProgramSourceLine>, string> read_program_source(string_view text) {
    vector<ProgramSourceLine> lines;
    vector<SourceBlock> blocks;
    std::istringstream input{string(text)};
    string line;
    size_t number = 0;
    size_t physical_line = 0;
    string continued;
    int braces = 0;
    int brackets = 0;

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

        if (braces || brackets || line.starts_with("minecraft ") || line.starts_with("insert ") || line.starts_with("webhook ") ||
            line.starts_with("show ") || line.starts_with("return ") || line.starts_with("call ") ||
            line.starts_with("let ") || line.starts_with("state ") || line.contains('=')) {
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
                } else if (!quoted && ch == '[') {
                    ++brackets;
                } else if (!quoted && ch == ']' && brackets) {
                    --brackets;
                }
            }

            if (!continued.empty() && continued.back() != '[' && continued.back() != '{' &&
                continued.back() != ',' && line.front() != ']' && line.front() != '}') {
                continued += ' ';
            }
            if (braces || brackets) {
                continued += line;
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
        string extra;
        tokens >> action;

        const bool handler_body = blocks.size() == 1 && blocks.front().kind == "handler";
        const bool function_body = blocks.size() == 1 && blocks.front().kind == "function";
        const bool large_value = (blocks.empty() || handler_body) && action == "let";

        if (line.size() > MAXIMUM_SOURCE_LINE_BYTES && !large_value) {
            return error("Line exceeds 8192 bytes.");
        }

        const size_t index = lines.size();
        lines.push_back({number, line});

        const auto equals = line.find('=');

        if (equals != string::npos && !line.substr(equals).starts_with("==")) {
            const auto target = line.substr(0, line.find_first_of(" \t="));

            if (program_name(target) && line.find_first_not_of(" \t", target.size()) == equals) {
                lines.back().text = target + " " + line.substr(equals);
                continue;
            }
        }

        if (
            action == "endif" ||
            action == "endrepeat" ||
            action == "endfor" ||
            action == "endwhile" ||
            action == "endhandler" ||
            action == "endfunction"
        ) {
            return error("Keep the original file. Close each block with end in a new .m1t program.");
        }

        if (action == "on" || action == "every") {
            if (!blocks.empty()) {
                return error("Declare event handlers at the top level.");
            }

            blocks.push_back({index, "handler"});
            continue;
        }

        if (action == "function" && !blocks.empty()) {
            return error("Declare functions at the top level.");
        }

        if (action == "if" || action == "function" || action == "for" || action == "while" || action == "repeat") {
            if (blocks.size() == MAXIMUM_CONTROL_DEPTH + (!blocks.empty() && blocks.front().kind == "handler")) {
                return error("Control blocks exceed 8 levels.");
            }

            blocks.push_back({index, action});
        } else if (action == "else") {
            if (blocks.empty() ||
                blocks.back().kind != "if" ||
                blocks.back().has_else ||
                (tokens >> extra)) {
                return error("else requires an unmatched if and no arguments.");
            }

            blocks.back().has_else = true;
        } else if (action == "end") {
            if (blocks.empty() || (tokens >> extra)) {
                return error("Mismatched block ending or unexpected arguments.");
            }

            lines.back().text = "end" + blocks.back().kind;
            blocks.pop_back();
        } else if (action == "packet" && !blocks.empty() && !handler_body && !function_body) {
            return error("Declare packet templates outside control blocks.");
        }
    }

    if (braces || brackets) {
        return unexpected("Line " + std::to_string(number) + (braces ? ": unclosed object." : ": unclosed list."));
    }

    if (!blocks.empty()) {
        const size_t start_line = lines[blocks.back().start].number;
        return unexpected("Line " + std::to_string(start_line) + ": unclosed control block.");
    }

    return lines;
}

}
