#pragma once

#include "control/DraftWorkspace.hpp"
#include "ui/TuiDocumentEditor.hpp"

namespace m1tmc {

class TuiRepeater {
public:
    explicit TuiRepeater(DraftWorkspaceAccess access = {});
    void refresh(std::optional<std::uint64_t> session);
    void create(const PacketHistoryEntry& entry);
    void move_selection(int offset);
    void scroll(int offset);
    void key(unsigned char value);
    std::vector<std::string> render(std::vector<std::string> screen, std::size_t columns) const;
    std::optional<PacketHistoryEntry> inspection_packet() const;
    std::optional<PacketDraft> inspection_draft() const;
    bool input_active() const;
    void cancel_input();
    void paste_character(unsigned char value);
    void escape(std::string_view sequence);
    void close();

    bool visible = false;
    std::string message;

private:
    const PacketDraft* selected_draft() const;
    void execute(DraftAction action, std::vector<std::byte> payload = {}, std::string expression = {});
    void reload();

    TuiDocumentEditor document;
    DraftWorkspaceAccess access;
    std::optional<std::uint64_t> session;
    DraftWorkspaceSnapshot workspace;
    std::optional<std::uint64_t> selected;
    std::size_t detail_offset = 0;
    bool comparing = false;
    bool editing = false;
    bool editing_field = false;
    bool confirming = false;
    std::string input;
};

std::expected<std::vector<std::byte>, std::string> parse_draft_hex(std::string_view text);

}
