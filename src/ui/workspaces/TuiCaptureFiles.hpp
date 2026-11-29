// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "capture/CaptureInspection.hpp"
#include "ui/components/TuiLayout.hpp"
#include "ui/components/TuiTextInput.hpp"

#include <future>
#include <memory>
#include <stop_token>

namespace m1tmc {

class CaptureBrowser;
class CaptureIndex;
struct TerminalView;

class TuiCaptureFiles {
public:
    explicit TuiCaptureFiles(CaptureInspectionOptions options = {}, bool home = false);
    ~TuiCaptureFiles();

    void open(std::filesystem::path suggestion = {});
    void refresh();
    void cancel_loading();

    bool key(unsigned char value);
    void paste(unsigned char value);
    void back();
    void escape(std::string_view sequence);

    std::string render(std::size_t columns, std::size_t rows);
    TerminalView view();

    bool busy() const;
    bool closed() const;
    int exit_status() const;

private:
    using LoadResult = std::expected<std::unique_ptr<CaptureIndex>, std::string>;

    void list_files(std::filesystem::path directory);
    void navigate_files(int amount);
    void start_load(std::filesystem::path path, bool reload);
    void reload();

    std::string render_page(TuiPage page, std::size_t columns, std::size_t rows);

    CaptureInspectionOptions initial_options;
    std::unique_ptr<CaptureIndex> index;
    std::unique_ptr<CaptureBrowser> browser;
    std::future<LoadResult> loading;
    std::stop_source cancellation;
    std::filesystem::path pending_path;
    TuiTextInput text_input;
    std::string input;
    std::size_t path_cursor = 0;
    std::string message;
    std::filesystem::path directory;
    std::vector<std::filesystem::path> files;
    std::size_t selected = 0;
    bool choosing = true;
    TuiPageAreas areas;
    bool home;
    bool editing = false;
    bool cancelled = false;
    bool reloading = false;
    bool close_requested = false;
    bool failed = false;
    TuiActionBar action_bar;
    ftxui::Component root;
    TuiPage displayed;
    std::size_t render_columns = 0;
    std::size_t render_rows = 0;
};

}
