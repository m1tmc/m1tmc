#include "ui/TerminalUi.hpp"
#include "ui/TerminalLog.hpp"
#include "ui/TuiByteInspector.hpp"
#include <algorithm>

#include <boost/asio/posix/stream_descriptor.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/write.hpp>
#include <boost/system/system_error.hpp>

#include <array>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <deque>
#include <fcntl.h>
#include <iostream>
#include <mutex>
#include <streambuf>
#include <stdexcept>
#include <system_error>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>
#include <utility>

namespace m1tmc {

using boost::asio::async_write;
using boost::asio::buffer;
using boost::asio::io_context;
using boost::asio::posix::stream_descriptor;
using boost::asio::steady_timer;
using boost::system::error_code;
using std::array;
using std::cerr;
using std::chrono::milliseconds;
using std::cout;
using std::enable_shared_from_this;
using std::lock_guard;
using std::make_shared;
using std::move;
using std::size_t;
using std::streambuf;
using std::streamsize;
using std::string;
using std::string_view;
using std::vector;

namespace {

void assign_duplicate(stream_descriptor& stream, int source) {
    const int descriptor = dup(source);
    if (descriptor < 0) throw std::system_error(errno, std::generic_category(), "Could not duplicate terminal descriptor");
    error_code error;
    stream.assign(descriptor, error);
    if (error) {
        ::close(descriptor);
        throw boost::system::system_error(error);
    }
}

}

struct TerminalUi::State : enable_shared_from_this<State> {
    State(io_context& context, SessionReader sessions, HistorySnapshotReader history, DraftWorkspaceAccess drafts, StatusReader status, InterceptionWorkspaceAccess interception, ScriptWorkspaceAccess script_access) : context(context), input(context), output(context), timer(context), sessions(move(sessions)), history(move(history)), drafts(drafts), repeater(move(drafts)), intercept(move(interception)), scripts(move(script_access)), status(move(status)) {}

    ~State() {
        stop();
    }

    void initialize() {
        if (!TerminalUi::supported()) throw std::runtime_error("TUI requires interactive stdin/stdout and TERM other than dumb");
        if (tcgetattr(STDIN_FILENO, &original) != 0) throw std::system_error(errno, std::generic_category(), "Could not read terminal settings");
        input_flags = fcntl(STDIN_FILENO, F_GETFL);
        output_flags = fcntl(STDOUT_FILENO, F_GETFL);
        if (input_flags < 0 || output_flags < 0) throw std::system_error(errno, std::generic_category(), "Could not read terminal flags");
        assign_duplicate(input, STDIN_FILENO);
        assign_duplicate(output, STDOUT_FILENO);
        auto settings = original;
        settings.c_lflag &= ~(ICANON | ECHO | IEXTEN);
        settings.c_iflag &= ~(IXON | ICRNL);
        settings.c_cc[VMIN] = 1;
        settings.c_cc[VTIME] = 0;
        settings.c_cc[VSUSP] = _POSIX_VDISABLE;
        if (tcsetattr(STDIN_FILENO, TCSANOW, &settings) != 0) throw std::system_error(errno, std::generic_category(), "Could not configure terminal input");
        configured = true;
        cout.flush();
        cerr.flush();
        previous_output = cout.rdbuf(&logs);
        previous_error = cerr.rdbuf(&logs);
    }

    void stop() {
        if (stopped) return;
        stopped = true;
        error_code ignored;
        input.close(ignored);
        output.close(ignored);
        try { timer.cancel(); } catch (const boost::system::system_error&) {}
        if (previous_output) cout.rdbuf(previous_output);
        if (previous_error) cerr.rdbuf(previous_error);
        if (configured) {
            tcsetattr(STDIN_FILENO, TCSANOW, &original);
            fcntl(STDIN_FILENO, F_SETFL, input_flags);
            fcntl(STDOUT_FILENO, F_SETFL, output_flags);
        }
        if (entered) {
            constexpr string_view restore = "\x1b[?2004l\x1b[0m\x1b[?25h\x1b[?1049l";
            const auto ignored_write = ::write(STDOUT_FILENO, restore.data(), restore.size());
            static_cast<void>(ignored_write);
        }
        repeater.close();
        mutations.close();
        inspector.close();
        drafts = {};
        intercept.close();
        sessions = {};
        history = {};
        status = {};
        entities.close();
        fingerprint.close();
    }

