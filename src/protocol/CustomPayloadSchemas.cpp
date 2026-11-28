// SPDX-License-Identifier: MPL-2.0

#include "protocol/CustomPayloadSchemas.hpp"

#include "protocol/ProtocolVersion.hpp"

namespace m1tmc {

using std::nullopt;
using std::optional;
using std::string_view;

optional<string_view> find_custom_payload_schema(const PacketContext& context, string_view channel) {
    if (!supports_play_context(context)) {
        return nullopt;
    }

    const auto definition = get_protocol_definition(context.protocol_version);

    if (channel == definition->brand_channel) {
        return R"(["container",[{"name":"brand","type":"string"}]])";
    }

    return nullopt;
}

}
