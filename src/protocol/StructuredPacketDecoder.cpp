// SPDX-License-Identifier: MPL-2.0

#include "protocol/StructuredPacketDecoder.hpp"

#include "protocol/CustomPayloadSchemas.hpp"
#include "protocol/HandshakePacketDecoder.hpp"
#include "protocol/MinecraftPacketEncoder.hpp"
#include "protocol/ProtocolVersion.hpp"
#include "protocol/login/LoginPacketDecoder.hpp"
#include "protocol/status/StatusPacketDecoder.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <bit>
#include <charconv>
#include <iomanip>
#include <limits>
#include <optional>
#include <span>
#include <sstream>
#include <unordered_map>

namespace m1tmc {

using nlohmann::json;
using std::bit_cast;
using std::byte;
using std::errc;
using std::from_chars;
using std::hex;
using std::int32_t;
using std::int64_t;
using std::map;
using std::min;
using std::move;
using std::nullopt;
using std::numeric_limits;
using std::optional;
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
using std::unordered_map;
using std::vector;

namespace {

using Symbols = unordered_map<string, string>;

constexpr size_t PREVIEW_LENGTH = 64;

string byte_text(span<const byte> bytes, bool quoted) {
    ostringstream text;
    if (quoted) {
        text << '"';
    }
    for (byte item : bytes.first(min(bytes.size(), PREVIEW_LENGTH))) {
        const unsigned int value = to_integer<unsigned int>(item);
        const bool printable = value >= 32 && value <= 126 && value != '"' && value != '\\';
        if (quoted && printable) {
            text << static_cast<char>(value);
        } else if (quoted) {
            text << "\\x" << hex << setfill('0') << setw(2) << value;
        } else {
            text << hex << setfill('0') << setw(2) << value;
        }
    }
    if (bytes.size() > PREVIEW_LENGTH) {
        text << "... (preview)";
    }
    if (quoted) {
        text << '"';
    }
    return text.str();
}

bool valid_utf8(span<const byte> bytes) {
    size_t position = 0;
    while (position < bytes.size()) {
        const unsigned int lead = to_integer<unsigned int>(bytes[position++]);
        if (lead < 128) {
            continue;
        }

        size_t continuation_count = 0;
        if (lead >= 0xc2 && lead <= 0xdf) {
            continuation_count = 1;
        } else if (lead >= 0xe0 && lead <= 0xef) {
            continuation_count = 2;
        } else if (lead >= 0xf0 && lead <= 0xf4) {
            continuation_count = 3;
        }
        if (continuation_count == 0 || continuation_count > bytes.size() - position) {
            return false;
        }

        uint32_t codepoint = lead & (0x7f >> continuation_count);
        for (size_t index = 0; index < continuation_count; ++index) {
            const unsigned int next = to_integer<unsigned int>(bytes[position++]);
            if ((next & 0xc0) != 0x80) {
                return false;
            }
            codepoint = (codepoint << 6) | (next & 0x3f);
        }
        if (codepoint > 0x10ffff || (codepoint >= 0xd800 && codepoint <= 0xdfff)) {
            return false;
        }
        if ((continuation_count == 2 && codepoint < 0x800) || (continuation_count == 3 && codepoint < 0x10000)) {
            return false;
        }
    }
    return true;
}

size_t fixed_field_width(string_view kind) {
    if (kind == "bool" || kind == "i8" || kind == "u8") {
        return 1;
    }
    if (kind == "i16" || kind == "u16") {
        return 2;
    }
    if (kind == "i32" || kind == "u32" || kind == "f32") {
        return 4;
    }
    if (kind == "i64" || kind == "u64" || kind == "f64") {
        return 8;
    }
    return 0;
}

uint64_t sign_extend(uint64_t value, size_t bits) {
    if (bits < 64 && (value & (uint64_t{1} << (bits - 1)))) {
        value |= ~uint64_t{0} << bits;
    }
    return value;
}

bool has_scalar_encoding(string_view kind) {
    return kind == "varint" || kind == "varlong" || kind == "UUID" || fixed_field_width(kind) != 0;
}

class PacketStructureDecoder {
public:
    PacketStructureDecoder(span<const byte> bytes, const json& direction_types, const json& common_types, StructuredDecodeLimits limits)
        : bytes(bytes), direction_types(direction_types), common_types(common_types), limits(limits) {}

