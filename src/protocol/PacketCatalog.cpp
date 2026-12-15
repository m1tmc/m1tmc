// SPDX-License-Identifier: MPL-2.0

#include "protocol/PacketCatalog.hpp"

#include "protocol/HandshakePacket.hpp"
#include "protocol/HandshakePacketEncoder.hpp"
#include "protocol/MinecraftPacketDecoder.hpp"
#include "protocol/PacketDecoderLayout.hpp"
#include "protocol/PacketValidation.hpp"
#include "protocol/ProtocolVersion.hpp"
#include "protocol/StructuredPacketDecoder.hpp"
#include "protocol/status/StatusPacketDecoder.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstddef>
#include <map>
#include <utility>

namespace m1tmc {

using nlohmann::json;
using std::byte;
using std::expected;
using std::int32_t;
using std::map;
using std::size_t;
using std::string;
using std::string_view;
using std::unexpected;
using std::vector;

namespace {

constexpr size_t MAXIMUM_SCHEMA_LINES = 256;
constexpr size_t MAXIMUM_SCHEMA_DEPTH = 16;
constexpr size_t MAXIMUM_TEMPLATE_NODES = 512;
constexpr size_t MAXIMUM_TEMPLATE_BYTES = 65536;

class CatalogSchema {
public:
    const json* definition = nullptr;
    vector<string> lines;
    vector<byte> payload;

    explicit CatalogSchema(const PacketCatalogEntry& entry) {
        schema = packet_decoder_layout::play_schema(entry.context.protocol_version);

        if (!schema || !is_play_packet(entry.identifier, entry.name, entry.context)) {
            return;
        }

        const char* direction = entry.context.direction == PacketDirection::ClientToServer ? "toServer" : "toClient";
        types = &schema->at("directions").at(direction);
        const auto& packets = schema->at("packets").at(direction);
        const auto found = packets.find(entry.name);

        if (found != packets.end()) {
            definition = &*found;
        }
    }

    void describe(const json& value, const string& name, size_t depth = 0) {
        if (lines.size() >= MAXIMUM_SCHEMA_LINES) {
            return;
        }

        const string type = kind(value);
        lines.push_back(string(depth * 2, ' ') + name + ": " + type);

        if (depth >= MAXIMUM_SCHEMA_DEPTH) {
            lines.back() += " (expansion limit)";
            return;
        }

        const auto expanded = alias(type);

        if (expanded && *expanded != "native") {
            describe(*expanded, "layout", depth + 1);
            return;
        }

        if (!value.is_array()) {
            return;
        }

        const auto& parameters = value[1];

        if (type == "container") {
            for (const auto& field : parameters) {
                describe(field.at("type"), field.value("name", string("anonymous")), depth + 1);
            }
        } else if (type == "array") {
            add_parameters(parameters, depth + 1, "type");
            describe(parameters.at("type"), "element", depth + 1);
        } else if (type == "option") {
            describe(parameters, "when present", depth + 1);
        } else if (type == "switch") {
            add_parameters(parameters, depth + 1, "fields");

            for (const auto& [condition, branch] : parameters.at("fields").items()) {
                describe(branch, "case " + condition, depth + 1);
            }
        } else {
            add_parameters(parameters, depth + 1, "");
        }
    }

    bool build(const json& value, size_t depth = 0) {
        if (++nodes > MAXIMUM_TEMPLATE_NODES || depth > MAXIMUM_SCHEMA_DEPTH) {
            return false;
        }

        const auto type = kind(value);
        const auto expanded = alias(type);

        if (expanded && *expanded != "native") {
            return build(*expanded, depth + 1);
        }

        if (type == "void") {
            return true;
        }

        if (value.is_array() && type == "container") {
            for (const auto& field : value[1]) {
                if (!build(field.at("type"), depth + 1)) {
                    return false;
                }
            }

            return true;
        }

        if (value.is_array() && type == "option") {
            return append(1);
        }

        if (value.is_array() && type == "pstring") {
            return value[1].value("countType", string{}) == "varint" && append(1);
        }

        if (value.is_array() && type == "array") {
            const auto& parameters = value[1];

            if (parameters.contains("countType")) {
                return build(parameters.at("countType"), depth + 1);
            }

            if (!parameters.contains("count") || !parameters.at("count").is_number_unsigned()) {
                return false;
            }

            const auto count = parameters.at("count").get<size_t>();

            if (count > MAXIMUM_TEMPLATE_NODES) {
                return false;
            }

            for (size_t index = 0; index < count; ++index) {
                if (!build(parameters.at("type"), depth + 1)) {
                    return false;
                }
            }

            return true;
        }

        if (value.is_array() && (type == "bitflags" || type == "mapper")) {
            if (type == "mapper" && !value[1].at("mappings").contains("0")) {
                return false;
            }

            return build(value[1].at("type"), depth + 1);
        }

        if (value.is_array() && type == "bitfield") {
            size_t bits = 0;

            for (const auto& field : value[1]) {
                const size_t count = field.at("size").get<size_t>();

                if (count == 0 || count > 64 || bits > 64 - count) {
                    return false;
                }

                bits += count;
            }

            return bits > 0 && bits % 8 == 0 && append(bits / 8);
        }

        static const map<string, size_t> widths{
            {"bool", 1},
            {"i8", 1},
            {"u8", 1},
            {"i16", 2},
            {"u16", 2},
            {"i32", 4},
            {"u32", 4},
            {"i64", 8},
            {"u64", 8},
            {"f32", 4},
            {"f64", 8},
            {"varint", 1},
            {"varlong", 1},
            {"UUID", 16}
        };
        const auto found = widths.find(type);

        return found != widths.end() && append(found->second);
    }

private:
    const json* alias(const string& kind) const {
        if (types && types->contains(kind)) {
            return &types->at(kind);
        }

        if (schema && schema->at("types").contains(kind)) {
            return &schema->at("types").at(kind);
        }

        return nullptr;
    }

