// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "ui/components/TuiLayout.hpp"
#include "control/ExperimentRunner.hpp"
#include "ui/components/TuiTextInput.hpp"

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
    std::function<ExperimentSnapshot()> snapshot;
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
    std::optional<std::int32_t> execution_protocol() const;
    void key(unsigned char value);
    void paste(unsigned char value);
    void escape(std::string_view sequence);
    void navigate(int amount);
    bool place_cursor(std::size_t line, std::size_t column);
    TuiPage render(std::size_t rows, std::size_t columns = 120);
    bool visible = false;

private:
    TuiTextInput text_input;
    TuiTextInput name_input;
    void list();
    void load(const std::string& filename);
    void save();
    void insert(unsigned char value);
    void edit_key(unsigned char value);
    void name_key(unsigned char value);
    void move_cursor_up();
    void move_cursor_down();
    void render_buffer(TuiPage& page, std::size_t columns);
    ScriptWorkspaceAccess access;
    std::optional<std::uint64_t> session;
    std::vector<std::string> files;
    std::size_t selected = 0;
    std::size_t cursor = 0;
    std::size_t first_column = 0;
    std::size_t trace_offset = 0;
    std::string name;
    std::string text;
    std::string saved;
    std::string input;
    std::string message;
    bool message_error = false;
    bool editing = false;
    bool naming = false;
    bool file_view = true;
    bool trace_view = false;
    bool discarding = false;
};

}