    PacketField read(const json& definition, string name, Symbols& symbols, size_t depth = 0) {
        PacketField field;
        field.name = move(name);
        field.offset = position;
        if (stopped) {
            return field;
        }
        ++nodes;
        if (nodes > limits.nodes || depth > limits.depth) {
            fail(StructuredDecodeStatus::Partial, "Inspection node/depth limit reached");
            return field;
        }

        string kind;
        const json* parameters = nullptr;
        if (definition.is_string()) {
            kind = definition.get<string>();
        } else if (definition.is_array() && definition.size() == 2 && definition[0].is_string()) {
            kind = definition[0].get<string>();
            parameters = &definition[1];
        } else {
            fail(StructuredDecodeStatus::Partial, "Unsupported schema shape");
            return field;
        }
        field.type = kind;

        const json* alias = find_alias(kind);
        if (alias && *alias != "native") {
            json instantiated;
            const json* expanded_definition = alias;
            if (parameters) {
                instantiated = *alias;
                substitute_parameters(instantiated, *parameters);
                expanded_definition = &instantiated;
            }
            auto expanded = read(*expanded_definition, field.name, symbols, depth + 1);
            expanded.type = kind + " / " + expanded.type;
            return expanded;
        }

        if (kind == "container" && parameters) {
            read_container(field, *parameters, symbols, depth);
        } else if (kind == "mapper" && parameters) {
            read_mapper(field, *parameters, symbols, depth);
        } else if (kind == "switch" && parameters) {
            read_switch(field, *parameters, symbols, depth);
        } else if (kind == "option" && parameters) {
            read_option(field, *parameters, symbols, depth);
        } else if ((kind == "registryEntryHolder" || kind == "registryEntryHolderSet") && parameters) {
            read_registry_holder(field, *parameters, symbols, depth, kind == "registryEntryHolderSet");
        } else if (kind == "entityMetadataLoop" && parameters) {
            read_metadata(field, *parameters, symbols, depth);
        } else if (kind == "topBitSetTerminatedArray" && parameters) {
            read_equipment_array(field, *parameters, symbols, depth);
        } else if ((kind == "array" || kind == "buffer" || kind == "pstring") && parameters) {
            read_sized_field(field, kind, *parameters, symbols, depth);
        } else if (kind == "bitflags" && parameters) {
            read_bitflags(field, *parameters, symbols, depth);
        } else if (kind == "bitfield" && parameters) {
            read_bitfield(field, *parameters);
        } else if (kind == "anonymousNbt" || kind == "anonOptionalNbt" || kind == "nbt" || kind == "optionalNbt") {
            const bool named = kind == "nbt" || kind == "optionalNbt";
            field = read_nbt_tag(field.name, named, depth + 1);
            if (!stopped && (kind == "anonOptionalNbt" || kind == "optionalNbt") && field.integer == 0) {
                field.value = "absent";
            }
        } else if (kind == "compressedNbt") {
            auto length = read("i16", "compressedLength", symbols, depth + 1);
            if (!stopped) {
                if (length.integer == -1) {
                    field.value = "absent";
                } else if (length.integer && *length.integer < -1) {
                    fail(StructuredDecodeStatus::Malformed, "Invalid compressed NBT length");
                } else {
                    const auto count = static_cast<size_t>(*length.integer);
                    if (available(count)) {
                        field.value = to_string(count) + " compressed NBT bytes (uninterpreted): " + byte_text(bytes.subspan(position, count), false);
                        position += count;
                    }
                }
            }
            field.children.push_back(move(length));
        } else if (kind == "varint" || kind == "varlong") {
            read_variable_integer(field, kind);
        } else if (kind == "UUID") {
            read_uuid(field);
        } else if (kind == "lpVec3") {
            read_packed_vector(field, symbols, depth);
        } else if (kind == "entityDelta") {
            read_entity_delta(field, symbols, depth);
        } else if (kind == "restBuffer") {
            field.value = to_string(bytes.size() - position) + " opaque bytes: " + byte_text(bytes.subspan(position), false);
            position = bytes.size();
            status = StructuredDecodeStatus::Partial;
            message = "Opaque payload content has no channel-specific decoder";
        } else if (kind == "void") {
            field.value = "no bytes";
        } else {
            read_fixed_field(field, kind);
        }

        field.length = position - field.offset;
        if (!stopped && has_scalar_encoding(kind)) {
            field.encoding = PacketFieldEncoding{kind, field.offset, field.length, 0, 0, {}};
        }
        return field;
    }

    PacketField read_custom_payload(const PacketContext& context, const json& packet_definition) {
        PacketField root;
        root.name = "packet";
        root.type = "container";
        Symbols symbols;
        auto channel = read("string", "channel", symbols, 1);
        optional<string_view> definition;
        if (!stopped) {
            const size_t length = static_cast<size_t>(*channel.children.front().integer);
            const auto channel_bytes = bytes.subspan(position - length, length);
            const string name(reinterpret_cast<const char*>(channel_bytes.data()), channel_bytes.size());
            definition = find_custom_payload_schema(context, name);
        }
        channel.encoding.reset();
        root.children.push_back(move(channel));

        const json* layout = packet_definition.is_string() ? find_alias(packet_definition.get<string>()) : &packet_definition;
        if (!stopped && layout && layout->is_array() && (*layout)[0] == "container" && (*layout)[1].size() == 2) {
            const auto& data = (*layout)[1][1].at("type");
            if (data.is_array() && data[0] == "buffer") {
                PacketField length;
                length.name = "data_length";
                length.offset = position;
                const auto count = read_count(length, data[1], symbols, 1);
                length.length = position - length.offset;
                root.children.push_back(move(length));
                if (!stopped && count && *count != bytes.size() - position) {
                    fail(StructuredDecodeStatus::Malformed, "Custom Payload byte count does not match its data");
                }
            }
        }

        if (!stopped) {
            if (definition) {
                root.children.push_back(read(json::parse(*definition), "data", symbols, 1));
                if (!stopped) {
                    message = "Custom Payload channel decoder applied";
                }
            } else {
                root.children.push_back(read("restBuffer", "data", symbols, 1));
            }
        }
        root.length = position;
        return root;
    }

    size_t position = 0;
    bool stopped = false;
    StructuredDecodeStatus status = StructuredDecodeStatus::Complete;
    string message;

private:
    void substitute_parameters(json& definition, const json& parameters) {
        if (definition.is_string()) {
            const auto& value = definition.get_ref<const string&>();
            if (value.starts_with('$') && parameters.is_object() && parameters.contains(value.substr(1))) {
                definition = parameters.at(value.substr(1));
            }
        } else if (definition.is_array() || definition.is_object()) {
            for (auto& child : definition) {
                substitute_parameters(child, parameters);
            }
        }
    }

    const json* find_alias(const string& name) const {
        if (direction_types.contains(name)) {
            return &direction_types.at(name);
        }
        if (common_types.contains(name)) {
            return &common_types.at(name);
        }
        return nullptr;
    }

    void read_container(PacketField& field, const json& parameters, const Symbols& parent_symbols, size_t depth) {
        Symbols symbols;
        for (const auto& [path, value] : parent_symbols) {
            symbols["../" + path] = value;
        }
        for (const auto& definition : parameters) {
            auto child = read(definition.at("type"), definition.value("name", string{"anonymous"}), symbols, depth + 1);
            bind(symbols, child.name, child);
            if (definition.value("anon", false)) {
                for (const auto& member : child.children) {
                    bind(symbols, member.name, member);
                }
            }
            field.children.push_back(move(child));
            if (stopped) {
                break;
            }
        }
    }

