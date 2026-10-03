#pragma once

#include "control/PacketHistory.hpp"

namespace m1tmc {

class TuiByteInspector {
public:
    bool open(std::uint64_t session, const PacketHistoryEntry& packet, std::string label);
    void close();
    void navigate(int amount);
    void key(unsigned char value);
    std::vector<std::string> render(std::vector<std::string> screen, std::size_t columns);
    bool visible = false;
    std::uint64_t session = 0;
    std::size_t offset = 0;
    std::size_t length = 8;
    bool little_endian = false;

private:
    PacketHistoryEntry entry;
    std::string label;
    std::size_t row_bytes = 8;
};

}
