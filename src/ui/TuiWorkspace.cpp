#include "ui/TuiWorkspace.hpp"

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

TuiWorkspace::TuiWorkspace(SessionReader sessions, HistorySnapshotReader history, DraftWorkspaceAccess drafts, StatusReader status, InterceptionWorkspaceAccess interception, ScriptWorkspaceAccess scripts, TerminalLog& logs) : sessions(move(sessions)), history(move(history)), drafts(drafts), status(move(status)), logs(logs), repeater(move(drafts)), intercept(move(interception)), scripts(move(scripts)) {}

void TuiWorkspace::set_entities(EntityWorkspaceAccess access) { entities = TuiEntities(move(access)); }
void TuiWorkspace::set_fingerprint(FingerprintWorkspaceAccess access) { fingerprint = TuiFingerprint(move(access)); }
void TuiWorkspace::set_mutations(MutationWorkspaceAccess access, std::filesystem::path directory) { mutations = TuiMutations(move(access), move(directory)); }

void TuiWorkspace::refresh() {
    model.refresh(sessions ? sessions() : vector<SessionSnapshot>{}, history);
    scripts.refresh(model.session);
    repeater.refresh(model.session);
    intercept.refresh(model.session);
    entities.refresh(model.session);
    fingerprint.refresh();
    if (inspector.visible && (!model.session || *model.session != inspector.session)) inspector.close();
}

bool TuiWorkspace::input_active() const {
    if (filter_kind || inspector.input_active() || mutations.input_active()) return true;
    switch (page) {
        case Page::Repeater: return repeater.input_active();
        case Page::Intercept: return intercept.input_active();
        case Page::Scripts: return scripts.input_active();
        case Page::Entities: return entities.input_active();
        case Page::Server: return fingerprint.input_active();
        default: return false;
    }
}

void TuiWorkspace::select_page(Page next) {
    if (input_active()) {
        notice = "Finish the edit or press Esc before switching workspaces.";
        return;
    }
    const auto draft = page == Page::Repeater ? repeater.inspection_packet() : std::optional<PacketHistoryEntry>{};
    const PacketHistoryEntry* selected = nullptr;
    if (draft) selected = &*draft;
    else if (!model.history.entries.empty()) selected = &model.history.entries[model.selected];
    if (next == Page::Intercept && page != next) intercept.open(selected);
    if (next == Page::Scripts && page != next) scripts.open(model.session);
    if (next == Page::Entities && page != next) entities.open(model.session);
    if (next == Page::Server && page != next) fingerprint.open();
    inspector.close();
    mutations.close();
    repeater.visible = next == Page::Repeater;
    if (next != Page::Intercept) intercept.close();
    if (next != Page::Scripts) scripts.close();
    if (next != Page::Entities) entities.close();
    if (next != Page::Server) fingerprint.close();
    if (next == Page::Logs && page != next) {
        log_view.visible = false;
        log_view.toggle(logs);
    }
    log_view.visible = next == Page::Logs;
    if (next != Page::Packets) model.paused = true;
    if (next == Page::Packets && model.bookmarks_only) model.toggle_bookmarks();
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
    if (inspector.input_active()) { inspector.cancel_input(); return; }
    if (mutations.visible && mutations.input_active()) { mutations.key(27); return; }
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
    if (page == Page::Scripts && scripts.input_active()) { scripts.cancel_input(); return; }
    if (page == Page::Entities && entities.input_active()) { entities.cancel_input(); return; }
    if (page == Page::Server && fingerprint.input_active()) { fingerprint.cancel_input(); return; }
    select_page(Page::Packets);
    model.message.clear();
}

void TuiWorkspace::navigate(int offset) {
    if (input_active()) return;
    if (help || page == Page::Status) {
        info_offset = static_cast<size_t>(std::max(0LL, static_cast<long long>(info_offset) + offset));
        return;
    }
    if (mutations.visible) { mutations.navigate(offset); return; }
    if (inspector.visible) { inspector.navigate(offset); return; }
    switch (page) {
        case Page::Packets: model.move_selection(offset); break;
        case Page::Repeater: repeater.move_selection(offset); break;
        case Page::Intercept: intercept.scroll(offset); break;
        case Page::Scripts: scripts.escape(offset < 0 ? "\x1b[A" : "\x1b[B"); break;
        case Page::Entities: entities.navigate(offset); break;
        case Page::Server: fingerprint.navigate(offset); break;
        case Page::Logs: log_view.navigate(offset, logs); break;
        case Page::Status: break;
    }
}

