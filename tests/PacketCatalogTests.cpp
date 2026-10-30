// SPDX-License-Identifier: MPL-2.0

#include "TestSupport.hpp"
#include "protocol/PacketCatalog.hpp"
#include "protocol/PacketFieldEditor.hpp"
#include "protocol/PacketJsonEditor.hpp"
#include "protocol/PacketValidation.hpp"
#include "protocol/ProtocolVersion.hpp"
#include "protocol/StructuredPacketDecoder.hpp"
#include "protocol/play/PlayPacketName.hpp"

#include <algorithm>
#include <set>
#include <tuple>

using m1tmc::test::require;

namespace {

using m1tmc::decode_packet_structure;
using m1tmc::get_play_packet_names;
using m1tmc::make_packet_template;
using m1tmc::packet_catalog;
using m1tmc::packet_catalog_structure;
using m1tmc::PacketCatalogEntry;
using m1tmc::PacketContext;
using m1tmc::PacketDirection;
using m1tmc::ProtocolState;
using m1tmc::StructuredDecodeStatus;
using std::byte;
using std::int32_t;
using std::set;
using std::size_t;
using std::string;
using std::tuple;
using std::vector;

PacketCatalogEntry find(const vector<PacketCatalogEntry>& entries, PacketDirection direction, const string& name) {
    const auto found = std::find_if(entries.begin(), entries.end(), [direction, &name](const auto& entry) {
        return entry.context.state == ProtocolState::Play && entry.context.direction == direction && entry.name == name;
    });

    require(found != entries.end(), "The requested test packet must exist in the catalog.");

    return *found;
}

void test_all_protocols() {
    for (const auto& protocol : m1tmc::supported_protocols()) {
        const auto entries = packet_catalog(protocol.version);
        set<tuple<ProtocolState, PacketDirection, int32_t>> identities;
        size_t play_count = 0;
        size_t templates = 0;
        for (const auto& entry : entries) {
            require(
                entry.context.protocol_version == protocol.version && identities.emplace(entry.context.state, entry.context.direction, entry.identifier).second,
                "Catalog identities must be unique within each protocol, phase and direction.");

            const auto fields = packet_catalog_structure(entry);

            require(!fields.empty() && fields.size() <= 257, "Every known type must have bounded layout information.");

            const auto packet = make_packet_template(entry);
            if (entry.context.state != ProtocolState::Play) {
                require(!packet, "Catalog browsing must not enable non-Play injection.");
                const auto preview = m1tmc::make_packet_preview(entry);
                const bool supported = entry.context.state == ProtocolState::Handshake || entry.context.state == ProtocolState::Status ||
                    entry.name == "set_compression" || (entry.context.state == ProtocolState::Configuration && entry.name == "custom_payload");
                require(preview.has_value() == supported, "Read-only previews must cover exactly the supported non-Play layouts.");
                if (preview) {
                    require(decode_packet_structure(*preview, entry.context).status == StructuredDecodeStatus::Complete,
                        "Every inspection preview must satisfy the real decoder without enabling injection templates.");
                }

                continue;
            }
            ++play_count;

            require(m1tmc::get_play_packet_name(entry.identifier, entry.context) == entry.name,
                "Catalog Play identities must use the selected protocol's name tables.");

            if (m1tmc::is_play_state_transition_packet(entry.identifier, entry.context)) {
                require(!packet, "State-transition templates must remain unavailable.");
            }
            if (packet) {
                ++templates;

                require(packet->identifier == entry.identifier && packet->payload.size() <= 65536, "Templates must preserve the selected ID and stay bounded.");
                require(decode_packet_structure(*packet, entry.context).status == StructuredDecodeStatus::Complete &&
                        m1tmc::validate_play_packet(*packet, entry.context).has_value(),
                    "Every offered template must fully decode and satisfy existing validation rules.");
            }
        }
        size_t expected = 0;
        for (const auto direction : {PacketDirection::ClientToServer, PacketDirection::ServerToClient}) {
            const PacketContext context{protocol.version, ProtocolState::Play, direction};
            for (const auto name : get_play_packet_names(context)) {
                expected += !name.empty();
            }
        }

        require(play_count == expected && templates > 0,
            "The catalog must include every bundled Play name and offer supported templates for every supported protocol.");
    }
}

void test_templates_and_unknown_contexts() {
    const auto entries = packet_catalog(m1tmc::MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8);
    const auto held = find(entries, PacketDirection::ClientToServer, "held_item_slot");
    const auto packet = make_packet_template(held);

    require(packet && packet->payload == vector<byte>{byte{0}, byte{0}}, "The slot template must have an explicit valid zero placeholder.");

    const auto edited = m1tmc::edit_packet_json(*packet, held.context, "{\"slotId\":5}");

    require(edited && *edited == vector<byte>{byte{0}, byte{5}}, "Catalog templates must work with the existing packet JSON editor.");

    for (const auto protocol : {47, 769, 772, 773}) {
        const auto catalog = packet_catalog(protocol);
        const auto slot = find(catalog, PacketDirection::ClientToServer, "held_item_slot");
        const auto defaults = make_packet_template(slot);
        require(defaults && defaults->payload == vector<byte>{byte{0}, byte{0}}, "Held slot defaults must be complete for each version's actual C2S identity.");
        require(m1tmc::edit_packet_field(*defaults, slot.context, "slotId=4") == vector<byte>{byte{0}, byte{4}},
            "Defaults must support strict native editing without raw initialization.");
    }
    const auto legacy = packet_catalog(47);
    const auto chat = find(legacy, PacketDirection::ClientToServer, "chat");
    const auto text = make_packet_template(chat);
    require(text && text->payload == vector<byte>{byte{0}}, "A supported string template must include its length prefix, even when empty.");
    const auto message = m1tmc::edit_packet_field(*text, chat.context, "message=\"hello\"");
    require(message && *message == vector<byte>{byte{5}, byte{'h'}, byte{'e'}, byte{'l'}, byte{'l'}, byte{'o'}},
        "A variable-length default must edit through the shared encoder.");
    const auto resource = find(legacy, PacketDirection::ClientToServer, "resource_pack_receive");
    auto response = *make_packet_template(resource);
    response.payload.back() = byte{1};
    const auto hash = m1tmc::edit_packet_field(response, resource.context, "hash=\"abc\"");
    require(hash && *hash == vector<byte>{byte{3}, byte{'a'}, byte{'b'}, byte{'c'}, byte{1}},
        "Changing a variable-length field must preserve the following field exactly.");

    const auto layout = packet_catalog_structure(held);

    require(std::ranges::any_of(layout, [](const string& line) { return line.contains("slotId: i16"); }),
        "Structure inspection must show named fields with their schema types.");
    require(!make_packet_template(find(entries, PacketDirection::ClientToServer, "chat_message")),
        "Signed and variable chat layouts must require an observed example.");
    require(!make_packet_template(find(entries, PacketDirection::ServerToClient, "custom_payload")),
        "Opaque channel content must not be invented by a generic template.");

    auto forged = held;
    forged.name = "not_the_selected_packet";

    require(!m1tmc::make_packet_preview(forged), "Preview construction must verify packet identity too.");
    require(!make_packet_template(forged), "Template construction must verify the name against protocol, direction and ID.");

    forged = held;
    forged.context.protocol_version = 999999;

    require(packet_catalog(999999).empty() && !make_packet_template(forged), "Unknown protocols must never reuse a known version's catalog or templates.");

    forged = held;
    forged.context.state = ProtocolState::Login;

    require(!make_packet_template(forged), "Non-Play context must remain read-only even with a known Play ID.");
}

}

int main() {
    test_all_protocols();
    test_templates_and_unknown_contexts();
}
