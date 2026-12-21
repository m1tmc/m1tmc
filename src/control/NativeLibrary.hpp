// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "control/ExecutionPermission.hpp"

#include <cstddef>
#include <span>
#include <string_view>
#include <vector>

namespace m1tmc {

enum class NativeCategory { Mathematics, Statistics, Text, Collections, Bits, Binary, Encoding, Time };

struct NativeParameter {
    std::string_view name;
    std::string_view type;
};

struct NativeOperation {
    std::string_view name;
    NativeCategory category;
    std::string_view result;
    std::vector<NativeParameter> parameters;
};

std::span<const NativeOperation> native_library();
const NativeOperation* native_library_operation(std::string_view name);

struct ProgramWork {
    static constexpr std::size_t limit = 8 * 1024 * 1024;

    std::size_t remaining = limit;
    ExecutionPermission permission;

    void charge(std::size_t units);
};

}
