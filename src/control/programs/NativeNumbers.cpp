// SPDX-License-Identifier: MPL-2.0

#include "NativeOperations.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace m1tmc::native {

namespace {

json power(const json& base, const json& exponent) {
    if (!base.is_number_integer() || !exponent.is_number_integer() || less(exponent, 0)) {
        return std::pow(decimal(base), decimal(exponent));
    }

    auto factor = base;
    auto remaining = integer_bits(exponent);
    json result = 1;

    while (remaining) {
        if (remaining & 1) {
            result = arithmetic("multiply", result, factor);
        }

        remaining >>= 1;

        if (remaining) {
            factor = arithmetic("multiply", factor, factor);
        }
    }

    return result;
}

std::uint64_t random_bits(std::uint64_t seed, std::uint64_t index) {
    auto value = seed + (index + 1) * 0x9e3779b97f4a7c15ULL;
    value = (value ^ (value >> 30)) * 0xbf58476d1ce4e5b9ULL;
    value = (value ^ (value >> 27)) * 0x94d049bb133111ebULL;

    return value ^ (value >> 31);
}

}

json mathematics(string_view name, const json& args) {
    if (name == "pi") {
        return std::numbers::pi;
    }

    if (name == "e") {
        return std::numbers::e;
    }

    const auto& value = args[0];

    if (name == "random" || name == "random_bits") {
        const auto bits = random_bits(integer_bits(value), integer_bits(args[1]));

        if (name == "random_bits") {
            return bits;
        }

        return static_cast<double>(bits >> 11) * 0x1.0p-53;
    }

    if (name == "pow") {
        return power(value, args[1]);
    }

    if (name == "abs") {
        return less(value, 0) ? arithmetic("subtract", 0, value) : value;
    }

    if (name == "sign") {
        return less(value, 0) ? -1 : less(0, value) ? 1 : 0;
    }

    if (name == "floor" || name == "ceil" || name == "round" || name == "trunc") {
        if (value.is_number_integer()) {
            return value;
        }

        const auto x = decimal(value);

        if (name == "floor") {
            return static_cast<std::int64_t>(std::floor(x));
        }

        if (name == "ceil") {
            return static_cast<std::int64_t>(std::ceil(x));
        }

        if (name == "round") {
            return static_cast<std::int64_t>(std::round(x));
        }

        return static_cast<std::int64_t>(x);
    }

    if (name == "distance") {
        const auto dx = arithmetic("subtract", args[3], args[0]);
        const auto dy = arithmetic("subtract", args[4], args[1]);
        const auto dz = arithmetic("subtract", args[5], args[2]);

        return std::hypot(decimal(dx), decimal(dy), decimal(dz));
    }

    const auto x = decimal(value);

    if (name == "atan2") {
        return std::atan2(x, decimal(args[1]));
    }

    if (name == "hypot") {
        return std::hypot(x, decimal(args[1]));
    }

    if (name == "lerp") {
        return std::lerp(x, decimal(args[1]), decimal(args[2]));
    }

    if (name == "degrees") {
        return x * (180 / std::numbers::pi);
    }

    if (name == "radians") {
        return x * (std::numbers::pi / 180);
    }

    if (name == "sqrt") {
        return std::sqrt(x);
    }

    if (name == "cbrt") {
        return std::cbrt(x);
    }

    if (name == "exp") {
        return std::exp(x);
    }

    if (name == "log") {
        return std::log(x);
    }

    if (name == "log2") {
        return std::log2(x);
    }

    if (name == "log10") {
        return std::log10(x);
    }

    if (name == "sin") {
        return std::sin(x);
    }

    if (name == "cos") {
        return std::cos(x);
    }

    if (name == "tan") {
        return std::tan(x);
    }

    if (name == "asin") {
        return std::asin(x);
    }

    if (name == "acos") {
        return std::acos(x);
    }

    if (name == "atan") {
        return std::atan(x);
    }

    throw std::invalid_argument("Unknown mathematical function.");
}

namespace {

json mode(const json& sorted) {
    auto result = sorted.front();
    size_t best = 1;
    size_t length = 1;

    for (size_t index = 1; index < sorted.size(); ++index) {
        length = less(sorted[index - 1], sorted[index]) ? 1 : length + 1;

        if (length > best) {
            best = length;
            result = sorted[index];
        }
    }

    return result;
}

json percentile(const json& sorted, double percent) {
    if (percent < 0 || percent > 100) {
        throw std::invalid_argument("Use a percentile in 0..100.");
    }

    const auto position = percent * (sorted.size() - 1) / 100;
    const auto lower = static_cast<size_t>(position);
    const auto fraction = position - lower;
    const auto& first = sorted[lower];

    if (fraction == 0 || lower + 1 == sorted.size() || !less(first, sorted[lower + 1])) {
        return first;
    }

    const auto& second = sorted[lower + 1];

    if (fraction == 0.5 && first.is_number_integer() && second.is_number_integer()) {
        const auto difference = arithmetic("subtract", second, first);
        return arithmetic("add", first, arithmetic("divide", difference, 2));
    }

    return std::lerp(decimal(first), decimal(second), fraction);
}

std::vector<double> deviations(const json& items) {
    std::vector<double> values;
    values.reserve(items.size());
    const auto origin = decimal(items.front());
    double sum = 0;

    for (const auto& item : items) {
        const auto delta = decimal(item) - origin;
        sum += delta;
        values.push_back(delta);
    }

    const auto mean = sum / items.size();

    for (auto& value : values) {
        value -= mean;
    }

    return values;
}

double moments(string_view name, const json& args) {
    const auto x = deviations(args[0]);
    const bool paired = args.size() == 2;
    std::vector<double> y;

    if (paired) {
        if (args[1].size() != x.size()) {
            throw std::invalid_argument("Paired lists need equal lengths.");
        }

        y = deviations(args[1]);
    }

    double xx = 0;
    double xy = 0;
    double yy = 0;

    for (size_t index = 0; index < x.size(); ++index) {
        xx += x[index] * x[index];

        if (paired) {
            xy += x[index] * y[index];
            yy += y[index] * y[index];
        }
    }

    if (name == "covariance") {
        return xy / x.size();
    }

    if (name == "correlation") {
        if (xx == 0 || yy == 0) {
            throw std::invalid_argument("Correlation requires variation in both lists.");
        }

        return std::clamp(xy / (std::sqrt(xx) * std::sqrt(yy)), -1.0, 1.0);
    }

    const auto variance = xx / x.size();

    return name == "variance" ? variance : std::sqrt(variance);
}

}

json statistics(string_view name, json& args) {
    auto& items = args[0];

    if (items.empty()) {
        if (name == "sum") {
            return 0;
        }

        throw std::invalid_argument("Expected at least one sample.");
    }

    require_scalars(items, nullptr, "number");

    if (name == "sum" || name == "mean") {
        json sum = 0;

        for (const auto& item : items) {
            sum = arithmetic("add", sum, item);
        }

        return name == "sum" ? sum : arithmetic("divide", sum, items.size());
    }

    if (name == "minimum") {
        return *std::min_element(items.begin(), items.end(), less);
    }

    if (name == "maximum") {
        return *std::max_element(items.begin(), items.end(), less);
    }

    if (name == "median" || name == "mode" || name == "percentile") {
        auto& array = items.get_ref<json::array_t&>();
        std::stable_sort(array.begin(), array.end(), less);

        if (name == "mode") {
            return mode(items);
        }

        return percentile(items, name == "median" ? 50 : decimal(args[1]));
    }

    return moments(name, args);
}

}