    void read_mapper(PacketField& field, const json& parameters, Symbols& symbols, size_t depth) {
        field = read(parameters.at("type"), field.name, symbols, depth + 1);
        field.type = "enum / " + field.type;
        const auto& mappings = parameters.at("mappings");
        if (field.encoding) {
            field.encoding->choices = mappings.get<map<string, string>>();
        }
        if (!stopped && mappings.contains(field.value)) {
            const string label = mappings.at(field.value).get<string>();
            field.value = label + " (" + field.value + ")";
            enum_values[field.offset] = label;
        }
    }

    void read_switch(PacketField& field, const json& parameters, Symbols& symbols, size_t depth) {
        const string selector = parameters.value("compareTo", string{});
        const auto found = symbols.find(selector);
        if (found == symbols.end()) {
            fail(StructuredDecodeStatus::Partial, "Unresolved conditional field: " + selector);
            return;
        }

        string selected = found->second;
        if (parameters.contains("greaterThan")) {
            int64_t number = 0;
            const auto parsed = std::from_chars(selected.data(), selected.data() + selected.size(), number);
            if (parsed.ec != std::errc{} || parsed.ptr != selected.data() + selected.size()) {
                fail(StructuredDecodeStatus::Malformed, "Conditional field requires an integer: " + selector);
                return;
            }
            selected = number > parameters.at("greaterThan").get<int64_t>() ? "true" : "false";
        }
        const auto& cases = parameters.at("fields");
        if (cases.contains(selected)) {
            field = read(cases.at(selected), field.name, symbols, depth + 1);
        } else if (parameters.contains("default")) {
            field = read(parameters.at("default"), field.name, symbols, depth + 1);
        } else {
            fail(StructuredDecodeStatus::Partial, "Unknown conditional value: " + found->second);
        }
    }

    void read_option(PacketField& field, const json& definition, Symbols& symbols, size_t depth) {
        auto present = read("bool", "present", symbols, depth + 1);
        const bool enabled = present.integer.value_or(0) != 0;
        present.encoding.reset();
        field.children.push_back(move(present));
        field.value = enabled ? "present" : "absent";
        if (!stopped && enabled) {
            field.children.push_back(read(definition, "value", symbols, depth + 1));
        }
    }

    void read_metadata(PacketField& field, const json& parameters, Symbols& symbols, size_t depth) {
        const auto terminator = parameters.at("endVal").get<unsigned int>();
        if (terminator > 255) {
            fail(StructuredDecodeStatus::Partial, "Unsupported metadata terminator");
            return;
        }
        size_t entries = 0;
        while (!stopped && available(1)) {
            if (to_integer<unsigned int>(bytes[position]) == terminator) {
                auto end = read("u8", "terminator", symbols, depth + 1);
                end.encoding.reset();
                field.children.push_back(move(end));
                break;
            }
            if (entries >= limits.entries) {
                fail(StructuredDecodeStatus::Partial, "Entity metadata inspection limit reached");
                break;
            }
            const size_t start = position;
            field.children.push_back(read(parameters.at("type"), "[" + to_string(entries) + "]", symbols, depth + 1));
            if (!stopped && position == start) {
                fail(StructuredDecodeStatus::Partial, "Entity metadata entry consumed no bytes");
            }
            ++entries;
        }
        field.value = to_string(entries) + " entries";
    }

    void read_equipment_array(PacketField& field, const json& parameters, Symbols& symbols, size_t depth) {
        size_t entries = 0;
        while (!stopped && available(1)) {
            if (entries >= limits.entries) {
                fail(StructuredDecodeStatus::Partial, "Equipment inspection limit reached");
                break;
            }
            const size_t start = position;
            const auto header = to_integer<unsigned int>(bytes[start]);
            auto entry = read(parameters.at("type"), "[" + to_string(entries++) + "]", symbols, depth + 1);
            if (!stopped) {
                if (entry.children.empty() || entry.children.front().offset != start || entry.children.front().length != 1 ||
                    !entry.children.front().encoding) {
                    fail(StructuredDecodeStatus::Partial, "Unsupported equipment array entry");
                } else {
                    auto& slot = entry.children.front();
                    slot.integer = header & 0x7f;
                    slot.value = to_string(*slot.integer);
                    slot.encoding->kind = "packed_u";
                    slot.encoding->bits = 7;
                }
            }
            field.children.push_back(move(entry));
            if ((header & 0x80) == 0) {
                break;
            }
        }
        field.value = to_string(entries) + " entries";
    }

    optional<size_t> read_count(PacketField& field, const json& parameters, Symbols& symbols, size_t depth) {
        if (parameters.contains("countType")) {
            auto length = read(parameters.at("countType"), "length", symbols, depth + 1);
            if (!stopped && (!length.integer || *length.integer < 0)) {
                fail(StructuredDecodeStatus::Malformed, "Negative or invalid length");
            }
            optional<size_t> count;
            if (!stopped) {
                count = static_cast<size_t>(*length.integer);
            }
            length.encoding.reset();
            field.children.push_back(move(length));
            return count;
        }
        if (!parameters.contains("count")) {
            fail(StructuredDecodeStatus::Partial, "Unsupported dependent length");
            return {};
        }

        const auto& count = parameters.at("count");
        if (count.is_number_unsigned()) {
            return count.get<size_t>();
        }
        if (count.is_number_integer() && count.get<int64_t>() >= 0) {
            return count.get<size_t>();
        }
        if (!count.is_string()) {
            fail(StructuredDecodeStatus::Partial, "Unsupported dependent length");
            return {};
        }

        const string& name = count.get_ref<const string&>();
        const auto found = symbols.find(name);
        if (found == symbols.end()) {
            fail(StructuredDecodeStatus::Partial, "Unresolved dependent length: " + name);
            return {};
        }
        const string& text = found->second;
        size_t length = 0;
        const auto parsed = from_chars(text.data(), text.data() + text.size(), length);
        if (parsed.ec != errc{} || parsed.ptr != text.data() + text.size()) {
            fail(StructuredDecodeStatus::Malformed, "Negative or invalid dependent length: " + name);
            return {};
        }
        return length;
    }

