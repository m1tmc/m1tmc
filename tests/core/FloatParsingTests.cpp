// SPDX-License-Identifier: MPL-2.0

#include "TestSupport.hpp"
#include "codec/FloatParsing.hpp"

#include <cmath>
#include <limits>
#include <locale>
#include <string_view>

namespace {

using m1tmc::parse_float;
using m1tmc::test::require;
using std::string_view;

template<typename Number>
void check_value(string_view text, Number expected) {
    Number value = 42;
    const auto parsed = parse_float(text.data(), text.data() + text.size(), value);

    require(parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size(), "Valid decimals must consume the complete input.");
    require(value == expected && std::signbit(value) == std::signbit(expected), "Parsing must preserve precision and the sign of zero.");
}

template<typename Number>
void check_errors_and_prefixes() {
    for (const string_view text : {"", " ", " 1", "+1", "-", ".", "e1", "--1", "- 1"}) {
        Number value = 42;
        const auto parsed = parse_float(text.data(), text.data() + text.size(), value);

        require(parsed.ec == std::errc::invalid_argument && parsed.ptr == text.data() && value == 42, "Malformed inputs must preserve the destination and return the input start.");
    }

    for (const string_view text : {"1e9999tail", "-1e9999tail", "1e-9999tail", "-1e-9999tail"}) {
        Number value = 42;
        const auto parsed = parse_float(text.data(), text.data() + text.size(), value);

        require(parsed.ec == std::errc::result_out_of_range && parsed.ptr == text.data() + text.size() - 4 && value == 42, "Overflow and underflow must preserve the destination and return the end of the numeric prefix.");
    }

    struct Prefix {
        string_view text;
        std::size_t length;
        Number value;
    };

    for (const Prefix sample : {
        Prefix{"12.5tail", 4, Number{12.5}},
        Prefix{"1e+", 1, Number{1}},
        Prefix{"1e-", 1, Number{1}},
        Prefix{"1.2.3", 3, static_cast<Number>(1.2)},
        Prefix{"0x10", 1, Number{0}},
        Prefix{"1,5", 1, Number{1}},
        Prefix{"2.5e-2*4", 6, static_cast<Number>(0.025)}
    }) {
        Number value = 42;
        const auto parsed = parse_float(sample.text.data(), sample.text.data() + sample.text.size(), value);

        require(parsed.ec == std::errc{} && parsed.ptr == sample.text.data() + sample.length && value == sample.value, "Partial parsing must stop exactly where the numeric prefix ends.");
    }

    check_value<Number>("-0", -Number{0});
    check_value<Number>("-0.0e9999", -Number{0});
    check_value<Number>("0e-9999", Number{0});
    check_value<Number>(".125e+2", Number{12.5});

    Number value = 0;
    const string_view infinity = "-infinity!";
    const auto parsed = parse_float(infinity.data(), infinity.data() + infinity.size(), value);

    require(parsed.ec == std::errc{} && parsed.ptr == infinity.data() + 9 && std::isinf(value) && std::signbit(value), "The parser must leave nonfinite-value restrictions to its callers.");

    const string_view nan = "nan(payload)!";
    const auto parsed_nan = parse_float(nan.data(), nan.data() + nan.size(), value);

    require(parsed_nan.ec == std::errc{} && parsed_nan.ptr == nan.data() + 12 && std::isnan(value), "NaN syntax and its end pointer must remain supported.");
}

class CommaPunctuation : public std::numpunct<char> {
    char do_decimal_point() const override {
        return ',';
    }
};

}

int main() {
    check_errors_and_prefixes<float>();
    check_errors_and_prefixes<double>();

    check_value<float>("1.00000011920928955078125", 0x1.000002p0f);
    check_value<float>("1.000000059604644775390625", 1.0f);
    check_value<float>("1.000000178813934326171875", 0x1.000004p0f);
    check_value<float>("3.40282346638528859811704183484516925440e38", std::numeric_limits<float>::max());
    check_value<float>("1.17549435082228750796873653722224568e-38", std::numeric_limits<float>::min());
    check_value<float>("1.40129846432481707092372958328991613e-45", std::numeric_limits<float>::denorm_min());
    check_value<float>("7.006493e-46", std::numeric_limits<float>::denorm_min());

    check_value<double>("1.0000000000000002220446049250313080847263336181640625", 0x1.0000000000001p0);
    check_value<double>("1.00000000000000011102230246251565404236316680908203125", 1.0);
    check_value<double>("1.7976931348623157e308", std::numeric_limits<double>::max());
    check_value<double>("2.2250738585072014e-308", std::numeric_limits<double>::min());
    check_value<double>("4.9406564584124654e-324", std::numeric_limits<double>::denorm_min());
    check_value<double>("2.4703282292062328e-324", std::numeric_limits<double>::denorm_min());
    check_value<double>("9007199254740991", 9007199254740991.0);

    const auto previous_locale = std::locale::global(std::locale(std::locale::classic(), new CommaPunctuation));

    check_value<float>("12.5", 12.5f);
    check_value<double>("12.5", 12.5);
    check_errors_and_prefixes<float>();
    check_errors_and_prefixes<double>();

    std::locale::global(previous_locale);
}
