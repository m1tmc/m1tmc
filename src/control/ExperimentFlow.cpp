#include "control/ExperimentFlow.hpp"

#include <charconv>
#include <functional>
#include <sstream>

namespace m1tmc {

using std::expected;
using std::size_t;
using std::string;
using std::string_view;
using std::unexpected;
using std::vector;

expected<bool, string> evaluate_experiment_condition(string_view expression, const ExperimentVariables& variables, bool validate_only) {
    if (expression.size() > 512) return unexpected("Condition exceeds 512 characters.");
    const auto start = expression.find_first_of("<>=!");
    if (start == string_view::npos) return unexpected("Condition requires ==, !=, <, <=, > or >=.");
    const auto count = start + 1 < expression.size() && expression[start + 1] == '=' ? 2u : 1u;
    const auto operation = expression.substr(start, count);
    if (operation == "=" || operation == "!") return unexpected("Use == or != for equality.");
    const auto left = evaluate_experiment_value(expression.substr(0, start), variables, validate_only);
    const auto right = evaluate_experiment_value(expression.substr(start + count), variables, validate_only);
    if (!left) return unexpected(left.error());
    if (!right) return unexpected(right.error());
    if (validate_only) return false;
    if (operation == "==") return *left == *right;
    if (operation == "!=") return *left != *right;
    if (operation == "<") return *left < *right;
    if (operation == "<=") return *left <= *right;
    if (operation == ">") return *left > *right;
    return *left >= *right;
}

expected<vector<ExperimentSourceLine>, string> expand_experiment_repeats(string_view text) {
    struct Block { size_t start; bool repeat; bool has_else = false; };
    vector<ExperimentSourceLine> lines;
    vector<Block> blocks;
    std::map<size_t, std::pair<size_t, unsigned>> repeats;
    vector<unsigned> counts;
    std::istringstream input{string(text)};
    string line;
    size_t number = 0;
    while (std::getline(input, line)) {
        ++number;
        const auto error = [&](const string& reason) { return unexpected("Line " + std::to_string(number) + ": " + reason); };
        if (line.size() > 8192) return error("Line exceeds 8192 bytes.");
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const auto first = line.find_first_not_of(" \t");
        if (first == string::npos) continue;
        line = line.substr(first, line.find_last_not_of(" \t") - first + 1);
        if (lines.size() == 256) return error("Script exceeds 256 source statements.");
        std::istringstream tokens(line);
        string action, argument, extra;
        tokens >> action;
        const auto index = lines.size();
        lines.push_back({number, line});
        if (action == "if" || action == "repeat") {
            if (blocks.size() == 8) return error("Control blocks exceed 8 levels.");
            blocks.push_back({index, action == "repeat"});
            unsigned count = 0;
            if (action == "repeat") {
                tokens >> argument;
                const auto parsed = std::from_chars(argument.data(), argument.data() + argument.size(), count);
                if (parsed.ec != std::errc{} || parsed.ptr != argument.data() + argument.size() || count < 1 || count > 16 || (tokens >> extra)) return error("repeat requires a literal count from 1 to 16.");
            }
            counts.push_back(count);
        } else if (action == "else") {
            if (blocks.empty() || blocks.back().repeat || blocks.back().has_else || (tokens >> extra)) return error("else requires an unmatched if and no arguments.");
            blocks.back().has_else = true;
        } else if (action == "endif" || action == "endrepeat") {
            const bool repeat = action == "endrepeat";
            if (blocks.empty() || blocks.back().repeat != repeat || (tokens >> extra)) return error("Mismatched block ending or unexpected arguments.");
            if (repeat) repeats.emplace(blocks.back().start, std::pair{index, counts.back()});
            blocks.pop_back();
            counts.pop_back();
        } else if (action == "packet" && !blocks.empty()) return error("Declare packet templates outside control blocks.");
    }
    if (!blocks.empty()) return unexpected("Line " + std::to_string(lines[blocks.back().start].number) + ": unclosed control block.");
    vector<ExperimentSourceLine> expanded;
    std::function<bool(size_t, size_t)> append = [&](size_t begin, size_t end) {
        for (size_t index = begin; index < end; ++index) {
            const auto found = repeats.find(index);
            if (found != repeats.end()) {
                const auto begin = expanded.size();
                if (!append(index + 1, found->second.first)) return false;
                const vector<ExperimentSourceLine> body(expanded.begin() + begin, expanded.end());
                if (body.size() * (found->second.second - 1) > 256 - expanded.size()) return false;
                for (unsigned iteration = 1; iteration < found->second.second; ++iteration) expanded.insert(expanded.end(), body.begin(), body.end());
                index = found->second.first;
            } else {
                if (expanded.size() == 256) return false;
                expanded.push_back(lines[index]);
            }
        }
        return true;
    };
    if (!append(0, lines.size())) return unexpected("Expanded script exceeds 256 statements.");
    return expanded;
}

}
