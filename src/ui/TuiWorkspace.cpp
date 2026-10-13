#include "ui/TuiWorkspace.hpp"
#include "ui/TuiModel.hpp"

#include <algorithm>
#include <array>
#include <utility>

namespace m1tmc {

using std::array;
using std::min;
using std::move;
using std::size_t;
using std::string;
using std::string_view;
using std::to_string;
using std::vector;

namespace {

constexpr size_t MAXIMUM_HEX_FILTER_CHARACTERS = 1024;
constexpr size_t MAXIMUM_NAME_FILTER_CHARACTERS = 64;

}

TuiWorkspace::TuiWorkspace(SessionReader sessions, HistorySnapshotReader history, DraftWorkspaceAccess drafts, StatusReader status, InterceptionWorkspaceAccess interception, ScriptWorkspaceAccess scripts, TerminalLog& logs) : sessions(move(sessions)), history(move(history)), drafts(drafts), status(move(status)), logs(logs), repeater(move(drafts)), intercept(move(interception)), scripts(move(scripts)) {}

void TuiWorkspace::set_entities(EntityWorkspaceAccess access) {
    entities = TuiEntities(move(access));
}

void TuiWorkspace::set_fingerprint(FingerprintWorkspaceAccess access) {
    fingerprint = TuiFingerprint(move(access));
}

void TuiWorkspace::set_mutations(MutationWorkspaceAccess access, std::filesystem::path directory) {
    campaigns = TuiCampaigns(directory.empty() ? std::filesystem::path("m1tmc-campaigns") : directory.parent_path() / "campaigns");
    mutations = TuiMutations(move(access), move(directory));
}

void TuiWorkspace::refresh() {
    model.refresh(sessions ? sessions() : vector<SessionSnapshot>{}, history);
    scripts.refresh(model.session);
    repeater.refresh(model.session);
    intercept.refresh(model.session);
    entities.refresh(model.session);
    fingerprint.refresh();
    if (inspector.visible && (!model.session || *model.session != inspector.session)) {
        inspector.close();
    }
}

bool TuiWorkspace::input_active() const {
    if (filter_kind || inspector.input_active() || mutations.input_active()) {
        return true;
    }
    switch (page) {
        case Page::Repeater:
            return repeater.input_active();
        case Page::Intercept:
            return intercept.input_active();
        case Page::Scripts:
            return scripts.input_active();
        case Page::Entities:
            return entities.input_active();
        case Page::Server:
            return fingerprint.input_active();
        case Page::Campaigns:
            return campaigns.input_active();
        default:
            return false;
    }
}

void TuiWorkspace::select_page(Page next) {
    if (input_active()) {
        notice = "Finish the edit or press Esc before switching workspaces.";
        return;
    }
    const auto draft = page == Page::Repeater ? repeater.inspection_packet() : std::optional<PacketHistoryEntry>{};
    const PacketHistoryEntry* selected = nullptr;
    if (draft) {
        selected = &*draft;
    } else if (!model.history.entries.empty()) {
        selected = &model.history.entries[model.selected];
    }
    if (next == Page::Intercept && page != next) {
        intercept.open(selected);
    }
    if (next == Page::Scripts && page != next) {
        scripts.open(model.session);
    }
    if (next == Page::Entities && page != next) {
        entities.open(model.session);
    }
    if (next == Page::Server && page != next) {
        fingerprint.open();
    }
    if (next == Page::Campaigns && page != next) {
        campaigns.open();
    }
    inspector.close();
    mutations.close();
    repeater.visible = next == Page::Repeater;
    if (next != Page::Intercept) {
        intercept.close();
    }
    if (next != Page::Scripts) {
        scripts.close();
    }
    if (next != Page::Entities) {
        entities.close();
    }
    if (next != Page::Server) {
        fingerprint.close();
    }
    if (next != Page::Campaigns) {
        campaigns.close();
    }
    if (next == Page::Logs && page != next) {
        log_view.reset();
    }
    if (next != Page::Packets) {
        model.paused = true;
    }
    if (next == Page::Packets && model.bookmarks_only) {
        model.toggle_bookmarks();
    }
    page = next;
    help = false;
    info_offset = 0;
    notice.clear();
}

void TuiWorkspace::back() {
    notice.clear();
    if (filter_kind) {
        filter_kind = 0;
        filter_text.clear();
        model.message = "Filter edit cancelled.";
        return;
    }
    if (inspector.input_active()) {
        inspector.cancel_input();
        return;
    }
    if (mutations.visible && mutations.input_active()) {
        mutations.key(TERMINAL_KEY_ESCAPE);
        return;
    }
    if (page == Page::Repeater && repeater.input_active()) {
        repeater.cancel_input();
        repeater.message = "Cancelled. Draft unchanged; nothing sent.";
        return;
    }
    if (page == Page::Intercept && intercept.input_active()) {
        intercept.cancel_input();
        intercept.message = "Cancelled. Interception unchanged.";
        return;
    }
    if (page == Page::Scripts && scripts.input_active()) {
        scripts.cancel_input();
        return;
    }
    if (page == Page::Entities && entities.input_active()) {
        entities.cancel_input();
        return;
    }
    if (page == Page::Server && fingerprint.input_active()) {
        fingerprint.cancel_input();
        return;
    }
    if (page == Page::Campaigns && campaigns.input_active()) {
        campaigns.cancel_input();
        return;
    }
    select_page(Page::Packets);
    model.message.clear();
}

void TuiWorkspace::navigate(int offset) {
    if (input_active()) {
        return;
    }
    if (help || page == Page::Status) {
        info_offset = static_cast<size_t>(std::max(0LL, static_cast<long long>(info_offset) + offset));
        return;
    }
    if (mutations.visible) {
        mutations.navigate(offset);
        return;
    }
    if (inspector.visible) {
        inspector.navigate(offset);
        return;
    }
    switch (page) {
        case Page::Packets:
            model.move_selection(offset);
            break;
        case Page::Repeater:
            repeater.move_selection(offset);
            break;
        case Page::Intercept:
            intercept.scroll(offset);
            break;
        case Page::Scripts:
            scripts.escape(offset < 0 ? "\x1b[A" : "\x1b[B");
            break;
        case Page::Entities:
            entities.navigate(offset);
            break;
        case Page::Server:
            fingerprint.navigate(offset);
            break;
        case Page::Campaigns:
            campaigns.navigate(offset);
            break;
        case Page::Logs:
            log_view.navigate(offset, logs);
            break;
        case Page::Status:
            break;
    }
}

void TuiWorkspace::escape(string_view sequence) {
    constexpr array<string_view, 9> function_keys{"\x1bOP", "\x1bOQ", "\x1bOR", "\x1bOS", "\x1b[15~", "\x1b[17~", "\x1b[18~", "\x1b[19~", "\x1b[20~"};
    constexpr array<string_view, 4> alternate_keys{"\x1b[11~", "\x1b[12~", "\x1b[13~", "\x1b[14~"};
    for (size_t index = 0; index < function_keys.size(); ++index) {
        if (sequence == function_keys[index] || (index < alternate_keys.size() && sequence == alternate_keys[index])) {
            select_page(static_cast<Page>(index));
            return;
        }
    }
    if (help) {
        if (sequence == "\x1b[A" || sequence == "\x1bOA") {
            navigate(-1);
        } else if (sequence == "\x1b[B" || sequence == "\x1bOB") {
            navigate(1);
        } else if (sequence == "\x1b[5~") {
            navigate(-TERMINAL_PAGE_STEP);
        } else if (sequence == "\x1b[6~") {
            navigate(TERMINAL_PAGE_STEP);
        }
        return;
    }
    if (mutations.visible) {
        mutations.escape(sequence);
        return;
    }
    if (inspector.visible) {
        inspector.escape(sequence);
        return;
    }
    switch (page) {
        case Page::Scripts:
            scripts.escape(sequence);
            return;
        case Page::Entities:
            entities.escape(sequence);
            return;
        case Page::Server:
            fingerprint.escape(sequence);
            return;
        case Page::Campaigns:
            campaigns.escape(sequence);
            return;
        case Page::Repeater:
            if (repeater.input_active()) {
                repeater.escape(sequence);
                return;
            }
            break;
        default:
            break;
    }
    if (sequence == "\x1b[A" || sequence == "\x1bOA") {
        navigate(-1);
    } else if (sequence == "\x1b[B" || sequence == "\x1bOB") {
        navigate(1);
    } else if (sequence == "\x1b[5~") {
        navigate(-TERMINAL_PAGE_STEP);
    } else if (sequence == "\x1b[6~") {
        navigate(TERMINAL_PAGE_STEP);
    }
}

void TuiWorkspace::paste(unsigned char value) {
    if (mutations.visible) {
        mutations.paste(value);
        return;
    }
    if (inspector.visible) {
        inspector.paste_character(value);
        return;
    }
    if (filter_kind) {
        if (value >= ' ' && value <= '~') {
            edit_filter(value);
        }
        return;
    }
    switch (page) {
        case Page::Repeater:
            repeater.paste_character(value);
            break;
        case Page::Intercept:
            intercept.paste_character(value);
            break;
        case Page::Scripts:
            scripts.paste(value);
            break;
        case Page::Entities:
            entities.paste_character(value);
            break;
        case Page::Server:
            fingerprint.paste_character(value);
            break;
        case Page::Campaigns:
            campaigns.paste(value);
            break;
        default:
            break;
    }
}

void TuiWorkspace::begin_filter(unsigned char kind) {
    filter_kind = kind;
    model.paused = true;
    if (kind == 'x') {
        filter_text = model.exclusions_text();
    } else if (kind == '/') {
        filter_text = model.filter.name;
    } else {
        filter_text.clear();
    }
}

void TuiWorkspace::edit_filter(unsigned char value) {
    if (value == '\r' || value == '\n') {
        bool applied = false;
        if (filter_kind == '/') {
            applied = model.set_name_filter(filter_text);
        } else if (filter_kind == 'z') {
            applied = model.set_size_filter(filter_text);
        } else if (filter_kind == 'x') {
            applied = model.set_exclusions(filter_text);
        } else {
            applied = model.set_packet_filter(filter_text);
        }
        if (applied) {
            filter_kind = 0;
        }
    } else if (value == TERMINAL_KEY_CLEAR) {
        filter_text.clear();
    } else if (value == TERMINAL_KEY_DELETE || value == TERMINAL_KEY_BACKSPACE) {
        if (!filter_text.empty()) {
            filter_text.pop_back();
        }
    } else if (value >= ' ' && value <= '~' && filter_text.size() < (filter_kind == 'x' ? MAXIMUM_HEX_FILTER_CHARACTERS : MAXIMUM_NAME_FILTER_CHARACTERS)) {
        filter_text.push_back(static_cast<char>(value));
    }
}

void TuiWorkspace::create_draft() {
    if (!model.session) {
        model.message = "Select a packet in an active session.";
        return;
    }
    if (page == Page::Entities) {
        const auto packet = entities.packet_for_draft();
        if (!packet) {
            return;
        }
        repeater.create(*packet);
        if (!repeater.visible) {
            entities.report(repeater.message);
            return;
        }
    } else if (!model.history.entries.empty()) {
        repeater.create(model.history.entries[model.selected]);
    } else {
        model.message = "No packet selected. Clear the filters or wait for Play traffic.";
        return;
    }
    if (repeater.visible) {
        select_page(Page::Repeater);
    } else {
        model.message = repeater.message;
    }
}

void TuiWorkspace::open_inspector() {
    if (!model.session) {
        return;
    }
    if (page == Page::Repeater) {
        const auto draft = repeater.inspection_draft();
        if (draft) {
            inspector.open_draft(*model.session, *draft, drafts);
        }
    } else if (page == Page::Intercept) {
        const auto packet = intercept.inspection_packet();
        if (packet) {
            inspector.open(*model.session, *packet, "held #" + to_string(packet->sequence));
        }
    } else if (page == Page::Packets && !model.history.entries.empty()) {
        const auto& packet = model.history.entries[model.selected];
        inspector.open(*model.session, packet, "sequence " + to_string(packet.sequence));
        model.paused = true;
    }
}

void TuiWorkspace::edit_active_input(unsigned char value) {
    if (filter_kind) {
        edit_filter(value);
    } else if (mutations.visible) {
        mutations.key(value);
    } else if (inspector.visible) {
        inspector.key(value);
    } else {
        switch (page) {
            case Page::Repeater:
                repeater.key(value);
                break;
            case Page::Intercept:
                intercept.key(value);
                break;
            case Page::Scripts:
                scripts.key(value);
                break;
            case Page::Entities:
                entities.key(value);
                break;
            case Page::Server:
                fingerprint.key(value);
                break;
            case Page::Campaigns:
                campaigns.key(value);
                break;
            default:
                break;
        }
    }
}

bool TuiWorkspace::handle_navigation_key(unsigned char value) {
    if (value == 'j') {
        navigate(1);
        return true;
    }
    if (value == 'k') {
        navigate(-1);
        return true;
    }
    if (value != '[' && value != ']') {
        return false;
    }
    const int amount = value == '[' ? -5 : 5;
    switch (page) {
        case Page::Repeater:
            repeater.scroll(amount);
            break;
        case Page::Intercept:
            intercept.scroll(amount);
            break;
        case Page::Packets:
            model.scroll_detail(amount);
            break;
        default:
            navigate(amount);
            break;
    }
    return true;
}

void TuiWorkspace::handle_page_key(unsigned char value) {
    if (page == Page::Logs) {
        if (value == ' ') {
            log_view.toggle_pause(logs);
        } else if (value == 'g') {
            select_page(Page::Packets);
        }
        return;
    }
    switch (value) {
        case 'v':
            select_page(page == Page::Repeater ? Page::Packets : Page::Repeater);
            return;
        case 't':
            select_page(page == Page::Intercept ? Page::Packets : Page::Intercept);
            return;
        case 'g':
            select_page(Page::Logs);
            return;
        case 'i':
            select_page(Page::Status);
            return;
        default:
            break;
    }
    if (page == Page::Intercept) {
        intercept.key(value);
        return;
    }
    if (page == Page::Repeater) {
        if (value == 'M') {
            const auto draft = repeater.inspection_draft();
            if (model.session && draft) {
                mutations.open(*model.session, *draft);
            } else {
                repeater.message = "Select a draft first.";
            }
        } else if (value == 'S') {
            select_page(Page::Scripts);
        } else {
            repeater.key(value);
        }
        return;
    }
    switch (value) {
        case ' ':
            model.toggle_pause();
            break;
        case 'd':
            model.cycle_direction();
            break;
        case 'o':
            model.cycle_origin();
            break;
        case 'a':
            model.clear_filters();
            break;
        case 'h':
            model.hide_selected_type();
            break;
        case 'b':
            model.toggle_bookmark();
            break;
        case 'B':
            model.toggle_bookmarks();
            break;
        case 'n':
            create_draft();
            break;
        case 'S':
            select_page(Page::Scripts);
            break;
        case 'E':
            select_page(Page::Entities);
            break;
        case 'F':
            select_page(Page::Server);
            break;
        case 'f':
        case '/':
        case 'z':
        case 'x':
            begin_filter(value);
            break;
        default:
            break;
    }
}

bool TuiWorkspace::key(unsigned char value) {
    if (value == TERMINAL_KEY_QUIT) {
        return true;
    }
    if (value == TERMINAL_KEY_ESCAPE) {
        back();
        return false;
    }
    notice.clear();
    if (input_active()) {
        edit_active_input(value);
        return false;
    }
    if (value == 'q') {
        return true;
    }
    if (value == '?') {
        help = !help;
        info_offset = 0;
        return false;
    }
    if (value == '\t' && page != Page::Server && page != Page::Campaigns) {
        model.next_session();
        inspector.close();
        mutations.close();
        refresh();
        return false;
    }
    if (help || page == Page::Status) {
        if (value == 'j' || value == ']') {
            navigate(5);
        } else if (value == 'k' || value == '[') {
            navigate(-5);
        } else if (value == 'i' && page == Page::Status) {
            select_page(Page::Packets);
        }
        return false;
    }
    if (mutations.visible) {
        mutations.key(value);
        return false;
    }
    if (inspector.visible) {
        if (value == 'u') {
            inspector.close();
        } else {
            inspector.key(value);
        }
        return false;
    }
    if (value == 'u' && (page == Page::Packets || page == Page::Repeater || page == Page::Intercept)) {
        open_inspector();
        return false;
    }
    if (page == Page::Scripts) {
        scripts.key(value);
        return false;
    }
    if (page == Page::Server) {
        fingerprint.key(value);
        return false;
    }
    if (page == Page::Campaigns) {
        campaigns.key(value);
        return false;
    }
    if (page == Page::Entities) {
        if (value == 'n') {
            create_draft();
        } else {
            entities.key(value);
        }
        return false;
    }
    if (!handle_navigation_key(value)) {
        handle_page_key(value);
    }
    return false;
}

vector<string> TuiWorkspace::render_info(vector<string> screen, size_t columns) {
    screen[0] = help ? "Help | current workspace" : "Status | selected session and capture";
    auto content = help ? help_lines() : model.status_lines();
    if (!help) {
        content.push_back("");
        const auto extra = status ? status() : vector<string>{"Capture: off"};
        content.insert(content.end(), extra.begin(), extra.end());
    }
    vector<string> lines;
    const size_t width = columns - 1;
    for (const auto& line : content) {
        if (line.empty()) {
            lines.emplace_back();
        }
        for (size_t start = 0; start < line.size(); start += width) {
            lines.push_back(line.substr(start, width));
        }
    }
    const size_t count = screen.size() - 4;
    info_offset = min(info_offset, lines.size() > count ? lines.size() - count : 0);
    for (size_t row = 0; row < count && info_offset + row < lines.size(); ++row) {
        screen[2 + row] = lines[info_offset + row];
    }
    screen[screen.size() - 2] = to_string(info_offset + 1) + "-" + to_string(min(info_offset + count, lines.size())) + " / " + to_string(lines.size()) + " lines";
    screen.back() = help ? "Up/Down scroll | PgUp/PgDn page | ? close help | Esc packets" : "Up/Down scroll | PgUp/PgDn page | Tab session | Esc packets";
    return screen;
}

vector<string> TuiWorkspace::render(size_t columns, size_t rows) {
    if (columns < MINIMUM_TERMINAL_COLUMNS || rows < MINIMUM_WORKSPACE_ROWS) {
        return {"m1tmc: terminal must be at least 80 columns x 24 rows.", "Resize the terminal, or press q to quit."};
    }
    columns = min(columns, MAXIMUM_TERMINAL_COLUMNS);
    rows = min(rows, MAXIMUM_TERMINAL_ROWS);
    vector<string> screen(rows - 2);
    if (help || page == Page::Status) {
        screen = render_info(move(screen), columns);
    } else if (mutations.visible) {
        screen = mutations.render(move(screen), columns);
    } else if (inspector.visible) {
        screen = inspector.render(move(screen), columns);
    } else {
        switch (page) {
            case Page::Packets:
                screen = model.render(columns, rows - 2);
                break;
            case Page::Repeater:
                screen = repeater.render(move(screen), columns);
                break;
            case Page::Intercept:
                screen = intercept.render(move(screen), columns);
                break;
            case Page::Scripts:
                screen = scripts.render(move(screen), columns);
                break;
            case Page::Entities:
                screen = entities.render(move(screen), columns);
                break;
            case Page::Server:
                screen = fingerprint.render(move(screen), columns);
                break;
            case Page::Campaigns:
                screen = campaigns.render(move(screen), columns);
                break;
            case Page::Logs:
                screen = log_view.render(move(screen), logs);
                break;
            case Page::Status:
                break;
        }
    }
    if (filter_kind) {
        string label = "Packet ID";
        if (filter_kind == '/') {
            label = "Name contains";
        } else if (filter_kind == 'z') {
            label = "Bytes min:max";
        } else if (filter_kind == 'x') {
            label = "Exclude IDs";
        }
        const string prefix = label + ": ";
        const size_t available = columns - prefix.size() - 2;
        screen[screen.size() - 2] = prefix + filter_text.substr(filter_text.size() > available ? filter_text.size() - available : 0) + "_";
        screen.back() = "Enter apply | Ctrl+U clear | Esc cancel";
    }
    if (!notice.empty()) {
        screen[screen.size() - 3] = notice;
    }
    const auto interception_status = intercept.summary();
    if (page != Page::Intercept && !interception_status.empty()) {
        screen[0] = interception_status + " | " + screen[0];
    }
    constexpr array<string_view, 9> labels{"F1 Packets", "F2 Repeater", "F3 Intercept", "F4 Scripts", "F5 Entities", "F6 Server", "F7 Logs", "F8 Status", "F9 Runs"};
    vector<string> result{"m1tmc  ", ""};
    for (size_t index = 0; index < labels.size(); ++index) {
        auto& line = result[index < 4 ? 0 : 1];
        if (index != 0 && index != 4) {
            line += "  ";
        }
        if (static_cast<size_t>(page) == index) {
            line += '[' + string(labels[index]) + ']';
        } else {
            line += labels[index];
        }
    }
    result[1] += input_active() ? " | Esc cancel Ctrl+D Quit" : " | ? Help q Quit";
    result.insert(result.end(), screen.begin(), screen.end());
    for (auto& line : result) {
        line = terminal_text(line, columns - 1);
    }
    return result;
}

}
