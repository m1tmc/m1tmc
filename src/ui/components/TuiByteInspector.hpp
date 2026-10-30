// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "control/DraftWorkspace.hpp"
#include "protocol/PacketFieldMap.hpp"
#include "ui/components/TuiLayout.hpp"
#include "ui/components/TuiTextInput.hpp"

#include <string_view>

namespace m1tmc {

class TuiByteInspector {
public:
    bool open(std::uint64_t session, const PacketHistoryEntry& packet, std::string label);
    bool open_draft(std::uint64_t session, const PacketDraft& draft, DraftWorkspaceAccess access);
    void close();
    bool input_active() const;
    void cancel_input();
    void paste_character(unsigned char value);
    void navigate(int amount);
    void key(unsigned char value);
    void escape(std::string_view sequence);
    void scroll_to(std::size_t offset);
    TuiPage render(std::size_t rows, std::size_t columns);
    bool visible = false;
    std::uint64_t session = 0;
    std::size_t offset = 0;
    std::size_t length = 8;
    bool little_endian = false;
    bool field_mode = false;

private:
    TuiTextInput text_input;
    void select_field(std::size_t index);
    void move_field(int amount);
    void follow_bytes();
    void begin_edit();
    void apply_edit();
    void edit_key(unsigned char value);
    std::expected<std::vector<std::byte>, std::string> edited_payload(std::vector<std::byte> replacement) const;
    unsigned int selection_mask(std::size_t index, std::size_t selected_bytes) const;
    void render_header(TuiPage& page) const;
    std::vector<std::string> detail_panel(
        const std::vector<std::size_t>& overlaps, std::size_t selected_bytes, std::size_t width, std::size_t screen_rows) const;
    std::string hex_row(std::size_t start, std::size_t selected_bytes, std::vector<TuiTextRange>& highlights) const;
    void render_footer(TuiPage& page, std::size_t width, std::size_t selected_bytes) const;
    std::size_t payload_extent() const;
    std::size_t selection_size() const;
    std::optional<PacketDraft> current_draft() const;
    std::vector<std::string> field_details(const PacketFieldRange& field) const;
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
};

}
