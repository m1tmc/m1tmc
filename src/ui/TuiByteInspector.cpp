#include "ui/TuiByteInspector.hpp"
#include "control/PacketInspection.hpp"

#include <algorithm>
#include <iomanip>
#include <sstream>
#include <utility>

namespace m1tmc {

using std::byte;
using std::min;
using std::move;
using std::ostringstream;
using std::size_t;
using std::span;
using std::string;
using std::to_integer;
using std::to_string;
using std::vector;

bool TuiByteInspector::open(std::uint64_t number, const PacketHistoryEntry& packet, string title) {
    if (packet.packet.payload.size() > 65536) return false;
    session = number;
    entry = packet;
    label = move(title);
    offset = 0;
    length = 8;
    little_endian = false;
    visible = true;
    return true;
}

void TuiByteInspector::close() {
    visible = false;
    entry = {};
}

void TuiByteInspector::navigate(int amount) {
    if (entry.packet.payload.empty()) return;
    offset = static_cast<size_t>(std::clamp(static_cast<long long>(offset) + amount, 0LL, static_cast<long long>(entry.packet.payload.size() - 1)));
}

void TuiByteInspector::key(unsigned char value) {
    if (value == 'h') navigate(-1);
    else if (value == 'l') navigate(1);
    else if (value == 'k') navigate(-static_cast<int>(row_bytes));
    else if (value == 'j') navigate(static_cast<int>(row_bytes));
    else if (value == '[') navigate(-256);
    else if (value == ']') navigate(256);
    else if (value == '0') offset = 0;
    else if (value == '$') offset = entry.packet.payload.empty() ? 0 : entry.packet.payload.size() - 1;
    else if (value == '+' || value == '=') length = min(length + 1, size_t{64});
    else if (value == '-' && length > 1) --length;
    else if (value == 't') little_endian = !little_endian;
}

vector<string> TuiByteInspector::render(vector<string> screen, size_t columns) {
    if (screen.size() < 24 || columns < 80) return screen;
    for (auto& line : screen) line.clear();
    const auto& bytes = entry.packet.payload;
    const size_t selected = min(length, bytes.size() - offset);
    screen[0] = "m1tmc | BYTE INSPECTOR | session " + to_string(session) + " | " + label;
    screen[1] = "Name: " + packet_name(entry.packet, entry.context) + " | " + (entry.context.direction == PacketDirection::ClientToServer ? "c2s" : "s2c") + " | ID " + to_string(entry.packet.identifier) + " | protocol " + to_string(entry.context.protocol_version) + " | " + to_string(bytes.size()) + " payload bytes";
    screen[2] = "Payload offset " + to_string(offset) + " | selected " + to_string(selected) + "/" + to_string(length) + " bytes | " + (little_endian ? "little-endian" : "big-endian") + " fixed numbers";
    screen[3] = "Offsets exclude packet ID/framing. ASCII is a preview, not decoded text.";
    row_bytes = columns >= 100 ? 16 : 8;
    vector<string> interpretations;
    const size_t width = min(columns - 1, size_t{199});
    for (const auto& line : interpret_packet_bytes(span<const byte>(bytes).subspan(offset, selected), little_endian)) {
        for (size_t start = 0; start < line.size(); start += width) interpretations.push_back(line.substr(start, width));
    }
    const size_t hex_rows = screen.size() - interpretations.size() - 6;
    const size_t current_row = offset / row_bytes;
    const size_t first_row = current_row >= hex_rows ? current_row - hex_rows + 1 : 0;
    for (size_t row = 0; row < hex_rows; ++row) {
        const size_t start = (first_row + row) * row_bytes;
        if (start >= bytes.size()) break;
        ostringstream line;
        line << std::hex << std::setfill('0') << std::setw(8) << start << "  ";
        string ascii;
        for (size_t index = start; index < start + row_bytes; ++index) {
            if (index >= bytes.size()) { line << "    "; continue; }
            const auto value = to_integer<unsigned int>(bytes[index]);
            const bool active = index >= offset && index - offset < selected;
            line << (active ? '[' : ' ') << std::setw(2) << value << (active ? ']' : ' ');
            ascii += value >= 32 && value <= 126 ? static_cast<char>(value) : '.';
        }
        line << " |" << ascii << '|';
        screen[4 + row] = line.str();
    }
    for (size_t index = 0; index < interpretations.size(); ++index) screen[4 + hex_rows + index] = interpretations[index];
    screen[screen.size() - 2] = "Arrows/hjkl bytes | PgUp/PgDn or [ ] 256B | 0/$ start/end | +/- length";
    screen.back() = "t endian | u back | Esc packet list | Read-only snapshot | q quit";
    return screen;
}

}
