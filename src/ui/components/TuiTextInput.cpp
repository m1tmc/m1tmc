// SPDX-License-Identifier: MPL-2.0

#include "ui/components/TuiTextInput.hpp"

#include "ui/localization/Localization.hpp"

#include <ftxui/screen/string.hpp>

#include <algorithm>
#include <cstdint>

namespace m1tmc {

using ftxui::string_width;
using std::min;
using std::size_t;
using std::string;
using std::string_view;
using std::uint32_t;

namespace {

constexpr size_t EDITOR_TAB_COLUMNS = 4;

size_t character_bytes(unsigned char lead) {
    if (lead < 0x80) {
        return 1;
    }

    if (lead >= 0xc2 && lead <= 0xdf) {
        return 2;
    }

    if (lead >= 0xe0 && lead <= 0xef) {
        return 3;
    }

    if (lead >= 0xf0 && lead <= 0xf4) {
        return 4;
    }

    return 0;
}

bool valid_character(string_view text) {
    const size_t length = character_bytes(static_cast<unsigned char>(text.front()));

    if (length == 0 || length != text.size()) {
        return false;
    }

    uint32_t codepoint = static_cast<unsigned char>(text.front()) & (0x7f >> length);

    for (size_t index = 1; index < length; ++index) {
        const auto value = static_cast<unsigned char>(text[index]);

        if ((value & 0xc0) != 0x80) {
            return false;
        }

        codepoint = (codepoint << 6) | (value & 0x3f);
    }

    if (length == 1) {
        return true;
    }

    const uint32_t minimum = length == 2 ? 0x80 : (length == 3 ? 0x800 : 0x10000);

    return codepoint >= minimum && codepoint <= 0x10ffff && (codepoint < 0xd800 || codepoint > 0xdfff);
}

}

string TuiTextInput::character(unsigned char value, TuiTextLines lines) {
    if (failed()) {
        return {};
    }

    if (!pending.empty()) {
        if ((value & 0xc0) != 0x80) {
            invalid = true;
            pending.clear();
            return {};
        }

        pending.push_back(static_cast<char>(value));

        if (pending.size() < character_bytes(static_cast<unsigned char>(pending.front()))) {
            return {};
        }

        if (!valid_character(pending)) {
            invalid = true;
            pending.clear();
            return {};
        }

        string result = pending;
        pending.clear();
        return result;
    }

    if (value >= 0x80) {
        carriage_return = false;

        if (character_bytes(value) == 0) {
            invalid = true;
        } else {
            pending.push_back(static_cast<char>(value));
        }

        return {};
    }

    const bool previous_return = carriage_return;
    carriage_return = value == '\r';

    if (value == '\n' && previous_return) {
        return {};
    }

    if (value == '\r' || value == '\n' || value == '\t') {
        if (lines == TuiTextLines::Single) {
            return {};
        }

        if (lines == TuiTextLines::Whitespace) {
            return " ";
        }

        return string(1, value == '\r' ? '\n' : static_cast<char>(value));
    }

    if (value < ' ' || value == 0x7f) {
        return {};
    }

    return string(1, static_cast<char>(value));
}

void TuiTextInput::insert(string& text, size_t& cursor, unsigned char value, size_t limit, TuiTextLines lines) {
    const auto decoded = character(value, lines);

    if (decoded.empty()) {
        return;
    }

    if (text.size() > limit || decoded.size() > limit - text.size()) {
        reject_overflow();
        return;
    }

    cursor = min(cursor, text.size());
    text.insert(cursor, decoded);
    cursor += decoded.size();
}

void TuiTextInput::append(string& text, unsigned char value, size_t limit, TuiTextLines lines) {
    size_t cursor = text.size();
    insert(text, cursor, value, limit, lines);
}

void TuiTextInput::backspace(string& text, size_t& cursor) {
    carriage_return = false;

    if (!pending.empty()) {
        pending.clear();
    } else if (cursor) {
        const size_t previous = tui_previous_character(text, cursor);
        text.erase(previous, cursor - previous);
        cursor = previous;
    }
}

void TuiTextInput::backspace(string& text) {
    size_t cursor = text.size();
    backspace(text, cursor);
}

void TuiTextInput::reset() {
    pending.clear();
    invalid = false;
    overflow = false;
    carriage_return = false;
}

bool TuiTextInput::ready() const {
    return !failed() && pending.empty();
}

bool TuiTextInput::failed() const {
    return invalid || overflow;
}

string TuiTextInput::error() const {
    if (overflow) {
        return community_messages().text("tui.textinput.input_exceeds_its_byte_limit_ctrl_u_clears_esc");
    }

    if (invalid) {
        return community_messages().text("tui.textinput.invalid_utf_8_input_ctrl_u_clears_esc_cancels");
    }

    if (!pending.empty()) {
        return community_messages().text("tui.textinput.incomplete_utf_8_character_finish_it_or_use_backspace");
    }

    return {};
}

void TuiTextInput::reject_overflow() {
    overflow = true;
}

bool tui_edit_text(string& text, size_t& cursor, string_view sequence, TuiTextLines lines) {
    cursor = std::min(cursor, text.size());

    if (sequence == "\x1b[D" || sequence == "\x1bOD") {
        cursor = tui_previous_character(text, cursor);
    } else if (sequence == "\x1b[C" || sequence == "\x1bOC") {
        cursor = tui_next_character(text, cursor);
    } else if (sequence == "\x1b[H" || sequence == "\x1b[1~" || sequence == "\x1bOH") {
        cursor = lines == TuiTextLines::Multiple ? tui_line_start(text, cursor) : 0;
    } else if (sequence == "\x1b[F" || sequence == "\x1b[4~" || sequence == "\x1bOF") {
        cursor = lines == TuiTextLines::Multiple ? cursor + tui_first_line(string_view(text).substr(cursor)).size() : text.size();
    } else if (sequence == "\x1b[3~") {
        text.erase(cursor, tui_next_character(text, cursor) - cursor);
    } else if (lines == TuiTextLines::Multiple && (sequence == "\x1b[A" || sequence == "\x1bOA")) {
        cursor = tui_move_text_lines(text, cursor, -1);
    } else if (lines == TuiTextLines::Multiple && (sequence == "\x1b[B" || sequence == "\x1bOB")) {
        cursor = tui_move_text_lines(text, cursor, 1);
    } else {
        return false;
    }

    return true;
}

size_t tui_line_start(string_view text, size_t cursor) {
    cursor = min(cursor, text.size());
    const auto newline = cursor ? text.rfind('\n', cursor - 1) : string_view::npos;

    return newline == string_view::npos ? 0 : newline + 1;
}

string_view tui_first_line(string_view text) {
    const auto end = text.find('\n');
    auto line = text.substr(0, end);

    if (end != string_view::npos && line.ends_with('\r')) {
        line.remove_suffix(1);
    }

    return line;
}

size_t tui_move_text_lines(string_view text, size_t cursor, int amount) {
    cursor = min(cursor, text.size());

    while (amount != 0) {
        const size_t begin = tui_line_start(text, cursor);
        const size_t column = tui_character_column(text.substr(begin), cursor - begin);
        size_t target_begin;

        if (amount < 0) {
            if (begin == 0) {
                break;
            }

            target_begin = tui_line_start(text, begin - 1);
            ++amount;
        } else {
            const auto end = text.find('\n', cursor);

            if (end == string_view::npos) {
                break;
            }

            target_begin = end + 1;
            --amount;
        }

        cursor = target_begin + tui_character_at_column(tui_first_line(text.substr(target_begin)), column);
    }

    return cursor;
}

size_t tui_previous_character(string_view text, size_t cursor) {
    cursor = min(cursor, text.size());

    if (cursor >= 2 && text.substr(cursor - 2, 2) == "\r\n") {
        return cursor - 2;
    }

    if (cursor) {
        --cursor;

        while (cursor && (static_cast<unsigned char>(text[cursor]) & 0xc0) == 0x80) {
            --cursor;
        }
    }

    return cursor;
}

size_t tui_next_character(string_view text, size_t cursor) {
    cursor = min(cursor, text.size());

    if (text.substr(cursor).starts_with("\r\n")) {
        return cursor + 2;
    }

    if (cursor < text.size()) {
        ++cursor;

        while (cursor < text.size() && (static_cast<unsigned char>(text[cursor]) & 0xc0) == 0x80) {
            ++cursor;
        }
    }

    return cursor;
}

size_t tui_character_column(string_view text, size_t cursor) {
    text = text.substr(0, min(cursor, text.size()));
    size_t width = 0;
    size_t first = 0;

    while (first < text.size()) {
        const auto tab = text.find('\t', first);
        const auto part = text.substr(first, tab == string_view::npos ? text.size() - first : tab - first);
        width += static_cast<size_t>(std::max(0, string_width(part)));

        if (tab == string_view::npos) {
            break;
        }

        width += EDITOR_TAB_COLUMNS - width % EDITOR_TAB_COLUMNS;
        first = tab + 1;
    }

    return width;
}

size_t tui_character_at_column(string_view text, size_t column) {
    size_t cursor = 0;
    size_t width = 0;

    while (cursor < text.size()) {
        const size_t next = tui_next_character(text, cursor);
        const size_t glyph_width =
            text[cursor] == '\t' ? EDITOR_TAB_COLUMNS - width % EDITOR_TAB_COLUMNS : tui_character_column(text.substr(cursor, next - cursor), next - cursor);

        if (width + glyph_width > column) {
            break;
        }

        width += glyph_width;
        cursor = next;
    }

    return cursor;
}

size_t tui_text_position(string_view text, size_t row, size_t column) {
    size_t begin = 0;

    for (size_t line = 0; line < row; ++line) {
        const auto end = text.find('\n', begin);

        if (end == string_view::npos) {
            return text.size();
        }

        begin = end + 1;
    }

    return begin + tui_character_at_column(tui_first_line(text.substr(begin)), column);
}

string tui_text_tail(string_view text, size_t columns) {
    size_t first = text.size();
    size_t width = 0;

    while (first) {
        const size_t previous = tui_previous_character(text, first);
        const size_t glyph_width = tui_character_column(text.substr(previous, first - previous), first - previous);

        if (width + glyph_width > columns) {
            break;
        }

        width += glyph_width;
        first = previous;
    }

    return string(text.substr(first));
}

string tui_input_prompt(string label, string_view text, size_t cursor, size_t columns) {
    const auto width = tui_character_column(label, label.size());
    if (width >= columns) {
        return label;
    }

    const auto available = columns - width - 1;
    const auto after = text.substr(cursor);
    const auto following = after.substr(0, tui_character_at_column(after, available / 2));
    const auto before = tui_text_tail(text.substr(0, cursor), available - tui_character_column(following, following.size()));
    const auto remaining = available - tui_character_column(before, before.size());

    label += before;
    label += '_';
    label += after.substr(0, tui_character_at_column(after, remaining));
    return label;
}

string tui_editor_line(string_view text) {
    string result;
    size_t width = 0;
    size_t first = 0;

    while (first < text.size()) {
        const auto tab = text.find('\t', first);
        const auto part = text.substr(first, tab == string_view::npos ? text.size() - first : tab - first);
        result += part;
        width += static_cast<size_t>(std::max(0, string_width(part)));

        if (tab == string_view::npos) {
            break;
        }

        const size_t spaces = EDITOR_TAB_COLUMNS - width % EDITOR_TAB_COLUMNS;
        result.append(spaces, ' ');
        width += spaces;
        first = tab + 1;
    }

    return result;
}

bool valid_tui_utf8(string_view text) {
    for (size_t index = 0; index < text.size();) {
        const size_t length = character_bytes(static_cast<unsigned char>(text[index]));

        if (length == 0 || length > text.size() - index || !valid_character(text.substr(index, length))) {
            return false;
        }

        index += length;
    }

    return true;
}

}
