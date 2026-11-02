// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "control/InterceptionWorkspace.hpp"
#include "protocol/PacketFieldMap.hpp"
#include "ui/components/TuiLayout.hpp"
#include "ui/workspaces/TuiPacketCatalog.hpp"
#include "ui/components/TuiTextInput.hpp"
#include "ui/components/TuiByteInspector.hpp"

namespace m1tmc {

class TuiInterception {
public:
    explicit TuiInterception(InterceptionWorkspaceAccess access = {});
    void refresh(std::optional<std::uint64_t> session);
    void refresh_browser(const std::vector<SessionSnapshot>& sessions, std::optional<std::uint64_t> selected_session);
    void navigate(int offset);
    void open(const PacketHistoryEntry* selected = nullptr);
    void key(unsigned char value);
    void paste_character(unsigned char value);
    void escape(std::string_view sequence);
    bool select_rule_row(std::size_t row);
    void scroll(int offset);
    void cancel_input();
    void close();
    bool input_active() const;
    std::string summary() const;
    std::optional<PacketHistoryEntry> inspection_packet() const;
    bool open_bytes(TuiByteInspector& inspector);
    void scroll_to(std::size_t offset);
    TuiPage render(std::size_t rows, std::size_t columns) const;

    bool visible = false;
    std::string message;

private:
    TuiPacketCatalog catalog;
    std::optional<std::int32_t> browser_protocol;
    std::optional<SessionSnapshot> browser_connection;
    bool searching = false;
    void prepare_target();
    void edit_selected_field();
    PacketFieldMap fields;
    PacketFieldMap original_fields;
    std::size_t selected_field = 0;
    std::optional<PacketFieldRange> typed_field;
    TuiTextInput text_input;
    void reload();
    void confirm(InterceptionAction action);
    void apply_confirmation();
    void apply_edit();
    void edit_key(unsigned char value);
    void held_packet_key(unsigned char value);
    void configure_rule();
    void rule_key(unsigned char value);
    std::string configured_rule() const;
    std::string state_label() const;
    bool payload_modified() const;
    std::string input_label() const;
    std::string confirmation_label() const;
    InterceptionWorkspaceAccess access;
    std::optional<std::uint64_t> session;
    InterceptionSnapshot workspace;
    std::optional<InterceptionAction> confirmation;
    std::uint64_t confirmed_sequence = 0;
    std::uint64_t described_sequence = 0;
    std::uint64_t described_revision = 0;
    std::uint64_t confirmed_revision = 0;
    std::optional<InterceptionCommand> confirmed_rule;
    std::uint64_t input_sequence = 0;
    std::uint64_t input_revision = 0;
    bool comparing = false;
    bool described_comparing = false;
    TuiPanel description;
    std::string rule = "c2s ";
    std::string input;
    std::size_t detail_offset = 0;
    std::optional<InterceptionAction> editing;
    bool input_overflow = false;
    enum class RuleField { None, Identifier, Timeout };
    bool rule_form = false;
    RuleField rule_field = RuleField::None;
    std::size_t selected_rule_row = 0;
    InterceptionPolicy rule_policy = InterceptionPolicy::SelectedOnly;
    InterceptionHoldMode rule_hold_mode = InterceptionHoldMode::UntilReleased;
    PacketDirection rule_direction = PacketDirection::ClientToServer;
    std::string rule_identifier;
    std::string rule_timeout;
};

}
