#include "control/PacketInspection.hpp"
#include "protocol/StructuredPacketDecoder.hpp"
#include "protocol/play/PlayPacketDecoder.hpp"
#include "protocol/play/PlayPacketName.hpp"

#include <algorithm>
#include <bit>
#include <cstdint>
#include <limits>
#include <iomanip>
#include <sstream>

namespace m1tmc {

using std::bit_cast;
using std::byte;
using std::int32_t;
using std::int64_t;
using std::numeric_limits;
using std::setprecision;
using std::string_view;
using std::to_string;
using std::uint32_t;
using std::uint64_t;
using std::vector;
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

namespace {

constexpr size_t MAXIMUM_ASCII_PREVIEW_BYTES = 64;
constexpr size_t MAXIMUM_HEX_PREVIEW_BYTES = 256;
constexpr size_t MAXIMUM_DISPLAYED_BYTE_CHANGES = 32;

uint64_t read_integer_prefix(span<const byte> bytes, bool little_endian) {
    uint64_t value = 0;
    for (size_t index = 0; index < bytes.size(); ++index) {
        const size_t source = little_endian ? bytes.size() - index - 1 : index;
        value = (value << 8) | to_integer<unsigned int>(bytes[source]);
    }
    return value;
}

string describe_variable_integer(span<const byte> bytes, size_t maximum_bytes) {
    const unsigned int final_mask = maximum_bytes == 5 ? 15 : 1;
    uint64_t value = 0;
    for (size_t index = 0; index < min(bytes.size(), maximum_bytes); ++index) {
        const unsigned int part = to_integer<unsigned int>(bytes[index]);
        if (index == maximum_bytes - 1 && ((part & 0x80) || (part & 0x7f) > final_mask)) {
            return "invalid (overflow or excessive length)";
        }
        value |= static_cast<uint64_t>(part & 0x7f) << (index * 7);
        if ((part & 0x80) == 0) {
            string number;
            if (maximum_bytes == 5) {
                number = to_string(bit_cast<int32_t>(static_cast<uint32_t>(value)));
            } else {
                number = to_string(bit_cast<int64_t>(value));
            }
            return number + " (" + to_string(index + 1) + "B consumed)";
        }
    }
    return "incomplete within selection";
}

}

vector<string> interpret_packet_bytes(span<const byte> bytes, bool little_endian) {
    vector<string> lines;
    lines.push_back("Candidate interpretations of selection prefixes (not decoded fields)");
    if (bytes.empty()) {
        lines.push_back("No bytes selected.");
        return lines;
    }

    for (size_t count : {1U, 2U, 4U, 8U}) {
        if (bytes.size() < count) {
            continue;
        }
        const uint64_t value = read_integer_prefix(bytes.first(count), little_endian);
        uint64_t extended = value;
        if (count < 8 && (value & (uint64_t{1} << (count * 8 - 1)))) {
            extended |= ~uint64_t{0} << (count * 8);
        }
        lines.push_back(to_string(count) + "B integer: unsigned=" + to_string(value) + " signed=" + to_string(bit_cast<int64_t>(extended)));
    }

    ostringstream floats;
    floats << setprecision(numeric_limits<double>::max_digits10);
    if (bytes.size() >= 4) {
        const uint32_t bits = static_cast<uint32_t>(read_integer_prefix(bytes.first(4), little_endian));
        floats << "4B float=" << bit_cast<float>(bits);
    }
    if (bytes.size() >= 8) {
        const uint64_t bits = read_integer_prefix(bytes.first(8), little_endian);
        floats << "  8B double=" << bit_cast<double>(bits);
    }
    if (!floats.str().empty()) {
        lines.push_back(floats.str());
    }

    lines.push_back("VarInt: " + describe_variable_integer(bytes, 5));
    lines.push_back("VarLong: " + describe_variable_integer(bytes, 10));
    string bits;
    const unsigned int first_byte = to_integer<unsigned int>(bytes.front());
    for (int bit = 7; bit >= 0; --bit) {
        bits += (first_byte & (1U << bit)) ? '1' : '0';
    }
    lines.push_back("First byte bits: " + bits + " (bit 7 -> bit 0)");

    string ascii;
    for (byte item : bytes.first(min(bytes.size(), MAXIMUM_ASCII_PREVIEW_BYTES))) {
        const unsigned int character = to_integer<unsigned int>(item);
        ascii += character >= 32 && character <= 126 ? static_cast<char>(character) : '.';
    }
    lines.push_back("ASCII (. = non-printable): " + ascii);
    return lines;
}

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
        output << "Fields: schema inspection below\n";
    } else if (const auto* slot = get_if<HeldItemSlotPacket>(&**decoded)) {
        output << "slot: " << slot->slot << '\n';
    } else if (const auto* difficulty = get_if<DifficultyPacket>(&**decoded)) {
        output << "difficulty: " << static_cast<int>(difficulty->difficulty) << ", locked: " << (difficulty->locked ? "true" : "false") << '\n';
    } else if (const auto* keep_alive = get_if<KeepAlivePacket>(&**decoded)) {
        output << "keep_alive_id: " << keep_alive->identifier << '\n';
    }
    output << describe_packet_structure(decode_packet_structure(packet, context), packet.payload.size());
    output << "Hex: ";
    for (size_t index = 0; index < min(packet.payload.size(), MAXIMUM_HEX_PREVIEW_BYTES); ++index) {
        output << hex << setfill('0') << setw(2) << to_integer<unsigned int>(packet.payload[index]);
    }
    if (packet.payload.empty()) {
        output << '-';
    }
    if (packet.payload.size() > MAXIMUM_HEX_PREVIEW_BYTES) {
        output << " ... (display limited to 256 bytes; full payload retained)";
    }
    return output.str();
}

string compare_packet_payloads(span<const byte> original, span<const byte> edited, string_view left_label, string_view right_label) {
    ostringstream output;
    size_t changed = 0;
    for (size_t offset = 0; offset < max(original.size(), edited.size()); ++offset) {
        if (offset < original.size() && offset < edited.size() && original[offset] == edited[offset]) {
            continue;
        }
        if (changed < MAXIMUM_DISPLAYED_BYTE_CHANGES) {
            output << "offset " << dec << offset << ": ";
            if (offset < original.size()) {
                output << hex << setfill('0') << setw(2) << to_integer<unsigned int>(original[offset]);
            } else {
                output << "--";
            }
            output << " -> ";
            if (offset < edited.size()) {
                output << hex << setfill('0') << setw(2) << to_integer<unsigned int>(edited[offset]);
            } else {
                output << "--";
            }
            output << '\n';
        }
        ++changed;
    }
    output << dec << changed << " differing byte positions; " << left_label << "=" << original.size() << " bytes, " << right_label << "=" << edited.size() << " bytes.";
    if (changed > MAXIMUM_DISPLAYED_BYTE_CHANGES) {
        output << " First 32 positions shown.";
    }
    return output.str();
}

}
