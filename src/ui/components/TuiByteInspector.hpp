// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "control/DraftWorkspace.hpp"
#include "control/InterceptionWorkspace.hpp"
#include "protocol/PacketFieldMap.hpp"
#include "ui/components/TuiLayout.hpp"
#include "ui/TuiPreferences.hpp"
#include "ui/components/TuiTextInput.hpp"

#include <string_view>
#include <span>
#include <utility>

namespace m1tmc {

class TuiByteInspector {
public:
    bool open(std::uint64_t session, const PacketHistoryEntry& packet, std::string label);
    bool open_draft(std::uint64_t session, const PacketDraft& draft, DraftWorkspaceAccess access);
    bool open_held(std::uint64_t session, const InterceptionSnapshot& held, InterceptionWorkspaceAccess access);
    void finish_paste();
    void refresh();
    bool focus_field(std::string_view path);
    void close();
    bool input_active() const;
    void cancel_input();
    void paste_character(unsigned char value);
    void navigate(int amount);
    void key(unsigned char value);
    void escape(std::string_view sequence);
    bool scroll_bytes(int rows);
    bool mouse(const TuiPageAreas& areas, const ftxui::Mouse& mouse);
    void cancel_drag();
    void scroll_to(std::size_t offset);
    bool select_at(const TuiPage& page, const TuiPageAreas& areas, int x, int y, bool extend = false);
    TuiPage render(std::size_t rows, std::size_t columns, const TuiPaneSize& pane = {}, bool toolbar = false);
    bool visible = false;
    std::uint64_t session = 0;
    std::size_t offset = 0;
    std::size_t length = 8;
    bool little_endian = false;
    bool field_mode = false;

private:
    TuiTextInput text_input;
    TuiScrollbarDrag scrollbar_drag;
    void select_field(std::size_t index);
    void move_field(int amount);
    void follow_bytes();
    void begin_edit();
    void apply_edit();
    bool source_matches() const;
    bool writable() const;
    const std::vector<std::byte>& original_payload() const;
    void grid_key(unsigned char value);
    void update_grid();
    void move_cursor(int nibbles);
    void edit_key(unsigned char value);
    std::expected<std::vector<std::byte>, std::string> edited_payload(std::vector<std::byte> replacement) const;
    unsigned int selection_mask(std::size_t index, std::size_t selected_bytes) const;
    void render_header(TuiPage& page) const;
    TuiPanel detail_panel(const std::vector<std::size_t>& overlaps, std::size_t selected_bytes, std::size_t screen_rows);
    std::string hex_row(std::size_t start, std::size_t selected_bytes, std::vector<TuiTextRange>& highlights,
        std::vector<TuiStyledRange>& styles, std::span<const TuiTone> tones, std::size_t row, std::size_t padding);
    void render_footer(TuiPage& page, std::size_t width, std::size_t selected_bytes) const;
    std::size_t payload_extent() const;
    std::size_t selection_size() const;
    std::optional<PacketDraft> current_draft() const;
    std::vector<std::string> field_details(const PacketFieldRange& field) const;
    InterceptionWorkspaceAccess held_access;
    std::optional<InterceptionSnapshot> held;
    std::vector<std::byte> initial_payload;
    bool grid_editing = false;
    bool insert_mode = false;
    bool low_nibble = false;
    bool paste_overflow = false;
    std::size_t first_hex_row = 0;
    std::size_t visible_hex_rows = 1;
    bool reveal_cursor = true;
    bool separate_grid = true;
    DraftWorkspaceAccess access;
    std::optional<PacketDraft> draft;
    PacketHistoryEntry entry;
    PacketFieldMap fields;
    std::size_t selected_field = 0;
    bool candidates = false;
    bool comparing = false;
    bool editing = false;
    std::string label;
    std::string input;
    std::string initial_input;
    std::string message;
    std::size_t cursor = 0;
    std::size_t row_bytes = 8;
    std::size_t detail_offset = 0;
    struct ByteCell {
        std::size_t row;
        std::size_t column;
        std::size_t length;
        std::size_t offset;
    };
    std::vector<ByteCell> byte_cells;
    std::vector<std::pair<std::size_t, std::size_t>> field_rows;
};

}