    void read() {
        input.async_read_some(buffer(keys), [self = shared_from_this()](const error_code& error, size_t count) {
            if (self->stopped) return;
            if (error) {
                self->context.stop();
                return;
            }
            for (size_t index = 0; index < count; ++index) self->key(static_cast<unsigned char>(self->keys[index]));
            self->read();
        });
    }

    void back() {
        if (mutations.visible) {
            if (mutations.input_active()) { mutations.cancel_input(); return; }
            mutations.close();
            repeater.visible = false;
            if (model.bookmarks_only) model.toggle_bookmarks();
            return;
        }
        if (fingerprint.visible) {
            if (fingerprint.input_active()) { fingerprint.cancel_input(); return; }
            fingerprint.close();
            if (model.bookmarks_only) model.toggle_bookmarks();
            return;
        }
        if (entities.visible) {
            if (entities.input_active()) { entities.cancel_input(); return; }
            entities.close();
            if (model.bookmarks_only) model.toggle_bookmarks();
            return;
        }
        if (view.back) { view.back(); return; }
        if (inspector.input_active()) { inspector.key(27); return; }
        if (scripts.visible) { scripts.close(); if (model.bookmarks_only) model.toggle_bookmarks(); return; }
        if (editing_filter) {
            editing_filter = false;
            filter_text.clear();
            model.message = "Filter edit cancelled.";
            return;
        }
        if (intercept.input_active()) {
            intercept.cancel_input();
            intercept.message = "Cancelled. Interception unchanged.";
            return;
        }
        if (repeater.input_active()) {
            repeater.cancel_input();
            repeater.message = "Cancelled. Nothing sent.";
            return;
        }
        inspector.close();
        log_view.visible = false;
        status_view = help_view = false;
        repeater.visible = false;
        intercept.close();
        if (model.bookmarks_only) model.toggle_bookmarks();
        model.message.clear();
    }

    void navigate(int offset) {
        if (mutations.visible) { mutations.navigate(offset); return; }
        if (fingerprint.visible) { fingerprint.navigate(offset); return; }
        if (entities.visible) { entities.navigate(offset); return; }
        if (view.navigate) { view.navigate(offset); return; }
        if (editing_filter || repeater.input_active() || intercept.input_active() || inspector.input_active()) return;
        if (log_view.visible) log_view.navigate(offset, logs);
        else if (status_view || help_view) panel_offset = static_cast<size_t>(std::clamp(static_cast<int>(panel_offset) + offset, 0, 256));
        else if (intercept.visible) intercept.scroll(offset);
        else if (repeater.visible) repeater.move_selection(offset);
        else model.move_selection(offset);
    }

