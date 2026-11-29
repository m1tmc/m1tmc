// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "ui/components/TuiLayout.hpp"
#include "ui/terminal/TerminalLog.hpp"

namespace m1tmc {

class TerminalLogView {
public:
    void reset();
    void navigate(int offset, TerminalLog& log);
    void toggle_pause(TerminalLog& log);
    void scroll_to(std::size_t offset);

    void set_filter(std::string value);
    const std::string& filter_text() const {
        return filter;
    }

    void set_severity(unsigned char value);

    std::string copy_selection() const;
    TuiPage render(std::size_t rows, TerminalLog& log, std::size_t columns = 120);

private:
    std::vector<std::size_t> matching_rows() const;

    TerminalLogSnapshot frozen;
    std::string filter;
    unsigned char severity = '1';
    std::size_t offset = 0;
    std::size_t detail_offset = 0;
    bool paused = false;
};

}
