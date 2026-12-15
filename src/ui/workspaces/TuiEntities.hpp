// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "control/EntityAliases.hpp"
#include "research/EntityTracker.hpp"
#include "ui/components/TuiByteInspector.hpp"
#include "ui/components/TuiLayout.hpp"
#include "ui/components/TuiTextInput.hpp"

#include <expected>
#include <functional>

namespace m1tmc {

struct EntityWorkspaceAccess {
    std::function<EntitySnapshot(std::uint64_t, std::string_view, bool)> snapshot = {};
    std::function<EntityHistorySnapshot(std::uint64_t, std::int32_t, std::uint64_t)> history = {};
    std::function<std::expected<PacketHistoryEntry, std::string>(std::uint64_t, std::uint64_t)> packet = {};
    std::function<std::optional<EntityAliasServer>(std::uint64_t)> server = {};
    std::function<std::string(std::uint64_t)> reference_release = {};
    std::filesystem::path aliases_file = {};
    std::function<EntitySnapshot(std::uint64_t, std::string_view, bool, std::span<const std::string>)> named_snapshot = {};
};

class TuiEntities {
public:
    explicit TuiEntities(EntityWorkspaceAccess access = {});
    void open(std::optional<std::uint64_t> session);
    void refresh(std::optional<std::uint64_t> session);
    void close();

    void key(unsigned char value);
    bool go_back();
    void escape(std::string_view sequence);
    void paste_character(unsigned char value);
    void navigate(int offset);
    void cancel_input();
    bool input_active() const;

    const EntityRecord* selected_entity() const;
    const EntityHistoryEntry* selected_event() const;
    std::optional<PacketHistoryEntry> packet_for_draft();
    void report(std::string message);

    void scroll_to(std::size_t offset);
    TuiPage render(std::size_t rows, std::size_t columns, const TuiPaneSize& byte_pane = {}, bool toolbar = false);

    bool select_bytes(const TuiPage& page, const TuiPageAreas& areas, int x, int y, bool extend);
    bool byte_mouse(const TuiPageAreas& areas, const ftxui::Mouse& mouse);
    void cancel_byte_drag();
    bool inspecting_bytes() const { return inspector.visible; }

    bool visible = false;

private:
    enum class Sort { Id, Name, Distance };

    static std::string entity_type_label(const EntityRecord& entity);
    static std::string entity_label(const EntityRecord& entity);

    void filter_key(unsigned char value);
    void alias_key(unsigned char value);
    void edit_alias();
    std::optional<std::string> alias(const EntityRecord& entity) const;
    void packet_key(unsigned char value);

    void reload(bool live_refresh = false);
    void sort_entities();
    std::optional<double> distance(const EntityRecord& entity) const;

    void reload_history();
    void open_history();
    void change_lifetime(int offset);

    void clear_selection();
    void clear_packet();
    bool retain_packet();
    void open_packet(bool bytes);

    std::vector<std::string> details() const;

    TuiTextInput text_input;
    Sort sort = Sort::Distance;
    bool descending = false;

    TuiByteInspector inspector;
    std::optional<PacketHistoryEntry> packet;
    std::vector<std::string> packet_description;
    bool packet_view = false;
    EntityWorkspaceAccess access;
    EntityAliases aliases;
    std::optional<EntityAliasServer> server;
    std::string alias_error;
    std::optional<std::uint64_t> session;
    EntitySnapshot entities;
    EntityHistorySnapshot timeline;
    std::vector<EntityRecord> lifetimes;
    std::size_t matching_lifetimes = 0;
    std::optional<std::size_t> selected = 0;
    std::size_t lifetime_index = 0;
    std::size_t event_index = 0;
    std::size_t detail_offset = 0;
    std::optional<std::int32_t> history_id;
    std::uint64_t history_generation = 0;
    std::string filter;
    std::string input;
    std::string message;
    bool include_closed = false;
    bool paused = false;
    bool technical_details = false;
    bool editing_filter = false;
    bool editing_alias = false;
};

}
