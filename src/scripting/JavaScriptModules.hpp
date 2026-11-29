// SPDX-License-Identifier: MPL-2.0

#pragma once

#include <cstddef>
#include <expected>
#include <filesystem>
#include <map>
#include <string>

namespace m1tmc {

class JavaScriptModules {
public:
    JavaScriptModules(std::size_t file_limit, std::size_t byte_limit, std::size_t source_limit);

    std::expected<std::string, std::string> open_entry(const std::filesystem::path& path);
    std::expected<std::string, std::string> resolve(const std::string& base, const std::string& name) const;
    std::expected<const std::string*, std::string> read(const std::string& name);

    std::size_t file_count() const {
        return sources.size();
    }

    std::size_t byte_count() const {
        return bytes;
    }

    static std::string file_url(const std::string& name);

private:
    std::filesystem::path root;
    std::map<std::string, std::string> sources;
    std::size_t file_limit;
    std::size_t byte_limit;
    std::size_t source_limit;
    std::size_t bytes = 0;
};

}
