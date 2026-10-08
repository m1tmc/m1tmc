#pragma once

#include "control/PacketHistory.hpp"
#include "protocol/PacketFieldMap.hpp"

#include <string_view>

namespace m1tmc {

class TuiByteInspector {
public:
    bool open(std::uint64_t session, const PacketHistoryEntry& packet, std::string label);
    void close();
    void navigate(int amount);
    void key(unsigned char value);
    void escape(std::string_view sequence);
    std::vector<std::string> render(std::vector<std::string> screen, std::size_t columns);
    bool visible = false;
    std::uint64_t session = 0;
    std::size_t offset = 0;
    std::size_t length = 8;
    bool little_endian = false;
    bool field_mode = false;

private:
    void select_field(std::size_t index);
    void move_field(int amount);
    void follow_bytes();
    std::vector<std::string> field_details(const PacketFieldRange& field) const;
    PacketHistoryEntry entry;
    PacketFieldMap fields;
    std::size_t selected_field = 0;
    bool candidates = false;
    std::string label;
    std::size_t row_bytes = 8;
};

}
