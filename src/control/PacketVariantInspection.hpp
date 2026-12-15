// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "control/PacketVariation.hpp"

namespace m1tmc {

std::string describe_packet_variants(const PacketVariantBatch& batch);
std::string describe_packet_variant_changes(const PacketVariantBatch& batch, std::size_t index);
std::string describe_packet_variant_case(const PacketVariantBatch& batch, std::size_t index);

}
