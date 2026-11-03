// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "control/PacketMutation.hpp"

namespace m1tmc {

std::string describe_packet_mutations(const PacketMutationBatch& batch);
std::string describe_packet_mutation_changes(const PacketMutationBatch& batch, std::size_t index);
std::string describe_packet_mutation_case(const PacketMutationBatch& batch, std::size_t index);

}