    static string kind(const json& value) {
        if (value.is_string()) {
            return value.get<string>();
        }

        if (value.is_array() && value.size() == 2 && value[0].is_string()) {
            return value[0].get<string>();
        }

        return "unknown";
    }

    void add_parameters(const json& parameters, size_t depth, string_view skip) {
        if (lines.size() >= MAXIMUM_SCHEMA_LINES) {
            return;
        }

        auto description = parameters;

        if (description.is_object() && !skip.empty()) {
            description.erase(string(skip));
        }

        auto text = description.dump();

        if (text.size() > 1024) {
            text.resize(1024);
            text += " ... (parameters truncated)";
        }

        lines.push_back(string(depth * 2, ' ') + text);
    }

    bool append(size_t count) {
        if (count > MAXIMUM_TEMPLATE_BYTES - payload.size()) {
            return false;
        }

        payload.insert(payload.end(), count, byte{0});

        return true;
    }

    const json* schema = nullptr;
    const json* types = nullptr;
    size_t nodes = 0;
};

}

vector<PacketCatalogEntry> packet_catalog(int32_t protocol) {
    const auto definition = get_protocol_definition(protocol);

    if (!definition) {
        return {};
    }

    vector<PacketCatalogEntry> entries;
    const auto add = [&entries, protocol](ProtocolState state, PacketDirection direction, int32_t id, string name, vector<string> fields) {
        entries.push_back({{protocol, state, direction}, id, std::move(name), std::move(fields)});
    };

    constexpr auto c2s = PacketDirection::ClientToServer;
    constexpr auto s2c = PacketDirection::ServerToClient;

    add(ProtocolState::Handshake, c2s, HANDSHAKE_PACKET_IDENTIFIER, "handshake", {
        "protocol_version: VarInt",
        "server_address: String",
        "server_port: Unsigned short",
        "next_state: VarInt (1 Status, 2 Login, 3 Transfer where supported)"
    });

    add(ProtocolState::Status, c2s, STATUS_INFORMATION_PACKET_IDENTIFIER, "status_request", {"Empty payload"});
    add(ProtocolState::Status, c2s, STATUS_PING_PACKET_IDENTIFIER, "ping_request", {"payload: Signed 64-bit integer"});
    add(ProtocolState::Status, s2c, STATUS_INFORMATION_PACKET_IDENTIFIER, "status_response", {"response_json: String"});
    add(ProtocolState::Status, s2c, STATUS_PING_PACKET_IDENTIFIER, "ping_response", {"payload: Signed 64-bit integer"});

    vector<string> start{"username: String"};

    if (definition->login_layout.signature) {
        start.push_back("profile_signature: Optional timestamp, public key and signature");
    }

    if (definition->login_layout.uuid != LoginUuidMode::Missing) {
        start.push_back(definition->login_layout.uuid == LoginUuidMode::Required ? "player_uuid: UUID" : "player_uuid: Optional UUID");
    }

    add(ProtocolState::Login, c2s, definition->login.start, "login_start", std::move(start));
    add(ProtocolState::Login, c2s, definition->login.encryption_response, "encryption_response", {
        "shared_secret: Encrypted byte array",
        definition->login_layout.signed_encryption_response ? "verify_token or signed response: selected by boolean" : "verify_token: Encrypted byte array",
        definition->login_layout.short_byte_arrays ? "Array lengths: Unsigned short" : "Array lengths: VarInt"
    });
    add(ProtocolState::Login, s2c, definition->login.encryption_request, "encryption_request", {
        "server_identifier: String",
        "public_key: Byte array",
        "verify_token: Byte array",
        definition->login_layout.authentication_flag ? "should_authenticate: Boolean" : "No explicit authentication flag",
        definition->login_layout.short_byte_arrays ? "Array lengths: Unsigned short" : "Array lengths: VarInt"
    });
    add(ProtocolState::Login, s2c, definition->login.success, "login_success", {
        definition->login_layout.success_uuid_binary ? "player_uuid: UUID" : "player_uuid: String",
        "username: String",
        definition->login_layout.success_properties ? "properties: Counted profile property list" : "No profile property list",
        definition->login_layout.strict_error_handling ? "strict_error_handling: Boolean" : "No strict-error flag",
        definition->login_layout.success_session_id ? "session_id: UUID" : "No session UUID"
    });

    if (definition->login.acknowledged) {
        add(ProtocolState::Login, c2s, *definition->login.acknowledged, "login_acknowledged", {"Empty payload"});
    }

    if (definition->login.set_compression) {
        add(ProtocolState::Login, s2c, *definition->login.set_compression, "set_compression", {"threshold: VarInt"});
    }

    if (definition->configuration_custom_payload) {
        add(ProtocolState::Configuration, s2c, *definition->configuration_custom_payload, "custom_payload", {"channel: String", "data: Opaque bytes"});
    }

    if (definition->finish_configuration) {
        add(ProtocolState::Configuration, c2s, *definition->finish_configuration, "finish_configuration", {"Empty payload"});
        add(ProtocolState::Configuration, s2c, *definition->finish_configuration, "finish_configuration", {"Empty payload"});
    }

    for (const auto direction : {c2s, s2c}) {
        const PacketContext context{protocol, ProtocolState::Play, direction};
        const auto names = get_play_packet_names(context);

        for (size_t id = 0; id < names.size(); ++id) {
            if (!names[id].empty()) {
                entries.push_back({context, static_cast<int32_t>(id), string(names[id])});
            }
        }
    }

    return entries;
}

vector<string> packet_catalog_structure(const PacketCatalogEntry& entry) {
    if (entry.context.state != ProtocolState::Play) {
        return entry.fields;
    }

    CatalogSchema schema(entry);

    if (!schema.definition) {
        return {"No bundled layout for this packet type."};
    }

    schema.describe(*schema.definition, entry.name);

    if (schema.lines.size() >= MAXIMUM_SCHEMA_LINES) {
        schema.lines.push_back("Schema display truncated at 256 lines.");
    }

    return schema.lines;
}

expected<MinecraftPacket, string> make_packet_preview(const PacketCatalogEntry& entry) {
    if (entry.context.state == ProtocolState::Play) {
        return make_packet_template(entry);
    }

    const auto entries = packet_catalog(entry.context.protocol_version);
    const bool known = std::ranges::any_of(entries, [&](const auto& candidate) {
        return candidate.context.state == entry.context.state &&
            candidate.context.direction == entry.context.direction &&
            candidate.identifier == entry.identifier &&
            candidate.name == entry.name;
    });

    if (!known) {
        return unexpected("No supported packet preview for this context.");
    }

    MinecraftPacket packet{entry.identifier, {}};

    if (entry.context.state == ProtocolState::Handshake) {
        const auto data = encode_handshake_packet({entry.context.protocol_version, "localhost", 25565, HandshakeIntent::Login});

        if (!data) {
            return unexpected("Cannot create Handshake inspection preview.");
        }

        const auto decoded = decode_minecraft_packet(*data);

        if (!decoded) {
            return unexpected("Cannot decode Handshake inspection preview.");
        }

        packet = *decoded;
    } else if (entry.context.state == ProtocolState::Status) {
        if (entry.identifier == STATUS_PING_PACKET_IDENTIFIER) {
            packet.payload.resize(8);
        } else if (entry.context.direction == PacketDirection::ServerToClient) {
            packet.payload = {byte{2}, byte{'{'}, byte{'}'}};
        }
    } else if (entry.context.state == ProtocolState::Login && entry.name == "set_compression") {
        packet.payload = {byte{0}};
    } else if (get_configuration_custom_payload_identifier(entry.context) == entry.identifier) {
        const string channel = "example:opaque";
        packet.payload.push_back(static_cast<byte>(channel.size()));

        for (const auto character : channel) {
            packet.payload.push_back(static_cast<byte>(character));
        }

        packet.payload.insert(packet.payload.end(), {byte{0}, byte{255}});
    } else {
        return unexpected("No safe bundled inspection preview for this layout.");
    }

    if (decode_packet_structure(packet, entry.context).status != StructuredDecodeStatus::Complete) {
        return unexpected("Inspection preview does not satisfy the supported layout.");
    }

    return packet;
}

expected<MinecraftPacket, string> make_packet_template(const PacketCatalogEntry& entry) {
    if (!supports_play_context(entry.context)) {
        return unexpected("Templates require a supported Play packet type.");
    }

    if (is_play_state_transition_packet(entry.identifier, entry.context)) {
        return unexpected("State-transition packets must come from the live connection.");
    }

    CatalogSchema schema(entry);

    if (!schema.definition || !schema.build(*schema.definition)) {
        return unexpected("This layout needs observed packet data. Create a draft from a captured packet with the same protocol and direction.");
    }

    MinecraftPacket packet{entry.identifier, std::move(schema.payload)};

    if (
        decode_packet_structure(packet, entry.context).status != StructuredDecodeStatus::Complete ||
        !validate_play_packet(packet, entry.context)
    ) {
        return unexpected("Defaults cannot produce a complete valid packet. Create a draft from a captured packet of this type.");
    }

    return packet;
}

}
