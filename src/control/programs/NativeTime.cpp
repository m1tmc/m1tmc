// SPDX-License-Identifier: MPL-2.0

#include "NativeOperations.hpp"

#include "control/ProgramExpression.hpp"

#include <charconv>
#include <chrono>
#include <cstdio>

namespace m1tmc::native {

namespace {

using namespace std::chrono;

unsigned digits(string_view text) {
    unsigned number = 0;
    const auto end = text.data() + text.size();
    const auto result = std::from_chars(text.data(), end, number);

    if (result.ec != std::errc{} || result.ptr != end) {
        throw std::invalid_argument("Expected decimal timestamp digits.");
    }

    return number;
}

std::int64_t parse_timestamp(string_view text) {
    if (text.size() < 20 || text.size() > 27 ||
        text[4] != '-' || text[7] != '-' || text[10] != 'T' ||
        text[13] != ':' || text[16] != ':' || text.back() != 'Z') {
        throw std::invalid_argument("Expected a UTC timestamp such as 2026-01-01T00:00:00.000000Z.");
    }

    const year_month_day date{year(static_cast<int>(digits(text.substr(0, 4)))), month(digits(text.substr(5, 2))), day(digits(text.substr(8, 2)))};
    const auto hour = digits(text.substr(11, 2));
    const auto minute = digits(text.substr(14, 2));
    const auto second = digits(text.substr(17, 2));

    if (!date.ok() || date.year() < year(1) || hour > 23 || minute > 59 || second > 59) {
        throw std::invalid_argument("Invalid UTC date or time.");
    }

    unsigned fraction = 0;

    if (text.size() > 20) {
        if (text[19] != '.' || text.size() == 21) {
            throw std::invalid_argument("Use one to six fractional digits.");
        }

        fraction = digits(text.substr(20, text.size() - 21));

        for (auto size = text.size(); size < 27; ++size) {
            fraction *= 10;
        }
    }

    const auto instant = sys_days(date) + hours(hour) + minutes(minute) + seconds(second) + microseconds(fraction);

    return instant.time_since_epoch().count();
}

string format_timestamp(const json& value) {
    constexpr auto first = duration_cast<microseconds>(sys_days(year(1) / January / 1).time_since_epoch()).count();
    constexpr auto last = duration_cast<microseconds>(sys_days(year(10000) / January / 1).time_since_epoch()).count();

    const auto bits = integer_bits(value);
    const auto timestamp = static_cast<std::int64_t>(bits);

    if ((value.is_number_unsigned() && bits >= static_cast<std::uint64_t>(last)) || timestamp < first || timestamp >= last) {
        throw std::invalid_argument("Use a UTC year in 0001..9999.");
    }

    const sys_time<microseconds> instant{microseconds(timestamp)};
    const auto midnight = floor<days>(instant);
    const year_month_day date(midnight);
    const hh_mm_ss time(instant - midnight);

    char output[28];
    std::snprintf(output, sizeof(output), "%04d-%02u-%02uT%02d:%02d:%02d.%06dZ",
        static_cast<int>(date.year()),
        static_cast<unsigned>(date.month()),
        static_cast<unsigned>(date.day()),
        static_cast<int>(time.hours().count()),
        static_cast<int>(time.minutes().count()),
        static_cast<int>(time.seconds().count()),
        static_cast<int>(time.subseconds().count())
    );

    return output;
}

}

json time_value(string_view name, const json& args) {
    if (name == "parse_timestamp") {
        return parse_timestamp(text_of(args[0]));
    }

    if (name == "format_timestamp") {
        return format_timestamp(args[0]);
    }

    if (name == "duration_ms") {
        const ExpressionBindings bindings;
        const std::map<string, ProgramFunction> functions;
        ProgramExpression parser(text_of(args[0]), bindings, functions);
        const auto duration = parser.duration();
        parser.finish();

        return duration;
    }

    if (name == "format_duration") {
        const auto duration = count(args[0], 86400000);

        if (!duration) {
            throw std::invalid_argument("Expected a positive duration.");
        }

        if (duration % 60000 == 0) {
            return std::to_string(duration / 60000) + "m";
        }

        if (duration % 1000 == 0) {
            return std::to_string(duration / 1000) + "s";
        }

        return std::to_string(duration) + "ms";
    }

    const auto start = integer_bits(args[0]);
    const auto end = integer_bits(args[1]);

    if (start > end || less(args[0], 0) || less(args[1], 0)) {
        throw std::invalid_argument("Elapsed times must be nonnegative and ordered.");
    }

    return arithmetic("divide", end - start, 1000);
}

}