    void read_sized_field(PacketField& field, string_view kind, const json& parameters, Symbols& symbols, size_t depth) {
        const bool remaining_bytes = kind == "buffer" && parameters.value("rest", false);
        const auto count = remaining_bytes ? optional<size_t>{bytes.size() - position} : read_count(field, parameters, symbols, depth);
        if (!count || stopped) {
            return;
        }
        field.value = to_string(*count) + (kind == "array" ? " entries" : " bytes");

        if (kind == "array") {
            if (*count > limits.entries) {
                fail(StructuredDecodeStatus::Partial, "Array inspection limit (" + to_string(limits.entries) + " entries)");
                return;
            }
            for (size_t index = 0; index < *count && !stopped; ++index) {
                field.children.push_back(read(parameters.at("type"), "[" + to_string(index) + "]", symbols, depth + 1));
            }
            return;
        }
        if (!available(*count)) {
            return;
        }

        const auto data = bytes.subspan(position, *count);
        if (kind == "pstring" && !valid_utf8(data)) {
            fail(StructuredDecodeStatus::Malformed, "Invalid UTF-8 string");
            return;
        }
        field.value = byte_text(data, kind == "pstring");
        position += *count;
        if (kind == "pstring" && parameters.value("countType", string{}) == "varint") {
            field.encoding = PacketFieldEncoding{"string", field.offset, position - field.offset, 0, 0, {}};
        }
    }

    void read_registry_holder(PacketField& field, const json& parameters, Symbols& symbols, size_t depth, bool set) {
        auto tag = read("varint", "tag", symbols, depth + 1);
        if (stopped) {
            return;
        }
        if (*tag.integer < 0) {
            fail(StructuredDecodeStatus::Malformed, "Negative registry holder tag");
            return;
        }
        if (!set && *tag.integer != 0) {
            tag.name = parameters.at("baseName").get<string>();
            tag.type = "registry id";
            --*tag.integer;
            tag.value = to_string(*tag.integer);
            tag.encoding = PacketFieldEncoding{"registry_id", tag.offset, tag.length, 0, 0, {}};
            field.value = "registry reference";
            field.children.push_back(move(tag));
            return;
        }
        if (!set || *tag.integer == 0) {
            const auto& branch = parameters.at(set ? "base" : "otherwise");
            field.value = set ? "registry tag" : "inline value";
            field.children.push_back(read(branch.at("type"), branch.at("name").get<string>(), symbols, depth + 1));
            return;
        }
        const auto count = static_cast<size_t>(*tag.integer - 1);
        PacketField entries;
        entries.name = parameters.at("otherwise").at("name").get<string>();
        entries.type = "array";
        entries.offset = position;
        entries.value = to_string(count) + " entries";
        if (count > limits.entries) {
            fail(StructuredDecodeStatus::Partial, "Registry set inspection limit reached");
        } else {
            for (size_t index = 0; index < count && !stopped; ++index) {
                auto entry = read(parameters.at("otherwise").at("type"), "[" + to_string(index) + "]", symbols, depth + 2);
                if (!stopped && entry.integer && *entry.integer < 0) {
                    fail(StructuredDecodeStatus::Malformed, "Negative registry set entry");
                }
                entries.children.push_back(move(entry));
            }
        }
        entries.length = position - entries.offset;
        field.children.push_back(move(entries));
    }

    void read_bitflags(PacketField& field, const json& parameters, Symbols& symbols, size_t depth) {
        auto raw = read(parameters.at("type"), "raw", symbols, depth + 1);
        field.integer = raw.integer;
        field.encoding = raw.encoding;
        field.value = raw.value;
        const size_t start = raw.offset;
        const size_t length = raw.length;
        field.children.push_back(move(raw));
        const auto& flags = parameters.at("flags");
        if (stopped) {
            return;
        }
        if (!flags.is_array() || flags.size() > length * 8) {
            fail(StructuredDecodeStatus::Partial, "Unsupported flag mapping");
            return;
        }

        for (size_t index = 0; index < flags.size(); ++index) {
            ++nodes;
            if (nodes > limits.nodes) {
                fail(StructuredDecodeStatus::Partial, "Inspection node limit reached");
                break;
            }
            PacketField flag;
            flag.name = flags[index].get<string>();
            flag.type = "bit " + to_string(index);
            flag.offset = start + length - 1 - index / 8;
            flag.length = 1;
            flag.integer = (static_cast<uint64_t>(*field.integer) >> index) & 1;
            flag.value = *flag.integer ? "true" : "false";
            flag.encoding = PacketFieldEncoding{"bit", flag.offset, 1, 1, index % 8, {}};
            field.children.push_back(move(flag));
        }
    }

    void read_bitfield(PacketField& field, const json& parameters) {
        size_t total_bits = 0;
        for (const auto& part : parameters) {
            total_bits += part.at("size").get<size_t>();
        }
        if (total_bits == 0 || total_bits > 64 || total_bits % 8 != 0) {
            fail(StructuredDecodeStatus::Partial, "Unsupported packed bitfield width");
            return;
        }
        if (!available(total_bits / 8)) {
            return;
        }

        const uint64_t raw = fixed(total_bits / 8);
        size_t remaining_bits = total_bits;
        for (const auto& part : parameters) {
            ++nodes;
            if (nodes > limits.nodes) {
                fail(StructuredDecodeStatus::Partial, "Inspection node limit reached");
                break;
            }
            const size_t bits = part.at("size").get<size_t>();
            if (bits == 0 || bits > remaining_bits) {
                fail(StructuredDecodeStatus::Partial, "Invalid packed field schema");
                break;
            }
            remaining_bits -= bits;
            const uint64_t mask = bits == 64 ? ~uint64_t{0} : (uint64_t{1} << bits) - 1;
            const uint64_t value = (raw >> remaining_bits) & mask;
            const bool signed_value = part.value("signed", false);
            const uint64_t extended = signed_value ? sign_extend(value, bits) : value;

            PacketField child;
            child.name = part.at("name").get<string>();
            child.type = string(signed_value ? "signed " : "unsigned ") + to_string(bits) + " bits, lsb=" + to_string(remaining_bits);
            child.offset = field.offset + (total_bits - remaining_bits - bits) / 8;
            child.length = (total_bits - remaining_bits + 7) / 8 - (total_bits - remaining_bits - bits) / 8;
            child.integer = bit_cast<int64_t>(extended);
            child.value = signed_value ? to_string(*child.integer) : to_string(value);
            child.encoding = PacketFieldEncoding{signed_value ? "packed_i" : "packed_u", field.offset, total_bits / 8, bits, remaining_bits, {}};
            if (part.contains("mappings")) {
                child.encoding->choices = part.at("mappings").get<map<string, string>>();
            }
            field.children.push_back(move(child));
        }
    }

