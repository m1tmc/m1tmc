#include "protocol/CustomPayloadSchemas.hpp"
#include "protocol/versions/v772/PlayPacketDefinitions.hpp"

#include <array>

namespace m1tmc {

using std::optional;
using std::string_view;

optional<string_view> find_custom_payload_schema(const PacketContext& context, string_view channel) {
    if (!v772::supports_play_context(context)) return std::nullopt;
    struct Entry { string_view channel; string_view schema; };
    static constexpr std::array entries{
        Entry{"minecraft:brand", R"(["container",[{"name":"brand","type":"string"}]])"}
    };
    for (const auto& entry : entries) if (entry.channel == channel) return entry.schema;
    return std::nullopt;
}

}
