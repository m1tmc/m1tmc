// SPDX-License-Identifier: MPL-2.0

#include "NativeOperations.hpp"
#include "control/EntityAliases.hpp"
#include "control/WorldVisual.hpp"

#include <algorithm>
#include <set>

namespace m1tmc::native {

void require_scalars(const json& items, const string* key, string_view required_type) {
    string type(required_type);
    bool decimal_seen = false;
    bool wide_integer_seen = false;

    for (const auto& item : items) {
        if (key && !item.contains(*key)) {
            throw std::invalid_argument("Every record needs the selected key.");
        }

        const auto& value = key ? item.at(*key) : item;
        const auto kind = program_input_type(value);

        if ((kind != "number" && kind != "boolean" && kind != "string") || (!type.empty() && type != kind)) {
            throw std::invalid_argument("Expected numbers, strings or booleans of one type.");
        }

        type = kind;

        if (value.is_number_float()) {
            decimal_seen = true;
        } else if (value.is_number_integer()) {
            wide_integer_seen |= less(value, -MAXIMUM_EXACT_DECIMAL) || less(MAXIMUM_EXACT_DECIMAL, value);
        }
    }

    if (decimal_seen && wide_integer_seen) {
        throw std::invalid_argument("Cannot mix decimal values with wide integers.");
    }
}

namespace {

json order_items(string_view name, json& items, const string* key) {
    require_scalars(items, key, {});

    if (name == "unique") {
        std::set<json, decltype(&less)> seen(less);
        auto result = json::array();

        for (const auto& value : items) {
            if (seen.insert(value).second) {
                result.push_back(value);
            }
        }

        return result;
    }

    auto& array = items.get_ref<json::array_t&>();
    std::stable_sort(array.begin(), array.end(), [key](const auto& left, const auto& right) {
        return key ? less(left.at(*key), right.at(*key)) : less(left, right);
    });

    return std::move(items);
}

}

json collections(string_view name, json& args) {
    auto& data = args[0];

    if (name == "record_movement") {
        return record_movement(std::move(data), args[1], args[2]);
    }
    if (name == "movement_at") {
        return movement_at(data, decimal(args[1]));
    }

    if (name == "persistent_entity") {
        const auto port = static_cast<std::uint16_t>(count(args[1], 65535));
        const auto server = entity_alias_server_key({text_of(data), port});
        const auto uuid = canonical_entity_uuid(text_of(args[2]));

        if (!server || !uuid) {
            throw std::invalid_argument("A persistent selector needs a valid server and nonzero UUID.");
        }

        return json{{"kind", "entity_selector"}, {"server", *server}, {"uuid", *uuid}};
    }

    if (name == "is_null") {
        return data.is_null();
    }

    if (name == "keys" || name == "values") {
        auto result = json::array();

        for (auto& [key, value] : data.items()) {
            if (name == "keys") {
                result.push_back(key);
            } else {
                result.push_back(std::move(value));
            }
        }

        return result;
    }

    if (name == "has") {
        return data.contains(text_of(args[1]));
    }

    if (name == "remove_key") {
        data.erase(text_of(args[1]));
        return std::move(data);
    }

    if (name == "merge") {
        data.update(args[1]);
        return std::move(data);
    }

    if (name == "combine") {
        if (data.size() + args[1].size() > MAXIMUM_COLLECTION_ENTRIES) {
            throw std::invalid_argument("Combined lists exceed 1024 items.");
        }

        data.insert(data.end(), args[1].begin(), args[1].end());

        return std::move(data);
    }

    if (name == "sublist") {
        const auto start = offset(args[1], args[2], data.size());
        const auto first = data.begin() + start;

        return json(first, first + integer_bits(args[2]));
    }

    if (name == "remove_at") {
        const auto index = offset(args[1], 1, data.size());
        data.erase(index);

        return std::move(data);
    }

    if (name == "reverse") {
        std::reverse(data.begin(), data.end());
        return std::move(data);
    }

    if (name == "index_of") {
        const auto& wanted = args[1];

        if (wanted.is_structured()) {
            throw std::invalid_argument("Search for a scalar or null.");
        }

        for (size_t index = 0; index < data.size(); ++index) {
            const auto& item = data[index];
            const bool numeric = item.is_number() && wanted.is_number();

            if (numeric ? arithmetic("equal", item, wanted).get<bool>() : item == wanted) {
                return index;
            }
        }

        return -1;
    }

    return order_items(name, data, name == "sort_by" ? &text_of(args[1]) : nullptr);
}

}
