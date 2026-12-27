// SPDX-License-Identifier: MPL-2.0

#include "control/TemporalHistory.hpp"

#include <algorithm>

namespace m1tmc {

using nlohmann::json;
using std::string;

void validate_temporal_definition(const TemporalDefinition& definition) {
    const auto& type = definition.type;

    if ((definition.operation != "history" && definition.operation != "window" && definition.operation != "region") ||
        (type != "boolean" && type != "string" && type != "number") ||
        (definition.operation == "window" && type != "number") ||
        (definition.operation == "region" && type != "boolean")) {
        throw std::invalid_argument("History requires a scalar, windows require numbers and regions produce booleans.");
    }

    if (!definition.maximum_keys || definition.maximum_keys > 1024 ||
        !definition.maximum_samples || definition.maximum_samples > 2048 ||
        !definition.window_ms || definition.window_ms > 300000 ||
        definition.expires_ms < 1000 || definition.expires_ms > 3600000 ||
        (definition.operation == "window" && definition.expires_ms < definition.window_ms)) {
        throw std::invalid_argument("Use 1 to 1024 keys, 1 to 2048 samples and windows up to 300 seconds. Expiry must cover the window and be between 1 and 3600 seconds.");
    }
}

void TemporalHistory::discard(const Key& key) {
    const auto found = histories.find(key);

    if (found != histories.end()) {
        const auto& item = found->second;
        samples -= item.samples.size();
        bytes -= item.bytes;
        order.erase(item.order);
        histories.erase(found);
    }
}

void TemporalHistory::invalidate(const string& identity) {
    for (auto it = histories.begin(); it != histories.end();) {
        auto current = it++;
        if (identity.empty() || std::get<1>(current->first) == identity) {
            discard(current->first);
        }
    }

    summaries.clear();
    ++stats.resets;
}

void TemporalHistory::advance(std::int64_t time_us) {
    if (time_us < now) {
        invalidate();
        ++stats.ordering;
    }

    now = time_us;

    for (auto it = histories.begin(); it != histories.end();) {
        auto current = it++;

        if (current->second.expires <= now) {
            discard(current->first);
            ++stats.expired;
        }
    }
}

void TemporalHistory::aggregate(History& history, const TemporalDefinition& definition, const json& value, bool include, json& result) {
    auto& entries = history.samples;
    const auto duration = static_cast<std::int64_t>(definition.window_ms * 1000);

    while (!entries.empty() && entries.front().time <= now - duration) {
        entries.pop_front();
    }

    if (include) {
        if (entries.size() == definition.maximum_samples) {
            history.truncated_until = entries.front().time + duration;
            entries.pop_front();
            ++stats.truncated;
        }

        entries.push_back({now, value});
    }

    const bool complete = now - history.start >= duration && now >= history.truncated_until;
    result["complete"] = complete;
    result["count"] = entries.size();
    result["status"] = complete ? "Complete observed window" : "Partial window";
    json sum = 0;

    for (const auto& entry : entries) {
        const auto next = program_numeric_operation("add", sum, entry.value);
        const auto lower = program_numeric_operation("less", entry.value, result.value("minimum", entry.value));
        const auto higher = program_numeric_operation("greater", entry.value, result.value("maximum", entry.value));

        if (!next || !lower || !higher) {
            ++stats.invalid;
            result["status"] = "Numeric aggregate exceeds native value range";
            result["complete"] = false;
            return;
        }

        sum = *next;

        if (!result.contains("minimum") || lower->get<bool>()) {
            result["minimum"] = entry.value;
        }

        if (!result.contains("maximum") || higher->get<bool>()) {
            result["maximum"] = entry.value;
        }
    }

    result["sum"] = sum;

    if (!entries.empty()) {
        const auto mean = program_numeric_operation("divide", sum, entries.size());

        if (mean) {
            result["mean"] = *mean;
        } else {
            ++stats.invalid;
            result["status"] = "Mean exceeds native value range";
        }
    }
}

json TemporalHistory::observe(const string& name, const TemporalDefinition& definition, const string& identity, const json& key, const json& value, const json& match) {
    const bool window = definition.operation == "window";
    json result;

    if (definition.operation == "region") {
        result = {{"known", value.is_boolean()}, {"status", value.is_boolean() ? "Observed anchored position" : "Position or dimension unavailable"}};

        if (value.is_boolean()) {
            result["value"] = value;
        }
    } else if (window) {
        result = {{"complete", false}, {"status", "Window input unavailable"}};
    } else {
        result = {{"known", false}, {"changed", false}, {"status", "Previous value unknown"}};

        if (definition.type == "boolean") {
            result["entered"] = false;
            result["left"] = false;
        }
    }

    const auto publish = [&] {
        auto& summary = summaries[name];
        summary = result;

        for (const auto* field : {"previous", "value", "sum", "mean", "minimum", "maximum"}) {
            summary.erase(field);
        }

        return result;
    };

    if (definition.operation == "region") {
        return publish();
    }

    if (!key.is_string() || key.get_ref<const string&>().size() > 256) {
        for (auto it = histories.begin(); it != histories.end();) {
            const auto current = it++;
            if (std::get<0>(current->first) == name && std::get<1>(current->first) == identity) {
                discard(current->first);
            }
        }

        ++stats.invalid;
        result["status"] = "Key unavailable or too long";
        return publish();
    }

    const Key token{name, identity, key.get<string>()};

    if (!match.is_boolean() || ((!window || match == true) && !program_input_matches(value, definition.type))) {
        discard(token);
        ++stats.invalid;
        result["status"] = "Value or match unavailable";
        return publish();
    }

    if (!histories.contains(token)) {
        const auto same = [&](const Key& entry) { return std::get<0>(entry) == name; };

        if (static_cast<std::size_t>(std::ranges::count_if(order, same)) >= definition.maximum_keys) {
            discard(*std::ranges::find_if(order, same));
            ++stats.evicted;
        }

        order.push_back(token);
        auto& item = histories[token];
        item.start = now;
        item.order = std::prev(order.end());
    }

    auto& item = histories.at(token);
    order.splice(order.end(), order, item.order);
    samples -= item.samples.size();
    bytes -= item.bytes;
    item.expires = now + static_cast<std::int64_t>(definition.expires_ms * 1000);

    if (window) {
        aggregate(item, definition, value, match.get<bool>(), result);
    } else {
        if (!item.previous.is_null()) {
            std::expected<json, string> changed;

            if (definition.type == "number") {
                changed = program_numeric_operation("not_equal", item.previous, value);
            } else {
                changed = item.previous != value;
            }

            if (changed) {
                result["previous"] = item.previous;
                result["known"] = true;
                result["changed"] = *changed;
                result["status"] = "Comparable previous observation";
            } else {
                ++stats.invalid;
                result["status"] = changed.error();
            }

            if (definition.type == "boolean") {
                result["entered"] = item.previous == false && value == true;
                result["left"] = item.previous == true && value == false;
            }
        }

        item.previous = value;
    }

    item.bytes = 2048 + item.previous.dump().size() + item.samples.size() * sizeof(Sample) + identity.size() + std::get<2>(token).size();
    samples += item.samples.size();
    bytes += item.bytes;

    while (histories.size() > limits.keys || samples > limits.samples || bytes > limits.bytes) {
        discard(order.front());
        ++stats.evicted;
    }

    if (!histories.contains(token)) {
        result = window ? json{{"complete", false}} : json{{"known", false}, {"changed", false}};
        result["status"] = "State exceeds the shared runtime budget";
    }

    return publish();
}

std::vector<TemporalStatus> TemporalHistory::snapshot() const {
    std::vector<TemporalStatus> result;

    for (const auto& [name, summary] : summaries) {
        auto& status = result.emplace_back(TemporalStatus{name, 0, 0, summary});

        for (auto it = histories.lower_bound({name, {}, {}}); it != histories.end() && std::get<0>(it->first) == name; ++it) {
            ++status.keys;
            status.samples += it->second.samples.size();
        }
    }

    return result;
}

}
