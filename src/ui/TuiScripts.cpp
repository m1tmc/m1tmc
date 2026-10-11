#include "ui/TuiScripts.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <fstream>
#include <fcntl.h>
#include <sstream>
#include <unistd.h>

namespace m1tmc {

using std::size_t;
using std::string;
using std::string_view;
using std::vector;

namespace {

bool valid_name(string_view name) {
    return !name.empty() && name.size() <= 64 && std::all_of(name.begin(), name.end(), [](unsigned char value) { return (value >= 'a' && value <= 'z') || (value >= 'A' && value <= 'Z') || (value >= '0' && value <= '9') || value == '_' || value == '-'; });
}

}

std::filesystem::path default_script_directory() {
    const auto* config = std::getenv("XDG_CONFIG_HOME");
    if (config && *config && std::filesystem::path(config).is_absolute()) return std::filesystem::path(config) / "m1tmc/scripts";
    const auto* home = std::getenv("HOME");
    if (home && *home) return std::filesystem::path(home) / ".config/m1tmc/scripts";
    return std::filesystem::current_path() / "m1tmc-scripts";
}

TuiScripts::TuiScripts(ScriptWorkspaceAccess access) : access(std::move(access)) {}
void TuiScripts::refresh(std::optional<std::uint64_t> value) { session = value; }
void TuiScripts::open(std::optional<std::uint64_t> value) { refresh(value); visible = true; list(); }
bool TuiScripts::input_active() const { return editing || naming || discarding; }
void TuiScripts::cancel_input() {
    editing = naming = discarding = false;
    input.clear();
    message = text != saved ? "Unsaved buffer retained. Save before running." : "Cancelled.";
}
void TuiScripts::close() { cancel_input(); visible = false; }

void TuiScripts::list() {
    files.clear();
    std::error_code error;
    if (access.directory.empty()) { message = "Script workspace unavailable."; return; }
    std::filesystem::directory_iterator entries(access.directory, error), end;
    if (error) { message = "No script directory yet, or directory unreadable. Save creates it."; return; }
    for (; entries != end && !error; entries.increment(error)) {
        const auto& entry = *entries;
        if (entry.path().extension() == ".m1t" && valid_name(entry.path().stem().string()) && std::filesystem::is_regular_file(entry.symlink_status(error))) files.push_back(entry.path().filename().string());
        if (files.size() == 128) { message = "Showing at most 128 saved scripts."; break; }
    }
    std::sort(files.begin(), files.end());
    selected = files.empty() ? 0 : std::min(selected, files.size() - 1);
}

void TuiScripts::load(const string& filename) {
    if (text != saved) { message = "Unsaved edits: save or discard before loading another script."; return; }
    std::error_code error;
    const auto path = access.directory / filename;
    if (!std::filesystem::is_regular_file(std::filesystem::symlink_status(path, error))) { message = "Script must be a regular file, not a symlink."; return; }
    std::ifstream stream(path, std::ios::binary);
    string contents(65537, '\0');
    stream.read(contents.data(), static_cast<std::streamsize>(contents.size()));
    if (stream.bad() || (!stream && !stream.eof()) || stream.gcount() > 65536) { message = "Cannot read script, or file exceeds 64 KiB."; return; }
    contents.resize(static_cast<size_t>(stream.gcount()));
    text = saved = std::move(contents);
    name = std::filesystem::path(filename).stem().string();
    cursor = 0;
    file_view = trace_view = false;
    message = "Loaded. Nothing executed.";
}

void TuiScripts::save() {
    if (!valid_name(input)) { message = "Name: 1..64 ASCII letters, digits, underscores or hyphens; no extension."; return; }
    if (access.directory.empty()) { message = "Script workspace unavailable."; return; }
    std::error_code error;
    std::filesystem::create_directories(access.directory, error);
    if (error) { message = "Cannot create script directory: " + error.message(); return; }
    const auto destination = access.directory / (input + ".m1t");
    if (input != name && std::filesystem::exists(destination, error)) { message = "Name already exists; choose another name or load that script first."; return; }
    static unsigned serial = 0;
    const auto temporary = access.directory / (".save-" + std::to_string(getpid()) + "-" + std::to_string(++serial));
    const int descriptor = ::open(temporary.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
    if (descriptor < 0) { message = "Cannot create temporary script file."; return; }
    size_t offset = 0;
    bool failed = false;
    while (offset < text.size()) {
        const auto count = ::write(descriptor, text.data() + offset, text.size() - offset);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) { failed = true; break; }
        offset += static_cast<size_t>(count);
    }
    if (::fsync(descriptor) != 0) failed = true;
    if (::close(descriptor) != 0) failed = true;
    if (!failed) std::filesystem::rename(temporary, destination, error);
    if (failed || error) {
        std::filesystem::remove(temporary, error);
        message = "Save failed; existing script preserved.";
        return;
    }
    name = input;
    saved = text;
    naming = editing = false;
    list();
    message = "Saved " + name + ".m1t. Nothing executed.";
}

void TuiScripts::insert(unsigned char value) {
    if (value == '\r') value = '\n';
    if (value != '\n' && value != '\t' && value < 32) return;
    if (value == 127) return;
    if (text.size() == 65536) { message = "Script exceeds 64 KiB."; return; }
    text.insert(cursor++, 1, static_cast<char>(value));
}

void TuiScripts::paste(unsigned char value) {
    if (editing && !naming) insert(value);
    else if (naming && value >= 32 && value <= 126 && input.size() < 64) input.push_back(static_cast<char>(value));
}

void TuiScripts::key(unsigned char value) {
    if (discarding) {
        discarding = false;
        if (value == 'y' || value == 'Y') { text = saved; cursor = 0; message = "Unsaved edits discarded."; }
        return;
    }
    if (naming) {
        if (value == '\r' || value == '\n') save();
        else if (value == 127 || value == 8) { if (!input.empty()) input.pop_back(); }
        else if (value == 21) input.clear();
        else paste(value);
        return;
    }
    if (value == 19) { naming = true; input = name; return; }
    if (editing) {
        if (value == 5) { editing = false; return; }
        if (value == 21) { text.clear(); cursor = 0; }
        else if (value == 18) { text = saved; cursor = 0; }
        else if (value == 127 || value == 8) { if (cursor) text.erase(--cursor, 1); }
        else insert(value);
        return;
    }
    if (value == 'n') {
        if (text != saved) { message = "Save or discard unsaved edits first."; return; }
        name.clear(); text.clear(); saved.clear(); cursor = 0;
        file_view = trace_view = false; editing = true;
    } else if (value == 'e') { file_view = trace_view = false; editing = true; }
    else if (value == 's') { naming = true; input = name; }
    else if (value == 'f') { file_view = !file_view; trace_view = false; list(); }
    else if (value == 't') { trace_view = !trace_view; file_view = false; trace_offset = 0; }
    else if (value == 'd') discarding = true;
    else if (value == 'v' && access.check) message = access.check(text);
    else if (value == 'r') {
        if (file_view || trace_view) message = "Open the script editor before running.";
        else if (!session) message = "No active session selected.";
        else if (text != saved || name.empty()) message = "Save the script before running.";
        else if (access.run) message = access.run(*session, text);
    } else if (value == 'x' && access.stop) message = access.stop();
    else if ((value == '\r' || value == '\n') && file_view && !files.empty()) load(files[selected]);
    else if (value == 'j' || value == 'k') escape(value == 'j' ? "\x1b[B" : "\x1b[A");
}

void TuiScripts::escape(string_view sequence) {
    if (naming || discarding) return;
    const bool up = sequence == "\x1b[A" || sequence == "\x1bOA";
    const bool down = sequence == "\x1b[B" || sequence == "\x1bOB";
    if (!editing) {
        if (file_view && !files.empty()) {
            if (up && selected) --selected;
            if (down && selected + 1 < files.size()) ++selected;
        } else if (trace_view) {
            if (up && trace_offset < 127) ++trace_offset;
            if (down && trace_offset) --trace_offset;
        }
        if (file_view || trace_view || (!up && !down)) return;
    }
    const auto begin = cursor == 0 || text.rfind('\n', cursor - 1) == string::npos ? 0 : text.rfind('\n', cursor - 1) + 1;
    const auto end = text.find('\n', cursor);
    if (sequence == "\x1b[D" || sequence == "\x1bOD") { if (cursor) --cursor; }
    else if (sequence == "\x1b[C" || sequence == "\x1bOC") { if (cursor < text.size()) ++cursor; }
    else if (sequence == "\x1b[H" || sequence == "\x1b[1~") cursor = begin;
    else if (sequence == "\x1b[F" || sequence == "\x1b[4~") cursor = end == string::npos ? text.size() : end;
    else if (sequence == "\x1b[3~") { if (cursor < text.size()) text.erase(cursor, 1); }
    else if (up && begin) {
        const auto previous = begin < 2 ? string::npos : text.rfind('\n', begin - 2);
        const auto start = previous == string::npos ? 0 : previous + 1;
        cursor = start + std::min(cursor - begin, begin - 1 - start);
    } else if (down && end != string::npos) {
        const auto next = text.find('\n', end + 1);
        cursor = end + 1 + std::min(cursor - begin, (next == string::npos ? text.size() : next) - end - 1);
    }
}

vector<string> TuiScripts::render(vector<string> screen, size_t columns) const {
    if (screen.size() < 10) return screen;
    std::fill(screen.begin(), screen.end(), "");
    screen[0] = "Scripts | " + (name.empty() ? string("untitled") : name + ".m1t") + (text != saved ? " *unsaved*" : "") + " | selected session " + (session ? std::to_string(*session) : "none");
    screen[1] = access.status ? access.status() : "Script runner unavailable";
    screen[2] = "Directory: " + access.directory.string();
    vector<string> body;
    size_t position = 0;
    if (file_view) {
        body = files;
        if (body.empty()) body.push_back("No saved scripts. Press n to create one.");
        else { body[selected] = "> " + body[selected]; position = selected; }
    } else if (trace_view) {
        body = access.trace ? access.trace() : vector<string>{};
        position = body.empty() ? 0 : body.size() - 1 - std::min(trace_offset, body.size() - 1);
    } else {
        string displayed = text;
        if (editing) displayed.insert(cursor, "|");
        std::istringstream lines(displayed);
        string line;
        size_t number = 1;
        while (std::getline(lines, line)) body.push_back(std::to_string(number++) + " " + line);
        if (body.empty()) body.push_back("1 |");
        position = std::count(text.begin(), text.begin() + cursor, '\n');
        const auto line_start = cursor == 0 || text.rfind('\n', cursor - 1) == string::npos ? 0 : text.rfind('\n', cursor - 1) + 1;
        const auto column = cursor - line_start;
        if (editing && position < body.size() && columns > 16 && column + 8 >= columns) {
            const auto skip = column + 12 - columns;
            const auto prefix = std::to_string(position + 1) + " ";
            body[position] = prefix + "..." + body[position].substr(prefix.size() + skip);
        }
    }
    const auto rows = screen.size() - 7;
    const auto first = position >= rows ? position - rows + 1 : 0;
    for (size_t index = 0; index < rows && first + index < body.size(); ++index) screen[index + 3] = body[first + index];
    screen[screen.size() - 4] = message;
    screen[screen.size() - 3] = naming ? "Save name (without .m1t): " + input : discarding ? "Discard unsaved edits? y/N" : editing ? "EDIT | arrows/Home/End/Delete | Enter newline | Ctrl+E finish | Ctrl+S save" : "n new | e edit | s save | f files | Enter load | d discard | v validate";
    screen[screen.size() - 2] = editing ? "Ctrl+U clear | Ctrl+R restore | Esc finish; buffer retained" : "r run | x stop | t trace | j/k scroll | Tab session";
    screen.back() = "Esc packets | Buffer retained; a running script continues";
    return screen;
}

}
