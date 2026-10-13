#include "TestSupport.hpp"
#include "control/PacketInjection.hpp"
#include "control/PacketMutation.hpp"
#include "events/PlayPacketEventSource.hpp"
#include "protocol/CustomPayloadSchemas.hpp"
#include "protocol/ProtocolCoverage.hpp"
#include "protocol/ProtocolVersion.hpp"
#include "protocol/StructuredPacketDecoder.hpp"
#include "protocol/configuration/ConfigurationPacketDecoder.hpp"
#include "protocol/play/PlayPacketDecoder.hpp"
#include "protocol/play/PlayPacketEncoder.hpp"
#include "protocol/play/PlayPacketName.hpp"
#include "protocol/versions/v772/PlayPacketDefinitions.hpp"
#include "research/CommandEvidence.hpp"
#include "research/FingerprintCollector.hpp"
#include "transport/ProxyPolicy.hpp"

#include <nlohmann/json.hpp>
#include <iostream>
#include <limits>
#include <sstream>

namespace {

using m1tmc::test::require;
using m1tmc::MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8;
using m1tmc::ConfigurationPacketDecodeError;
using m1tmc::CommandEvidenceStatus;
using m1tmc::Difficulty;
using m1tmc::FingerprintCollector;
using m1tmc::MinecraftPacket;
using m1tmc::PacketContext;
using m1tmc::PacketDirection;
using m1tmc::PacketMutationSource;
using m1tmc::PlayPacketDecodeError;
using m1tmc::PlayPacketEncodeError;
using m1tmc::PlayPacketEventSource;
using m1tmc::PlayPacketTransformAction;
using m1tmc::PlayPacketTransformConfig;
using m1tmc::ProtocolState;
using m1tmc::ProxyMode;
using m1tmc::StructuredDecodeStatus;
using m1tmc::audit_play_schema;
using m1tmc::decode_command_evidence;
using m1tmc::decode_difficulty_packet;
using m1tmc::decode_finish_configuration_packet;
using m1tmc::decode_held_item_slot_packet;
using m1tmc::decode_keep_alive_packet;
using m1tmc::decode_packet_structure;
using m1tmc::decode_typed_play_packet;
using m1tmc::encode_difficulty_packet;
using m1tmc::encode_held_item_slot_packet;
using m1tmc::encode_injected_packet;
using m1tmc::find_custom_payload_schema;
using m1tmc::generate_packet_mutations;
using m1tmc::get_configuration_custom_payload_identifier;
using m1tmc::get_finish_configuration_identifier;
using m1tmc::get_play_packet_identifier;
using m1tmc::get_play_packet_name;
using m1tmc::get_play_packet_names;
using m1tmc::get_play_packet_schema;
using m1tmc::get_protocol_definition;
using m1tmc::is_play_packet;
using m1tmc::is_supported_interception_protocol;
using m1tmc::parse_packet_mutation_recipe;
using m1tmc::run_protocol_coverage;
using m1tmc::supported_protocols;
using m1tmc::supports_play_context;
using m1tmc::supports_protocol_for_mode;
using nlohmann::json;
using std::byte;
using std::cout;
using std::int32_t;
using std::numeric_limits;
using std::ostringstream;
using std::size_t;
using std::string_view;
using std::vector;

constexpr PacketContext CLIENTBOUND{MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ServerToClient};
constexpr PacketContext SERVERBOUND{MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ClientToServer};

void test_registered_version() {
    const auto versions = supported_protocols();
    require(versions.size() == 1 && versions[0].version == MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, "M20.1 must register only the already validated protocol.");

    const auto selected = get_protocol_definition(versions[0].version);
    require(selected == &versions[0] && is_supported_interception_protocol(selected->version), "Metadata and the interception support gate must resolve the same definition.");

    const auto schema = get_play_packet_schema(selected->version);
    require(schema && *schema == json::parse(selected->play_schema_json) && schema == get_play_packet_schema(selected->version), "Schema selection must preserve the bundled document and stable immutable storage.");
    require(audit_play_schema(selected->version).size() == selected->clientbound_play_names.size() + selected->serverbound_play_names.size(), "Coverage must audit the selected protocol's complete packet tables.");
}

void test_all_packet_names() {
    for (const auto context : {CLIENTBOUND, SERVERBOUND}) {
        const auto names = get_play_packet_names(context);
        const auto original = context.direction == PacketDirection::ServerToClient
            ? std::span<const string_view>(m1tmc::v772::CLIENTBOUND_PLAY_PACKET_NAMES)
            : std::span<const string_view>(m1tmc::v772::SERVERBOUND_PLAY_PACKET_NAMES);

        require(names.size() == original.size(), "Version selection must preserve both complete directional tables.");
        for (size_t index = 0; index < names.size(); ++index) {
            const auto identifier = static_cast<int32_t>(index);
            require(names[index] == original[index]
                && get_play_packet_name(identifier, context) == original[index]
                && get_play_packet_identifier(original[index], context) == identifier
                && is_play_packet(identifier, original[index], context), "Every protocol-772 name and identifier must retain its original directional identity.");
        }

        require(!get_play_packet_name(-1, context)
            && !get_play_packet_name(static_cast<int32_t>(names.size()), context)
            && !get_play_packet_identifier("not_a_packet", context)
            && !is_play_packet(-1, "keep_alive", context), "Unknown and negative packet identities must never resolve to another table entry.");
    }
    require(get_play_packet_name(0x1F, CLIENTBOUND) != get_play_packet_name(0x1F, SERVERBOUND), "A colliding identifier must remain scoped to direction.");
}

void test_typed_codecs() {
    const auto slot = encode_held_item_slot_packet({8}, SERVERBOUND);
    const auto difficulty = encode_difficulty_packet({Difficulty::Hard, true}, CLIENTBOUND);
    require(slot && slot->identifier == m1tmc::v772::SERVERBOUND_HELD_ITEM_SLOT_PACKET_IDENTIFIER && slot->payload == vector<byte>{byte{0}, byte{8}}, "Slot dispatch must preserve the exact protocol-772 bytes.");
    require(difficulty && difficulty->identifier == m1tmc::v772::CLIENTBOUND_DIFFICULTY_PACKET_IDENTIFIER && difficulty->payload == vector<byte>{byte{3}, byte{1}}, "Difficulty dispatch must preserve the exact protocol-772 bytes.");

    const auto decoded_slot = decode_held_item_slot_packet(*slot, SERVERBOUND);
    const auto decoded_difficulty = decode_difficulty_packet(*difficulty, CLIENTBOUND);
    require(decoded_slot && decoded_slot->slot == 8 && decoded_difficulty && decoded_difficulty->difficulty == Difficulty::Hard && decoded_difficulty->locked, "Both directions must dispatch their typed decoders correctly.");

    for (const auto context : {CLIENTBOUND, SERVERBOUND}) {
        const auto identifier = get_play_packet_identifier("keep_alive", context);
        require(identifier.has_value(), "Both selected tables must provide keep-alive IDs.");

        const auto decoded = decode_keep_alive_packet({*identifier, vector<byte>(8, byte{0})}, context);
        require(decoded.has_value(), "Keep-alive decoding must select the direction-specific identifier.");
    }
}

void test_unsupported_versions() {
    const MinecraftPacket packet{m1tmc::v772::SERVERBOUND_HELD_ITEM_SLOT_PACKET_IDENTIFIER, {byte{0}, byte{9}}};
    for (int32_t version : {-1, 0, 771, 773, numeric_limits<int32_t>::max()}) {
        auto context = SERVERBOUND;
        context.protocol_version = version;
        require(!get_protocol_definition(version)
            && !is_supported_interception_protocol(version)
            && !get_play_packet_schema(version)
            && audit_play_schema(version).empty()
            && get_play_packet_names(context).empty(), "Unknown versions must not reuse protocol-772 metadata or schemas.");

        require(!get_play_packet_name(packet.identifier, context)
            && !get_play_packet_identifier("held_item_slot", context)
            && !is_play_packet(packet.identifier, "held_item_slot", context)
            && !supports_play_context(context), "Packet lookup must reject unknown contexts even when the ID collides with protocol 772.");

        const auto typed = decode_typed_play_packet(packet, context);
        const auto slot = decode_held_item_slot_packet(packet, context);
        const auto encoded = encode_held_item_slot_packet({0}, context);
        require(typed && !typed->has_value() && !slot && slot.error() == PlayPacketDecodeError::UnsupportedPacketContext
            && !encoded && encoded.error() == PlayPacketEncodeError::UnsupportedPacketContext, "Typed dispatch must leave unsupported packets opaque and refuse typed editing.");

        require(decode_packet_structure(packet, context).status == StructuredDecodeStatus::Unknown && !find_custom_payload_schema(context, "minecraft:brand"), "Schema and channel inspection must not infer an unsupported layout.");
        require(!encode_injected_packet(packet, context, {}) && !generate_packet_mutations({1, 81, context, packet}, *parse_packet_mutation_recipe("bytes 1 0")), "Injection and mutation previews must retain their supported-protocol guard.");
        require(supports_protocol_for_mode(ProxyMode::Relay, version) && !supports_protocol_for_mode(ProxyMode::AgentIntercept, version)
            && !supports_protocol_for_mode(ProxyMode::OfflineIntercept, version), "Unknown versions must remain eligible for raw relay and ineligible for interception.");

        PlayPacketEventSource events;
        const auto event = events.make_event(packet, context, PlayPacketTransformConfig{{}, 2}, true);
        require(event.original.identifier == packet.identifier && event.original.payload == packet.payload && !event.decode_error
            && (!event.transform || event.transform->action == PlayPacketTransformAction::Pass), "Unsupported packet bytes must remain unchanged even when a protocol-772 transform is configured.");

        FingerprintCollector collector;
        collector.record_play(event, 1);
        require(collector.snapshot().entries.empty(), "A colliding unsupported packet must not create protocol-772 research evidence.");
    }
}

void test_invalid_contexts() {
    const MinecraftPacket packet{m1tmc::v772::SERVERBOUND_HELD_ITEM_SLOT_PACKET_IDENTIFIER, {byte{0}, byte{0}}};
    for (const auto state : {ProtocolState::Handshake, ProtocolState::Status, ProtocolState::Login, ProtocolState::Configuration, static_cast<ProtocolState>(99)}) {
        auto context = SERVERBOUND;
        context.state = state;
        require(!supports_play_context(context) && get_play_packet_names(context).empty() && !get_play_packet_identifier("held_item_slot", context)
            && decode_packet_structure(packet, context).status == StructuredDecodeStatus::Unknown, "A supported protocol number must not cause Play lookup in another state.");
    }
    auto context = SERVERBOUND;
    context.direction = static_cast<PacketDirection>(99);
    require(!supports_play_context(context) && get_play_packet_names(context).empty() && !get_play_packet_name(packet.identifier, context)
        && !decode_held_item_slot_packet(packet, context), "An invalid direction must not fall back to a directional table.");
    require(decode_command_evidence({m1tmc::v772::CLIENTBOUND_DECLARE_COMMANDS_PACKET_IDENTIFIER, {}}, context).status == CommandEvidenceStatus::Limited, "Research decoding must retain the full packet context.");
}

void test_configuration_selection() {
    for (auto direction : {PacketDirection::ClientToServer, PacketDirection::ServerToClient}) {
        PacketContext context{MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Configuration, direction};
        require(get_finish_configuration_identifier(context) == 3 && decode_finish_configuration_packet(vector<byte>{byte{3}}, context).has_value(), "Both Configuration directions must select and validate Finish Configuration.");
        require(get_configuration_custom_payload_identifier(context).has_value() == (direction == PacketDirection::ServerToClient), "The retained Configuration custom-payload mapping must remain scoped to server-to-client traffic.");
        context.protocol_version = 773;
        const auto result = decode_finish_configuration_packet(vector<byte>{byte{3}}, context);
        require(!get_finish_configuration_identifier(context) && !get_configuration_custom_payload_identifier(context)
            && !result && result.error() == ConfigurationPacketDecodeError::UnsupportedPacketContext, "Configuration lookup must never borrow a known ID for an unsupported version.");
    }
}

void test_coverage_cli() {
    ostringstream output;
    ostringstream errors;
    require(run_protocol_coverage(vector<string_view>{"--list-protocols"}, output, errors) == 0 && errors.str().empty()
        && output.str().contains("772 | Minecraft 1.21.7 to 1.21.8"), "The CLI must identify the actual registered versions.");
    output.str("");
    require(run_protocol_coverage(vector<string_view>{"--protocol", "772", "--direction", "c2s", "--name", "held_item_slot"}, output, errors) == 0
        && output.str().contains("c2s 0x34 held_item_slot"), "Explicit selection must audit the chosen schema and preserve its IDs.");
    for (string_view value : {"773", "-1", "772x", "999999999999999999999", ""}) {
        output.str("");
        errors.str("");
        require(run_protocol_coverage(vector<string_view>{"--protocol", value}, output, errors) == 1 && output.str().empty()
            && errors.str().contains("No bundled Play schema"), "Unsupported or invalid CLI selection must fail without printing another version's audit.");
    }
}

}

int main() {
    test_registered_version();
    test_all_packet_names();
    test_typed_codecs();
    test_unsupported_versions();
    test_invalid_contexts();
    test_configuration_selection();
    test_coverage_cli();
    cout << "Protocol version tests passed.\n";
}
