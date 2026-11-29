// SPDX-License-Identifier: MPL-2.0

#include "TestSupport.hpp"
#include "capture/CaptureInput.hpp"

#include <fstream>
#include <utility>

namespace {

using m1tmc::test::require;

void test_input(const std::filesystem::path& directory) {
    const auto file = directory / "capture space.jsonl";

    {
        std::ofstream output(file, std::ios::binary);
        output << std::string(70000, 'a') << '\n'
               << std::string(70000, 'b') << '\n';
    }

    m1tmc::CaptureInput input(file, std::ios::binary);
    std::string line;
    std::getline(input, line);

    require(line == std::string(70000, 'a') && input.tellg() == std::streampos(70001), "Buffered capture reads must retain exact byte offsets.");
    require(input.tellg() == std::streampos(70001), "Repeated position reads must not change the buffer position.");

    std::getline(input, line);

    require(line == std::string(70000, 'b') && input.tellg() == std::streampos(140002), "Capture reads must cross native buffer boundaries.");

    input.seekg(-2, std::ios::end);

    require(input.get() == 'b' && input.get() == '\n', "End-relative seeks must preserve binary offsets.");

    input.seekg(70001);

    require(input.get() == 'b', "Absolute seeks must reset buffered bytes.");

    input.seekg(-2, std::ios::cur);

    require(input.get() == '\n', "Current-relative seeks must account for unread buffered bytes.");

    m1tmc::CaptureInput moved(std::move(input));
    const auto renamed = directory / "renamed.jsonl";
    std::filesystem::rename(file, renamed);
    moved.seekg(70001);

    require(moved.get() == 'b', "An owning capture reader must survive moves and filesystem renames.");

    m1tmc::CaptureInput assigned;
    assigned = std::move(moved);

    require(assigned.get() == 'b', "Move assignment must retain buffered bytes and ownership.");

    m1tmc::CaptureInput reopened(renamed, std::ios::binary);

    require(reopened.get() == 'a', "Independent capture readers must retain separate positions.");

    m1tmc::CaptureInput missing(file, std::ios::binary);

    require(!missing, "Opening a missing capture must report failure.");
}

}

int main() {
    const auto directory = m1tmc::test::temporary_directory("m1r-");

    try {
        test_input(directory);
    } catch (...) {
        std::filesystem::remove_all(directory);
        throw;
    }

    std::filesystem::remove_all(directory);
}
