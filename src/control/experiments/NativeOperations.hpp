#pragma once

#include "control/ExperimentLibrary.hpp"
#include "control/ExperimentValue.hpp"

#include <cstdint>
#include <stdexcept>

namespace m1tmc::native {

using nlohmann::json;
using std::size_t;
using std::string;
using std::string_view;

std::expected<json, string> evaluate(const NativeOperation& operation, json arguments, bool validate_only, ExperimentWork& work);
json mathematics(string_view name, const json& args);
json statistics(string_view name, json& args);
json text(string_view name, const json& args, ExperimentWork& work);
void require_scalars(const json& items, const string* key, string_view required_type);
json collections(string_view name, json& args);
json bits(string_view name, const json& args);
json binary(string_view name, const json& args, ExperimentWork& work);
json encoding(string_view name, const json& args, ExperimentWork& work);
std::vector<std::byte> bytes_of(const json& value);
json byte_array(std::span<const std::byte> data);
json time_value(string_view name, const json& args);

template<class T>
T checked(std::expected<T, string> result) {
    if (!result) {
        throw std::invalid_argument(result.error());
    }

    return std::move(*result);
}

void charge_value(ExperimentWork& work, const json& value, size_t factor = 1, size_t depth = 0);
const string& text_of(const json& value);
double decimal(const json& value);
std::uint64_t integer_bits(const json& value);
size_t count(const json& value, size_t maximum);
size_t offset(const json& start, const json& length, size_t size);
json arithmetic(string_view operation, const json& left, const json& right);
bool less(const json& left, const json& right);

}
