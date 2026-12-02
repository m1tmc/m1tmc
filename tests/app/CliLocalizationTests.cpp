// SPDX-License-Identifier: MPL-2.0

#include "TestSupport.hpp"
#include "app/ProxyOptions.hpp"
#include "capture/CaptureComparison.hpp"
#include "capture/CaptureInspection.hpp"
#include "control/FingerprintInspection.hpp"
#include "control/PacketCampaignWorkspace.hpp"
#include "control/PacketInspection.hpp"
#include "control/PacketMutationArchive.hpp"
#include "control/PacketMutationInspection.hpp"
#include "protocol/StructuredPacketDecoder.hpp"
#include "research/FingerprintComparison.hpp"
#include "ui/localization/Localization.hpp"

#include <fstream>
#include <sstream>

namespace {

using m1tmc::Localization;
using m1tmc::community_messages;
using m1tmc::test::require;

void test_cli_reports() {
    const auto directory = m1tmc::test::temporary_directory("m1tmc-cli-localization-");

    {
        std::ofstream output(directory / "test.json", std::ios::binary);
        output << R"({
            "language": "test",
            "plural_rule": "one-other",
            "messages": {
                "cli.mutation.summary": {
                    "one": "Un cas {count}, refusés {rejected}. 世界\n",
                    "other": "Cas {count}, refusés {rejected}. café\n"
                },
                "cli.campaign.comparison": "Après {after}, avant {before}. 世界\n",
                "cli.fingerprint.comparison.title": "Comparaison café 世界\n",
                "cli.fingerprint.packet.status_json": "JSON original 世界:\n",
                "cli.packet.name": "Nom: {name}\n",
                "cli.packet.structure_complete": "Structure 世界 {consumed}/{bytes}\n",
                "cli.packet.changed_fields": {
                    "one": "{count} champ changé.\n",
                    "other": "{count} champs changés.\n"
                },
                "cli.capture.options.unknown": "Option inconnue: {option} 世界",
                "cli.capture.help": "Capture café\n"
            }
        })";
    }

    const m1tmc::PacketMutationSource source{
        1,
        82,
        {772, m1tmc::ProtocolState::Play, m1tmc::PacketDirection::ClientToServer},
        {52, {std::byte{0}, std::byte{2}}}
    };
    const auto recipe = m1tmc::parse_packet_mutation_recipe("field slotId 0");
    const auto batch = m1tmc::generate_packet_mutations(source, *recipe);
    require(batch.has_value(), "The CLI fixture must create one valid mutation case.");

    const m1tmc::PacketCampaignSettings settings{*recipe, {1, 1, 250, 7500, 500}};
    const auto english_settings = m1tmc::serialize_packet_campaign_settings(settings);
    const auto english_mutations = m1tmc::serialize_packet_mutations(*batch);
    const auto english_report = m1tmc::describe_packet_mutations(*batch);

    community_messages() = Localization("test", directory);
    require(community_messages().warning().empty(), "The partial CLI catalog must load successfully.");
    require(m1tmc::describe_packet_mutations(*batch).contains("Un cas 1, refusés 0. 世界\n"), "CLI reports must choose the translated singular form and substitute counts.");

    const auto multiple_recipe = m1tmc::parse_packet_mutation_recipe("field slotId 0,1");
    const auto multiple = m1tmc::generate_packet_mutations(source, *multiple_recipe);
    require(m1tmc::describe_packet_mutations(*multiple).contains("Cas 2, refusés 0. café\n"), "CLI reports must choose the translated plural form.");
    require(m1tmc::serialize_packet_campaign_settings(settings) == english_settings, "Locale selection must preserve campaign settings JSON exactly.");
    require(m1tmc::serialize_packet_mutations(*batch) == english_mutations, "Locale selection must preserve mutation archives and generated case identity exactly.");

    const auto case_report = m1tmc::describe_packet_mutation_case(*batch, 1);
    require(case_report.contains("Nom: held_item_slot\n") && case_report.contains("offset 1: 02 -> 00"), "Translated labels must preserve packet names and positional byte evidence.");
    require(m1tmc::compare_packet_fields(source.packet, source.context, *batch->cases.front().packet, source.context).contains("1 champ changé.\n"), "Named-field summaries must use the translated plural message.");

    m1tmc::PacketCampaignSnapshot before;
    m1tmc::PacketCampaignSnapshot after;
    before.run_id = 7;
    after.run_id = 9;
    require(m1tmc::describe_packet_campaign_comparison(before, after).starts_with("Après 9, avant 7. 世界\n"), "Campaign reports must allow translated parameter reordering.");

    m1tmc::StructuredPacket decoded;
    decoded.status = m1tmc::StructuredDecodeStatus::Complete;
    decoded.consumed = 2;
    m1tmc::PacketField field;
    field.name = "sample";
    field.type = "pstring";
    field.value = "café\x1b";
    decoded.fields.push_back(field);
    const auto display_text = [](std::string_view value) { return m1tmc::capture_display_text(value, true); };
    const auto structure = m1tmc::describe_packet_structure(decoded, 2, display_text);
    require(structure.starts_with("Structure 世界 2/2\n") && structure.contains("caf\\xc3\\xa9\\x1b"), "Capture details must preserve translated Unicode while escaping raw field data.");

    m1tmc::FingerprintEvidence evidence;
    evidence.first.context.state = m1tmc::ProtocolState::Status;
    evidence.sample.payload = m1tmc::test::encode_minecraft_string("{\"description\":\"server data\"}");
    const auto evidence_report = m1tmc::describe_fingerprint_packet(evidence);
    require(evidence_report.contains("JSON original 世界:\n") && evidence_report.contains("server data"), "Fingerprint packet descriptions must localize labels while retaining server JSON.");

    const m1tmc::FingerprintComparison comparison{};
    require(m1tmc::describe_fingerprint_comparison(comparison).starts_with("Comparaison café 世界\n"), "Saved fingerprint reports must use the selected presentation catalog.");

    std::istringstream input;
    std::ostringstream output;
    std::ostringstream errors;
    const std::string_view arguments[]{"unused", "--café", "value"};
    require(m1tmc::run_capture_inspection(arguments, output, errors) == 1, "Invalid capture options must retain exit status 1.");
    require(output.str().empty() && errors.str() == "Option inconnue: --caf\\xc3\\xa9 世界\nCapture café\n", "CLI errors must preserve translated Unicode while escaping untrusted option bytes exactly once.");

    community_messages() = Localization();
    require(m1tmc::describe_packet_mutations(*batch) == english_report, "Restoring English must restore the exact report bytes.");
    std::filesystem::remove_all(directory);
}

}

int main() {
    return m1tmc::test::run([] {
        test_cli_reports();
        return 0;
    });
}