void TuiWorkspace::escape(string_view sequence) {
    constexpr array<string_view, 8> function_keys{"\x1bOP", "\x1bOQ", "\x1bOR", "\x1bOS", "\x1b[15~", "\x1b[17~", "\x1b[18~", "\x1b[19~"};
    constexpr array<string_view, 4> alternate_keys{"\x1b[11~", "\x1b[12~", "\x1b[13~", "\x1b[14~"};
    for (size_t index = 0; index < function_keys.size(); ++index) {
        if (sequence == function_keys[index] || (index < alternate_keys.size() && sequence == alternate_keys[index])) {
            select_page(static_cast<Page>(index));
            return;
        }
    }
    if (help) {
        if (sequence == "\x1b[A" || sequence == "\x1bOA") navigate(-1);
        else if (sequence == "\x1b[B" || sequence == "\x1bOB") navigate(1);
        else if (sequence == "\x1b[5~") navigate(-10);
        else if (sequence == "\x1b[6~") navigate(10);
        return;
    }
    if (mutations.visible) { mutations.escape(sequence); return; }
    if (inspector.visible) { inspector.escape(sequence); return; }
    switch (page) {
        case Page::Scripts: scripts.escape(sequence); return;
        case Page::Entities: entities.escape(sequence); return;
        case Page::Server: fingerprint.escape(sequence); return;
        case Page::Repeater:
            if (repeater.input_active()) { repeater.escape(sequence); return; }
            break;
        default: break;
    }
    if (sequence == "\x1b[A" || sequence == "\x1bOA") navigate(-1);
    else if (sequence == "\x1b[B" || sequence == "\x1bOB") navigate(1);
    else if (sequence == "\x1b[5~") navigate(-10);
    else if (sequence == "\x1b[6~") navigate(10);
}

void TuiWorkspace::paste(unsigned char value) {
    if (mutations.visible) { mutations.paste(value); return; }
    if (inspector.visible) { inspector.paste_character(value); return; }
    if (filter_kind) {
        if (value >= 32 && value <= 126) edit_filter(value);
        return;
    }
    switch (page) {
        case Page::Repeater: repeater.paste_character(value); break;
        case Page::Intercept: intercept.paste_character(value); break;
        case Page::Scripts: scripts.paste(value); break;
        case Page::Entities: entities.paste_character(value); break;
        case Page::Server: fingerprint.paste_character(value); break;
        default: break;
    }
}

void TuiWorkspace::begin_filter(unsigned char kind) {
    filter_kind = kind;
    model.paused = true;
    if (kind == 'x') filter_text = model.exclusions_text();
    else if (kind == '/') filter_text = model.filter.name;
    else filter_text.clear();
}

void TuiWorkspace::edit_filter(unsigned char value) {
    if (value == '\r' || value == '\n') {
        bool applied = false;
        if (filter_kind == '/') applied = model.set_name_filter(filter_text);
        else if (filter_kind == 'z') applied = model.set_size_filter(filter_text);
        else if (filter_kind == 'x') applied = model.set_exclusions(filter_text);
        else applied = model.set_packet_filter(filter_text);
        if (applied) filter_kind = 0;
    } else if (value == 21) filter_text.clear();
    else if (value == 127 || value == 8) {
        if (!filter_text.empty()) filter_text.pop_back();
    } else if (value >= 32 && value <= 126 && filter_text.size() < (filter_kind == 'x' ? 1024U : 64U)) filter_text.push_back(static_cast<char>(value));
}

void TuiWorkspace::create_draft() {
    if (!model.session) { model.message = "Select a packet in an active session."; return; }
    if (page == Page::Entities) {
        const auto packet = entities.packet_for_draft();
        if (!packet) return;
        repeater.create(*packet);
        if (!repeater.visible) { entities.report(repeater.message); return; }
    } else if (!model.history.entries.empty()) repeater.create(model.history.entries[model.selected]);
    else { model.message = "No packet selected. Clear the filters or wait for Play traffic."; return; }
    if (repeater.visible) select_page(Page::Repeater);
    else model.message = repeater.message;
}

