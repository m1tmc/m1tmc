// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "control/SessionSnapshot.hpp"
#include "protocol/PacketCatalog.hpp"
#include "protocol/ProtocolVersion.hpp"
#include "ui/components/TuiLayout.hpp"

namespace m1tmc {

class TuiPacketCatalog {
public:
    void refresh(const std::vector<SessionSnapshot>& sessions, std::optional<std::uint64_t> selected_session);
    bool set_search(std::string_view text);
    bool set_protocol(std::string_view text);
    void follow_session();
    void cycle_phase();
    void set_phase(ProtocolState state);
    void select_packet(PacketDirection direction, std::int32_t identifier);
    void cycle_direction();
    void clear_filters();
    void navigate(int offset);
    void scroll_to(std::size_t offset);
    void scroll(int offset);
    bool can_create_draft() const;
    const PacketCatalogEntry* selected_packet() const;
    const std::string& search_text() const;
    std::string protocol_text() const;
    TuiPage render(std::size_t columns, std::size_t rows, const std::vector<std::string>& connection_status) const;
    std::string message;

private:
    void rebuild();
    void filter_entries();
    std::optional<SessionSnapshot> session;
    std::optional<std::int32_t> protocol = default_protocol_version();
    std::optional<std::int32_t> loaded_protocol;
    bool following_session = true;
    bool loaded = false;
    std::optional<ProtocolState> phase;
    std::optional<PacketDirection> direction;
    std::string query;
    std::vector<PacketCatalogEntry> entries;
    std::vector<std::size_t> matches;
    std::size_t selected = 0;
    std::size_t detail_offset = 0;
};

}
