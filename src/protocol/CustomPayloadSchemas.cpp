#include "protocol/CustomPayloadSchemas.hpp"

#include "protocol/versions/v772/PlayPacketDefinitions.hpp"

namespace m1tmc {

using std::nullopt;
using std::optional;
using std::string_view;

optional<string_view> find_custom_payload_schema(const PacketContext& context, string_view channel) {
    if (!v772::supports_play_context(context)) {
        return nullopt;
    }
    if (channel == "minecraft:brand") {
        return R"(["container",[{"name":"brand","type":"string"}]])";
    }
    return nullopt;
}

}