void TuiWorkspace::open_inspector() {
    if (!model.session) return;
    if (page == Page::Repeater) {
        const auto draft = repeater.inspection_draft();
        if (draft) inspector.open_draft(*model.session, *draft, drafts);
    } else if (page == Page::Intercept) {
        const auto packet = intercept.inspection_packet();
        if (packet) inspector.open(*model.session, *packet, "held #" + to_string(packet->sequence));
    } else if (page == Page::Packets && !model.history.entries.empty()) {
        const auto& packet = model.history.entries[model.selected];
        inspector.open(*model.session, packet, "sequence " + to_string(packet.sequence));
        model.paused = true;
    }
}

bool TuiWorkspace::key(unsigned char value) {
    if (value == 4) return true;
    if (value == 27) { back(); return false; }
    notice.clear();
    if (input_active()) {
        if (filter_kind) edit_filter(value);
        else if (mutations.visible) mutations.key(value);
        else if (inspector.visible) inspector.key(value);
        else if (page == Page::Repeater) repeater.key(value);
        else if (page == Page::Intercept) intercept.key(value);
        else if (page == Page::Scripts) scripts.key(value);
        else if (page == Page::Entities) entities.key(value);
        else if (page == Page::Server) fingerprint.key(value);
        return false;
    }
    if (value == 'q') return true;
    if (value == '?') { help = !help; info_offset = 0; return false; }
    if (value == '\t' && page != Page::Server) {
        model.next_session();
        inspector.close();
        mutations.close();
        refresh();
        return false;
    }
    if (help || page == Page::Status) {
        if (value == 'j' || value == ']') navigate(5);
        else if (value == 'k' || value == '[') navigate(-5);
        else if (value == 'i' && page == Page::Status) select_page(Page::Packets);
        return false;
    }
    if (mutations.visible) { mutations.key(value); return false; }
    if (inspector.visible) {
        if (value == 'u') inspector.close();
        else inspector.key(value);
        return false;
    }
    if (value == 'u' && (page == Page::Packets || page == Page::Repeater || page == Page::Intercept)) { open_inspector(); return false; }
    if (page == Page::Scripts) { scripts.key(value); return false; }
    if (page == Page::Server) { fingerprint.key(value); return false; }
    if (page == Page::Entities) {
        if (value == 'n') create_draft();
        else entities.key(value);
        return false;
    }
    if (value == 'j') navigate(1);
    else if (value == 'k') navigate(-1);
    else if (value == '[' || value == ']') {
        const int amount = value == '[' ? -5 : 5;
        if (page == Page::Repeater) repeater.scroll(amount);
        else if (page == Page::Intercept) intercept.scroll(amount);
        else if (page == Page::Packets) model.scroll_detail(amount);
        else navigate(amount);
    } else if (page == Page::Logs) {
        if (value == ' ') log_view.toggle_pause(logs);
        else if (value == 'g') select_page(Page::Packets);
    } else if (value == 'v') select_page(page == Page::Repeater ? Page::Packets : Page::Repeater);
    else if (value == 't') select_page(page == Page::Intercept ? Page::Packets : Page::Intercept);
    else if (value == 'g') select_page(Page::Logs);
    else if (value == 'i') select_page(Page::Status);
    else if (page == Page::Intercept) intercept.key(value);
    else if (page == Page::Repeater) {
        if (value == 'M') {
            const auto draft = repeater.inspection_draft();
            if (model.session && draft) mutations.open(*model.session, *draft);
            else repeater.message = "Select a draft first.";
        } else if (value == 'S') select_page(Page::Scripts);
        else repeater.key(value);
    } else {
        switch (value) {
            case ' ': model.toggle_pause(); break;
            case 'd': model.cycle_direction(); break;
            case 'o': model.cycle_origin(); break;
            case 'a': model.clear_filters(); break;
            case 'h': model.hide_selected_type(); break;
            case 'b': model.toggle_bookmark(); break;
            case 'B': model.toggle_bookmarks(); break;
            case 'n': create_draft(); break;
            case 'S': select_page(Page::Scripts); break;
            case 'E': select_page(Page::Entities); break;
            case 'F': select_page(Page::Server); break;
            case 'f': case '/': case 'z': case 'x': begin_filter(value); break;
            default: break;
        }
    }
    return false;
}

