// SPDX-License-Identifier: MPL-2.0

#include "control/PacketMutationInspection.hpp"

#include "control/PacketInspection.hpp"

#include <sstream>

namespace m1tmc {

using std::ostringstream;
using std::size_t;
using std::string;

string describe_packet_mutations(const PacketMutationBatch& batch) {
    size_t rejected = 0;

    for (const auto& item : batch.cases) {
        if (item.status == PacketMutationStatus::Rejected) {
            ++rejected;
        }
    }

    const auto& source = batch.source;
    const auto direction = source.context.direction == PacketDirection::ClientToServer ? "c2s" : "s2c";
    ostringstream output;
    output << "Mutation batch " << batch.id << "\nSource draft " << source.draft_id << ", sequence " << source.source_sequence << ", " << direction << ", "
           << packet_name(source.packet, source.context) << ", " << source.packet.payload.size()
           << " bytes\nRecipe: " << packet_mutation_recipe_text(batch.recipe) << '\n';
    output << batch.cases.size() << " cases, " << rejected
           << " rejected. Source snapshot retained; later draft edits do not change these cases. Nothing sent.\n";

    for (const auto& item : batch.cases) {
        output << item.index << ' ' << packet_mutation_status_name(item.status) << ' ' << item.change;

        if (item.packet) {
            output << " | " << item.packet->payload.size() << "B";
        } else {
            output << " | no encoded payload";
        }

        output << '\n';
    }

    return output.str();
}

string describe_packet_mutation_changes(const PacketMutationBatch& batch, size_t index) {
    if (!index || index > batch.cases.size()) {
        return "Case does not exist in the current mutation batch.";
    }

    const auto& item = batch.cases[index - 1];
    ostringstream output;
    output << "Case " << item.index << " | " << item.change << '\n' << item.reason << '\n';

    if (!item.packet) {
        return output.str() + "No encoded variant. This case cannot be sent.";
    }

    output << compare_packet_fields(batch.source.packet, batch.source.context, *item.packet, batch.source.context);
    output << "Payload changes (positional offsets):\n" << compare_packet_payloads(batch.source.packet.payload, item.packet->payload, "original", "candidate");

    return output.str();
}

string describe_packet_mutation_case(const PacketMutationBatch& batch, size_t index) {
    if (!index || index > batch.cases.size()) {
        return "Case does not exist in the current mutation batch.";
    }

    const auto& item = batch.cases[index - 1];
    ostringstream output;
    output << "Case " << batch.id << ':' << item.index << "\n"
           << item.change << " | " << packet_mutation_status_name(item.status) << "\n"
           << item.reason << "\nSource:\n"
           << describe_packet(batch.source.packet, batch.source.context);

    if (item.packet) {
        output << "\nCandidate:\n"
               << describe_packet(*item.packet, batch.source.context) << '\n'
               << compare_packet_payloads(batch.source.packet.payload, item.packet->payload, "source", "candidate");
    } else {
        output << "\nNo candidate bytes could be encoded. Source is unchanged.";
    }

    output << "\nNothing sent.";

    return output.str();
}

}
