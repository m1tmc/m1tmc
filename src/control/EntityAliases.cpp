#include "control/EntityAliases.hpp"

#include <boost/asio/ip/address.hpp>
#include <nlohmann/json.hpp>

#include <cerrno>
#include <cstdlib>
#include <fstream>
#include <unistd.h>

namespace m1tmc {

using nlohmann::json;
using std::expected;
using std::optional;
using std::size_t;
using std::string;
using std::string_view;
using std::unexpected;
using std::filesystem::path;

namespace {

constexpr size_t MAXIMUM_ALIAS_FILE_BYTES = 2 * 1024 * 1024;

optional<string> canonical_uuid(string_view text) {
    if (text.size() != 36) {
        return {};
    }
    string result(text);
    bool nonzero = false;
    for (size_t index = 0; index < result.size(); ++index) {
        auto& value = result[index];
        if (index == 8 || index == 13 || index == 18 || index == 23) {
            if (value != '-') {
                return {};
            }
        } else {
            if (value >= 'A' && value <= 'F') {
                value += 'a' - 'A';
            }
            if (!((value >= '0' && value <= '9') || (value >= 'a' && value <= 'f'))) {
                return {};
            }
            nonzero |= value != '0';
        }
    }
    return nonzero ? optional<string>{result} : std::nullopt;
}

bool valid_label(string_view label) {
    if (label.empty() || label.size() > MAXIMUM_ENTITY_ALIAS_BYTES || label.front() == ' ' || label.back() == ' ') {
        return false;
    }
    try {
        static_cast<void>(json(string(label)).dump());
    } catch (const json::exception&) {
        return false;
    }
    for (size_t index = 0; index < label.size(); ++index) {
        const auto value = static_cast<unsigned char>(label[index]);
        if (value < 32 || value == 127 || (value == 0xc2 && index + 1 < label.size() && static_cast<unsigned char>(label[index + 1]) < 0xa0) ||
            label.substr(index, 3) == "\xe2\x80\xa8" || label.substr(index, 3) == "\xe2\x80\xa9") {
            return false;
        }
    }
    return true;
}

struct AliasOutput {
    path file;
    int descriptor;
    ~AliasOutput() {
        if (descriptor >= 0) {
            ::close(descriptor);
        }
        std::error_code error;
        std::filesystem::remove(file, error);
    }
};

expected<void, string> write_aliases(const path& file, const string& data) {
    std::error_code error;
    if (!file.parent_path().empty()) {
        std::filesystem::create_directories(file.parent_path(), error);
    }
    if (error) {
        return unexpected("Could not create the entity aliases directory: " + error.message());
    }
    string temporary = file.string() + ".XXXXXX";
    const int descriptor = mkstemp(temporary.data());
    if (descriptor < 0) {
        return unexpected("Could not create an entity aliases file; previous aliases were kept.");
    }
    AliasOutput output{temporary, descriptor};
    size_t offset = 0;
    while (offset < data.size()) {
        const auto count = ::write(descriptor, data.data() + offset, data.size() - offset);
        if (count < 0 && errno == EINTR) {
            continue;
        }
        if (count <= 0) {
            return unexpected("Could not write entity aliases; previous aliases were kept.");
        }
        offset += static_cast<size_t>(count);
    }
    const int synced = ::fsync(descriptor);
    const int closed = ::close(descriptor);
    output.descriptor = -1;
    if (synced != 0 || closed != 0) {
        return unexpected("Could not finish writing entity aliases; previous aliases were kept.");
    }
    std::filesystem::rename(output.file, file, error);
    if (error) {
        return unexpected("Could not save entity aliases: " + error.message());
    }
    return {};
}

}

path default_entity_aliases_path() {
    const char* config = std::getenv("XDG_CONFIG_HOME");
    if (config && *config && path(config).is_absolute()) {
        return path(config) / "m1tmc/entity-aliases.json";
    }
    const char* home = std::getenv("HOME");
    return home && *home ? path(home) / ".config/m1tmc/entity-aliases.json" : path{};
}

optional<string> entity_alias_server_key(const EntityAliasServer& server) {
    string host = server.host;
    if (host.empty() || host.size() > 253 || !server.port) {
        return {};
    }
    if (host.front() == '[' && host.back() == ']') {
        host = host.substr(1, host.size() - 2);
    }
    boost::system::error_code error;
    const auto address = boost::asio::ip::make_address(host, error);
    if (!error) {
        host = address.is_v6() ? '[' + address.to_string() + ']' : address.to_string();
    } else {
        if (host.ends_with('.')) {
            host.pop_back();
        }
        if (host.empty()) {
            return {};
        }
        for (auto& value : host) {
            if (value >= 'A' && value <= 'Z') {
                value += 'a' - 'A';
            }
            if (!((value >= 'a' && value <= 'z') || (value >= '0' && value <= '9') || value == '-' || value == '_' || value == '.')) {
                return {};
            }
        }
        if (host.front() == '.' || host.ends_with('.') || host.contains("..")) {
            return {};
        }
    }
    return host + ':' + std::to_string(server.port);
}

expected<void, string> EntityAliases::load(path next_file) {
    file = std::move(next_file);
    entries.clear();
    writable = false;
    if (file.empty()) {
        return unexpected("No configuration directory is available for entity aliases.");
    }
    std::error_code error;
    const bool exists = std::filesystem::exists(file, error);
    if (error) {
        return unexpected("Could not read entity aliases: " + error.message());
    }
    if (!exists) {
        writable = true;
        return {};
    }
    const auto size = std::filesystem::file_size(file, error);
    if (error || size == 0 || size > MAXIMUM_ALIAS_FILE_BYTES) {
        return unexpected("Entity aliases must be a readable file within 2 MiB. Existing file was kept.");
    }
    std::ifstream input(file, std::ios::binary);
    string text(MAXIMUM_ALIAS_FILE_BYTES + 1, '\0');
    input.read(text.data(), static_cast<std::streamsize>(text.size()));
    text.resize(static_cast<size_t>(input.gcount()));
    if (input.bad() || (!input.eof() && input.fail()) || text.empty() || text.size() > MAXIMUM_ALIAS_FILE_BYTES) {
        return unexpected("Could not read entity aliases. Existing file was kept.");
    }
    try {
        const auto document = json::parse(text);
        if (!document.is_object() || !document.at("version").is_number_unsigned() || document.at("version") != 1 || !document.at("aliases").is_array() ||
            document.at("aliases").size() > MAXIMUM_ENTITY_ALIASES) {
            return unexpected("Entity aliases use an invalid or unsupported format. Existing file was kept.");
        }
        decltype(entries) loaded;
        for (const auto& value : document.at("aliases")) {
            const auto& number = value.at("port");
            if (!number.is_number_unsigned() || number.get<std::uint64_t>() == 0 || number.get<std::uint64_t>() > 65535) {
                return unexpected("Invalid entity alias server port. Existing file was kept.");
            }
            const auto port = number.get<std::uint16_t>();
            const auto server = entity_alias_server_key({value.at("host").get<string>(), static_cast<std::uint16_t>(port)});
            const auto uuid = canonical_uuid(value.at("uuid").get<string>());
            const auto label = value.at("label").get<string>();
            if (!server || !uuid || !valid_label(label) || !loaded.emplace(Key{*server, *uuid}, label).second) {
                return unexpected("Invalid or duplicate entity alias. Existing file was kept.");
            }
        }
        entries = std::move(loaded);
        writable = true;
        return {};
    } catch (const json::exception&) {
        return unexpected("Entity aliases contain invalid JSON or values. Existing file was kept.");
    }
}

optional<string> EntityAliases::find(const EntityAliasServer& server, string_view uuid) const {
    const auto scope = entity_alias_server_key(server);
    const auto identity = canonical_uuid(uuid);
    if (!scope || !identity) {
        return {};
    }
    const auto found = entries.find({*scope, *identity});
    return found == entries.end() ? std::nullopt : optional<string>{found->second};
}

expected<void, string> EntityAliases::set(const EntityAliasServer& server, string_view uuid, string_view label) {
    if (!writable) {
        return unexpected("Entity aliases are unavailable; fix the configuration file and reopen the workbench.");
    }
    const auto scope = entity_alias_server_key(server);
    const auto identity = canonical_uuid(uuid);
    if (!scope || !identity) {
        return unexpected("Saving an alias requires a known server and a nonzero observed UUID.");
    }
    while (label.starts_with(' ')) {
        label.remove_prefix(1);
    }
    while (label.ends_with(' ')) {
        label.remove_suffix(1);
    }
    if (!label.empty() && !valid_label(label)) {
        return unexpected("Use a single-line UTF-8 alias within 96 bytes, without control characters.");
    }
    EntityAliases latest;
    const auto loaded = latest.load(file);
    if (!loaded) {
        return loaded;
    }
    auto changed = latest.entries;
    const Key key{*scope, *identity};
    if (label.empty()) {
        changed.erase(key);
    } else {
        changed[key] = label;
    }
    if (changed.size() > MAXIMUM_ENTITY_ALIASES) {
        return unexpected("Entity alias capacity reached (4096); clear an existing alias first.");
    }
    json document{{"version", 1}, {"aliases", json::array()}};
    for (const auto& [key, value] : changed) {
        const auto split = key.first.rfind(':');
        document["aliases"].push_back(
            {{"host", key.first.substr(0, split)}, {"port", std::stoul(key.first.substr(split + 1))}, {"uuid", key.second}, {"label", value}});
    }
    const string data = document.dump(2) + '\n';
    if (data.size() > MAXIMUM_ALIAS_FILE_BYTES) {
        return unexpected("Entity aliases exceed the 2 MiB file limit; shorten or clear an alias first.");
    }
    const auto saved = write_aliases(file, data);
    if (!saved) {
        return saved;
    }
    entries = std::move(changed);
    return {};
}

}