vector<string> TuiWorkspace::help_lines() const {
    vector<string> lines{"Esc cancels an edit first; otherwise it returns to packets.", "? closes help. q or Ctrl+D quits; Ctrl+C stops the proxy.", ""};
    if (mutations.visible) {
        lines.insert(lines.end(), {"Mutation previews", "g: recipe; field slotId 0,1,8,9 or bytes 16 772 [offset].", "j/k: cases. [ ]: details. u: read-only candidate bytes.", "d: copy a valid case to an unsent draft. F2 opens drafts.", "w: save JSON. S: save script. These actions send nothing.", "Rejected cases stay inspectable; validators do not prove acceptance."});
    } else if (inspector.visible) {
        lines.insert(lines.end(), {"Byte inspector", "Arrows/hjkl: move. +/-: length. f: byte/field selection.", "n/p: overlapping fields. 0/$: start/end. PgUp/PgDn: page.", "[xx]: full bytes. {xx}: shared packed bits; Masks shows ownership.", "i: numeric candidates. t: candidate endian, not protocol endian.", "Drafts only: e edits selection; c compares at the same offsets.", "Enter/Ctrl+S: apply locally. Ctrl+U: clear. Ctrl+R: restore.", "Field edits preserve neighboring bits. Raw edits may change length.", "u returns to the source view. Esc returns to packets."});
    } else switch (page) {
        case Page::Packets:
            lines.insert(lines.end(), {"Packet list", "Arrows/j/k: select and freeze the view. Space: live/pause.", "Tab: next active session. [ ]: scroll packet details.", "u: semantic byte inspector. n: create an unsent draft.", "/: name contains. f: packet ID. d: direction. o: origin.", "z: size min:max. h: hide this type. x: edit excluded types.", "Example exclusions: s2c:0x26,c2s:0x1b; bare IDs hide both ways.", "Blank input clears one filter; a clears all. Filters combine.", "Filters change this list only; traffic and capture continue.", "b: bookmark/unmark. B: bookmarks. Esc: packet list.", "Bookmarks own their bytes until removed or the session closes.", "v/t/S/E/F also open Repeater/Intercept/Scripts/Entities/Server."});
            break;
        case Page::Repeater:
            lines.insert(lines.end(), {"Repeater", "Arrows/j/k: draft. [ ]: details. u: semantic byte editor.", "E: field path=value. e: hex. J: complete NBT/text or packet JSON.", "Nested examples: location.x=-1, flags.onGround=true.", "Strings use JSON quotes. Typed edits preserve the field layout.", "Documents: arrows/Home/End/Delete; Enter newline; Ctrl+S apply.", "Ctrl+U clears; Ctrl+R restores. Esc cancels document edits.", "c: compare. r: reset. x: delete. M: mutation previews.", "s then Enter: send once. Editing and resetting send nothing.", "Queued/written reports transport progress, not Minecraft acceptance.", "Drafts expire with their session. F1 then n creates another."});
            break;
        case Page::Intercept:
            lines.insert(lines.end(), {"One-shot interception", "a: rule, e.g. c2s 0x34 30000. Timeout is ms (default 5000).", "Enter arms. Matching uses the outgoing packet after transforms.", "f/d: forward/drop held head, then Enter to confirm.", "e/E: hex/field edit. c: compare. r: reset. u: inspect bytes.", "Saving an edit stays local; f then Enter forwards edited bytes.", "x then Enter disables and releases original buffered traffic.", "A hold blocks its direction, including later nonmatching packets.", "Timeout/overflow/disable forwards originals and discards edits.", "Esc changes the UI only; an armed rule or hold remains active."});
            break;
        case Page::Scripts:
            lines.insert(lines.end(), {"Saved scripts", "n: new. e: edit. f: files. Enter: load. t: execution trace.", "Ctrl+E: finish editing. Ctrl+S/s: save. v: validate.", "r: run the saved buffer on the selected session. x: stop.", "Tab: next active session. d: discard unsaved changes (confirm).", "Esc leaves editing; a second Esc returns to packets.", "The unsaved buffer is retained. Leaving the tab does not stop a run.", "Save and validate do not execute; r is the explicit run action."});
            break;
        case Page::Entities:
            lines.insert(lines.end(), {"Entity research", "Enter: timeline, then original packet. u: bytes. n: draft.", "/: name/UUID/exact numeric ID. name:42 and uuid:42 are explicit.", "a: open/all lifetimes. x: clear. [ ]: lifetime. { }: details.", "b: previous entity view. Tab: active session. Space: live/pause.", "Identity comes from received originals; injected sends are excluded."});
            break;
        case Page::Server:
            lines.insert(lines.end(), {"Passive server research", "Enter: supporting evidence, then original reply. r: request bytes.", "u: byte inspector. b: previous view. [ ]: details. /: filter.", "Tab: retained session, or before/after during comparison.", "e: all evidence. a: all sessions. Space: live/pause.", "s: export scope. o: open saved. c: compare. l: live data.", "No probes are sent. Evidence stays scoped to its source session.", "Confidence measures inference; a channel alone does not prove a plugin.", "Not observed in a sample does not prove absence or removal."});
            break;
        case Page::Logs:
            lines.insert(lines.end(), {"Proxy logs", "Up/k: older lines. Down/j: newer. PgUp/PgDn: page.", "Space: live/pause. g or Esc: packets.", "The buffer keeps 256 completed lines, up to 512 characters each."});
            break;
        case Page::Status:
            lines.insert(lines.end(), {"Session and capture status", "Current session, crypto/compression, filters, retention and capture.", "Tab: next active session. Arrows or PgUp/PgDn: scroll.", "No packets are sent by opening this screen."});
            break;
    }
    return lines;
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
        if (line.empty()) lines.emplace_back();
        for (size_t start = 0; start < line.size(); start += width) lines.push_back(line.substr(start, width));
    }
    const size_t count = screen.size() - 4;
    info_offset = min(info_offset, lines.size() > count ? lines.size() - count : 0);
    for (size_t row = 0; row < count && info_offset + row < lines.size(); ++row) screen[2 + row] = lines[info_offset + row];
    screen[screen.size() - 2] = to_string(info_offset + 1) + "-" + to_string(min(info_offset + count, lines.size())) + " / " + to_string(lines.size()) + " lines";
    screen.back() = help ? "Up/Down scroll | PgUp/PgDn page | ? close help | Esc packets" : "Up/Down scroll | PgUp/PgDn page | Tab session | Esc packets";
    return screen;
}

