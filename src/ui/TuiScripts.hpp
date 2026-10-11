#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace m1tmc {

struct ScriptWorkspaceAccess {
    std::filesystem::path directory;
    std::function<std::string(std::string_view)> check;
    std::function<std::string(std::uint64_t, std::string_view)> run;
    std::function<std::string()> stop;
    std::function<std::string()> status;
    std::function<std::vector<std::string>()> trace;
};

std::filesystem::path default_script_directory();

class TuiScripts {
public:
    explicit TuiScripts(ScriptWorkspaceAccess access = {});
    void open(std::optional<std::uint64_t> session);
    void close();
    bool input_active() const;
    void cancel_input();
    void refresh(std::optional<std::uint64_t> session);
    void key(unsigned char value);
    void paste(unsigned char value);
    void escape(std::string_view sequence);
    std::vector<std::string> render(std::vector<std::string> screen, std::size_t columns = 120) const;
    bool visible = false;

private:
    void list();
    void load(const std::string& filename);
    void save();
    void insert(unsigned char value);
    ScriptWorkspaceAccess access;
    std::optional<std::uint64_t> session;
    std::vector<std::string> files;
    std::size_t selected = 0;
    std::size_t cursor = 0;
    std::size_t trace_offset = 0;
    std::string name, text, saved, input, message;
    bool editing = false;
    bool naming = false;
    bool file_view = true;
    bool trace_view = false;
    bool discarding = false;
};

}