    void read_variable_integer(PacketField& field, string_view kind) {
        const size_t maximum_bytes = kind == "varint" ? 5 : 10;
        const unsigned int final_data_mask = kind == "varint" ? 15 : 1;
        uint64_t value = 0;
        for (size_t index = 0; index < maximum_bytes; ++index) {
            if (!available(1)) {
                break;
            }
            const unsigned int part = to_integer<unsigned int>(bytes[position++]);
            const bool final_byte = index == maximum_bytes - 1;
            if (final_byte && ((part & 0x80) || (part & 0x7f) > final_data_mask)) {
                fail(StructuredDecodeStatus::Malformed, "Variable integer overflow");
                break;
            }
            value |= static_cast<uint64_t>(part & 0x7f) << (index * 7);
            if ((part & 0x80) == 0) {
                if (kind == "varint") {
                    field.integer = static_cast<int64_t>(bit_cast<int32_t>(static_cast<uint32_t>(value)));
                } else {
                    field.integer = bit_cast<int64_t>(value);
                }
                field.value = to_string(*field.integer);
                break;
            }
        }
    }

    void read_entity_delta(PacketField& field, Symbols& symbols, size_t depth) {
        auto properties = read("varint", "properties", symbols, depth + 1);
        if (stopped || !properties.integer) {
            return;
        }
        const auto steps = static_cast<uint32_t>(*properties.integer) >> 1;
        field.children.push_back(move(properties));
        const json coordinates = json::array({
            {{"name", "dX"}, {"type", "i16"}}, {{"name", "dY"}, {"type", "i16"}}, {{"name", "dZ"}, {"type", "i16"}}});
        if (steps == 0) {
            auto linear = read(json::array({"container", coordinates}), "linear", symbols, depth + 1);
            field.children.push_back(move(linear));
        } else {
            auto entries = coordinates;
            const json ticks{{"name", "ticks"}, {"type", "varint"}};
            entries.insert(entries.begin(), ticks);
            const json path_type = json::array({"array", {{"count", steps}, {"type", json::array({"container", entries})}}});
            auto path = read(path_type, "steps", symbols, depth + 1);
            field.children.push_back(move(path));
        }
        field.value = steps == 0 ? "Linear delta" : to_string(steps) + " delta steps";
    }

    void read_packed_vector(PacketField& field, Symbols& symbols, size_t depth) {
        if (!available(1)) {
            return;
        }
        const uint64_t first = fixed(1);
        if (first == 0) {
            field.value = "0 / 0 / 0";
            return;
        }
        if (!available(5)) {
            return;
        }
        const uint64_t second = fixed(1);
        const uint64_t upper = fixed(4);
        const uint64_t packed = first | (second << 8) | (upper << 16);
        uint64_t scale = first & 3;
        if (first & 4) {
            const auto extension = read("varint", "scale", symbols, depth + 1);
            if (stopped) {
                return;
            }
            scale |= static_cast<uint64_t>(static_cast<uint32_t>(*extension.integer)) << 2;
        }
        ostringstream text;
        text << setprecision(numeric_limits<double>::max_digits10);
        for (unsigned axis = 0; axis < 3; ++axis) {
            if (axis != 0) {
                text << " / ";
            }
            const auto quantized = min((packed >> (3 + 15 * axis)) & 32767, uint64_t{32766});
            text << (static_cast<double>(quantized) * 2 / 32766 - 1) * static_cast<double>(scale);
        }
        field.value = text.str();
    }

    void read_uuid(PacketField& field) {
        if (!available(16)) {
            return;
        }
        const string raw = byte_text(bytes.subspan(position, 16), false);
        field.value = raw.substr(0, 8) + "-" + raw.substr(8, 4) + "-" + raw.substr(12, 4) + "-" + raw.substr(16, 4) + "-" + raw.substr(20);
        position += 16;
    }

    void read_fixed_field(PacketField& field, string_view kind) {
        const size_t width = fixed_field_width(kind);
        if (width == 0) {
            fail(StructuredDecodeStatus::Partial, "Unsupported field type: " + string(kind));
            return;
        }
        if (!available(width)) {
            return;
        }

        const uint64_t value = fixed(width);
        if (kind == "bool") {
            if (value > 1) {
                fail(StructuredDecodeStatus::Malformed, "Invalid boolean byte");
            } else {
                field.integer = value;
                field.value = value ? "true" : "false";
            }
            return;
        }
        if (kind.front() == 'f') {
            ostringstream text;
            text << setprecision(numeric_limits<double>::max_digits10);
            if (width == 4) {
                text << bit_cast<float>(static_cast<uint32_t>(value));
            } else {
                text << bit_cast<double>(value);
            }
            field.value = text.str();
            return;
        }

        const bool signed_value = kind.front() == 'i';
        const uint64_t extended = signed_value ? sign_extend(value, width * 8) : value;
        field.integer = bit_cast<int64_t>(extended);
        field.value = signed_value ? to_string(*field.integer) : to_string(value);
    }

