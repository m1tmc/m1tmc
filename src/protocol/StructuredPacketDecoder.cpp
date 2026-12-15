// SPDX-License-Identifier: MPL-2.0

#include "protocol/StructuredPacketDecoder.hpp"

#include "codec/Binary.hpp"
#include "codec/MinecraftCompression.hpp"
#include "codec/Utf8.hpp"
#include "codec/VarInt.hpp"
#include "protocol/PacketDecoderLayout.hpp"

#include "protocol/CustomPayloadSchemas.hpp"
#include "protocol/HandshakePacketDecoder.hpp"
#include "protocol/MinecraftPacketEncoder.hpp"
#include "protocol/NbtDocument.hpp"
#include "protocol/ProtocolVersion.hpp"
#include "protocol/WorldPacketReader.hpp"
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
using namespace packet_decoder_layout;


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

class PacketStructureDecoder {
public:
    PacketStructureDecoder(span<const byte> bytes, const json& direction_types, const json& common_types, StructuredDecodeLimits limits)
        : bytes(bytes), direction_types(direction_types), common_types(common_types), limits(limits) {}

    PacketField read(const json& definition, string name, Symbols& symbols, size_t depth = 0) {
        PacketField field;
        field.name = std::move(name);
        field.offset = position;

        if (stopped) {
            return field;
        }

        ++nodes;

        if (nodes > limits.nodes || depth > limits.depth) {
            fail(StructuredDecodeStatus::Partial, "Inspection node/depth limit reached");
            return field;
        }

        const auto [type_name, parameters] = decoder_type(definition);

        if (!type_name) {
            fail(StructuredDecodeStatus::Partial, "Unsupported schema shape");
            return field;
        }

        const auto& kind = *type_name;
        field.type = kind;

        const json* alias = decoder_alias(kind, direction_types, common_types);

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
        } else if (kind == "count" && parameters) {
            field = read(parameters->at("type"), field.name, symbols, depth + 1);
            if (!stopped && (!field.integer || *field.integer < 0)) {
                fail(StructuredDecodeStatus::Malformed, "Invalid count for " + parameters->at("countFor").get<string>());
            }
            field.read_encoding = std::move(field.encoding);
            field.encoding.reset();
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
            read_compressed_nbt(field, symbols, depth);
        } else if (kind == "varint" || kind == "varlong") {
            read_variable_integer(field, kind);
        } else if (kind == "UUID") {
            read_uuid(field);
        } else if (kind == "lpVec3") {
            read_packed_vector(field, symbols, depth);
        } else if (kind == "entityDelta") {
            read_entity_delta(field, symbols, depth);
        } else if (kind == "bulkChunkData") {
            read_bulk_columns(field, symbols, depth);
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

        channel.read_encoding = std::move(channel.encoding);
        channel.encoding.reset();
        root.children.push_back(std::move(channel));

        if (!stopped) {
            if (const auto* parameters = custom_payload_length_parameters(packet_definition, direction_types, common_types)) {
                PacketField length;
                length.name = "data_length";
                length.offset = position;
                const auto count = read_count(length, *parameters, symbols, 1);
                length.length = position - length.offset;
                root.children.push_back(std::move(length));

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

            field.children.push_back(std::move(child));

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
            const auto parsed = from_chars(selected.data(), selected.data() + selected.size(), number);

            if (parsed.ec != errc{} || parsed.ptr != selected.data() + selected.size()) {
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
            fail(StructuredDecodeStatus::Partial, "Unknown conditional value for " + selector);
        }
    }

    void read_option(PacketField& field, const json& definition, Symbols& symbols, size_t depth) {
        auto present = read("bool", "present", symbols, depth + 1);
        const bool enabled = present.integer.value_or(0) != 0;
        present.read_encoding = std::move(present.encoding);
        present.encoding.reset();
        field.children.push_back(std::move(present));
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
                field.children.push_back(std::move(end));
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
                if (
                    entry.children.empty() ||
                    entry.children.front().offset != start ||
                    entry.children.front().length != 1 ||
                    !entry.children.front().encoding
                ) {
                    fail(StructuredDecodeStatus::Partial, "Unsupported equipment array entry");
                } else {
                    auto& slot = entry.children.front();
                    slot.type = "unsigned 7 bits, lsb=0";
                    slot.integer = header & 0x7f;
                    slot.value = to_string(*slot.integer);
                    slot.encoding->kind = "packed_u";
                    slot.encoding->bits = 7;
                }
            }

            field.children.push_back(std::move(entry));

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

            length.read_encoding = std::move(length.encoding);
            length.encoding.reset();
            field.children.push_back(std::move(length));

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

        const auto length = dependent_length(count.get_ref<const string&>(), symbols);
        if (!length || !parameters.contains("emptyMask")) {
            return length;
        }

        const auto empty = dependent_length(parameters.at("emptyMask").get_ref<const string&>(), symbols);
        if (!empty) {
            return {};
        }

        if ((*length | *empty) > world_packet::legacy_light_mask || (*length & *empty) != 0) {
            fail(StructuredDecodeStatus::Malformed, "Invalid or overlapping light masks");
            return {};
        }
        return static_cast<size_t>(std::popcount(*length));
    }

    optional<size_t> dependent_length(const string& name, const Symbols& symbols) {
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

    void read_bulk_columns(PacketField& field, Symbols& symbols, size_t depth) {
        const auto count = dependent_length("meta/length", symbols);
        if (!count) {
            return;
        }
        if (*count > world_packet::maximum_bulk_chunks) {
            fail(StructuredDecodeStatus::Partial, "Bulk chunk inspection limit reached");
            return;
        }

        const bool skylight = symbols.at("skyLightSent") == "true";
        field.value = to_string(*count) + " columns";
        for (size_t index = 0; index < *count && !stopped; ++index) {
            const auto name = "[" + to_string(index) + "]";
            const auto mask = dependent_length("meta/" + name + "/bitMap", symbols);
            if (!mask) {
                return;
            }

            const auto size = world_packet::chunk_array_size(static_cast<std::uint16_t>(*mask), 0, true, false, skylight);
            const auto layout = json::array({"buffer", {{"count", size}}});
            field.children.push_back(read(layout, name, symbols, depth + 1));
        }
    }

    void read_sized_field(PacketField& field, string_view kind, const json& parameters, Symbols& symbols, size_t depth) {
        const bool remaining_bytes = kind == "buffer" && parameters.value("rest", false);
        const auto count = remaining_bytes ? optional<size_t>{bytes.size() - position} : read_count(field, parameters, symbols, depth);

        if (!count || stopped) {
            return;
        }

        if (parameters.contains("size") && *count != parameters.at("size").get<size_t>()) {
            fail(StructuredDecodeStatus::Malformed, "Unexpected buffer length");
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

            if (!stopped && parameters.contains("byteLength")) {
                const auto expected = dependent_length(parameters.at("byteLength").get_ref<const string&>(), symbols);
                if (expected && position - field.offset != *expected) {
                    fail(StructuredDecodeStatus::Malformed, "Array byte length disagrees with its contents");
                }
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

        if (kind == "buffer") {
            field.read_encoding = PacketFieldEncoding{"buffer", position - *count, *count, 0, 0, {}};
        } else if (parameters.contains("countType") && parameters.at("countType") == "varint") {
            field.encoding = PacketFieldEncoding{"string", field.offset, position - field.offset, 0, 0, {}};
        } else {
            field.read_encoding = PacketFieldEncoding{"utf8", position - *count, *count, 0, 0, {}};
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
            field.children.push_back(std::move(tag));
            return;
        }

        const auto wire_tag = *tag.integer;
        tag.name = "wireTag";
        tag.read_encoding = std::move(tag.encoding);
        tag.encoding.reset();
        field.children.push_back(std::move(tag));

        if (!set || wire_tag == 0) {
            const auto& branch = parameters.at(set ? "base" : "otherwise");
            field.value = set ? "registry tag" : "inline value";
            field.children.push_back(read(branch.at("type"), branch.at("name").get<string>(), symbols, depth + 1));
            return;
        }

        const auto count = static_cast<size_t>(wire_tag - 1);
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

                entries.children.push_back(std::move(entry));
            }
        }

        entries.length = position - entries.offset;
        field.children.push_back(std::move(entries));
    }

    void read_bitflags(PacketField& field, const json& parameters, Symbols& symbols, size_t depth) {
        auto raw = read(parameters.at("type"), "raw", symbols, depth + 1);
        field.integer = raw.integer;
        field.encoding = raw.encoding;
        field.value = raw.value;
        const size_t start = raw.offset;
        const size_t length = raw.length;
        field.children.push_back(std::move(raw));
        const auto& flags = parameters.at("flags");

        if (stopped) {
            return;
        }

        if (!field.integer || !flags.is_array() || flags.size() > length * 8) {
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
            field.children.push_back(std::move(flag));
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
            if (signed_value || value <= numeric_limits<int64_t>::max()) {
                child.integer = bit_cast<int64_t>(extended);
            }
            child.value = signed_value ? to_string(*child.integer) : to_string(value);
            child.encoding = PacketFieldEncoding{signed_value ? "packed_i" : "packed_u", field.offset, total_bits / 8, bits, remaining_bits, {}};

            if (part.contains("mappings")) {
                child.encoding->choices = part.at("mappings").get<map<string, string>>();
            }

            field.children.push_back(std::move(child));
        }
    }

    void read_variable_integer(PacketField& field, string_view kind) {
        if (kind == "varint") {
            read_variable_result(field, decode_varint(bytes.subspan(position)), 5);
        } else {
            read_variable_result(field, decode_varlong(bytes.subspan(position)), 10);
        }
    }

    void read_variable_result(PacketField& field, const auto& decoded, size_t maximum_bytes) {
        if (!decoded) {
            position += maximum_bytes;
            fail(StructuredDecodeStatus::Malformed, "Variable integer overflow");
        } else if (!*decoded) {
            position = bytes.size();
            fail(StructuredDecodeStatus::Malformed, "Truncated field at payload offset " + to_string(position));
        } else {
            position += (*decoded)->encoded_byte_count;
            field.integer = (*decoded)->value;
            field.value = to_string(*field.integer);
        }
    }

    void read_entity_delta(PacketField& field, Symbols& symbols, size_t depth) {
        auto properties = read("varint", "properties", symbols, depth + 1);

        if (stopped || !properties.integer) {
            return;
        }

        const auto steps = static_cast<uint32_t>(*properties.integer) >> 1;
        field.children.push_back(std::move(properties));
        field.children.push_back(read(entity_delta_branch(steps), steps == 0 ? "linear" : "steps", symbols, depth + 1));
        field.value = steps == 0 ? "Linear delta" : to_string(steps) + " delta steps";
    }

    void read_packed_vector(PacketField& field, Symbols& symbols, size_t depth) {
        if (!available(1)) {
            return;
        }

        const uint64_t first = fixed(1);

        if (first == 0) {
            field.value = "0 / 0 / 0";
            field.vector_value = std::array{0.0, 0.0, 0.0};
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

        auto& vector = field.vector_value.emplace();

        for (unsigned axis = 0; axis < vector.size(); ++axis) {
            if (axis != 0) {
                text << " / ";
            }

            const auto quantized = min((packed >> (3 + 15 * axis)) & 32767, uint64_t{32766});
            vector[axis] = (static_cast<double>(quantized) * 2 / 32766 - 1) * static_cast<double>(scale);
            text << vector[axis];
        }

        field.value = text.str();
    }

    void read_uuid(PacketField& field) {
        if (!available(16)) {
            return;
        }

        field.value = uuid_text(bytes.subspan(position).first<16>());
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
        if (signed_value || value <= numeric_limits<int64_t>::max()) {
            field.integer = bit_cast<int64_t>(extended);
        }
        field.value = signed_value ? to_string(*field.integer) : to_string(value);
    }

    void read_compressed_nbt(PacketField& field, Symbols& symbols, size_t depth) {
        auto prefix = read("i16", "compressedLength", symbols, depth + 1);
        const auto length = prefix.integer;
        prefix.read_encoding = std::move(prefix.encoding);
        prefix.encoding.reset();
        field.children.push_back(std::move(prefix));

        if (stopped) {
            return;
        }
        if (length == -1) {
            field.value = "absent";
            return;
        }
        if (!length || *length <= 0) {
            fail(StructuredDecodeStatus::Malformed, "Invalid compressed NBT length");
            return;
        }

        const auto count = static_cast<size_t>(*length);
        if (!available(count)) {
            return;
        }

        const auto compressed = bytes.subspan(position, count);
        field.read_encoding = PacketFieldEncoding{"buffer", position, count, 0, 0, {}};
        position += count;
        field.value = to_string(count) + " compressed NBT bytes";

        const auto remaining = min(limits.packet_bytes, detail::MAXIMUM_DOCUMENT_PAYLOAD_BYTES) - inflated_bytes;
        if (remaining == 0) {
            fail(StructuredDecodeStatus::Partial, "Compressed NBT inspection limit reached");
            return;
        }

        const auto data = decompress_gzip_payload(compressed, remaining);
        if (!data) {
            if (data.error() == MinecraftCompressionError::PacketTooLarge) {
                fail(StructuredDecodeStatus::Partial, "Compressed NBT inspection limit reached");
            } else {
                fail(StructuredDecodeStatus::Malformed, "Invalid compressed NBT stream");
            }
            return;
        }

        inflated_bytes += data->size();
        auto inner_limits = limits;
        inner_limits.nodes -= nodes;
        PacketStructureDecoder inner(*data, direction_types, common_types, inner_limits);
        const auto root = inner.read_nbt_tag("nbt", true, depth + 1);
        nodes += inner.nodes;

        if (inner.stopped) {
            fail(inner.status, "Compressed NBT. " + inner.message);
        } else if (inner.position != data->size() || root.integer != NBT_TAG_COMPOUND) {
            fail(StructuredDecodeStatus::Malformed, "Expected one complete named NBT compound");
        } else {
            field.value += ", " + to_string(data->size()) + " decoded bytes, " + root.children.back().value;
        }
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
        auto result = read(string(kind), std::move(name), symbols, depth);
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
        field.name = std::move(name);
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
        field.name = std::move(name);
        field.type = named ? "NBT named tag" : "NBT anonymous tag";
        field.offset = position;

        if (!nbt_budget(depth)) {
            return field;
        }

        auto tag = read_nbt_scalar("u8", "tag", depth + 1);
        const int64_t kind = tag.integer.value_or(0);
        field.children.push_back(std::move(tag));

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
            "End",
            "Byte",
            "Short",
            "Int",
            "Long",
            "Float",
            "Double",
            "ByteArray",
            "String",
            "List",
            "Compound",
            "IntArray",
            "LongArray"
        };
        static constexpr string_view scalar_kinds[]{"void", "i8", "i16", "i32", "i64", "f32", "f64"};

        PacketField field;
        field.name = std::move(name);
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
            field.children.push_back(std::move(element_type));
        }

        auto count = read_nbt_scalar("i32", "length", depth + 1);
        const int64_t length = count.integer.value_or(0);
        field.children.push_back(std::move(count));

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
        const auto value = fixed_bits(bytes.subspan(position, count));
        position += count;

        return value;
    }

    void fail(StructuredDecodeStatus failure_status, string reason) {
        if (stopped) {
            return;
        }

        stopped = true;
        status = failure_status;
        message = std::move(reason);
    }

    void bind(Symbols& symbols, const string& path, const PacketField& field) {
        const auto found = enum_values.find(field.offset);

        if (found != enum_values.end() && field.type.contains("enum / ")) {
            symbols[path] = found->second;
        } else if (field.encoding && field.encoding->kind == "string" && !field.children.empty() && field.children.front().integer) {
            const auto length = static_cast<size_t>(*field.children.front().integer);
            const auto raw = bytes.subspan(field.offset + field.length - length, length);
            symbols[path] = string(reinterpret_cast<const char*>(raw.data()), raw.size());
        } else {
            symbols[path] = field.value;
        }

        for (const auto& child : field.children) {
            bind(symbols, path + "/" + child.name, child);
        }

        if (field.type == "option" && field.children.size() == 2) {
            symbols[path] = symbols.at(path + "/value");
        }
    }

    span<const byte> bytes;
    const json& direction_types;
    const json& common_types;
    StructuredDecodeLimits limits;
    size_t nodes = 0;
    size_t inflated_bytes = 0;
    unordered_map<size_t, string> enum_values;
};

bool valid_early_packet(const DecoderLayout& layout, const MinecraftPacket& packet, const PacketContext& context) {
    if (layout.early == EarlyPacket::None) {
        return true;
    }

    const auto data = encode_minecraft_packet(packet);

    if (!data) {
        return false;
    }

    switch (layout.early) {
        case EarlyPacket::Handshake:
            return decode_handshake_packet(*data).has_value();
        case EarlyPacket::Ping:
            return decode_status_ping_packet(*data).has_value();
        case EarlyPacket::Request:
            return decode_status_request_packet(*data).has_value();
        case EarlyPacket::Response:
            return decode_status_response_packet(*data).has_value();
        case EarlyPacket::Compression:
            return decode_set_compression_packet(*data, context).has_value();
        default:
            return false;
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

    return {decoder.status, {std::move(root)}, decoder.position, std::move(decoder.message)};
}

StructuredPacket decode_packet_structure(const MinecraftPacket& packet, const PacketContext& context, StructuredDecodeLimits limits) {
    StructuredPacket result;

    if (packet.payload.size() > limits.packet_bytes) {
        result.status = StructuredDecodeStatus::Partial;
        result.message = "Payload exceeds " + to_string(limits.packet_bytes / 1024) + " KiB inspection limit";

        return result;
    }

    const auto layout = find_packet_decoder_layout(packet.identifier, context);

    if (!layout.definition) {
        result.message = "No schema for this protocol/state/direction/packet";

        return result;
    }

    if (!valid_early_packet(layout, packet, context)) {
        result.status = StructuredDecodeStatus::Malformed;
        result.message = "Invalid non-Play packet layout";

        return result;
    }

    PacketStructureDecoder decoder(packet.payload, layout.types, layout.common_types, limits);
    Symbols symbols;
    PacketField root;

    if (layout.custom_payload) {
        root = decoder.read_custom_payload(context, *layout.definition);
    } else {
        root = decoder.read(*layout.definition, "packet", symbols);
    }

    result.fields = std::move(root.children);
    result.consumed = decoder.position;
    result.status = decoder.status;
    result.message = std::move(decoder.message);

    if (result.status == StructuredDecodeStatus::Complete && result.consumed != packet.payload.size()) {
        result.status = StructuredDecodeStatus::Malformed;
        result.message = "Trailing bytes after the decoded layout";
    }

    return result;
}

}
