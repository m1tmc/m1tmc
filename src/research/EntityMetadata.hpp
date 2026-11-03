// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "research/EntityTracker.hpp"
#include "protocol/StructuredPacketDecoder.hpp"

namespace m1tmc {

std::optional<EntityObservationMeaning> interpret_entity_metadata(std::int32_t protocol, std::string_view type, std::string_view name,
    std::string_view serializer, const PacketField& value, const std::map<std::string, std::vector<std::string>>& registries);

}