    void key(unsigned char value) {
        if (!escape.empty()) {
            if (escape.size() == 1 && value == 27) {
                if (!pasting) back();
                escape_deadline = std::chrono::steady_clock::now() + milliseconds(150);
                return;
            }
            escape.push_back(static_cast<char>(value));
            if (escape.size() == 2 && (value == '[' || value == 'O')) return;
            if (escape.size() >= 3 && value >= 0x40 && value <= 0x7e) {
                if (escape == "\x1b[200~") pasting = true;
                else if (escape == "\x1b[201~") pasting = false;
                else if (!pasting && view.escape) view.escape(escape);
                else if (!pasting && fingerprint.visible) fingerprint.escape(escape);
                else if (!pasting && mutations.visible) mutations.escape(escape);
                else if (!pasting && entities.visible) entities.escape(escape);
                else if (!pasting && scripts.visible) scripts.escape(escape);
                else if (!pasting && inspector.input_active()) inspector.escape(escape);
                else if (!pasting && repeater.input_active()) repeater.escape(escape);
                else if (!pasting && inspector.visible) inspector.escape(escape);
                else if (!pasting) {
                    if (escape == "\x1b[A" || escape == "\x1bOA") navigate(-1);
                    if (escape == "\x1b[B" || escape == "\x1bOB") navigate(1);
                    if (escape == "\x1b[5~") navigate(-10);
                    if (escape == "\x1b[6~") navigate(10);
                }
                escape.clear();
            } else if (escape.size() == 2 || escape.size() > 16) {
                if (!pasting) back();
                escape.clear();
            }
            return;
        }
        if (value == 27) {
            escape = "\x1b";
            escape_deadline = std::chrono::steady_clock::now() + milliseconds(150);
            return;
        }
        if (pasting) {
            if (view.paste) { view.paste(value); return; }
            if (fingerprint.visible) { fingerprint.paste_character(value); return; }
            if (entities.visible) { entities.paste_character(value); return; }
            if (scripts.visible) { scripts.paste(value); return; }
            if (mutations.visible) { mutations.paste(value); return; }
            if (inspector.visible) { inspector.paste_character(value); return; }
            if (editing_filter && value >= 32 && value <= 126 && filter_text.size() < (filter_kind == 'x' ? 1024 : 64)) filter_text.push_back(static_cast<char>(value));
            else if (intercept.input_active()) intercept.paste_character(value);
            else repeater.paste_character(value);
            return;
        }
        if (view.key) {
            if (view.key(value)) context.stop();
            return;
        }
        if (mutations.visible) {
            if (value == 4 || (value == 'q' && !mutations.input_active())) context.stop();
            else mutations.key(value);
            return;
        }
        if (fingerprint.visible) {
            if (value == 4 || (value == 'q' && !fingerprint.input_active())) context.stop();
            else fingerprint.key(value);
            return;
        }
        if (entities.visible) {
            if (value == 4 || (value == 'q' && !entities.input_active())) context.stop();
            else if (value == '\t' && !entities.input_active()) { model.next_session(); entities.refresh(model.session); }
            else if (value == 'n' && !entities.input_active()) {
                const auto packet = entities.packet_for_draft();
                if (packet) {
                    repeater.refresh(model.session);
                    repeater.create(*packet);
                    if (repeater.visible) entities.close();
                    else entities.report(repeater.message);
                }
            }
            else entities.key(value);
            return;
        }
        if (scripts.visible) {
            if (value == 4) context.stop();
            else scripts.key(value);
            return;
        }
        if (inspector.input_active()) { inspector.key(value); return; }
        if (intercept.input_active()) {
            intercept.key(value);
            return;
        }
        if (repeater.input_active()) {
            repeater.key(value);
            return;
        }
        if (editing_filter) {
            if (value == '\r' || value == '\n') {
                if (filter_kind == '/') model.set_name_filter(filter_text);
                else if (filter_kind == 'z') model.set_size_filter(filter_text);
                else if (filter_kind == 'x') model.set_exclusions(filter_text);
                else model.set_packet_filter(filter_text);
                editing_filter = false;
            } else if (value == 21) filter_text.clear();
            else if (value == 127 || value == 8) {
                if (!filter_text.empty()) filter_text.pop_back();
            } else if (value >= 32 && value <= 126 && filter_text.size() < (filter_kind == 'x' ? 1024 : 64)) {
                filter_text.push_back(static_cast<char>(value));
            }
            return;
        }
        if (value == 4 || value == 'q') context.stop();
        else if (inspector.visible) {
            if (value == 'u') inspector.close();
            else inspector.key(value);
        }
        else if (value == 'u' && !log_view.visible && !status_view && !help_view) {
            if (!model.session) return;
            if (intercept.visible) {
                const auto packet = intercept.inspection_packet();
                if (packet) inspector.open(*model.session, *packet, "held working copy " + std::to_string(packet->sequence) + " snapshot");
            } else if (repeater.visible) {
                const auto draft = repeater.inspection_draft();
                if (draft) inspector.open_draft(*model.session, *draft, drafts);
            } else if (!model.history.entries.empty()) {
                const auto& packet = model.history.entries[model.selected];
                inspector.open(*model.session, packet, "sequence " + std::to_string(packet.sequence));
                model.paused = true;
            }
        }
        else if (value == '\t') {
            model.next_session();
            repeater.refresh(model.session);
            intercept.refresh(model.session);
        }
        else if (value == 'M' && repeater.visible && !log_view.visible && !status_view && !help_view) {
            const auto draft = repeater.inspection_draft();
            if (model.session && draft) mutations.open(*model.session, *draft);
            else repeater.message = "Select a draft in an active session first.";
        }
        else if (value == 'S') {
            inspector.close();
            repeater.visible = log_view.visible = status_view = help_view = false;
            intercept.close();
            scripts.open(model.session);
        }
        else if (value == 'E' && !repeater.visible && !intercept.visible && !log_view.visible && !status_view && !help_view) {
            entities.open(model.session);
            model.paused = true;
        }
        else if (value == 'F' && !repeater.visible && !intercept.visible && !log_view.visible && !status_view && !help_view) {
            fingerprint.open();
            model.paused = true;
        }
        else if (value == 't') {
            if (intercept.visible && !log_view.visible && !status_view && !help_view) intercept.close();
            else {
                intercept.refresh(model.session);
                const auto draft = repeater.visible ? repeater.inspection_packet() : std::optional<PacketHistoryEntry>{};
                intercept.open(draft ? &*draft : model.history.entries.empty() ? nullptr : &model.history.entries[model.selected]);
                repeater.visible = false;
                log_view.visible = status_view = help_view = false;
                model.paused = true;
            }
        }
        else if (value == 'g') {
            log_view.toggle(logs);
            status_view = help_view = false;
        }
        else if (value == 'i' || value == '?') {
            if (value == 'i') { status_view = !status_view; help_view = false; }
            else { help_view = !help_view; status_view = false; }
            log_view.visible = false;
            panel_offset = 0;
        }
        else if (value == 'j') navigate(1);
        else if (value == 'k') navigate(-1);
        else if (value == '[' || value == ']') {
            if (log_view.visible || status_view || help_view) navigate(value == '[' ? -5 : 5);
            else if (intercept.visible) intercept.scroll(value == '[' ? -5 : 5);
            else if (repeater.visible) repeater.scroll(value == '[' ? -5 : 5);
            else model.scroll_detail(value == '[' ? -5 : 5);
        }
        else if (log_view.visible || status_view || help_view) {
            if (value == ' ' && log_view.visible) log_view.toggle_pause(logs);
        }
        else if (intercept.visible) intercept.key(value);
        else if (value == 'v') {
            repeater.visible = !repeater.visible;
            if (repeater.visible) model.paused = true;
        }
        else if (value == 'n' && !repeater.visible) {
            repeater.refresh(model.session);
            if (model.session && !model.history.entries.empty()) {
                repeater.create(model.history.entries[model.selected]);
                model.paused = true;
            } else repeater.message = "Select a retained packet first.";
            model.message = repeater.message;
        }
        else if (repeater.visible) repeater.key(value);
        else if (value == ' ') model.toggle_pause();
        else if (value == 'd') model.cycle_direction();
        else if (value == 'o') model.cycle_origin();
        else if (value == 'a') model.clear_filters();
        else if (value == 'h') model.hide_selected_type();
        else if (value == 'b') model.toggle_bookmark();
        else if (value == 'B') model.toggle_bookmarks();
        else if (value == 'f' || value == '/' || value == 'z' || value == 'x') {
            filter_kind = value;
            editing_filter = true;
            filter_text = value == 'x' ? model.exclusions_text() : string{};
            if (!model.paused) model.toggle_pause();
        }
    }

