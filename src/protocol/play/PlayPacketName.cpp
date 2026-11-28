// SPDX-License-Identifier: MPL-2.0

#include "protocol/play/PlayPacketName.hpp"

#include "protocol/ProtocolVersion.hpp"

#include <cstddef>

namespace m1tmc {

using std::int32_t;
using std::nullopt;
using std::optional;
using std::size_t;
using std::string_view;

optional<string_view> get_play_packet_name(int32_t packet_identifier, const PacketContext& context) {
    const auto names = get_play_packet_names(context);

    if (
        packet_identifier < 0 ||
        static_cast<size_t>(packet_identifier) >= names.size() ||
        names[packet_identifier].empty()
    ) {
        return nullopt;
    }

    return names[packet_identifier];
}

}
