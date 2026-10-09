#pragma once

#include "research/EntityTracker.hpp"

#include <functional>

namespace m1tmc {

struct EntityWorkspaceAccess {
    std::function<EntitySnapshot(std::uint64_t, std::string_view, bool)> snapshot;
    std::function<EntityHistorySnapshot(std::uint64_t, std::int32_t, std::uint64_t)> history;
};

class TuiEntities {
public:
    explicit TuiEntities(EntityWorkspaceAccess access = {});
    void open(std::optional<std::uint64_t> session);
    void refresh(std::optional<std::uint64_t> session);
    void close();
    void key(unsigned char value);
    void escape(std::string_view sequence);
    void paste_character(unsigned char value);
    void navigate(int offset);
    void cancel_input();
    bool input_active() const;
    const EntityRecord* selected_entity() const;
    const EntityHistoryEntry* selected_event() const;
    std::vector<std::string> render(std::vector<std::string> screen, std::size_t columns) const;
    bool visible = false;

private:
    void reload();
    void reload_history();
    void open_history();
    void change_lifetime(int offset);
    void clear_selection();
    std::vector<std::string> details() const;

    EntityWorkspaceAccess access;
    std::optional<std::uint64_t> session;
    EntitySnapshot entities;
    EntityHistorySnapshot timeline;
    std::vector<EntityRecord> lifetimes;
    std::size_t matching_lifetimes = 0;
    std::size_t selected = 0;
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
    bool editing_filter = false;
    bool input_overflow = false;
};

}