    vector<string> panel(vector<string> screen, size_t columns, const vector<string>& capture) {
        if (screen.size() < 24 || columns < 80) return screen;
        vector<string> content;
        if (help_view) {
            screen[0] = "m1tmc | HELP";
            content = {
                "Packets: arrows/j/k select and pause; Space resumes live view.",
                "u opens the universal byte inspector for a packet or edited draft.",
                "Inspector: arrows/hjkl move; +/- selects 1..64 bytes; t toggles endian.",
                "Inspector: PgUp/PgDn moves 256 bytes; 0/$ jumps to start/end.",
                "Inspector: f switches byte/field selection; j/k selects fields and highlights their bytes.",
                "Byte selection lists overlapping fields; n/p cycles them, including shared packed bytes.",
                "[xx] marks a whole byte; {xx} marks packed bits. Masks/Bits show the exact ownership.",
                "Inspector: i toggles numeric candidates; t changes candidate endian, not decoded fields.",
                "Draft inspector: e edits selected hex; arrows/Home/End/Delete move the text cursor.",
                "Enter or Ctrl+S saves locally; Ctrl+U clears; Ctrl+R restores; Esc cancels.",
                "Field mode preserves neighboring packed bits and the decoded field layout.",
                "Byte mode replaces raw selected bytes, including changes in length.",
                "c compares original/edited bytes at identical offsets; * differs, -- is missing.",
                "Variable-length edits shift later bytes; comparison does not infer alignment.",
                "Numeric interpretations are candidates, not decoded packet fields.",
                "Tab switches active sessions. [ ] scroll packet fields/hex.",
                "E opens entity identities and lifetimes; / filters name, UUID or exact ID.",
                "Entity filters: 42 means exact ID; name:42 or uuid:42 matches those values.",
                "Entities: Enter timeline, a open/all, [ ] lifetime, Space live/pause.",
                "Entity timelines: { } scroll details; b entities; Esc packet list.",
                "F opens passive server fingerprint findings, including closed Status sessions.",
                "Fingerprints: Enter supporting evidence, Enter original packet; u read-only bytes.",
                "Fingerprints: Tab cycles retained sessions/all; / filters; e shows all evidence.",
                "Fingerprints: b previous view, Space live/pause, [ ] details, Esc packet list.",
                "Fingerprints: s export session/all, o open saved, c compare baseline, l live.",
                "Comparison: select one current session; Enter originals, Tab before/after.",
                "Confidence describes inference strength; channels do not prove plugin installation.",
                "/ searches packet names (case-insensitive substring). Blank clears.",
                "f filters one packet ID (decimal or 0x-prefixed hex). Blank clears.",
                "h hides the selected packet type in its direction; x edits exclusions.",
                "Exclusions: s2c:0x26,c2s:0x1b, or bare IDs for both directions.",
                "Exclusions affect the packet/bookmark list, not forwarding or capture.",
                "Esc cancels active input first; otherwise returns to the packet list.",
                "d cycles direction: both / c2s / s2c.",
                "o cycles origin: any / received / injected.",
                "z filters payload size: min:max bytes, e.g. 0:64. Blank clears.",
                "a clears ALL packet filters. Filters combine with AND.",
                "b bookmarks/unmarks a selected packet; B switches bookmark view.",
                "Bookmarks survive history eviction, but expire on session closure.",
                "n creates a draft from a packet or bookmark; v opens/closes drafts.",
                "Drafts: E edits a typed field with path=value (e.g. x=101.5).",
                "Nested paths: flags.onGround=true, location.x=-1, entityIds[0]=7.",
                "Strings use JSON quotes; enum names or integers are accepted.",
                "Typed edits require a fully decoded layout and keep its structure.",
                "NBT: edit numeric/string value paths; names, tag types and counts stay read-only.",
                "Play Custom Payload: minecraft:brand exposes data.brand; unknown channel data stays opaque.",
                "Drafts: e edits hex, Ctrl+U clears, Enter saves locally, Esc cancels.",
                "Drafts: J opens NBT/text documents or decoded packet JSON; multiple documents show a selection list.",
                "Documents: arrows/Home/End/Delete edit; Ctrl+S applies locally; Esc cancels.",
                "NBT uses typed JSON to preserve widths, names, ordered entries and list element types.",
                "Drafts: c compares, r resets, x deletes; s then Enter sends once.",
                "Drafts: M opens mutation previews. g edits a recipe; d copies a case to an unsent draft.",
                "Mutation previews: w saves JSON; S saves a script for an explicit later run.",
                "A socket write does not confirm Minecraft accepted the packet.",
                "t opens Intercept; the selected packet prefills direction and ID.",
                "Intercept: a edits a one-shot rule; Enter arms, Esc cancels input.",
                "Rule format: c2s 0x34 30000 (timeout ms, default 5000).",
                "Intercept: f forwards, d drops the held head; Enter confirms each.",
                "Held edits: e hex, E typed path=value, c compare, r reset.",
                "Enter saves edits locally; only f then Enter sends edited bytes.",
                "Timeout, overflow and disable discard edits and forward the original.",
                "x disables interception and releases buffered packets, after Enter.",
                "u inspects the held packet bytes; [ ] scrolls decoded fields.",
                "A hold blocks its direction, including later nonmatching packets.",
                "Timeout or 4096-frame/1-MiB overflow forwards unchanged and disarms.",
                "Esc returns to packets without disabling an active interception rule.",
                "S opens saved scripts. Esc keeps edits and returns to packets.",
                "Scripts: n new, e edit, Ctrl+E finish, Ctrl+S save, v validate, r run, x stop.",
                "g opens logs; arrows or PgUp/PgDn scroll, Space resumes the tail.",
                "i opens session/capture status; [ ] or arrows scroll this panel.",
                "q or Ctrl+C stops the proxy and disconnects active sessions."
            };
        } else {
            screen[0] = "m1tmc | SESSION AND CAPTURE STATUS";
            content = model.status_lines();
            content.push_back("");
            content.insert(content.end(), capture.begin(), capture.end());
        }
        vector<string> wrapped;
        const size_t width = std::min(columns - 1, size_t{199});
        for (const auto& line : content) {
            if (line.empty()) wrapped.push_back("");
            for (size_t start = 0; start < line.size(); start += width) wrapped.push_back(line.substr(start, width));
        }
        const size_t count = screen.size() - 3;
        panel_offset = std::min(panel_offset, wrapped.size() > count ? wrapped.size() - count : 0);
        for (size_t row = 0; row < count; ++row) screen[2 + row] = panel_offset + row < wrapped.size() ? wrapped[panel_offset + row] : "";
        screen.back() = "j/k arrows or [ ] scroll | " + string(help_view ? "?" : "i") + " back | Esc packets | g logs | q quit";
        return screen;
    }

