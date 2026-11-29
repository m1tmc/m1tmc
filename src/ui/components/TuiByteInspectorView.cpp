// SPDX-License-Identifier: MPL-2.0

#include "ui/components/TuiByteInspector.hpp"

#include "control/PacketInspection.hpp"

#include <algorithm>
#include <iomanip>
#include <sstream>

namespace m1tmc {

using std::byte;
using std::max;
using std::min;
using std::move;
using std::ostringstream;
using std::size_t;
using std::span;
using std::string;
using std::to_integer;
using std::to_string;
using std::vector;

namespace {

constexpr size_t MINIMUM_HEX_ROWS = 2;
constexpr size_t COMPACT_INSPECTOR_ROWS = 28;
constexpr TuiTone FIELD_TONES[]{TuiTone::Field, TuiTone::Type, TuiTone::Value};

size_t byte_grid_columns(size_t bytes, bool draft, bool comparing) {
    const size_t groups = (bytes - 1) / 4;

    if (comparing) {
        return 9 + bytes * 3 + groups + 5 + bytes * 5 + groups;
    }

    return 10 + bytes * (draft ? 5 : 4) + groups + 2 + bytes + 1;
}

string hex_byte(unsigned int value) {
    constexpr char digits[] = "0123456789abcdef";

    return string{digits[(value >> 4) & 15], digits[value & 15]};
}

string bit_text(unsigned int value, unsigned int mask) {
    string text;
    bool inside = false;

    for (int bit = 7; bit >= 0; --bit) {
        const bool selected = (mask & (1U << bit)) != 0;

        if (selected != inside) {
            text += selected ? '[' : ']';
        }

        text += value & (1U << bit) ? '1' : '0';
        inside = selected;
    }

    if (inside) {
        text += ']';
    }

    return text;
}

}

vector<string> TuiByteInspector::field_details(const PacketFieldRange& field) const {
    vector<string> lines{
        "Field: " + field.path + " [" + field.type + ", @" + to_string(field.offset) + "+" + to_string(field.length) + "]", "Value: " + field.value};

    if (!field.encoding || !field.encoding->bits) {
        lines.push_back("Range: payload bytes");

        if (!field.encoding) {
            lines.push_back("Structural range | read-only");
        }

        return lines;
    }

    const auto& encoding = *field.encoding;
    lines.push_back("Packed: " + to_string(encoding.bits) + " bits, lsb=" + to_string(encoding.shift) + " in @" + to_string(encoding.offset) + "+" + to_string(encoding.length) + " (network byte order)");
    string masks = "Masks: owned bits per byte";
    const string bits_label = "Bits: [owned bits]";
    string bits = bits_label;

    for (size_t index = field.offset; index < field.offset + field.length; ++index) {
        const auto mask = packet_field_byte_mask(field, index);
        masks += " @" + to_string(index) + "=" + hex_byte(mask);

        if (mask != 255) {
            bits += " @" + to_string(index) + "=" + bit_text(to_integer<unsigned int>(entry.packet.payload[index]), mask);
        }
    }

    lines.push_back(move(masks));

    if (bits != bits_label) {
        lines.push_back(move(bits));
    }

    return lines;
}

void TuiByteInspector::render_header(TuiPage& page) const {
    const auto& bytes = entry.packet.payload;
    const size_t selected = selection_size();
    page.title = string(held ? "Bytes | Held packet | " : draft ? "Bytes | Local draft | "
                                                                : "Bytes | Read-only snapshot | ") +
                 label;
    std::ostringstream identity;
    identity << "0x" << std::hex << entry.packet.identifier;
    page.status.push_back(packet_name(entry.packet, entry.context) + " | " + (entry.context.direction == PacketDirection::ClientToServer ? "c2s" : "s2c") + " | " + identity.str() + " | protocol " + to_string(entry.context.protocol_version) + " | " + to_string(bytes.size()) + " payload bytes");
    page.status.push_back("Payload offset " + to_string(offset) + " | selected " + to_string(selected) + "/" + to_string(length) + " bytes | " + (little_endian ? "little-endian" : "big-endian") + " candidates");
    string status = "unknown";
    TuiTone layout_tone = TuiTone::Muted;

    switch (fields.status) {
        case StructuredDecodeStatus::Complete:
            status = "complete";
            layout_tone = TuiTone::Value;
            break;
        case StructuredDecodeStatus::Partial:
            status = "partial";
            layout_tone = TuiTone::Modified;
            break;
        case StructuredDecodeStatus::Malformed:
            status = "malformed";
            layout_tone = TuiTone::Error;
            break;
        default:
            break;
    }

    string layout = "Layout: " + status + " (" + to_string(fields.consumed) + "/" + to_string(bytes.size()) + "B) | [xx] bytes, {xx} bits";

    if (writable()) {
        size_t changes = 0;

        for (size_t index = 0; index < max(bytes.size(), original_payload().size()); ++index) {
            if (index >= bytes.size() || index >= original_payload().size() || bytes[index] != original_payload()[index]) {
                ++changes;
            }
        }

        page.status.front() += " | original " + to_string(original_payload().size()) + 'B';
        layout += " | " + to_string(changes) + " changed";
    }

    page.status.push_back(layout);
    page.status_tones = {TuiTone::Muted, TuiTone::Accent, layout_tone};
}

TuiPanel TuiByteInspector::detail_panel(const vector<size_t>& overlaps, size_t selected, size_t screen_rows) {
    TuiPanel panel;
    panel.title = field_mode ? "Decoded fields" : "Selection details";
    panel.offset = detail_offset;
    panel.focused = field_mode;
    field_rows.clear();
    const auto& bytes = entry.packet.payload;
    const bool show_candidates = candidates || (!field_mode && overlaps.empty());

    if (show_candidates) {
        if (overlaps.empty()) {
            panel.lines.push_back("No decoded field covers these bytes.");
        }

        auto interpretations = interpret_packet_bytes(span<const byte>(bytes).subspan(min(offset, bytes.size()), selected), little_endian);
        panel.lines.insert(panel.lines.end(), interpretations.begin(), interpretations.end());
    } else {
        const size_t rows = screen_rows < COMPACT_INSPECTOR_ROWS && field_mode ? 1 : 5;
        const size_t count = field_mode ? fields.fields.size() : overlaps.size();
        const auto found = std::find(overlaps.begin(), overlaps.end(), selected_field);
        const size_t current = field_mode ? selected_field : static_cast<size_t>(found - overlaps.begin());
        const size_t first = current >= rows ? current - rows + 1 : 0;
        panel.lines.push_back(field_mode ? "Fields: " + to_string(selected_field + 1) + '/' + to_string(count) : "Fields overlapping selection: " + to_string(count));

        for (size_t row = first; row < count && row - first < rows; ++row) {
            const size_t index = field_mode ? row : overlaps[row];
            const auto& field = fields.fields[index];
            field_rows.emplace_back(panel.lines.size(), index);
            string line = string(index == selected_field ? "> " : "  ") + terminal_text(field.path, 1024) + " = " + terminal_text(field.value, 1024);
            line += " [@" + to_string(field.offset) + '+' + to_string(field.length) + ']';

            if (!field_mode && (field.offset < offset || field.offset + field.length > offset + selected)) {
                line += " [partial]";
            }

            panel.lines.push_back(move(line));
        }

        if (selected_field < fields.fields.size()) {
            const auto details = field_details(fields.fields[selected_field]);
            panel.lines.insert(panel.lines.end(), details.begin(), details.end());
        }
    }

    panel.styles.resize(panel.lines.size());

    for (size_t row = 0; row < panel.lines.size(); ++row) {
        auto& line = panel.lines[row];
        line = terminal_text(line, 4096);
        auto& styles = panel.styles[row];
        const auto value = line.find(" = ");
        const auto range = line.rfind(" [@");

        if (value != string::npos && range != string::npos && value < range) {
            styles.push_back({0, value, TuiTone::Field});
            styles.push_back({value + 3, range - value - 3, TuiTone::Value});
            styles.push_back({range, line.size() - range, line.ends_with("[partial]") ? TuiTone::Overlap : TuiTone::Muted});
        } else if (line.starts_with("Value: ")) {
            styles.push_back({7, line.size() - 7, TuiTone::Value});
        } else if (line.starts_with("Field: ")) {
            const auto type = line.find(" [");
            styles.push_back({7, type == string::npos ? line.size() - 7 : type - 7, TuiTone::Field});

            if (type != string::npos) {
                styles.push_back({type, line.size() - type, TuiTone::Type});
            }
        } else {
            styles.push_back({0, line.size(), TuiTone::Muted});
        }
    }

    for (const auto& [row, index] : field_rows) {
        panel.styles[row].front().tone = FIELD_TONES[index % 3];

        if (index == selected_field) {
            panel.highlights.resize(row + 1);
            panel.highlights[row].push_back({0, panel.lines[row].size()});
        }
    }

    return panel;
}

unsigned int TuiByteInspector::selection_mask(size_t index, size_t selected_bytes) const {
    if (field_mode && selected_field < fields.fields.size()) {
        return packet_field_byte_mask(fields.fields[selected_field], index);
    }

    if (index >= offset && index - offset < selected_bytes) {
        return 255;
    }

    return 0;
}

string TuiByteInspector::hex_row(size_t start, size_t selected_bytes, vector<TuiTextRange>& highlights, vector<TuiStyledRange>& styles, span<const TuiTone> tones, size_t row, size_t padding) {
    const auto& bytes = entry.packet.payload;
    ostringstream line;
    line << string(padding, ' ') << std::hex << std::setfill('0') << std::setw(comparing ? 6 : 8) << start << (comparing ? " O " : "  ");
    styles.push_back({0, padding + (comparing ? 9U : 10U), TuiTone::Muted});

    if (comparing) {
        const auto& original = original_payload();

        for (size_t index = start; index < start + row_bytes; ++index) {
            if (index > start && (index - start) % 4 == 0) {
                line << ' ';
            }

            if (index >= payload_extent()) {
                line << "   ";
                continue;
            }

            const bool changed = index >= original.size() || index >= bytes.size() || original[index] != bytes[index];
            line << (changed ? '*' : ' ');

            if (index < original.size()) {
                const auto column = static_cast<size_t>(line.tellp());
                byte_cells.push_back({row, column, 2, index});
                styles.push_back({column - 1, 3, changed ? TuiTone::Modified : TuiTone::Muted});

                if (selection_mask(index, selected_bytes)) {
                    highlights.push_back({column, 2});
                }

                line << std::setw(2) << to_integer<unsigned int>(original[index]);
            } else {
                styles.push_back({static_cast<size_t>(line.tellp()) - 1, 3, TuiTone::Modified});
                line << "--";
            }
        }

        line << " | E ";
    }

    string ascii;

    for (size_t index = start; index < start + row_bytes; ++index) {
        if (index > start && (index - start) % 4 == 0) {
            line << ' ';
        }

        if (index >= bytes.size()) {
            if (grid_editing && index == offset) {
                line << " [";
                byte_cells.push_back({row, static_cast<size_t>(line.tellp()), 2, index});
                line << "--]";
                continue;
            }

            if (comparing && index < payload_extent()) {
                styles.push_back({static_cast<size_t>(line.tellp()), 5, TuiTone::Modified});
                line << "* -- ";
            } else {
                line << (writable() ? "     " : "    ");
            }

            continue;
        }

        const auto value = to_integer<unsigned int>(bytes[index]);

        if (writable()) {
            const bool changed = index >= original_payload().size() || bytes[index] != original_payload()[index];
            line << (changed ? '*' : ' ');
        }

        const auto mask = selection_mask(index, selected_bytes);
        char opening = ' ';
        char closing = ' ';

        if (mask == 255) {
            opening = '[';
            closing = ']';
        } else if (mask != 0) {
            opening = '{';
            closing = '}';
        }

        line << opening;
        const auto column = static_cast<size_t>(line.tellp());
        const bool changed = writable() && (index >= original_payload().size() || bytes[index] != original_payload()[index]);
        auto tone = tones[index - start];

        if (mask && mask != 255) {
            tone = TuiTone::Overlap;
        }

        if (changed) {
            tone = TuiTone::Modified;
        }

        styles.push_back({column - (writable() ? 2U : 1U), writable() ? 5U : 4U, tone});
        byte_cells.push_back({row, column, 2, index});

        if (mask) {
            highlights.push_back({static_cast<size_t>(line.tellp()), 2});
        }

        line << std::setw(2) << value << closing;
        ascii += value >= ' ' && value <= '~' ? static_cast<char>(value) : '.';
    }

    if (!comparing) {
        line << " |";
        const auto first_ascii = static_cast<size_t>(line.tellp());

        for (size_t index = 0; index < ascii.size(); ++index) {
            const size_t position = start + index;
            const bool changed = writable() && (position >= original_payload().size() || bytes[position] != original_payload()[position]);
            const auto mask = selection_mask(position, selected_bytes);
            auto tone = tones[index];

            if (mask && mask != 255) {
                tone = TuiTone::Overlap;
            }

            if (changed) {
                tone = TuiTone::Modified;
            }

            styles.push_back({first_ascii + index, 1, tone});
            byte_cells.push_back({row, first_ascii + index, 1, position});

            if (selection_mask(start + index, selected_bytes)) {
                highlights.push_back({first_ascii + index, 1});
            }
        }

        line << ascii << string(row_bytes - ascii.size(), ' ') << '|';
    }

    return line.str();
}

void TuiByteInspector::render_footer(TuiPage& page, size_t width, size_t selected) const {
    page.message = message;
    page.message_tone = editing && !message.empty() ? TuiTone::Error : TuiTone::Modified;
    page.shortcuts = {field_mode ? "j/k fields | h/l bytes | PgUp/Dn fields | n/p overlaps" : "Arrows/hjkl bytes | +/- length | n/p overlaps | 0/$ start/end"};
    page.actions = {
        {field_mode ? "f Bytes" : "f Fields", 'f', !fields.fields.empty(), field_mode},
        {"i Candidates", 'i', true, candidates},
        {little_endian ? "t Little-endian" : "t Big-endian", 't'},
        {"u Back", 'u'}
    };

    if (writable()) {
        const bool scalar = fields.status == StructuredDecodeStatus::Complete &&
            selected_field < fields.fields.size() &&
            fields.fields[selected_field].encoding.has_value();
        const bool editable =
            ((draft && access.change && access.snapshot) || (held && held_access.command && held_access.snapshot)) &&
            (offset == 0 || offset < entry.packet.payload.size());
        page.actions.insert(page.actions.begin(), {
            {"e Edit bytes", 'e', editable},
            {"E Replace range", 'E', editable && (!field_mode || scalar)},
            {"c Compare", 'c', true, comparing}
        });
    }

    if (comparing) {
        page.shortcuts = {"O original | E edited | * differs at same offset | -- missing | c back"};
    }

    if (grid_editing) {
        page.message = message.empty() ? string(entry.packet.payload == initial_payload ? "No unsaved changes" : "UNSAVED local bytes") +
                                             " | " + (insert_mode ? "INSERT" : "OVERWRITE") + " | nibble " + (low_nibble ? "low" : "high")
                                       : message;
        page.shortcuts = {"Hex overwrites nibbles | Arrows move | Shift+click range | Insert toggles insertion | Delete removes bytes"};
        page.actions = {
            {"Ctrl+S Apply locally", TERMINAL_KEY_SAVE},
            {"Esc Cancel", TERMINAL_KEY_ESCAPE},
            {insert_mode ? "I Overwrite" : "I Insert", 'I'},
            {"x Delete bytes", 'x'},
            {"Ctrl+R Undo all", TERMINAL_KEY_RELOAD}
        };
        return;
    }

    if (!editing) {
        return;
    }

    if (message.empty()) {
        page.message = "Replace @" + to_string(offset) + '+' + to_string(selected);

        if (field_mode) {
            page.message += " | field " + fields.fields[selected_field].path;

            if (fields.fields[selected_field].encoding->bits) {
                page.message += " | other bits preserved";
            }
        } else {
            page.message += " | raw bytes; length may change";
        }
    }

    constexpr size_t HEX_PROMPT_COLUMNS = 6;
    const size_t available = width > HEX_PROMPT_COLUMNS ? width - HEX_PROMPT_COLUMNS : 1;
    const size_t start = cursor >= available ? cursor - available + 1 : 0;
    auto displayed = input.substr(start, available);
    displayed.insert(cursor - start, "|");
    page.prompt = "Hex: " + displayed;
    page.shortcuts = {"Enter/Ctrl+S saves locally | Esc cancels | Ctrl+U clear | Ctrl+R restore"};
    page.actions = {{"Enter Apply", '\r'}, {"Esc Cancel", TERMINAL_KEY_ESCAPE}};
}

TuiPage TuiByteInspector::render(size_t rows, size_t columns, const TuiPaneSize& pane, bool toolbar) {
    TuiPage page;
    page.investigation = true;
    page.byte_inspector = true;
    page.resizable = !editing || grid_editing;
    byte_cells.clear();

    const size_t extent = grid_editing ? max(payload_extent(), offset + 1) : payload_extent();

    if (grid_editing) {
        offset = min(offset, entry.packet.payload.size());
    } else {
        offset = extent > 0 ? min(offset, extent - 1) : 0;
    }

    const size_t selected_bytes = selection_size();
    const auto overlaps = packet_fields_overlapping(fields, offset, selected_bytes);
    render_header(page);
    render_footer(page, columns, selected_bytes);

    for (auto& action : page.actions) {
        if (action.key == 'i') {
            action.active = candidates || (!field_mode && overlaps.empty());
        }
    }

    constexpr size_t MINIMUM_DETAIL_COLUMNS = 40;
    const size_t previous_first_byte = first_hex_row * row_bytes;
    const size_t minimum_grid = byte_grid_columns(comparing ? 4 : 8, writable(), comparing) + 4;
    page.stacked = columns < minimum_grid + MINIMUM_DETAIL_COLUMNS;
    const bool compact = page.stacked &&
        rows < COMPACT_INSPECTOR_ROWS &&
        extent <= 8 &&
        !pane.height_percent;
    separate_grid = !compact;
    size_t preferred_bytes = 16;

    if (extent <= 4) {
        preferred_bytes = 4;
    } else if (extent <= 8 || comparing) {
        preferred_bytes = 8;
    }

    const size_t desired_columns = byte_grid_columns(preferred_bytes, writable(), comparing) + 4;
    const size_t maximum_primary = columns > MINIMUM_DETAIL_COLUMNS ? columns - MINIMUM_DETAIL_COLUMNS : columns;
    page.primary_columns = min(maximum_primary, max(minimum_grid, desired_columns));

    if (!page.stacked && pane.width_percent) {
        const size_t minimum_columns = max(size_t{24}, byte_grid_columns(1, writable(), comparing) + 3);
        page.primary_columns = std::clamp(columns * *pane.width_percent / 100, minimum_columns, columns - 24);
    }

    const size_t hex_columns = page.stacked ? columns : page.primary_columns;
    row_bytes = 1;

    for (const size_t count : {size_t{2}, size_t{4}, size_t{8}, size_t{16}}) {
        if (byte_grid_columns(count, writable(), comparing) + 3 <= hex_columns) {
            row_bytes = count;
        }
    }

    if (extent <= 4) {
        row_bytes = min(row_bytes, size_t{4});
    } else if (extent <= 8) {
        row_bytes = min(row_bytes, size_t{8});
    }

    first_hex_row = previous_first_byte / row_bytes;
    const size_t grid_columns = byte_grid_columns(row_bytes, writable(), comparing);
    page.primary.title = comparing ? "Original and edited bytes" : "Hex and ASCII";
    page.primary.wrap = false;
    page.primary.highlight_selected_row = false;
    page.primary.focused = !field_mode;
    page.secondary = detail_panel(overlaps, selected_bytes, rows);

    if (compact) {
        page.stacked = false;
    }

    const size_t content_rows = tui_panel_rows(page, rows + (toolbar ? page.shortcuts.size() : 0));
    const size_t heading_rows = extent ? 1 : 0;
    size_t hex_rows = content_rows > heading_rows ? content_rows - heading_rows : 1;

    if (page.stacked || compact) {
        size_t detail_rows = 0;
        const size_t detail_columns = page.stacked || compact ? columns : columns - page.primary_columns;
        const size_t detail_width = detail_columns > 2 ? detail_columns - 2 : 1;

        for (const auto& line : page.secondary.lines) {
            detail_rows += std::max(size_t{1}, wrap_terminal_lines(line, detail_width).size());
        }

        const size_t payload_rows = (extent + row_bytes - 1) / row_bytes;
        const size_t minimum_rows = min(payload_rows, MINIMUM_HEX_ROWS);
        const size_t remaining = std::max(minimum_rows, content_rows > detail_rows ? content_rows - detail_rows : 1);
        hex_rows = std::max(size_t{1}, min({remaining, payload_rows, content_rows / 2}));
        page.primary_rows = hex_rows + heading_rows;
    }

    if (page.stacked && pane.height_percent) {
        page.primary_rows = std::clamp(content_rows * *pane.height_percent / 100, size_t{2}, max(size_t{2}, content_rows - 1));
        hex_rows = page.primary_rows - heading_rows;
    }

    const size_t current_row = offset / row_bytes;
    size_t last_row = current_row;

    if (selected_bytes > 0) {
        last_row = min((offset + selected_bytes - 1) / row_bytes, current_row + hex_rows - 1);
    }

    const size_t total_rows = (extent + row_bytes - 1) / row_bytes;
    const size_t edge_columns = !compact && total_rows > hex_rows ? 3 : 2;
    const size_t inner_columns = hex_columns > edge_columns ? hex_columns - edge_columns : 1;
    const size_t padding = inner_columns > grid_columns ? (inner_columns - grid_columns) / 2 : 0;

    if (extent > 0) {
        auto& heading = page.primary.heading;
        heading = string(padding + grid_columns, ' ');
        heading.replace(padding, 6, "OFFSET");

        if (comparing) {
            heading.replace(padding + 10, row_bytes < 4 ? 1 : 8, row_bytes < 4 ? "O" : "ORIGINAL");
            const size_t edited = padding + 9 + row_bytes * 3 + (row_bytes - 1) / 4 + 5;
            heading.replace(edited + 2, row_bytes < 4 ? 1 : 6, row_bytes < 4 ? "E" : "EDITED");
        } else {
            const size_t stride = writable() ? 5 : 4;

            for (size_t index = 0; index < row_bytes; ++index) {
                const size_t column = padding + 10 + index * stride + index / 4 + (writable() ? 2 : 1);
                heading.replace(column, 2, hex_byte(static_cast<unsigned int>(index)));
            }

            const size_t ascii = padding + 10 + row_bytes * stride + (row_bytes - 1) / 4 + 2;
            heading.replace(ascii, row_bytes < 4 ? 1 : 5, row_bytes < 4 ? "A" : "ASCII");
        }
    }

    first_hex_row = min(first_hex_row, total_rows > hex_rows ? total_rows - hex_rows : 0);
    visible_hex_rows = hex_rows;

    if (reveal_cursor && current_row < first_hex_row) {
        first_hex_row = current_row;
    } else if (reveal_cursor && last_row >= first_hex_row + hex_rows) {
        first_hex_row = last_row - hex_rows + 1;
    }

    const size_t first_row = first_hex_row;
    const size_t first_byte = first_row * row_bytes;
    vector<TuiTone> tones(hex_rows * row_bytes, TuiTone::Data);

    for (const auto index : packet_fields_overlapping(fields, first_byte, tones.size())) {
        const auto& field = fields.fields[index];
        const size_t end = min(field.offset + field.length, first_byte + tones.size());

        for (size_t position = max(field.offset, first_byte); position < end; ++position) {
            if (packet_field_byte_mask(field, position)) {
                auto& tone = tones[position - first_byte];
                tone = tone == TuiTone::Data ? FIELD_TONES[index % 3] : TuiTone::Overlap;
            }
        }
    }

    for (size_t row = 0; row < hex_rows; ++row) {
        const size_t start = (first_row + row) * row_bytes;

        if (start >= extent) {
            break;
        }

        auto& highlights = page.primary.highlights.emplace_back();
        auto& styles = page.primary.styles.emplace_back();
        page.primary.lines.push_back(hex_row(start, selected_bytes, highlights, styles, span<const TuiTone>(tones).subspan(row * row_bytes, row_bytes), compact ? row : first_row + row, padding));
    }

    if (!page.primary.lines.empty() && current_row >= first_row && current_row - first_row < hex_rows) {
        page.primary.selected = compact ? current_row - first_row : current_row;
    }

    if (!compact) {
        page.primary.viewport_owned = true;
        page.primary.reveal_selection = false;
        page.primary.total_rows = total_rows;
        page.primary.line_offset = first_row;
        page.primary.offset = first_row;
    }

    if (compact) {
        page.resizable = false;
        page.primary.title += " | " + page.secondary.title;
        page.primary.focused = true;

        for (auto& [row, field] : field_rows) {
            row += page.primary.lines.size();
        }

        page.primary.lines.insert(page.primary.lines.end(), page.secondary.lines.begin(), page.secondary.lines.end());
        page.primary.styles.insert(page.primary.styles.end(), page.secondary.styles.begin(), page.secondary.styles.end());
        page.primary.highlights.insert(page.primary.highlights.end(), page.secondary.highlights.begin(), page.secondary.highlights.end());
        page.primary.offset = grid_editing ? 0 : detail_offset;
        page.primary.wrap = true;
        page.secondary = {};
    }

    if (grid_editing) {
        for (const auto& cell : byte_cells) {
            if (cell.offset == offset && cell.length == 2) {
                page.primary.caret = TuiTextCursor{cell.row, cell.column + (low_nibble ? 1 : 0)};
                break;
            }
        }
    }

    return page;
}

}
