#include "protocol/StructuredPacketDecoder.hpp"
#include "protocol/CustomPayloadSchemas.hpp"
#include "protocol/versions/v772/PlayPacketDefinitions.hpp"
#include "PlayPacketSchemaData.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <bit>
#include <charconv>
#include <iomanip>
#include <limits>
#include <sstream>
#include <unordered_map>

namespace m1tmc {

using nlohmann::json;
using std::bit_cast;
using std::byte;
using std::int32_t;
using std::int64_t;
using std::min;
using std::move;
using std::optional;
using std::ostringstream;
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

string byte_text(span<const byte> bytes, bool quoted) {
    ostringstream text;
    if (quoted) text << '"';
    for (byte item : bytes.first(min(bytes.size(), size_t{64}))) {
        const auto value = to_integer<unsigned int>(item);
        if (quoted && value >= 32 && value <= 126 && value != '"' && value != '\\') text << static_cast<char>(value);
        else if (quoted) text << "\\x" << std::hex << std::setfill('0') << std::setw(2) << value;
        else text << std::hex << std::setfill('0') << std::setw(2) << value;
    }
    if (bytes.size() > 64) text << "... (preview)";
    if (quoted) text << '"';
    return text.str();
}

bool valid_utf8(span<const byte> bytes) {
    size_t index = 0;
    while (index < bytes.size()) {
        const auto lead = to_integer<unsigned int>(bytes[index++]);
        if (lead < 128) continue;
        const size_t count = lead >= 0xc2 && lead <= 0xdf ? 1 : lead >= 0xe0 && lead <= 0xef ? 2 : lead >= 0xf0 && lead <= 0xf4 ? 3 : 0;
        if (!count || count > bytes.size() - index) return false;
        uint32_t value = lead & (0x7f >> count);
        for (size_t part = 0; part < count; ++part) {
            const auto next = to_integer<unsigned int>(bytes[index++]);
            if ((next & 0xc0) != 0x80) return false;
            value = (value << 6) | (next & 0x3f);
        }
        if (value > 0x10ffff || (value >= 0xd800 && value <= 0xdfff) || (count == 2 && value < 0x800) || (count == 3 && value < 0x10000)) return false;
    }
    return true;
}

class Decoder {
public:
    Decoder(span<const byte> bytes, const json& types, const json& common, StructuredDecodeLimits limits) : bytes(bytes), types(types), common(common), limits(limits) {}

