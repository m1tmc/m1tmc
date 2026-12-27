// SPDX-License-Identifier: MPL-2.0

#include "capture/CaptureProfile.hpp"

#include "capture/CaptureAnalysis.hpp"
#include "capture/CaptureInput.hpp"
#include "control/ProgramValue.hpp"
#include "protocol/StructuredPacketDecoder.hpp"
#include "protocol/play/PlayPacketName.hpp"

#include <map>
#include <set>
#include <stdexcept>

namespace m1tmc {

namespace {

using nlohmann::json;
using std::string;
using std::uint64_t;

struct PacketSeries {
    std::int32_t identifier = 0;
    uint64_t count = 0;
    uint64_t bytes = 0;
    uint64_t first = 0;
    uint64_t last = 0;
    uint64_t decoded = 0;
    bool limited = false;
    std::size_t structure_bytes = 0;
    std::set<string> fields;
};

class Profile {
public:
    void observe(const CaptureRecord& record) {
        if (record.event != "play_packet_processed" || record.context.state != ProtocolState::Play || !record.original) {
            return;
        }

        const auto elapsed = record.fields.at("elapsed_us").get<uint64_t>();
        const auto generation = record.fields.value("protocol_generation", json{});
        if (!sequence) {
            session = record.session;
            protocol = record.context.protocol_version;
            first = elapsed;
            this->generation = generation;
        }
        if (session != record.session || protocol != record.context.protocol_version || this->generation != generation) {
            throw std::invalid_argument("Select one continuous Play session per recording.");
        }
        if (record.sequence <= sequence || elapsed < last) {
            throw std::invalid_argument("Recording sequence or observation time moved backwards.");
        }
        sequence = record.sequence;
        last = elapsed;
        if (record.fields.at("dropped_events_before") != 0) {
            ++gaps;
        }

        const auto observation = capture_observation(record);
        analysis.add(observation);
        const auto name = get_play_packet_name(observation.identifier, record.context);
        const string direction = record.context.direction == PacketDirection::ClientToServer ? "c2s " : "s2c ";
        const auto key = direction + (name ? string(*name) : std::to_string(protocol) + "#" + std::to_string(observation.identifier));
        if (order.size() + 1 == analysis.totals().received && order.size() < 128 && order_bytes + key.size() + 3 <= 4000) {
            order_bytes += key.size() + 3;
            order.push_back(key);
        }
        auto& type = series[key];
        if (series.size() > 512 || analysis.incomplete()) {
            throw std::invalid_argument("Recording exceeds the packet group or byte total limit. Select a smaller recording.");
        }
        if (!type.count) {
            type.identifier = observation.identifier;
            type.first = elapsed;
        }
        ++type.count;
        type.last = elapsed;
        type.bytes += observation.payload_size;

        if (observation.has_payload && observation.payload_size <= 65536 && name &&
            (!record.fields.contains("decode_error") || record.fields.at("decode_error").is_null())) {
            const auto decoded = decode_packet_structure({observation.identifier, *record.original->payload}, record.context);
            if (decoded.status == StructuredDecodeStatus::Complete) {
                ++type.decoded;
                collect(type, decoded.fields, {});
            }
        }
    }

    json finish() const {
        const auto& total = analysis.totals();
        if (!total.received) {
            throw std::invalid_argument("No original Play observations in this recording.");
        }
        const auto duration = last - first;
        json packets = json::object();
        for (const auto& [key, type] : series) {
            auto& row = packets[key];
            row = {
                {"id", type.identifier}, {"count", type.count}, {"bytes", type.bytes},
                {"packetPercent", 100.0 * type.count / total.received},
                {"meanBytes", double(type.bytes) / type.count},
                {"firstUs", type.first - first}, {"lastUs", type.last - first},
                {"decoded", type.decoded}, {"fieldsLimited", type.limited}, {"structure", type.fields}
            };
            if (duration) {
                row["perSecond"] = 1000000.0 * type.count / duration;
            }
            if (type.count > 1) {
                row["meanIntervalMs"] = (type.last - type.first) / (1000.0 * (type.count - 1));
            }
        }

        return {
            {"protocol", protocol},
            {"activity", {
                {"packets", total.received}, {"bytes", total.bytes}, {"elapsedUs", duration},
                {"metadataOnly", total.metadata}, {"gaps", gaps}, {"errors", total.errors}
            }},
            {"order", order}, {"orderLimited", total.received > order.size()}, {"types", std::move(packets)}
        };
    }

private:
    void collect(PacketSeries& type, const std::vector<PacketField>& fields, const string& prefix) {
        for (const auto& field : fields) {
            const auto path = packet_field_path(prefix, field.name.starts_with("[") ? "[]" : field.name);
            auto entry = path + " " + field.type;
            if (type.fields.contains(entry)) {
                collect(type, field.children, path);
                continue;
            }
            if (type.fields.size() >= 128 || entry.size() > 256 || entry.size() > field_budget || type.structure_bytes + entry.size() + 3 > 3600) {
                type.limited = true;
                return;
            }
            type.structure_bytes += entry.size() + 3;
            field_budget -= entry.size();
            type.fields.insert(std::move(entry));
            collect(type, field.children, path);
        }
    }

    CaptureAnalysis analysis;
    std::map<string, PacketSeries> series;
    std::vector<string> order;
    std::size_t order_bytes = 0;
    std::size_t field_budget = 96 * 1024;
    std::int32_t protocol = 0;
    string session;
    json generation;
    uint64_t sequence = 0;
    uint64_t first = 0;
    uint64_t last = 0;
    uint64_t gaps = 0;
};

}

std::expected<json, string> capture_profile(const std::filesystem::path& path, std::stop_token stop) {
    std::error_code error;
    const auto bytes = std::filesystem::file_size(path, error);
    if (error || bytes > 512 * 1024 * 1024) {
        return std::unexpected("Select a readable capture of up to 512 MiB.");
    }

    try {
        const auto modified = std::filesystem::last_write_time(path);
        CaptureInput input(path);
        Profile profile;
        const auto stats = scan_capture(input, [&](const CaptureRecord& record, const CaptureRecordLocation& location) {
            if (location.line > 250000 || location.offset + location.length > bytes) {
                throw std::invalid_argument("Recording exceeds 250000 lines or grew during the scan. Use a completed recording within the limit.");
            }
            profile.observe(record);
        }, [](auto, auto) {
            throw std::invalid_argument("The recording contains an invalid entry.");
        }, stop);

        if (stats.cancelled || stop.stop_requested()) {
            return std::unexpected("Recording analysis cancelled.");
        }
        if (stats.io_error || stats.invalid || std::filesystem::file_size(path, error) != bytes || error ||
            std::filesystem::last_write_time(path) != modified) {
            return std::unexpected("The recording changed or could not be read.");
        }
        auto result = profile.finish();
        if (result.dump().size() > 256 * 1024 || !validate_program_native_value(result)) {
            return std::unexpected("Recording profile is too large. Select a shorter recording.");
        }
        return result;
    } catch (const std::exception& exception) {
        return std::unexpected(exception.what());
    }
}

}
