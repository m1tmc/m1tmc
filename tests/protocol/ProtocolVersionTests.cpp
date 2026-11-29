// SPDX-License-Identifier: MPL-2.0

#include "TestSupport.hpp"
#include "control/ExperimentScript.hpp"
#include "control/PacketInjection.hpp"
#include "control/PacketMutation.hpp"
#include "events/PlayPacketEventSource.hpp"
#include "protocol/CustomPayloadSchemas.hpp"
#include "protocol/PacketFieldEditor.hpp"
#include "protocol/PacketValidation.hpp"
#include "protocol/ProtocolCoverage.hpp"
#include "protocol/ProtocolVersion.hpp"
#include "protocol/StructuredPacketDecoder.hpp"
#include "protocol/configuration/ConfigurationPacketDecoder.hpp"
#include "protocol/play/PlayPacketName.hpp"
#include "protocol/versions/v772/PacketDefinitions.hpp"
#include "research/CommandEvidence.hpp"
#include "research/FingerprintCollector.hpp"
#include "transport/ProxyPolicy.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <iostream>
#include <limits>
#include <sstream>

namespace {

using m1tmc::audit_play_schema;
using m1tmc::CommandEvidenceStatus;
using m1tmc::ConfigurationPacketDecodeError;
using m1tmc::decode_command_evidence;
using m1tmc::decode_finish_configuration_packet;
using m1tmc::decode_packet_structure;
using m1tmc::encode_injected_packet;
using m1tmc::find_custom_payload_schema;
using m1tmc::FingerprintCollector;
using m1tmc::generate_packet_mutations;
using m1tmc::get_configuration_custom_payload_identifier;
using m1tmc::get_finish_configuration_identifier;
using m1tmc::get_play_packet_name;
using m1tmc::get_play_packet_names;
using m1tmc::get_play_packet_schema;
using m1tmc::get_protocol_definition;
using m1tmc::is_play_packet;
using m1tmc::is_supported_interception_protocol;
using m1tmc::MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8;
using m1tmc::MinecraftPacket;
using m1tmc::PacketContext;
using m1tmc::PacketDirection;
using m1tmc::parse_packet_mutation_recipe;
using m1tmc::PlayPacketEventSource;
using m1tmc::ProtocolState;
using m1tmc::ProxyMode;
using m1tmc::run_protocol_coverage;
using m1tmc::StructuredDecodeStatus;
using m1tmc::supported_protocols;
using m1tmc::supports_play_context;
using m1tmc::supports_protocol_for_mode;
using m1tmc::test::require;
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

void test_added_stable_releases() {
    struct ReleaseFixture {
        int32_t protocol;
        string_view release;
        int32_t held_slot;
    };

    for (const auto& fixture : {ReleaseFixture{4, "1.7.2", 0x09}, {108, "1.9.1", 0x17}, {485, "1.14.2", 0x23}, {776, "26.2", 0x35}, {777, "26.3", 0x36}}) {
        const auto* definition = get_protocol_definition(fixture.protocol);

        require(
            definition &&
            std::ranges::find(definition->minecraft_releases, fixture.release) != definition->minecraft_releases.end(),
            "Release identification must retain the exact stable release."
        );
        const PacketContext context{fixture.protocol, ProtocolState::Play, PacketDirection::ClientToServer};

        require(is_play_packet(fixture.held_slot, "held_item_slot", context), "Stable releases must retain their verified serverbound slot IDs.");

        const MinecraftPacket unknown{0x7FFF, {byte{0xFF}, byte{0}, byte{0x80}}};
        PlayPacketEventSource events;
        const auto event = events.make_event(unknown, context);

        require(
            event.original.payload == unknown.payload &&
            event.original.identifier == unknown.identifier &&
            decode_packet_structure(unknown, context).status == StructuredDecodeStatus::Unknown,
            "Unknown identities must preserve their payload without a borrowed schema."
        );
        require(!m1tmc::edit_packet_field(unknown, context, "slotId=2"), "Unknown packets cannot borrow a typed editor.");
    }

    require(m1tmc::default_protocol_version() == 777, "Offline authoring must follow the newest registered schema.");
    require(get_protocol_definition(4)->minecraft_releases.back() == "1.7.5", "Protocol 4 ends at 1.7.5.");

    const PacketContext legacy{4, ProtocolState::Play, PacketDirection::ServerToClient};
    auto spawn = vector<byte>{byte{1}};

    const auto uuid = m1tmc::test::encode_minecraft_string("000102030405060708090a0b0c0d0e0f");
    spawn.insert(spawn.end(), uuid.begin(), uuid.end());

    const auto name = m1tmc::test::encode_minecraft_string("Player");
    spawn.insert(spawn.end(), name.begin(), name.end());
    spawn.resize(spawn.size() + 16);
    spawn.push_back(byte{127});

    require(decode_packet_structure({0x0C, spawn}, legacy).status == StructuredDecodeStatus::Complete, "Protocol 4 player spawn has no profile-property array.");
    require(decode_packet_structure({0x0C, spawn}, {5, legacy.state, legacy.direction}).status != StructuredDecodeStatus::Complete, "Protocol 5 player spawn must not accept the protocol 4 layout.");

    vector<byte> join(9, byte{0});
    join.push_back(byte{1});
    join.push_back(byte{20});

    const auto level = m1tmc::test::encode_minecraft_string("default");
    join.insert(join.end(), level.begin(), level.end());
    join.push_back(byte{0});

    require(decode_packet_structure({0x23, join}, {108, legacy.state, legacy.direction}).status == StructuredDecodeStatus::Complete, "Protocol 108 Join Game uses a signed 32-bit dimension.");
    require(decode_packet_structure({0x23, join}, {107, legacy.state, legacy.direction}).status != StructuredDecodeStatus::Complete, "Protocol 107 must reject the wider protocol 108 Join Game layout.");

    for (int32_t version : {776, 777}) {
        const PacketContext context{version, ProtocolState::Play, PacketDirection::ClientToServer};
        auto teleport = vector<byte>{byte{1}};

        require(decode_packet_structure({0, teleport}, context).status == (version == 776 ? StructuredDecodeStatus::Complete : StructuredDecodeStatus::Malformed), "Protocol 777 teleport confirmation requires position and rotation.");
        teleport.resize(33);

        require(decode_packet_structure({0, teleport}, context).status == (version == 777 ? StructuredDecodeStatus::Complete : StructuredDecodeStatus::Malformed), "Protocol 776 must reject the protocol 777 teleport layout.");

        require(
            is_play_packet(version == 776 ? 0x69 : 0x6B, "held_item_slot", {version, ProtocolState::Play, PacketDirection::ServerToClient}) &&
            is_play_packet(version == 776 ? 0x3E : 0x3F, "spectator_action", context),
            "Modern clientbound slot updates and serverbound spectator actions retain independent IDs."
        );
        require(
            m1tmc::is_play_state_transition_packet(version == 776 ? 0x76 : 0x78, {version, ProtocolState::Play, PacketDirection::ServerToClient}) &&
            m1tmc::is_play_state_transition_packet(0x10, context),
            "Configuration transitions must use the release-specific directional IDs."
        );
        require(decode_finish_configuration_packet(MinecraftPacket{3, {}}, {version, ProtocolState::Configuration, PacketDirection::ServerToClient}).has_value(), "Configuration completion remains an empty packet at ID 3.");
    }
}

void test_observation_capabilities() {
    for (const auto& definition : supported_protocols()) {
        const bool observed = definition.version >= 4 && definition.version <= 777;

        require(m1tmc::supports_observed_world(definition.version), "World observation must remain limited to protocols with an implemented chunk layout.");
        require(m1tmc::supports_observed_viewpoints(definition.version) == observed, "Supported interception alone must not enable unimplemented viewpoint decoding.");
        require(definition.entity_dimensions.has_value() == ((definition.version >= 766 && definition.version <= 768) || (definition.version >= 772 && definition.version <= 777)), "Dimension observations require their own verified packet layout.");

        if (definition.entity_dimensions) {
            int expected_scale = 25;

            if (definition.version == 766) {
                expected_scale = 19;
            } else if (definition.version <= 768) {
                expected_scale = 24;
            } else if (definition.version >= 776) {
                expected_scale = 22;
            }

            require(definition.entity_dimensions->scale_attribute == expected_scale, "The supported scale attribute must retain its registry identity.");
        }
    }

    for (const auto protocol : {-1, 0, 3, 999999}) {
        require(!m1tmc::supports_observed_world(protocol) && !m1tmc::supports_observed_viewpoints(protocol), "Unknown and neighboring unsupported protocols must not acquire observation capabilities.");
    }
}

void test_bulk_catalog_and_workbench() {
    int32_t previous = 0;

    for (const auto& definition : supported_protocols()) {
        require(definition.version > previous && get_protocol_definition(definition.version) == &definition, "Protocols must be unique, ordered and stable in the registry.");

        previous = definition.version;

        for (auto direction : {PacketDirection::ClientToServer, PacketDirection::ServerToClient}) {
            const PacketContext context{definition.version, ProtocolState::Play, direction};
            const auto names = get_play_packet_names(context);

            for (size_t index = 0; index < names.size(); ++index) {
                if (names[index].empty()) {
                    require(!get_play_packet_name(static_cast<int32_t>(index), context), "Sparse table gaps must remain unknown packet IDs.");
                } else {
                    require(get_play_packet_name(static_cast<int32_t>(index), context) == names[index], "Every name must resolve within its own version and direction.");
                }
            }
        }

        const PacketContext context{definition.version, ProtocolState::Play, PacketDirection::ClientToServer};
        const auto identifier = m1tmc::test::play_packet_identifier(definition.version, context.direction, "held_item_slot");
        const MinecraftPacket packet{identifier, {byte{0}, byte{5}}};

        const auto decoded = decode_packet_structure(packet, context);

        require(
            decoded.status == StructuredDecodeStatus::Complete &&
            decoded.fields.size() == 1 &&
            decoded.fields[0].integer == 5,
            "Every bundled family must decode a shared packet through its selected schema."
        );

        auto edited = m1tmc::edit_packet_field(packet, context, "slotId=4");

        require(
            edited &&
            *edited == vector<byte>{byte{0}, byte{4}} &&
            encode_injected_packet({identifier, *edited}, context, {}).has_value(),
            "Field editing and injection must use the selected version's ID and bounds."
        );
        require(!encode_injected_packet({identifier, {byte{0}, byte{9}}}, context, {}), "Shared semantic bounds must reject invalid values across all bundled versions.");

        const auto source = "protocol " + std::to_string(definition.version) + "\nsend c2s " + std::to_string(identifier) + " 0004\n";
        const auto script = m1tmc::parse_experiment_script(source);

        require(script && script->protocol_version == definition.version, "Scripts must bind explicitly to every registered version.");
        require(get_play_packet_schema(definition.version) == get_play_packet_schema(definition.schema_version), "Declared schema aliases must share immutable parsed storage.");
    }

    require(m1tmc::test::play_packet_identifier(47, PacketDirection::ClientToServer, "held_item_slot") == 9, "Protocol 47 must retain its independently known slot ID.");
    require(m1tmc::test::play_packet_identifier(340, PacketDirection::ClientToServer, "held_item_slot") == 0x1A, "Protocol 340 must not borrow protocol 772's IDs.");
    require(
        get_protocol_definition(5)->login.set_compression == std::nullopt &&
        get_protocol_definition(5)->login_layout.short_byte_arrays,
        "Protocol 5 must preserve its legacy length and compression capabilities."
    );
    require(
        !get_protocol_definition(763)->finish_configuration &&
        get_protocol_definition(764)->finish_configuration == 2 &&
        get_protocol_definition(766)->finish_configuration == 3,
        "Configuration support and IDs must come from each protocol definition."
    );
}

void test_named_nbt_and_channels() {
    for (int32_t version : {47, 340, 758, 763}) {
        const PacketContext context{version, ProtocolState::Play, PacketDirection::ServerToClient};
        const auto identifier = m1tmc::test::play_packet_identifier(version, context.direction, "tile_entity_data");
        vector<byte> payload(9, byte{0});
        const vector<byte> nbt{byte{10}, byte{0}, byte{4}, byte{'R'}, byte{'o'}, byte{'o'}, byte{'t'}, byte{0}};
        payload.insert(payload.end(), nbt.begin(), nbt.end());

        require(decode_packet_structure({identifier, payload}, context).status == StructuredDecodeStatus::Complete, "Older named NBT roots must consume their root name and compound content.");

        payload.pop_back();

        require(decode_packet_structure({identifier, payload}, context).status == StructuredDecodeStatus::Malformed, "A truncated named NBT root must not appear complete.");
    }

    for (int32_t version : {4, 5, 47, 108, 485, 340, 393, 772, 775, 776, 777}) {
        const PacketContext context{version, ProtocolState::Play, PacketDirection::ServerToClient};
        const auto definition = get_protocol_definition(version);

        auto payload = m1tmc::test::encode_minecraft_string(definition->brand_channel);

        const auto brand = m1tmc::test::encode_minecraft_string("vanilla");

        if (version <= 5) {
            m1tmc::test::append_big_endian(payload, brand.size(), 2);
        }
        payload.insert(payload.end(), brand.begin(), brand.end());
        const auto identifier = m1tmc::test::play_packet_identifier(version, context.direction, "custom_payload");

        const auto decoded = decode_packet_structure({identifier, payload}, context);

        require(decoded.status == StructuredDecodeStatus::Complete && decoded.consumed == payload.size(), "Legacy and namespaced brand channels must retain their own wire lengths.");

        PlayPacketEventSource events;
        FingerprintCollector collector;
        collector.record_play(events.make_event({identifier, payload}, context), 1);
        const auto snapshot = collector.snapshot();

        require(snapshot.entries.size() == 2, "Passive evidence must read legacy brand channels through the same selected protocol.");

        if (version <= 5) {
            auto malformed = payload;
            malformed[m1tmc::test::encode_minecraft_string(definition->brand_channel).size() + 1] = byte{0};

            require(decode_packet_structure({identifier, malformed}, context).status == StructuredDecodeStatus::Malformed, "A mismatched legacy channel length must be rejected.");
        }
    }
}

void test_registered_version() {
    const auto versions = supported_protocols();

    require(versions.size() == 52 && versions.front().version == 4 && versions.back().version == 777, "The stable protocol catalog must include the verified release boundaries.");

    require(m1tmc::default_protocol_version() == std::max_element(versions.begin(), versions.end(), [](const auto& first, const auto& second) { return first.version < second.version; })->version, "Offline authoring must choose its default from registered versions rather than a fixed historical release.");

    const auto selected = get_protocol_definition(MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8);

    require(selected && is_supported_interception_protocol(selected->version), "Metadata and the interception support gate must resolve the same definition.");

    const auto schema = get_play_packet_schema(selected->version);

    require(
        schema &&
        *schema == json::parse(selected->play_schema_json) &&
        schema == get_play_packet_schema(selected->version),
        "Schema selection must preserve the bundled document and stable immutable storage."
    );
    require(audit_play_schema(selected->version).size() == selected->clientbound_play_names.size() + selected->serverbound_play_names.size(), "Coverage must audit the selected protocol's complete packet tables.");
}

void test_all_packet_names() {
    for (const auto context : {CLIENTBOUND, SERVERBOUND}) {
        const auto names = get_play_packet_names(context);
        const auto original = context.direction == PacketDirection::ServerToClient
                                  ? std::span<const string_view>(m1tmc::test::v772::CLIENTBOUND_PLAY_PACKET_NAMES)
                                  : std::span<const string_view>(m1tmc::test::v772::SERVERBOUND_PLAY_PACKET_NAMES);

        require(names.size() == original.size(), "Version selection must preserve both complete directional tables.");

        for (size_t index = 0; index < names.size(); ++index) {
            const auto identifier = static_cast<int32_t>(index);

            require(
                names[index] == original[index] &&
                get_play_packet_name(identifier, context) == original[index] &&
                is_play_packet(identifier, original[index], context),
                "Every protocol-772 name and identifier must retain its original directional identity."
            );
        }

        require(
            !get_play_packet_name(-1, context) &&
            !get_play_packet_name(static_cast<int32_t>(names.size()), context) &&
            !is_play_packet(-1, "keep_alive", context),
            "Unknown and negative packet identities must never resolve to another table entry."
        );
    }

    require(get_play_packet_name(0x1F, CLIENTBOUND) != get_play_packet_name(0x1F, SERVERBOUND), "A colliding identifier must remain scoped to direction.");
    require(
        get_play_packet_name(0x2B, CLIENTBOUND) == "login" &&
        get_play_packet_name(0x2E, CLIENTBOUND) == "rel_entity_move" &&
        get_play_packet_name(0x5C, CLIENTBOUND) == "entity_metadata" &&
        get_play_packet_name(0x85, CLIENTBOUND) == "show_dialog",
        "Known clientbound IDs and the table's final entry must retain independent reference values."
    );
    require(
        get_play_packet_name(0x1B, SERVERBOUND) == "keep_alive" &&
        get_play_packet_name(0x1F, SERVERBOUND) == "look" &&
        get_play_packet_name(0x41, SERVERBOUND) == "custom_click_action",
        "Known serverbound IDs and the table's final entry must retain independent reference values."
    );
}

void test_unsupported_versions() {
    const MinecraftPacket packet{m1tmc::test::v772::SERVERBOUND_HELD_ITEM_SLOT_PACKET_IDENTIFIER, {byte{0}, byte{9}}};

    for (int32_t version : {-1, 0, 3, 106, m1tmc::test::UNREGISTERED_PROTOCOL, numeric_limits<int32_t>::max()}) {
        auto context = SERVERBOUND;
        context.protocol_version = version;

        require(
            !get_protocol_definition(version) &&
            !is_supported_interception_protocol(version) &&
            !get_play_packet_schema(version) &&
            audit_play_schema(version).empty() &&
            get_play_packet_names(context).empty(),
            "Unknown versions must not reuse protocol-772 metadata or schemas."
        );
        require(
            !get_play_packet_name(packet.identifier, context) &&
            !is_play_packet(packet.identifier, "held_item_slot", context) &&
            !supports_play_context(context),
            "Packet lookup must reject unknown contexts even when the ID collides with protocol 772."
        );
        require(m1tmc::validate_play_packet(packet, context).has_value(), "Unsupported packets must remain opaque during observation.");
        require(
            decode_packet_structure(packet, context).status == StructuredDecodeStatus::Unknown &&
            !find_custom_payload_schema(context, "minecraft:brand"),
            "Schema and channel inspection must not infer an unsupported layout."
        );
        require(
            !encode_injected_packet(packet, context, {}) &&
            !generate_packet_mutations({1, 81, context, packet}, *parse_packet_mutation_recipe("bytes 1 0")),
            "Injection and mutation previews must retain their supported-protocol guard."
        );
        require(
            supports_protocol_for_mode(ProxyMode::Relay, version) &&
            !supports_protocol_for_mode(ProxyMode::AgentIntercept, version) &&
            !supports_protocol_for_mode(ProxyMode::OfflineIntercept, version),
            "Unknown versions must remain eligible for raw relay and ineligible for interception."
        );

        PlayPacketEventSource events;
        const auto event = events.make_event(packet, context);

        require(
            event.original.identifier == packet.identifier &&
            event.original.payload == packet.payload &&
            !event.decode_error,
            "Unsupported packet bytes must remain unchanged without borrowing protocol-772 validation."
        );

        FingerprintCollector collector;
        collector.record_play(event, 1);

        require(collector.snapshot().entries.empty(), "A colliding unsupported packet must not create protocol-772 research evidence.");
    }
}

void test_invalid_contexts() {
    const MinecraftPacket packet{m1tmc::test::v772::SERVERBOUND_HELD_ITEM_SLOT_PACKET_IDENTIFIER, {byte{0}, byte{0}}};

    for (const auto state :
         {ProtocolState::Handshake, ProtocolState::Status, ProtocolState::Login, ProtocolState::Configuration, static_cast<ProtocolState>(99)}) {
        auto context = SERVERBOUND;
        context.state = state;

        require(
            !supports_play_context(context) &&
            get_play_packet_names(context).empty() &&
            decode_packet_structure(packet, context).status == StructuredDecodeStatus::Unknown,
            "A supported protocol number must not cause Play lookup in another state."
        );
    }

    auto context = SERVERBOUND;
    context.direction = static_cast<PacketDirection>(99);

    require(
        !supports_play_context(context) &&
        get_play_packet_names(context).empty() &&
        !get_play_packet_name(packet.identifier, context) &&
        decode_packet_structure(packet, context).status == StructuredDecodeStatus::Unknown,
        "An invalid direction must not fall back to a directional table."
    );
    require(decode_command_evidence({m1tmc::test::v772::CLIENTBOUND_DECLARE_COMMANDS_PACKET_IDENTIFIER, {}}, context).status == CommandEvidenceStatus::Limited, "Research decoding must retain the full packet context.");
}

void test_configuration_selection() {
    for (auto direction : {PacketDirection::ClientToServer, PacketDirection::ServerToClient}) {
        PacketContext context{MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Configuration, direction};

        require(
            get_finish_configuration_identifier(context) == 3 &&
            decode_finish_configuration_packet(vector<byte>{byte{3}}, context).has_value(),
            "Both Configuration directions must select and validate Finish Configuration."
        );
        require(get_configuration_custom_payload_identifier(context).has_value() == (direction == PacketDirection::ServerToClient), "The retained Configuration custom-payload mapping must remain scoped to server-to-client traffic.");

        context.protocol_version = m1tmc::test::UNREGISTERED_PROTOCOL;

        const auto result = decode_finish_configuration_packet(vector<byte>{byte{3}}, context);

        require(
            !get_finish_configuration_identifier(context) &&
            !get_configuration_custom_payload_identifier(context) &&
            !result &&
            result.error() == ConfigurationPacketDecodeError::UnsupportedPacketContext,
            "Configuration lookup must never borrow a known ID for an unsupported version."
        );
    }
}

void test_coverage_cli() {
    ostringstream output;
    ostringstream errors;

    require(
        run_protocol_coverage(vector<string_view>{"--list-protocols"}, output, errors) == 0 &&
        errors.str().empty() &&
        output.str().contains("772 | Minecraft 1.21.7 to 1.21.8"),
        "The CLI must identify the actual registered versions."
    );

    output.str("");

    require(
        run_protocol_coverage(vector<string_view>{"--protocol", "772", "--direction", "c2s", "--name", "held_item_slot"}, output, errors) == 0 &&
        output.str().contains("c2s 0x34 held_item_slot"),
        "Explicit selection must audit the chosen schema and preserve its IDs."
    );

    for (string_view value : {"999999", "-1", "772x", "999999999999999999999", ""}) {
        output.str("");
        errors.str("");

        require(
            run_protocol_coverage(vector<string_view>{"--protocol", value}, output, errors) == 1 &&
            output.str().empty() &&
            errors.str().contains("No bundled Play schema"),
            "Unsupported or invalid CLI selection must fail without printing another version's audit."
        );
    }
}

}

int main() {
    test_added_stable_releases();
    test_observation_capabilities();
    test_bulk_catalog_and_workbench();
    test_named_nbt_and_channels();
    test_registered_version();
    test_all_packet_names();
    test_unsupported_versions();
    test_invalid_contexts();
    test_configuration_selection();
    test_coverage_cli();
    cout << "Protocol version tests passed.\n";
}
