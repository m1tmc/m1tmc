#include "ui/TuiPreferences.hpp"

#include <nlohmann/json.hpp>

#include <cerrno>
#include <cstdlib>
#include <fstream>
#include <unistd.h>

namespace m1tmc {

using nlohmann::json;
using std::expected;
using std::ifstream;
using std::optional;
using std::size_t;
using std::string;
using std::unexpected;
using std::filesystem::path;

namespace {

constexpr size_t MAXIMUM_PREFERENCE_BYTES = 16384;
constexpr size_t MAXIMUM_PANE_VIEWS = 32;

bool valid_percent(optional<size_t> value) {
    return !value || (*value >= 10 && *value <= 90);
}

bool valid_view(const string& name) {
    if (name.empty() || name.size() > 64) {
        return false;
    }
    for (const unsigned char character : name) {
        if (character < ' ' || character > '~') {
            return false;
        }
    }
    return true;
}

struct PreferenceOutput {
    path file;
    int descriptor;
    ~PreferenceOutput() {
        if (descriptor >= 0) {
            ::close(descriptor);
        }
        std::error_code error;
        std::filesystem::remove(file, error);
    }
};

}

path default_tui_preferences_path() {
    const char* config = std::getenv("XDG_CONFIG_HOME");
    if (config && *config && path(config).is_absolute()) {
        return path(config) / "m1tmc/workbench.json";
    }
    const char* home = std::getenv("HOME");
    return home && *home ? path(home) / ".config/m1tmc/workbench.json" : path{};
}

expected<TuiPreferences, string> load_tui_preferences(const path& file) {
    std::error_code error;
    if (file.empty()) {
        return TuiPreferences{};
    }
    const bool exists = std::filesystem::exists(file, error);
    if (error) {
        return unexpected("Could not read workbench preferences: " + error.message());
    }
    if (!exists) {
        return TuiPreferences{};
    }
    const auto size = std::filesystem::file_size(file, error);
    if (error || size > MAXIMUM_PREFERENCE_BYTES) {
        return unexpected("Workbench preferences must be a readable file within 16 KiB.");
    }
    ifstream input(file, std::ios::binary);
    string text(MAXIMUM_PREFERENCE_BYTES + 1, '\0');
    input.read(text.data(), static_cast<std::streamsize>(text.size()));
    text.resize(static_cast<size_t>(input.gcount()));
    if (input.bad() || (!input.eof() && input.fail()) || text.empty() || text.size() > MAXIMUM_PREFERENCE_BYTES) {
        return unexpected("Could not read workbench preferences.");
    }
    try {
        const auto document = json::parse(text);
        if (!document.is_object() || document.at("version") != 1 || !document.at("packet_colors").is_boolean() || !document.at("panes").is_object() ||
            document.at("panes").size() > MAXIMUM_PANE_VIEWS) {
            return unexpected("Workbench preferences use an invalid or unsupported format.");
        }
        TuiPreferences preferences;
        preferences.packet_colors = document.at("packet_colors").get<bool>();
        for (const auto& [name, value] : document.at("panes").items()) {
            if (!valid_view(name) || !value.is_object()) {
                return unexpected("Invalid workbench pane preferences.");
            }
            TuiPaneSize size;
            for (const auto& [key, number] : value.items()) {
                if ((key != "width_percent" && key != "height_percent") || !number.is_number_unsigned() || number.get<size_t>() < 10 ||
                    number.get<size_t>() > 90) {
                    return unexpected("Pane proportions must be integers from 10 to 90 percent.");
                }
                const auto percent = number.get<size_t>();
                if (key == "width_percent") {
                    size.width_percent = percent;
                } else {
                    size.height_percent = percent;
                }
            }
            preferences.panes.emplace(name, size);
        }
        return preferences;
    } catch (const json::exception&) {
        return unexpected("Workbench preferences contain invalid JSON or values.");
    }
}

expected<void, string> save_tui_preferences(const path& file, const TuiPreferences& preferences) {
    if (file.empty()) {
        return unexpected("No configuration directory is available.");
    }
    if (preferences.panes.size() > MAXIMUM_PANE_VIEWS) {
        return unexpected("Too many saved pane views.");
    }
    json document{{"version", 1}, {"packet_colors", preferences.packet_colors}, {"panes", json::object()}};
    for (const auto& [name, size] : preferences.panes) {
        if (!valid_view(name) || !valid_percent(size.width_percent) || !valid_percent(size.height_percent)) {
            return unexpected("Invalid pane preferences were not saved.");
        }
        auto& pane = document["panes"][name] = json::object();
        if (size.width_percent) {
            pane["width_percent"] = *size.width_percent;
        }
        if (size.height_percent) {
            pane["height_percent"] = *size.height_percent;
        }
    }
    const string data = document.dump(2) + '\n';
    std::error_code error;
    if (!file.parent_path().empty()) {
        std::filesystem::create_directories(file.parent_path(), error);
    }
    if (error) {
        return unexpected("Could not create the workbench configuration directory: " + error.message());
    }
    string temporary = file.string() + ".XXXXXX";
    const int descriptor = mkstemp(temporary.data());
    if (descriptor < 0) {
        return unexpected("Could not create a workbench preferences file.");
    }
    PreferenceOutput output{temporary, descriptor};
    size_t offset = 0;
    while (offset < data.size()) {
        const auto count = ::write(descriptor, data.data() + offset, data.size() - offset);
        if (count < 0 && errno == EINTR) {
            continue;
        }
        if (count <= 0) {
            return unexpected("Could not write workbench preferences; previous preferences were kept.");
        }
        offset += static_cast<size_t>(count);
    }
    const int closed = ::close(descriptor);
    output.descriptor = -1;
    if (closed != 0) {
        return unexpected("Could not close workbench preferences; previous preferences were kept.");
    }
    std::filesystem::rename(output.file, file, error);
    if (error) {
        return unexpected("Could not save workbench preferences: " + error.message());
    }
    return {};
}

}
