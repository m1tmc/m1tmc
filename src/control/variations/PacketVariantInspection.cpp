// SPDX-License-Identifier: MPL-2.0

#include "control/PacketVariantInspection.hpp"

#include "control/PacketInspection.hpp"
#include "ui/localization/Localization.hpp"

#include <sstream>

namespace m1tmc {

using std::ostringstream;
using std::size_t;
using std::string;

string describe_packet_variants(const PacketVariantBatch& batch) {
    size_t rejected = 0;

    for (const auto& item : batch.cases) {
        if (item.status == PacketVariantStatus::Rejected) {
            ++rejected;
        }
    }

    const auto& source = batch.source;
    const auto direction = source.context.direction == PacketDirection::ClientToServer ? "c2s" : "s2c";
    ostringstream output;
    output << community_messages().text("cli.mutation.source", {
        {"id", batch.id},
        {"draft_id", std::to_string(source.draft_id)},
        {"source_sequence", std::to_string(source.source_sequence)},
        {"direction", direction},
        {"name", packet_name(source.packet, source.context)},
        {"bytes", std::to_string(source.packet.payload.size())},
        {"recipe", packet_variation_settings_text(batch.recipe)}
    });
    output << community_messages().text("cli.mutation.summary", {{"rejected", std::to_string(rejected)}}, batch.cases.size());

    for (const auto& item : batch.cases) {
        output << item.index << ' ' << packet_variant_status_name(item.status) << ' ' << item.change;

        if (item.packet) {
            output << " | " << item.packet->payload.size() << "B";
        } else {
            output << community_messages().text("cli.mutation.no_payload");
        }

        output << '\n';
    }

    return output.str();
}

string describe_packet_variant_changes(const PacketVariantBatch& batch, size_t index) {
    if (!index || index > batch.cases.size()) {
        return community_messages().text("cli.mutation.absent");
    }

    const auto& item = batch.cases[index - 1];
    ostringstream output;
    output << community_messages().text("cli.mutation.case", {
        {"index", std::to_string(item.index)},
        {"change", item.change},
        {"reason", item.status == PacketVariantStatus::Validated ? community_messages().text("cli.mutation.validated") : item.reason}
    });

    if (!item.packet) {
        return output.str() + community_messages().text("cli.mutation.no_variant");
    }

    output << community_messages().text("cli.mutation.payload_changes", {
        {"original", std::to_string(batch.source.packet.payload.size())},
        {"variant", std::to_string(item.packet->payload.size())}
    }) << '\n';
    output << compare_packet_fields(batch.source.packet, batch.source.context, *item.packet, batch.source.context);

    return output.str();
}

string describe_packet_variant_case(const PacketVariantBatch& batch, size_t index) {
    if (!index || index > batch.cases.size()) {
        return community_messages().text("cli.mutation.absent");
    }

    const auto& item = batch.cases[index - 1];
    ostringstream output;
    output << community_messages().text("cli.mutation.case_details", {
        {"id", batch.id},
        {"index", std::to_string(item.index)},
        {"change", item.change},
        {"status", packet_variant_status_name(item.status)},
        {"reason", item.reason},
        {"packet", describe_packet(batch.source.packet, batch.source.context)}
    });

    if (item.packet) {
        output << compare_packet_fields(batch.source.packet, batch.source.context, *item.packet, batch.source.context);
        output << community_messages().text("cli.mutation.candidate", {
            {"packet", describe_packet(*item.packet, batch.source.context)},
            {"changes", compare_packet_payloads(batch.source.packet.payload, item.packet->payload, "source", "variant")}
        });
    } else {
        output << community_messages().text("cli.mutation.no_candidate");
    }

    output << community_messages().text("cli.mutation.nothing_sent");

    return output.str();
}

}
