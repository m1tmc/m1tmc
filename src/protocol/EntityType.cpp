#include "protocol/EntityType.hpp"
#include "protocol/ProtocolVersion.hpp"
#include "EntityTypeData.hpp"

#include <nlohmann/json.hpp>

namespace m1tmc {

using nlohmann::json;
using std::int32_t;
using std::optional;
using std::string;
using std::string_view;
using std::to_string;

optional<string_view> get_entity_type_name(int32_t protocol, int32_t identifier, bool object_spawn) {
    if (identifier < 0 || !get_protocol_definition(protocol)) {
        return {};
    }
    static const auto data = json::parse(protocol_data::ENTITY_TYPES);
    const auto version = data.at("protocols").find(to_string(protocol));
    if (version == data.at("protocols").end()) {
        return {};
    }
    const auto& registry = data.at("registries").at(version->get_ref<const string&>());
    const auto& names = registry.at(object_spawn && !registry.at("objects").empty() ? "objects" : "entities");
    const auto found = names.find(to_string(identifier));
    return found == names.end() ? optional<string_view>{} : found->get_ref<const string&>();
}

}
