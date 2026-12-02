// SPDX-License-Identifier: MPL-2.0

#include "control/PacketInspection.hpp"

#include "ui/localization/Localization.hpp"

#include <algorithm>
#include <bit>
#include <cstdint>
#include <iomanip>
#include <limits>
#include <sstream>

namespace m1tmc {

using std::bit_cast;
using std::byte;
using std::dec;
using std::hex;
using std::int32_t;
using std::int64_t;
using std::max;
using std::min;
using std::numeric_limits;
using std::ostringstream;
using std::setfill;
using std::setprecision;
using std::setw;
using std::size_t;
using std::span;
using std::string;
using std::string_view;
using std::to_integer;
using std::to_string;
using std::uint32_t;
using std::uint64_t;
using std::vector;

namespace {

constexpr size_t MAXIMUM_ASCII_PREVIEW_BYTES = 64;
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
            return community_messages().text("tui.packetbyteinspection.invalid_overflow_or_excessive_length");
        }

        value |= static_cast<uint64_t>(part & 0x7f) << (index * 7);

        if ((part & 0x80) == 0) {
            string number;

            if (maximum_bytes == 5) {
                number = to_string(bit_cast<int32_t>(static_cast<uint32_t>(value)));
            } else {
                number = to_string(bit_cast<int64_t>(value));
            }

            return community_messages().text("tui.packetbyteinspection.b_consumed", {{"number", number}, {"index", to_string(index + 1)}});
        }
    }

    return community_messages().text("tui.packetbyteinspection.incomplete_within_selection");
}

}

vector<string> interpret_packet_bytes(span<const byte> bytes, bool little_endian) {
    vector<string> lines;
    lines.push_back(community_messages().text("tui.packetbyteinspection.candidate_interpretations_of_selection_prefixes_not_decoded_fields"));

    if (bytes.empty()) {
        lines.push_back(community_messages().text("tui.packetbyteinspection.no_bytes_selected"));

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

        lines.push_back(community_messages().text("tui.packetbyteinspection.b_integer_unsigned_signed", {{"count", to_string(count)}, {"value", to_string(value)}, {"int64_t_extended", to_string(bit_cast<int64_t>(extended))}}));
    }

    if (bytes.size() >= 4) {
        const uint32_t bits = static_cast<uint32_t>(read_integer_prefix(bytes.first(4), little_endian));
        ostringstream float_value;
        float_value << setprecision(numeric_limits<double>::max_digits10) << bit_cast<float>(bits);

        if (bytes.size() >= 8) {
            const uint64_t double_bits = read_integer_prefix(bytes.first(8), little_endian);
            ostringstream double_value;
            double_value << setprecision(numeric_limits<double>::max_digits10) << bit_cast<double>(double_bits);
            lines.push_back(community_messages().text("tui.packetbyteinspection.floating_values", {{"float", float_value.str()}, {"double", double_value.str()}}));
        } else {
            lines.push_back(community_messages().text("tui.packetbyteinspection.float_value", {{"float", float_value.str()}}));
        }
    }

    lines.push_back(community_messages().text("tui.packetbyteinspection.varint", {{"describe_variable_integer_bytes", describe_variable_integer(bytes, 5)}}));
    lines.push_back(community_messages().text("tui.packetbyteinspection.varlong", {{"describe_variable_integer_bytes", describe_variable_integer(bytes, 10)}}));

    string bits;
    const unsigned int first_byte = to_integer<unsigned int>(bytes.front());

    for (int bit = 7; bit >= 0; --bit) {
        bits += (first_byte & (1U << bit)) ? '1' : '0';
    }

    lines.push_back(community_messages().text("tui.packetbyteinspection.first_byte_bits_bit_7_bit_0", {{"bits", bits}}));

    string ascii;

    for (byte item : bytes.first(min(bytes.size(), MAXIMUM_ASCII_PREVIEW_BYTES))) {
        const unsigned int character = to_integer<unsigned int>(item);
        ascii += character >= 32 && character <= 126 ? static_cast<char>(character) : '.';
    }

    lines.push_back(community_messages().text("tui.packetbyteinspection.ascii_non_printable", {{"ascii", ascii}}));

    return lines;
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

    output << dec << community_messages().text("cli.packet.byte_changes", {
        {"left", left_label},
        {"left_bytes", to_string(original.size())},
        {"right", right_label},
        {"right_bytes", to_string(edited.size())}
    }, changed);

    if (changed > MAXIMUM_DISPLAYED_BYTE_CHANGES) {
        output << community_messages().text("cli.packet.byte_limit");
    }

    return output.str();
}

}
