#include "control/PacketInspection.hpp"
#include "protocol/play/PlayPacketDecoder.hpp"
#include "protocol/play/PlayPacketName.hpp"

#include <algorithm>
#include <iomanip>
#include <sstream>

namespace m1tmc {

using std::byte;
using std::dec;
using std::get_if;
using std::hex;
using std::max;
using std::min;
using std::ostringstream;
using std::setfill;
using std::setw;
using std::size_t;
using std::span;
using std::string;
using std::to_integer;

string packet_name(const MinecraftPacket& packet, const PacketContext& context) {
    return string(get_play_packet_name(packet.identifier, context).value_or("unknown"));
}

string describe_packet(const MinecraftPacket& packet, const PacketContext& context) {
    ostringstream output;
    output << "Name: " << packet_name(packet, context) << '\n';
    const auto decoded = decode_typed_play_packet(packet, context);
    if (!decoded) {
        output << "Fields: malformed typed payload\n";
    } else if (!decoded->has_value()) {
        output << "Fields: no typed decoder\n";
    } else if (const auto* slot = get_if<HeldItemSlotPacket>(&**decoded)) {
        output << "slot: " << slot->slot << '\n';
    } else if (const auto* difficulty = get_if<DifficultyPacket>(&**decoded)) {
        output << "difficulty: " << static_cast<int>(difficulty->difficulty) << ", locked: " << (difficulty->locked ? "true" : "false") << '\n';
    } else if (const auto* keep_alive = get_if<KeepAlivePacket>(&**decoded)) {
        output << "keep_alive_id: " << keep_alive->identifier << '\n';
    }
    output << "Hex: ";
    for (size_t index = 0; index < min(packet.payload.size(), size_t{256}); ++index) {
        output << hex << setfill('0') << setw(2) << to_integer<unsigned int>(packet.payload[index]);
    }
    if (packet.payload.empty()) output << '-';
    if (packet.payload.size() > 256) output << " ... (display limited to 256 bytes; full payload retained)";
    return output.str();
}

string compare_packet_payloads(span<const byte> original, span<const byte> edited) {
    ostringstream output;
    size_t changed = 0;
    for (size_t offset = 0; offset < max(original.size(), edited.size()); ++offset) {
        if (offset < original.size() && offset < edited.size() && original[offset] == edited[offset]) continue;
        if (changed < 32) {
            output << "offset " << dec << offset << ": ";
            if (offset < original.size()) output << hex << setfill('0') << setw(2) << to_integer<unsigned int>(original[offset]);
            else output << "--";
            output << " -> ";
            if (offset < edited.size()) output << hex << setfill('0') << setw(2) << to_integer<unsigned int>(edited[offset]);
            else output << "--";
            output << '\n';
        }
        ++changed;
    }
    output << dec << changed << " differing byte positions; original=" << original.size() << " bytes, edited=" << edited.size() << " bytes.";
    if (changed > 32) output << " First 32 positions shown.";
    return output.str();
}

}
