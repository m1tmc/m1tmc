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
    void start_load(std::filesystem::path path, bool reload);
    void reload();
    std::string render_page(TuiPage page, std::size_t columns, std::size_t rows);
    using LoadResult = std::expected<std::unique_ptr<CaptureIndex>, std::string>;
    CaptureInspectionOptions initial_options;
    std::unique_ptr<CaptureIndex> index;
    std::unique_ptr<CaptureBrowser> browser;
    std::future<LoadResult> loading;
    std::stop_source cancellation;
    std::filesystem::path pending_path;
    TuiTextInput text;
    std::string input;
    std::string message;
    bool home;
    bool editing = true;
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
