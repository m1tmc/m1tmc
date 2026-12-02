// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "control/DraftWorkspace.hpp"
#include "protocol/PacketFieldMap.hpp"
#include "ui/components/TuiDocumentEditor.hpp"
#include "ui/components/TuiLayout.hpp"
#include "ui/components/TuiTextInput.hpp"

#include <utility>

namespace m1tmc {

class TuiRepeater {
public:
    explicit TuiRepeater(DraftWorkspaceAccess access = {});
    void refresh(std::optional<std::uint64_t> session, bool ready = true);
    void create(const PacketHistoryEntry& entry);
    void close();

    bool input_active() const;
    void cancel_input();
    void key(unsigned char value);
    void paste_character(unsigned char value);
    void escape(std::string_view sequence);

    void move_selection(int offset);
    void scroll(int offset);
    void scroll_to(std::size_t offset);
    bool select_field_row(std::size_t row);
    bool place_document_cursor(std::size_t line, std::size_t column);

    std::optional<PacketHistoryEntry> inspection_packet() const;
    std::optional<PacketDraft> inspection_draft() const;
    std::optional<std::string> inspection_field() const;
    bool comparison_visible() const;

    TuiPage render(std::size_t rows, std::size_t columns, const std::vector<std::string>& connection_status = {}) const;

    bool visible = false;
    std::string message;

private:
    enum class InputMode { None, HexEdit, FieldSelection, FieldEdit, SendConfirmation };

    const PacketDraft* selected_draft() const;
    bool change_selected(DraftAction action, std::vector<std::byte> payload = {}, std::string expression = {});
    void send_selected();
    void apply_document();
    void edit_key(unsigned char value);
    bool reviewed_draft_matches() const;
    std::pair<std::string, TuiTone> describe_send(std::uint64_t id) const;
    void reload();

    TuiTextInput text_input;
    TuiDocumentEditor document;

    DraftWorkspaceAccess access;
    std::optional<std::uint64_t> session;
    DraftWorkspaceSnapshot workspace;
    std::optional<std::uint64_t> selected;

    std::size_t detail_offset = 0;
    bool comparing = false;
    bool send_ready = false;

    InputMode input_mode = InputMode::None;
    std::string input;
    PacketFieldMap fields;
    std::size_t selected_field = 0;
    std::optional<PacketDraft> input_source;
};

std::expected<std::vector<std::byte>, std::string> parse_draft_hex(std::string_view text);

}
