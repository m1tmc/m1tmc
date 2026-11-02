// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "control/PacketDraftStore.hpp"
#include "protocol/PacketDocumentEditor.hpp"
#include "ui/components/TuiLayout.hpp"
#include "ui/components/TuiTextInput.hpp"

namespace m1tmc {

class TuiDocumentEditor {
public:
    void open(const PacketDraft& draft);
    void cancel();
    void key(unsigned char value);
    void paste(unsigned char value);
    void escape(std::string_view sequence);
    bool select_row(std::size_t row);
    bool place_cursor(std::size_t line, std::size_t column);
    std::expected<std::vector<std::byte>, std::string> apply() const;
    bool matches(const PacketDraft& draft) const;
    TuiPage render(std::size_t rows, std::size_t columns) const;
    bool active = false;
    bool editing = false;
    std::string message;

private:
    TuiTextInput text_input;
    void insert(unsigned char value);
    void load();
    void move_cursor_up();
    void move_cursor_down();
    void render_editor(TuiPage& page, std::size_t width) const;
    std::vector<std::string> paths;
    std::vector<std::string> details;
    std::size_t selected = 0;
    PacketDraft source{};
    std::string path;
    std::string text;
    std::string original;
    std::size_t cursor = 0;
    mutable std::size_t first_column = 0;
    bool whole_packet = false;
    PacketDocumentFormat format = PacketDocumentFormat::Nbt;
};

}
