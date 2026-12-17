// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "protocol/StructuredPacketDecoder.hpp"

#include <limits>

namespace m1tmc {

struct ObservedStack {
    std::int32_t identifier;
    std::int32_t quantity;
};

inline std::optional<ObservedStack> observed_stack(const PacketField& slot) {
    const auto* present = find_field_in_anonymous_groups(slot.children, "present");
    if (present && present->integer == 0) {
        return ObservedStack{-1, 0};
    }

    if (const auto* value = find_field_in_anonymous_groups(slot.children, "value"); present && value) {
        return observed_stack(*value);
    }

    const auto* count = find_field_in_anonymous_groups(slot.children, "itemCount");
    const auto* id = find_field_in_anonymous_groups(slot.children, "itemId");
    if (!id) {
        id = find_field_in_anonymous_groups(slot.children, "blockId");
    }

    if ((id && id->integer == -1) || (count && count->integer == 0)) {
        return ObservedStack{-1, 0};
    }

    const auto maximum = std::numeric_limits<std::int32_t>::max();
    if (!id || !id->integer || *id->integer < 0 || *id->integer > maximum ||
        !count || !count->integer || *count->integer <= 0 || *count->integer > maximum) {
        return {};
    }
    return ObservedStack{static_cast<std::int32_t>(*id->integer), static_cast<std::int32_t>(*count->integer)};
}

}
