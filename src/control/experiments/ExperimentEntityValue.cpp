// SPDX-License-Identifier: MPL-2.0

#include "control/ExperimentValue.hpp"

#include "control/ExperimentScript.hpp"
#include "research/EntityGeometry.hpp"
#include "research/EntityTracker.hpp"

#include <charconv>
#include <cmath>
#include <limits>

namespace m1tmc {

using std::expected;
using std::string;
using std::string_view;
using std::unexpected;

bool experiment_entity_reference(const nlohmann::json& value) {
    if (!value.is_object() ||
        value.size() != 7 ||
        value.value("kind", nlohmann::json{}) != "entity_reference" ||
        !value.contains("entityId") ||
        !value["entityId"].is_number_integer() ||
        (value["entityId"].is_number_unsigned() && value["entityId"].get<std::uint64_t>() > std::numeric_limits<std::int32_t>::max()) ||
        value["entityId"] < std::numeric_limits<std::int32_t>::min() ||
        value["entityId"] > std::numeric_limits<std::int32_t>::max() ||
        !value.contains("localPlayer") ||
        !value["localPlayer"].is_boolean() ||
        !value.contains("session") ||
        !value["session"].is_string() ||
        value["session"].get_ref<const string&>().empty() ||
        value["session"].get_ref<const string&>().size() > 512) {
        return false;
    }

    for (const auto* key : {"world", "lifetime", "protocolGeneration"}) {
        if (!value.contains(key) || !value[key].is_string()) {
            return false;
        }

        const auto& text = value[key].get_ref<const string&>();
        std::uint64_t number = 0;
        const auto parsed = std::from_chars(text.data(), text.data() + text.size(), number);

        if (parsed.ec != std::errc{} ||
            parsed.ptr != text.data() + text.size() ||
            std::to_string(number) != text ||
            (string_view(key) == "lifetime" && !number)) {
            return false;
        }
    }

    return true;
}

expected<nlohmann::json, string> experiment_entity_value(const EntityRecord& entity) {
    using nlohmann::json;
    if (entity.state != EntityState::Spawned && entity.state != EntityState::ReferenceOnly) {
        return unexpected("The referenced entity is no longer active. Select a current entity in World.");
    }

    json result{
        {"entityId", entity.id},
        {"lifetime", std::to_string(entity.generation)},
        {"world", std::to_string(entity.world)},
        {"localPlayer", entity.local_player},
        {"protocolVersion", entity.protocol},
        {"sequence", std::to_string(entity.last_sequence)},
        {"firstSequence", std::to_string(entity.first_sequence)},
        {"source", "latest tracked observation"},
        {"observations", json::object()},
        {"observationsAreSummaries", true},
        {"omittedObservations", entity.omitted_observations}
    };

    if (entity.uuid) {
        result["uuid"] = *entity.uuid;
    }
    if (entity.name) {
        result["name"] = *entity.name;
    }
    if (entity.type_id) {
        result["typeId"] = *entity.type_id;
    }
    if (entity.type_name) {
        result["typeName"] = *entity.type_name;
    }

    result["serverReportedLatency"] = {{"available", entity.player_latency && !entity.player_latency->stale}, {"source", "server player_info"}};

    if (entity.player_latency) {
        auto& latency = result["serverReportedLatency"];
        latency["stale"] = entity.player_latency->stale;
        latency["sequence"] = std::to_string(entity.player_latency->sequence);
        latency["elapsedUs"] = std::to_string(entity.player_latency->elapsed_us);

        if (!entity.player_latency->stale) {
            latency["milliseconds"] = entity.player_latency->milliseconds;
        }
    }

    const auto& position = entity.position;
    const bool available = position &&
        entity.position_issue.empty() &&
        std::isfinite(position->x) &&
        std::isfinite(position->y) &&
        std::isfinite(position->z);

    result["positionAvailable"] = available;

    if (available) {
        result["positionIssue"] = "";
    } else if (entity.position_issue.empty()) {
        result["positionIssue"] = "Position has not been observed.";
    } else {
        result["positionIssue"] = entity.position_issue;
    }

    if (available) {
        result["position"] = {position->x, position->y, position->z};
        result["positionObservation"] = {
            {"sequence", std::to_string(position->sequence)},
            {"anchorSequence", std::to_string(position->anchor_sequence)},
            {"elapsedUs", std::to_string(position->elapsed_us)},
            {"packet", position->packet_name},
            {"direction", position->direction == PacketDirection::ClientToServer ? "c2s" : "s2c"},
            {"accumulated", position->relative}
        };
    }

    if (const auto geometry = observed_entity_geometry(entity)) {
        result["dimensions"] = {{"width", geometry->width}, {"height", geometry->height}, {"adjusted", geometry->adjusted}, {"evidence", geometry->evidence}};

        if (geometry->scale) {
            result["dimensions"]["scale"] = *geometry->scale;
        }
    }

    if (entity.pose) {
        result["pose"] = {{"available", !entity.pose->stale}, {"stale", entity.pose->stale}, {"sequence", std::to_string(entity.pose->sequence)}};

        if (!entity.pose->stale) {
            result["pose"]["value"] = entity.pose->value;
        }
    }

    const auto& rotation = entity.rotation;
    if (rotation.body_yaw) {
        result["bodyYaw"] = *rotation.body_yaw;
    }
    if (rotation.pitch) {
        result["pitch"] = *rotation.pitch;
    }
    if (rotation.head_yaw && !rotation.head_stale) {
        result["headYaw"] = *rotation.head_yaw;
    }

    for (const auto& [key, observation] : entity.observations) {
        json item{
            {"available", !observation.stale},
            {"stale", observation.stale},
            {"sequence", std::to_string(observation.sequence)},
            {"elapsedUs", std::to_string(observation.elapsed_us)},
            {"packet", observation.packet_name}
        };

        if (!observation.stale) {
            item["value"] = observation.value;
        }

        result["observations"][key] = std::move(item);
    }

    try {
        if (result.dump().size() > MAXIMUM_SCRIPT_INPUT_BYTES) {
            return unexpected("Entity state exceeds the native value budget.");
        }
    } catch (const json::exception&) {
        return unexpected("Entity state contains invalid observation text and is unavailable.");
    }

    return result;
}

}