    PacketField read(const json& definition, string name, Symbols& symbols, size_t depth = 0) {
        PacketField field;
        field.name = move(name);
        field.offset = position;
        if (stopped) return field;
        if (++nodes > limits.nodes || depth > limits.depth) {
            fail(StructuredDecodeStatus::Partial, "Inspection node/depth limit reached");
            return field;
        }
        string kind;
        const json* parameters = nullptr;
        if (definition.is_string()) kind = definition.get<string>();
        else if (definition.is_array() && definition.size() == 2 && definition[0].is_string()) {
            kind = definition[0].get<string>();
            parameters = &definition[1];
        } else {
            fail(StructuredDecodeStatus::Partial, "Unsupported schema shape");
            return field;
        }
        field.type = kind;
        if (!parameters) {
            const json* alias = types.contains(kind) ? &types.at(kind) : common.contains(kind) ? &common.at(kind) : nullptr;
            if (alias && *alias != "native") {
                auto expanded = read(*alias, field.name, symbols, depth + 1);
                expanded.type = kind + " / " + expanded.type;
                return expanded;
            }
        }
        if (kind == "container" && parameters) {
            Symbols local;
            for (const auto& [path, value] : symbols) local["../" + path] = value;
            for (const auto& child : *parameters) {
                auto value = read(child.at("type"), child.value("name", string{"anonymous"}), local, depth + 1);
                bind(local, value.name, value);
                field.children.push_back(move(value));
                if (stopped) break;
            }
        } else if (kind == "mapper" && parameters) {
            field = read(parameters->at("type"), field.name, symbols, depth + 1);
            field.type = "enum / " + field.type;
            if (field.encoding) field.encoding->choices = parameters->at("mappings").get<std::map<string, string>>();
            if (!stopped && parameters->at("mappings").contains(field.value)) {
                const auto label = parameters->at("mappings").at(field.value).get<string>();
                field.value = label + " (" + field.value + ")";
                enum_values[field.offset] = label;
            }
        } else if (kind == "switch" && parameters) {
            const auto selector = parameters->value("compareTo", string{});
            const auto found = symbols.find(selector);
            if (found == symbols.end()) fail(StructuredDecodeStatus::Partial, "Unresolved conditional field: " + selector);
            else {
                const auto& cases = parameters->at("fields");
                if (cases.contains(found->second)) field = read(cases.at(found->second), field.name, symbols, depth + 1);
                else if (parameters->contains("default")) field = read(parameters->at("default"), field.name, symbols, depth + 1);
                else fail(StructuredDecodeStatus::Partial, "Unknown conditional value: " + found->second);
            }
        } else if (kind == "option" && parameters) {
            auto present = read("bool", "present", symbols, depth + 1);
            const bool enabled = present.integer.value_or(0) != 0;
            present.encoding.reset();
            field.children.push_back(move(present));
            field.value = enabled ? "present" : "absent";
            if (!stopped && enabled) field.children.push_back(read(*parameters, "value", symbols, depth + 1));
        } else if ((kind == "array" || kind == "buffer" || kind == "pstring") && parameters) {
            optional<size_t> count;
            if (parameters->contains("countType")) {
                auto length = read(parameters->at("countType"), "length", symbols, depth + 1);
                if (!stopped && (!length.integer || *length.integer < 0)) fail(StructuredDecodeStatus::Malformed, "Negative or invalid length");
                if (!stopped) count = static_cast<size_t>(*length.integer);
                length.encoding.reset();
                field.children.push_back(move(length));
            } else if (parameters->contains("count") && parameters->at("count").is_number_unsigned()) count = parameters->at("count").get<size_t>();
            else if (parameters->contains("count") && parameters->at("count").is_number_integer() && parameters->at("count").get<int64_t>() >= 0) count = parameters->at("count").get<size_t>();
            else if (parameters->contains("count") && parameters->at("count").is_string()) {
                const auto& name = parameters->at("count").get_ref<const string&>();
                const auto found = symbols.find(name);
                if (found == symbols.end()) fail(StructuredDecodeStatus::Partial, "Unresolved dependent length: " + name);
                else {
                    size_t length = 0;
                    const auto parsed = std::from_chars(found->second.data(), found->second.data() + found->second.size(), length);
                    if (parsed.ec != std::errc{} || parsed.ptr != found->second.data() + found->second.size()) fail(StructuredDecodeStatus::Malformed, "Negative or invalid dependent length: " + name);
                    else count = length;
                }
            }
            else fail(StructuredDecodeStatus::Partial, "Unsupported dependent length");
            if (count && !stopped) {
                field.value = to_string(*count) + (kind == "array" ? " entries" : " bytes");
                if (kind == "array") {
                    if (*count > limits.entries) fail(StructuredDecodeStatus::Partial, "Array inspection limit (" + to_string(limits.entries) + " entries)");
                    else for (size_t index = 0; index < *count && !stopped; ++index) field.children.push_back(read(parameters->at("type"), "[" + to_string(index) + "]", symbols, depth + 1));
                } else if (available(*count)) {
                    const auto data = bytes.subspan(position, *count);
                    if (kind == "pstring" && !valid_utf8(data)) fail(StructuredDecodeStatus::Malformed, "Invalid UTF-8 string");
                    else {
                        field.value = byte_text(data, kind == "pstring");
                        position += *count;
                        if (kind == "pstring" && parameters->value("countType", string{}) == "varint") field.encoding = PacketFieldEncoding{"string", field.offset, position - field.offset, 0, 0, {}};
                    }
                }
            }
        } else if (kind == "bitflags" && parameters) {
            auto raw = read(parameters->at("type"), "raw", symbols, depth + 1);
            field.integer = raw.integer;
            field.encoding = raw.encoding;
            field.value = raw.value;
            const auto start = raw.offset;
            const auto length = raw.length;
            field.children.push_back(move(raw));
            const auto& flags = parameters->at("flags");
            if (!stopped && flags.is_array() && flags.size() <= length * 8) {
                for (size_t index = 0; index < flags.size(); ++index) {
                    if (++nodes > limits.nodes) { fail(StructuredDecodeStatus::Partial, "Inspection node limit reached"); break; }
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
            } else if (!stopped) fail(StructuredDecodeStatus::Partial, "Unsupported flag mapping");
        } else if (kind == "bitfield" && parameters) {
            size_t total = 0;
            for (const auto& part : *parameters) total += part.at("size").get<size_t>();
            if (total > 64 || total == 0 || total % 8) fail(StructuredDecodeStatus::Partial, "Unsupported packed bitfield width");
            else if (available(total / 8)) {
                const auto raw = fixed(total / 8);
                size_t remaining = total;
                for (const auto& part : *parameters) {
                    if (++nodes > limits.nodes) { fail(StructuredDecodeStatus::Partial, "Inspection node limit reached"); break; }
                    const auto size = part.at("size").get<size_t>();
                    if (!size || size > remaining) { fail(StructuredDecodeStatus::Partial, "Invalid packed field schema"); break; }
                    remaining -= size;
                    const auto mask = size == 64 ? ~uint64_t{0} : (uint64_t{1} << size) - 1;
                    const auto value = (raw >> remaining) & mask;
                    const auto extended = size < 64 && part.value("signed", false) && (value & (uint64_t{1} << (size - 1))) ? value | ~mask : value;
                    PacketField child;
                    child.name = part.at("name").get<string>();
                    child.type = string(part.value("signed", false) ? "signed " : "unsigned ") + to_string(size) + " bits, lsb=" + to_string(remaining);
                    child.offset = field.offset + (total - remaining - size) / 8;
                    child.length = (total - remaining + 7) / 8 - (total - remaining - size) / 8;
                    child.integer = bit_cast<int64_t>(extended);
                    child.value = part.value("signed", false) ? to_string(*child.integer) : to_string(value);
                    child.encoding = PacketFieldEncoding{part.value("signed", false) ? "packed_i" : "packed_u", field.offset, total / 8, size, remaining, {}};
                    field.children.push_back(move(child));
                }
            }
        } else if (kind == "anonymousNbt" || kind == "anonOptionalNbt") {
            field = nbt_tag(field.name, false, depth + 1);
            if (!stopped && kind == "anonOptionalNbt" && field.integer == 0) field.value = "absent";
        } else if (kind == "varint" || kind == "varlong") {
            const size_t maximum = kind == "varint" ? 5 : 10;
            uint64_t result = 0;
            for (size_t index = 0; index < maximum; ++index) {
                if (!available(1)) break;
                const auto part = to_integer<unsigned int>(bytes[position++]);
                if (index == maximum - 1 && ((part & 0x80) || (part & 0x7f) > (maximum == 5 ? 15U : 1U))) { fail(StructuredDecodeStatus::Malformed, "Variable integer overflow"); break; }
                result |= static_cast<uint64_t>(part & 0x7f) << (index * 7);
                if (!(part & 0x80)) {
                    field.integer = maximum == 5 ? static_cast<int64_t>(bit_cast<int32_t>(static_cast<uint32_t>(result))) : bit_cast<int64_t>(result);
                    field.value = to_string(*field.integer);
                    break;
                }
            }
        } else if (kind == "UUID") {
            if (available(16)) {
                const auto raw = byte_text(bytes.subspan(position, 16), false);
                field.value = raw.substr(0, 8) + "-" + raw.substr(8, 4) + "-" + raw.substr(12, 4) + "-" + raw.substr(16, 4) + "-" + raw.substr(20);
                position += 16;
            }
        } else if (kind == "restBuffer") {
            field.value = to_string(bytes.size() - position) + " opaque bytes: " + byte_text(bytes.subspan(position), false);
            position = bytes.size();
            status = StructuredDecodeStatus::Partial;
            message = "Opaque payload content has no channel-specific decoder";
        } else if (kind == "void") field.value = "no bytes";
        else {
            const size_t width = kind == "bool" || kind == "i8" || kind == "u8" ? 1 : kind == "i16" || kind == "u16" ? 2 : kind == "i32" || kind == "u32" || kind == "f32" ? 4 : kind == "i64" || kind == "u64" || kind == "f64" ? 8 : 0;
            if (!width) fail(StructuredDecodeStatus::Partial, "Unsupported field type: " + kind);
            else if (available(width)) {
                const auto value = fixed(width);
                if (kind == "bool") {
                    if (value > 1) fail(StructuredDecodeStatus::Malformed, "Invalid boolean byte");
                    else { field.integer = value; field.value = value ? "true" : "false"; }
                } else if (kind.front() == 'f') {
                    ostringstream text;
                    text << std::setprecision(std::numeric_limits<double>::max_digits10);
                    if (width == 4) text << bit_cast<float>(static_cast<uint32_t>(value));
                    else text << bit_cast<double>(value);
                    field.value = text.str();
                } else {
                    const auto extended = kind.front() == 'i' && width < 8 && (value & (uint64_t{1} << (width * 8 - 1))) ? value | (~uint64_t{0} << (width * 8)) : value;
                    field.integer = bit_cast<int64_t>(extended);
                    field.value = kind.front() == 'i' ? to_string(*field.integer) : to_string(value);
                }
            }
        }
        field.length = position - field.offset;
        if (!stopped && (kind == "varint" || kind == "varlong" || kind == "bool" || kind == "UUID" || kind == "f32" || kind == "f64" || kind == "i8" || kind == "i16" || kind == "i32" || kind == "i64" || kind == "u8" || kind == "u16" || kind == "u32" || kind == "u64")) field.encoding = PacketFieldEncoding{kind, field.offset, field.length, 0, 0, {}};
        return field;
    }

    PacketField read_custom_payload(const PacketContext& context) {
        PacketField root;
        root.name = "packet";
        root.type = "container";
        Symbols symbols;
        auto channel = read("string", "channel", symbols, 1);
        optional<string_view> definition;
        if (!stopped) {
            const auto length = static_cast<size_t>(*channel.children.front().integer);
            const auto data = bytes.subspan(position - length, length);
            const string name(reinterpret_cast<const char*>(data.data()), data.size());
            definition = find_custom_payload_schema(context, name);
        }
        channel.encoding.reset();
        root.children.push_back(move(channel));
        if (!stopped) {
            if (definition) {
                root.children.push_back(read(json::parse(*definition), "data", symbols, 1));
                if (!stopped) message = "Custom Payload channel decoder applied";
            } else root.children.push_back(read("restBuffer", "data", symbols, 1));
        }
        root.length = position;
        return root;
    }

    size_t position = 0;
    bool stopped = false;
    StructuredDecodeStatus status = StructuredDecodeStatus::Complete;
    string message;

private:
    bool nbt_budget(size_t depth) {
        if (stopped) return false;
        if (++nodes > limits.nodes || depth > limits.depth) {
            fail(StructuredDecodeStatus::Partial, "NBT inspection node/depth limit reached");
            return false;
        }
        return true;
    }

    PacketField nbt_scalar(string_view kind, string name, size_t depth) {
        Symbols symbols;
        auto result = read(string(kind), move(name), symbols, depth);
        result.encoding.reset();
        return result;
    }

    PacketField nbt_string(string name, size_t depth, bool editable = false) {
        PacketField result;
        result.name = move(name);
        result.type = "NBT string (modified UTF-8)";
        result.offset = position;
        if (!nbt_budget(depth)) return result;
        const auto length = nbt_scalar("u16", "length", depth + 1);
        if (!stopped && available(static_cast<size_t>(*length.integer))) {
            const auto end = position + static_cast<size_t>(*length.integer);
            ostringstream text;
            text << '"';
            size_t characters = 0;
            while (position < end && !stopped) {
                const auto lead = to_integer<unsigned int>(bytes[position++]);
                uint32_t value = lead;
                const size_t extra = lead < 128 ? 0 : (lead & 0xe0) == 0xc0 ? 1 : (lead & 0xf0) == 0xe0 ? 2 : 3;
                if (extra == 3 || extra > end - position) { fail(StructuredDecodeStatus::Malformed, "Invalid NBT modified UTF-8"); break; }
                if (extra) value = lead & (extra == 1 ? 0x1f : 0x0f);
                for (size_t index = 0; index < extra; ++index) {
                    const auto next = to_integer<unsigned int>(bytes[position++]);
                    if ((next & 0xc0) != 0x80) { fail(StructuredDecodeStatus::Malformed, "Invalid NBT modified UTF-8 continuation"); break; }
                    value = (value << 6) | (next & 0x3f);
                }
                if (stopped) break;
                if (characters++ >= 64) continue;
                if (value >= 32 && value <= 126 && value != '"' && value != '\\') text << static_cast<char>(value);
                else text << "\\u" << std::hex << std::setfill('0') << std::setw(4) << value;
            }
            if (characters > 64) text << "... (preview)";
            text << '"';
            result.value = text.str();
        }
        result.length = position - result.offset;
        if (!stopped && editable) result.encoding = PacketFieldEncoding{"nbt_string", result.offset, result.length, 0, 0, {}};
        return result;
    }

    PacketField nbt_tag(string name, bool named, size_t depth) {
        PacketField result;
        result.name = move(name);
        result.type = named ? "NBT named tag" : "NBT anonymous tag";
        result.offset = position;
        if (!nbt_budget(depth)) return result;
        auto tag = nbt_scalar("u8", "tag", depth + 1);
        const auto kind = tag.integer.value_or(0);
        result.children.push_back(move(tag));
        if (!stopped && kind > 12) fail(StructuredDecodeStatus::Malformed, "Unknown NBT tag ID");
        if (!stopped && named && kind) result.children.push_back(nbt_string("name", depth + 1));
        if (!stopped) result.children.push_back(nbt_value(static_cast<unsigned int>(kind), "value", depth + 1));
        result.integer = kind;
        result.length = position - result.offset;
        return result;
    }

    PacketField nbt_value(unsigned int tag, string name, size_t depth) {
        PacketField result;
        result.name = move(name);
        result.offset = position;
        static constexpr string_view labels[]{"End", "Byte", "Short", "Int", "Long", "Float", "Double", "ByteArray", "String", "List", "Compound", "IntArray", "LongArray"};
        result.type = "NBT " + string(tag <= 12 ? labels[tag] : "invalid");
        if (!nbt_budget(depth)) return result;
        if (tag == 0) result.value = "end";
        else if (tag <= 6) {
            static constexpr string_view kinds[]{"void", "i8", "i16", "i32", "i64", "f32", "f64"};
            auto value = nbt_scalar(kinds[tag], result.name, depth + 1);
            value.type = result.type;
            if (!stopped) value.encoding = PacketFieldEncoding{string(kinds[tag]), value.offset, value.length, 0, 0, {}};
            return value;
        } else if (tag == 8) return nbt_string(result.name, depth + 1, true);
        else if (tag == 10) {
            size_t entries = 0;
            while (!stopped) {
                if (!available(1)) break;
                if (entries >= limits.entries && bytes[position] != byte{0}) { fail(StructuredDecodeStatus::Partial, "NBT compound inspection limit (" + to_string(limits.entries) + " entries)"); break; }
                const bool end = bytes[position] == byte{0};
                result.children.push_back(nbt_tag(end ? "end" : "[" + to_string(entries) + "]", true, depth + 1));
                if (end) break;
                ++entries;
            }
            result.value = to_string(entries) + " entries";
        } else if (tag == 7 || tag == 9 || tag == 11 || tag == 12) {
            unsigned int element = tag == 7 ? 1 : tag == 11 ? 3 : 4;
            if (tag == 9) {
                auto type = nbt_scalar("u8", "element_type", depth + 1);
                element = static_cast<unsigned int>(type.integer.value_or(0));
                result.children.push_back(move(type));
            }
            auto count = nbt_scalar("i32", "length", depth + 1);
            const auto length = count.integer.value_or(0);
            result.children.push_back(move(count));
            if (!stopped && (length < 0 || element > 12 || (element == 0 && length != 0))) fail(StructuredDecodeStatus::Malformed, "Invalid NBT array/list length or element tag");
            if (!stopped && static_cast<uint64_t>(length) > limits.entries) fail(StructuredDecodeStatus::Partial, "NBT array/list inspection limit (" + to_string(limits.entries) + " entries)");
            if (!stopped) {
                result.value = to_string(length) + " entries";
                for (int64_t index = 0; index < length && !stopped; ++index) result.children.push_back(nbt_value(element, "[" + to_string(index) + "]", depth + 1));
            }
        } else fail(StructuredDecodeStatus::Malformed, "Unknown NBT tag ID");
        result.length = position - result.offset;
        return result;
    }

    bool available(size_t count) {
        if (count <= bytes.size() - position) return true;
        fail(StructuredDecodeStatus::Malformed, "Truncated field at payload offset " + to_string(position));
        return false;
    }

    uint64_t fixed(size_t count) {
        uint64_t value = 0;
        for (size_t index = 0; index < count; ++index) value = (value << 8) | to_integer<unsigned int>(bytes[position++]);
        return value;
    }

    void fail(StructuredDecodeStatus value, string reason) {
        if (stopped) return;
        stopped = true;
        status = value;
        message = move(reason);
    }

    void bind(Symbols& symbols, const string& path, const PacketField& field) {
        const auto found = enum_values.find(field.offset);
        symbols[path] = found != enum_values.end() && field.type.find("enum / ") != string::npos ? found->second : field.value;
        for (const auto& child : field.children) bind(symbols, path + "/" + child.name, child);
    }

    span<const byte> bytes;
    const json& types;
    const json& common;
    StructuredDecodeLimits limits;
    size_t nodes = 0;
    unordered_map<size_t, string> enum_values;
};

void format_fields(ostringstream& text, const vector<PacketField>& fields, size_t depth, const string& prefix = {}) {
    for (const auto& field : fields) {
        const string path = prefix.empty() ? field.name : prefix + (field.name.starts_with('[') ? "" : ".") + field.name;
        text << string(depth * 2, ' ') << path << ": " << field.value << " [" << field.type << ", @" << field.offset << "+" << field.length << "]\n";
        format_fields(text, field.children, depth + 1, path);
    }
}

}

StructuredPacket decode_packet_structure(const MinecraftPacket& packet, const PacketContext& context, StructuredDecodeLimits limits) {
    StructuredPacket result;
    if (!v772::supports_play_context(context)) { result.message = "No schema for this protocol/state/direction"; return result; }
    const auto names = context.direction == PacketDirection::ClientToServer ? span<const string_view>(v772::SERVERBOUND_PLAY_PACKET_NAMES) : span<const string_view>(v772::CLIENTBOUND_PLAY_PACKET_NAMES);
    if (packet.identifier < 0 || static_cast<size_t>(packet.identifier) >= names.size()) { result.message = "Unknown packet ID"; return result; }
    static const json schema = json::parse(PLAY_PACKET_SCHEMA);
    const auto& types = schema.at("directions").at(context.direction == PacketDirection::ClientToServer ? "toServer" : "toClient");
    const auto& packets = schema.at("packets").at(context.direction == PacketDirection::ClientToServer ? "toServer" : "toClient");
    const string name(names[packet.identifier]);
    if (!packets.contains(name)) { result.message = "No packet schema"; return result; }
    if (packet.payload.size() > limits.packet_bytes) { result.status = StructuredDecodeStatus::Partial; result.message = "Payload exceeds " + to_string(limits.packet_bytes / 1024) + " KiB inspection limit"; return result; }
    Decoder decoder(packet.payload, types, schema.at("types"), limits);
    Symbols symbols;
    auto root = name == "custom_payload" ? decoder.read_custom_payload(context) : decoder.read(packets.at(name), "packet", symbols);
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
    const char* status = decoded.status == StructuredDecodeStatus::Complete ? "fully decoded layout" : decoded.status == StructuredDecodeStatus::Partial ? "partially decoded" : decoded.status == StructuredDecodeStatus::Malformed ? "malformed layout" : "unknown layout";
    text << "Structure: " << status << " (" << decoded.consumed << '/' << payload_size << " bytes consumed)\n";
    if (!decoded.message.empty()) text << decoded.message << '\n';
    text << "Ranges: @payload offset + byte count; packed fields may overlap.\n";
    format_fields(text, decoded.fields, 0);
    if (decoded.consumed < payload_size) text << "Undecoded bytes: @" << decoded.consumed << '+' << payload_size - decoded.consumed << '\n';
    return text.str();
}

}
