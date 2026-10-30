// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "ui/components/TuiLayout.hpp"

#include <ftxui/screen/string.hpp>

#include <regex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace m1tmc::test {

using std::regex;
using std::regex_replace;
using std::runtime_error;
using std::size_t;
using std::string;
using std::string_view;
using std::to_string;
using std::vector;

inline vector<string> screen_lines(const string& frame) {
    const auto plain = regex_replace(frame, regex("\x1b\\[[0-9;]*m"), "");
    vector<string> lines;
    size_t first = 0;
    while (first < plain.size()) {
        const auto last = plain.find('\n', first);
        auto line = plain.substr(first, last - first);
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        lines.push_back(line);
        if (last == string::npos) {
            break;
        }
        first = last + 1;
    }
    return lines;
}

inline vector<string> render_test_page(const TuiPage& page, size_t columns, size_t rows) {
    return screen_lines(render_tui_page(page, columns > 0 ? columns - 1 : 0, rows));
}

inline size_t screen_width(const string& line) {
    return static_cast<size_t>(ftxui::string_width(line));
}

inline string mouse_at(const string& frame, string_view label, int flags, size_t occurrence = 0) {
    const auto lines = screen_lines(frame);
    for (size_t row = 0; row < lines.size(); ++row) {
        const auto column = lines[row].find(label);
        if (column != string::npos) {
            if (occurrence) {
                --occurrence;
                continue;
            }
            const size_t x = screen_width(lines[row].substr(0, column)) + 1;
            return "\x1b[<" + to_string(flags) + ';' + to_string(x) + ';' + to_string(row + 1) + 'M';
        }
    }
    throw runtime_error("Mouse test could not find a visible control: " + string(label));
}

}
