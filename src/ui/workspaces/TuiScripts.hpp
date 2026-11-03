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
    void refresh(std::optional<std::uint64_t> session, std::optional<SessionSnapshot> connection = {});
    std::optional<std::int32_t> execution_protocol() const;
    void key(unsigned char value);
    void paste(unsigned char value);
    void escape(std::string_view sequence);
    void navigate(int amount);
    bool place_cursor(std::size_t line, std::size_t column);
    TuiPage render(std::size_t rows, std::size_t columns = 120);
    std::string copy_selection() const;
    bool visible = false;

private:
    TuiTextInput text_input;
    TuiTextInput name_input;
    const std::expected<ExperimentScript, std::string>& analyze() const;
    bool can_run(bool running) const;
    void run_buffer(bool save_first);
    void remove_selected();
    void jump_to_error();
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
    std::optional<SessionSnapshot> connection;
    mutable std::optional<std::expected<ExperimentScript, std::string>> analysis;
    mutable std::string analyzed_text;
    std::string submitted_text;
    std::string submitted_name;
    std::uint64_t submitted_run = 0;
    std::string removing_file;
    std::string removing_contents;
    bool removing = false;
    bool pending_run = false;
    std::vector<std::string> files;
    std::string preview_name;
    std::string preview_text;
    std::string preview_error;
    std::size_t selected = 0;
    std::size_t cursor = 0;
    std::size_t first_column = 0;
    std::size_t trace_offset = 0;
    std::string name;
    std::string text;
    std::string saved;
    std::string input;
    std::size_t name_cursor = 0;
    std::string message;
    bool message_error = false;
    bool editing = false;
    bool naming = false;
    bool file_view = true;
    bool trace_view = false;
    bool discarding = false;
};

}
