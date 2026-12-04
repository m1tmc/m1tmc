// SPDX-License-Identifier: MPL-2.0

#include "EnglishCatalog.hpp"
#include "TestSupport.hpp"

#include <fstream>
#include <iostream>
#include <iterator>
#include <string>

int main() {
    try {
        std::ifstream source(M1TMC_ENGLISH_CATALOG_FILE, std::ios::binary);
        m1tmc::test::require(source.is_open(), "The canonical English catalog must be readable.");

        const std::string canonical{std::istreambuf_iterator<char>(source), std::istreambuf_iterator<char>()};

        m1tmc::test::require(m1tmc::ENGLISH_CATALOG == canonical, "Every compiled English catalog byte must match the installed reference source, including its final newline.");

        std::cout << "PASS: compiled English catalog matches " << canonical.size() << " canonical bytes\n";

        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';

        return 1;
    }
}