    bool nbt_budget(size_t depth) {
        if (stopped) {
            return false;
        }
        ++nodes;
        if (nodes > limits.nodes || depth > limits.depth) {
            fail(StructuredDecodeStatus::Partial, "NBT inspection node/depth limit reached");
            return false;
        }
        return true;
    }

    PacketField read_nbt_scalar(string_view kind, string name, size_t depth) {
        Symbols symbols;
        auto result = read(string(kind), move(name), symbols, depth);
        result.encoding.reset();
        return result;
    }

    optional<uint32_t> read_nbt_code_unit(size_t end) {
        const unsigned int lead = to_integer<unsigned int>(bytes[position++]);
        if (lead < 128) {
            return lead;
        }

        size_t continuation_count = 0;
        uint32_t code_unit = 0;
        if ((lead & 0xe0) == 0xc0) {
            continuation_count = 1;
            code_unit = lead & 0x1f;
        } else if ((lead & 0xf0) == 0xe0) {
            continuation_count = 2;
            code_unit = lead & 0x0f;
        } else {
            fail(StructuredDecodeStatus::Malformed, "Invalid NBT modified UTF-8");
            return nullopt;
        }
        if (continuation_count > end - position) {
            fail(StructuredDecodeStatus::Malformed, "Invalid NBT modified UTF-8");
            return nullopt;
        }

        for (size_t index = 0; index < continuation_count; ++index) {
            const unsigned int next = to_integer<unsigned int>(bytes[position++]);
            if ((next & 0xc0) != 0x80) {
                fail(StructuredDecodeStatus::Malformed, "Invalid NBT modified UTF-8 continuation");
                return nullopt;
            }
            code_unit = (code_unit << 6) | (next & 0x3f);
        }
        return code_unit;
    }

    PacketField read_nbt_string(string name, size_t depth, bool editable = false) {
        PacketField field;
        field.name = move(name);
        field.type = "NBT string (modified UTF-8)";
        field.offset = position;
        if (!nbt_budget(depth)) {
            return field;
        }

        const auto length = read_nbt_scalar("u16", "length", depth + 1);
        if (!stopped && available(static_cast<size_t>(*length.integer))) {
            const size_t end = position + static_cast<size_t>(*length.integer);
            ostringstream text;
            text << '"';
            size_t characters = 0;
            while (position < end && !stopped) {
                const auto code_unit = read_nbt_code_unit(end);
                if (!code_unit) {
                    break;
                }
                if (characters++ >= PREVIEW_LENGTH) {
                    continue;
                }
                const bool printable = *code_unit >= 32 && *code_unit <= 126 && *code_unit != '"' && *code_unit != '\\';
                if (printable) {
                    text << static_cast<char>(*code_unit);
                } else {
                    text << "\\u" << hex << setfill('0') << setw(4) << *code_unit;
                }
            }
            if (characters > PREVIEW_LENGTH) {
                text << "... (preview)";
            }
            text << '"';
            field.value = text.str();
        }
        field.length = position - field.offset;
        if (!stopped && editable) {
            field.encoding = PacketFieldEncoding{"nbt_string", field.offset, field.length, 0, 0, {}};
        }
        return field;
    }

    PacketField read_nbt_tag(string name, bool named, size_t depth) {
        PacketField field;
        field.name = move(name);
        field.type = named ? "NBT named tag" : "NBT anonymous tag";
        field.offset = position;
        if (!nbt_budget(depth)) {
            return field;
        }

        auto tag = read_nbt_scalar("u8", "tag", depth + 1);
        const int64_t kind = tag.integer.value_or(0);
        field.children.push_back(move(tag));
        if (!stopped && kind > NBT_TAG_LONG_ARRAY) {
            fail(StructuredDecodeStatus::Malformed, "Unknown NBT tag ID");
        }
        if (!stopped && named && kind != NBT_TAG_END) {
            field.children.push_back(read_nbt_string("name", depth + 1));
        }
        if (!stopped) {
            field.children.push_back(read_nbt_value(static_cast<unsigned int>(kind), "value", depth + 1));
        }
        field.integer = kind;
        field.length = position - field.offset;
        return field;
    }

    PacketField read_nbt_value(unsigned int tag, string name, size_t depth) {
        static constexpr string_view labels[]{
            "End", "Byte", "Short", "Int", "Long", "Float", "Double", "ByteArray", "String", "List", "Compound", "IntArray", "LongArray"};
        static constexpr string_view scalar_kinds[]{"void", "i8", "i16", "i32", "i64", "f32", "f64"};

        PacketField field;
        field.name = move(name);
        field.offset = position;
        field.type = "NBT " + string(tag <= NBT_TAG_LONG_ARRAY ? labels[tag] : "invalid");
        if (!nbt_budget(depth)) {
            return field;
        }

        if (tag == NBT_TAG_END) {
            field.value = "end";
        } else if (tag <= NBT_TAG_DOUBLE) {
            auto scalar = read_nbt_scalar(scalar_kinds[tag], field.name, depth + 1);
            scalar.type = field.type;
            if (!stopped) {
                scalar.encoding = PacketFieldEncoding{string(scalar_kinds[tag]), scalar.offset, scalar.length, 0, 0, {}};
            }
            return scalar;
        } else if (tag == NBT_TAG_STRING) {
            return read_nbt_string(field.name, depth + 1, true);
        } else if (tag == NBT_TAG_COMPOUND) {
            read_nbt_compound(field, depth);
        } else if (tag == NBT_TAG_BYTE_ARRAY || tag == NBT_TAG_LIST || tag == NBT_TAG_INT_ARRAY || tag == NBT_TAG_LONG_ARRAY) {
            read_nbt_collection(field, tag, depth);
        } else {
            fail(StructuredDecodeStatus::Malformed, "Unknown NBT tag ID");
        }
        field.length = position - field.offset;
        return field;
    }

