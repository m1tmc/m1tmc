// SPDX-License-Identifier: MPL-2.0

#include "control/WorldVisual.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <stdexcept>

namespace m1tmc {

using nlohmann::json;
using std::string;
using std::string_view;

bool world_visual_operation(string_view operation) {
    return operation == "virtual_entity" || operation == "hologram" || operation == "waypoint" ||
        operation == "marker" || operation == "path" || operation == "trajectory" || operation == "region" ||
        operation == "ghost" || operation == "remove_visual" || operation == "clear_visuals";
}

json world_visual_defaults(string_view operation) {
    if (operation == "clear_visuals") {
        return json::object();
    }
    if (operation == "remove_visual") {
        return {{"id", "guide"}};
    }

    json value{{"id", operation}, {"relative", false}, {"offset", {0, 0, 0}}};
    if (operation != "region" && operation != "path" && operation != "ghost") {
        value["position"] = {0, 0, 0};
    }
    if (operation != "hologram") {
        value["block"] = "sea_lantern";
    }
    if (operation == "virtual_entity") {
        value["dimensions"] = {1, 1, 1};
        value["yaw"] = 0;
        value["block"] = "diamond_block";
    } else if (operation == "marker") {
        value["height"] = 2;
        value["width"] = 0.12;
    } else if (operation == "region") {
        value["minimum"] = {0, 0, 0};
        value["maximum"] = {5, 2, 4};
        value["width"] = 0.06;
    } else if (operation == "path") {
        value["points"] = {{0, 0, 0}, {2, 1, 0}, {2, 1, 3}, {4, 0, 4}};
        value["width"] = 0.12;
    } else if (operation == "trajectory") {
        value["velocity"] = {0.5, 0.6, 0};
        value["steps"] = 24;
        value["gravity"] = 0.05;
        value["width"] = 0.08;
    } else if (operation == "ghost") {
        value["frames"] = {{0, 0, 0, 0}, {700, 2, 1, 0}, {1400, 4, 0, 1}, {2200, 6, 0, 3}};
        value["time_ms"] = 0;
        value["loop"] = false;
        value["glow"] = true;
        value["block"] = "cyan_stained_glass";
    } else if (operation == "hologram" || operation == "waypoint") {
        value["text"] = {{"text", operation == "waypoint" ? "Checkpoint" : "Welcome"}, {"color", "aqua"}};
        value["scale"] = 1.25;
        value["through"] = operation == "waypoint";
        if (operation == "hologram") {
            value["rows"] = json::array();
        }
    }
    return value;
}

namespace {

void require(bool valid, string_view message) {
    if (!valid) {
        throw std::invalid_argument(string(message));
    }
}

double number(const json& value, double minimum, double maximum, string_view message) {
    require(value.is_number(), message);
    const auto result = value.get<double>();
    require(std::isfinite(result) && result >= minimum && result <= maximum, message);
    return result;
}

EffectPosition position(const json& point) {
    require(point.is_array() && point.size() == 3, "Use three coordinates in X, Y, Z order.");
    EffectPosition result;
    for (int i = 0; i < 3; ++i) {
        result[i] = number(point[i], -30000000, 30000000, "Use finite coordinates within 30000000 blocks of zero.");
    }
    return result;
}

double time_ms(const json& value) {
    return number(value, 0, 86400000, "Use a playback time from 0 to 86400000 milliseconds.");
}

double validate_frames(const json& frames) {
    require(frames.is_array() && frames.size() <= 1024, "Use a list of up to 1024 movement samples.");
    double previous = -1;
    for (const auto& frame : frames) {
        require(frame.is_array() && frame.size() == 4, "Each movement sample needs milliseconds, X, Y and Z.");
        const double time = time_ms(frame[0]);
        require(time > previous, "Movement times must increase.");
        previous = time;
        position({frame[1], frame[2], frame[3]});
    }
    return previous;
}

EffectPosition add(EffectPosition point, const EffectPosition& delta) {
    for (int i = 0; i < 3; ++i) {
        point[i] += delta[i];
    }
    return point;
}

double playback_time(const json& frames, double milliseconds, bool loop) {
    const double duration = validate_frames(frames);
    require(!frames.empty(), "Record at least one sample before playback.");
    time_ms(milliseconds);
    return loop && duration > 0 ? std::fmod(milliseconds, duration) : milliseconds;
}

EffectPosition sample_position(const json& frames, double milliseconds) {
    const auto upper = std::ranges::upper_bound(frames, milliseconds, {}, [](const json& frame) { return frame[0].get<double>(); });
    const auto& left = upper == frames.begin() ? frames.front() : *std::prev(upper);
    const auto& right = upper == frames.end() ? frames.back() : *upper;
    const auto start = left[0].get<double>();
    const auto fraction = &left == &right ? 0 : (milliseconds - start) / (right[0].get<double>() - start);
    EffectPosition point;
    for (int i = 0; i < 3; ++i) {
        point[i] = std::lerp(left[i + 1].get<double>(), right[i + 1].get<double>(), fraction);
    }
    return point;
}

void pose_ghost(std::vector<WorldDisplay>& parts, const json& settings, const EffectPosition& origin) {
    const auto& frames = settings.at("frames");
    const auto time = playback_time(frames, time_ms(settings.at("time_ms")), settings.at("loop"));
    const auto point = sample_position(frames, time);
    const auto feet = add(origin, point);
    const auto before = sample_position(frames, time - 100);
    const auto after = sample_position(frames, time + 100);
    const auto dx = after[0] - before[0];
    const auto dz = after[2] - before[2];
    const auto travel = std::hypot(dx, dz);

    double distance = 0;
    double heading = 0;
    for (std::size_t i = 1; i < frames.size() && frames[i - 1][0].get<double>() < time; ++i) {
        const auto& previous = frames[i - 1];
        const auto& next = frames[i];
        const bool partial = next[0].get<double>() > time;
        const double x = (partial ? point[0] : next[1].get<double>()) - previous[1].get<double>();
        const double z = (partial ? point[2] : next[3].get<double>()) - previous[3].get<double>();
        const auto length = std::hypot(x, z);
        if (length > 0.0001) {
            distance += length;
            heading = std::atan2(x, z);
        }
    }
    if (travel > 0.001) {
        heading = std::atan2(dx, dz);
    }

    const bool running = time >= frames.front()[0].get<double>() && time < frames.back()[0].get<double>();
    const double stride = running ? std::min(1.0, travel / 1.05) : 0;
    const double swing = 0.84 * stride * std::sin(distance * 1.65);
    const double lift = running ? std::clamp((after[1] - before[1]) * 0.45, -0.3, 0.3) : 0;
    const double hips = 0.71 - 0.08 * std::abs(swing);
    const double forward = std::sin(heading);
    const double right = std::cos(heading);
    const double half_sin = std::sin(heading / 2);
    const double half_cos = std::cos(heading / 2);
    const auto part = [&](double side, double y, double z, EffectPosition size, double pitch) {
        auto& display = parts.emplace_back();
        display.position = add(feet, {side * right + z * forward, y, z * right - side * forward});
        display.scale = size;
        const auto a = std::sin(pitch / 2);
        const auto b = std::cos(pitch / 2);
        display.rotation = {half_cos * a, half_sin * b, -half_sin * a, half_cos * b};
        display.block = settings.at("block");
        display.glow = settings.at("glow");
        display.smooth = true;
    };
    const auto lean = stride * 0.12;
    part(0, hips + 0.91, 0.66 * std::sin(lean), {0.5, 0.5, 0.5}, -lift * 0.4);
    part(0, hips + 0.33, 0.33 * std::sin(lean), {0.5, 0.66, 0.26}, lean);
    for (const int side : {-1, 1}) {
        const double arm = -side * swing - lift;
        const double leg = side * swing + lift * 0.5;
        part(side * 0.375, hips + 0.55 - 0.24 * std::cos(arm), 0.55 * std::sin(lean) - 0.24 * std::sin(arm), {0.24, 0.7, 0.25}, arm);
        part(side * 0.125, hips - 0.35 * std::cos(leg), -0.35 * std::sin(leg), {0.24, 0.7, 0.25}, leg);
    }
}

}

json record_movement(json frames, const json& milliseconds, const json& point) {
    const double previous = validate_frames(frames);
    require(frames.size() < 1024, "The recording already has 1024 samples.");
    require(time_ms(milliseconds) > previous, "Record movement in increasing time order.");
    position(point);
    frames.push_back({milliseconds, point[0], point[1], point[2]});
    return frames;
}

EffectPosition movement_at(const json& frames, double milliseconds, bool loop) {
    return sample_position(frames, playback_time(frames, milliseconds, loop));
}

std::expected<std::vector<WorldDisplay>, string> world_visual_parts(string_view operation, const json& options, EffectPosition origin) {
    try {
        require(world_visual_operation(operation) && options.is_object(), "Choose a world visual and its settings.");
        auto settings = world_visual_defaults(operation);
        for (const auto& [key, value] : options.items()) {
            if (!settings.contains(key)) {
                return std::unexpected("Unknown world visual setting " + key.substr(0, 64) + ".");
            }
            if (settings[key].is_boolean()) {
                require(value.is_boolean(), "World visual switches must be true or false.");
            }
            settings[key] = value;
        }

        std::vector<WorldDisplay> parts;
        if (operation == "clear_visuals") {
            return parts;
        }
        require(options.contains("id") && options.at("id").is_string() && !options.at("id").get_ref<const string&>().empty() &&
            options.at("id").get_ref<const string&>().size() <= 64, "Use a visual ID of 1 to 64 bytes.");
        if (operation == "remove_visual") {
            return parts;
        }

        const auto offset = add(origin, position(settings.at("offset")));
        const auto base = settings.contains("position") ? add(offset, position(settings.at("position"))) : offset;
        const double width = settings.contains("width") ? number(settings.at("width"), 0.01, 2, "Use a width from 0.01 to 2 blocks.") : 0;
        const auto material = settings.value("block", "sea_lantern");
        require(std::ranges::find(visual_blocks, material) != std::end(visual_blocks), "Choose a supported display block.");
        const auto box = [&](EffectPosition center, EffectPosition size) -> WorldDisplay& {
            auto& part = parts.emplace_back();
            part.position = center;
            part.scale = size;
            part.block = material;
            return part;
        };
        const auto segment = [&](const EffectPosition& from, const EffectPosition& to) {
            const auto x = to[0] - from[0];
            const auto y = to[1] - from[1];
            const auto z = to[2] - from[2];
            const auto length = std::hypot(x, y, z);
            if (length < 0.0001) {
                return;
            }
            require(length <= 512, "Keep each line segment within 512 blocks.");
            auto& part = box(add(from, {x / 2, y / 2, z / 2}), {length + width * 0.25, width, width});
            const double norm = std::hypot(y, z, length + x);
            if (norm < 1e-10) {
                part.rotation = {0, 1, 0, 0};
            } else {
                part.rotation = {0, -z / norm, y / norm, (length + x) / norm};
            }
        };

        if (operation == "virtual_entity") {
            const auto size = position(settings.at("dimensions"));
            for (double extent : size) {
                require(extent >= 0.01 && extent <= 32, "Use dimensions from 0.01 to 32 blocks.");
            }
            const auto angle = number(settings.at("yaw"), -36000, 36000, "Use a rotation within 36000 degrees of zero.") * std::numbers::pi / 360;
            box(base, size).rotation = {0, -std::sin(angle), 0, std::cos(angle)};
        } else if (operation == "marker") {
            const auto height = number(settings.at("height"), 0.05, 128, "Use a marker height from 0.05 to 128 blocks.");
            box(add(base, {0, height / 2, 0}), {width, height, width});
            box(add(base, {0, height, 0}), {width * 3, width * 3, width * 3});
        } else if (operation == "hologram" || operation == "waypoint") {
            const auto scale = number(settings.at("scale"), 0.1, 8, "Use a text scale from 0.1 to 8.");
            const auto rows = settings.value("rows", json::array());
            require(options.contains("text") && rows.is_array() && rows.size() <= 7, "Provide text and up to seven extra lines.");
            if (operation == "waypoint") {
                box(add(base, {0, 0.75, 0}), {0.08, 1.5, 0.08});
                box(add(base, {0, 1.5, 0}), {0.28, 0.28, 0.28});
            }
            for (std::size_t i = 0; i <= rows.size(); ++i) {
                auto& label = parts.emplace_back();
                label.position = add(base, {0, operation == "waypoint" ? 1.85 : -0.31 * scale * i, 0});
                label.scale = {scale, scale, scale};
                label.text = i ? rows[i - 1] : settings.at("text");
                label.through = settings.at("through");
            }
        } else if (operation == "region") {
            require(options.contains("minimum") && options.contains("maximum"), "Choose both corners of the region.");
            const auto low = position(settings.at("minimum"));
            const auto high = position(settings.at("maximum"));
            EffectPosition extent;
            for (int i = 0; i < 3; ++i) {
                require(low[i] <= high[i] && std::floor(low[i]) == low[i] && std::floor(high[i]) == high[i], "Use ordered block coordinates for the region.");
                extent[i] = high[i] - low[i] + 1;
            }
            for (int axis = 0; axis < 3; ++axis) {
                for (int corner = 0; corner < 4; ++corner) {
                    auto start = add(base, low);
                    const int a = (axis + 1) % 3;
                    const int b = (axis + 2) % 3;
                    start[a] += (corner & 1) ? extent[a] : 0;
                    start[b] += (corner & 2) ? extent[b] : 0;
                    auto end = start;
                    end[axis] += extent[axis];
                    segment(start, end);
                }
            }
        } else if (operation == "path") {
            const auto& points = settings.at("points");
            require(options.contains("points") && points.is_array() && points.size() >= 2 && points.size() <= 31, "Supply 2 to 31 path points.");
            auto previous = add(base, position(points.front()));
            for (std::size_t i = 1; i < points.size(); ++i) {
                const auto next = add(base, position(points[i]));
                segment(previous, next);
                previous = next;
            }
        } else if (operation == "trajectory") {
            auto velocity = position(settings.at("velocity"));
            const auto gravity = number(settings.at("gravity"), -10, 10, "Use gravity from -10 to 10 blocks per tick squared.");
            const auto steps = number(settings.at("steps"), 1, 30, "Draw 1 to 30 trajectory steps.");
            require(steps == std::floor(steps), "Use a whole number of steps.");
            auto point = base;
            for (int tick = 0; tick < steps; ++tick) {
                const auto next = add(point, velocity);
                segment(point, next);
                velocity[1] -= gravity;
                point = next;
            }
        } else if (operation == "ghost") {
            require(options.contains("frames"), "Supply a movement recording.");
            pose_ghost(parts, settings, base);
        }

        require(!parts.empty(), "Choose at least two distinct points.");
        for (const auto& part : parts) {
            position(part.position);
        }
        return parts;
    } catch (const std::exception& error) {
        return std::unexpected(error.what());
    }
}

}