    void tick() {
        if (stopped) return;
        if (!escape.empty() && std::chrono::steady_clock::now() >= escape_deadline) {
            if (escape == "\x1b" && !pasting) back();
            escape.clear();
        }
        if (!view.render) {
            model.refresh(sessions(), history);
            scripts.refresh(model.session);
            repeater.refresh(model.session);
            intercept.refresh(model.session);
            entities.refresh(model.session);
            fingerprint.refresh();
            if (inspector.visible && (!model.session || *model.session != inspector.session)) inspector.close();
        }
        if (!writing) {
            winsize size{};
            if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &size) != 0) {
                context.stop();
                return;
            }
            auto lines = view.render ? view.render(size.ws_col, size.ws_row) : model.render(size.ws_col, size.ws_row, logs.recent());
            if (!view.render) {
                const auto capture = status ? status() : vector<string>{"Capture: off"};
                if (lines.size() >= 24 && !intercept.summary().empty()) lines[0] = "m1tmc | " + intercept.summary();
                if (repeater.visible) lines = repeater.render(move(lines), size.ws_col);
                if (lines.size() >= 24 && !capture.empty()) lines[lines.size() - 6] = capture.front();
                if (intercept.visible) lines = intercept.render(move(lines), size.ws_col);
                if (log_view.visible) lines = log_view.render(move(lines), logs);
                else if (status_view || help_view) lines = panel(move(lines), size.ws_col, capture);
                if (inspector.visible) lines = inspector.render(move(lines), size.ws_col);
                if (scripts.visible) lines = scripts.render(move(lines), size.ws_col);
                if (entities.visible) lines = entities.render(move(lines), size.ws_col);
                if (fingerprint.visible) lines = fingerprint.render(move(lines), size.ws_col);
                if (mutations.visible) lines = mutations.render(move(lines), size.ws_col);
                if (editing_filter && lines.size() >= 2) {
                    const string label = filter_kind == '/' ? "Name contains" : filter_kind == 'z' ? "Bytes min:max" : filter_kind == 'x' ? "Exclude IDs" : "Packet ID";
                    const string prefix = label + " (Ctrl+U clear, Esc cancel): ";
                    const size_t available = size.ws_col > prefix.size() + 1 ? size.ws_col - prefix.size() - 1 : 0;
                    lines[lines.size() - 2] = prefix + filter_text.substr(filter_text.size() > available ? filter_text.size() - available : 0);
                }
            }
            auto frame = make_shared<string>(entered ? "\x1b[H" : "\x1b[?1049h\x1b[?25l\x1b[?2004h\x1b[H\x1b[2J");
            entered = true;
            const size_t width = size.ws_col > 0 ? size.ws_col - 1 : 0;
            for (size_t index = 0; index < lines.size() && index < size.ws_row; ++index) {
                if (index != 0) *frame += "\r\n";
                *frame += terminal_text(lines[index], width) + "\x1b[K";
            }
            *frame += "\x1b[J";
            writing = true;
            async_write(output, buffer(*frame), [self = shared_from_this(), frame](const error_code& error, size_t) {
                self->writing = false;
                if (error && !self->stopped) self->context.stop();
            });
        }
        timer.expires_after(milliseconds(250));
        timer.async_wait([self = shared_from_this()](const error_code& error) {
            if (!error && !self->stopped) self->tick();
        });
    }

    TerminalView view;
    io_context& context;
    stream_descriptor input;
    stream_descriptor output;
    steady_timer timer;
    SessionReader sessions;
    HistorySnapshotReader history;
    DraftWorkspaceAccess drafts;
    TuiModel model;
    TuiEntities entities;
    TuiFingerprint fingerprint;
    TuiRepeater repeater;
    TuiMutations mutations;
    TuiInterception intercept;
    TuiScripts scripts;
    TuiByteInspector inspector;
    bool pasting = false;
    TerminalLog logs;
    TerminalLogView log_view;
    StatusReader status;
    bool status_view = false;
    bool help_view = false;
    size_t panel_offset = 0;
    unsigned char filter_kind = 'f';
    streambuf* previous_output = nullptr;
    streambuf* previous_error = nullptr;
    termios original{};
    int input_flags = -1;
    int output_flags = -1;
    array<char, 256> keys{};
    string escape;
    std::chrono::steady_clock::time_point escape_deadline{};
    string filter_text;
    bool configured = false;
    bool entered = false;
    bool stopped = false;
    bool writing = false;
    bool editing_filter = false;
};

