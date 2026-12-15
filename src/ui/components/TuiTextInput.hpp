// SPDX-License-Identifier: MPL-2.0

#pragma once

#include <cstddef>
#include <string>
#include <string_view>

namespace m1tmc {

enum class TuiTextLines { Single, Whitespace, Multiple };

class TuiTextInput {
public:
    std::string character(unsigned char value, TuiTextLines lines = TuiTextLines::Single);
    void insert(std::string& text, std::size_t& cursor, unsigned char value, std::size_t limit, TuiTextLines lines = TuiTextLines::Single);
    void append(std::string& text, unsigned char value, std::size_t limit, TuiTextLines lines = TuiTextLines::Single);
    void backspace(std::string& text, std::size_t& cursor);
    void backspace(std::string& text);
    void reset();
    bool ready() const;
    bool failed() const;
    std::string error() const;
    void reject_overflow();

private:
    std::string pending;
    bool invalid = false;
    bool overflow = false;
    bool carriage_return = false;
};

bool tui_edit_text(std::string& text, std::size_t& cursor, std::string_view sequence, TuiTextLines lines = TuiTextLines::Single);
std::size_t tui_line_start(std::string_view text, std::size_t cursor);
std::string_view tui_first_line(std::string_view text);
std::size_t tui_move_text_lines(std::string_view text, std::size_t cursor, int amount);
std::size_t tui_previous_character(std::string_view text, std::size_t cursor);
std::size_t tui_next_character(std::string_view text, std::size_t cursor);
std::size_t tui_character_column(std::string_view text, std::size_t cursor);
std::size_t tui_character_at_column(std::string_view text, std::size_t column);
std::size_t tui_text_position(std::string_view text, std::size_t row, std::size_t column);
std::string tui_input_prompt(std::string label, std::string_view text, std::size_t cursor, std::size_t columns);
std::string tui_text_tail(std::string_view text, std::size_t columns);
std::string tui_editor_line(std::string_view text);
bool valid_tui_utf8(std::string_view text);

}