vector<string> TuiWorkspace::render(size_t columns, size_t rows) {
    if (columns < 80 || rows < 24) return {"m1tmc: terminal must be at least 80 columns x 24 rows.", "Resize the terminal, or press q to quit."};
    columns = min(columns, size_t{200});
    rows = min(rows, size_t{70});
    vector<string> screen(rows - 2);
    if (help || page == Page::Status) screen = render_info(move(screen), columns);
    else if (mutations.visible) screen = mutations.render(move(screen), columns);
    else if (inspector.visible) screen = inspector.render(move(screen), columns);
    else switch (page) {
        case Page::Packets: screen = model.render(columns, rows - 2); break;
        case Page::Repeater: screen = repeater.render(move(screen), columns); break;
        case Page::Intercept: screen = intercept.render(move(screen), columns); break;
        case Page::Scripts: screen = scripts.render(move(screen), columns); break;
        case Page::Entities: screen = entities.render(move(screen), columns); break;
        case Page::Server: screen = fingerprint.render(move(screen), columns); break;
        case Page::Logs: screen = log_view.render(move(screen), logs); break;
        case Page::Status: break;
    }
    if (filter_kind) {
        string label = "Packet ID";
        if (filter_kind == '/') label = "Name contains";
        else if (filter_kind == 'z') label = "Bytes min:max";
        else if (filter_kind == 'x') label = "Exclude IDs";
        const string prefix = label + ": ";
        const size_t available = columns - prefix.size() - 2;
        screen[screen.size() - 2] = prefix + filter_text.substr(filter_text.size() > available ? filter_text.size() - available : 0) + "_";
        screen.back() = "Enter apply | Ctrl+U clear | Esc cancel";
    }
    if (!notice.empty()) screen[screen.size() - 3] = notice;
    const auto interception_status = intercept.summary();
    if (page != Page::Intercept && !interception_status.empty()) screen[0] = interception_status + " | " + screen[0];
    constexpr array<string_view, 8> labels{"F1 Packets", "F2 Repeater", "F3 Intercept", "F4 Scripts", "F5 Entities", "F6 Server", "F7 Logs", "F8 Status"};
    vector<string> result{"m1tmc  ", ""};
    for (size_t index = 0; index < labels.size(); ++index) {
        auto& line = result[index / 4];
        if (index % 4) line += "  ";
        if (static_cast<size_t>(page) == index) line += '[' + string(labels[index]) + ']';
        else line += labels[index];
    }
    result[1] += input_active() ? "  |  Esc cancel  Ctrl+D Quit" : "  |  ? Help  q Quit";
    result.insert(result.end(), screen.begin(), screen.end());
    for (auto& line : result) line = terminal_text(line, columns - 1);
    return result;
}

}