    void read_nbt_compound(PacketField& field, size_t depth) {
        size_t entries = 0;
        while (!stopped) {
            if (!available(1)) {
                break;
            }
            if (entries >= limits.entries && bytes[position] != static_cast<byte>(NBT_TAG_END)) {
                fail(StructuredDecodeStatus::Partial, "NBT compound inspection limit (" + to_string(limits.entries) + " entries)");
                break;
            }
            const bool end_tag = bytes[position] == static_cast<byte>(NBT_TAG_END);
            const string name = end_tag ? "end" : "[" + to_string(entries) + "]";
            field.children.push_back(read_nbt_tag(name, true, depth + 1));
            if (end_tag) {
                break;
            }
            ++entries;
        }
        field.value = to_string(entries) + " entries";
    }

    void read_nbt_collection(PacketField& field, unsigned int tag, size_t depth) {
        unsigned int element = NBT_TAG_LONG;
        if (tag == NBT_TAG_BYTE_ARRAY) {
            element = NBT_TAG_BYTE;
        } else if (tag == NBT_TAG_INT_ARRAY) {
            element = NBT_TAG_INT;
        }
        if (tag == NBT_TAG_LIST) {
            auto element_type = read_nbt_scalar("u8", "element_type", depth + 1);
            element = static_cast<unsigned int>(element_type.integer.value_or(0));
            field.children.push_back(move(element_type));
        }
        auto count = read_nbt_scalar("i32", "length", depth + 1);
        const int64_t length = count.integer.value_or(0);
        field.children.push_back(move(count));
        if (!stopped && (length < 0 || element > NBT_TAG_LONG_ARRAY || (element == NBT_TAG_END && length != 0))) {
            fail(StructuredDecodeStatus::Malformed, "Invalid NBT array/list length or element tag");
        }
        if (!stopped && static_cast<uint64_t>(length) > limits.entries) {
            fail(StructuredDecodeStatus::Partial, "NBT array/list inspection limit (" + to_string(limits.entries) + " entries)");
        }
        if (!stopped) {
            field.value = to_string(length) + " entries";
            for (int64_t index = 0; index < length && !stopped; ++index) {
                field.children.push_back(read_nbt_value(element, "[" + to_string(index) + "]", depth + 1));
            }
        }
    }

    bool available(size_t count) {
        if (count <= bytes.size() - position) {
            return true;
        }
        fail(StructuredDecodeStatus::Malformed, "Truncated field at payload offset " + to_string(position));
        return false;
    }

    uint64_t fixed(size_t count) {
        uint64_t value = 0;
        for (size_t index = 0; index < count; ++index) {
            value = (value << 8) | to_integer<unsigned int>(bytes[position++]);
        }
        return value;
    }

    void fail(StructuredDecodeStatus failure_status, string reason) {
        if (stopped) {
            return;
        }
        stopped = true;
        status = failure_status;
        message = move(reason);
    }

    void bind(Symbols& symbols, const string& path, const PacketField& field) {
        const auto found = enum_values.find(field.offset);
        if (found != enum_values.end() && field.type.contains("enum / ")) {
            symbols[path] = found->second;
        } else {
            symbols[path] = field.value;
        }
        for (const auto& child : field.children) {
            bind(symbols, path + "/" + child.name, child);
        }
    }