bool TerminalUi::supported() {
    const char* terminal = std::getenv("TERM");
    return isatty(STDIN_FILENO) && isatty(STDOUT_FILENO) && terminal && *terminal && string_view(terminal) != "dumb";
}

TerminalUi::TerminalUi(io_context& context, SessionReader sessions, HistorySnapshotReader history, DraftWorkspaceAccess drafts, StatusReader status, InterceptionWorkspaceAccess interception, ScriptWorkspaceAccess scripts) : state(make_shared<State>(context, move(sessions), move(history), move(drafts), move(status), move(interception), move(scripts))) {
    state->initialize();
}

TerminalUi::TerminalUi(io_context& context, TerminalView view) : state(make_shared<State>(context, SessionReader{}, HistorySnapshotReader{}, DraftWorkspaceAccess{}, StatusReader{}, InterceptionWorkspaceAccess{}, ScriptWorkspaceAccess{})) {
    state->view = move(view);
    state->initialize();
}

TerminalUi::~TerminalUi() {
    stop();
}

void TerminalUi::start() {
    state->read();
    state->tick();
}

void TerminalUi::set_entity_workspace(EntityWorkspaceAccess access) {
    state->entities = TuiEntities(move(access));
}

void TerminalUi::set_fingerprint_workspace(FingerprintWorkspaceAccess access) {
    state->fingerprint = TuiFingerprint(move(access));
}

void TerminalUi::set_mutation_workspace(MutationWorkspaceAccess access, std::filesystem::path script_directory) {
    state->mutations = TuiMutations(move(access), move(script_directory));
}

void TerminalUi::stop() {
    state->stop();
}

}