    span<const byte> bytes;
    const json& direction_types;
    const json& common_types;
    StructuredDecodeLimits limits;
    size_t nodes = 0;
    unordered_map<size_t, string> enum_values;
};

void locate_field(span<const PacketField> fields, string_view requested, const string& prefix, const PacketField*& found, bool& ambiguous) {
    for (const auto& field : fields) {
        const string path = packet_field_path(prefix, field.name);
        if (path == requested) {
            if (found) {
                ambiguous = true;
            }
            found = &field;
        }
        locate_field(field.children, requested, path, found, ambiguous);
    }
}

void format_fields(ostringstream& text, const vector<PacketField>& fields, size_t depth, const string& prefix = {}) {
    for (const auto& field : fields) {
        const string path = packet_field_path(prefix, field.name);
        text << string(depth * 2, ' ') << path << ": " << field.value << " [" << field.type << ", @" << field.offset << "+" << field.length << "]\n";
        format_fields(text, field.children, depth + 1, path);
    }
}

string_view decode_status_description(StructuredDecodeStatus status) {
    switch (status) {
        case StructuredDecodeStatus::Complete:
            return "fully decoded layout";
        case StructuredDecodeStatus::Partial:
            return "partially decoded";
        case StructuredDecodeStatus::Malformed:
            return "malformed layout";
        default:
            return "unknown layout";
    }
}

}

StructuredPacket decode_nbt_structure(span<const byte> bytes, StructuredDecodeLimits limits, bool named) {
    if (bytes.size() > limits.packet_bytes) {
        return {StructuredDecodeStatus::Partial, {}, 0, "NBT input exceeds the inspection limit"};
    }
    static const json empty = json::object();
    PacketStructureDecoder decoder(bytes, empty, empty, limits);
    Symbols symbols;
    auto root = decoder.read(named ? "nbt" : "anonymousNbt", "nbt", symbols);
    return {decoder.status, {move(root)}, decoder.position, move(decoder.message)};
}

StructuredPacket decode_packet_structure(const MinecraftPacket& packet, const PacketContext& context, StructuredDecodeLimits limits) {
    StructuredPacket result;
    if (packet.payload.size() > limits.packet_bytes) {
        result.status = StructuredDecodeStatus::Partial;
        result.message = "Payload exceeds " + to_string(limits.packet_bytes / 1024) + " KiB inspection limit";
        return result;
    }
    static const json empty = json::object();
    const json* types = &empty;
    const json* common_types = &empty;
    const json* layout = nullptr;
    string name;
    if (context.state == ProtocolState::Play) {
        const auto schema = get_play_packet_schema(context.protocol_version);
        if (supports_play_context(context) && schema) {
            const char* direction = context.direction == PacketDirection::ClientToServer ? "toServer" : "toClient";
            const auto names = get_play_packet_names(context);
            if (packet.identifier >= 0 && static_cast<size_t>(packet.identifier) < names.size()) {
                name = names[packet.identifier];
                const auto& packets = schema->at("packets").at(direction);
                const auto found = packets.find(name);
                if (found != packets.end()) {
                    layout = &*found;
                    types = &schema->at("directions").at(direction);
                    common_types = &schema->at("types");
                }
            }
        }
    } else if (get_configuration_custom_payload_identifier(context) == packet.identifier) {
        static const auto custom_payload = json::parse(R"(["container",[
            {"name":"channel","type":["pstring",{"countType":"varint"}]},
            {"name":"data","type":["buffer",{"rest":true}]}]])");
        layout = &custom_payload;
    } else if (get_protocol_definition(context.protocol_version) &&
        (context.direction == PacketDirection::ClientToServer || context.direction == PacketDirection::ServerToClient)) {
        static const auto handshake = json::parse(R"(["container",[
            {"name":"protocol_version","type":"varint"},
            {"name":"server_address","type":["pstring",{"countType":"varint"}]},
            {"name":"server_port","type":"u16"},
            {"name":"next_state","type":"varint"}]])");
        static const auto response = json::parse(R"(["container",[
            {"name":"response_json","type":["pstring",{"countType":"varint"}]}]])");
        static const auto ping = json::parse(R"(["container",[{"name":"payload","type":"i64"}]])");
        static const auto compression = json::parse(R"(["container",[{"name":"threshold","type":"varint"}]])");
        static const auto request = json::parse(R"(["container",[]])");
        const auto data = encode_minecraft_packet(packet);
        bool valid = false;
        if (context.state == ProtocolState::Handshake && context.direction == PacketDirection::ClientToServer &&
            packet.identifier == HANDSHAKE_PACKET_IDENTIFIER) {
            layout = &handshake;
            valid = data && decode_handshake_packet(*data).has_value();
        } else if (context.state == ProtocolState::Status && packet.identifier == STATUS_PING_PACKET_IDENTIFIER) {
            layout = &ping;
            valid = data && decode_status_ping_packet(*data).has_value();
        } else if (context.state == ProtocolState::Status && packet.identifier == STATUS_INFORMATION_PACKET_IDENTIFIER) {
            if (context.direction == PacketDirection::ClientToServer) {
                layout = &request;
                valid = data && decode_status_request_packet(*data).has_value();
            } else {
                layout = &response;
                valid = data && decode_status_response_packet(*data).has_value();
            }
        } else if (context.state == ProtocolState::Login && context.direction == PacketDirection::ServerToClient) {
            const auto identifiers = get_login_packet_identifiers(context);
            if (identifiers && identifiers->set_compression == packet.identifier) {
                layout = &compression;
                valid = data && decode_set_compression_packet(*data, context).has_value();
            }
        }
        if (layout && !valid) {
            result.status = StructuredDecodeStatus::Malformed;
            result.message = "Invalid non-Play packet layout";
            return result;
        }
    }
    if (!layout) {
        result.message = "No schema for this protocol/state/direction/packet";
        return result;
    }

    PacketStructureDecoder decoder(packet.payload, *types, *common_types, limits);
    Symbols symbols;
    PacketField root;
    if (name == "custom_payload") {
        root = decoder.read_custom_payload(context, *layout);
    } else {
        root = decoder.read(*layout, "packet", symbols);
    }
    result.fields = move(root.children);
    result.consumed = decoder.position;
    result.status = decoder.status;
    result.message = move(decoder.message);
    if (result.status == StructuredDecodeStatus::Complete && result.consumed != packet.payload.size()) {
        result.status = StructuredDecodeStatus::Malformed;
        result.message = "Trailing bytes after the decoded layout";
    }
    return result;
}

string describe_packet_structure(const StructuredPacket& decoded, size_t payload_size) {
    ostringstream text;
    text << "Structure: " << decode_status_description(decoded.status) << " (" << decoded.consumed << '/' << payload_size << " bytes consumed)\n";
    if (!decoded.message.empty()) {
        text << decoded.message << '\n';
    }
    text << "Ranges: @payload offset + byte count; packed fields may overlap.\n";
    format_fields(text, decoded.fields, 0);
    if (decoded.consumed < payload_size) {
        text << "Undecoded bytes: @" << decoded.consumed << '+' << payload_size - decoded.consumed << '\n';
    }
    return text.str();
}

const PacketField* find_field_in_anonymous_groups(span<const PacketField> fields, string_view name) {
    for (const auto& field : fields) {
        if (field.name == name) {
            return &field;
        }
        if (field.name != "anonymous") {
            continue;
        }
        if (const auto* nested = find_field_in_anonymous_groups(field.children, name)) {
            return nested;
        }
    }
    return nullptr;
}

string packet_field_path(string_view prefix, string_view name) {
    if (prefix.empty()) {
        return string(name);
    }
    string path(prefix);
    if (!name.starts_with('[')) {
        path += '.';
    }
    path += name;
    return path;
}

std::expected<const PacketField*, string> find_packet_field(span<const PacketField> fields, string_view path) {
    const PacketField* field = nullptr;
    bool ambiguous = false;
    locate_field(fields, path, {}, field, ambiguous);
    if (ambiguous) {
        return std::unexpected("Field path is ambiguous.");
    }
    if (!field) {
        return std::unexpected("Field path does not exist; use the exact path shown in inspection.");
    }
    return field;
}

bool same_packet_field_layout(const vector<PacketField>& before, const vector<PacketField>& after) {
    if (before.size() != after.size()) {
        return false;
    }
    for (size_t index = 0; index < before.size(); ++index) {
        const auto& original = before[index];
        const auto& edited = after[index];
        if (original.name != edited.name || original.type != edited.type) {
            return false;
        }
        if (!same_packet_field_layout(original.children, edited.children)) {
            return false;
        }
    }
    return true;
}

}
